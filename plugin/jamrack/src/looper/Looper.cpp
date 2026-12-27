#include "Looper.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <cmath>
#include <cstring>
#include <new>

namespace jamrack::looper
{
    namespace
    {
        int readInt (const std::atomic<float>* p) noexcept
        {
            const float v = p->load (std::memory_order_relaxed);
            return std::isfinite (v) ? (int) std::lround (v) : 0;
        }
        float readFloat (const std::atomic<float>* p) noexcept
        {
            const float v = p->load (std::memory_order_relaxed);
            return std::isfinite (v) ? v : 0.0f;
        }
        bool readBool (const std::atomic<float>* p) noexcept { return p->load (std::memory_order_relaxed) >= 0.5f; }
        template <class T> T clampv (T v, T lo, T hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }

        void setParam (juce::AudioProcessorValueTreeState& st, const juce::String& id, float plain)
        {
            if (auto* p = st.getParameter (id))
            {
                const float norm = p->convertTo0to1 (p->getNormalisableRange().snapToLegalValue (plain));
                if (p->getValue() == norm)
                    return;
                p->beginChangeGesture();
                p->setValueNotifyingHost (norm);
                p->endChangeGesture();
            }
        }

        std::uint16_t packPeak (float lo, float hi) noexcept
        {
            const auto q = [] (float v) { return (int) std::lround (clampv (v, -1.0f, 1.0f) * 127.0f) + 128; };
            return (std::uint16_t) ((q (lo) & 0xff) | ((q (hi) & 0xff) << 8));
        }
    }

    //==============================================================================
    /** Off the audio thread: zeroes the memory of cleared tracks, keeps the waveform overview. */
    class Looper::Worker final : public juce::Thread
    {
    public:
        explicit Worker (Looper& o) : juce::Thread ("JamRack looper worker"), owner (o) {}

        void run() override
        {
            int tick = 0;
            while (! threadShouldExit())
            {
                {
                    std::lock_guard<std::mutex> lock (owner.storageLock);
                    if (owner.core != nullptr && owner.storage != nullptr)
                    {
                        for (int i = 0; i < numTracks; ++i)
                            if (const long long n = owner.core->takeZeroRequest (i); n > 0)
                            {
                                const auto frames = (std::size_t) juce::jmin (n, owner.storage->capacity());
                                std::memset (owner.storage->main[i][0], 0, frames * sizeof (float));
                                std::memset (owner.storage->main[i][1], 0, frames * sizeof (float));
                                owner.core->zeroingDone (i);
                            }
                        if (++tick % 3 == 0)
                            owner.updateOverview();
                        // BAND AUTO: a first take just ended: the band starts (the lane player
                        // catches up the notes of the loop's first milliseconds)
                        // NOTES takes that just ended: their notes join the track's (before BAND reads them)
                        for (int i = 0; i < numTracks; ++i)
                            if (owner.mergeRequest[i].exchange (false, std::memory_order_acq_rel))
                                owner.mergeTake (i);
                        if (const int k = owner.bandAutoTrack.exchange (-1, std::memory_order_acq_rel); k >= 0)
                            owner.autoBand (k);
                    }
                }
                wait (4);
            }
        }

    private:
        Looper& owner;
    };

    //==============================================================================
    Looper::Looper (juce::AudioProcessor& owner, juce::AudioProcessorValueTreeState& apvts)
        : processor (owner), state (apvts)
    {
        const auto raw = [this] (const juce::String& id)
        {
            auto* p = state.getRawParameterValue (id);
            jassert (p != nullptr);
            return p;
        };
        pBars = raw (params::id::bars);
        pAfterRec = raw (params::id::afterRec);
        pMon = raw (params::id::monitor);
        pMetMode = raw (params::id::metMode);
        pMetVol = raw (params::id::metVol);
        pBeats = raw (params::id::metBeats);
        pCountIn = raw (params::id::countIn);
        pTempo = raw (rack::master::tempo);
        for (int k = 0; k < numTracks; ++k)
            for (int p = 0; p < params::numTrackParams; ++p)
                pTrack[k][p] = raw (params::trackParamId (k, p));
        for (int k = 0; k < numTracks; ++k)
            source[k] = readInt (pTrack[k][params::tSrc]);
        lanes = std::make_unique<MidiLane[]> ((size_t) numTracks);
        for (auto& st : staged)
            st.notes = std::make_unique<noteedit::Note[]> ((size_t) MidiLane::capacity);
        overviewCapacity = (int) std::ceil (maxLoopSeconds * maxOverviewRate / overviewBinFrames);
        overview.reset (new std::atomic<std::uint16_t>[(size_t) numTracks * (size_t) overviewCapacity]);
        for (size_t i = 0; i < (size_t) numTracks * (size_t) overviewCapacity; ++i)
            overview[i].store (packPeak (0.0f, 0.0f), std::memory_order_relaxed);
        worker = std::make_unique<Worker> (*this);
        worker->startThread (juce::Thread::Priority::low);
    }

    Looper::~Looper()
    {
        recorder.stop();
        if (worker != nullptr)
            worker->stopThread (4000);
        worker = nullptr;
    }

    //==============================================================================
    Looper::Timeline Looper::timelineFor (double bpm, int beatsPerBar, int bars, double sampleRate) noexcept
    {
        Timeline t;
        t.beat = Metronome::beatFrames (clampv (bpm, 30.0, 300.0), sampleRate > 0 ? sampleRate : 48000.0);
        t.bar = t.beat * clampv (beatsPerBar, 2, 7);
        t.bars = clampv (bars, params::minBars, params::maxBars);
        const long long cap = (long long) std::floor (maxLoopSeconds * (sampleRate > 0 ? sampleRate : 48000.0));
        if (t.bar > 0 && (long long) t.bars * t.bar > cap)
        {
            t.bars = (int) juce::jmax (1LL, cap / t.bar);
            t.limited = true;
        }
        t.length = (long long) t.bars * t.bar;
        t.seconds = (double) t.length / (sampleRate > 0 ? sampleRate : 48000.0);
        return t;
    }

    Looper::Timeline Looper::wantedTimeline() const noexcept
    {
        return timelineFor ((double) clampv (readInt (pTempo), 30, 300), readInt (pBeats), readInt (pBars), rate);
    }

    bool Looper::allocate (double sampleRate, long long frames, juce::String& error)
    {
        std::unique_ptr<Storage> fresh;
        try
        {
            fresh = std::make_unique<Storage> (juce::jmax (1LL, frames), (long long) std::llround (latencyCapSeconds * sampleRate));
        }
        catch (const std::bad_alloc&)
        {
            error = "not enough memory for " + juce::String ((double) frames / sampleRate, 1) + " s of loop";
            return false;
        }
        std::unique_ptr<Storage> old;
        {
            std::lock_guard<std::mutex> lock (storageLock);
            const bool wasSuspended = processor.isSuspended();
            processor.suspendProcessing (true);
            if (core != nullptr && core->sampleRate() == sampleRate)
            {
                core->adoptStorage (*fresh);
            }
            else
            {
                // a new rate: a new core, the loops (and their notes) gone
                core = std::make_unique<BarCore> (sampleRate, *fresh, lanes.get());
                for (int k = 0; k < numTracks; ++k)
                {
                    lanes[k].count.store (0);
                    lanes[k].hiddenLayer.store (-1);
                    lanes[k].dropped.store (0);
                    lanes[k].generation.fetch_add (1);
                }
            }
            core->setDeferredZeroing (true);
            memError.clear();
            old = std::move (storage);
            storage = std::move (fresh);
            countIn = false;
            pendingRec = -1;
            resetNotesState();
            for (auto& s : ovState)
                s = OverviewState();
            memBytes.store (storage->bytes());
            memSeconds.store ((double) storage->maxFrames() / sampleRate);
            processor.suspendProcessing (wasSuspended);
        }
        old = nullptr;      // freed here, off the audio thread
        return true;
    }

    void Looper::prepare (double sampleRate, int maxBlock)
    {
        rate = sampleRate > 0 ? sampleRate : 48000.0;
        maxBlockSize = juce::jlimit (16, maxChunk, maxBlock);
        meters.sampleRate.store (rate);
        metronome.prepare (rate);
        for (int k = 0; k < numTracks; ++k)
        {
            chains[k].prepare (rate);
            rack::ChainTargets t;
            t.cutoff = readFloat (pTrack[k][params::tCut]);
            const double v = readFloat (pTrack[k][params::tVol]);
            t.gain = v * v;
            t.pan = readFloat (pTrack[k][params::tPan]);
            t.rev = readFloat (pTrack[k][params::tRev]);
            t.del = readFloat (pTrack[k][params::tDel]);
            chains[k].reset (t);
        }
        recorder.prepare (rate);
        const auto want = wantedTimeline();
        if (core == nullptr || core->sampleRate() != rate || storage == nullptr || storage->maxFrames() < want.length)
        {
            juce::String error;
            if (! allocate (rate, want.length, error))
            {
                std::lock_guard<std::mutex> lock (storageLock);
                memError = error;
            }
        }
    }

    juce::String Looper::memoryError() const
    {
        std::lock_guard<std::mutex> lock (storageLock);
        return memError;
    }

