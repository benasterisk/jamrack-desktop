#include "AnalogSynth.h"

#include <cmath>

namespace jamrack::synth
{
    namespace
    {
        constexpr double pi = 3.14159265358979323846;
        constexpr double twoPi = 2.0 * pi;

        template <class T> T clampv (T v, T lo, T hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }

        /** 2-point PolyBLEP residual of a +2 step at phase 0 (t, dt in cycles). */
        inline double polyBlep (double t, double dt) noexcept
        {
            if (t < dt) { t /= dt; return t + t - t * t - 1.0; }
            if (t > 1.0 - dt) { t = (t - 1.0) / dt; return t * t + t + t + 1.0; }
            return 0.0;
        }

        /** 2-point PolyBLAMP residual of a unit (per sample) slope increase at phase 0:
         *  the integral of the BLEP residual, (1 - tau)^3 / 6 after, (tau + 1)^3 / 6 before. */
        inline double polyBlamp (double t, double dt) noexcept
        {
            if (t < dt) { const double x = 1.0 - t / dt; return x * x * x * (1.0 / 6.0); }
            if (t > 1.0 - dt) { const double x = (t - 1.0) / dt + 1.0; return x * x * x * (1.0 / 6.0); }
            return 0.0;
        }

        inline double wrap (double x) noexcept { return x - std::floor (x); }

        /** One sample of a band-limited oscillator at phase ph (advanced by inc). The
         *  shapes follow Web Audio's: saw and triangle rise through 0 at the start of the
         *  cycle (see initialPhase), square is +1 on the first half. */
        inline double oscillate (Wave w, double& ph, double inc) noexcept
        {
            const double t = ph;
            double v;
            switch (w)
            {
                case Wave::sawtooth:
                    v = 2.0 * t - 1.0 - polyBlep (t, inc);
                    break;
                case Wave::square:
                    v = (t < 0.5 ? 1.0 : -1.0) + polyBlep (t, inc) - polyBlep (wrap (t + 0.5), inc);
                    break;
                case Wave::triangle:
                    v = (t < 0.5 ? 4.0 * t - 1.0 : 3.0 - 4.0 * t)
                      + 8.0 * inc * (polyBlamp (t, inc) - polyBlamp (wrap (t + 0.5), inc));
                    break;
                case Wave::sine:
                    v = std::sin (twoPi * t);
                    break;
                case Wave::off:
                default:
                    v = 0.0;
                    break;
            }
            ph = t + inc;
            if (ph >= 1.0) ph -= 1.0;
            return v;
        }

        /** Phase of each shape where Web Audio's starts (0, rising for saw / triangle). */
        inline double initialPhase (Wave w) noexcept
        {
            switch (w)
            {
                case Wave::sawtooth: return 0.5;    // 2t - 1 = 0
                case Wave::triangle: return 0.25;   // 4t - 1 = 0
                default:             return 0.0;
            }
        }

        /** js/audio/instance.js makeDriveCurve: input clamped to [-1, 1] (WaveShaperNode). */
        inline double driveCurve (double x, double k) noexcept
        {
            x = clampv (x, -1.0, 1.0);
            return ((1.0 + k) * x) / (1.0 + k * std::abs (x));
        }

        /** Low-pass coefficients of a TPT state-variable filter (Simper): fc in Hz. */
        inline void lowpassCoefs (double fc, double qInv, double sr, double& a1, double& a2, double& a3) noexcept
        {
            fc = clampv (fc, 20.0, 0.49 * sr);
            const double g = std::tan (pi * fc / sr);
            a1 = 1.0 / (1.0 + g * (g + qInv));
            a2 = g * a1;
            a3 = g * a2;
        }

        /** Web Audio's lowpass Q is a resonance in dB: linear Q = 10^(Q/20). */
        inline double qInvFromDb (double qDb) noexcept { return 1.0 / std::pow (10.0, qDb / 20.0); }

        /** 40 Hz .. 18 kHz, log (filterCut 0..1), as the web module and voice filters. */
        inline double cutoffHz (double cut) noexcept { return 40.0 * std::pow (18000.0 / 40.0, clampv (cut, 0.0, 1.0)); }
    }

