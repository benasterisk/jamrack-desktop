// Port of js/audio/guitar/poly/calibrate.js (see midpluck/poly/calibrate.h).
//
// Order of every floating-point operation kept as the JS writes it; Math.cos,
// Math.log, Math.log10 and Math.log2 through v8math; Math.round / min / max
// through jsmath. `x ** 2` is x * x (V8's pow has fdlibm's y == 2 shortcut,
// checked in Node on 2 M inputs); Math.pow(10, PEAK_DB / 20) is a constant,
// embedded with the bits V8 gives (test_poly_calibrate checks the literal).
#include "midpluck/poly/calibrate.h"

#include "midpluck/jsmath.h"
#include "midpluck/poly/bank.h"
#include "midpluck/poly/fft.h"
#include "midpluck/poly/v8math.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace midpluck::poly
{
    namespace
    {
        constexpr double kPi = 3.141592653589793;
        constexpr int N_FIT = 30;
        constexpr double F_MAX = 10000;
        constexpr double PEAK_RATIO = 5.623413251903491;   // Math.pow(10, PEAK_DB / 20), PEAK_DB = 15: 0x40167E600B234626
        constexpr double MIN_LEVEL_DB = -50;
        constexpr double ATT_MS0 = 10, ATT_MS1 = 40;
        constexpr double FIT_MS0 = 60, FIT_MS1 = 560;
        constexpr double MAX_CENTS = 100;
        constexpr double ONSET_RISE_DB = 12;
        constexpr double ONSET_MIN_DB = -55;
        constexpr double QUIET_DB = -50;
        constexpr double QUIET_S = 0.3;
        constexpr double CAPTURE_S = 0.62;
        constexpr double TIMEOUT_S = 30;
        const double hzFit = static_cast<double> (SR) / CAL_NFIT;   // SR / NFIT

        // const dB = x => 20 * Math.log10(Math.max(x, 1e-9));
        double dB (double x) noexcept { return 20 * v8math::log10 (js::max (x, 1e-9)); }
        // const hzToCents = (f, ref) => 1200 * Math.log2(f / ref);
        double hzToCents (double f, double ref) noexcept { return 1200 * v8math::log2 (f / ref); }
        // const ms = v => Math.round(v * SR / 1000);
        int ms (double v) noexcept { return static_cast<int> (js::round (v * SR / 1000)); }

        /** The FFTs and scratch buffers (tools() of calibrate.js), built on first use. One
         *  user at a time: the dialog's message thread, or a tool's single thread. */
        struct Tools
        {
            RealFFT fit { CAL_NFIT };
            RealFFT hop { NFFT };
            std::vector<double> winM = hannWindow (WINDOW_MEDIUM);
            std::vector<double> x = std::vector<double> (CAL_NFIT, 0.0);
            std::vector<double> mag = std::vector<double> (CAL_NFIT_BINS, 0.0);
            std::vector<double> att = std::vector<double> (NBINS, 0.0);
            std::vector<double> spec = std::vector<double> (NBINS, 0.0);
            std::vector<double> frame = std::vector<double> (WINDOW_MEDIUM, 0.0);
            std::vector<double> band;
            std::vector<std::pair<int, double>> found;   // the JS Map, in insertion order
        };

        Tools& tools()
        {
            static Tools t;
            return t;
        }
    }

    //==============================================================================
    bool pickPeak (const double* mag, int len, int lo, int hi, Peak& out) noexcept
    {
        lo = std::max (lo, 1);
        hi = std::min (hi, len - 2);
        if (hi - lo < 3)
            return false;
        int i = lo;
        for (int b = lo + 1; b < hi; b++)
            if (mag[b] > mag[i]) i = b;
        const int w = hi - lo;
        const int b0 = std::max (lo - w, 1), b1 = std::min (hi + w, len - 1);
        auto& band = tools().band;
        band.assign (mag + b0, mag + b1);
        std::sort (band.begin(), band.end());
        const double median = band[band.size() >> 1];
        if (mag[i] < PEAK_RATIO * median)
            return false;
        const double y0 = v8math::log (mag[i - 1] + 1e-12), y1 = v8math::log (mag[i] + 1e-12), y2 = v8math::log (mag[i + 1] + 1e-12);
        const double den = y0 - 2 * y1 + y2;
        const double delta = den < 0 ? js::max (-1, js::min (1, 0.5 * (y0 - y2) / den)) : 0;
        out.bin = i + delta;
        out.mag = mag[i];
        return true;
    }

    void highResSpectrum (const float* seg, int len, double* out)
    {
        Tools& t = tools();
        const int N = std::min (len, CAL_NFIT);
        for (int i = 0; i < N; i++)
            t.x[static_cast<size_t> (i)] = static_cast<double> (seg[i]) * (0.5 - 0.5 * v8math::cos (2 * kPi * i / (N - 1)));
        t.fit.magnitude (t.x.data(), N, out);
    }

    bool fitInharmonicity (const double* mag, double f0Guess, InharmonicityFit& out) noexcept
    {
        double f0 = f0Guess, B = 0;
        auto& found = tools().found;
        found.clear();
        const auto has = [&found] (int n)
        {
            for (const auto& p : found)
                if (p.first == n) return true;
            return false;
        };
        const double rounds[3][2] = { { 6, 0.015 }, { 14, 0.012 }, { N_FIT, 0.010 } };
        for (const auto& round : rounds)
        {
            const int nHi = static_cast<int> (round[0]);
            const double tol = round[1];
            for (int n = 1; n <= nHi; n++)
            {
                if (has (n)) continue;
                const double fn = n * f0 * std::sqrt (1 + B * n * n);
                if (fn > F_MAX) break;
                Peak r;
                if (pickPeak (mag, CAL_NFIT_BINS, static_cast<int> (std::floor (fn * (1 - tol) / hzFit)),
                              static_cast<int> (std::floor (fn * (1 + tol) / hzFit)) + 1, r))
                    found.emplace_back (n, r.bin * hzFit);
            }
            if (found.size() < 3) return false;
            // least squares  y = a + b n^2,  y = (f_n / n)^2
            double s0 = 0, s1 = 0, s2 = 0, sy = 0, sxy = 0;
            for (const auto& [n, f] : found)
            {
                const double u = static_cast<double> (n * n), q = f / n, y = q * q;
                s0++; s1 += u; s2 += u * u; sy += y; sxy += u * y;
            }
            const double det = s0 * s2 - s1 * s1;
            if (std::fabs (det) < 1e-12) return false;
            const double a = (s2 * sy - s1 * sxy) / det, b = (s0 * sxy - s1 * sy) / det;
            if (a <= 0) return false;
            f0 = std::sqrt (a);
            B = js::max (b / a, 0);
            for (size_t k = 0; k < found.size();)
            {
                const int n = found[k].first;
                const double f = found[k].second;
                const double pred = n * f0 * std::sqrt (1 + B * n * n);
                if (std::fabs (f / pred - 1) > 0.01) found.erase (found.begin() + static_cast<std::ptrdiff_t> (k));
                else k++;
            }
        }
        if (found.size() < 5) return false;
        out.B = B;
        out.f0 = f0;
        out.n = static_cast<int> (found.size());
        return true;
    }

    double strongestPitch (const double* mag, double lo, double hi) noexcept
    {
        int best = static_cast<int> (js::round (lo / hzFit));
        const int top = static_cast<int> (js::round (hi / hzFit));
        for (int b = best; b <= top; b++)
            if (mag[b] > mag[best]) best = b;
        const int half = static_cast<int> (js::round (best / 2.0));
        if (half * hzFit >= lo)
        {
            int hb = half;
            for (int b = half - 3; b <= half + 3; b++)
                if (b > 0 && mag[b] > mag[hb]) hb = b;
            if (mag[hb] > 0.3 * mag[best]) best = hb;
        }
        Peak r;
        const bool ok = pickPeak (mag, CAL_NFIT_BINS, best - 2, best + 3, r);
        return (ok ? r.bin : static_cast<double> (best)) * hzFit;
    }

    void partialAmps (const double* spec, double f0, double B, double* out) noexcept
    {
        for (int i = 0; i < CAL_N_MAX; i++) out[i] = 0;
        double ss = 0;
        for (int n = 1; n <= CAL_N_MAX; n++)
        {
            const double fn = n * f0 * std::sqrt (1 + B * n * n);
            if (fn > F_MAX) break;
            const int b = static_cast<int> (js::round (fn / BIN_HZ));
            double m = 0;
            for (int k = std::max (b - 1, 0); k <= std::min (b + 1, NBINS - 1); k++)
                if (spec[k] > m) m = spec[k];
            out[n - 1] = m;
            ss += m * m;
        }
        if (ss > 0)
        {
            const double inv = 1 / std::sqrt (ss);
            for (int i = 0; i < CAL_N_MAX; i++) out[i] *= inv;
        }
    }

    PluckResult analysePluck (const float* x, int len, int onset, int expectMidi)
    {
        Tools& t = tools();
        PluckResult res;
        // attack spectrum (hop-aligned frames whose newest sample is 10..40 ms after the onset)
        std::fill (t.att.begin(), t.att.end(), 0.0);
        int nAtt = 0, nSq = 0;
        double sumSq = 0;
        const int k0 = static_cast<int> (std::ceil (static_cast<double> (onset + ms (ATT_MS0)) / HOP));
        const int k1 = static_cast<int> (std::floor (static_cast<double> (onset + ms (ATT_MS1)) / HOP));
        for (int k = k0; k <= k1; k++)
        {
            const int end = k * HOP;
            if (end > len) break;
            for (int i = 0; i < WINDOW_MEDIUM; i++)
            {
                const int j = end - WINDOW_MEDIUM + i;
                t.frame[static_cast<size_t> (i)] = (j >= 0 ? static_cast<double> (x[j]) : 0.0) * t.winM[static_cast<size_t> (i)];
            }
            t.hop.magnitude (t.frame.data(), WINDOW_MEDIUM, t.spec.data());
            for (int b = 0; b < NBINS; b++) t.att[static_cast<size_t> (b)] += t.spec[static_cast<size_t> (b)];
            nAtt++;
        }
        for (int i = onset + ms (ATT_MS0); i < std::min (len, onset + ms (ATT_MS1)); i++)
        {
            const double v = static_cast<double> (x[i]);
            sumSq += v * v;
            nSq++;
        }
        const double levelDb = dB (std::sqrt (sumSq / std::max (1, nSq)));
        res.levelDb = levelDb;
        if (nAtt == 0 || levelDb < MIN_LEVEL_DB)
        {
            res.error = PluckError::tooQuiet;
            return res;
        }
        double ss = 0;
        for (int b = 0; b < NBINS; b++) ss += t.att[static_cast<size_t> (b)] * t.att[static_cast<size_t> (b)];
        double norm = std::sqrt (ss);
        if (norm == 0 || std::isnan (norm)) norm = 1;      // Math.sqrt(ss) || 1
        for (int b = 0; b < NBINS; b++) t.att[static_cast<size_t> (b)] /= norm;
        // inharmonicity from the decaying part
        const int a0 = onset + ms (FIT_MS0), a1 = std::min (len, onset + ms (FIT_MS1));
        if (a1 - a0 < ms (200))
        {
            res.error = PluckError::tooQuiet;
            return res;
        }
        highResSpectrum (x + a0, a1 - a0, t.mag.data());
        InharmonicityFit fit;
        if (! fitInharmonicity (t.mag.data(), midiToHz (expectMidi), fit))
        {
            // not the note asked for? try again from the strongest low peak, to name what was heard
            InharmonicityFit other;
            if (! fitInharmonicity (t.mag.data(), strongestPitch (t.mag.data()), other))
            {
                res.error = PluckError::noPartials;
                return res;
            }
            const double c = hzToCents (other.f0, midiToHz (expectMidi));
            const int heard = static_cast<int> (js::round (expectMidi + c / 100));
            res.error = PluckError::wrongNote;
            res.heardMidi = heard;
            res.cents = c - 100 * (heard - expectMidi);
            return res;
        }
        const double cents = hzToCents (fit.f0, midiToHz (expectMidi));
        if (std::fabs (cents) > MAX_CENTS)
        {
            const int heard = static_cast<int> (js::round (expectMidi + cents / 100));
            res.error = PluckError::wrongNote;
            res.heardMidi = heard;
            res.cents = cents - 100 * (heard - expectMidi);
            return res;
        }
        res.ok = true;
        res.B = fit.B;
        res.f0 = fit.f0;
        res.cents = cents;
        res.n = fit.n;
        partialAmps (t.att.data(), fit.f0, fit.B, res.amps);
        return res;
    }

    //==============================================================================
    PluckCapture::PluckCapture (double sampleRate, int midi)
        : rs (sampleRate, SR),
          expectMidi (midi),
          buf (static_cast<size_t> (js::round (SR * (TIMEOUT_S + 1))), 0.0f)
    {
        levels.reserve (buf.size() / HOP + 2);
    }

    bool PluckCapture::push (const float* input, int count)
    {
        if (hasResult)
            return true;
        for (int i = 0; i < count; i++)
            rs.pushSample (static_cast<double> (input[i]), [this] (double s) { sample (s); });
        return hasResult;
    }

    void PluckCapture::sample (double s)
    {
        if (hasResult)      // the JS keeps feeding its buffer; its result never changes after this point
            return;
        if (n >= static_cast<int> (buf.size()))
        {
            res = PluckResult {};
            res.error = PluckError::timeout;
            hasResult = true;
            return;
        }
        buf[static_cast<size_t> (n++)] = static_cast<float> (s);
        sumSq += s * s;
        if (++inHop < HOP) return;
        inHop = 0;
        const double lvl = dB (std::sqrt (sumSq / HOP));
        sumSq = 0;
        levels.push_back (lvl);
        level = lvl;
        if (lvl > peak) peak = lvl;
        const int k = static_cast<int> (levels.size()) - 1;
        const auto timeout = [this]
        {
            res = PluckResult {};
            res.error = PluckError::timeout;
            hasResult = true;
        };
        if (st == State::quiet)
        {
            quietHops = lvl < QUIET_DB ? quietHops + 1 : 0;
            if (quietHops >= static_cast<int> (js::round (QUIET_S * SR / HOP)))
            {
                st = State::armed;
                peak = -120;
            }
            if (n > TIMEOUT_S * SR) timeout();
            return;
        }
        if (onsetAt < 0)
        {
            if (k >= 40 && lvl >= ONSET_MIN_DB)
            {
                double past = std::numeric_limits<double>::infinity();
                for (int d = 3; d <= 40; d++) past = js::min (past, levels[static_cast<size_t> (k - d)]);
                if (lvl - past >= ONSET_RISE_DB)
                {
                    onsetAt = std::max (0, (k - 1) * HOP);
                    st = State::captured;
                }
            }
            if (n > TIMEOUT_S * SR) timeout();
        }
        else if (n >= onsetAt + static_cast<int> (js::round (CAPTURE_S * SR)))
        {
            res = analysePluck (buf.data(), n, onsetAt, expectMidi);
            hasResult = true;
        }
    }

    //==============================================================================
    CalibratedProfile makeProfile (const PluckResult (&open)[6], const PluckResult (&fret12)[6]) noexcept
    {
        CalibratedProfile out;
        const Profile& g = genericProfile();
        for (int s = 0; s < 6; s++)
        {
            const PluckResult& o = open[s];
            if (! o.ok)
            {
                out.profile.bLaw[s][0] = g.bLaw[s][0];
                out.profile.bLaw[s][1] = g.bLaw[s][1];
                for (int i = 0; i < PROFILE_PARTIALS; i++) out.profile.prof[s][i] = g.prof[s][i];
                out.tuning[s] = 0;
                out.measured[s] = false;
                continue;
            }
            double slope = g.bLaw[s][1];
            const PluckResult& f = fret12[s];
            if (f.ok && f.B > 0 && o.B > 0)
            {
                // B(fret) = B_open 2^(fret slope / 6)  ->  slope = log2(B12 / B0) / 2
                slope = js::min (1.3, js::max (0.6, v8math::log2 (f.B / o.B) / 2));
            }
            out.profile.bLaw[s][0] = o.B;
            out.profile.bLaw[s][1] = slope;
            for (int i = 0; i < PROFILE_PARTIALS; i++) out.profile.prof[s][i] = o.amps[i];
            out.tuning[s] = o.cents;
            out.measured[s] = true;
        }
        return out;
    }

    bool validProfile (const Profile& p) noexcept
    {
        for (int s = 0; s < 6; s++)
        {
            const double b = p.bLaw[s][0], sl = p.bLaw[s][1];
            if (! (std::isfinite (b) && std::isfinite (sl))) return false;
            if (! (b > 0 && b < 1e-2 && sl > 0.3 && sl < 2)) return false;
            for (int i = 0; i < PROFILE_PARTIALS; i++)
                if (! std::isfinite (p.prof[s][i])) return false;
        }
        return true;
    }
}