    void Looper::idle()
    {
        // the footswitches' METRONOME (NEVER <-> the last mode) and TAP TEMPO
        int s1, n1, s2, n2;
        noteFifo.prepareToRead (noteFifo.getNumReady(), s1, n1, s2, n2);
        for (int k = 0; k < n1 + n2; ++k)
        {
            const auto& n = notes[k < n1 ? s1 + k : s2 + (k - n1)];
            if (n.what == noteMetronome)
            {
                const int mode = readInt (pMetMode);
                if (mode != params::metNever)
                    lastMetMode = mode;
                setParam (state, params::id::metMode, (float) (mode == params::metNever ? lastMetMode : params::metNever));
            }
            else if (n.what == noteTempo)
            {
                setParam (state, rack::master::tempo, (float) n.value);
            }
            else if (n.what == noteUndoNotes)
            {
                undoTrackNotes ((int) n.value);         // UNDO on a NOTES track: its notes before the last change
            }
        }
        noteFifo.finishedRead (n1 + n2);

        if (lockedNow.load (std::memory_order_acquire))
        {
            // locked: a TEMPO / BEATS / LENGTH change is put back and asked about
            const double bpm = lockedBpm.load();
            const int beats = lockedBeats.load(), bars = lockedBars.load();
            const int wantBpm = clampv (readInt (pTempo), 30, 300), wantBeats = readInt (pBeats), wantBars = readInt (pBars);
            if (wantBpm != juce::roundToInt (bpm) || wantBeats != beats || wantBars != bars)
            {
                lockAsk.bpm.store ((double) wantBpm);
                lockAsk.beats.store (wantBeats);
                lockAsk.bars.store (wantBars);
                lockAsk.serial.fetch_add (1);
                setParam (state, rack::master::tempo, (float) juce::roundToInt (bpm));
                setParam (state, params::id::metBeats, (float) beats);
                setParam (state, params::id::bars, (float) bars);
            }
            return;
        }

        // unlocked: the memory for the LENGTH asked (more when it grows; less when it is
        // more than twice what is needed)
        const auto want = wantedTimeline();
        const long long have = storage != nullptr ? storage->maxFrames() : 0;
        if (core != nullptr && (have < want.length || have > 2 * want.length + (long long) (rate * 10.0)))
        {
            juce::String error;
            if (! allocate (rate, want.length, error))
            {
                std::lock_guard<std::mutex> lock (storageLock);
                memError = error;
            }
        }
    }

    void Looper::clearAndApply (double bpm, int beats, int bars)
    {
        post (Cmd::clearAll);
        // the audio thread unlocks once the loops are gone; the parameters then go through
        for (int i = 0; i < 50 && lockedNow.load(); ++i)
            juce::Thread::sleep (5);
        lockedNow.store (false);
        lockedBpm.store (bpm);
        lockedBeats.store (beats);
        lockedBars.store (bars);
        setParam (state, rack::master::tempo, (float) bpm);
        setParam (state, params::id::metBeats, (float) beats);
        setParam (state, params::id::bars, (float) bars);
    }

    bool Looper::post (Cmd c, int track, long long value) noexcept
    {
        int s1, n1, s2, n2;
        commandFifo.prepareToWrite (1, s1, n1, s2, n2);
        if (n1 + n2 == 0)
            return false;
        auto& slot = commands[n1 > 0 ? s1 : s2];
        slot.cmd = (int) c;
        slot.track = track;
        slot.value = value;
        commandFifo.finishedWrite (1);
        return true;
    }

    void Looper::setDeviceLatency (int inputFrames, int outputFrames) noexcept
    {
        latIn.store (juce::jmax (0, inputFrames));
        latOut.store (juce::jmax (0, outputFrames));
    }

    void Looper::notify (int what, double value) noexcept
    {
        int s1, n1, s2, n2;
        noteFifo.prepareToWrite (1, s1, n1, s2, n2);
        if (n1 + n2 == 0)
            return;
        auto& n = notes[n1 > 0 ? s1 : s2];
        n.what = what;
        n.value = value;
        noteFifo.finishedWrite (1);
    }

    //==============================================================================
    juce::ValueTree Looper::saveState() const
    {
        juce::ValueTree t ("LOOPER");
        t.setProperty ("version", 2, nullptr);
        t.setProperty ("armed", meters.armed.load(), nullptr);
        t.setProperty ("midiLearn", juce::String (learn.save()), nullptr);
        t.setProperty ("scrollMode", uiScrollMode.load(), nullptr);
        t.setProperty ("zoom", (double) uiZoom.load(), nullptr);
        // BAND (29 October 2026): the panel's settings (the generated notes are not kept, like the loops)
        t.setProperty ("bandStyle", bandSettings.style.load(), nullptr);
        t.setProperty ("bandIntensity", bandSettings.intensity.load(), nullptr);
        t.setProperty ("bandChordTrack", bandSettings.chordTrack.load(), nullptr);
        t.setProperty ("bandBassTrack", bandSettings.bassTrack.load(), nullptr);
        t.setProperty ("bandDrumTrack", bandSettings.drumTrack.load(), nullptr);
        t.setProperty ("bandAuto", bandSettings.autoStart.load(), nullptr);
        t.setProperty ("recQuantize", noteSettings.recQuantize.load(), nullptr);
        return t;
    }

    void Looper::loadState (const juce::ValueTree& t)
    {
        if (! t.isValid())
            return;
        learn.load (t.getProperty ("midiLearn", "").toString().toStdString());
        const int a = juce::jlimit (-1, numTracks - 1, (int) t.getProperty ("armed", -1));
        post (Cmd::arm, a);
        meters.armed.store (a);
        uiScrollMode.store (juce::jlimit (0, 2, (int) t.getProperty ("scrollMode", 0)));
        uiZoom.store ((float) juce::jlimit (1.0, 4096.0, (double) t.getProperty ("zoom", 1.0)));
        bandSettings.style.store (juce::jlimit (0, (int) band::Style::count - 1, (int) t.getProperty ("bandStyle", 0)));
        bandSettings.intensity.store (juce::jlimit (1, 3, (int) t.getProperty ("bandIntensity", 2)));
        bandSettings.chordTrack.store (juce::jlimit (-1, numTracks - 1, (int) t.getProperty ("bandChordTrack", -1)));
        bandSettings.bassTrack.store (juce::jlimit (-1, numTracks - 1, (int) t.getProperty ("bandBassTrack", 0)));
        bandSettings.drumTrack.store (juce::jlimit (-1, numTracks - 1, (int) t.getProperty ("bandDrumTrack", 4)));
        bandSettings.autoStart.store ((bool) t.getProperty ("bandAuto", false));
        noteSettings.recQuantize.store (juce::jlimit (0, (int) noteedit::gridCount - 1, (int) t.getProperty ("recQuantize", 0)));
    }

    //==============================================================================
    // the arrange view's data

    int Looper::overviewBins() const noexcept
    {
        const long long len = ovLength.load (std::memory_order_acquire);
        return (int) juce::jmin ((long long) overviewCapacity, (len + overviewBinFrames - 1) / overviewBinFrames);
    }

    void Looper::readOverview (int k, int bin, float& lo, float& hi) const noexcept
    {
        if (k < 0 || k >= numTracks || bin < 0 || bin >= overviewCapacity)
        {
            lo = hi = 0.0f;
            return;
        }
        const std::uint16_t v = overview[(size_t) k * (size_t) overviewCapacity + (size_t) bin].load (std::memory_order_relaxed);
        lo = (float) ((int) (v & 0xff) - 128) / 127.0f;
        hi = (float) ((int) (v >> 8) - 128) / 127.0f;
    }

    void Looper::passProgress (int k, long long& start, long long& written, bool& active) const noexcept
    {
        start = written = 0;
        active = false;
        if (core == nullptr || k < 0 || k >= numTracks)
            return;
        const auto& pub = core->published[k];
        active = pub.passActive.load (std::memory_order_acquire);
        start = pub.passStart.load (std::memory_order_relaxed);
        written = pub.passWritten.load (std::memory_order_acquire);
    }

    /** The worker thread (storageLock held): the waveform overview of what is complete. A
     *  whole loop is read only while nothing writes it; a pass is read behind its writer. */
    void Looper::updateOverview() noexcept
    {
        const long long len = meters.length.load (std::memory_order_acquire);     // the audio thread's, published
        ovLength.store (len, std::memory_order_release);
        if (len <= 0)
            return;
        const int bins = (int) juce::jmin ((long long) overviewCapacity, (len + overviewBinFrames - 1) / overviewBinFrames);
        bool changed = false;
        for (int k = 0; k < numTracks; ++k)
        {
            auto& pub = core->published[k];
            auto& st = ovState[k];
            auto* dst = overview.get() + (size_t) k * (size_t) overviewCapacity;
            const int audioGen = pub.audioGen.load (std::memory_order_acquire);
            const int passGen = pub.passGen.load (std::memory_order_acquire);
            const bool active = pub.passActive.load (std::memory_order_acquire);
            const float* L = pub.L.load (std::memory_order_acquire);
            const float* R = pub.R.load (std::memory_order_acquire);
            if (! active && (audioGen != st.audioGen || len != st.length || st.wasActive))
            {
                // the whole loop, nothing writes it
                for (int b = 0; b < bins; ++b)
                {
                    float lo = 0.0f, hi = 0.0f;
                    if (L != nullptr && R != nullptr)
                        for (long long f = (long long) b * overviewBinFrames, e = juce::jmin (len, f + overviewBinFrames); f < e; ++f)
                        {
                            const float m = 0.5f * (L[f] + R[f]);
                            lo = juce::jmin (lo, m);
                            hi = juce::jmax (hi, m);
                        }
                    dst[b].store (packPeak (lo, hi), std::memory_order_relaxed);
                }
                st.audioGen = audioGen;
                st.length = len;
                st.passGen = passGen;
                st.scanned = pub.passWritten.load (std::memory_order_acquire);
                changed = true;
            }
            st.wasActive = active;
            if (active && L != nullptr && R != nullptr)
            {
                if (passGen != st.passGen)
                {
                    st.passGen = passGen;
                    st.scanned = 0;
                }
                const long long start = pub.passStart.load (std::memory_order_relaxed);
                const long long written = pub.passWritten.load (std::memory_order_acquire);
                // the frames already written (the writer is past them), merged into their bins
                for (long long f = st.scanned; f < juce::jmin (written, len); ++f)
                {
                    const long long q = (start + f) % len;
                    const int b = (int) (q / overviewBinFrames);
                    if (b >= bins)
                        continue;
                    float lo, hi;
                    const std::uint16_t v = dst[b].load (std::memory_order_relaxed);
                    lo = (float) ((int) (v & 0xff) - 128) / 127.0f;
                    hi = (float) ((int) (v >> 8) - 128) / 127.0f;
                    const float m = 0.5f * (L[q] + R[q]);
                    if (m < lo || m > hi)
                        dst[b].store (packPeak (juce::jmin (lo, m), juce::jmax (hi, m)), std::memory_order_relaxed);
                }
                if (written > st.scanned)
                {
                    st.scanned = written;
                    changed = true;
                }
            }
        }
        if (changed)
            ovSerial.fetch_add (1, std::memory_order_release);
    }

