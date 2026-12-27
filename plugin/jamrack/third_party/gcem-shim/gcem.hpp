// gcem-shim: the handful of compile-time maths functions FluidSynth 2.5's table
// generators (src/gentables/*.cpp) take from gcem (github.com/kthohr/gcem, a git
// submodule of FluidSynth that its source tarball does not contain).
//
// Written for JamRack so that the FluidSynth build downloads nothing beyond its
// own source archive: plugin/jamrack/cmake/fluidsynth.cmake points
// GCEM_INCLUDE_DIR here, which keeps FluidSynth's FindGCEM.cmake from fetching
// gcem. Only what FluidSynth 2.5.7 uses is provided: gcem::pow, log, sin, cos,
// fabs and the constants GCEM_PI, GCEM_HALF_PI, GCEM_LOG_10.
//
// Accuracy: range reduction + Taylor / atanh series evaluated in long double,
// about 1e-15 relative error on the arguments the tables use (exponents of
// -7.2..+10, logs of (0, 1], sines and cosines within a few periods), i.e. the
// tables match gcem's to the last bit or two of a double. C++14 constexpr.
#pragma once

#define GCEM_PI       3.141592653589793238462643383279502884L
#define GCEM_HALF_PI  1.570796326794896619231321691639751442L
#define GCEM_LOG_10   2.302585092994045684017991454684364208L
#define GCEM_LOG_2    0.693147180559945309417232121458176568L

namespace gcem
{
    namespace shim
    {
        using real = long double;

        constexpr real absl (real x) noexcept { return x < 0 ? -x : x; }

        /** Nearest integer, as a long long (|x| well below 2^62 here). */
        constexpr long long roundll (real x) noexcept
        {
            return (long long) (x < 0 ? x - 0.5L : x + 0.5L);
        }

        constexpr real exp (real x) noexcept
        {
            if (x != x)
                return x;
            if (x > 700.0L)
                return 1.0e308L;
            if (x < -745.0L)
                return 0.0L;
            // x = k ln2 + r, |r| <= ln2 / 2
            const long long k = roundll (x / GCEM_LOG_2);
            const real r = x - (real) k * GCEM_LOG_2;
            real term = 1.0L, sum = 1.0L;
            for (int n = 1; n < 32; ++n)
            {
                term *= r / (real) n;
                sum += term;
            }
            real p = 1.0L, b = 2.0L;
            long long e = k < 0 ? -k : k;
            while (e != 0)
            {
                if ((e & 1) != 0)
                    p *= b;
                b *= b;
                e >>= 1;
            }
            return k < 0 ? sum / p : sum * p;
        }

        constexpr real log (real x) noexcept
        {
            if (x != x)
                return x;
            if (x < 0)
                return 0.0L;      // not reached by the tables (they take logs of (0, 1])
            if (x == 0)
                return -1.0e308L;
            // x = m 2^e, m in [1, 2); log m = 2 atanh ((m - 1) / (m + 1)), |z| <= 1/3
            int e = 0;
            while (x >= 2.0L) { x *= 0.5L; ++e; }
            while (x < 1.0L)  { x *= 2.0L; --e; }
            const real z = (x - 1.0L) / (x + 1.0L), z2 = z * z;
            real term = z, sum = 0.0L;
            for (int n = 0; n < 48; ++n)
            {
                sum += term / (real) (2 * n + 1);
                term *= z2;
            }
            return 2.0L * sum + (real) e * GCEM_LOG_2;
        }

        /** x reduced to [-pi, pi]. */
        constexpr real reduce (real x) noexcept
        {
            const real twoPi = 2.0L * GCEM_PI;
            const long long k = roundll (x / twoPi);
            return x - (real) k * twoPi;
        }

        constexpr real sin (real x) noexcept
        {
            x = reduce (x);
            real term = x, sum = x;
            const real x2 = x * x;
            for (int n = 1; n < 30; ++n)
            {
                term *= -x2 / (real) ((2 * n) * (2 * n + 1));
                sum += term;
            }
            return sum;
        }

        constexpr real cos (real x) noexcept
        {
            x = reduce (x);
            real term = 1.0L, sum = 1.0L;
            const real x2 = x * x;
            for (int n = 1; n < 30; ++n)
            {
                term *= -x2 / (real) ((2 * n - 1) * (2 * n));
                sum += term;
            }
            return sum;
        }
    }

    template <typename T>
    constexpr T fabs (T x) noexcept { return x < 0 ? -x : x; }

    template <typename T>
    constexpr double log (T x) noexcept { return (double) shim::log ((shim::real) x); }

    template <typename T>
    constexpr double sin (T x) noexcept { return (double) shim::sin ((shim::real) x); }

    template <typename T>
    constexpr double cos (T x) noexcept { return (double) shim::cos ((shim::real) x); }

    /** base^exponent for base > 0 (and 0^positive = 0), as the tables need. */
    template <typename T1, typename T2>
    constexpr double pow (T1 base, T2 exponent) noexcept
    {
        const shim::real b = (shim::real) base, e = (shim::real) exponent;
        if (b == 0)
            return e > 0 ? 0.0 : 1.0;
        return (double) shim::exp (e * shim::log (b));
    }
}
