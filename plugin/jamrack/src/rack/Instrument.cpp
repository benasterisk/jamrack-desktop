#include "Instrument.h"

#include <cmath>

namespace jamrack::rack
{
    namespace
    {
        template <class T> T clampv (T v, T lo, T hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }
    }

    InstrumentParams InstrumentParams::forSlot (juce::AudioProcessorValueTreeState& apvts, int s)
    {
        InstrumentParams ip;
        for (int k = 0; k < numSlotParams; ++k)
        {
            ip.p[k] = apvts.getRawParameterValue (slotParamId (s, k));
            jassert (ip.p[k] != nullptr);
        }
        return ip;
    }

    float Instrument::read (int param) const noexcept
    {
        const float v = params.p[param]->load (std::memory_order_relaxed);
        return std::isfinite (v) ? v : 0.0f;
    }

    int Instrument::readInt (int param) const noexcept { return (int) std::lround (read (param)); }
    bool Instrument::readBool (int param) const noexcept { return read (param) >= 0.5f; }
    bool Instrument::isSoloed() const noexcept { return readBool (pSolo); }

    void Instrument::bind (gm::GmHost& host, int gmChannel, const InstrumentParams& ip) noexcept
    {
        gm = &host;
        channel = clampv (gmChannel, 0, gm::maxSlots - 1);
        params = ip;
        for (auto& n : sounding) n = -1;
    }

    void Instrument::prepare (double sampleRate)
    {
        analog.prepare (sampleRate);
        sfz.prepare (sampleRate);
        chain.prepare (sampleRate);
        reset();
    }

    void Instrument::reset() noexcept
    {
        analog.reset();
        sfz.reset();
        for (auto& n : sounding) n = -1;
        clock.running = false;
        sustain = false;
        peak = 0.0f;
        // the chain jumps to its targets (no fade-in of the rack at start)
        ChainTargets t;
        t.cutoff = read (pCutoff);
        t.reso = read (pReso);
        const double v = read (pVolume);
        t.gain = v * v * std::pow (10.0, makeupDb (clampv (readInt (pEngine), 0, 2)) / 20.0);
        t.pan = read (pPan);
        t.audible = active && ! readBool (pMute);
        t.rev = read (pReverb);
        t.del = read (pDelay);
        chain.reset (t);
    }

    //==============================================================================
    void Instrument::beginBlock (bool isActive, int epoch, const sfz::Bank* bank, int wheel14, int bendRangeSemis,
                                 bool anySolo) noexcept
    {
        const bool wasActive = active;
        active = isActive;
        if (epoch != seenEpoch)
        {
            // the owner replaced this instrument's content: cut what it played
            seenEpoch = epoch;
            allNotesOff (true);
            clock.running = false;
        }
        if (wasActive && ! active)
        {
            allNotesOff (true);
            clock.running = false;
        }

        const int engine = clampv (readInt (pEngine), 0, 2);
        if (engine != engineNow)
        {
            allNotesOff (false);     // js changeEngine: audio.allNotesOff()
            engineNow = engine;
        }
        play = readBool (pPlay);
        lo = clampv (readInt (pLowKey), 0, 127);
        hi = clampv (readInt (pHighKey), 0, 127);
        octave = clampv (readInt (pOctave), -3, 3);
        transpose = clampv (readInt (pTranspose), -12, 12);
        repeat = readBool (pRepeat);
        repeatDiv = clampv (readInt (pRepeatDiv), 0, 5);

        const double a = read (pAttack), d = read (pDecay), sus = read (pSustain), rel = read (pRelease);
        const double cut = read (pCutoff), res = read (pReso);

        // ANALOG: the preset's oscillator section + the module's envelope and filter knobs
        synth::Patch patch = synth::preset (clampv (readInt (pPreset), 0, synth::numPresets() - 1));
        patch.a = a;
        patch.d = d;
        patch.s = sus;
        patch.r = rel;
        patch.filterCut = cut;
        patch.filterRes = res;
        analog.setPatch (patch);

        // GM: program (or kit), envelope offsets, bend
        gm->setSound (channel, clampv (readInt (pGmSound), 0, gm::numSounds() - 1));
        gm->setEnvelope (channel, a, d, sus, rel);
        gm->setBend (channel, wheel14, bendRangeSemis);

        // SFZ: the bank its owner loaded for it
        if (bank != sfz.getBank())
        {
            sfz.allNotesOff (true);       // js setSfzPlayer / setInstrument: allNotesOff (true)
            sfz.setBank (bank);
            if (engineNow == engineSfz)
                for (auto& n : sounding) n = -1;
        }

        ChainTargets t;
        t.cutoff = cut;
        t.reso = res;
        const double v = read (pVolume);
        t.gain = v * v * std::pow (10.0, makeupDb (engineNow) / 20.0);
        t.pan = read (pPan);
        t.audible = active && moduleAudible (readBool (pMute), readBool (pSolo), anySolo);
        t.rev = read (pReverb);
        t.del = read (pDelay);
        chain.setTargets (t);
    }

