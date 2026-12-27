#include "SfzPlayer.h"

#include <cmath>

namespace jamrack::sfz
{
    namespace
    {
        constexpr double pi = 3.14159265358979323846;
        constexpr int controlRate = 16;

        template <class T> T clampv (T v, T lo, T hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }

        /** 4-point, 3rd-order Hermite between x[i] and x[i + 1] at fraction f; indices clamped. */
        inline float hermite (const float* x, long long length, long long i, double f) noexcept
        {
            const auto at = [x, length] (long long k) { return x[k < 0 ? 0 : (k >= length ? length - 1 : k)]; };
            const double xm1 = at (i - 1), x0 = at (i), x1 = at (i + 1), x2 = at (i + 2);
            const double c1 = 0.5 * (x1 - xm1);
            const double c2 = xm1 - 2.5 * x0 + 2.0 * x1 - 0.5 * x2;
            const double c3 = 0.5 * (x2 - xm1) + 1.5 * (x0 - x1);
            return (float) (((c3 * f + c2) * f + c1) * f + x0);
        }

        /** RBJ cookbook biquad (the shapes of a Web Audio BiquadFilterNode). */
        template <class B>
        void designBiquad (B& bq, Region::Filter type, double fc, double q, double gainDb, double sr) noexcept
        {
            fc = clampv (fc, 10.0, 0.49 * sr);
            q = std::fmax (1e-4, q);
            const double w = 2.0 * pi * fc / sr, cw = std::cos (w), sw = std::sin (w);
            const double alpha = sw / (2.0 * q);
            const double A = std::pow (10.0, gainDb / 40.0);
            double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
            switch (type)
            {
                case Region::Filter::highpass:
                    b0 = (1 + cw) / 2; b1 = -(1 + cw); b2 = (1 + cw) / 2; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
                case Region::Filter::bandpass:
                    b0 = alpha; b1 = 0; b2 = -alpha; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
                case Region::Filter::notch:
                    b0 = 1; b1 = -2 * cw; b2 = 1; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
                case Region::Filter::allpass:
                    b0 = 1 - alpha; b1 = -2 * cw; b2 = 1 + alpha; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
                case Region::Filter::peaking:
                    b0 = 1 + alpha * A; b1 = -2 * cw; b2 = 1 - alpha * A; a0 = 1 + alpha / A; a1 = -2 * cw; a2 = 1 - alpha / A; break;
                case Region::Filter::lowshelf:
                case Region::Filter::highshelf:
                {
                    const double s2 = 2.0 * std::sqrt (A) * alpha;
                    const double sign = type == Region::Filter::lowshelf ? 1.0 : -1.0;
                    b0 = A * ((A + 1) - sign * (A - 1) * cw + s2);
                    b1 = sign * 2 * A * ((A - 1) - sign * (A + 1) * cw);
                    b2 = A * ((A + 1) - sign * (A - 1) * cw - s2);
                    a0 = (A + 1) + sign * (A - 1) * cw + s2;
                    a1 = -sign * 2 * ((A - 1) + sign * (A + 1) * cw);
                    a2 = (A + 1) + sign * (A - 1) * cw - s2;
                    break;
                }
                case Region::Filter::lowpass:
                default:
                    b0 = (1 - cw) / 2; b1 = 1 - cw; b2 = (1 - cw) / 2; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
            }
            bq.b0 = b0 / a0; bq.b1 = b1 / a0; bq.b2 = b2 / a0; bq.a1 = a1 / a0; bq.a2 = a2 / a0;
        }
    }

    void Player::prepare (double rate) noexcept
    {
        hostRate = rate > 0 ? rate : 48000.0;
        bendCoef = 1.0 - std::exp (-(double) controlRate / (0.01 * hostRate));
        reset();
    }

    void Player::reset() noexcept
    {
        for (auto& v : voices)
            v = Voice();
        seq.reset();
        sustainDown = false;
        for (auto& s : sustained) s = false;
    }

    void Player::setBank (const Bank* b) noexcept
    {
        if (b == bank)
            return;
        bank = b;
        seq.reset();     // js setInstrument: allNotesOff (true) + seq.reset; the choke is the caller's (Rack)
    }

    bool Player::isKeyswitchNote (int note) const noexcept
    {
        return ready() && isKeyswitch (bank->inst, note);
    }