    //==============================================================================
    // audio thread

    int Looper::firstEmptyTrack() const noexcept
    {
        for (int k = 0; k < numTracks; ++k)
            if (! core->track (k).has && core->track (k).pass == BarCore::Pass::none)
                return k;
        return 0;
    }

    void Looper::cancelCountIn() noexcept
    {
        countIn = false;
        countInTrack = -1;
        countInLeft = 0;
    }

    void Looper::arm (int k) noexcept
    {
        k = clampv (k, -1, numTracks - 1);
        if (k == armed)
            return;
        if (armed >= 0)
        {
            core->endPassAtBar (armed);      // its pass ends at the next bar line
            if (countIn && countInTrack == armed)
                cancelCountIn();
            if (pendingRec == armed)
                pendingRec = -1;
        }
        armed = k;
    }

    void Looper::startTransport (long long from) noexcept
    {
        core->start (from);
        metronome.clock = core->pos;          // the grid is the loop's: frame 0 = beat 1 of bar 1
    }

    void Looper::stopTransport() noexcept
    {
        cancelCountIn();
        pendingRec = -1;
        core->stop();
    }

    void Looper::pressRec (int k) noexcept
    {
        if (k < 0)
            k = armed >= 0 ? armed : firstEmptyTrack();
        k = clampv (k, 0, numTracks - 1);
        if (k != armed)
            arm (k);
        {
            // a NOTES take (0.6.0): on a NOTES track (its notes keep playing, the new ones join
            // them when the take ends), or with REC QUANTIZE on an empty instrument track. Its
            // recorded sound is never heard and goes when the take ends.
            const auto& tk = core->track (k);
            if (source[k] == params::sourceInstrument && tk.pass == BarCore::Pass::none && ! tk.has
                && (lanePlay[k].load (std::memory_order_relaxed) || noteSettings.recQuantize.load (std::memory_order_relaxed) > 0))
                notesTake[k] = true;
        }
        const bool dubAfter = thenDub && ! notesTake[k];       // a NOTES take ends in PLAY (REC again: another take)
        if (countIn)
        {
            cancelCountIn();                  // a press during the count-in cancels it
            return;
        }
        if (core->length <= 0)
        {
            pendingRec = k;                   // the loop memory is on its way
            return;
        }
        if (! core->running)
        {
            // REC FROM LOOP START: the transport starts on bar 1; otherwise on the play head's bar
            const long long s = core->track (k).loopStart ? 0 : (core->bar > 0 ? (core->pos / core->bar) * core->bar : 0);
            if (countInBars > 0)
            {
                countIn = true;
                countInTrack = k;
                countInLeft = (long long) countInBars * core->bar;
                countInStart = s;
                metronome.clock = 0;          // the count-in starts on beat 1, now
                return;
            }
            startTransport (s);
            core->beginPassAt (k, s, dubAfter);
            return;
        }
        core->pressRec (k, dubAfter);
    }

    void Looper::tap (long long time) noexcept
    {
        if (lockedNow.load (std::memory_order_relaxed))
            return;                           // the loops keep their tempo
        const long long interval = lastTap >= 0 ? time - lastTap : -1;
        lastTap = time;
        if (interval < (long long) (0.2 * rate) || interval > (long long) (2.0 * rate))
        {
            tapCount = 0;
            return;
        }
        for (int i = 3; i > 0; --i)
            tapIntervals[i] = tapIntervals[i - 1];
        tapIntervals[0] = interval;
        tapCount = juce::jmin (4, tapCount + 1);
        double sum = 0.0;
        for (int i = 0; i < tapCount; ++i)
            sum += (double) tapIntervals[i];
        const double bpm = juce::jlimit (30.0, 300.0, std::round (60.0 * rate / (sum / tapCount)));
        notify (noteTempo, bpm);
        if (metronome.period > 0)
            metronome.clock = (metronome.clock + metronome.period / 2) / metronome.period * metronome.period;
    }

    void Looper::execute (Cmd c, int track, long long value, long long time) noexcept
    {
        if (core == nullptr)
            return;
        const bool frozen = exportState.load (std::memory_order_acquire) != 0;
        if (frozen && c != Cmd::arm && c != Cmd::next && c != Cmd::prev && c != Cmd::tap)
            return;
        switch (c)
        {
            case Cmd::rec:   pressRec (track); break;
            case Cmd::arm:   arm (track); break;
            case Cmd::play:
                if (! countIn && ! core->running && core->length > 0)
                    startTransport (core->pos);
                break;
            case Cmd::stop:
                if (core->running || countIn)
                    stopTransport();
                else if (core->locate (0))
                    metronome.clock = 0;      // STOP again: back to bar 1
                break;
            case Cmd::stopPlay:
                if (core->running || countIn)
                    stopTransport();
                else if (core->length > 0)
                    startTransport (core->pos);
                break;
            case Cmd::undo:
            {
                const int k = track < 0 ? armed : track;
                if (k >= 0 && lanePlay[k].load (std::memory_order_relaxed) && ! core->track (k).has)
                    notify (noteUndoNotes, (double) k);     // a NOTES track: the message thread swaps its notes
                else if (k >= 0)
                    core->undo (k);
                break;
            }
            case Cmd::clear:
            {
                const int k = track < 0 ? armed : track;
                if (k < 0)
                    break;
                if (countIn && countInTrack == k)
                    cancelCountIn();
                if (pendingRec == k)
                    pendingRec = -1;
                core->clear (k);
                // its notes went with it: no longer a NOTES track, nor a BAND part
                lanePlay[k].store (false, std::memory_order_release);
                bandPart[k].store (false, std::memory_order_release);
                playCount[k] = 0;
                playCountPub[k].store (0, std::memory_order_release);
                notesTake[k] = false;
                break;
            }
            case Cmd::clearAll:
                cancelCountIn();
                pendingRec = -1;
                core->clearAll();
                for (int k = 0; k < numTracks; ++k)
                {
                    lanePlay[k].store (false, std::memory_order_release);
                    bandPart[k].store (false, std::memory_order_release);
                    playCount[k] = 0;
                    playCountPub[k].store (0, std::memory_order_release);
                    notesTake[k] = false;
                }
                break;
            case Cmd::next:     arm (armed >= numTracks - 1 ? -1 : armed + 1); break;
            case Cmd::prev:     arm (armed < 0 ? numTracks - 1 : armed - 1); break;
            case Cmd::tap:      tap (time); break;
            case Cmd::locate:
                if (! countIn && core->locate (value))
                    metronome.clock = core->pos;     // the click re-phased on the new position
                else
                    meters.locateRefused.fetch_add (1, std::memory_order_relaxed);
                break;
            case Cmd::metStartStop:
                meters.practice.store (! meters.practice.load (std::memory_order_relaxed), std::memory_order_relaxed);
                break;
            case Cmd::exportFreeze:
            default: break;
        }
    }

    bool Looper::handleMidi (const juce::uint8* data, int size, int samplePos) noexcept
    {
        bool consumed = false;
        const long long time = blockStart + samplePos;
        const int a = learn.handle (data, size, time, rate, consumed);
        if (a < 0 || core == nullptr)
            return consumed;
        meters.lastAction.store (a, std::memory_order_relaxed);
        meters.actions.fetch_add (1, std::memory_order_relaxed);
        switch ((Action) a)
        {
            case Action::recPlay:   execute (Cmd::rec, -1, 0, time); break;
            case Action::stopPlay:  execute (Cmd::stopPlay, -1, 0, time); break;
            case Action::undo:      execute (Cmd::undo, -1, 0, time); break;
            case Action::clear:     execute (Cmd::clear, -1, 0, time); break;
            case Action::nextTrack: execute (Cmd::next, -1, 0, time); break;
            case Action::prevTrack: execute (Cmd::prev, -1, 0, time); break;
            case Action::metronome: notify (noteMetronome, 0.0); break;
            case Action::tap:       execute (Cmd::tap, -1, 0, time); break;
            case Action::count:
            default: break;
        }
        meters.armed.store (armed, std::memory_order_relaxed);
        return consumed;
    }

    void Looper::liveEvent (int kind, int key, int value, int offset) noexcept
    {
        if (armed < 0 || numLiveEvents >= maxLiveEvents)
            return;
        auto& e = liveEvents[numLiveEvents++];
        e.offset = offset;
        e.track = armed;
        e.kind = kind;
        e.key = key;
        e.value = value;
    }

    //==============================================================================
    // BAND: the lane players

    void Looper::releaseLane (int k, int offset, rack::RackGuest::TrackNote* out, int& count, int max) noexcept
    {
        auto& p = players[k];
        for (int i = 0; i < p.numHeld && count < max; ++i)
        {
            auto& e = out[count++];
            e.offset = offset;
            e.track = k;
            e.key = p.held[i].key;
            e.velocity = 0;
        }
        p.numHeld = 0;
    }

