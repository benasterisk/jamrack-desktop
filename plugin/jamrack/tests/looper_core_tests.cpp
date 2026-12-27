// looper_core_tests: the JamRack LOOPER core (src/looper/LooperCore.h, the C++ port of
// js/audio/looper/core.js), checked against the web's own tests:
//
//   - the 14 cases of test/looper-core.test.mjs, with the same names, the same driving (128-frame
//     blocks at 48 kHz, commands between blocks, events recorded with their block's frame) and
//     the same expectations (values and tolerances)
//   - 3 cases marked "(C++ only)" for what the web does not have: endPass, the deferred zeroing
//     of a cleared track, and a track recorded again after clear (it must play exactly 0 where
//     it has not written yet: the stale audio of an earlier loop is never heard)
//
// No JUCE: the core is plain C++17. Build and run with MSVC (after vcvars64.bat), from D:\JamRack:
//
//   cl /std:c++17 /O2 /EHsc /fp:precise /W3 /I plugin\jamrack\src
//      plugin\jamrack\tests\looper_core_tests.cpp plugin\jamrack\src\looper\LooperCore.cpp
//   looper_core_tests.exe
//
// Output: one "PASS name" line per case, or one "FAIL name: detail" line per failed check, then a
// summary; exit code 0 only when every case passes. Meant to become the ctest target
// jamrack_looper_core.
//
// Memory: a core pre-allocates 6 tracks x (maxSeconds + 0.5 s of latency) x stereo, plus undo.
// Where the web's test uses its default (300 s), the cores here are built with 8 s (about 38 MB
// each instead of 1.4 GB): no case records more than about 4 s.

