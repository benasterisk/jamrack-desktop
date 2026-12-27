#include "SafetyLimiter.h"

#include <algorithm>
#include <cmath>

namespace jamrack::rack
{
    namespace
    {
        constexpr double pi = 3.14159265358979323846;

        double besselI0 (double v) noexcept
        {
            double sum = 1.0, term = 1.0;
            for (int k = 1; k < 30; ++k)
            {
                term *= (v / (2.0 * k)) * (v / (2.0 * k));
                sum += term;
            }
            return sum;
        }

        /** A Kaiser-windowed sinc (beta 9) over +-half. */
        double windowedSinc (double t, double half) noexcept
        {
            const double u = t / half;
            if (std::abs (u) >= 1.0)
                return 0.0;
            const double s = std::abs (t) < 1e-12 ? 1.0 : std::sin (pi * t) / (pi * t);
            return s * besselI0 (9.0 * std::sqrt (1.0 - u * u)) / besselI0 (9.0);
        }
    }

    void SafetyLimiter::prepare (double sampleRate)
    {
        sr = sampleRate > 0 ? sampleRate : 48000.0;
        detDelay = taps / 2;
        // at least the detector's delay plus 8 frames (W >= 9): only very low rates reach it
        // (the Steinberg validator runs 1234.5678 Hz; 22.05 kHz gives 40 frames instead of 33)
        latency = std::max (detDelay + 8, (int) std::lround (lookaheadSeconds * sr));
        window = latency - detDelay + 1;
        int size = 1;
        while (size < latency + 2)
            size <<= 1;
        delMask = size - 1;
        delL.assign ((size_t) size, 0.0f);
        delR.assign ((size_t) size, 0.0f);
        auxDelL.assign ((size_t) size, 0.0f);
        auxDelR.assign ((size_t) size, 0.0f);
        minCap = window + 1;
        minVal.assign ((size_t) minCap, 1.0);
        minIdx.assign ((size_t) minCap, 0);
        boxRing.assign ((size_t) window, 1.0);
        releaseCoef = std::exp (-1.0 / (releaseSeconds * sr));
        // interpolation between x[m] and x[m + 1] at f = 1/4, 1/2, 3/4 from x[m - 31 .. m + 32]
        coefAbsSum = 0.0;
        for (int p = 0; p < 3; ++p)
        {
            const double f = (p + 1) / 4.0;
            double sum = 0.0, absSum = 0.0;
            for (int k = 0; k < taps; ++k)
            {
                coef[p][k] = windowedSinc (f - (k - (taps / 2 - 1)), taps / 2 + 0.5);
                sum += coef[p][k];
            }
            for (auto& c : coef[p])
            {
                c /= sum;           // unity at DC
                absSum += std::abs (c);
            }
            coefAbsSum = std::max (coefAbsSum, absSum);
        }
        setCeilingDb (20.0 * std::log10 (ceiling));
        reset();
    }

    void SafetyLimiter::setCeilingDb (double db) noexcept
    {
        db = std::min ((double) ceilingMaxDb, std::max ((double) ceilingMinDb, std::isfinite (db) ? db : (double) ceilingDefaultDb));
        ceiling = std::pow (10.0, db / 20.0);
        target = ceiling * std::pow (10.0, -detectorMarginDb / 20.0);
    }

    void SafetyLimiter::reset() noexcept
    {
        std::fill (std::begin (histL), std::end (histL), 0.0f);
        std::fill (std::begin (histR), std::end (histR), 0.0f);
        histPos = 0;
        std::fill (delL.begin(), delL.end(), 0.0f);
        std::fill (delR.begin(), delR.end(), 0.0f);
        std::fill (auxDelL.begin(), auxDelL.end(), 0.0f);
        std::fill (auxDelR.begin(), auxDelR.end(), 0.0f);
        delPos = 0;
        minHead = 0;
        minCount = 0;
        std::fill (boxRing.begin(), boxRing.end(), 1.0);
        boxPos = 0;
        boxSum = (double) window;
        index = 0;
        gain = 1.0;
        renorm = 0;
        blockMaxReductionDb.store (0.0f, std::memory_order_relaxed);
    }

    double SafetyLimiter::interpolate (const float* w, int phase) const noexcept
    {
        double v = 0.0;
        for (int k = 0; k < taps; ++k)
            v += coef[phase][k] * (double) w[k];
        return v;
    }