    double Player::nextRandom() noexcept
    {
        rng ^= rng >> 12; rng ^= rng << 25; rng ^= rng >> 27;
        return (double) ((rng * 2685821657736338717ull) >> 11) * (1.0 / 9007199254740992.0);
    }

    int Player::activeVoices() const noexcept
    {
        int n = 0;
        for (const auto& v : voices)
            if (v.stage != Stage::idle)
                ++n;
        return n;
    }

    bool Player::usesBank (const Bank* b) const noexcept
    {
        for (const auto& v : voices)
            if (v.stage != Stage::idle && v.bank == b)
                return true;
        return false;
    }

    Player::Voice* Player::allocate() noexcept
    {
        for (auto& v : voices)
            if (v.stage == Stage::idle)
                return &v;
        Voice* best = nullptr;
        for (auto& v : voices)
            if (v.released && (best == nullptr || v.age < best->age))
                best = &v;
        if (best == nullptr)
            for (auto& v : voices)
                if (best == nullptr || v.age < best->age)
                    best = &v;
        return best;
    }

    void Player::startVoice (Voice& v, const Region& r, int note, int velocity) noexcept
    {
        const Sample& s = bank->samples[(size_t) r.sampleIndex];
        v = Voice();
        v.bank = bank;
        v.region = &r;
        v.sample = &s;
        v.note = note;
        v.age = ++ageCounter;
        v.baseInc = pitchRatio (r, note) * s.rate / hostRate;
        v.bendCents = bendTarget;

        // looping: frames of the file (js voice.js wantsLoop)
        using L = Region::Loop;
        const bool wantsLoop = r.loopKind == L::continuous || r.loopKind == L::sustain
                            || (r.loopKind == L::unset && s.hasLoop);
        if (wantsLoop)
        {
            const bool hasLs = r.hasLoopStart || s.hasLoop, hasLe = r.hasLoopEnd || s.hasLoop;
            const double ls = r.hasLoopStart ? r.loopStart : (double) s.loopStart;
            const double le = r.hasLoopEnd ? r.loopEnd : (double) s.loopEnd;
            if (hasLs && hasLe && le > ls && ls >= 0 && le <= (double) s.length)
            {
                v.loopOn = true;
                v.loopStart = ls;
                v.loopEnd = le;
            }
        }
        v.loopSustain = r.loopKind == L::sustain;
        v.oneShot = r.loopKind == L::oneShot;
        v.pos = clampv (r.offset, 0.0, (double) (s.length > 1 ? s.length - 1 : 0));

        // amp envelope: wait (region delay), ampeg delay (silent), linear attack, hold,
        // exponential decay to the sustain (setTargetAtTime decay / 3)
        v.peak = regionGain (r, velocity);
        const Envelope& eg = r.ampeg;
        v.waitLeft = (long long) std::llround (std::fmax (0.0, r.delay) * hostRate);
        v.stageLeft = (long long) std::llround (std::fmax (0.0, eg.delay) * hostRate);
        const double a = std::fmax (0.0005, eg.attack);
        v.attackStep = v.peak / (a * hostRate);
        v.sustainLevel = eg.sustain < 0.999 ? v.peak * clampv (eg.sustain, 0.0, 1.0) : v.peak;
        v.decayCoef = eg.sustain < 0.999 ? std::exp (-1.0 / (std::fmax (0.01, eg.decay / 3.0) * hostRate)) : 0.0;
        v.level = 0.0;
        v.stage = v.waitLeft > 0 ? Stage::wait : Stage::delay;

        // optional per-region filter (cutoff in Hz, resonance in dB)
        if (r.hasCutoff && r.cutoff > 0)
        {
            v.filtered = true;
            double q = std::fmax (0.0001, std::pow (10.0, r.resonance / 20.0));
            if (r.filterKind == Region::Filter::lowpass || r.filterKind == Region::Filter::highpass)
                q = std::pow (10.0, q / 20.0);     // as the web: BiquadFilterNode reads a low/high-pass Q in dB
            designBiquad (v.filter, r.filterKind, std::fmin (r.cutoff, hostRate / 2.0 - 100.0), q, 0.0, hostRate);
        }

        // pan: StereoPannerNode laws (mono source: equal power; stereo source: balance)
        if (r.pan != 0)
        {
            v.panned = true;
            const double p = clampv (r.pan / 100.0, -1.0, 1.0);
            if (! s.stereo())
            {
                const double x = (p + 1.0) * 0.5;
                v.gainL = (float) std::cos (x * pi * 0.5);
                v.gainR = (float) std::sin (x * pi * 0.5);
            }
            else if (p <= 0)
            {
                const double x = p + 1.0;
                v.gainL = 1.0f;
                v.crossL = (float) std::cos (x * pi * 0.5);
                v.gainR = (float) std::sin (x * pi * 0.5);
                v.crossR = 0.0f;
            }
            else
            {
                v.gainL = (float) std::cos (p * pi * 0.5);
                v.crossL = 0.0f;
                v.gainR = 1.0f;
                v.crossR = (float) std::sin (p * pi * 0.5);
            }
        }
    }

