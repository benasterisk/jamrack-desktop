#include "Rack.h"

#include <cmath>

namespace jamrack::rack
{
    namespace
    {
        template <class T> T clampv (T v, T lo, T hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }

        int readInt (const std::atomic<float>* a) noexcept
        {
            const float v = a->load (std::memory_order_relaxed);
            return std::isfinite (v) ? (int) std::lround (v) : 0;
        }

        double readDouble (const std::atomic<float>* a) noexcept
        {
            const float v = a->load (std::memory_order_relaxed);
            return std::isfinite (v) ? (double) v : 0.0;
        }

        bool readBool (const std::atomic<float>* a) noexcept { return a->load (std::memory_order_relaxed) >= 0.5f; }
    }

    Rack::Rack (juce::AudioProcessorValueTreeState& state, RackShared& sh, gm::GmHost& host)
        : apvts (state), shared (sh), gm (host)
    {
        for (int s = 0; s < numSlots; ++s)
            modules[s].bind (gm, s, InstrumentParams::forSlot (apvts, s));      // slot k plays on GM channel k
        pMasterVol = apvts.getRawParameterValue (master::volume);
        pDelTime = apvts.getRawParameterValue (master::delTime);
        pDelFb = apvts.getRawParameterValue (master::delFb);
        pTempo = apvts.getRawParameterValue (master::tempo);
        jassert (pMasterVol && pDelTime && pDelFb && pTempo);
    }

    void Rack::prepare (double sampleRate, int maxBlock)
    {
        sr = sampleRate > 0 ? sampleRate : 48000.0;
        for (auto& m : modules)
            m.prepare (sr);
        master.prepare (sr, clampv (maxBlock, 16, maxChunk),
                        readDouble (apvts.getRawParameterValue (master::revDecay)));
        reset();
    }

    void Rack::reset() noexcept
    {
        for (auto& h : held) h = 0;
        numHeld = 0;
        sustain = false;
        wheel = 8192;
        clock = 0;
        master.reset();
        beginBlock (0.0, bendRange);            // the modules know their state...
        for (auto& m : modules)
            m.reset();                          // ...and their chains jump to it
    }

    //==============================================================================
    double Rack::repeatInterval (const Instrument& m) const noexcept
    {
        const double beat = 60.0 / clampv (bpm, 20.0, 400.0);      // one quarter note, seconds
        return std::fmax (1.0, beat * repeatFraction (m.repeatDivision()) * sr);
    }

    void Rack::beginBlock (double hostBpm, int bendRangeSemis) noexcept
    {
        count = clampv (shared.count.load (std::memory_order_acquire), 1, maxModules);
        bendRange = clampv (bendRangeSemis, 0, 48);
        const bool host = hostBpm > 0.0 && std::isfinite (hostBpm);
        bpm = host ? hostBpm : clampv ((double) readInt (pTempo), 30.0, 300.0);
        meters.tempoUsed.store (bpm, std::memory_order_relaxed);
        meters.hostTempo.store (host, std::memory_order_relaxed);

        bool anySolo = false;
        for (int s = 0; s < count; ++s)
            anySolo = anySolo || modules[s].isSoloed();
        for (int s = 0; s < maxModules; ++s)
            modules[s].beginBlock (s < count, shared.epoch[s].load (std::memory_order_acquire),
                                   shared.sfzBank[s].load (std::memory_order_acquire), wheel, bendRange, anySolo);
       #if JAMRACK_WITH_LOOPER
        // the looper tracks' instruments: active on an instrument track, their own solo (the track mixer's)
        target = guest != nullptr ? clampv (guest->liveTarget(), -1, numTracks - 1) : -1;
        for (int k = 0; k < numTracks; ++k)
        {
            const int s = maxModules + k;
            modules[s].beginBlock (guest != nullptr && guest->trackInstrumentActive (k), shared.epoch[s].load (std::memory_order_acquire),
                                   shared.sfzBank[s].load (std::memory_order_acquire), wheel, bendRange, false);
        }
       #endif

        gm.beginBlock();
        master.setVolume (readDouble (pMasterVol));
        master.setDelay (readDouble (pDelTime), readDouble (pDelFb));
        repeatSync();
    }