    //==============================================================================
    bool Instrument::isKeyswitch (int key) const noexcept
    {
        return engineNow == engineSfz && sfz.isKeyswitchNote (key);
    }

    bool Instrument::accepts (int key) const noexcept
    {
        if (! play)
            return false;
        // keyswitches select an articulation: they reach the bank whatever the range
        return isKeyswitch (key) || (key >= lo && key <= hi);
    }

    void Instrument::noteOn (int key, int velocity) noexcept
    {
        if (key < 0 || key > 127)
            return;
        const int note = clampv (key + octave * 12 + transpose, 0, 127);
        switch (engineNow)
        {
            case engineAnalog:
                analog.noteOn (key, note, velocity);
                sounding[key] = (signed char) note;
                break;
            case engineGm:
                if (sounding[key] >= 0)
                    gm->noteOff (channel, sounding[key]);
                gm->noteOn (channel, note, velocity);
                sounding[key] = (signed char) note;
                break;
            case engineSfz:
            default:
            {
                // a keyswitch names a fixed key of the bank: octave / transpose must not move it
                const int target = sfz.isKeyswitchNote (key) ? key : note;
                sfz.noteOn (target, velocity);
                sounding[key] = (signed char) target;
                break;
            }
        }
    }

    void Instrument::noteOff (int key) noexcept
    {
        if (key < 0 || key > 127)
            return;
        const int note = sounding[key];
        if (note < 0)
            return;
        sounding[key] = -1;
        switch (engineNow)
        {
            case engineAnalog: analog.noteOff (key); break;
            case engineGm:     gm->noteOff (channel, note); break;
            case engineSfz:
            default:           sfz.noteOff (note); break;
        }
    }

    void Instrument::setWheel (int wheel14, int rangeSemis) noexcept
    {
        const double cents = (clampv (wheel14, 0, 16383) - 8192) / 8192.0 * rangeSemis * 100.0;
        analog.setBendCents (cents);
        sfz.setBendCents (cents);
        gm->setBend (channel, wheel14, rangeSemis);
    }

    void Instrument::setSustain (bool down) noexcept
    {
        sustain = down;
        analog.setSustain (down);
        sfz.setSustain (down);
        gm->setSustain (channel, down);
    }

    void Instrument::allNotesOff (bool fast) noexcept
    {
        analog.allNotesOff (fast);
        sfz.allNotesOff (fast);
        gm->allNotesOff (channel, fast);
        for (auto& n : sounding) n = -1;
        if (sustain)
        {
            // the pedal is still down for the notes to come
            analog.setSustain (true);
            sfz.setSustain (true);
            gm->setSustain (channel, true);
        }
    }

    //==============================================================================
    void Instrument::clear (int n) noexcept
    {
        juce::FloatVectorOperations::clear (bufL, n);
        juce::FloatVectorOperations::clear (bufR, n);
    }

    void Instrument::renderEngines (int from, int to) noexcept
    {
        const int len = to - from;
        if (len <= 0)
            return;
        if (! analog.isSilent())
            analog.render (bufL + from, bufR + from, len);
        if (! sfz.isSilent())
            sfz.render (bufL + from, bufR + from, len);
    }

    bool Instrument::processChain (int n, float* dryL, float* dryR, float* revL, float* revR, float* delL, float* delR) noexcept
    {
        float p = 0.0f;
        for (int i = 0; i < n; ++i)
            p = juce::jmax (p, std::abs (bufL[i]), std::abs (bufR[i]));
        peak = p;
        if (! active && analog.isSilent() && sfz.isSilent() && p == 0.0f && chain.isAtRest())
            return false;
        chain.process (bufL, bufR, n, dryL, dryR, revL, revR, delL, delR);
        return true;
    }

    int Instrument::activeVoices() const noexcept
    {
        return engineNow == engineAnalog ? analog.activeVoices() : engineNow == engineSfz ? sfz.activeVoices() : 0;
    }
}