    void Player::releaseVoice (Voice& v, double forced) noexcept
    {
        if (v.stage == Stage::idle || v.released)
            return;
        if (v.oneShot && forced < 0)
            return;              // one_shot plays to its end: whole drum hits
        v.released = true;
        const double r = std::fmax (0.02, forced >= 0 ? forced : v.region->ampeg.release);
        v.releaseCoef = std::exp (-1.0 / ((r / 4.0) * hostRate));
        v.stopLeft = (long long) ((r + 0.05) * hostRate);
        if (v.stage == Stage::wait)
            v.stage = Stage::idle;   // never started
        else
            v.stage = Stage::release;
        if (v.loopSustain)
            v.loopOn = false;        // loop_sustain leaves the loop and plays the tail out
    }

    void Player::chokeVoice (Voice& v, bool fast) noexcept
    {
        if (v.stage == Stage::idle)
            return;
        if (! fast)
        {
            releaseVoice (v, -1.0);
            return;
        }
        v.released = true;
        v.releaseCoef = std::exp (-1.0 / (0.004 * hostRate));
        v.stopLeft = (long long) (0.03 * hostRate);
        v.stage = v.stage == Stage::wait ? Stage::idle : Stage::release;
    }

    void Player::choke (int group) noexcept
    {
        for (auto& v : voices)
            if (v.stage != Stage::idle && v.chokeMember && v.region->offBy == group)
            {
                chokeVoice (v, ! v.region->offModeNormal);
                v.chokeMember = false;
            }
    }

    //==============================================================================
    void Player::noteOn (int note, int velocity) noexcept
    {
        if (! ready() || note < 0 || note > 127)
            return;
        const Instrument& inst = bank->inst;
        if (isKeyswitch (inst, note))
        {
            seq.hasKeyswitch = true;
            seq.lastKeyswitch = note;
            return;
        }
        constexpr int maxLayers = 16;
        int idx[maxLayers];
        const int n = matchRegions (inst, note, velocity, seq, false, nextRandom(), idx, maxLayers);
        if (n == 0)
            return;

        Voice* fresh[maxLayers];
        int created = 0;
        for (int k = 0; k < n; ++k)
        {
            const Region& r = inst.regions[(size_t) idx[k]];
            if (r.group != 0)
                choke (r.group);                 // a closed hi-hat silences the open one
            Voice* v = allocate();
            if (v == nullptr)
                continue;
            if (v->stage != Stage::idle)
                v->stage = Stage::idle;          // stolen
            startVoice (*v, r, note, velocity);
            v->chokeMember = r.offBy != 0;
            fresh[created++] = v;
        }
        if (created == 0)
            return;
        // the same note struck again: its previous voices are released
        for (auto& v : voices)
        {
            if (! v.inNote || v.note != note)
                continue;
            v.inNote = false;
            releaseVoice (v, -1.0);
        }
        for (int k = 0; k < created; ++k)
            fresh[k]->inNote = true;
    }

    void Player::noteOff (int note) noexcept
    {
        if (note < 0 || note > 127)
            return;
        if (sustainDown)
        {
            sustained[note] = true;              // the pedal holds SFZ notes like the others
            return;
        }
        for (auto& v : voices)
        {
            if (! v.inNote || v.note != note)
                continue;
            v.inNote = false;
            releaseVoice (v, -1.0);
        }
        // release-triggered regions (key noise, pedal samples)
        if (! ready())
            return;
        constexpr int maxLayers = 16;
        int idx[maxLayers];
        const int n = matchRegions (bank->inst, note, 64, seq, true, nextRandom(), idx, maxLayers);
        for (int k = 0; k < n; ++k)
            if (Voice* v = allocate())
            {
                v->stage = Stage::idle;
                startVoice (*v, bank->inst.regions[(size_t) idx[k]], note, 64);
            }
    }