    //==============================================================================
    // js/main.js routeNoteOn: several sources can hold the same note; only the first press
    // plays, every module whose PLAY is on and whose range holds it (keyswitches always)
    void Rack::noteOn (int key, int velocity) noexcept
    {
        if (key < 0 || key > 127)
            return;
        if (held[key]++ > 0)
            return;
        velocity = clampv (velocity, 1, 127);
        if (target >= 0)
        {
            // the app: a looper track is armed, its instrument alone plays the live notes (none
            // on an AUDIO IN track: its instrument is not active)
            auto& m = modules[maxModules + target];
            if (m.isActive() && m.accepts (key))
                m.noteOn (key, velocity);
           #if JAMRACK_WITH_LOOPER
            // the looper stores the note whatever the track plays: on an AUDIO IN track the
            // guitar's own audio is recorded and its notes are kept beside it (BAND reads the
            // chords from them)
            if (guest != nullptr)
                guest->liveEvent (0, key, velocity, chunkPos);
           #endif
        }
        else
        {
            for (int s = 0; s < count; ++s)
                if (modules[s].accepts (key))
                    modules[s].noteOn (key, velocity);
        }
        heldOrder[numHeld++] = key;
        heldVel[key] = (unsigned char) velocity;
        repeatSync();
    }

    void Rack::noteOff (int key) noexcept
    {
        if (key < 0 || key > 127)
            return;
        if (held[key] > 1)
        {
            --held[key];
            return;
        }
        held[key] = 0;
        for (int i = 0; i < numHeld; ++i)
            if (heldOrder[i] == key)
            {
                for (int k = i + 1; k < numHeld; ++k)
                    heldOrder[k - 1] = heldOrder[k];
                --numHeld;
                break;
            }
        if (numHeld == 0)
            for (auto& m : modules)
                m.clock.running = false;      // js repStop
        for (auto& m : modules)
            m.noteOff (key);
       #if JAMRACK_WITH_LOOPER
        if (target >= 0 && guest != nullptr)
            guest->liveEvent (0, key, 0, chunkPos);
       #endif
    }

    void Rack::setWheel (int wheel14) noexcept
    {
        wheel = clampv (wheel14, 0, 16383);
        for (auto& m : modules)
            m.setWheel (wheel, bendRange);
    }

    void Rack::setSustain (bool down) noexcept
    {
        sustain = down;
        for (auto& m : modules)
            m.setSustain (down);
       #if JAMRACK_WITH_LOOPER
        if (target >= 0 && guest != nullptr)
            guest->liveEvent (1, 64, down ? 127 : 0, chunkPos);
       #endif
    }

    void Rack::allNotesOff() noexcept
    {
       #if JAMRACK_WITH_LOOPER
        if (target >= 0 && guest != nullptr)
            guest->liveEvent (2, 0, 0, chunkPos);
       #endif
        sustain = false;
        for (auto& m : modules)
        {
            m.setSustain (false);
            m.allNotesOff (false);
            m.clock.running = false;
        }
        for (auto& h : held) h = 0;
        numHeld = 0;
    }

    void Rack::hardStop() noexcept
    {
       #if JAMRACK_WITH_LOOPER
        if (target >= 0 && guest != nullptr)
            guest->liveEvent (2, 0, 0, chunkPos);
       #endif
        sustain = false;
        for (auto& m : modules)
        {
            m.setSustain (false);
            m.allNotesOff (true);
            m.clock.running = false;
        }
        for (auto& h : held) h = 0;
        numHeld = 0;
    }

    //==============================================================================
    void Rack::repeatSync() noexcept
    {
        for (int s = 0; s < numSlots; ++s)
        {
            auto& m = modules[s];
            const bool playsLive = s < maxModules ? target < 0 : target == s - maxModules;
            if (numHeld == 0 || ! m.isActive() || ! m.repeatOn() || ! playsLive)
            {
                m.clock.running = false;
                continue;
            }
            if (! m.clock.running)
            {
                m.clock.running = true;
                m.clock.countdown = repeatInterval (m);     // the first re-strike one division later
            }
        }
    }