    void SafetyLimiter::process (float* l, float* r, float* auxL, float* auxR, int n) noexcept
    {
        if (l == nullptr || n <= 0 || delL.empty())
            return;
        const bool mono = r == nullptr || r == l;
        float blockMax = 0.0f;
        for (int s = 0; s < n; ++s)
        {
            const float inL = std::isfinite (l[s]) ? l[s] : 0.0f;
            const float inR = mono ? inL : (std::isfinite (r[s]) ? r[s] : 0.0f);

            // 1. the true peak of x[m], m = n - detDelay, and of the points after it (the 64
            // samples x[m - 31 .. m + 32] end with the newest)
            histPos = (histPos + 1) & (histSize - 1);
            histL[histPos] = histL[histPos + histSize] = inL;
            histR[histPos] = histR[histPos + histSize] = inR;
            const float* wL = histL + histPos + histSize - (taps - 1);
            const float* wR = histR + histPos + histSize - (taps - 1);
            const int m = taps / 2 - 1;
            double peak = std::max (std::abs ((double) wL[m]), std::abs ((double) wR[m]));
            float around = 0.0f;
            for (int k = 0; k < taps; ++k)
                around = std::max (around, std::max (std::abs (wL[k]), std::abs (wR[k])));
            if ((double) around * coefAbsSum > target)
                for (int p = 0; p < 3; ++p)
                {
                    peak = std::max (peak, std::abs (interpolate (wL, p)));
                    if (! mono)
                        peak = std::max (peak, std::abs (interpolate (wR, p)));
                }
            const double need = peak > target ? target / peak : 1.0;

            // 2. the running minimum over the window, then its running average
            while (minCount > 0 && minVal[(size_t) ((minHead + minCount - 1) % minCap)] >= need)
                --minCount;
            const int slot = (minHead + minCount) % minCap;
            minVal[(size_t) slot] = need;
            minIdx[(size_t) slot] = index;
            ++minCount;
            while (minCount > 0 && minIdx[(size_t) minHead] <= index - window)
            {
                minHead = (minHead + 1) % minCap;
                --minCount;
            }
            const double held = minVal[(size_t) minHead];
            boxSum += held - boxRing[(size_t) boxPos];
            boxRing[(size_t) boxPos] = held;
            boxPos = boxPos + 1 == window ? 0 : boxPos + 1;
            if (++renorm >= 4096)
            {
                renorm = 0;
                double sum = 0.0;
                for (double v : boxRing)
                    sum += v;
                boxSum = sum;
            }
            ++index;
            const double wanted = enabled ? std::min (1.0, boxSum / (double) window) : 1.0;

            // 3. the release: down at once (already smooth), up slowly
            if (wanted < gain)
                gain = wanted;
            else
                gain += (wanted - gain) * (1.0 - releaseCoef);

            // the delay lines: the sample that leaves now is x[n - latency]
            delL[(size_t) delPos] = inL;
            delR[(size_t) delPos] = inR;
            if (auxL != nullptr)
            {
                auxDelL[(size_t) delPos] = std::isfinite (auxL[s]) ? auxL[s] : 0.0f;
                auxDelR[(size_t) delPos] = auxR != nullptr && std::isfinite (auxR[s]) ? auxR[s] : auxDelL[(size_t) delPos];
            }
            const int out = (delPos - latency) & delMask;
            delPos = (delPos + 1) & delMask;

            // 4. the gain, and the last hard clip at the ceiling (when the limiter is on)
            const auto clip = [this] (double v, long long& count) noexcept
            {
                if (enabled && std::abs (v) > ceiling)
                {
                    ++count;
                    return v > 0.0 ? ceiling : -ceiling;
                }
                return v;
            };
            const double oL = clip ((double) delL[(size_t) out] * gain, st.clipped);
            const double oR = clip ((double) delR[(size_t) out] * gain, st.clipped);
            l[s] = (float) oL;
            if (! mono)
                r[s] = (float) oR;
            if (auxL != nullptr)
            {
                long long ignore = 0;
                auxL[s] = (float) clip ((double) auxDelL[(size_t) out] * gain, ignore);
                if (auxR != nullptr && auxR != auxL)
                    auxR[s] = (float) clip ((double) auxDelR[(size_t) out] * gain, ignore);
            }

            const double red = gain < 1.0 ? -20.0 * std::log10 (gain) : 0.0;
            ++st.frames;
            if (red > 0.1)
                ++st.framesReduced;
            st.maxReductionDb = std::max (st.maxReductionDb, red);
            st.sumReductionDb += red;
            blockMax = std::max (blockMax, (float) red);
        }
        blockMaxReductionDb.store (blockMax, std::memory_order_relaxed);
    }
}
