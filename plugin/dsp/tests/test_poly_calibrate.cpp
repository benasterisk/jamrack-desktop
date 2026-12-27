// test/poly-calibrate.test.mjs in C++: the POLY calibration measurement on synthetic
// plucks whose inharmonicity and tuning are known, the capture's state machine, and the
// bank built from a measured profile. The bit-level JS = C++ comparison is the ctest
// oracle_calibrate (test/poly-calibrate-oracle.mjs + calib_probe).
#include "poly_test_util.h"
#include "midpluck/poly/bank.h"
#include "midpluck/poly/calibrate.h"
#include "midpluck/poly/resample.h"

#include <cmath>
#include <cstdio>
#include <vector>

namespace
{
    using namespace midpluck::poly;
    constexpr double RATE = 48000;
    const int STRING_MIDI[6] = { 40, 45, 50, 55, 59, 64 };
    const double STRING_B[6] = { 1.5e-4, 1.0e-4, 5e-5, 3e-5, 7e-5, 2e-5 };

    std::vector<float> to24k (const std::vector<float>& sig48)
    {
        Resampler rs (RATE, SR);
        std::vector<float> out;
        out.reserve (sig48.size() / 2 + 16);
        for (float v : sig48) rs.pushSample (v, [&out] (double y) { out.push_back (static_cast<float> (y)); });
        return out;
    }

    PluckResult feed (PluckCapture& cap, const std::vector<float>& sig, int block = 128)
    {
        const int n = static_cast<int> (sig.size());
        for (int o = 0; o < n && ! cap.done(); o += block)
            cap.push (sig.data() + o, std::min (block, n - o));
        return cap.result();
    }
}