    void Player::setSustain (bool down) noexcept
    {
        sustainDown = down;
        if (down)
            return;
        for (int note = 0; note < 128; ++note)
            if (sustained[note])
            {
                sustained[note] = false;
                noteOff (note);
            }
    }

    void Player::allNotesOff (bool immediate) noexcept
    {
        for (auto& v : voices)
        {
            if (v.stage == Stage::idle)
                continue;
            if (v.inNote)
            {
                v.inNote = false;
                if (immediate) chokeVoice (v, true);
                else releaseVoice (v, 0.06);
            }
            else if (immediate)
            {
                chokeVoice (v, true);
            }
            if (immediate)
                v.chokeMember = false;
        }
        for (auto& s : sustained) s = false;
        sustainDown = false;
    }

    //==============================================================================
    void Player::renderVoice (Voice& v, float* left, float* right, int n) noexcept
    {
        const Sample& s = *v.sample;
        const float* srcL = s.left.data();
        const float* srcR = s.stereo() ? s.right.data() : nullptr;
        const long long len = s.length;
        double ratio = std::pow (2.0, v.bendCents / 1200.0);
        int ctl = 0;

        for (int i = 0; i < n; ++i)
        {
            if (v.stage == Stage::wait)
            {
                if (--v.waitLeft <= 0)
                    v.stage = Stage::delay;
                continue;
            }
            if (ctl-- <= 0)
            {
                v.bendCents += (bendTarget - v.bendCents) * bendCoef;
                ratio = std::pow (2.0, v.bendCents / 1200.0);
                ctl = controlRate - 1;
            }

            // envelope
            switch (v.stage)
            {
                case Stage::delay:
                    if (v.stageLeft-- <= 0)
                        v.stage = Stage::attack;
                    break;
                case Stage::attack:
                    v.level += v.attackStep;
                    if (v.level >= v.peak)
                    {
                        v.level = v.peak;
                        v.stageLeft = (long long) std::llround (std::fmax (0.0, v.region->ampeg.hold) * hostRate);
                        v.stage = v.stageLeft > 0 ? Stage::hold : Stage::decay;
                    }
                    break;
                case Stage::hold:
                    if (--v.stageLeft <= 0)
                        v.stage = Stage::decay;
                    break;
                case Stage::decay:
                    v.level = v.sustainLevel + (v.level - v.sustainLevel) * v.decayCoef;
                    break;
                case Stage::release:
                    v.level *= v.releaseCoef;
                    if (--v.stopLeft <= 0)
                    {
                        v.fadeStep = v.level / (0.003 * hostRate);
                        v.stage = Stage::fade;
                    }
                    break;
                case Stage::fade:
                    v.level -= v.fadeStep;
                    if (v.level <= 0.0) { v.level = 0.0; v.stage = Stage::idle; }
                    break;
                default:
                    break;
            }
            if (v.stage == Stage::idle)
                break;

            // the sample at pos
            const long long ip = (long long) v.pos;
            const double f = v.pos - (double) ip;
            float l = hermite (srcL, len, ip, f);
            float r = srcR != nullptr ? hermite (srcR, len, ip, f) : l;
            if (v.filtered)
            {
                l = (float) v.filter.process (0, l);
                r = srcR != nullptr ? (float) v.filter.process (1, r) : l;
            }
            const float g = (float) v.level;
            if (v.panned)
            {
                if (srcR == nullptr)
                {
                    left[i] += l * v.gainL * g;
                    right[i] += l * v.gainR * g;
                }
                else
                {
                    left[i] += (l * v.gainL + r * v.crossL) * g;
                    right[i] += (r * v.gainR + l * v.crossR) * g;
                }
            }
            else
            {
                left[i] += l * g;
                right[i] += r * g;
            }

            v.pos += v.baseInc * ratio;
            if (v.loopOn)
            {
                if (v.pos >= v.loopEnd)
                    v.pos -= (v.loopEnd - v.loopStart);
            }
            else if (v.pos >= (double) (len - 1))
            {
                v.stage = Stage::idle;            // the sample ran out (js onended)
                break;
            }
        }
        if (v.stage == Stage::idle)
            v = Voice();
    }

    void Player::render (float* left, float* right, int n) noexcept
    {
        for (auto& v : voices)
            if (v.stage != Stage::idle)
                renderVoice (v, left, right, n);
    }
}