    AnalogSynth::AnalogSynth()
    {
        prepare (48000.0);
    }

    void AnalogSynth::prepare (double sampleRate) noexcept
    {
        sr = sampleRate > 0 ? sampleRate : 48000.0;
        bendCoef = 1.0 - std::exp (-(double) controlRate / (0.01 * sr));
        reset();
    }

    void AnalogSynth::reset() noexcept
    {
        for (auto& v : voices)
            v = Voice();
        sustainPedal = false;
        lastFreq = 0.0;
    }

    //==============================================================================
    int AnalogSynth::activeVoices() const noexcept
    {
        int n = 0;
        for (const auto& v : voices)
            if (v.stage == Stage::attack || v.stage == Stage::decay || v.stage == Stage::release)
                ++n;
        return n;
    }

    bool AnalogSynth::isSilent() const noexcept
    {
        for (const auto& v : voices)
            if (v.stage != Stage::idle)
                return false;
        return true;
    }

    AnalogSynth::Voice* AnalogSynth::allocate() noexcept
    {
        for (auto& v : voices)
            if (v.stage == Stage::idle)
                return &v;
        // every slot busy: take the oldest voice already fading out, else the oldest of all
        Voice* best = nullptr;
        for (auto& v : voices)
            if (v.stage == Stage::kill && (best == nullptr || v.age < best->age))
                best = &v;
        if (best == nullptr)
            for (auto& v : voices)
                if (best == nullptr || v.age < best->age)
                    best = &v;
        return best;
    }

    void AnalogSynth::startVoice (Voice& v, int key, int note, int velocity) noexcept
    {
        const Patch& p = patch;
        v = Voice();
        v.p = p;
        v.key = key;
        v.note = note;
        v.held = true;
        v.age = ++ageCounter;
        v.freq = 440.0 * std::pow (2.0, (note - 69) / 12.0);

        // ---- level: js _buildAnalogVoice peak (stacked oscillators lower it)
        v.uni = clampv ((int) std::lround ((double) p.unison), 1, maxUnison);
        const bool hasOsc2 = p.osc2 != Wave::off;
        const bool hasSub = p.sub > 0;
        const int stack = v.uni + (hasOsc2 ? 1 : 0) + (hasSub ? 1 : 0);
        const double vel = clampv (velocity, 1, 127) / 127.0;
        v.peak = std::pow (vel, 1.5) * 0.18 / std::sqrt (std::fmax (1.0, stack / 2.0)) * p.level;

        // ---- oscillator 1: unison stack, detune symmetric around the note
        const double maxCents = 4.0 + p.uniDetune * 46.0;
        const double width = clampv (p.uniSpread, 0.0, 1.0);
        v.panned = v.uni > 1 && width > 0;
        for (int i = 0; i < v.uni; ++i)
        {
            const double pos = v.uni == 1 ? 0.0 : (double) i / (v.uni - 1) * 2.0 - 1.0;
            v.cents[i] = pos * maxCents + (v.uni > 1 ? 0.0 : p.detune / 2.0);
            // StereoPannerNode, mono input: equal-power gains
            const double theta = (pos * width + 1.0) * 0.25 * pi;
            v.panL[i] = (float) std::cos (theta);
            v.panR[i] = (float) std::sin (theta);
            v.ph[i] = initialPhase (p.wave);
        }

        // ---- oscillator 2 and sub
        v.osc2Gain = hasOsc2 ? clampv (p.osc2Mix, 0.0, 1.0) : 0.0;
        v.ph2 = initialPhase (p.osc2);
        v.subGain = hasSub ? clampv (p.sub, 0.0, 1.0) * 0.9 : 0.0;
        v.phSub = initialPhase (p.subWave == Wave::square ? Wave::square : Wave::sine);

        // ---- drive
        const double drive = clampv (p.drive, 0.0, 1.0);
        v.useDrive = drive > 0;
        v.driveK = std::round (drive * 40.0) / 40.0 * 60.0;   // the curve cache's 0.025 steps
        v.driveTrim = 1.0 / (1.0 + drive * 2.2);

        // ---- voice filter + envelope (only when something moves it, as in JS)
        v.useFilter = p.fEnvAmt > 0 || (p.lfoAmt > 0 && p.lfoTarget == LfoTarget::filter);
        if (v.useFilter)
        {
            v.qInv = qInvFromDb (0.5 + std::pow (clampv (p.filterRes, 0.0, 1.0), 2.0) * 22.0);
            v.fBase = cutoffHz (p.filterCut);
            const double amt = clampv (p.fEnvAmt, 0.0, 1.0);
            v.fTop = std::fmin (18000.0, v.fBase * std::pow (2.0, amt * 5.0));
            v.fSus = v.fBase + (v.fTop - v.fBase) * clampv (p.fSustain, 0.0, 1.0);
            v.fAttackLen = std::fmax (0.001, p.fAttack) * sr;
            v.fAttackLeft = v.fAttackLen;
            v.fEnv = v.fBase;
            v.fDecayCoef = std::exp (-(double) controlRate / (std::fmax (0.01, p.fDecay) / 3.0 * sr));
        }

        // ---- LFO
        v.lfoAmt = clampv (p.lfoAmt, 0.0, 1.0);
        v.lfoInc = clampv (p.lfoRate, 0.05, 40.0) / sr;
        v.lfoTarget = p.lfoTarget;

        // ---- glide from the previous note (instance-wide in the JavaScript)
        if (p.glide > 0 && lastFreq > 0)
        {
            v.glideSemis0 = 12.0 * std::log2 (lastFreq / v.freq);
            v.glideLen = p.glide * sr;
            v.glideLeft = v.glideLen;
        }
        lastFreq = v.freq;

        // ---- amp envelope: linear attack to the peak, then towards peak x s
        const double a = std::fmax (0.001, p.a);
        v.attackStep = v.peak / (a * sr);
        v.sustainLevel = p.s < 0.999 ? v.peak * clampv (p.s, 0.0, 1.0) : v.peak;
        v.decayCoef = std::exp (-1.0 / (std::fmax (0.015, p.d / 3.0) * sr));
        v.env = 0.0;
        v.stage = Stage::attack;

        // the bend as it is now (the oscillators start detuned by it)
        v.bendCents = bendTarget;
        v.ctlLeft = 0;
    }

