#include "MasterBus.h"

#include <cmath>

namespace jamrack::rack
{
    namespace
    {
        constexpr double pi = 3.14159265358979323846;
        constexpr double limThresholdDb = -1.5, limKneeDb = 3.0, limRatio = 20.0;

        /** Identity below 0.9 (-0.9 dBFS), then a tanh knee that never reaches 1.0. */
        inline double ceiling (double x) noexcept
        {
            const double a = std::abs (x);
            if (a <= 0.9)
                return x;
            const double y = 0.9 + 0.0999 * std::tanh ((a - 0.9) / 0.0999);
            return x < 0 ? -y : y;
        }
    }

    MasterBus::MasterBus() = default;

    MasterBus::~MasterBus()
    {
        delete pendingIR.exchange (nullptr);
        collectGarbage();
    }

    juce::AudioBuffer<float> MasterBus::makeImpulse (double seconds, double sampleRate, juce::uint32 seed)
    {
        // js/audio/engine.js _makeIR: noise with an exponential decay, denser at the start
        const int len = juce::jmax (1, (int) std::floor (sampleRate * seconds));
        juce::AudioBuffer<float> buf (2, len);
        juce::Random random ((juce::int64) seed);
        double power = 0.0;
        for (int ch = 0; ch < 2; ++ch)
        {
            float* d = buf.getWritePointer (ch);
            for (int i = 0; i < len; ++i)
            {
                const double v = (random.nextDouble() * 2.0 - 1.0) * std::pow (1.0 - (double) i / len, 2.8);
                d[i] = (float) v;
                power += v * v;
            }
        }
        // ConvolverNode normalize = true (Web Audio spec, calculateNormalizationScale)
        power = std::sqrt (power / (2.0 * len));
        if (! std::isfinite (power) || power < 0.000125)
            power = 0.000125;
        const double scale = 1.0 / power * 0.00125 * 44100.0 / sampleRate;
        buf.applyGain ((float) scale);
        return buf;
    }

    void MasterBus::prepare (double sampleRate, int block, double reverbSeconds)
    {
        sr = sampleRate > 0 ? sampleRate : 48000.0;
        maxBlock = juce::jlimit (16, 4096, block);

        delete pendingIR.exchange (nullptr);
        irSeconds.store (reverbSeconds);
        irRate = sr;
        reverb.loadImpulseResponse (makeImpulse (reverbSeconds, sr), sr, juce::dsp::Convolution::Stereo::yes,
                                    juce::dsp::Convolution::Trim::no, juce::dsp::Convolution::Normalise::no);
        reverb.prepare ({ sr, (juce::uint32) maxBlock, 2 });   // takes the impulse synchronously

        lineSize = (int) std::ceil (maxDelaySeconds * sr) + 4;
        lineL.assign ((size_t) lineSize, 0.0f);
        lineR.assign ((size_t) lineSize, 0.0f);
        delayCoef = 1.0 - std::exp (-1.0 / (0.05 * sr));
        fbCoef = delayCoef;
        volCoef = 1.0 - std::exp (-1.0 / (0.02 * sr));
        outCoef = 1.0 - std::exp (-1.0 / (0.01 * sr));
        limAttack = std::exp (-1.0 / (0.003 * sr));
        limRelease = std::exp (-1.0 / (0.25 * sr));

        // BiquadFilter low-pass at 3.8 kHz, Q = 1 dB (the delay's tone)
        {
            const double w = 2.0 * pi * 3800.0 / sr, cw = std::cos (w), sw = std::sin (w);
            const double q = std::pow (10.0, 1.0 / 20.0);
            const double alpha = sw / (2.0 * q), a0 = 1.0 + alpha;
            lpB0 = (1.0 - cw) / 2.0 / a0;
            lpB1 = (1.0 - cw) / a0;
            lpB2 = lpB0;
            lpA1 = -2.0 * cw / a0;
            lpA2 = (1.0 - alpha) / a0;
        }
        reset();
    }

    void MasterBus::reset() noexcept
    {
        reverb.reset();
        std::fill (lineL.begin(), lineL.end(), 0.0f);
        std::fill (lineR.begin(), lineR.end(), 0.0f);
        writePos = 0;
        delaySamples = delayTarget * sr;
        fb = fbTarget;
        for (int c = 0; c < 2; ++c)
            lpX1[c] = lpX2[c] = lpY1[c] = lpY2[c] = 0.0;
        vol = volTarget;
        out = outTarget;
        limEnvDb = 0.0;
        quietBlocks = 0;
    }

    void MasterBus::requestReverb (double seconds)
    {
        seconds = juce::jlimit (0.3, 8.0, seconds);
        if (std::abs (seconds - irSeconds.load()) < 1e-6)
            return;
        irSeconds.store (seconds);
        auto* fresh = new juce::AudioBuffer<float> (makeImpulse (seconds, sr));
        delete pendingIR.exchange (fresh);      // an impulse the audio thread never took
    }

    void MasterBus::collectGarbage()
    {
        int s1, n1, s2, n2;
        retireFifo.prepareToRead (retireFifo.getNumReady(), s1, n1, s2, n2);
        for (int i = 0; i < n1; ++i) delete retireSlots[s1 + i];
        for (int i = 0; i < n2; ++i) delete retireSlots[s2 + i];
        retireFifo.finishedRead (n1 + n2);
    }