#include "looper/LooperCore.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
    namespace lp = jamrack::looper;
    using lp::LooperCore;
    using lp::Mode;
    using lp::Writing;

    constexpr int T = lp::numTracks;
    constexpr double SR = 48000.0;
    constexpr long long SRF = 48000;                     // SR in frames
    constexpr long long B = 128;                         // SR = 375 blocks: every length below is block-aligned
    constexpr long long HALF = 188 * B, QUARTER = 94 * B;
    constexpr double maxSeconds = 8.0;                   // the web's default is 300 s: see the header

    double ramp (long long f) { return (double) f / 1e6; }     // a signal where the value tells the frame
    bool near (double a, double b, double eps = 1e-6) { return std::fabs (a - b) <= eps; }
    long long posMod (long long a, long long m) { return ((a % m) + m) % m; }

    const char* modeName (Mode m)
    {
        switch (m)
        {
            case Mode::idle: return "idle";
            case Mode::rec:  return "rec";
            case Mode::dub:  return "dub";
            case Mode::play: return "play";
        }
        return "?";
    }

    const char* writingName (Writing w)
    {
        switch (w)
        {
            case Writing::none: return "none";
            case Writing::over: return "over";
            case Writing::dub:  return "dub";
        }
        return "?";
    }

    //==============================================================================
    // reporting: the case being run and its failed checks

    std::string currentCase;
    int caseFailures = 0;
    constexpr int maxLinesPerCase = 20;

    void fail (const std::string& detail)
    {
        ++caseFailures;
        if (caseFailures <= maxLinesPerCase)
            std::printf ("FAIL %s: %s\n", currentCase.c_str(), detail.c_str());
        else if (caseFailures == maxLinesPerCase + 1)
            std::printf ("FAIL %s: (further failures not printed)\n", currentCase.c_str());
    }

    /** One assertion: formats and reports `format` when `ok` is false; returns ok. */
    bool check (bool ok, const char* format, ...)
    {
        if (ok)
            return true;
        char buf[640];
        va_list args;
        va_start (args, format);
        std::vsnprintf (buf, sizeof (buf), format, args);
        va_end (args);
        fail (buf);
        return false;
    }

    //==============================================================================
    // the web test's drive()

    using LR = std::pair<double, double>;
    using Input = std::function<LR (long long)>;
    using Action = std::function<void (LooperCore&, long long)>;
    using Actions = std::map<long long, Action>;

    Input constant (double l, double r)
    {
        return [l, r] (long long) { return LR { l, r }; };
    }

    Input silence() { return constant (0.0, 0.0); }

    /** [ramp (f), rightSign * ramp (f)] */
    Input rampInput (double rightSign = 0.0)
    {
        return [rightSign] (long long f) { return LR { ramp (f), rightSign * ramp (f) }; };
    }

    /** An action that presses track i's button `times` times. */
    Action press (int i, int times = 1)
    {
        return [i, times] (LooperCore& c, long long)
        {
            for (int k = 0; k < times; ++k)
                c.toggle (i);
        };
    }

    struct Recorded
    {
        lp::Event e;
        long long frame = 0;
    };

    struct Run
    {
        std::vector<float> outL[T], outR[T];
        std::vector<Recorded> events;
    };

    /** Output buffers of n frames for the six tracks, as process() takes them. */
    struct Block
    {
        explicit Block (long long n)
        {
            for (int i = 0; i < T; ++i)
            {
                L[i].assign ((std::size_t) n, 0.0f);
                R[i].assign ((std::size_t) n, 0.0f);
                pl[i] = L[i].data();
                pr[i] = R[i].data();
            }
        }

        Block (const Block&) = delete;
        Block& operator= (const Block&) = delete;

        std::vector<float> L[T], R[T];
        float* pl[T] = {};
        float* pr[T] = {};
    };

    /**
     * Drives the core block by block. `input (frame)` -> [l, r]; `actions` maps a frame (multiple
     * of B) to a function (core, frame). Returns per-track outputs over the whole run and the
     * events with their frame: the commands' events (taken after the block's actions, so they
     * include commands called between two drive() calls) and the block's own.
     */
    Run drive (LooperCore& core, long long frames, const Input& input, const Actions& actions = {})
    {
        if (frames % B != 0)
            throw std::runtime_error ("drive(): " + std::to_string (frames) + " frames is not a multiple of " + std::to_string (B));
        for (const auto& a : actions)
            if (a.first % B != 0)
                throw std::runtime_error ("action at " + std::to_string (a.first) + " is not block-aligned");
        Run run;
        for (int i = 0; i < T; ++i)
        {
            run.outL[i].assign ((std::size_t) frames, 0.0f);
            run.outR[i].assign ((std::size_t) frames, 0.0f);
        }
        std::vector<float> inL ((std::size_t) B), inR ((std::size_t) B);
        Block blk (B);
        const auto take = [&run, &core] (long long f)
        {
            for (int k = 0; k < core.numEvents(); ++k)
                run.events.push_back ({ core.event (k), f });
            core.clearEvents();
        };
        for (long long f = 0; f < frames; f += B)
        {
            const auto it = actions.find (f);
            if (it != actions.end())
                it->second (core, f);
            take (f);
            for (long long s = 0; s < B; ++s)
            {
                const LR v = input (f + s);
                inL[(std::size_t) s] = (float) v.first;
                inR[(std::size_t) s] = (float) v.second;
            }
            core.process (inL.data(), inR.data(), blk.pl, blk.pr, (int) B);
            take (f);
            for (int i = 0; i < T; ++i)
            {
                std::copy (blk.L[i].begin(), blk.L[i].end(), run.outL[i].begin() + f);
                std::copy (blk.R[i].begin(), blk.R[i].end(), run.outR[i].begin() + f);
            }
        }
        return run;
    }

    /** The first {t:'length'} event, or nullptr. */
    const Recorded* firstLength (const Run& run)
    {
        for (const auto& r : run.events)
            if (r.e.type == lp::Event::Type::length)
                return &r;
        return nullptr;
    }

    /** The first {t:'track', i, mode} event, or nullptr. */
    const Recorded* firstTrackEvent (const Run& run, int i, Mode mode)
    {
        for (const auto& r : run.events)
            if (r.e.type == lp::Event::Type::track && r.e.track == i && r.e.mode == mode)
                return &r;
        return nullptr;
    }

    /** Float32Array.from (t.L): the loop of track i (core.length frames). */
    std::vector<float> loopCopy (const LooperCore& c, int i)
    {
        const float* x = c.track (i).L;
        if (x == nullptr)
            return {};
        return std::vector<float> (x, x + c.length);
    }

    /** x.every (pred) over n frames, with what failed. */
    struct Every
    {
        long long bad = 0, first = -1;
        double firstValue = 0.0;
        bool ok() const { return bad == 0; }
    };

    template <typename Pred>
    Every every (const float* x, long long n, Pred pred)
    {
        Every r;
        if (x == nullptr)
        {
            r.bad = n;
            r.first = n > 0 ? 0 : -1;
            return r;
        }
        for (long long q = 0; q < n; ++q)
            if (! pred ((double) x[q], q))
            {
                if (r.bad++ == 0)
                {
                    r.first = q;
                    r.firstValue = x[q];
                }
            }
        return r;
    }

    template <typename Pred>
    Every every (const std::vector<float>& x, Pred pred)
    {
        return every (x.data(), (long long) x.size(), pred);
    }

    double peakAbs (const float* x, long long n)
    {
        double p = 0.0;
        for (long long q = 0; x != nullptr && q < n; ++q)
            p = std::max (p, std::fabs ((double) x[q]));
        return p;
    }

    //==============================================================================
    // the web's cases (test/looper-core.test.mjs)

    void firstLoopCase()
    {
        LooperCore core (SR, maxSeconds);
        const Run run = drive (core, 3 * SRF, rampInput (-1.0), {
            { 0, press (0) },
            { SRF, press (0) },                 // close after exactly 1 s
            { SRF + 10 * B, press (0) },        // DUB -> PLAY
        });
        const Recorded* len = firstLength (run);
        if (check (len != nullptr, "no 'length' event"))
        {
            check (len->e.length == SRF, "length %lld, expected %lld", len->e.length, SRF);
            check (len->frame == SRF, "length event at frame %lld, expected %lld", len->frame, SRF);
        }
        const auto& t = core.track (0);
        check (t.mode == Mode::play, "mode %s, expected play", modeName (t.mode));
        check (t.has, "has is false");
        if (! check (t.L != nullptr && core.length == SRF, "no loop of %lld frames", SRF))
            return;
        for (long long q = 10 * B; q < SRF; q += 997)
            check (near (t.L[q], ramp (q)) && near (t.R[q], -ramp (q)), "L[%lld] = %.9g, R = %.9g, expected %.9g", q, (double) t.L[q], (double) t.R[q], ramp (q));
        // playback: at absolute frame SR + k (k >= 10 B, after the dub pass) the output is L[k]
        for (long long k = 10 * B; k < SRF; k += 1001)
            check (near (run.outL[0][(std::size_t) (SRF + k)], ramp (k)), "out at %lld = %.9g, expected %.9g", k, (double) run.outL[0][(std::size_t) (SRF + k)], ramp (k));
        // the dub pass (first 10 blocks after the close) added the input onto the loop
        check (near (t.L[5], ramp (5) + ramp (SRF + 5)), "L[5] = %.9g, expected %.9g", (double) t.L[5], ramp (5) + ramp (SRF + 5));
    }

    void externalInputCase()
    {
        const long long IN = 480, OUT = 240;
        // the player plays `intended`; the engine receives it IN frames later
        const auto intended = [] (long long f) { return f >= 0 ? ramp (f) : 0.0; };
        const Input late = [intended, IN] (long long f) { return LR { intended (f - IN), 0.0 }; };
        {
            LooperCore core (SR, maxSeconds);
            core.setLatency (IN, OUT);
            std::vector<float> snapshot;
            const Run run = drive (core, 4 * SRF, late, {
                { 0, press (0) },
                { SRF, press (0) },                                     // press at 1 s
                { SRF + 8 * B, [&snapshot] (LooperCore& c, long long) { snapshot = loopCopy (c, 0); } },
            });
            const Recorded* len = firstLength (run);
            if (check (len != nullptr, "no 'length' event"))
            {
                check (len->e.length == SRF, "press-to-press length: %lld, expected %lld", len->e.length, SRF);
                check (len->frame >= SRF + IN - B && len->frame <= SRF + IN + B, "closed once the tail arrived (frame %lld)", len->frame);
            }
            // L[q] must hold intended(q) over the whole loop, including the in-flight tail
            if (check ((long long) snapshot.size() == SRF, "snapshot of %lld frames, expected %lld", (long long) snapshot.size(), SRF))
                for (long long q = 0; q < SRF; q += 499)
                {
                    if (q >= SRF - IN - OUT)
                        continue;                   // the seam gets the dub of the second cycle: checked below
                    check (near (snapshot[(std::size_t) q], intended (q), 1e-6), "L[%lld] = %.9g expected %.9g", q, (double) snapshot[(std::size_t) q], intended (q));
                }
        }
        // steady state: a marker played at loop position P (as heard) arrives IN+OUT late
        // and must be written at P. Track 1 records a full cycle.
        const long long closeFrame = SRF + IN;                  // the tail of the first loop arrived here
        {
            LooperCore core2 (SR, maxSeconds);
            core2.setLatency (IN, OUT);
            const Run run2 = drive (core2, 2 * SRF, late, { { 0, press (0) }, { SRF, press (0) } });
            const Recorded* len2 = firstLength (run2);
            if (check (len2 != nullptr, "core2: no 'length' event"))
                check (std::llabs (len2->frame - closeFrame) < B, "core2 closed at frame %lld, expected within %lld of %lld", len2->frame, B, closeFrame);
        }
        const long long A0 = (closeFrame + B - 1) / B * B + 16 * B;     // track 1 starts recording here
        const long long P = 20000;                                       // marker at loop position P (what the player hears)
        const auto posAt = [closeFrame] (long long f) { return (f - closeFrame) % SRF; };   // play head at absolute frame f
        // find the absolute frame where the heard position is P, then the marker arrives IN+OUT later
        long long markerFrame = -1;
        for (long long f = A0; f < A0 + SRF; ++f)
            if (posAt (f - OUT) == P && f > A0)
            {
                markerFrame = f + IN;
                break;
            }
        LooperCore core3 (SR, maxSeconds);
        core3.setLatency (IN, OUT);
        drive (core3, 4 * SRF, [markerFrame] (long long f) { return LR { f == markerFrame ? 1.0 : 0.0, 0.0 }; },
               { { 0, press (0) }, { SRF, press (0) }, { A0, press (1) } });
        const float* L1 = core3.track (1).L;
        if (! check (L1 != nullptr && core3.length >= SRF, "core3: track 1 has no loop of %lld frames", SRF))
            return;
        double peak = -1.0;
        long long where = -1;
        for (long long q = 0; q < SRF; ++q)
            if (L1[q] > peak)
            {
                peak = L1[q];
                where = q;
            }
        check (peak == 1.0, "peak %.9g, expected 1", peak);
        check (where == P, "marker written at %lld, expected %lld", where, P);
    }

    void secondTrackCase()
    {
        LooperCore core (SR, maxSeconds);
        const long long A = SRF + 100 * B;                  // track 1 starts recording at pos 100 B
        const Run run = drive (core, A + SRF + 50 * B, rampInput(), {
            { 0, press (0) }, { SRF, press (0) },
            { A, press (1) },
        });
        const auto& t1 = core.track (1);
        check (t1.mode == Mode::dub, "after a full cycle the track overdubs (mode %s)", modeName (t1.mode));
        const Recorded* autoDub = firstTrackEvent (run, 1, Mode::dub);
        if (check (autoDub != nullptr, "no 'track' event with track 1 in dub"))
            check (autoDub->frame >= A + SRF - B && autoDub->frame <= A + SRF + B, "auto-dub at %lld", autoDub->frame);
        // loop position (100 B + j) % SR holds the input of frame A + j; the first
        // 50 blocks were then overdubbed once more (frame A + SR + j)
        if (! check (t1.L != nullptr && core.length == SRF, "track 1 has no loop of %lld frames", SRF))
            return;
        for (long long j = 0; j < SRF; j += 777)
        {
            const long long q = (100 * B + j) % SRF;
            const double want = ramp (A + j) + (j < 50 * B ? ramp (A + SRF + j) : 0.0);
            check (near (t1.L[q], want), "L1[%lld] = %.9g expected %.9g", q, (double) t1.L[q], want);
        }
    }

    void feedbackUndoCase()
    {
        LooperCore core (SR, maxSeconds);
        drive (core, 2 * SRF, constant (1.0, 1.0), { { 0, press (0) }, { HALF, press (0, 2) } });   // close, then PLAY at once
        const auto& t = core.track (0);
        check (t.mode == Mode::play, "mode %s, expected play", modeName (t.mode));
        const auto near1 = [] (double v, long long) { return near (v, 1.0); };
        const auto near075 = [] (double v, long long) { return near (v, 0.75); };
        Every e = every (t.L, core.length, near1);
        check (e.ok(), "loop holds 1.0 (%lld frames off, first L[%lld] = %.9g)", e.bad, e.first, e.firstValue);
        core.setFeedback (0, 0.5);
        core.play();
        drive (core, SRF, constant (0.25, 0.25), { { 0, press (0) } /* -> dub */, { HALF, press (0) } /* -> play after exactly one cycle */ });
        e = every (t.L, core.length, near075);
        check (e.ok(), "after one dub pass: %.9g (%lld frames off, first L[%lld] = %.9g)", t.L != nullptr ? (double) t.L[0] : 0.0, e.bad, e.first, e.firstValue);
        check (t.undoValid, "undoValid is false");
        core.undo (0);
        e = every (t.L, core.length, near1);
        check (e.ok(), "undo restored the layer (%lld frames off, first L[%lld] = %.9g)", e.bad, e.first, e.firstValue);
        core.undo (0);
        e = every (t.L, core.length, near075);
        check (e.ok(), "undo again redoes (%lld frames off, first L[%lld] = %.9g)", e.bad, e.first, e.firstValue);
    }

    void reverseHalfCase()
    {
        LooperCore core (SR, maxSeconds);
        const long long LEN = QUARTER;
        drive (core, SRF, rampInput(), { { 0, press (0) }, { LEN, press (0) }, { LEN + B, press (0) } });
        const auto& t = core.track (0);
        if (! check (t.L != nullptr && core.length == LEN, "no loop of %lld frames (length %lld)", LEN, core.length))
            return;
        core.setReverse (0, true);
        core.play();
        Run r = drive (core, LEN, silence());
        for (long long p = 0; p < LEN; p += 101)
            check (near (r.outL[0][(std::size_t) p], t.L[LEN - 1 - p]), "reverse at %lld: %.9g, expected %.9g", p, (double) r.outL[0][(std::size_t) p], (double) t.L[LEN - 1 - p]);
        core.setHalf (0, true);         // the web's setTrack (0, { reverse: false, half: true })
        core.setReverse (0, false);
        core.play();
        r = drive (core, LEN, silence());
        for (long long p = 0; p < LEN - 2; p += 101)
        {
            const double want = (double) t.L[p / 2] * (p % 2 ? 0.5 : 1.0) + (double) t.L[p / 2 + 1] * (p % 2 ? 0.5 : 0.0);
            check (near (r.outL[0][(std::size_t) p], want, 1e-6), "half speed at %lld: %.9g, expected %.9g", p, (double) r.outL[0][(std::size_t) p], want);
        }
    }

    void syncCase()
    {
        const long long BEAT = QUARTER;                     // about 239 BPM, block-aligned
        {
            LooperCore core (SR, maxSeconds);
            core.setSnap (BEAT);
            const Run run = drive (core, 4 * BEAT, rampInput(), {
                { 0, press (0) }, { BEAT + 8 * B, press (0) } /* close -> dub */, { BEAT + 16 * B, press (0) } /* -> play */,
            });
            const Recorded* len = firstLength (run);
            if (check (len != nullptr, "no 'length' event"))
                check (len->e.length == BEAT, "length %lld, expected %lld", len->e.length, BEAT);
            const auto& t = core.track (0);
            if (check (t.L != nullptr && core.length == BEAT, "no loop of %lld frames", BEAT))
            {
                // positions 0..8B were played twice (end of cycle 1 overrun = start of cycle 2)
                check (near (t.L[5], ramp (5) + ramp (BEAT + 5)), "L[5] = %.9g, expected %.9g", (double) t.L[5], ramp (5) + ramp (BEAT + 5));
                check (near (t.L[9 * B], ramp (9 * B) + ramp (BEAT + 9 * B)), "the dub pass continued in sync (L[9 B] = %.9g, expected %.9g)",
                       (double) t.L[9 * B], ramp (9 * B) + ramp (BEAT + 9 * B));
            }
        }
        // a press just short of the beat rounds up and waits for the beat
        LooperCore core2 (SR, maxSeconds);
        core2.setSnap (BEAT);
        const Run run2 = drive (core2, 4 * BEAT, rampInput(), { { 0, press (0) }, { BEAT - 8 * B, press (0) } });
        check (core2.track (0).mode == Mode::dub, "core2 mode %s, expected dub", modeName (core2.track (0).mode));
        const Recorded* len2 = firstLength (run2);
        if (check (len2 != nullptr, "core2: no 'length' event"))
        {
            check (len2->e.length == BEAT, "core2 length %lld, expected %lld", len2->e.length, BEAT);
            check (len2->frame >= BEAT - B && len2->frame <= BEAT, "closed at the beat (frame %lld)", len2->frame);
        }
    }

    void maxLengthCase()
    {
        LooperCore core (SR, 0.5);
        const Run run = drive (core, 2 * SRF, rampInput(), { { 0, press (0) } });
        const Recorded* len = firstLength (run);
        if (check (len != nullptr, "no 'length' event"))
            check (len->e.length == SRF / 2, "length %lld, expected %lld", len->e.length, SRF / 2);
        check (core.track (0).mode == Mode::dub, "mode %s, expected dub", modeName (core.track (0).mode));
    }

    void stopPlayClearCase()
    {
        LooperCore core (SR, maxSeconds);
        drive (core, SRF, rampInput(), { { 0, press (0) }, { HALF, press (0, 2) } });
        core.stop();
        check (core.running == false, "running after stop()");
        Run r = drive (core, B * 4, silence());
        const Every silent = every (r.outL[0], [] (double v, long long) { return v == 0.0; });
        check (silent.ok(), "silent while stopped (%lld frames not 0, first at %lld = %.9g)", silent.bad, silent.first, silent.firstValue);
        core.play();
        check (core.pos == 0, "pos %lld after play(), expected 0", core.pos);
        r = drive (core, B, silence());
        if (check (core.track (0).L != nullptr, "track 0 has no loop"))
            check (near (r.outL[0][7], core.track (0).L[7]), "PLAY restarts from the top (out[7] = %.9g, L[7] = %.9g)", (double) r.outL[0][7], (double) core.track (0).L[7]);
        // STOP while recording the first loop closes it
        {
            LooperCore c2 (SR, maxSeconds);
            drive (c2, QUARTER, constant (0.5, 0.5), { { 0, press (1) } });
            c2.stop();
            drive (c2, B, silence());
            check (c2.length == QUARTER, "c2 length %lld, expected %lld", c2.length, QUARTER);
            check (c2.track (1).mode == Mode::play, "c2 track 1 mode %s, expected play", modeName (c2.track (1).mode));
        }
        core.clear (0);
        check (core.length == 0, "clearing the only track resets the loop (length %lld)", core.length);
        check (core.track (0).has == false, "track 0 still has audio after clear");
        drive (core, SRF, constant (1.0, 0.0), { { 0, press (2) }, { HALF, press (2) }, { HALF + B, press (3) } });
        check (core.track (2).has && core.track (3).has, "tracks 2 and 3: has %d %d", (int) core.track (2).has, (int) core.track (3).has);
        core.clearAll();
        bool none = true;
        for (int i = 0; i < T; ++i)
            none = none && ! core.track (i).has;
        check (none && core.length == 0 && ! core.running, "after clearAll: every track empty %d, length %lld, running %d", (int) none, core.length, (int) core.running);
    }

    void muteMetersCase()
    {
        LooperCore core (SR, maxSeconds);
        drive (core, SRF, constant (0.5, 0.5), { { 0, press (0) }, { HALF, press (0, 2) } });
        // the web's meter(): length, levels[0] = track 0's rms, input = the input's rms
        check (core.length == HALF, "meter length %lld, expected %lld", core.length, HALF);
        check (core.track (0).rms > 0.49 && core.inputRms > 0.49, "levels[0] %.9g, input %.9g", (double) core.track (0).rms, (double) core.inputRms);
        core.setMute (0, true);
        const Run r = drive (core, B, silence());
        const Every e = every (r.outL[0], [] (double v, long long) { return v == 0.0; });
        check (e.ok(), "muted track not silent (%lld frames, first at %lld = %.9g)", e.bad, e.first, e.firstValue);
    }

    void stopDropsTailCase()
    {
        LooperCore core (SR, maxSeconds);
        core.setLatency (0, 500);
        drive (core, SRF, constant (0.1, 0.1), { { 0, press (0) }, { HALF, press (0) } /* close -> dub */ });
        core.stop();                                // mid-overdub, with a 500-frame tail pending
        const auto& t = core.track (0);
        check (t.mode == Mode::play, "mode %s, expected play", modeName (t.mode));
        check (t.writing == Writing::none, "writing %s, expected none", writingName (t.writing));
        drive (core, 40 * B, constant (0.1, 0.1));   // the synth keeps ringing after STOP
        const Every e = every (t.L, core.length, [] (double v, long long) { return std::fabs (v) <= 0.2 + 1e-6; });
        check (e.ok(), "peak %.9g", peakAbs (t.L, core.length));
    }

    void stopWaitingForBeatCase()
    {
        LooperCore core (SR, maxSeconds);
        const long long BEAT = QUARTER;
        core.setSnap (BEAT);
        drive (core, BEAT + 60 * B, constant (0.5, 0.5), { { 0, press (0) } });   // in the second half of beat 2
        core.stop();                                // rounds up to 2 beats: the close waits for the frames
        check (core.running == false, "running after stop()");
        const Run run = drive (core, BEAT, constant (0.5, 0.5));
        const auto& t = core.track (0);
        check (core.length == 2 * BEAT, "length %lld, expected %lld", core.length, 2 * BEAT);
        check (firstTrackEvent (run, 0, Mode::play) != nullptr, "no 'track' event with track 0 in play");
        check (t.mode == Mode::play, "mode %s, expected play", modeName (t.mode));
        check (t.writing == Writing::none, "writing %s, expected none", writingName (t.writing));
        check (core.running == false, "running after the close");
        drive (core, 40 * B, constant (0.5, 0.5));   // input keeps coming while stopped
        const Every e = every (t.L, core.length, [] (double v, long long) { return std::fabs (v) <= 1.0 + 1e-6; });
        check (e.ok(), "peak %.9g", peakAbs (t.L, core.length));
        core.play();
        const Run r = drive (core, B, silence());
        if (check (t.L != nullptr, "track 0 has no loop"))
            check (near (r.outL[0][3], t.L[3]), "PLAY then plays the closed loop (out[3] = %.9g, L[3] = %.9g)", (double) r.outL[0][3], (double) t.L[3]);
    }

    void latencyLongerThanLoopCase()
    {
        LooperCore core (SR, maxSeconds);
        const long long LEN = QUARTER;
        drive (core, LEN + B, silence(), { { 0, press (0) }, { LEN, press (0, 2) } });
        core.setLatency (0, LEN + 3000);            // write head further back than one loop
        drive (core, LEN, constant (1.0, 1.0), { { 0, press (1) } });   // exactly one cycle: each frame written once
        const auto& t = core.track (1);
        const Every e = every (t.L, core.length, [] (double v, long long) { return v == 1.0; });
        check (e.ok(), "unwritten frames: %lld", e.bad);
    }

    void undoBuildsItselfCase()
    {
        LooperCore core (SR, maxSeconds);
        drive (core, SRF, rampInput(), { { 0, press (0) }, { HALF, press (0, 2) } });
        const auto& t = core.track (0);
        const std::vector<float> before = loopCopy (core, 0);
        core.play();
        // overdub a third of the loop only, then PLAY
        drive (core, QUARTER, constant (1.0, 0.0), { { 0, press (0) }, { QUARTER - 30 * B, press (0) } });
        check (t.mode == Mode::play, "mode %s, expected play", modeName (t.mode));
        check (t.undoValid, "the layer completed within a few blocks of the pass");
        const std::vector<float> layered = loopCopy (core, 0);
        if (! check (before.size() == (std::size_t) HALF && layered.size() == (std::size_t) HALF, "loops of %lld / %lld frames, expected %lld",
                     (long long) before.size(), (long long) layered.size(), HALF))
            return;
        check (near (layered[5], before[5] + 1.0) && near (layered[HALF - 5], before[HALF - 5]), "only the written range changed (L[5] %.9g / %.9g, L[HALF - 5] %.9g / %.9g)",
               (double) layered[5], (double) before[5], (double) layered[HALF - 5], (double) before[HALF - 5]);
        core.undo (0);
        Every e = every (t.L, core.length, [&before] (double v, long long q) { return v == (double) before[(std::size_t) q]; });
        check (e.ok(), "undo restored the exact pre-pass audio (%lld frames differ, first at %lld)", e.bad, e.first);
        core.undo (0);
        e = every (t.L, core.length, [&layered] (double v, long long q) { return v == (double) layered[(std::size_t) q]; });
        check (e.ok(), "undo again redoes (%lld frames differ, first at %lld)", e.bad, e.first);
    }

    void pauseCase()
    {
        LooperCore c (1000.0, 10.0);
        const std::vector<float> one (100, 1.0f), zero (100, 0.0f);
        Block outs (100);
        const auto process = [&c, &outs] (const std::vector<float>& in)
        {
            c.process (in.data(), in.data(), outs.pl, outs.pr, 100);
            c.clearEvents();                        // the web's process() starts a new event list
        };
        const auto all = [&outs] (float v)
        {
            return std::all_of (outs.L[0].begin(), outs.L[0].end(), [v] (float x) { return x == v; });
        };
        c.toggle (0); process (one); c.toggle (0); process (zero);       // 100-frame loop of 1s
        process (zero);
        check (all (1.0f), "track plays");
        c.toggle (0);                               // start an overdub
        c.setPaused (0, true);
        check (c.track (0).mode == Mode::play, "pausing ends the overdub (mode %s)", modeName (c.track (0).mode));
        process (zero);
        check (all (0.0f), "paused track is silent");
        const long long posBefore = c.pos;
        c.setPaused (0, false);
        process (zero);
        check (all (1.0f), "resumes");
        check (c.pos == posBefore, "transport kept running: in sync (pos %lld, expected %lld)", c.pos, posBefore);
    }

    //==============================================================================
    // C++ only

    void endPassCase()
    {
        // (1) a track overdubbing: PLAY at once, the transport keeps running, the latency tail is kept
        {
            LooperCore core (SR, maxSeconds);
            core.setLatency (0, 256);
            drive (core, HALF + 4 * B, rampInput(), { { 0, press (0) }, { HALF, press (0) } });     // close -> DUB
            const auto& t = core.track (0);
            if (check (t.mode == Mode::dub && core.length == HALF, "precondition: track 0 overdubs a loop of %lld frames (mode %s, length %lld)",
                       HALF, modeName (t.mode), core.length))
            {
                core.endPass (0);
                check (t.mode == Mode::play, "endPass on an overdub: mode %s, expected play", modeName (t.mode));
                check (core.running, "endPass on an overdub stopped the transport");
                check (t.writing == Writing::dub && t.tail == 256, "the latency tail is kept (writing %s, tail %lld, expected dub, 256)", writingName (t.writing), t.tail);
                const long long before = core.pos;
                drive (core, 4 * B, silence());
                check (core.running, "the transport stopped after endPass");
                check (core.pos == (before + 4 * B) % core.length, "play head at %lld, expected %lld", core.pos, (before + 4 * B) % core.length);
                check (t.mode == Mode::play && t.writing == Writing::none, "after the tail: mode %s, writing %s, expected play, none", modeName (t.mode), writingName (t.writing));
            }
        }
        // (2) the first loop while it records: closes straight into PLAY, transport running
        {
            LooperCore core (SR, maxSeconds);
            drive (core, HALF, rampInput(), { { 0, press (0) } });
            core.endPass (0);
            const auto& t = core.track (0);
            check (core.length == HALF, "first loop: length %lld, expected %lld", core.length, HALF);
            check (t.mode == Mode::play && t.has, "first loop: mode %s, has %d, expected play, 1", modeName (t.mode), (int) t.has);
            check (t.writing == Writing::none, "first loop: writing %s, expected none", writingName (t.writing));
            check (core.running, "first loop: the transport stopped");
            check (core.firstTrack == -1, "first loop: firstTrack %d, expected -1", core.firstTrack);
            // the loop plays, nothing is written over it (the input is 1.0 now)
            const Run run = drive (core, 4 * B, constant (1.0, 1.0));
            const Recorded* len = firstLength (run);
            check (len != nullptr && len->e.length == HALF && len->frame == 0, "no 'length' event of %lld frames at frame 0", HALF);
            check (firstTrackEvent (run, 0, Mode::dub) == nullptr, "a 'track' event with track 0 in dub");
            check (core.running && core.pos == 4 * B, "first loop: running %d, pos %lld, expected 1, %lld", (int) core.running, core.pos, 4 * B);
            if (check (t.L != nullptr, "first loop: no loop"))
                for (long long k = 0; k < 4 * B; ++k)
                    check (run.outL[0][(std::size_t) k] == t.L[k] && near (t.L[k], ramp (k)), "first loop: out[%lld] = %.9g, L = %.9g, expected %.9g",
                           k, (double) run.outL[0][(std::size_t) k], (double) t.L[k], ramp (k));
        }
        // (3) the same with an input latency: the close waits for the tail, then lands in PLAY
        {
            LooperCore core (SR, maxSeconds);
            core.setLatency (480, 0);
            drive (core, HALF, rampInput(), { { 0, press (0) } });
            core.endPass (0);
            check (core.length == 0, "with latency: closed before the tail arrived (length %lld)", core.length);
            const Run run = drive (core, 8 * B, constant (0.25, 0.25));
            const auto& t = core.track (0);
            check (core.length == HALF, "with latency: length %lld, expected %lld", core.length, HALF);
            check (t.mode == Mode::play && t.writing == Writing::none, "with latency: mode %s, writing %s, expected play, none", modeName (t.mode), writingName (t.writing));
            check (core.running && core.firstTrack == -1, "with latency: running %d, firstTrack %d", (int) core.running, core.firstTrack);
            check (firstTrackEvent (run, 0, Mode::play) != nullptr && firstTrackEvent (run, 0, Mode::dub) == nullptr, "with latency: expected a 'track' event in play and none in dub");
        }
    }

    void deferredZeroingCase()
    {
        LooperCore core (SR, maxSeconds);
        core.setDeferredZeroing (true);
        drive (core, HALF + 8 * B, rampInput(), { { 0, press (0) }, { HALF, press (0) } });     // a first loop, then DUB
        const auto& t = core.track (0);
        if (! check (core.length == HALF && t.has, "precondition: a loop of %lld frames (length %lld)", HALF, core.length))
            return;
        core.clear (0);
        check (core.isDirty (0), "clear (0) with deferred zeroing: the track is not dirty");
        check (core.length == 0 && ! t.has && t.mode == Mode::idle, "after clear: length %lld, has %d, mode %s", core.length, (int) t.has, modeName (t.mode));
        const float* mainL = core.storage().main[0][0];
        check (mainL[5000] != 0.0f, "clear () zeroed the buffer itself (main[0][0][5000] = %.9g)", (double) mainL[5000]);
        const long long req = core.takeZeroRequest (0);
        check (req >= HALF && req <= core.storage().capacity(), "zero request of %lld frames, expected %lld..%lld", req, HALF, core.storage().capacity());
        check (core.takeZeroRequest (0) == 0, "the zero request is handed out twice");
        core.toggle (0);
        check (t.mode == Mode::idle && ! core.running && core.firstTrack < 0, "toggle on a dirty track started at once (mode %s, running %d, firstTrack %d)",
               modeName (t.mode), (int) core.running, core.firstTrack);
        drive (core, 4 * B, rampInput());
        check (t.mode == Mode::idle && core.isDirty (0) && core.length == 0 && core.firstTrack < 0, "the recording started before the zeroing was done (mode %s, dirty %d)",
               modeName (t.mode), (int) core.isDirty (0));
        if (req > 0)
        {
            auto& st = core.storage();
            std::fill (st.main[0][0], st.main[0][0] + req, 0.0f);
            std::fill (st.main[0][1], st.main[0][1] + req, 0.0f);
        }
        core.zeroingDone (0);
        check (t.mode == Mode::idle, "the toggle was applied before the next block (mode %s)", modeName (t.mode));
        const Run run = drive (core, B, rampInput());
        check (t.mode == Mode::rec, "after zeroingDone, the next block did not start the recording (mode %s)", modeName (t.mode));
        check (! core.isDirty (0), "still dirty after zeroingDone and a block");
        check (core.running && core.firstTrack == 0 && core.meterPos() == B, "first loop recording: running %d, firstTrack %d, stored %lld, expected 1, 0, %lld",
               (int) core.running, core.firstTrack, core.meterPos(), B);
        check (firstTrackEvent (run, 0, Mode::rec) != nullptr, "no 'track' event with track 0 in rec");
    }

    void reRecordAfterClearCase()
    {
        const auto scenario = [] (bool deferred)
        {
            const char* how = deferred ? "deferred zeroing" : "zeroing in clear";
            LooperCore core (SR, maxSeconds);
            core.setDeferredZeroing (deferred);
            // track 0: a first loop of ramp values, PLAY at once
            drive (core, HALF + B, rampInput(), { { 0, press (0) }, { HALF, press (0, 2) } });
            if (! check (core.length == HALF && core.track (0).mode == Mode::play, "%s: precondition: track 0 plays a loop of %lld frames (length %lld, mode %s)",
                         how, HALF, core.length, modeName (core.track (0).mode)))
                return;
            // track 1: half a cycle of 1.0, then PLAY
            const auto& t = core.track (1);
            drive (core, HALF / 2, constant (1.0, 1.0), { { 0, press (1) } });
            core.toggle (1);
            const Every ones = every (t.L, core.length, [] (double v, long long) { return v == 1.0; });
            check (t.mode == Mode::play && core.length - ones.bad == HALF / 2, "%s: precondition: track 1 holds %lld frames of 1.0 (mode %s), expected %lld",
                   how, core.length - ones.bad, modeName (t.mode), HALF / 2);
            core.clear (1);
            if (deferred)
            {
                const long long req = core.takeZeroRequest (1);
                check (req >= HALF, "%s: zero request of %lld frames, expected at least %lld", how, req, HALF);
                auto& st = core.storage();
                std::fill (st.main[1][0], st.main[1][0] + req, 0.0f);
                std::fill (st.main[1][1], st.main[1][1] + req, 0.0f);
                core.zeroingDone (1);
            }
            check (! t.has && t.mode == Mode::idle && core.length == HALF, "%s: after clear (1): has %d, mode %s, length %lld", how, (int) t.has, modeName (t.mode), core.length);
            // track 1 again: a quarter cycle of 0.5, then PLAY
            const long long start = core.pos, Q = HALF / 4;
            const Run rec = drive (core, Q, constant (0.5, 0.5), { { 0, press (1) } });
            core.toggle (1);
            check (t.mode == Mode::play && t.has, "%s: track 1 mode %s, has %d, expected play, 1", how, modeName (t.mode), (int) t.has);
            const auto inQuarter = [start, Q] (long long q) { return posMod (q - start, HALF) < Q; };
            // the loop: 0.5 in the written quarter, exactly 0 everywhere else
            const Every loop = every (t.L, core.length, [&inQuarter] (double v, long long q) { return inQuarter (q) ? v == 0.5 : v == 0.0; });
            check (loop.ok(), "%s: track 1 loop: %lld frames wrong, first L[%lld] = %.9g (written quarter from %lld)", how, loop.bad, loop.first, loop.firstValue, start);
            // what it played while recording, then over one full cycle of PLAY
            const Every heardRec = every (rec.outL[1], [] (double v, long long) { return v == 0.5; });
            check (heardRec.ok(), "%s: while recording: %lld frames not 0.5, first at %lld = %.9g", how, heardRec.bad, heardRec.first, heardRec.firstValue);
            const long long from = core.pos;
            const Run played = drive (core, HALF, silence());
            const Every heard = every (played.outL[1], [&inQuarter, from] (double v, long long k)
            {
                return inQuarter ((from + k) % HALF) ? v == 0.5 : v == 0.0;
            });
            check (heard.ok(), "%s: PLAY: %lld frames wrong, first at %lld (loop position %lld) = %.9g", how, heard.bad, heard.first, (from + heard.first) % HALF, heard.firstValue);
        };
        scenario (false);
        scenario (true);
    }

    /** The review's cases: STOP drops a REC that waits for its memory; endPass while the first
     *  loop waits for its latency tail keeps the length; a half-speed read head left over from a
     *  longer loop never reads past the new one. */
    void reviewCases()
    {
        // (1) STOP drops a pending toggle (it must not restart the transport later)
        {
            LooperCore core (SR, maxSeconds);
            core.setDeferredZeroing (true);
            drive (core, HALF + B, rampInput(), { { 0, press (0) }, { HALF, press (0, 2) } });      // a loop, PLAY
            drive (core, HALF, constant (0.5, 0.5), { { 0, press (1) } });                         // track 1, one cycle
            core.toggle (1);                                                                       // -> PLAY
            core.clear (1);
            core.takeZeroRequest (1);
            core.toggle (1);                                                                       // waits for the zeroing
            check (core.track (1).pendingToggle, "precondition: the REC on the cleared track waits");
            core.stop();
            check (! core.track (1).pendingToggle, "STOP kept the waiting REC");
            core.zeroingDone (1);
            drive (core, 4 * B, silence());
            check (! core.running && core.track (1).mode == Mode::idle, "after STOP and the zeroing: running %d, track 1 %s (expected 0, idle)",
                   (int) core.running, modeName (core.track (1).mode));
        }
        // (2) endPass while the first loop waits for its input-latency tail: the length stays
        {
            LooperCore core (SR, maxSeconds);
            core.setLatency (480, 0);
            drive (core, HALF + 2 * B, rampInput(), { { 0, press (0) }, { HALF, press (0) } });   // close asked at HALF, tail on the way
            check (core.length == 0 && core.firstTrack == 0, "precondition: the first loop waits for its tail (length %lld)", core.length);
            core.endPass (0);
            drive (core, 8 * B, silence());
            check (core.length == HALF, "endPass during the close: length %lld, expected %lld", core.length, HALF);
            check (core.track (0).mode == Mode::play && core.running, "endPass during the close: mode %s, running %d (expected play, 1)",
                   modeName (core.track (0).mode), (int) core.running);
        }
        // (3) a stale half-speed read head: a long loop, CLEAR ALL, a short one recorded silent
        {
            LooperCore core (SR, maxSeconds);
            drive (core, 3 * SRF + B, constant (0.75, 0.75), { { 0, press (0) }, { 3 * SRF, press (0, 2) } });   // 3 s of 0.75
            core.setHalf (0, true);
            drive (core, 2 * SRF, silence());            // the read head well past 1 s
            check (core.track (0).rh > (double) QUARTER, "precondition: read head at %.1f", core.track (0).rh);
            core.clearAll();
            // a short loop of 0.5 (then PLAY): at half speed every sample must be 0.5, the head
            // inside the new loop (a head left past its end reads what lies beyond it)
            const Run run = drive (core, 2 * QUARTER, constant (0.5, 0.5), { { 0, press (0) }, { QUARTER, press (0, 2) } });
            long long wrong = 0;
            for (long long k = QUARTER; k < 2 * QUARTER; ++k)
                wrong += run.outL[0][(std::size_t) k] != 0.5f ? 1 : 0;
            check (wrong == 0, "a loop of 0.5 at half speed: %lld samples are not 0.5 (a read head left over from the older loop)", wrong);
            check (core.track (0).rh >= 0.0 && core.track (0).rh < (double) core.length, "read head %.1f outside the loop (%lld)", core.track (0).rh, core.length);
        }
    }

    //==============================================================================
    struct CaseDef
    {
        const char* name;
        void (*run)();
    };

    const CaseDef cases[] = {
        { "first loop: press-to-press sets the length, audio lands where it was played", firstLoopCase },
        { "external input: latency compensation puts the first loop and later passes in place", externalInputCase },
        { "a second track records one cycle in sync, then overdubs", secondTrackCase },
        { "overdub with feedback scales the old layer; undo swaps it back", feedbackUndoCase },
        { "reverse and half speed act on playback only", reverseHalfCase },
        { "SYNC: the first loop snaps to whole beats, the overrun wraps into the start", syncCase },
        { "the maximum length closes the first loop by itself", maxLengthCase },
        { "stop, play, clear and clearAll", stopPlayClearCase },
        { "mute and meters", muteMetersCase },
        { "STOP drops the latency tail: a stopped head records nothing", stopDropsTailCase },
        { "STOP while the first loop waits for its beat closes it stopped", stopWaitingForBeatCase },
        { "a latency longer than the loop still writes every frame", latencyLongerThanLoopCase },
        { "the undo layer builds itself and survives a partial pass", undoBuildsItselfCase },
        { "PAUSE silences one track, ends its overdub, and resumes in sync", pauseCase },
        { "(C++ only) endPass ends an overdub in PLAY with the transport running, and closes the first loop straight into PLAY", endPassCase },
        { "(C++ only) deferred zeroing: a cleared track records again only once its memory is zeroed", deferredZeroingCase },
        { "(C++ only) a track recorded again after clear plays exactly 0 where it has not written", reRecordAfterClearCase },
        { "(C++ only) STOP drops a waiting REC; endPass during the close keeps the length; no stale half-speed head", reviewCases },
    };
}

int main()
{
    int passed = 0, failed = 0;
    for (const auto& c : cases)
    {
        currentCase = c.name;
        caseFailures = 0;
        try
        {
            c.run();
        }
        catch (const std::exception& e)
        {
            fail (std::string ("exception: ") + e.what());
        }
        if (caseFailures == 0)
        {
            ++passed;
            std::printf ("PASS %s\n", c.name);
        }
        else
        {
            ++failed;
        }
        std::fflush (stdout);
    }
    std::printf ("\n%d cases: %d passed, %d failed\n", passed + failed, passed, failed);
    return failed == 0 ? 0 : 1;
}