    int Looper::trackNotes (int n, rack::RackGuest::TrackNote* out, int max) noexcept
    {
        int count = 0;
        if (core == nullptr || n <= 0)
            return 0;
        const long long len = core->length;
        const bool running = core->running && len > 0;
        for (int k = 0; k < numTracks; ++k)
        {
            auto& p = players[k];
            const bool on = lanePlay[k].load (std::memory_order_relaxed) && source[k] == params::sourceInstrument;
            if (! on || ! running)
            {
                if (p.numHeld > 0) releaseLane (k, 0, out, count, max);
                p.expectedPos = -1;
                continue;
            }
            const auto& lane = lanes[k];
            const int gen = lane.generation.load (std::memory_order_acquire);
            const int total = juce::jmin (playCount[k], lane.count.load (std::memory_order_acquire));
            const long long pos = core->pos;
            if (gen != p.generation || pos != p.expectedPos)
            {
                // a new set of notes, or the head jumped (locate, start): the cursor finds the
                // first note at or after the head
                const bool newNotes = gen != p.generation;
                p.generation = gen;
                if (newNotes)
                {
                    // the notes changed (an edit, a merged take, GENERATE, AUTO at the end of the chord
                    // take): a key that sounds and still has a note under the head goes on
                    // sounding; a note that began in the last 80 ms starts now (the first
                    // downbeat is not lost); the other keys held end
                    const long long catchUp = (long long) (rate * 0.08);
                    LanePlayer::Held kept[32];
                    int numKept = 0;
                    for (int i = 0; i < total && numKept < 32; ++i)
                    {
                        const auto word = lane.entries[i].word.load (std::memory_order_relaxed);
                        const long long length = lane.entries[i].length.load (std::memory_order_relaxed);
                        const int vel = MidiLane::velocityOf (word);
                        if (MidiLane::kindOf (word) != MidiLane::note || vel <= 0 || length <= 0)
                            continue;
                        long long since = pos - MidiLane::startOf (word);
                        if (since < 0) since += len;                // a note that wraps the loop's end
                        if (since <= 0 || since >= length)
                            continue;                               // not sounding under the head (0: it starts now, below)
                        const int key = MidiLane::keyOf (word);
                        bool already = false, wasHeld = false;
                        for (int h = 0; h < numKept; ++h) already = already || kept[h].key == key;
                        if (already) continue;
                        for (int h = 0; h < p.numHeld; ++h) wasHeld = wasHeld || p.held[h].key == key;
                        if (! wasHeld)
                        {
                            if (since > catchUp || count >= max)
                                continue;                           // too late to start it: its next cycle
                            auto& e = out[count++];
                            e.offset = 0;
                            e.track = k;
                            e.key = key;
                            e.velocity = vel;
                        }
                        kept[numKept].key = key;
                        kept[numKept].left = length - since;        // ends through the held notes below
                        ++numKept;
                    }
                    for (int h = 0; h < p.numHeld && count < max; ++h)
                    {
                        bool stays = false;
                        for (int q = 0; q < numKept; ++q) stays = stays || kept[q].key == p.held[h].key;
                        if (stays) continue;
                        auto& e = out[count++];
                        e.offset = 0;
                        e.track = k;
                        e.key = p.held[h].key;
                        e.velocity = 0;
                    }
                    for (int q = 0; q < numKept; ++q) p.held[q] = kept[q];
                    p.numHeld = numKept;
                }
                else if (p.numHeld > 0)
                {
                    releaseLane (k, 0, out, count, max);            // the head jumped: the notes held end
                }
                int lo = 0, hi = total;
                while (lo < hi)
                {
                    const int mid = (lo + hi) / 2;
                    if (MidiLane::startOf (lane.entries[mid].word.load (std::memory_order_relaxed)) < pos) lo = mid + 1;
                    else hi = mid;
                }
                p.cursor = lo;
            }
            // the notes held end when their length runs out (within this chunk)
            for (int i = 0; i < p.numHeld;)
            {
                auto& h = p.held[i];
                if (h.left <= n)
                {
                    if (count < max)
                    {
                        auto& e = out[count++];
                        e.offset = (int) juce::jmax (0LL, h.left);
                        e.track = k;
                        e.key = h.key;
                        e.velocity = 0;
                    }
                    p.held[i] = p.held[--p.numHeld];
                }
                else
                {
                    h.left -= n;
                    ++i;
                }
            }
            // the notes starting in [pos, pos + n), the loop's end wrapped (the cursor goes back
            // to the first note as soon as the chunk reaches the loop's end)
            const bool wraps = pos + n >= len;
            for (int seg = 0; seg < 2; ++seg)
            {
                const long long from = seg == 0 ? pos : 0;
                const long long to = seg == 0 ? juce::jmin (pos + n, len) : pos + n - len;
                if (seg == 1)
                {
                    if (! wraps) break;
                    p.cursor = 0;
                }
                if (to <= from) continue;
                while (p.cursor < total)
                {
                    const auto word = lane.entries[p.cursor].word.load (std::memory_order_relaxed);
                    const long long start = MidiLane::startOf (word);
                    if (start >= to) break;
                    ++p.cursor;
                    if (start < from || MidiLane::kindOf (word) != MidiLane::note) continue;
                    const int vel = MidiLane::velocityOf (word);
                    const std::int32_t length = lane.entries[p.cursor - 1].length.load (std::memory_order_relaxed);
                    if (vel <= 0 || length <= 0 || count >= max) continue;
                    const int offset = (int) (seg == 0 ? start - pos : start + len - pos);
                    auto& e = out[count++];
                    e.offset = offset;
                    e.track = k;
                    e.key = MidiLane::keyOf (word);
                    e.velocity = vel;
                    if (p.numHeld < 32)
                    {
                        p.held[p.numHeld].key = e.key;
                        p.held[p.numHeld].left = (long long) offset + length - n;   // frames left after this chunk
                        if (p.held[p.numHeld].left <= 0)
                        {
                            // a note shorter than the rest of the chunk: off right away in it
                            if (count < max)
                            {
                                auto& off = out[count++];
                                off.offset = (int) juce::jmin ((long long) n - 1, (long long) offset + length);
                                off.track = k;
                                off.key = e.key;
                                off.velocity = 0;
                            }
                        }
                        else ++p.numHeld;
                    }
                }
            }
            p.expectedPos = (pos + n) % len;
        }
        // sorted by offset (a note on before a note off at the same frame keeps its order: stable)
        std::stable_sort (out, out + count, [] (const rack::RackGuest::TrackNote& a, const rack::RackGuest::TrackNote& b) { return a.offset < b.offset; });
        return count;
    }

    chords::Grid Looper::currentGrid() const noexcept
    {
        chords::Grid g;
        g.length = meters.length.load (std::memory_order_relaxed);
        g.bar = meters.bar.load (std::memory_order_relaxed);
        g.beat = meters.beat.load (std::memory_order_relaxed);
        g.beats = juce::jmax (1, meters.loopBeats.load (std::memory_order_relaxed));
        return g;
    }

    std::vector<chords::Note> Looper::laneNotes (int k) const
    {
        std::vector<chords::Note> out;
        if (k < 0 || k >= numTracks || lanes == nullptr)
            return out;
        const auto& lane = lanes[k];
        const int count = lane.count.load (std::memory_order_acquire);
        const int hidden = lane.hiddenLayer.load (std::memory_order_relaxed);
        for (int i = 0; i < count; ++i)
        {
            const auto word = lane.entries[i].word.load (std::memory_order_relaxed);
            const std::int32_t length = lane.entries[i].length.load (std::memory_order_relaxed);
            if (MidiLane::kindOf (word) != MidiLane::note || MidiLane::layerOf (word) == hidden || length <= 0)
                continue;
            chords::Note n;
            n.start = MidiLane::startOf (word);
            n.length = length;
            n.key = MidiLane::keyOf (word);
            n.velocity = MidiLane::velocityOf (word);
            out.push_back (n);
        }
        return out;
    }

    bool Looper::setGeneratedNotes (int k, const std::vector<band::GenNote>& gen)
    {
        if (k < 0 || k >= numTracks || lanes == nullptr || core == nullptr || core->length <= 0)
            return false;
        const auto& t = core->track (k);
        if (t.has || t.pass != BarCore::Pass::none || t.dirty)
            return false;
        if (playsNotes (k) && ! isGenerated (k))
            return false;                         // the user's own notes: not a place for a BAND part
        if (! setTrackNotes (k, gen))
            return false;
        bandPart[k].store (true, std::memory_order_release);
        return true;
    }

    void Looper::clearGeneratedNotes (int k)
    {
        if (k < 0 || k >= numTracks || lanes == nullptr)
            return;
        bandPart[k].store (false, std::memory_order_release);
        setTrackNotes (k, {});
    }

    //==============================================================================
    // NOTES tracks: staging (message / worker thread) and adoption (audio thread)

    bool Looper::playsNotes (int k) const noexcept
    {
        if (k < 0 || k >= numTracks)
            return false;
        if (staged[k].state.load (std::memory_order_acquire) == 1)
            return staged[k].count > 0 && readInt (pTrack[k][params::tSrc]) == params::sourceInstrument
                && meters.tracks[k].pass.load (std::memory_order_relaxed) == (int) BarCore::Pass::none;
        return lanePlay[k].load (std::memory_order_relaxed);
    }

    bool Looper::anyNotesTrack() const noexcept
    {
        for (int k = 0; k < numTracks; ++k)
            if (lanePlay[k].load (std::memory_order_relaxed) || notesTake[k] || staged[k].state.load (std::memory_order_relaxed) == 1)
                return true;
        return false;
    }

    void Looper::resetNotesState() noexcept
    {
        for (int k = 0; k < numTracks; ++k)
        {
            lanePlay[k].store (false, std::memory_order_release);
            bandPart[k].store (false, std::memory_order_release);
            mergeRequest[k].store (false, std::memory_order_release);
            playCount[k] = 0;
            playCountPub[k].store (0, std::memory_order_release);
            notesTake[k] = false;
            staged[k].state.store (0, std::memory_order_release);
            players[k] = LanePlayer();
        }
    }