    void Rack::repeatTick (int s) noexcept
    {
        auto& m = modules[s];
        m.clock.countdown += repeatInterval (m);           // js repTick re-arms first (the tempo now)
        for (int i = 0; i < numHeld; ++i)
        {
            const int key = heldOrder[i];
            // rolling a keyswitch would re-select the articulation, not play a note
            if (m.isKeyswitch (key) || ! m.accepts (key))
                continue;
            m.noteOff (key);
            m.noteOn (key, heldVel[key]);
            m.clock.times[m.clock.strikes & (strikeLog - 1)] = clock + chunkPos;
            ++m.clock.strikes;
        }
    }

    void Rack::handle (const Event& e) noexcept
    {
        if (e.size < 1)
            return;
        const int type = e.data[0] & 0xF0;
        const int d1 = e.size > 1 ? (e.data[1] & 0x7F) : 0;
        const int d2 = e.size > 2 ? (e.data[2] & 0x7F) : 0;
        switch (type)
        {
            case 0x90:
                if (e.size >= 3)
                {
                    if (d2 > 0) noteOn (d1, d2);
                    else noteOff (d1);
                }
                break;
            case 0x80: if (e.size >= 3) noteOff (d1); break;
            case 0xE0: if (e.size >= 3) setWheel (d1 | (d2 << 7)); break;
            case 0xB0:
                if (e.size >= 3)
                {
                    if (d1 == 64) setSustain (d2 >= 64);
                    else if (d1 == 120 || d1 == 123) allNotesOff();
                }
                break;
            default: break;
        }
    }

    void Rack::renderInstruments (int from, int to) noexcept
    {
        const int len = to - from;
        if (len <= 0)
            return;
        // GM: one FluidSynth pass for every channel, into each module's buffers
        float* left[gm::maxSlots];
        float* right[gm::maxSlots];
        for (int s = 0; s < gm::maxSlots; ++s)
        {
            left[s] = (s < numSlots ? modules[s].bufferL() : sinkL) + from;
            right[s] = (s < numSlots ? modules[s].bufferR() : sinkR) + from;
        }
        gm.render (left, right, len);
        for (auto& m : modules)
            m.renderEngines (from, to);
    }

