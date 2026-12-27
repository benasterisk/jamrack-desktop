// JamRack app (stage B): records the app's output to a WAV file (the web's
// js/audio/recorder.js records the master bus to a webm / m4a download).
//
// The audio thread pushes each block into a lock-free FIFO (juce::AbstractFifo, 4 s of
// stereo float); a writer thread drains it every 20 ms into a 24-bit stereo WAV
// (juce::WavAudioFormat). No allocation, lock or file I/O on the audio thread; a FIFO
// that fills up (the disk stalled for 4 s) drops frames and counts them.
//
// What is recorded: the output the player hears minus the metronome's click (rack,
// looper and DRY guitar, after the master and its limiter).
#pragma once

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <atomic>
#include <memory>
#include <vector>

namespace jamrack::looper
{
    class WavRecorder final : private juce::Thread
    {
    public:
        WavRecorder();
        ~WavRecorder() override;

        // ---- message thread
        /** The rate of the coming blocks (prepareToPlay); the FIFO is sized here. */
        void prepare (double sampleRate);
        /** Opens `file` (replaced) and starts recording; false (and why) if it cannot. */
        bool start (const juce::File& file, juce::String& error);
        /** Stops, writes what is left, closes the file. */
        void stop();
        bool isRecording() const noexcept { return active.load (std::memory_order_acquire); }
        double secondsWritten() const noexcept { return (double) framesWritten.load() / juce::jmax (1.0, rate); }
        long long droppedFrames() const noexcept { return dropped.load(); }
        juce::File currentFile() const;

        // ---- audio thread
        void push (const float* left, const float* right, int n) noexcept;

    private:
        void run() override;
        void drain();

        double rate = 48000.0;
        std::vector<float> fifoL, fifoR;
        std::unique_ptr<juce::AbstractFifo> fifo;
        std::atomic<bool> active { false };
        std::atomic<long long> framesWritten { 0 }, dropped { 0 };
        juce::CriticalSection writerLock;          // writer thread vs start / stop (never the audio thread)
        std::unique_ptr<juce::AudioFormatWriter> writer;
        juce::File file;
        std::vector<float> scratchL, scratchR;
    };
}