    std::vector<noteedit::Note> Looper::notesOf (int k) const
    {
        std::vector<noteedit::Note> out;
        if (k < 0 || k >= numTracks || lanes == nullptr)
            return out;
        const auto& lane = lanes[k];
        const int count = lane.count.load (std::memory_order_acquire);
        const int hidden = lane.hiddenLayer.load (std::memory_order_relaxed);
        out.reserve ((size_t) count);
        for (int i = 0; i < count; ++i)
        {
            const auto word = lane.entries[i].word.load (std::memory_order_relaxed);
            const std::int32_t length = lane.entries[i].length.load (std::memory_order_relaxed);
            if (MidiLane::kindOf (word) != MidiLane::note || MidiLane::layerOf (word) == hidden || length <= 0)
                continue;
            out.push_back ({ MidiLane::startOf (word), (long long) length, MidiLane::keyOf (word), MidiLane::velocityOf (word) });
        }
        return out;
    }

    bool Looper::stageNotes (int k, std::vector<noteedit::Note>& cleaned, int expectCount)
    {
        auto& st = staged[k];
        // the audio thread takes a staged set at its next block: a few milliseconds
        for (int i = 0; i < 250 && st.state.load (std::memory_order_acquire) != 0; ++i)
            juce::Thread::sleep (1);
        if (st.state.load (std::memory_order_acquire) != 0)
            return false;                         // the audio does not run
        const int n = (int) juce::jmin ((size_t) MidiLane::capacity, cleaned.size());
        for (int i = 0; i < n; ++i)
            st.notes[(size_t) i] = cleaned[(size_t) i];
        st.count = n;
        st.expectCount = expectCount;
        st.state.store (1, std::memory_order_release);
        stagedCount.fetch_add (1, std::memory_order_release);
        return true;
    }

    bool Looper::setTrackNotes (int k, std::vector<noteedit::Note> newNotes)
    {
        if (k < 0 || k >= numTracks || lanes == nullptr || core == nullptr)
            return false;
        const long long len = meters.length.load (std::memory_order_relaxed);
        if (len <= 0 || meters.tracks[k].pass.load (std::memory_order_relaxed) != (int) BarCore::Pass::none)
            return false;
        noteedit::clean (newNotes, len);
        std::lock_guard<std::mutex> lock (notesLock);
        auto before = notesOf (k);
        if (! stageNotes (k, newNotes, -1))
            return false;
        prevNotes[k] = std::move (before);
        prevValid[k] = true;
        notesUndoPub[k].store (true, std::memory_order_release);
        return true;
    }

    bool Looper::hasNotesUndo (int k) const
    {
        std::lock_guard<std::mutex> lock (notesLock);
        return k >= 0 && k < numTracks && prevValid[k];
    }

    bool Looper::undoTrackNotes (int k)
    {
        if (k < 0 || k >= numTracks || lanes == nullptr || core == nullptr)
            return false;
        const long long len = meters.length.load (std::memory_order_relaxed);
        if (len <= 0 || meters.tracks[k].pass.load (std::memory_order_relaxed) != (int) BarCore::Pass::none)
            return false;
        std::lock_guard<std::mutex> lock (notesLock);
        if (! prevValid[k])
            return false;
        auto now = notesOf (k);
        auto target = prevNotes[k];
        noteedit::clean (target, len);
        if (! stageNotes (k, target, -1))
            return false;
        prevNotes[k] = std::move (now);           // again: redo
        return true;
    }

    void Looper::mergeTake (int k)
    {
        if (k < 0 || k >= numTracks || lanes == nullptr)
            return;
        const auto& lane = lanes[k];
        const int count = lane.count.load (std::memory_order_acquire);
        const int played = juce::jmin (count, playCountPub[k].load (std::memory_order_acquire));
        const long long len = meters.length.load (std::memory_order_relaxed);
        if (len <= 0)
            return;
        std::vector<noteedit::Note> old, fresh;
        std::vector<noteedit::Pedal> pedal;
        const auto noteAt = [&lane] (int i, long long start) -> noteedit::Note
        {
            const auto word = lane.entries[i].word.load (std::memory_order_relaxed);
            return { start, (long long) lane.entries[i].length.load (std::memory_order_relaxed), MidiLane::keyOf (word), MidiLane::velocityOf (word) };
        };
        for (int i = 0; i < played; ++i)
        {
            const auto word = lane.entries[i].word.load (std::memory_order_relaxed);
            if (MidiLane::kindOf (word) == MidiLane::note && lane.entries[i].length.load (std::memory_order_relaxed) > 0)
                old.push_back (noteAt (i, MidiLane::startOf (word)));
        }
        // the take's entries are in time order: unwrapped onto one line (the loop's end passed)
        long long base = 0, last = -1;
        for (int i = played; i < count; ++i)
        {
            const auto word = lane.entries[i].word.load (std::memory_order_relaxed);
            long long at = MidiLane::startOf (word) + base;
            if (last >= 0 && at < last)
            {
                base += len;
                at += len;
            }
            last = at;
            if (MidiLane::kindOf (word) == MidiLane::sustain)
                pedal.push_back ({ at, MidiLane::velocityOf (word) >= 64 });
            else if (lane.entries[i].length.load (std::memory_order_relaxed) > 0)
                fresh.push_back (noteAt (i, at));
        }
        noteedit::bakeSustain (fresh, pedal, len);
        const int grid = noteSettings.recQuantize.load (std::memory_order_relaxed);
        if (grid > noteedit::gridOff)
            noteedit::quantize (fresh, noteedit::gridFrames (grid, meters.beat.load (std::memory_order_relaxed)), len);
        auto all = old;
        all.insert (all.end(), fresh.begin(), fresh.end());
        noteedit::clean (all, len);
        std::lock_guard<std::mutex> lock (notesLock);
        if (stageNotes (k, all, count))
        {
            prevNotes[k] = std::move (old);       // UNDO: the track before this take
            prevValid[k] = true;
            notesUndoPub[k].store (true, std::memory_order_release);
        }
    }

    void Looper::adoptStaged() noexcept
    {
        for (int k = 0; k < numTracks; ++k)
        {
            auto& st = staged[k];
            if (st.state.load (std::memory_order_acquire) != 1)
                continue;
            auto& lane = lanes[k];
            const auto& t = core->track (k);
            const bool free = t.pass == BarCore::Pass::none && ! t.pendingRec && pendingRec != k && ! (countIn && countInTrack == k);
            if (! free || core->length <= 0 || (st.expectCount >= 0 && lane.count.load (std::memory_order_relaxed) != st.expectCount))
            {
                // a take began meanwhile: the staged notes are dropped (a merge comes again at its end)
                refusedCount.fetch_add (1, std::memory_order_relaxed);
                st.state.store (0, std::memory_order_release);
                continue;
            }
            const bool instrument = source[k] == params::sourceInstrument;
            if (instrument && (t.has || t.mode != Mode::idle))
                core->dropAudio (k);              // the recorded sound goes: the track plays its notes
            const int n = juce::jmin (st.count, MidiLane::capacity);
            lane.count.store (0, std::memory_order_release);
            for (int i = 0; i < n; ++i)
            {
                const auto& g = st.notes[(size_t) i];
                lane.entries[i].word.store (MidiLane::pack (g.start, g.key, juce::jlimit (1, 127, g.velocity), 0, MidiLane::note), std::memory_order_relaxed);
                lane.entries[i].length.store ((std::int32_t) juce::jlimit (1LL, 0x7fffffffLL, g.length), std::memory_order_relaxed);
            }
            lane.hiddenLayer.store (-1, std::memory_order_release);
            lane.count.store (n, std::memory_order_release);
            lane.generation.fetch_add (1, std::memory_order_release);
            playCount[k] = n;
            playCountPub[k].store (n, std::memory_order_release);
            lanePlay[k].store (instrument && n > 0, std::memory_order_release);
            if (n == 0)
                bandPart[k].store (false, std::memory_order_release);
            notesTake[k] = false;
            st.state.store (0, std::memory_order_release);
        }
    }

    Looper::BandReport Looper::bandReport() const
    {
        std::lock_guard<std::mutex> lock (bandLock);
        return report;
    }