    void Rack::render (const Event* events, int numEvents, float* outL, float* outR, int n) noexcept
    {
        n = clampv (n, 0, maxChunk);
        for (auto& m : modules)
            m.clear (n);
        for (float* b : { dryL, dryR, revL, revR, delL, delR })
            juce::FloatVectorOperations::clear (b, n);

       #if JAMRACK_WITH_LOOPER
        // the looper's own notes for its tracks' instruments (BAND): dispatched at their frame
        RackGuest::TrackNote trackNotes[maxTrackNotes];
        const int numTrackNotes = guest != nullptr ? clampv (guest->trackNotes (n, trackNotes, maxTrackNotes), 0, maxTrackNotes) : 0;
        int ti = 0;
        const auto playTrackNotes = [&] (int upTo)
        {
            while (ti < numTrackNotes && clampv (trackNotes[ti].offset, 0, n) <= upTo)
            {
                const auto& t = trackNotes[ti++];
                if (t.track < 0 || t.track >= numTracks)
                    continue;
                auto& m = modules[maxModules + t.track];
                if (! m.isActive())
                    continue;
                if (t.velocity > 0) m.noteOn (clampv (t.key, 0, 127), clampv (t.velocity, 1, 127));
                else m.noteOff (clampv (t.key, 0, 127));
            }
        };
        playTrackNotes (0);
       #endif

        int cur = 0, ei = 0;
        while (cur < n)
        {
            int next = n;
            if (ei < numEvents)
                next = juce::jmin (next, clampv (events[ei].offset, cur, n));
           #if JAMRACK_WITH_LOOPER
            if (ti < numTrackNotes)
                next = juce::jmin (next, clampv (trackNotes[ti].offset, cur, n));
           #endif
            for (const auto& m : modules)
                if (m.clock.running)
                    next = juce::jmin (next, cur + (int) std::ceil (std::fmax (0.0, m.clock.countdown)));
            renderInstruments (cur, next);
            for (auto& m : modules)
                if (m.clock.running)
                    m.clock.countdown -= (double) (next - cur);
            cur = next;
            chunkPos = cur;
            if (cur >= n)
                break;
            while (ei < numEvents && clampv (events[ei].offset, 0, n) <= cur)
                handle (events[ei++]);
           #if JAMRACK_WITH_LOOPER
            playTrackNotes (cur);
           #endif
            for (int s = 0; s < numSlots; ++s)
                for (int guard = 0; modules[s].clock.running && modules[s].clock.countdown <= 0.0 && guard < 64; ++guard)
                    repeatTick (s);
        }
        while (ei < numEvents)          // events stamped at n (none expected): handled at the end
            handle (events[ei++]);

        int voices = 0;
        for (int s = 0; s < maxModules; ++s)
        {
            auto& m = modules[s];
            if (! m.processChain (n, dryL, dryR, revL, revR, delL, delR))
            {
                meters.voices[s].store (0, std::memory_order_relaxed);
                meters.peakDb[s].store (-200.0f, std::memory_order_relaxed);
                continue;
            }
            const int v = m.activeVoices();
            voices += v;
            const float peak = m.lastPeak();
            meters.voices[s].store (v, std::memory_order_relaxed);
            meters.peakDb[s].store (peak > 0.0f ? 20.0f * std::log10 (peak) : -200.0f, std::memory_order_relaxed);
        }
       #if JAMRACK_WITH_LOOPER
        // the looper tracks' instruments: their chain into the track's input (dry only: the
        // sends belong to the track mixer), then the looper adds its tracks to the buses
        {
            float* tl[numTracks];
            float* tr[numTracks];
            for (int k = 0; k < numTracks; ++k)
            {
                const int s = maxModules + k;
                auto& m = modules[s];
                tl[k] = trackL[k];
                tr[k] = trackR[k];
                juce::FloatVectorOperations::clear (trackL[k], n);
                juce::FloatVectorOperations::clear (trackR[k], n);
                if (! m.processChain (n, trackL[k], trackR[k], discardL, discardR, discardL, discardR))
                {
                    meters.voices[s].store (0, std::memory_order_relaxed);
                    meters.peakDb[s].store (-200.0f, std::memory_order_relaxed);
                    continue;
                }
                const int v = m.activeVoices();
                voices += v;
                const float peak = m.lastPeak();
                meters.voices[s].store (v, std::memory_order_relaxed);
                meters.peakDb[s].store (peak > 0.0f ? 20.0f * std::log10 (peak) : -200.0f, std::memory_order_relaxed);
            }
            if (guest != nullptr)
                guest->mix (tl, tr, n, dryL, dryR, revL, revR, delL, delR);
        }
       #endif
        voices += gm.activeVoices();
        meters.totalVoices.store (voices, std::memory_order_relaxed);

        master.process (dryL, dryR, revL, revR, delL, delR, outL, outR, n);
        clock += n;
        float outPeak = 0.0f;
        for (int i = 0; i < n; ++i)
            outPeak = juce::jmax (outPeak, std::abs (outL[i]), std::abs (outR[i]));
        meters.outPeakDb.store (outPeak > 0.0f ? 20.0f * std::log10 (outPeak) : -200.0f, std::memory_order_relaxed);
    }

    bool Rack::isSilent() const noexcept
    {
       #if JAMRACK_WITH_LOOPER
        if (guest != nullptr && ! guest->isSilent())
            return false;
       #endif
        for (const auto& m : modules)
            if (m.activeVoices() > 0 || m.lastPeak() > 0.0f)
                return false;
        return gm.activeVoices() == 0 && master.isQuiet();
    }
}
