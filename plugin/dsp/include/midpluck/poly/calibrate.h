// Port of js/audio/guitar/poly/calibrate.js: calibration of the POLY bank to
// one guitar. From a single pluck of each string it measures the inharmonicity
// B (string stiffness) and the attack partial profile, the two things
// profile.h holds for the generic bank; makeProfile() turns the six (plus the
// optional 12th-fret) measurements into a Profile that buildBank() consumes.
//
// Same arithmetic as the JavaScript, in the same order, with V8's
// transcendental functions (v8math.h), so that a pluck gives the same profile
// to the bit on both sides (test/poly-calibrate-oracle.mjs + calib_probe).
//
// Everything here runs OFF the audio thread (the dialog's timer feeds
// PluckCapture from a FIFO): the constructors and highResSpectrum() allocate,
// analysePluck() runs a 65536-point FFT (milliseconds).
//
// The measurement (calibrate.js header):
//   attack spectrum   mean of the medium-window magnitude spectra whose newest
//                     sample lies 10..40 ms after the onset (unit L2)
//   inharmonicity     65536-point Hann FFT of 60..560 ms after the onset; the
//                     partials n = 1..30 under 10 kHz are peak-picked (parabolic
//                     interpolation on the log magnitude, >= 15 dB over the median
//                     of the band) in three rounds of widening n with the B fitted
//                     so far; least squares on (f_n / n)^2 = f0^2 + f0^2 B n^2,
//                     outliers > 1 % dropped
//   partial profile   max within +-1 bin of each fitted partial in the attack
//                     spectrum, n = 1..40, unit L2
// A pluck is accepted when it sits within +-100 cents of the string asked for,
// is louder than -50 dBFS over the attack and shows at least 5 partials.
#pragma once

#include "midpluck/poly/profile.h"
#include "midpluck/poly/resample.h"

#include <vector>

namespace midpluck::poly
{
    constexpr int CAL_NFIT = 65536;                 // NFIT
    constexpr int CAL_NFIT_BINS = CAL_NFIT / 2 + 1;
    constexpr int CAL_N_MAX = 40;                   // N_MAX (= PROFILE_PARTIALS)

    enum class PluckError : int { none = 0, tooQuiet = 1, noPartials = 2, wrongNote = 3, timeout = 4 };

    /** analysePluck()'s result: { ok, B, f0, cents, n, amps, levelDb } or { ok: false, error, ... }. */
    struct PluckResult
    {
        bool ok = false;
        PluckError error = PluckError::none;
        double B = 0, f0 = 0, cents = 0;
        int n = 0;
        double amps[CAL_N_MAX] = {};
        double levelDb = -120;
        int heardMidi = 0;          // wrongNote: the note heard instead (cents then = its offset)
    };

    struct Peak { double bin = 0, mag = 0; };

    /** Interpolated peak of mag[lo..hi) (pickPeak of calibrate.js): false when none stands out. */
    bool pickPeak (const double* mag, int len, int lo, int hi, Peak& out) noexcept;

    /** High-resolution magnitude spectrum (Hann over the segment, 65536-point FFT) of a 24 kHz
     *  segment of `len` samples (float, as the JS Float32Array buffer) into out[CAL_NFIT_BINS]. */
    void highResSpectrum (const float* seg, int len, double* out);

    struct InharmonicityFit { double B = 0, f0 = 0; int n = 0; };

    /** B and f0 of a decaying note from its highResSpectrum() (fitInharmonicity). */
    bool fitInharmonicity (const double* mag, double f0Guess, InharmonicityFit& out) noexcept;

    /** Frequency of the strongest peak of a high-resolution spectrum in [lo, hi] Hz, sub-octave checked. */
    double strongestPitch (const double* mag, double lo = 70, double hi = 1400) noexcept;

    /** Unit-L2 partial amplitudes 1..CAL_N_MAX read in a medium-window spectrum (NBINS). */
    void partialAmps (const double* spec, double f0, double B, double* out) noexcept;

    /** Analyses one pluck in a 24 kHz buffer x[0..len): `onset` = sample index of the attack,
     *  `expectMidi` = the note asked for. Allocates the FFTs once (first call). */
    PluckResult analysePluck (const float* x, int len, int onset, int expectMidi);

    /**
     * Live capture of one pluck (PluckCapture of calibrate.js): feed the input blocks, read
     * result() once done(). state goes quiet (waiting for 0.3 s under -50 dBFS: the previous
     * string must stop ringing) -> armed (pluck now) -> captured (onset found: hop level rising
     * 12 dB over the previous 100 ms, above -55 dBFS; 0.62 s kept) -> the result. peakDb is the
     * loudest hop seen since armed, for the "too quiet" hint. Allocates in the constructor
     * (31 s of 24 kHz audio: 3 MB); push() allocates nothing until the analysis.
     */
    class PluckCapture
    {
    public:
        enum class State : int { quiet = 0, armed = 1, captured = 2 };

        PluckCapture (double sampleRate, int expectMidi);

        /** Feeds a block at the input rate; true once the result is available. */
        bool push (const float* input, int n);

        bool done() const noexcept { return hasResult; }
        const PluckResult& result() const noexcept { return res; }
        State state() const noexcept { return st; }
        double levelDb() const noexcept { return level; }
        double peakDb() const noexcept { return peak; }
        /** Sample index (24 kHz) of the onset, -1 until captured. */
        int onset() const noexcept { return onsetAt; }
        int expectedMidi() const noexcept { return expectMidi; }

    private:
        void sample (double s);

        Resampler rs;
        int expectMidi;
        std::vector<float> buf;
        int n = 0;
        std::vector<double> levels;
        int onsetAt = -1;
        PluckResult res;
        bool hasResult = false;
        double level = -120, peak = -120;
        State st = State::quiet;
        int quietHops = 0;
        double sumSq = 0;
        int inHop = 0;
    };

    /** makeProfile()'s output: the bank profile plus what the dialog shows and the file keeps. */
    struct CalibratedProfile
    {
        Profile profile {};
        double tuning[6] = {};      // cents off the string's pitch (valid where measured[s])
        bool measured[6] = {};
    };

    /** Builds a bank profile from per-string measurements: open[s] = analysePluck result of the
     *  open string s (ok false = keep the generic values), fret12[s] = optional result at the
     *  12th fret, which gives the slope of the B law (generic slope otherwise). */
    CalibratedProfile makeProfile (const PluckResult (&open)[6], const PluckResult (&fret12)[6]) noexcept;

    /** validProfile() of profiles.js: six B laws with 0 < B < 1e-2 and 0.3 < slope < 2, finite
     *  partials. A profile that fails cannot be saved (the web refuses it too). */
    bool validProfile (const Profile& p) noexcept;
}