    void AnalogSynth::releaseVoice (Voice& v, double forcedRelease) noexcept
    {
        if (v.stage == Stage::idle || v.stage == Stage::release || v.stage == Stage::kill)
            return;
        v.held = false;
        v.sustained = false;
        // the module's release as it is NOW (js _release reads this.s.adsr.r)
        const double r = forcedRelease >= 0 ? forcedRelease : std::fmax (0.02, patch.r);
        v.releaseCoef = std::exp (-1.0 / (std::fmax (0.008, r / 4.0) * sr));
        v.releaseLeft = (long long) ((r + 0.1) * sr);
        v.stage = Stage::release;
    }

    void AnalogSynth::killVoice (Voice& v) noexcept
    {
        if (v.stage == Stage::idle || v.stage == Stage::kill)
            return;
        v.held = false;
        v.sustained = false;
        v.killStep = std::fmax (v.env, 1e-9) / (0.006 * sr);
        v.stage = Stage::kill;
    }

    void AnalogSynth::stealIfNeeded (const Voice* fresh) noexcept
    {
        // js _stealIfNeeded: least audible first (release tails, then the pedal's
        // oldest, then the oldest held key), never the note just started
        while (activeVoices() > maxVoices)
        {
            Voice* pick = nullptr;
            for (auto& v : voices)
                if (&v != fresh && v.stage == Stage::release && (pick == nullptr || v.age < pick->age))
                    pick = &v;
            if (pick == nullptr)
                for (auto& v : voices)
                    if (&v != fresh && v.sustained && (v.stage == Stage::attack || v.stage == Stage::decay)
                        && (pick == nullptr || v.age < pick->age))
                        pick = &v;
            if (pick == nullptr)
                for (auto& v : voices)
                    if (&v != fresh && (v.stage == Stage::attack || v.stage == Stage::decay)
                        && (pick == nullptr || v.age < pick->age))
                        pick = &v;
            if (pick == nullptr)
                return;
            killVoice (*pick);
        }
    }