    void MasterBus::setDelay (double timeSeconds, double feedback) noexcept
    {
        delayTarget = juce::jlimit (0.001, maxDelaySeconds - 0.01, timeSeconds);
        fbTarget = juce::jlimit (0.0, 0.9, feedback);
    }

    void MasterBus::process (const float* dryL, const float* dryR, float* revL, float* revR,
                             const float* delL, const float* delR, float* outL, float* outR, int n) noexcept
    {
        n = juce::jmin (n, maxBlock);

        // a new impulse from the message thread (wait-free load, JUCE crossfades)
        if (auto* ir = pendingIR.exchange (nullptr, std::memory_order_acq_rel))
        {
            reverb.loadImpulseResponse (std::move (*ir), irRate, juce::dsp::Convolution::Stereo::yes,
                                        juce::dsp::Convolution::Trim::no, juce::dsp::Convolution::Normalise::no);
            int s1, n1, s2, n2;
            retireFifo.prepareToWrite (1, s1, n1, s2, n2);
            if (n1 + n2 > 0)
            {
                retireSlots[n1 > 0 ? s1 : s2] = ir;     // the empty shell, freed by the message thread
                retireFifo.finishedWrite (1);
            }
        }

        float* chans[2] = { revL, revR };
        juce::dsp::AudioBlock<float> block (chans, 2, (size_t) n);
        reverb.process (juce::dsp::ProcessContextReplacing<float> (block));

        float peak = 0.0f;
        const double maxD = (double) lineSize - 3.0;
        for (int i = 0; i < n; ++i)
        {
            // delay: read the line D samples back (linear interpolation), feed back through the low-pass
            delaySamples += (delayTarget * sr - delaySamples) * delayCoef;
            fb += (fbTarget - fb) * fbCoef;
            const double d = juce::jlimit (1.0, maxD, delaySamples);
            double rp = (double) writePos - d;
            if (rp < 0) rp += lineSize;
            const int i0 = (int) rp;
            const int i1 = i0 + 1 >= lineSize ? 0 : i0 + 1;
            const double f = rp - i0;
            const double yl = lineL[(size_t) i0] + (lineL[(size_t) i1] - lineL[(size_t) i0]) * f;
            const double yr = lineR[(size_t) i0] + (lineR[(size_t) i1] - lineR[(size_t) i0]) * f;
            double tl, tr;
            {
                tl = lpB0 * yl + lpB1 * lpX1[0] + lpB2 * lpX2[0] - lpA1 * lpY1[0] - lpA2 * lpY2[0];
                lpX2[0] = lpX1[0]; lpX1[0] = yl; lpY2[0] = lpY1[0]; lpY1[0] = tl;
                tr = lpB0 * yr + lpB1 * lpX1[1] + lpB2 * lpX2[1] - lpA1 * lpY1[1] - lpA2 * lpY2[1];
                lpX2[1] = lpX1[1]; lpX1[1] = yr; lpY2[1] = lpY1[1]; lpY1[1] = tr;
            }
            lineL[(size_t) writePos] = (float) (delL[i] + fb * tl);
            lineR[(size_t) writePos] = (float) (delR[i] + fb * tr);
            if (++writePos >= lineSize) writePos = 0;

            vol += (volTarget - vol) * volCoef;
            out += (outTarget - out) * outCoef;
            const double g = vol * out;
            double l = ((double) dryL[i] + revL[i] + yl) * g;
            double r = ((double) dryR[i] + revR[i] + yr) * g;

            // peak limiter, stereo-linked (soft knee, attack 3 ms, release 250 ms)
            const double x = std::fmax (std::abs (l), std::abs (r));
            double gr = 0.0;
            if (x > 0.5)     // -6 dBFS: below that the curve never reduces
            {
                const double over = 20.0 * std::log10 (x) - limThresholdDb;
                const double slope = 1.0 / limRatio - 1.0;
                if (over >= limKneeDb * 0.5) gr = slope * over;
                else if (over > -limKneeDb * 0.5) gr = slope * (over + limKneeDb * 0.5) * (over + limKneeDb * 0.5) / (2.0 * limKneeDb);
            }
            limEnvDb = gr < limEnvDb ? limAttack * limEnvDb + (1.0 - limAttack) * gr
                                     : limRelease * limEnvDb + (1.0 - limRelease) * gr;
            if (limEnvDb < -1e-6)
            {
                const double lg = std::pow (10.0, limEnvDb / 20.0);
                l *= lg;
                r *= lg;
            }
            else
            {
                limEnvDb = 0.0;
            }
            // the limiter has no look-ahead (no added latency): a fast attack can overshoot by
            // a dB or two for a few samples; a soft ceiling keeps the output under 0 dBFS
            outL[i] = (float) ceiling (l);
            outR[i] = (float) ceiling (r);
            peak = juce::jmax (peak, (float) std::abs (l), (float) std::abs (r));
        }
        quietBlocks = peak < 1e-7f ? quietBlocks + 1 : 0;
    }
}