int main()
{
    using namespace polytest;

    // 1. fitInharmonicity recovers B and f0 of a synthetic string
    {
        std::vector<double> mag (CAL_NFIT_BINS);
        for (int s = 0; s < 6; s++)
        {
            PluckOpts o;
            o.midi = STRING_MIDI[s]; o.dur = 1.0; o.harmonics = 30; o.stiffness = STRING_B[s]; o.amp = 0.4;
            const auto x = to24k (pluck (RATE, o));
            const int a0 = static_cast<int> (std::floor (0.06 * SR + 0.5)), a1 = static_cast<int> (std::floor (0.56 * SR + 0.5));
            highResSpectrum (x.data() + a0, a1 - a0, mag.data());
            InharmonicityFit fit;
            PT_CHECK (fitInharmonicity (mag.data(), midiToHz (STRING_MIDI[s]), fit), "midi %d: no fit", STRING_MIDI[s]);
            const double errB = std::fabs (fit.B - STRING_B[s]) / STRING_B[s];
            const double cents = 1200 * std::log2 (fit.f0 / midiToHz (STRING_MIDI[s]));
            PT_CHECK (errB < 0.12, "midi %d: B %.3g vs %.3g (%.0f %%)", STRING_MIDI[s], fit.B, STRING_B[s], 100 * errB);
            PT_CHECK (std::fabs (cents) < 3, "midi %d: f0 off by %.1f cents", STRING_MIDI[s], cents);
            PT_CHECK (fit.n >= 8, "midi %d: only %d partials", STRING_MIDI[s], fit.n);
        }
    }

    // 2. analysePluck: the profile from the attack, and the three refusals
    {
        PluckOpts o;
        o.midi = 45; o.dur = 0.9; o.harmonics = 30; o.stiffness = 1e-4; o.amp = 0.4;
        const auto x = to24k (concat ({ silence (RATE, 0.1), pluck (RATE, o) }));
        const int onset = static_cast<int> (std::floor (0.1 * SR + 0.5));
        const PluckResult r = analysePluck (x.data(), static_cast<int> (x.size()), onset, 45);
        PT_CHECK (r.ok, "pluck refused: error %d, level %.1f dB", static_cast<int> (r.error), r.levelDb);
        PT_CHECK (std::fabs (r.cents) < 3, "tuning %.1f cents, expected 0", r.cents);
        double ss = 0;
        for (double a : r.amps) ss += a * a;
        PT_CHECK (std::fabs (ss - 1) < 1e-6, "unit L2 profile: %.9f", ss);
        PT_CHECK (r.amps[0] > r.amps[5], "fundamental above the 6th partial");
        PT_CHECK (std::fabs (r.B - 1e-4) / 1e-4 < 0.15, "B %.3g", r.B);
        // wrong string
        const PluckResult w = analysePluck (x.data(), static_cast<int> (x.size()), onset, 50);
        PT_CHECK (! w.ok && w.error == PluckError::wrongNote && w.heardMidi == 45, "wrong string: error %d heard %d", static_cast<int> (w.error), w.heardMidi);
        // too quiet
        PluckOpts q = o; q.amp = 0.001;
        const auto xq = to24k (concat ({ silence (RATE, 0.1), pluck (RATE, q) }));
        const PluckResult rq = analysePluck (xq.data(), static_cast<int> (xq.size()), onset, 45);
        PT_CHECK (! rq.ok && rq.error == PluckError::tooQuiet, "quiet: error %d", static_cast<int> (rq.error));
        // noise instead of a note
        const auto xn = to24k (concat ({ silence (RATE, 0.1), silence (RATE, 0.9, 0.2, 5) }));
        const PluckResult rn = analysePluck (xn.data(), static_cast<int> (xn.size()), onset, 45);
        PT_CHECK (! rn.ok && (rn.error == PluckError::noPartials || rn.error == PluckError::wrongNote), "noise: error %d", static_cast<int> (rn.error));
    }

    // 3. PluckCapture finds the onset by itself and reports the pluck
    {
        PluckOpts o;
        o.midi = 50; o.dur = 1.0; o.harmonics = 30; o.stiffness = 5e-5; o.amp = 0.3;
        PluckCapture cap (RATE, 50);
        const auto sig = concat ({ silence (RATE, 0.4, 0.0005), pluck (RATE, o), silence (RATE, 0.2) });
        const PluckResult r = feed (cap, sig);
        PT_CHECK (cap.done() && r.ok, "capture: done %d ok %d error %d", cap.done(), r.ok, static_cast<int> (r.error));
        PT_CHECK (cap.state() == PluckCapture::State::captured, "state %d", static_cast<int> (cap.state()));
        PT_CHECK (std::fabs (cap.onset() / static_cast<double> (SR) - 0.4) < 0.02, "onset at %.3f s", cap.onset() / static_cast<double> (SR));
        PT_CHECK (std::fabs (r.B - 5e-5) / 5e-5 < 0.15, "B %.3g", r.B);
        // a string still ringing keeps it 'quiet'; 0.35 s of silence arms it
        PluckCapture busy (RATE, 50);
        PluckOpts ring; ring.midi = 45; ring.dur = 0.25; ring.amp = 0.3;
        feed (busy, pluck (RATE, ring));
        PT_CHECK (busy.state() == PluckCapture::State::quiet, "ringing: state %d", static_cast<int> (busy.state()));
        feed (busy, silence (RATE, 0.35, 0.0005));
        PT_CHECK (busy.state() == PluckCapture::State::armed, "after silence: state %d", static_cast<int> (busy.state()));
        // nothing played: timeout (30 s)
        PluckCapture idle (RATE, 50);
        const PluckResult t = feed (idle, silence (RATE, 32, 0.0005), 4096);
        PT_CHECK (idle.done() && t.error == PluckError::timeout, "timeout: done %d error %d", idle.done(), static_cast<int> (t.error));
    }

    // 4. makeProfile fills unmeasured strings with the generic values, fret 12 sets the slope;
    //    the bank builds from it
    {
        PluckResult open[6] = {}, fret12[6] = {};
        for (int s = 0; s < 6; s++)
        {
            if (s == 3) continue;
            open[s].ok = true;
            open[s].B = STRING_B[s];
            open[s].f0 = midiToHz (STRING_MIDI[s]);
            open[s].n = 10;
            for (int i = 0; i < CAL_N_MAX; i++) open[s].amps[i] = 1.0 / (i + 1);
        }
        fret12[1].ok = true;
        fret12[1].B = 1.0e-4 * 4;      // doubling every 6 frets = slope 1
        const CalibratedProfile p = makeProfile (open, fret12);
        const Profile& g = genericProfile();
        PT_CHECK (p.measured[0] && p.measured[1] && p.measured[2] && ! p.measured[3] && p.measured[4] && p.measured[5], "measured flags");
        PT_CHECK (p.profile.bLaw[3][0] == g.bLaw[3][0] && p.profile.bLaw[3][1] == g.bLaw[3][1], "string 4 keeps the generic law");
        PT_CHECK (std::fabs (p.profile.bLaw[1][1] - 1) < 1e-9, "slope %.9f", p.profile.bLaw[1][1]);
        PT_CHECK (p.profile.bLaw[0][1] == g.bLaw[0][1], "generic slope without fret 12");
        PT_CHECK (validProfile (p.profile), "profile valid");
        Profile bad = p.profile;
        bad.bLaw[2][0] = 0;
        PT_CHECK (! validProfile (bad), "B = 0 refused");
        const Bank bank = buildBank (BankWindow::Medium, p.profile);
        PT_CHECK (bank.K == 122, "K = %d", bank.K);
        int best = 0;
        for (int b = 1; b < NBINS; b++)
            if (bank.W[static_cast<size_t> (b)] > bank.W[static_cast<size_t> (best)]) best = b;
        PT_CHECK (std::fabs (best * BIN_HZ - midiToHz (40)) <= BIN_HZ, "low E template peaks at bin %d", best);
    }

    return finish ("test_poly_calibrate");
}
