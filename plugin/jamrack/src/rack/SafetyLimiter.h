// JamRack 0.3: the SAFETY LIMITER at the very end of the output (JamRack FX, Inst and the
// app): everything that reaches the outputs goes through it - the rack, the DRY guitar and,
// in the app, the armed track's instrument, the looper's playback and the metronome. It was
// asked after painfully loud notes during a rehearsal with the app.
//
//   LIMITER  on by default (a visible switch, saved; the window warns in red when it is off)
//   CEILING  -24..0 dBFS, default -6 dBFS: no sample and no inter-sample peak above it
//
// Brickwall with look-ahead (1.5 ms; the plugins report it to the host as latency, the same
// whether LIMITER is on or off, so that the timing never jumps):
//   1. a true-peak detector: per sample, the larger of |x| and three points between it and
//      the next sample, interpolated by a 64-tap Kaiser-windowed sinc (4x oversampling; the
//      interpolation is skipped when the 64 samples around are too low to reach the ceiling),
//      both channels linked; aiming 0.1 dB under the ceiling for the detector's error
//   2. the gain each sample needs, min (1, target / peak), held as a running minimum over the
//      look-ahead window and averaged over the same window: the gain is already down when a
//      peak leaves the delay line, without a step (no click)
//   3. a 120 ms release (the gain comes back up slowly: no pumping on a sustained sound)
//   4. a last hard clip at the ceiling (the detector's error, never reached in the tests)
// A second, "aux" stereo stream can follow the same delay and gain without being detected:
// the app records the output without the metronome's click that way (WavRecorder).
//
// Real time: process() allocates nothing (fixed buffers sized in prepare()).
#pragma once

#include <atomic>
#include <vector>

namespace jamrack::rack
{
    class SafetyLimiter
    {
    public:
        static constexpr double lookaheadSeconds = 0.0015;
        static constexpr double releaseSeconds = 0.12;
        static constexpr double detectorMarginDb = 0.1;
        static constexpr float ceilingMinDb = -24.0f, ceilingMaxDb = 0.0f, ceilingDefaultDb = -6.0f;

        void prepare (double sampleRate);
        void reset() noexcept;

        /** Frames between the input and the output: the latency (look-ahead). */
        int latencySamples() const noexcept { return latency; }

        void setEnabled (bool on) noexcept { enabled = on; }
        void setCeilingDb (double db) noexcept;

        /**
         * n frames IN PLACE on l / r (r may equal l for a mono output); auxL / auxR (or null)
         * get the same delay and gain, without being detected.
         */
        void process (float* l, float* r, float* auxL, float* auxR, int n) noexcept;

        /** Readouts (relaxed atomics, the last block): gain reduction in dB (>= 0). */
        std::atomic<float> blockMaxReductionDb { 0.0f };

        /** Statistics since reset() (read when no block runs: tests, tools). */
        struct Stats
        {
            long long frames = 0, framesReduced = 0;    // frames with more than 0.1 dB of reduction
            double maxReductionDb = 0.0, sumReductionDb = 0.0;
            long long clipped = 0;                      // samples the last hard clip touched
        };
        const Stats& stats() const noexcept { return st; }
        void resetStats() noexcept { st = Stats(); }

    private:
        static constexpr int taps = 64;          // per phase of the 4x interpolator
        double interpolate (const float* window32, int phase) const noexcept;

        double sr = 48000.0;
        int latency = 72;          // look-ahead L (frames): the audio delay
        int detDelay = taps / 2;   // the detector's delay D (half the interpolator)
        int window = 41;           // W = L - D + 1: hold and average length
        bool enabled = true;
        double ceiling = 0.501187, target = 0.495424;
        double releaseCoef = 0.0;

        // the input history (detector) and the delay lines (audio, aux), power-of-two rings
        static constexpr int histSize = 128;     // a mirrored ring: hist[pos] == hist[pos + histSize]
        float histL[2 * histSize] = {}, histR[2 * histSize] = {};
        int histPos = 0;
        std::vector<float> delL, delR, auxDelL, auxDelR;
        int delMask = 0, delPos = 0;

        // the running minimum (a monotonic deque over a ring) and the running average
        std::vector<double> minVal;
        std::vector<long long> minIdx;
        int minHead = 0, minCount = 0, minCap = 0;
        std::vector<double> boxRing;
        int boxPos = 0;
        double boxSum = 0.0;
        long long index = 0;
        double gain = 1.0;          // after the release
        int renorm = 0;

        double coef[3][taps] = {};  // interpolation taps for the points at 1/4, 1/2, 3/4
        double coefAbsSum = 2.0;    // the largest sum of |taps|: the interpolation's gain bound
        Stats st;
    };
}
