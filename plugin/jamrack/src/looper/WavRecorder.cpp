#include "WavRecorder.h"

namespace jamrack::looper
{
    WavRecorder::WavRecorder() : juce::Thread ("JamRack recorder")
    {
        prepare (48000.0);
    }

    WavRecorder::~WavRecorder()
    {
        stop();
    }

    void WavRecorder::prepare (double sampleRate)
    {
        const double wanted = sampleRate > 0 ? sampleRate : 48000.0;
        if (isRecording())
        {
            if (wanted == rate)
                return;
            stop();      // the device changed its rate: that file ends here (its header says the old rate)
        }
        rate = wanted;
        const int capacity = (int) std::ceil (4.0 * rate);
        if (fifo == nullptr || fifo->getTotalSize() != capacity)
        {
            fifo = std::make_unique<juce::AbstractFifo> (capacity);
            fifoL.assign ((size_t) capacity, 0.0f);
            fifoR.assign ((size_t) capacity, 0.0f);
            scratchL.assign ((size_t) capacity, 0.0f);
            scratchR.assign ((size_t) capacity, 0.0f);
        }
        fifo->reset();
    }

    juce::File WavRecorder::currentFile() const
    {
        const juce::ScopedLock sl (writerLock);
        return file;
    }

    bool WavRecorder::start (const juce::File& f, juce::String& error)
    {
        stop();
        f.deleteFile();
        std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream> (f);
        if (! static_cast<juce::FileOutputStream*> (stream.get())->openedOk())
        {
            error = "cannot write " + f.getFullPathName();
            return false;
        }
        juce::WavAudioFormat wav;
        const auto options = juce::AudioFormatWriterOptions {}.withSampleRate (rate).withNumChannels (2).withBitsPerSample (24);
        auto w = wav.createWriterFor (stream, options);
        if (w == nullptr)
        {
            error = "the WAV writer refused " + juce::String (rate, 0) + " Hz";
            return false;
        }
        {
            const juce::ScopedLock sl (writerLock);
            writer = std::move (w);
            file = f;
        }
        fifo->reset();
        framesWritten.store (0);
        dropped.store (0);
        active.store (true, std::memory_order_release);
        startThread (juce::Thread::Priority::normal);
        return true;
    }

    void WavRecorder::stop()
    {
        if (! active.exchange (false, std::memory_order_acq_rel) && ! isThreadRunning())
            return;
        // the audio thread may be finishing a push: give it a block or two
        juce::Thread::sleep (30);
        signalThreadShouldExit();
        stopThread (5000);
        drain();
        const juce::ScopedLock sl (writerLock);
        writer = nullptr;      // flushes the header and closes the file
    }

    void WavRecorder::push (const float* left, const float* right, int n) noexcept
    {
        if (! active.load (std::memory_order_acquire) || fifo == nullptr || n <= 0)
            return;
        int s1, n1, s2, n2;
        fifo->prepareToWrite (n, s1, n1, s2, n2);
        if (n1 > 0)
        {
            std::memcpy (fifoL.data() + s1, left, (size_t) n1 * sizeof (float));
            std::memcpy (fifoR.data() + s1, right, (size_t) n1 * sizeof (float));
        }
        if (n2 > 0)
        {
            std::memcpy (fifoL.data() + s2, left + n1, (size_t) n2 * sizeof (float));
            std::memcpy (fifoR.data() + s2, right + n1, (size_t) n2 * sizeof (float));
        }
        fifo->finishedWrite (n1 + n2);
        if (n1 + n2 < n)
            dropped.fetch_add (n - n1 - n2, std::memory_order_relaxed);
    }

    void WavRecorder::drain()
    {
        const juce::ScopedLock sl (writerLock);
        if (writer == nullptr || fifo == nullptr)
            return;
        int s1, n1, s2, n2;
        fifo->prepareToRead (fifo->getNumReady(), s1, n1, s2, n2);
        const int total = n1 + n2;
        if (total == 0)
            return;
        std::memcpy (scratchL.data(), fifoL.data() + s1, (size_t) n1 * sizeof (float));
        std::memcpy (scratchR.data(), fifoR.data() + s1, (size_t) n1 * sizeof (float));
        if (n2 > 0)
        {
            std::memcpy (scratchL.data() + n1, fifoL.data() + s2, (size_t) n2 * sizeof (float));
            std::memcpy (scratchR.data() + n1, fifoR.data() + s2, (size_t) n2 * sizeof (float));
        }
        fifo->finishedRead (total);
        const float* chans[2] = { scratchL.data(), scratchR.data() };
        writer->writeFromFloatArrays (chans, 2, total);
        framesWritten.fetch_add (total);
    }

    void WavRecorder::run()
    {
        while (! threadShouldExit())
        {
            drain();
            wait (20);
        }
    }
}
