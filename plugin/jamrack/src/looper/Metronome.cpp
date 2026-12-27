#include "Metronome.h"

#include <cmath>
#include <cstring>

namespace jamrack::looper
{
    namespace
    {
        double polyBlep (double t, double dt) noexcept
        {
            if (t < dt)
            {
                t /= dt;
                return t + t - t * t - 1.0;
            }
            if (t > 1.0 - dt)
            {
                t = (t - 1.0) / dt;
                return t * t + t + t + 1.0;
            }
            return 0.0;
        }
    }

    void ClickVoice::prepare (double sampleRate) noexcept
    {
        sr = sampleRate > 0 ? sampleRate : 48000.0;
        rampEnd = (long long) std::llround (0.001 * sr);
        decayEnd = (long long) std::llround (0.050 * sr);
        stopAt = (long long) std::llround (0.070 * sr);
        active = false;
    }

    void ClickVoice::start (bool isAccent) noexcept
    {
        accent = isAccent;
        active = true;
        age = 0;
        phase = 0.0;
        inc = (accent ? 1900.0 : 1300.0) / sr;
        peak = accent ? 0.5 : 0.32;
        env = 0.0;
        // exponentialRampToValueAtTime (0.001, t + 0.05) from the peak at t + 0.001
        decayK = std::pow (0.001 / peak, 1.0 / (double) (decayEnd - rampEnd));
    }

    void ClickVoice::render (float* out, int n, float gain) noexcept
    {
        for (int i = 0; i < n && active; ++i)
        {
            if (age < rampEnd)
                env = peak * (double) age / (double) rampEnd;
            else if (age == rampEnd)
                env = peak;
            else if (age <= decayEnd)
                env *= decayK;
            else if (age < stopAt)
                env = 0.001;
            else
            {
                active = false;
                break;
            }
            double v = phase < 0.5 ? 1.0 : -1.0;
            v += polyBlep (phase, inc);
            double p2 = phase + 0.5;
            if (p2 >= 1.0)
                p2 -= 1.0;
            v -= polyBlep (p2, inc);
            out[i] += (float) (gain * env * v);
            phase += inc;
            if (phase >= 1.0)
                phase -= 1.0;
            ++age;
        }
    }

    long long Metronome::beatFrames (double bpm, double sampleRate) noexcept
    {
        if (! (bpm > 0.0) || ! (sampleRate > 0.0))
            return 0;
        return (long long) std::floor (60.0 / bpm * sampleRate + 0.5);    // Math.round, as the web's setSync
    }

    int Metronome::render (float* outL, float* outR, int n, bool audible, float gain) noexcept
    {
        constexpr int maxSpan = 512;
        float mono[maxSpan];
        int beats = 0;
        for (int done = 0; done < n;)
        {
            const int len = n - done < maxSpan ? n - done : maxSpan;
            std::memset (mono, 0, sizeof (float) * (size_t) len);
            int from = 0;
            for (int s = 0; s < len; ++s)
            {
                const int b = beatAt (clock + s);
                if (b < 0)
                    continue;
                ++beats;
                if (! audible)
                    continue;
                voice.render (mono + from, s - from, gain);
                from = s;
                voice.start (b == 0);
            }
            voice.render (mono + from, len - from, gain);
            for (int s = 0; s < len; ++s)
            {
                outL[done + s] += mono[s];
                outR[done + s] += mono[s];
            }
            clock += len;
            done += len;
        }
        return beats;
    }
}
