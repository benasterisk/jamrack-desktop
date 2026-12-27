// JamRack: the web app's master section (js/audio/engine.js), after the modules:
//   dry bus ---------------------------------------------+
//   reverb send -> convolution (generated impulse) ------+--> master volume (v^2)
//   delay send -> delay (feedback through a 3.8 kHz low-pass) -+     -> output gain (SYNTH LEVEL, SOUND)
//                                                                     -> limiter (-1.5 dBFS) -> out
// Reverb: the SAME impulse as the web page: stereo noise x (1 - i/len)^2.8, len
// = decay x rate, scaled as a ConvolverNode normalises it (Web Audio's
// calculateNormalizationScale: 1 / RMS x 0.00125 x 44100 / rate), convolved
// per channel (L with L, R with R) by juce::dsp::Convolution (two-stage
// non-uniform partitions, zero latency). A new decay (REVERB knob) builds a new
// impulse on the message thread (debounced 180 ms like the page); the audio
// thread hands it to the convolver (JUCE's load is wait-free) and JUCE
// crossfades. The noise is seeded, so renders repeat exactly.
// Delay: DelayNode semantics (2.5 s max, time glides with a 50 ms time constant,
// linear interpolation), feedback min (fb, 0.9) through a low-pass at 3.8 kHz
// (BiquadFilter Q 1 dB); the wet output is the delay line itself.
// Limiter: the web's DynamicsCompressor (-1.5 dB, knee 3 dB, ratio 20, attack
// 3 ms, release 250 ms), stereo-linked (the prototype's), without look-ahead (no
// latency), then a soft ceiling (identity below -0.9 dBFS, tanh above, under 0 dBFS)
// for the few samples of overshoot of its 3 ms attack.
//
// Real time in process(); prepare() and makeImpulse() allocate.
#pragma once

#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <memory>
#include <vector>

namespace jamrack::rack
{
    class MasterBus
    {
    public:
        static constexpr double maxDelaySeconds = 2.5;
        static constexpr int reverbHeadSize = 1024;

        MasterBus();
        ~MasterBus();

        /** Allocates; loads the impulse for `reverbSeconds` synchronously (ready at the first block). */
        void prepare (double sampleRate, int maxBlock, double reverbSeconds);
        void reset() noexcept;

        // ---- message thread
        /** A new reverb decay: builds the impulse here, hands it to the audio thread. */
        void requestReverb (double seconds);
        /** Frees the impulse buffers the audio thread handed back (call from a timer). */
        void collectGarbage();
        double getReverbSeconds() const noexcept { return irSeconds.load(); }

        /** The web's impulse response for a decay, normalised as a ConvolverNode does. */
        static juce::AudioBuffer<float> makeImpulse (double seconds, double sampleRate, juce::uint32 seed = 0x4a414d52);

        // ---- audio thread
        void setVolume (double v) noexcept { volTarget = v * v; }
        void setDelay (double timeSeconds, double feedback) noexcept;
        void setOutputGain (double g) noexcept { outTarget = g; }

        /** n <= the prepared max block. The buses are read; out is OVERWRITTEN. */
        void process (const float* dryL, const float* dryR, float* revL, float* revR,
                      const float* delL, const float* delR, float* outL, float* outR, int n) noexcept;

        /** True when nothing is left to hear (reverb and delay tails ended, limiter at rest). */
        bool isQuiet() const noexcept { return quietBlocks > 8; }

    private:
        double sr = 48000.0;
        int maxBlock = 512;

        juce::dsp::Convolution reverb { juce::dsp::Convolution::NonUniform { reverbHeadSize } };
        std::atomic<juce::AudioBuffer<float>*> pendingIR { nullptr };
        std::atomic<double> irSeconds { 2.2 };
        double irRate = 48000.0;
        static constexpr int retireCapacity = 8;
        juce::AbstractFifo retireFifo { retireCapacity };
        juce::AudioBuffer<float>* retireSlots[retireCapacity] = {};

        // delay line
        std::vector<float> lineL, lineR;
        int lineSize = 0, writePos = 0;
        double delayTarget = 0.35, delaySamples = 0.35 * 48000.0, delayCoef = 0.0;
        double fbTarget = 0.35, fb = 0.35, fbCoef = 0.0;
        double lpB0 = 0, lpB1 = 0, lpB2 = 0, lpA1 = 0, lpA2 = 0;
        double lpX1[2] = {}, lpX2[2] = {}, lpY1[2] = {}, lpY2[2] = {};

        // gains
        double volTarget = 0.85 * 0.85, vol = 0.85 * 0.85, volCoef = 0.0;
        double outTarget = 1.0, out = 1.0, outCoef = 0.0;
        double limEnvDb = 0.0, limAttack = 0.0, limRelease = 0.0;

        int quietBlocks = 0;
    };
}