    //==============================================================================
    void AnalogSynth::noteOn (int key, int note, int velocity) noexcept
    {
        if (key < 0 || key > 127 || note < 0 || note > 127)
            return;
        if (velocity <= 0)
        {
            noteOff (key);
            return;
        }
        // the same key struck again: the previous voice is released quickly (40 ms)
        for (auto& v : voices)
            if (v.key == key && (v.held || v.sustained) && (v.stage == Stage::attack || v.stage == Stage::decay))
                releaseVoice (v, 0.04);

        Voice* v = allocate();
        if (v == nullptr)
            return;
        startVoice (*v, key, note, velocity);
        stealIfNeeded (v);
    }

    void AnalogSynth::noteOff (int key) noexcept
    {
        for (auto& v : voices)
        {
            if (! v.held || v.key != key)
                continue;
            if (v.stage != Stage::attack && v.stage != Stage::decay)
                continue;
            if (sustainPedal)
            {
                v.held = false;
                v.sustained = true;
            }
            else
            {
                releaseVoice (v, -1.0);
            }
        }
    }

    void AnalogSynth::setSustain (bool down) noexcept
    {
        sustainPedal = down;
        if (! down)
            for (auto& v : voices)
                if (v.sustained)
                    releaseVoice (v, -1.0);
    }

    void AnalogSynth::allNotesOff (bool fast) noexcept
    {
        // js allNotesOff: _release (v, 0.06); fast = the 6 ms kill (bypass, SOUND off, engine switch)
        for (auto& v : voices)
        {
            if (fast) killVoice (v);
            else releaseVoice (v, 0.06);
        }
        sustainPedal = false;
    }

    //==============================================================================
    void AnalogSynth::updateControl (Voice& v) noexcept
    {
        const Patch& p = v.p;

        // bend, smoothed like setTargetAtTime(..., 0.01)
        v.bendCents += (bendTarget - v.bendCents) * bendCoef;

        // glide: an exponential frequency ramp = a straight line in semitones
        double glideCents = 0.0;
        if (v.glideLeft > 0)
        {
            glideCents = 100.0 * v.glideSemis0 * (v.glideLeft / v.glideLen);
            v.glideLeft -= controlRate;
        }

        // LFO (sine), one value per control step
        if (v.lfoAmt > 0)
        {
            v.lfoValue = std::sin (twoPi * v.lfoPhase);
            v.lfoPhase = wrap (v.lfoPhase + v.lfoInc * controlRate);
        }
        const double lfoCents = (v.lfoAmt > 0 && v.lfoTarget == LfoTarget::pitch) ? v.lfoAmt * 50.0 * v.lfoValue : 0.0;

        const double cents = v.bendCents + glideCents + lfoCents;
        const double maxInc = 0.45;
        for (int i = 0; i < v.uni; ++i)
            v.inc[i] = std::fmin (maxInc, v.freq * std::pow (2.0, (v.cents[i] + cents) / 1200.0) / sr);
        if (v.osc2Gain > 0)
            v.inc2 = std::fmin (maxInc, v.freq * std::pow (2.0, (p.osc2Semi * 100.0 + cents) / 1200.0) / sr);
        if (v.subGain > 0)
            v.incSub = std::fmin (maxInc, 0.5 * v.freq * std::pow (2.0, cents / 1200.0) / sr);

        // voice filter: linear attack to the top, then towards the sustain (fDecay / 3)
        if (v.useFilter)
        {
            if (v.fAttackLeft > 0)
            {
                v.fEnv = v.fBase + (v.fTop - v.fBase) * (1.0 - v.fAttackLeft / v.fAttackLen);
                v.fAttackLeft -= controlRate;
            }
            else
            {
                v.fEnv = v.fSus + (v.fEnv - v.fSus) * v.fDecayCoef;
            }
            double fc = v.fEnv;
            if (v.lfoAmt > 0 && v.lfoTarget == LfoTarget::filter)
                fc += v.fBase * v.lfoAmt * 1.5 * v.lfoValue;   // in Hz, scaled to the base cutoff
            lowpassCoefs (fc, v.qInv, sr, v.a1, v.a2, v.a3);
        }
    }