    bool Looper::generateBand (int chordTrack, bool automatic)
    {
        std::lock_guard<std::mutex> lock (bandLock);
        auto& bs = bandSettings;
        const juce::String prefix (automatic ? "AUTO: " : "");
        const auto done = [this, &prefix] (const juce::String& status, bool warning, bool ok)
        {
            report.status = prefix + status;
            report.warning = warning;
            report.serial = reportSerial.load (std::memory_order_relaxed) + 1;
            reportSerial.store (report.serial, std::memory_order_release);
            return ok;
        };
        const auto g = currentGrid();
        if (g.length <= 0 || g.beat <= 0 || g.bars() <= 0)
            return done ("No loop yet: record the chords on a track first.", true, false);
        int k = chordTrack >= 0 ? chordTrack : bs.chordTrack.load();
        if (k < 0)
        {
            // AUTO: the track with the most notes (not a generated part)
            size_t most = 0;
            for (int i = 0; i < numTracks; ++i)
            {
                if (isGenerated (i)) continue;
                const size_t n = laneNotes (i).size();
                if (n > most) { most = n; k = i; }
            }
        }
        const auto chordNotes = k >= 0 && k < numTracks ? laneNotes (k) : std::vector<chords::Note>();
        if (chordNotes.empty())
            return done (k >= 0 ? "Track " + juce::String (k + 1) + " has no notes: record the chords (POLY or keyboard) on a track."
                                : juce::String ("No track holds notes: record the chords (POLY or keyboard) on a track."), true, false);
        const auto perBeat = chords::detect (chordNotes, g);
        juce::String line;
        for (int bar = 0; bar < g.bars(); ++bar)
        {
            const auto& first = perBeat[(size_t) (bar * g.beats)];
            const auto& last = perBeat[(size_t) (bar * g.beats + g.beats - 1)];
            line << (bar ? "  |  " : "") << chords::chordName (first);
            if (last != first) line << " / " << chords::chordName (last);
        }
        report.chords = line;
        band::Options o;
        o.style = (band::Style) juce::jlimit (0, (int) band::Style::count - 1, bs.style.load());
        o.intensity = juce::jlimit (1, 3, bs.intensity.load());
        o.seed = (unsigned) bs.seed.fetch_add (1);
        std::vector<band::GenNote> bass, drums;
        band::generate (perBeat, g, o, bass, drums);
        juce::StringArray placed, refused;
        const int bassK = bs.bassTrack.load(), drumK = bs.drumTrack.load();
        if (bassK >= 0 && bassK != k)
        {
            if (setGeneratedNotes (bassK, bass)) placed.add ("bass on track " + juce::String (bassK + 1));
            else refused.add ("track " + juce::String (bassK + 1) + " (bass) holds a loop: clear it or choose another");
        }
        else if (bassK == k) refused.add ("the bass track is the chord track");
        if (drumK >= 0 && drumK != k)
        {
            if (setGeneratedNotes (drumK, drums)) placed.add ("drums on track " + juce::String (drumK + 1));
            else refused.add ("track " + juce::String (drumK + 1) + " (drums) holds a loop: clear it or choose another");
        }
        else if (drumK == k) refused.add ("the drum track is the chord track");
        juce::String status = juce::String (band::styleName (o.style)) + " " + juce::String (o.intensity) + ": " + placed.joinIntoString (", ");
        if (placed.isEmpty()) status = "nothing placed";
        if (! refused.isEmpty()) status << (placed.isEmpty() ? " - " : "; ") << refused.joinIntoString ("; ");
        return done (status, ! refused.isEmpty(), refused.isEmpty() && ! placed.isEmpty());
    }

    void Looper::clearBand()
    {
        std::lock_guard<std::mutex> lock (bandLock);
        for (int k = 0; k < numTracks; ++k)
            if (isGenerated (k))
                clearGeneratedNotes (k);
        report.chords.clear();
        report.status = "Band cleared.";
        report.warning = false;
        report.serial = reportSerial.load (std::memory_order_relaxed) + 1;
        reportSerial.store (report.serial, std::memory_order_release);
    }

    void Looper::autoBand (int k)
    {
        auto& bs = bandSettings;
        if (! bs.autoStart.load() || k < 0 || k >= numTracks)
            return;
        for (int i = 0; i < numTracks; ++i)
            if (isGenerated (i))
                return;                           // a band plays already: GENERATE (or CLEAR) is the user's
        const int chosen = bs.chordTrack.load();
        if (chosen >= 0 ? chosen != k : (k == bs.bassTrack.load() || k == bs.drumTrack.load() || laneNotes (k).empty()))
            return;                               // not the chord track's take (or, on AUTO, a take without notes)
        generateBand (k, true);
    }

    bool Looper::clickAudibleNow() const noexcept
    {
        if (countIn)
            return true;                                   // the count-in is always heard
        if (core->running)
            return metMode == params::metRecPlay || metMode == params::metAlways
                || (metMode == params::metRecording && core->anyPass());
        return metMode == params::metAlways && meters.practice.load (std::memory_order_relaxed);
    }

    void Looper::beginBlock (int numSamples, double bpm) noexcept
    {
        juce::ignoreUnused (numSamples);
        if (core == nullptr)
        {
            busy = false;
            return;
        }
        if (int asked = 1; exportState.compare_exchange_strong (asked, 2, std::memory_order_acq_rel))
            stopTransport();
        adoptStaged();              // the notes staged by the window or the worker: the lanes are written here

        // parameters
        metMode = clampv (readInt (pMetMode), 0, 3);
        countInBars = clampv (readInt (pCountIn), 0, 2);
        thenDub = readInt (pAfterRec) == params::afterDub;
        metGain = readFloat (pMetVol);
        monGain = readFloat (pMon);
        bool anySolo = false;
        for (int k = 0; k < numTracks; ++k)
            anySolo = anySolo || readBool (pTrack[k][params::tSolo]);
        for (int k = 0; k < numTracks; ++k)
        {
            std::atomic<float>* const* p = pTrack[k];
            source[k] = clampv (readInt (p[params::tSrc]), 0, 1);
            rack::ChainTargets t;
            t.cutoff = readFloat (p[params::tCut]);
            t.reso = 0.0;
            const double v = readFloat (p[params::tVol]);
            t.gain = v * v;
            t.pan = readFloat (p[params::tPan]);
            t.audible = rack::moduleAudible (readBool (p[params::tMute]), readBool (p[params::tSolo]), anySolo);
            t.rev = readFloat (p[params::tRev]);
            t.del = readFloat (p[params::tDel]);
            chains[k].setTargets (t);
            core->setFeedback (k, readFloat (p[params::tFb]));
            core->setHalf (k, readBool (p[params::tHalf]));
            core->setReverse (k, readBool (p[params::tReverse]));
            core->setRecAtLoopStart (k, readBool (p[params::tLoopStart]));
        }
        core->setLatency (latIn.load (std::memory_order_relaxed), latOut.load (std::memory_order_relaxed));

        // the timeline: the parameters while unlocked, the loops' while locked
        const bool locked = ! core->isEmpty() || countIn || anyNotesTrack();    // notes are in loop frames too
        if (! locked)
        {
            const double tempo = bpm > 0.0 ? bpm : (double) clampv (readInt (pTempo), 30, 300);
            const int beats = clampv (readInt (pBeats), 2, 7);
            const auto want = timelineFor (tempo, beats, readInt (pBars), rate);
            if (want.length != core->length || want.bar != core->bar)
            {
                const bool wasRunning = core->running;
                if (core->setLength (want.length, want.bar))
                {
                    if (wasRunning)
                        metronome.clock = core->pos;
                    timeline = want;
                    beatsPerBar = beats;
                    meters.memoryPending.store (false, std::memory_order_relaxed);
                }
                else
                {
                    meters.memoryPending.store (true, std::memory_order_relaxed);
                }
            }
            else
            {
                timeline = want;
                beatsPerBar = beats;
                meters.memoryPending.store (false, std::memory_order_relaxed);
            }
            lockedBpm.store (tempo, std::memory_order_relaxed);
            lockedBeats.store (beats, std::memory_order_relaxed);
            lockedBars.store (clampv (readInt (pBars), params::minBars, params::maxBars), std::memory_order_relaxed);
        }
        lockedNow.store (locked, std::memory_order_release);
        core->setLateTolerance (juce::jmin (core->bar / 16, (long long) (0.15 * rate)));
        if (timeline.beat > 0 && timeline.beat != metronome.period)
        {
            // a new tempo: the beat count and the time since the last beat carry on
            if (metronome.period > 0)
            {
                const long long beat = metronome.clock / metronome.period, since = metronome.clock % metronome.period;
                metronome.clock = beat * timeline.beat + juce::jmin (since, timeline.beat - 1);
            }
            metronome.period = timeline.beat;
            if (core->running)
                metronome.clock = core->pos;
        }
        metronome.beatsPerBar = beatsPerBar;

        // the window's commands
        int s1, n1, s2, n2;
        commandFifo.prepareToRead (commandFifo.getNumReady(), s1, n1, s2, n2);
        for (int k = 0; k < n1 + n2; ++k)
        {
            const auto& c = commands[k < n1 ? s1 + k : s2 + (k - n1)];
            execute ((Cmd) c.cmd, c.track, c.value, blockStart);
        }
        commandFifo.finishedRead (n1 + n2);

        // a REC that waited for the loop memory
        if (pendingRec >= 0 && core->length > 0)
        {
            const int k = pendingRec;
            pendingRec = -1;
            pressRec (k);
        }

        bool chainsMoving = false;
        for (const auto& ch : chains)
            chainsMoving = chainsMoving || ! ch.isAtRest();
        bool pending = pendingRec >= 0;
        for (int k = 0; k < numTracks; ++k)
            pending = pending || core->track (k).pendingRec || core->track (k).undoBuilding;
        busy = core->running || countIn || pending || chainsMoving || clickAudibleNow()
            || (armed >= 0 && source[armed] == params::sourceAudioIn) || metronome.isClicking();
        numLiveEvents = 0;
        publishMeters();
    }

