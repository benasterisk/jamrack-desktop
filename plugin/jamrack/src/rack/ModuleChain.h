// JamRack: what follows the voices in a web rack instance (js/audio/instance.js
// constructor and applySettings), for every engine:
//   voices -> low-pass filter (filterCut 0..1 = 40 Hz..18 kHz log, Q 0.3 + res^2 x 17 dB)
//          -> volume (volume^2 x the engine's make-up) -> pan (StereoPannerNode, stereo
//             input: balance law) -> mute (MUTE, or SOLO elsewhere) -> out
//   out -> dry bus, -> reverb send (revSend), -> delay send (delSend)
// Smoothing as the web's setTargetAtTime: 20 ms for filter, volume, pan and sends,
// 15 ms for mute. The filter is a TPT state-variable low-pass (the bilinear
// low-pass of a BiquadFilterNode), coefficients every 16 samples.
//
// Real time, JUCE-free. The caller runs it under juce::ScopedNoDenormals.
#pragma once

#include <cmath>

namespace jamrack::rack
{
    /** 40 Hz .. 18 kHz, log (filterCut 0..1), as the web module and voice filters. */
    inline double cutoffHz (double cut) noexcept
    {
        cut = cut < 0 ? 0 : (cut > 1 ? 1 : cut);
        return 40.0 * std::pow (18000.0 / 40.0, cut);
    }

    /** Web Audio's low-pass Q is a resonance in dB: linear Q = 10^(Q/20). */
    inline double qInvFromDb (double qDb) noexcept { return 1.0 / std::pow (10.0, qDb / 20.0); }

    /** The web's mute rule: a module sounds unless muted, or another module is soloed. */
    inline bool moduleAudible (bool mute, bool solo, bool anySolo) noexcept { return ! (mute || (anySolo && ! solo)); }

    struct ChainTargets
    {
        double cutoff = 1.0, reso = 0.0;    // 0..1
        double gain = 0.64;                 // volume^2 x make-up (linear)
        double pan = 0.0;                   // -1..1
        bool audible = true;
        double rev = 0.25, del = 0.0;       // send gains
    };

    class ModuleChain
    {
    public:
        static constexpr int controlRate = 16;

        void prepare (double sampleRate) noexcept;
        void reset (const ChainTargets& t) noexcept;      // jump to the targets, filter cleared
        void setTargets (const ChainTargets& t) noexcept { target = t; }

        /**
         * in (the module's voices, n samples) -> ADDED to the three stereo buses.
         * `in` may be modified (used as scratch).
         */
        void process (float* inL, float* inR, int n,
                      float* dryL, float* dryR, float* revL, float* revR, float* delL, float* delR) noexcept;

        /** True when the chain outputs nothing (gains at 0 or filter at rest with silent input). */
        bool isAtRest() const noexcept;

    private:
        void updateFilter() noexcept;

        double sr = 48000.0;
        double coef20 = 0.0, coef15 = 0.0, coefCtl = 0.0;   // per-sample one-pole coefficients (20 / 15 ms), per control step (20 ms)
        ChainTargets target;
        double cut = 18000.0, qDb = 0.3;       // smoothed filter frequency (Hz) and Q (dB)
        double gain = 0.0, pan = 0.0, mute = 1.0, rev = 0.0, del = 0.0;
        double a1 = 1, a2 = 0, a3 = 0;
        double panLL = 1, panRL = 0, panRR = 1, panLR = 0;
        double ic1L = 0, ic2L = 0, ic1R = 0, ic2R = 0;
        int ctlLeft = 0;
    };
}