    void AnalogSynth::renderVoice (Voice& v, float* left, float* right, int n) noexcept
    {
        const Patch& p = v.p;
        const Wave w1 = p.wave, w2 = p.osc2, wSub = p.subWave == Wave::square ? Wave::square : Wave::sine;
        const bool tremolo = v.lfoAmt > 0 && v.lfoTarget == LfoTarget::volume;

        int i = 0;
        while (i < n && v.stage != Stage::idle)
        {
            if (v.ctlLeft <= 0)
            {
                updateControl (v);
                v.ctlLeft = controlRate;
            }
            const int seg = (n - i) < v.ctlLeft ? (n - i) : v.ctlLeft;
            const double trem = tremolo ? std::fmax (0.0, 1.0 + v.lfoAmt * v.lfoValue) : 1.0;

            for (int k = i; k < i + seg; ++k)
            {
                double l = 0.0, r = 0.0, m = 0.0;
                if (v.panned)
                {
                    for (int u = 0; u < v.uni; ++u)
                    {
                        const double s = oscillate (w1, v.ph[u], v.inc[u]);
                        l += s * v.panL[u];
                        r += s * v.panR[u];
                    }
                }
                else
                {
                    for (int u = 0; u < v.uni; ++u)
                        m += oscillate (w1, v.ph[u], v.inc[u]);
                }
                if (v.osc2Gain > 0)
                    m += v.osc2Gain * oscillate (w2, v.ph2, v.inc2);
                l += m;
                r += m;

                if (v.useDrive)
                {
                    // 2x: the midpoint with the previous input, then the sample, averaged
                    const double yl = 0.5 * (driveCurve (0.5 * (l + v.prevL), v.driveK) + driveCurve (l, v.driveK));
                    const double yr = 0.5 * (driveCurve (0.5 * (r + v.prevR), v.driveK) + driveCurve (r, v.driveK));
                    v.prevL = l;
                    v.prevR = r;
                    l = yl * v.driveTrim;
                    r = yr * v.driveTrim;
                }
                if (v.useFilter)
                {
                    l = v.svfL.process (l, v.a1, v.a2, v.a3);
                    r = v.svfR.process (r, v.a1, v.a2, v.a3);
                }
                if (v.subGain > 0)
                {
                    const double s = v.subGain * oscillate (wSub, v.phSub, v.incSub);
                    l += s;
                    r += s;
                }

                // amp envelope
                switch (v.stage)
                {
                    case Stage::attack:
                        v.env += v.attackStep;
                        if (v.env >= v.peak) { v.env = v.peak; v.stage = Stage::decay; }
                        break;
                    case Stage::decay:
                        v.env = v.sustainLevel + (v.env - v.sustainLevel) * v.decayCoef;
                        break;
                    case Stage::release:
                        v.env *= v.releaseCoef;
                        if (v.env < 1e-6) { v.env = 0.0; v.stage = Stage::idle; }
                        else if (--v.releaseLeft <= 0) { v.killStep = v.env / (0.005 * sr); v.stage = Stage::kill; }
                        break;
                    case Stage::kill:
                        v.env -= v.killStep;
                        if (v.env <= 0.0) { v.env = 0.0; v.stage = Stage::idle; }
                        break;
                    case Stage::idle:
                    default:
                        break;
                }
                const double g = v.env * trem;
                left[k] += (float) (l * g);
                right[k] += (float) (r * g);
                if (v.stage == Stage::idle)
                    break;
            }
            v.ctlLeft -= seg;
            i += seg;
        }
        if (v.stage == Stage::idle)
            v = Voice();
    }

    void AnalogSynth::render (float* left, float* right, int n) noexcept
    {
        for (auto& v : voices)
            if (v.stage != Stage::idle)
                renderVoice (v, left, right, n);
    }
}