    void Looper::mix (float* const* trackL, float* const* trackR, int n,
                      float* dryL, float* dryR, float* revL, float* revR, float* delL, float* delR) noexcept
    {
        n = clampv (n, 0, maxChunk);
        if (core == nullptr || n == 0)
        {
            numLiveEvents = 0;
            return;
        }
        const float* live0 = liveL != nullptr ? liveL : silence;
        const float* live1 = liveR != nullptr ? liveR : live0;

        // each track's input: its instrument, or the guitar's audio (AUDIO IN)
        const float* inL[numTracks];
        const float* inR[numTracks];
        for (int k = 0; k < numTracks; ++k)
        {
            const bool audioIn = source[k] == params::sourceAudioIn;
            inL[k] = audioIn ? live0 : trackL[k];
            inR[k] = audioIn ? live1 : trackR[k];
        }

        std::memset (clickL, 0, sizeof (float) * (size_t) n);
        std::memset (clickR, 0, sizeof (float) * (size_t) n);
        int ev = 0;
        for (int done = 0; done < n;)
        {
            int len = n - done;
            if (countIn)
                len = (int) juce::jmin ((long long) len, juce::jmax (1LL, countInLeft));
            const float* spanInL[numTracks];
            const float* spanInR[numTracks];
            float* spanOutL[numTracks];
            float* spanOutR[numTracks];
            for (int k = 0; k < numTracks; ++k)
            {
                spanInL[k] = inL[k] + done;
                spanInR[k] = inR[k] + done;
                spanOutL[k] = outL[k] + done;
                spanOutR[k] = outR[k] + done;
            }
            // the notes played into the armed track during this span
            int spanCount = 0;
            while (ev < numLiveEvents && liveEvents[ev].offset < done + len)
            {
                spanEvents[spanCount] = liveEvents[ev++];
                spanEvents[spanCount].offset = juce::jmax (0, spanEvents[spanCount].offset - done);
                ++spanCount;
            }
            const bool audible = clickAudibleNow();
            core->process (spanInL, spanInR, spanOutL, spanOutR, len, spanEvents, spanCount);
            const int beats = metronome.render (clickL + done, clickR + done, len, audible, metGain);
            if (beats > 0)
                meters.beatsMet.fetch_add (beats, std::memory_order_relaxed);
            if (countIn)
            {
                countInLeft -= len;
                if (countInLeft <= 0)
                {
                    // the count-in is over: the transport starts on its bar line, the take there
                    const int k = countInTrack;
                    const long long s = countInStart;
                    cancelCountIn();
                    if (k >= 0 && core->length > 0)
                    {
                        startTransport (s);
                        core->beginPassAt (k, s, thenDub && ! notesTake[k]);
                    }
                }
            }
            done += len;
        }
        numLiveEvents = 0;
        clickCount = n;

        // NOTES tracks: their recorded sound is never heard (the instrument plays the notes); a
        // NOTES take that just ended drops its sound and hands its notes to the worker
        bool loopMuted[numTracks];
        for (int k = 0; k < numTracks; ++k)
        {
            loopMuted[k] = source[k] == params::sourceInstrument && (notesTake[k] || lanePlay[k].load (std::memory_order_relaxed));
            if (! notesTake[k])
                continue;
            const auto& t = core->track (k);
            if (t.pass != BarCore::Pass::none || t.pendingRec || pendingRec == k || (countIn && countInTrack == k))
                continue;                             // it waits or writes
            if (t.has)
            {
                core->dropAudio (k);
                mergeRequest[k].store (true, std::memory_order_release);
                if (bandSettings.autoStart.load (std::memory_order_relaxed))
                    bandAutoTrack.store (k, std::memory_order_release);
            }
            notesTake[k] = false;                     // (cancelled before it wrote: nothing to do)
        }

        // the track mixers: the loop + what plays live
        for (int k = 0; k < numTracks; ++k)
        {
            const bool audioIn = source[k] == params::sourceAudioIn;
            if (audioIn)
            {
                const bool monitor = k == armed && liveL != nullptr && monGain > 0.0f;
                for (int s = 0; s < n; ++s)
                {
                    mixL[s] = outL[k][s] + (monitor ? live0[s] * monGain : 0.0f);
                    mixR[s] = outR[k][s] + (monitor ? live1[s] * monGain : 0.0f);
                }
            }
            else
            {
                for (int s = 0; s < n; ++s)
                {
                    mixL[s] = (loopMuted[k] ? 0.0f : outL[k][s]) + trackL[k][s];
                    mixR[s] = (loopMuted[k] ? 0.0f : outR[k][s]) + trackR[k][s];
                }
            }
            chains[k].process (mixL, mixR, n, dryL, dryR, revL, revR, delL, delR);
        }
        liveL = liveR = nullptr;
        publishMeters();
    }

    void Looper::publishMeters() noexcept
    {
        const auto relaxed = std::memory_order_relaxed;
        meters.length.store (core->length, relaxed);
        meters.bar.store (core->bar, relaxed);
        meters.beat.store (timeline.beat, relaxed);
        meters.pos.store (core->pos, relaxed);
        meters.running.store (core->running, relaxed);
        meters.recording.store (core->anyPass() || countIn, relaxed);
        meters.locked.store (! core->isEmpty() || countIn || anyNotesTrack(), relaxed);
        meters.lengthLimited.store (timeline.limited, relaxed);
        meters.clickAudible.store (clickAudibleNow(), relaxed);
        meters.armed.store (armed, relaxed);
        meters.countInBeats.store (countIn && timeline.beat > 0 ? (int) ((countInLeft + timeline.beat - 1) / timeline.beat) : 0, relaxed);
        meters.beatInBar.store (metronome.currentBeat(), relaxed);
        meters.loopBpm.store (lockedBpm.load (relaxed), relaxed);
        meters.loopBeats.store (lockedBeats.load (relaxed), relaxed);
        meters.loopBars.store (timeline.bars > 0 ? timeline.bars : lockedBars.load (relaxed), relaxed);
        meters.pendingRec.store (pendingRec, relaxed);
        for (int k = 0; k < numTracks; ++k)
        {
            const auto& t = core->track (k);
            auto& m = meters.tracks[k];
            // a NOTES track holds a loop too: shown as PLAY
            const bool playsLane = lanePlay[k].load (relaxed);
            m.mode.store ((int) (playsLane && t.mode == Mode::idle ? Mode::play : t.mode), relaxed);
            m.pass.store ((int) t.pass, relaxed);
            m.has.store (t.has || playsLane, relaxed);
            m.notes.store (playsLane, relaxed);
            m.audio.store (t.has, relaxed);
            // BAND AUTO: a first take just ended (its LENGTH bars written, REC pressed again or
            // STOP): REC -> PLAY or DUB with a loop kept. The worker generates the band.
            if (lastMode[k] == (int) Mode::rec && t.mode != Mode::rec && t.has
                && bandSettings.autoStart.load (relaxed))
                bandAutoTrack.store (k, std::memory_order_release);
            lastMode[k] = (int) t.mode;
            m.undo.store (t.undoValid || (playsLane && notesUndoPub[k].load (relaxed)), relaxed);
            m.dirty.store (t.dirty || t.pendingRec, relaxed);
            m.level.store (t.rms, relaxed);
            m.readHead.store (t.rh, relaxed);
        }
    }

    //==============================================================================
    //==============================================================================
    // PROJECTS (0.7.0)

    long long Looper::contentSerial() const noexcept
    {
        long long s = 0;
        if (core == nullptr || lanes == nullptr)
            return s;
        for (int k = 0; k < numTracks; ++k)
        {
            const auto& pub = core->published[k];
            s += (long long) pub.audioGen.load (std::memory_order_relaxed) + (long long) pub.passGen.load (std::memory_order_relaxed);
            s += (long long) lanes[k].generation.load (std::memory_order_relaxed) * 131 + (long long) lanes[k].count.load (std::memory_order_relaxed) * 7;
            s += (long long) lanes[k].hiddenLayer.load (std::memory_order_relaxed) * 17;
        }
        return s + (long long) stagedCount.load (std::memory_order_relaxed) * 1009;
    }

    bool Looper::captureLoops (LoopSet& out, juce::String& error)
    {
        out = LoopSet();
        if (core == nullptr || lanes == nullptr)
        {
            error = "the looper has no memory";
            return false;
        }
        // notes on their way to the audio thread (an edit, a take being merged): a few milliseconds
        for (int i = 0; i < 250; ++i)
        {
            bool waiting = false;
            for (int k = 0; k < numTracks; ++k)
                waiting = waiting || staged[k].state.load (std::memory_order_acquire) == 1 || mergeRequest[k].load (std::memory_order_acquire);
            if (! waiting)
                break;
            juce::Thread::sleep (1);
        }
        std::lock_guard<std::mutex> lock (storageLock);
        const bool wasSuspended = processor.isSuspended();
        processor.suspendProcessing (true);
        bool ok = true;
        if (core->anyPass() || countIn || pendingRec >= 0)
        {
            error = "a track is recording: stop it first";
            ok = false;
        }
        for (int k = 0; k < numTracks && ok; ++k)
            if (notesTake[k] || mergeRequest[k].load (std::memory_order_acquire) || staged[k].state.load (std::memory_order_acquire) == 1)
            {
                error = "a take is being turned into notes: try again in a moment";
                ok = false;
            }
        if (ok)
        {
            const long long len = core->length;
            bool any = false;
            for (int k = 0; k < numTracks; ++k)
            {
                const auto& t = core->track (k);
                auto& tr = out.tracks[k];
                if (len > 0 && t.has && t.L != nullptr && t.R != nullptr)
                {
                    tr.audio = true;
                    tr.l.assign (t.L, t.L + len);
                    tr.r.assign (t.R, t.R + len);
                }
                tr.notes = notesOf (k);
                tr.playsNotes = lanePlay[k].load (std::memory_order_relaxed) && ! tr.notes.empty();
                tr.bandPart = tr.playsNotes && bandPart[k].load (std::memory_order_relaxed);
                any = any || tr.audio || ! tr.notes.empty();
            }
            out.sampleRate = core->sampleRate();
            if (any && len > 0)
            {
                out.length = len;
                out.bar = core->bar;
                out.beat = timeline.beat > 0 ? timeline.beat : core->bar / juce::jmax (1, beatsPerBar);
                out.bpm = lockedBpm.load (std::memory_order_relaxed);
                out.beats = beatsPerBar;
                out.bars = (int) (len / juce::jmax (1LL, core->bar));
            }
            else
            {
                for (auto& tr : out.tracks)
                    tr = LoopSet::Track();
                out.bpm = (double) clampv (readInt (pTempo), 30, 300);
                out.beats = clampv (readInt (pBeats), 2, 7);
                out.bars = clampv (readInt (pBars), params::minBars, params::maxBars);
            }
        }
        processor.suspendProcessing (wasSuspended);
        return ok;
    }

    bool Looper::restoreLoops (const LoopSet& in, const void* processorState, int stateBytes, juce::String& error)
    {
        if (core == nullptr || lanes == nullptr)
        {
            error = "the looper has no memory";
            return false;
        }
        const bool any = in.length > 0 && in.hasContent();
        if (any)
        {
            if (std::abs (in.sampleRate - rate) > 1.0e-6)
            {
                error = "the project's loops are at " + juce::String (in.sampleRate, 0) + " Hz, the looper runs at " + juce::String (rate, 0) + " Hz";
                return false;
            }
            if (in.bar <= 0 || in.beat <= 0 || in.length % in.bar != 0 || in.beats < 2 || in.beats > 7
                || (double) in.length > maxLoopSeconds * rate + 1.0)
            {
                error = "the project's loop length is not valid";
                return false;
            }
            for (const auto& tr : in.tracks)
                if (tr.audio && ((long long) tr.l.size() != in.length || (long long) tr.r.size() != in.length))
                {
                    error = "a track's sound does not have the loop's length";
                    return false;
                }
        }

        // what plays now stops and lets go of its notes (the audio runs a few more blocks)
        post (Cmd::stop);
        post (Cmd::clearAll);
        for (int i = 0; i < 50 && (lockedNow.load (std::memory_order_acquire) || meters.running.load (std::memory_order_relaxed)); ++i)
            juce::Thread::sleep (5);

        const bool wasSuspended = processor.isSuspended();
        processor.suspendProcessing (true);
        commandFifo.reset();                // nothing asked before the project is left for after it
        bool ok = allocate (rate, any ? in.length : juce::jmax (1LL, wantedTimeline().length), error);   // fresh, zeroed, every loop gone
        if (ok)
        {
            lockedNow.store (false, std::memory_order_release);
            bandAutoTrack.store (-1, std::memory_order_release);
            if (processorState != nullptr && stateBytes > 0)
                processor.setStateInformation (processorState, stateBytes);
            if (any)
            {
                setParam (state, rack::master::tempo, (float) in.bpm);
                setParam (state, params::id::metBeats, (float) in.beats);
                setParam (state, params::id::bars, (float) in.bars);
            }
            std::lock_guard<std::mutex> lock (storageLock);
            std::lock_guard<std::mutex> notesGuard (notesLock);
            for (int k = 0; k < numTracks; ++k)
            {
                prevNotes[k].clear();
                prevValid[k] = false;
                notesUndoPub[k].store (false, std::memory_order_release);
                lastMode[k] = 0;
            }
            if (any)
            {
                if (! core->setLength (in.length, in.bar))
                {
                    error = "not enough loop memory for the project";
                    ok = false;
                }
                else
                {
                    timeline = Timeline();
                    timeline.beat = in.beat;
                    timeline.bar = in.bar;
                    timeline.length = in.length;
                    timeline.bars = (int) (in.length / in.bar);
                    timeline.seconds = (double) in.length / rate;
                    beatsPerBar = in.beats;
                    lockedBpm.store (in.bpm, std::memory_order_relaxed);
                    lockedBeats.store (in.beats, std::memory_order_relaxed);
                    lockedBars.store (timeline.bars, std::memory_order_relaxed);
                    for (int k = 0; k < numTracks && ok; ++k)
                    {
                        const auto& tr = in.tracks[k];
                        if (tr.audio && ! core->loadLoop (k, tr.l.data(), tr.r.data()))
                        {
                            error = "cannot place the sound of track " + juce::String (k + 1);
                            ok = false;
                            break;
                        }
                        auto notesIn = tr.notes;
                        noteedit::clean (notesIn, in.length);
                        const int n = (int) juce::jmin ((size_t) MidiLane::capacity, notesIn.size());
                        auto& lane = lanes[k];
                        lane.count.store (0, std::memory_order_release);
                        for (int i = 0; i < n; ++i)
                        {
                            const auto& g = notesIn[(size_t) i];
                            lane.entries[i].word.store (MidiLane::pack (g.start, g.key, juce::jlimit (1, 127, g.velocity), 0, MidiLane::note), std::memory_order_relaxed);
                            lane.entries[i].length.store ((std::int32_t) juce::jlimit (1LL, 0x7fffffffLL, g.length), std::memory_order_relaxed);
                        }
                        lane.hiddenLayer.store (-1, std::memory_order_release);
                        lane.count.store (n, std::memory_order_release);
                        lane.generation.fetch_add (1, std::memory_order_release);
                        const bool instrument = readInt (pTrack[k][params::tSrc]) == params::sourceInstrument;
                        const bool plays = tr.playsNotes && instrument && n > 0 && ! tr.audio;
                        playCount[k] = n;
                        playCountPub[k].store (n, std::memory_order_release);
                        lanePlay[k].store (plays, std::memory_order_release);
                        bandPart[k].store (plays && tr.bandPart, std::memory_order_release);
                    }
                    if (ok)
                    {
                        metronome.period = timeline.beat;
                        metronome.clock = 0;
                        lockedNow.store (true, std::memory_order_release);
                    }
                }
            }
            if (! ok)
            {
                // nothing half-loaded stays
                for (int k = 0; k < numTracks; ++k)
                    core->clear (k);
                resetNotesState();
            }
            stagedCount.fetch_add (1, std::memory_order_release);      // the content changed
            // the readouts now, not at the next block: the worker's waveform overview reads the
            // loop's length from them, and the memory may be smaller than the loop of before
            publishMeters();
        }
        processor.suspendProcessing (wasSuspended);
        return ok;
    }

    bool Looper::exportLoops (const juce::File& folder, const juce::String& base, juce::StringArray& written, juce::String& error)
    {
        if (core == nullptr)
        {
            error = "the looper has no memory";
            return false;
        }
        if (! folder.isDirectory() && ! folder.createDirectory())
        {
            error = "cannot create " + folder.getFullPathName();
            return false;
        }
        exportState.store (1, std::memory_order_release);
        for (int i = 0; i < 100 && exportState.load (std::memory_order_acquire) != 2; ++i)
            juce::Thread::sleep (10);

        bool ok = true;
        {
            std::lock_guard<std::mutex> lock (storageLock);
            const long long len = core->length;
            bool any = false;
            for (int k = 0; k < numTracks; ++k)
                any = any || core->track (k).has;
            if (len <= 0 || ! any)
            {
                error = "no loop to export";
                ok = false;
            }
            const auto writeWav = [&] (const juce::File& f, const float* l, const float* r, long long frames)
            {
                f.deleteFile();
                std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream> (f);
                if (! static_cast<juce::FileOutputStream*> (stream.get())->openedOk())
                    return false;
                juce::WavAudioFormat wav;
                const auto options = juce::AudioFormatWriterOptions {}
                                         .withSampleRate (rate)
                                         .withNumChannels (2)
                                         .withBitsPerSample (32)
                                         .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);
                auto writer = wav.createWriterFor (stream, options);
                if (writer == nullptr)
                    return false;
                const float* chans[2] = { l, r };
                for (long long at = 0; at < frames; at += 65536)
                {
                    const float* part[2] = { chans[0] + at, chans[1] + at };
                    if (! writer->writeFromFloatArrays (part, 2, (int) juce::jmin (65536LL, frames - at)))
                        return false;
                }
                return true;
            };
            if (ok)
            {
                std::vector<float> mixedL ((size_t) len, 0.0f), mixedR ((size_t) len, 0.0f);
                bool anySolo = false;
                for (int k = 0; k < numTracks; ++k)
                    anySolo = anySolo || readBool (pTrack[k][params::tSolo]);
                std::vector<float> l (maxChunk), r (maxChunk), sink (maxChunk);
                for (int k = 0; k < numTracks && ok; ++k)
                {
                    const auto& t = core->track (k);
                    if (! t.has || t.L == nullptr)
                        continue;
                    const auto file = folder.getChildFile (base + "-track" + juce::String (k + 1) + ".wav");
                    if (! writeWav (file, t.L, t.R, len))
                    {
                        error = "cannot write " + file.getFullPathName();
                        ok = false;
                        break;
                    }
                    written.add (file.getFullPathName());
                    rack::ModuleChain chain;
                    chain.prepare (rate);
                    rack::ChainTargets tg;
                    tg.cutoff = readFloat (pTrack[k][params::tCut]);
                    const double v = readFloat (pTrack[k][params::tVol]);
                    tg.gain = v * v;
                    tg.pan = readFloat (pTrack[k][params::tPan]);
                    tg.audible = rack::moduleAudible (readBool (pTrack[k][params::tMute]), readBool (pTrack[k][params::tSolo]), anySolo);
                    tg.rev = tg.del = 0.0;
                    chain.reset (tg);
                    std::vector<float> chainL (maxChunk), chainR (maxChunk);
                    for (long long at = 0; at < len; at += maxChunk)
                    {
                        const int m = (int) juce::jmin ((long long) maxChunk, len - at);
                        std::memcpy (l.data(), t.L + at, sizeof (float) * (size_t) m);
                        std::memcpy (r.data(), t.R + at, sizeof (float) * (size_t) m);
                        std::fill (chainL.begin(), chainL.end(), 0.0f);
                        std::fill (chainR.begin(), chainR.end(), 0.0f);
                        std::fill (sink.begin(), sink.end(), 0.0f);
                        chain.process (l.data(), r.data(), m, chainL.data(), chainR.data(), sink.data(), sink.data(), sink.data(), sink.data());
                        for (int s = 0; s < m; ++s)
                        {
                            mixedL[(size_t) (at + s)] += chainL[(size_t) s];
                            mixedR[(size_t) (at + s)] += chainR[(size_t) s];
                        }
                    }
                }
                if (ok && ! written.isEmpty())
                {
                    const auto file = folder.getChildFile (base + "-mix.wav");
                    if (writeWav (file, mixedL.data(), mixedR.data(), len))
                        written.add (file.getFullPathName());
                    else
                    {
                        error = "cannot write " + file.getFullPathName();
                        ok = false;
                    }
                }
            }
        }
        exportState.store (0, std::memory_order_release);
        return ok;
    }
}
