// POLY note rule (midpluck/poly/notes.h): STYLE and ARPEGGIO SENS, the C++
// twins of the rule-level tests of test/poly-engine.test.mjs (same feature
// scenes, same expected note-ons):
//   - arpThresholdDb() mapping and the shipped defaults (AUTO, 0.5)
//   - soft arpeggio notes over a ringing chord: OFF misses them, 0.5 finds the
//     clear ones, 1 the 9 dB one too; without pk0 the path stays off
//   - style B + ARPEGGIO SENS 0 is rule B exactly: a frozen copy of the C++
//     rule B of 6405ce9 (fccc4c8) decides the same events, velocities to the
//     bit, on the arpeggio scene and on a 12 000-hop pseudo-random stream
//   - CHORDS floor (absOn x 0.85 once the window fired a note), LINES stricter,
//     CHORDS opening on a 4 dB level rise
//   - AUTO: chordal strums switch LINES -> CHORDS, a single line brings it back
//   - run-time switches take effect at the next hop; entering AUTO restarts in
//     LINES with the history kept; reset() restarts in LINES; arpSens 0 mid-run
//   - every constant and edge of the two controls, with scenes either side of
//     each threshold (the scenes of poly-engine.test.mjs, same expected
//     note-ons): the arpeggio reference window (hops t-37..t-9, 29 of them),
//     earliest hop, share, floor, gate, odd guard, refractory, the harmonic
//     guard with and without the other arpeggio candidates, the window's note
//     (fired), the switch-off; the CHORDS floor, LINES absOn / riseX, CHORDS
//     riseDb; AUTO hysteresis edges and window, attack-group span, arpeggio
//     note-ons in the estimate, re-entering AUTO
//   - the arpeggio hum guard (frameAmp / pk0Edge): frame rise 12 dB, margin
//     3 dB, edge flag, off without its inputs, window path untouched
// The hop-for-hop equivalence with notes.js itself is checked end to end by
// dump_events against test/poly-dump-events.mjs (GuitarSet) and by ctest
// oracle_synthetic (test/render-plucks.mjs); both rules are held to the
// study's own classes by test_poly_rule_golden (golden/poly_rule_golden.txt).
#include "poly_test_util.h"
#include "midpluck/poly/notes.h"
#include "midpluck/poly/v8math.h"
#include "midpluck/jsmath.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
    using namespace polytest;
    using namespace midpluck;
    using namespace midpluck::poly;

    // ---- rule B as shipped at 6405ce9 (plugin/dsp/src/poly/notes.cpp of fccc4c8), frozen here
    class RuleB
    {
    public:
        RuleB() { for (int m = 0; m < N_PITCH; m++) { live[m] = false; orderList[m] = 0; cond[m] = 0; } for (double& l : levels) l = INF; }

        void step (const double* P, double level, double flux, const double* odd, const double* low, RuleEventList& out)
        {
            const long long tt = t;
            const double td = static_cast<double> (tt);
            const bool gated = level < gateDb;
            if (gated) { if (++quietHops >= silenceHops && nVoices > 0) flush (out, tt); }
            else quietHops = 0;
            levels[tt & 7] = level;
            double past = INF;
            for (int d = 3; d <= 6; d++) if (tt - d >= 0) past = js::min (past, levels[(tt - d) & 7]);
            const double rise = level - past;
            const bool raw = (flux >= fluxThr && rise >= riseDb) || flux >= 2 * fluxThr;
            const int pRow = static_cast<int> (tt % 8) * N_PITCH;
            for (int m = 0; m < N_PITCH; m++) Phist[pRow + m] = P[m];
            if (raw && (td - lastOnset >= refractory || (td - lastOnset <= 4 && flux >= 1.5 * lastFlux)))
            {
                lastOnset = td; lastFlux = flux; onsetHop = td; winHop = td;
                for (std::uint8_t& f : fired) f = 0;
                const long long bh = tt - 4 > 0 ? tt - 4 : 0;
                const int bRow0 = static_cast<int> (bh % 8) * N_PITCH;
                for (int m = 0; m < N_PITCH; m++) trough[m] = Phist[bRow0 + m];
            }
            else if (raw && td - winHop <= windowHops) winHop = td;
            double S = 0;
            for (int m = 0; m < N_PITCH; m++) S += P[m];
            const int bRow = static_cast<int> (tt % 4) * N_PITCH;
            for (int m = 0; m < N_PITCH; m++) baseHist[bRow + m] = (P[m] > absOn && P[m] > frac * S) ? 1 : 0;
            const double since = td - winHop;
            const bool inWin = ! gated && onsetHop >= 0 && since <= windowHops && td - onsetHop >= minDelay;
            bool any = false;
            if (inWin)
            {
                const double riseFloor = absOn / 4;
                for (int m = 0; m < N_PITCH; m++)
                {
                    std::uint8_t c = 1;
                    for (int d = 0; d < agree && c; d++) { if (tt - d < 0) { c = 0; break; } c = baseHist[static_cast<int> ((tt - d) % 4) * N_PITCH + m]; }
                    if (c && lowGuard > 0 && ! (low[m] >= lowGuard)) c = 0;
                    if (c && ! (P[m] >= riseX * js::max (trough[m], riseFloor))) c = 0;
                    if (c && ! (odd[m] >= octOdd)) c = 0;
                    cond[m] = c;
                    if (c) any = true;
                }
            }
            else for (std::uint8_t& c : cond) c = 0;
            for (int m = 0; m < N_PITCH; m++) if (P[m] < trough[m]) trough[m] = P[m];
            if (nVoices > 0)
            {
                const double offGain = std::pow (10.0, -releaseDb / 20);
                const double floor = absOn / 4;
                int i = 0;
                while (i < nVoices)
                {
                    const int m = orderList[i];
                    Voice& v = voices[m];
                    const double x = P[m];
                    if (x > v.peak) v.peak = x;
                    bool removed = false;
                    if (x < v.peak * offGain || x < floor) { if (++v.below >= offHops) { noteOff (m, tt, out); removed = true; } }
                    else v.below = 0;
                    if (! removed) i++;
                }
            }
            if (any)
            {
                for (int m = 0; m < N_PITCH; m++)
                {
                    if (! cond[m] || fired[m]) continue;
                    const bool hasV = live[m];
                    if (hasV && td - static_cast<double> (voices[m].on) < refractory) continue;
                    if (m - 12 >= 0 && octUp > 0 && live[m - 12] && P[m] < octUp * P[m - 12]) continue;
                    bool ghost = false;
                    for (int d : { 12, 19, 24, 28, 31 })
                    {
                        const int q = m - d;
                        if (q >= 0 && (live[q] || cond[q]) && P[q] > harmUp * P[m]) { ghost = true; break; }
                    }
                    if (ghost) continue;
                    if (hasV) noteOff (m, tt, out);
                    if (nVoices >= maxVoices)
                    {
                        int weakest = -1;
                        double wval = INF;
                        for (int i = 0; i < nVoices; i++) { const int q = orderList[i]; if (P[q] < wval) { wval = P[q]; weakest = q; } }
                        if (wval >= P[m]) continue;
                        noteOff (weakest, tt, out);
                    }
                    const double vel = js::min (1.0, js::max (0.1, (20 * v8math::log10 (js::max (P[m], 1e-9)) + 50) / 30));
                    voices[m] = { tt, P[m], 0, vel };
                    live[m] = true;
                    orderList[nVoices++] = m;
                    fired[m] = 1;
                    RuleEvent e;
                    e.on = true; e.midi = m + PITCH_LO; e.vel = vel; e.hop = tt;
                    out.push (e);
                }
            }
            t = tt + 1;
        }

        void flush (RuleEventList& out, long long hop) { const long long h = hop > 0 ? hop : 0; while (nVoices > 0) noteOff (orderList[0], h, out); }
        void flush (RuleEventList& out) { flush (out, t - 1); }

    private:
        static constexpr double INF = std::numeric_limits<double>::infinity();
        static constexpr double absOn = 0.008, frac = 0.12, riseX = 2.5, fluxThr = 2.25, riseDb = 6.0, releaseDb = 20.0;
        static constexpr double offHops = 9, windowHops = 15, refractory = 20, octOdd = 0.25, octUp = 0.5, maxVoices = 6;
        static constexpr double agree = 1, minDelay = 0, lowGuard = 0.0, harmUp = 1.0, gateDb = -60, silenceHops = 190;
        struct Voice { long long on = 0; double peak = 0; int below = 0; double vel = 0; };
        void noteOff (int m, long long hop, RuleEventList& out)
        {
            if (live[m])
            {
                live[m] = false;
                int i = 0;
                while (i < nVoices && orderList[i] != m) i++;
                for (; i + 1 < nVoices; i++) orderList[i] = orderList[i + 1];
                nVoices--;
            }
            RuleEvent e;
            e.on = false; e.midi = m + PITCH_LO; e.hop = hop;
            out.push (e);
        }
        long long t = 0;
        double levels[8];
        double Phist[8 * N_PITCH] = {};
        std::uint8_t baseHist[4 * N_PITCH] = {};
        double trough[N_PITCH] = {};
        std::uint8_t fired[N_PITCH] = {};
        std::uint8_t cond[N_PITCH];
        double lastOnset = -1e9, lastFlux = 0, onsetHop = -1e6, winHop = -1e6;
        long long quietHops = 0;
        Voice voices[N_PITCH];
        bool live[N_PITCH];
        int orderList[N_PITCH];
        int nVoices = 0;
    };

    // ---- feature scenes (scene() of test/poly-engine.test.mjs)
    struct SceneNote
    {
        int m = 0;
        double at = 0, amp = 0, ramp = 1, decay = 0.995;
        bool soft = false;
        double flux = 6, rise = 0, pkBase = 0, odd = -1;   // odd < 0: undefined
    };

    struct Frame
    {
        double P[N_PITCH], odd[N_PITCH], low[N_PITCH], pk0[N_PITCH];
        double level = -20, flux = 0.5;
        double frameAmp = 1;                 // hum guard inputs (runRuleT with guard)
        std::uint8_t edge[N_PITCH] = {};
    };

    std::vector<Frame> scene (int hops, const std::vector<SceneNote>& notes, double level = -20, double noise = 2e-4)
    {
        std::vector<Frame> frames (static_cast<size_t> (hops));
        for (int t = 0; t < hops; t++)
        {
            Frame& f = frames[static_cast<size_t> (t)];
            for (int m = 0; m < N_PITCH; m++) { f.P[m] = noise; f.pk0[m] = noise; f.odd[m] = 1; f.low[m] = 1; }
            double flux = 0.5, lvl = level;
            for (const SceneNote& n : notes)
            {
                f.pk0[n.m] += n.pkBase;
                if (t < n.at) continue;
                const double k = t - n.at;
                const double a = n.amp * js::min (1.0, (k + 1) / n.ramp) * std::pow (n.decay, k);
                f.P[n.m] += a;
                f.pk0[n.m] += a;
                if (n.odd >= 0) f.odd[n.m] = n.odd;
                if (k == 0 && ! n.soft) { flux = js::max (flux, n.flux); lvl += n.rise; }
            }
            f.level = lvl;
            f.flux = flux;
        }
        return frames;
    }

    /** custom() of the JS test: flat stream (P and pk0 at `noise`, flux 0.5,
     *  odd and low 1, frameAmp 1, no edge flag), shaped by edit(t, frame). */
    std::vector<Frame> custom (int hops, const std::function<void (int, Frame&)>& edit, double level = -20, double noise = 2e-4)
    {
        std::vector<Frame> frames (static_cast<size_t> (hops));
        for (int t = 0; t < hops; t++)
        {
            Frame& f = frames[static_cast<size_t> (t)];
            for (int m = 0; m < N_PITCH; m++) { f.P[m] = noise; f.pk0[m] = noise; f.odd[m] = 1; f.low[m] = 1; f.edge[m] = 0; }
            f.level = level;
            f.flux = 0.5;
            f.frameAmp = 1;
            edit (t, f);
        }
        return frames;
    }

    struct Ev
    {
        bool on, arp;
        int midi;
        long long hop;
        double vel;
        Style style;
    };

    /** Runs a rule over frames (`at` callbacks run before their hop); flushes at the end. */
    std::vector<Ev> runRule (NoteRule& rule, const std::vector<Frame>& frames, bool withPk0 = true,
                             const std::map<int, std::function<void (NoteRule&)>>& at = {}, size_t from = 0, size_t to = SIZE_MAX)
    {
        std::vector<Ev> ev;
        auto out = std::make_unique<RuleEventList>();
        for (size_t t = from; t < frames.size() && t < to; t++)
        {
            const auto it = at.find (static_cast<int> (t));
            if (it != at.end()) it->second (rule);
            const Frame& f = frames[t];
            out->clear();
            rule.step (f.P, f.level, f.flux, f.odd, f.low, *out, withPk0 ? f.pk0 : nullptr);
            PT_CHECK (out->dropped == 0, "dropped %d", out->dropped);
            for (int i = 0; i < out->count; i++)
            {
                const RuleEvent& e = out->items[i];
                ev.push_back ({ e.on, e.arp, e.midi, e.hop, e.vel, rule.styleNow() });
            }
        }
        if (to == SIZE_MAX)
        {
            out->clear();
            rule.flush (*out);
            for (int i = 0; i < out->count; i++)
            {
                const RuleEvent& e = out->items[i];
                ev.push_back ({ e.on, e.arp, e.midi, e.hop, e.vel, rule.styleNow() });
            }
        }
        return ev;
    }

    struct TraceRow { double est; Style style; long long sw; };

    /** runRule() with a per-hop trace (autoEst, styleNow, autoSwitches after the
     *  hop) and, with `guard`, the hum guard inputs of the frames. */
    std::vector<Ev> runRuleT (NoteRule& rule, const std::vector<Frame>& frames,
                              const std::map<int, std::function<void (NoteRule&)>>& at = {},
                              std::vector<TraceRow>* trace = nullptr, bool guard = false)
    {
        std::vector<Ev> ev;
        auto out = std::make_unique<RuleEventList>();
        for (size_t t = 0; t < frames.size(); t++)
        {
            const auto it = at.find (static_cast<int> (t));
            if (it != at.end()) it->second (rule);
            const Frame& f = frames[t];
            out->clear();
            rule.step (f.P, f.level, f.flux, f.odd, f.low, *out, f.pk0, guard ? &f.frameAmp : nullptr, guard ? f.edge : nullptr);
            PT_CHECK (out->dropped == 0, "dropped %d", out->dropped);
            for (int i = 0; i < out->count; i++)
            {
                const RuleEvent& e = out->items[i];
                ev.push_back ({ e.on, e.arp, e.midi, e.hop, e.vel, rule.styleNow() });
            }
            if (trace) trace->push_back ({ rule.autoEst(), rule.styleNow(), rule.autoSwitches() });
        }
        out->clear();
        rule.flush (*out);
        for (int i = 0; i < out->count; i++)
        {
            const RuleEvent& e = out->items[i];
            ev.push_back ({ e.on, e.arp, e.midi, e.hop, e.vel, rule.styleNow() });
        }
        return ev;
    }

    /** The hops where a trace's style changed, from a fresh rule's LINES: "chords@81 lines@561". */
    std::string styleChanges (const std::vector<TraceRow>& tr)
    {
        std::string s;
        Style prev = Style::Lines;
        for (size_t t = 0; t < tr.size(); t++)
            if (tr[t].style != prev)
            {
                if (! s.empty()) s += ' ';
                s += std::string (styleName (tr[t].style)) + "@" + std::to_string (t);
                prev = tr[t].style;
            }
        return s;
    }

    /** "m@hop" per note-on, 'a' appended for the arpeggio path (onsOf of the JS test). */
    std::string onsOf (const std::vector<Ev>& ev)
    {
        std::string s;
        for (const Ev& e : ev)
        {
            if (! e.on) continue;
            if (! s.empty()) s += ' ';
            s += std::to_string (e.midi - PITCH_LO) + "@" + std::to_string (e.hop) + (e.arp ? "a" : "");
        }
        return s;
    }

    bool sameEvents (const std::vector<Ev>& a, const std::vector<Ev>& b)
    {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); i++)
            if (a[i].on != b[i].on || a[i].arp != b[i].arp || a[i].midi != b[i].midi || a[i].hop != b[i].hop
                || std::memcmp (&a[i].vel, &b[i].vel, 8) != 0)
                return false;
        return true;
    }

    NoteRuleParams rp (Style s, double sens)
    {
        NoteRuleParams p;
        p.style = s;
        p.arpSens = sens;
        p.velMode = VelMode::P;     // the twin RuleB and the pinned strings use the prototype's velocity
        p.harmUp = 1.0;             // ... and the study's ghost guard (2.0 shipped since 29 October 2026)
        return p;
    }

    // A C major chord (C3 E3 G3) strummed at hop 40 rings while soft notes come in
    // without any attack the onset detector sees: A3, D4 and F4 rise 34 dB at
    // their fundamental, A4 only 9 dB (a string already sounding under it).
    std::vector<SceneNote> arpScene()
    {
        std::vector<SceneNote> s;
        for (int m : { 8, 12, 15 }) { SceneNote n; n.m = m; n.at = 40; n.amp = 0.05; n.decay = 0.999; s.push_back (n); }
        constexpr int soft[4] = { 17, 22, 25, 29 };
        for (int i = 0; i < 4; i++)
        {
            SceneNote n;
            n.m = soft[i];
            n.at = 200 + 80 * i;
            n.amp = 0.03;
            n.ramp = 3;
            n.soft = true;
            if (n.m == 29) n.pkBase = 0.0165;
            s.push_back (n);
        }
        return s;
    }

    /** rnd() of the JS test: LCG, (seed * 1664525 + 1013904223) >>> 0, / 2^32. */
    struct Rnd01
    {
        std::uint32_t s;
        explicit Rnd01 (std::uint32_t seed) : s (seed) {}
        double operator()() { s = s * 1664525u + 1013904223u; return s / 4294967296.0; }
    };
}

int main()
{
    // ---- threshold mapping and the shipped defaults
    {
        PT_CHECK (std::isnan (arpThresholdDb (0)), "0 -> off");
        PT_CHECK (std::isnan (arpThresholdDb (-1)), "-1 -> off");
        PT_CHECK (std::isnan (arpThresholdDb (js::NaN)), "NaN -> off");
        PT_CHECK (arpThresholdDb (0.5) == 12, "0.5 -> %g", arpThresholdDb (0.5));
        PT_CHECK (arpThresholdDb (0.75) == 9, "0.75 -> %g", arpThresholdDb (0.75));
        PT_CHECK (arpThresholdDb (1) == 6, "1 -> %g", arpThresholdDb (1));
        PT_CHECK (arpThresholdDb (3) == 6, "3 -> %g", arpThresholdDb (3));
        const NoteRuleParams d;
        PT_CHECK (d.style == Style::Auto && d.arpSens == 0.5, "shipped default: style %s, arpSens %g", styleName (d.style), d.arpSens);
        PT_CHECK (d.absChordN == 0 && d.absChordK == 0.85, "absChordN / absChordK defaults");
        PT_CHECK (STYLE_CHORDS.absOn == 0.0135 && STYLE_CHORDS.riseX == 2.5 && STYLE_CHORDS.riseDb == 4 && STYLE_CHORDS.absChordN == 1 && STYLE_CHORDS.absChordK == 0.85, "CHORDS preset");
        PT_CHECK (STYLE_LINES.absOn == 0.015 && STYLE_LINES.riseX == 4 && STYLE_LINES.riseDb == 6 && STYLE_LINES.absChordN == 0 && STYLE_LINES.absChordK == 0.85, "LINES preset");
        PT_CHECK (AUTO.group == 19 && AUTO.win == 750 && AUTO.on == 1.5 && AUTO.off == 1.3, "AUTO constants");
        NoteRule r;
        PT_CHECK (r.styleNow() == Style::Lines && r.autoEst() == 0 && r.autoSwitches() == 0, "a fresh AUTO rule starts in LINES");
        PT_CHECK (std::string (styleName (Style::B)) == "b" && std::string (styleName (Style::Auto)) == "auto", "style names");
    }

    // ---- ARPEGGIO SENS: soft arpeggio notes over a ringing chord
    {
        const auto frames = scene (560, arpScene());
        auto got = [&] (double sens) { NoteRule r (rp (Style::B, sens)); return onsOf (runRule (r, frames)); };
        const std::string g0 = got (0), g5 = got (0.5), g1 = got (1);
        PT_CHECK (g0 == "8@40 12@40 15@40", "OFF: %s", g0.c_str());
        PT_CHECK (g5 == "8@40 12@40 15@40 17@201a 22@281a 25@361a", "0.5: %s", g5.c_str());
        PT_CHECK (g1 == "8@40 12@40 15@40 17@201a 22@281a 25@361a 29@442a", "1: %s", g1.c_str());
        NoteRule d;
        const std::string gd = onsOf (runRule (d, frames));
        PT_CHECK (gd == "8@40 12@40 15@40 17@202a 22@282a 25@362a", "shipped default: %s", gd.c_str());   // LINES absOn 0.015 since 29 October 2026: the arpeggio notes clear it one hop later
        NoteRule np (rp (Style::B, 0.5));
        const std::string gn = onsOf (runRule (np, frames, false));
        PT_CHECK (gn == "8@40 12@40 15@40", "without pk0 the path stays off: %s", gn.c_str());
    }

    // ---- style B + ARPEGGIO SENS 0 is rule B (frozen 6405ce9 copy), hop by hop
    {
        Rnd01 rnd (7);
        std::vector<SceneNote> notes;
        for (int t = 20; t < 12000; t += 15 + static_cast<int> (std::floor (rnd() * 120)))
        {
            const int n = 1 + static_cast<int> (std::floor (rnd() * 7));
            for (int i = 0; i < n; i++)
            {
                SceneNote s;   // the JS object literal evaluates its rnd() calls in this order
                s.m = static_cast<int> (std::floor (rnd() * N_PITCH));
                s.at = t + std::floor (rnd() * 8);
                s.amp = 0.004 + 0.06 * rnd();
                s.ramp = 1 + std::floor (rnd() * 3);
                s.decay = 0.98 + 0.019 * rnd();
                s.soft = rnd() < 0.3;
                s.flux = 2 + 5 * rnd();
                s.rise = 8 * rnd();
                s.odd = rnd() < 0.1 ? 0.2 : 1;
                notes.push_back (s);
            }
        }
        struct Case { const char* label; std::vector<Frame> frames; size_t minOns; };
        std::vector<Case> cases;
        cases.push_back ({ "arpeggio scene", scene (560, arpScene()), 3 });
        cases.push_back ({ "random stream", scene (12000, notes), 151 });
        auto& rf = cases[1].frames;
        for (size_t t = 0; t < rf.size(); t++)
            if (t % 997 < 3 || (t > 5000 && t < 5250) || (t > 9000 && t < 9400)) rf[t].level = -75;
        for (const Case& c : cases)
        {
            NoteRule a (rp (Style::B, 0));
            const auto ea = runRule (a, c.frames);
            RuleB b;
            std::vector<Ev> eb;
            auto out = std::make_unique<RuleEventList>();
            for (const Frame& f : c.frames)
            {
                out->clear();
                b.step (f.P, f.level, f.flux, f.odd, f.low, *out);
                for (int i = 0; i < out->count; i++) eb.push_back ({ out->items[i].on, false, out->items[i].midi, out->items[i].hop, out->items[i].vel, Style::B });
            }
            out->clear();
            b.flush (*out);
            for (int i = 0; i < out->count; i++) eb.push_back ({ out->items[i].on, false, out->items[i].midi, out->items[i].hop, out->items[i].vel, Style::B });
            size_t ons = 0;
            for (const Ev& e : ea) if (e.on) ons++;
            PT_CHECK (sameEvents (ea, eb), "%s: %zu vs %zu events (style B + 0 against frozen rule B)", c.label, ea.size(), eb.size());
            PT_CHECK (ons >= c.minOns, "%s: %zu note-ons", c.label, ons);
        }
    }

    // ---- CHORDS floor: once the window fired a note, a string just under absOn comes in
    //      (E3 at P 0.0125: CHORDS absOn 0.0135, floor 0.011475; LINES 0.015; rule B 0.008 takes it at once)
    {
        std::vector<SceneNote> strum (2);
        strum[0].m = 17; strum[0].at = 50; strum[0].amp = 0.04;
        strum[1].m = 12; strum[1].at = 50; strum[1].amp = 0.0123;
        const auto frames = scene (200, strum);
        auto got = [&] (Style s, const std::vector<Frame>& f) { NoteRule r (rp (s, 0)); return onsOf (runRule (r, f)); };
        PT_CHECK (got (Style::Chords, frames) == "17@50 12@51", "CHORDS: %s", got (Style::Chords, frames).c_str());
        PT_CHECK (got (Style::B, frames) == "12@50 17@50", "B: %s", got (Style::B, frames).c_str());
        PT_CHECK (got (Style::Lines, frames) == "17@50", "LINES: %s", got (Style::Lines, frames).c_str());
        const auto alone = scene (200, { strum[1] });
        PT_CHECK (got (Style::Chords, alone).empty(), "alone: %s", got (Style::Chords, alone).c_str());
        // the floor counts the notes of the CURRENT window: a note fired in an
        // earlier window does not lower the next one's threshold
        std::vector<SceneNote> two (2);
        two[0].m = 17; two[0].at = 50; two[0].amp = 0.04; two[0].decay = 0.97;
        two[1].m = 12; two[1].at = 200; two[1].amp = 0.0123;
        const std::string g2 = got (Style::Chords, scene (300, two));
        PT_CHECK (g2 == "17@50", "a quiet string alone in a later window: %s", g2.c_str());
    }

    // ---- AUTO hysteresis edges: an estimate of exactly 1.5 enters CHORDS, exactly 1.3 returns to LINES
    {
        auto switches = [] (const std::vector<Frame>& frames)
        {
            std::vector<std::pair<long long, Style>> sw;
            NoteRule r (rp (Style::Auto, 0));
            auto out = std::make_unique<RuleEventList>();
            Style prev = r.styleNow();
            for (size_t t = 0; t < frames.size(); t++)
            {
                out->clear();
                r.step (frames[t].P, frames[t].level, frames[t].flux, frames[t].odd, frames[t].low, *out, frames[t].pk0);
                if (r.styleNow() != prev) { sw.push_back ({ static_cast<long long> (t), r.styleNow() }); prev = r.styleNow(); }
            }
            return sw;
        };
        // a single note (group of 1) then a dyad (group of 2): 3 / 2 = 1.5 after hop 80
        std::vector<SceneNote> a (3);
        a[0].m = 8; a[0].at = 20; a[0].amp = 0.05; a[0].decay = 0.97;
        a[1].m = 12; a[1].at = 80; a[1].amp = 0.05; a[1].decay = 0.97;
        a[2].m = 15; a[2].at = 80; a[2].amp = 0.05; a[2].decay = 0.97;
        const auto sa = switches (scene (200, a));
        PT_CHECK (sa.size() == 1 && sa[0].first == 81 && sa[0].second == Style::Chords, "1.5: %zu switches, first at %lld", sa.size(), sa.empty() ? -1LL : sa[0].first);
        // a 4-note strum (CHORDS from hop 21), then single notes every 60 hops:
        // after the 9th (hop 560) the estimate is 13 / 10 = 1.3 exactly
        std::vector<SceneNote> b;
        for (int m : { 8, 12, 15, 18 }) { SceneNote n; n.m = m; n.at = 20; n.amp = 0.05; n.decay = 0.98; b.push_back (n); }
        for (int k = 1; k <= 11; k++) { SceneNote n; n.m = 22 + (k % 5); n.at = 20 + 60 * k; n.amp = 0.05; n.decay = 0.97; b.push_back (n); }
        const auto sb = switches (scene (760, b));
        PT_CHECK (sb.size() == 2 && sb[0].first == 21 && sb[0].second == Style::Chords && sb[1].first == 561 && sb[1].second == Style::Lines,
                  "1.3: %zu switches, at %lld and %lld", sb.size(), sb.size() > 0 ? sb[0].first : -1LL, sb.size() > 1 ? sb[1].first : -1LL);
    }

    // ---- LINES stricter (absOn 0.015, riseX 4); CHORDS opens on a 4 dB level rise
    {
        auto got = [] (const std::vector<Frame>& f)
        {
            std::string s;
            for (Style st : { Style::B, Style::Chords, Style::Lines }) { NoteRule r (rp (st, 0)); s += "[" + onsOf (runRule (r, f)) + "]"; }
            return s;
        };
        SceneNote a; a.m = 20; a.at = 50; a.amp = 0.0145; a.decay = 1;    // P 0.0147: over CHORDS 0.0135, under LINES 0.015
        const std::string g1 = got (scene (150, { a }));
        PT_CHECK (g1 == "[20@50][20@50][]", "P 0.0147: %s", g1.c_str());
        SceneNote r1; r1.m = 20; r1.at = 30; r1.amp = 0.02; r1.decay = 1;
        SceneNote r2; r2.m = 20; r2.at = 130; r2.amp = 0.04; r2.decay = 1;
        const std::string g2 = got (scene (200, { r1, r2 }));
        PT_CHECK (g2 == "[20@30 20@130][20@30 20@130][20@30]", "re-strike x3: %s", g2.c_str());
        SceneNote f; f.m = 20; f.at = 50; f.amp = 0.03; f.flux = 3; f.rise = 5;
        const std::string g3 = got (scene (150, { f }));
        PT_CHECK (g3 == "[][20@50][]", "flux 3, 5 dB: %s", g3.c_str());
    }

    // ---- AUTO: chordal strums switch to CHORDS, a single line brings it back to LINES
    {
        std::vector<SceneNote> notes;
        for (int k = 0; k < 8; k++)
            for (int m : { 8, 12, 15 }) { SceneNote n; n.m = m; n.at = 20 + 100 * k; n.amp = 0.05; n.decay = 0.98; notes.push_back (n); }
        for (int k = 0; k < 30; k++) { SceneNote n; n.m = 20 + (k % 5); n.at = 900 + 60 * k; n.amp = 0.05; n.decay = 0.97; notes.push_back (n); }
        const auto frames = scene (2900, notes);
        NoteRule r (rp (Style::Auto, 0));
        const auto ev = runRule (r, frames);
        long long toChords = -1, toLines = -1;
        Style prev = Style::Lines;
        NoteRule probe (rp (Style::Auto, 0));
        auto out = std::make_unique<RuleEventList>();
        for (size_t t = 0; t < frames.size(); t++)
        {
            out->clear();
            probe.step (frames[t].P, frames[t].level, frames[t].flux, frames[t].odd, frames[t].low, *out, frames[t].pk0);
            if (probe.styleNow() != prev)
            {
                if (probe.styleNow() == Style::Chords && toChords < 0) toChords = static_cast<long long> (t);
                if (probe.styleNow() == Style::Lines && toChords >= 0 && toLines < 0) toLines = static_cast<long long> (t);
                prev = probe.styleNow();
            }
        }
        PT_CHECK (r.autoSwitches() == 2, "AUTO switches %lld (LINES -> CHORDS -> LINES expected)", r.autoSwitches());
        PT_CHECK (toChords > 20 && toChords < 140, "CHORDS after the second strum, at hop %lld", toChords);
        PT_CHECK (toLines > 900 && toLines < 900 + 750 + 20, "back to LINES within 750 hops of the line, at hop %lld", toLines);
        size_t lineOns = 0;
        for (const Ev& e : ev) if (e.on && e.hop >= 900) lineOns++;
        PT_CHECK (lineOns == 30, "every line note once: %zu", lineOns);
        PT_CHECK (r.autoEst() > 0.99 && r.autoEst() < 1.01, "estimate at the end %g", r.autoEst());
    }

    // ---- run-time switches, entering AUTO, reset(), ARPEGGIO SENS off mid-run
    {
        std::vector<SceneNote> strums;
        for (int k = 0; k < 8; k++)
            for (int m : { 8, 12, 15 }) { SceneNote n; n.m = m; n.at = 20 + 100 * k; n.amp = 0.05; n.decay = 0.98; strums.push_back (n); }
        const auto frames = scene (900, strums);
        NoteRule pureR (rp (Style::Lines, 0));
        const auto pure = runRule (pureR, frames);
        NoteRule swR (rp (Style::Lines, 0));
        const auto sw = runRule (swR, frames, true, { { 450, [] (NoteRule& r) { r.p.style = Style::Chords; } } });
        std::vector<Ev> a, b;
        for (const Ev& e : sw) if (e.hop < 450) a.push_back (e);
        for (const Ev& e : pure) if (e.hop < 450) b.push_back (e);
        PT_CHECK (sameEvents (a, b), "hops < 450 unchanged by a switch at 450");
        bool allChords = true;
        for (const Ev& e : sw) if (e.hop >= 450 && e.on && e.style != Style::Chords) allChords = false;
        PT_CHECK (allChords, "the new style rules hop 450 on");

        NoteRule r (rp (Style::Chords, 0));
        runRule (r, frames, true, {}, 0, 500);
        PT_CHECK (r.autoEst() >= AUTO.on, "estimate %g", r.autoEst());
        r.p.style = Style::Auto;
        auto out = std::make_unique<RuleEventList>();
        r.step (frames[500].P, frames[500].level, frames[500].flux, frames[500].odd, frames[500].low, *out, frames[500].pk0);
        PT_CHECK (r.styleNow() == Style::Chords, "entering AUTO after chords: %s", styleName (r.styleNow()));
        PT_CHECK (r.autoSwitches() == 1, "that switch is counted: %lld", r.autoSwitches());
        r.reset();
        PT_CHECK (r.styleNow() == Style::Lines && r.autoEst() == 0 && r.autoSwitches() == 0, "reset: %s %g %lld", styleName (r.styleNow()), r.autoEst(), r.autoSwitches());

        NoteRule q (rp (Style::B, 0.5));
        const std::string g = onsOf (runRule (q, scene (560, arpScene()), true, { { 250, [] (NoteRule& x) { x.p.arpSens = 0; } } }));
        PT_CHECK (g == "8@40 12@40 15@40 17@201a", "arpSens 0 at hop 250: %s", g.c_str());

        // writing the style already set restarts nothing: AUTO keeps CHORDS
        NoteRule k (rp (Style::Auto, 0));
        runRule (k, frames, true, {}, 0, 400);
        PT_CHECK (k.styleNow() == Style::Chords, "AUTO on strums: %s", styleName (k.styleNow()));
        const long long sw0 = k.autoSwitches();
        runRule (k, frames, true, { { 400, [] (NoteRule& x) { x.p.style = Style::Auto; } } }, 400, 401);
        PT_CHECK (k.styleNow() == Style::Chords && k.autoSwitches() == sw0, "same style written again: %s, switches %lld -> %lld", styleName (k.styleNow()), sw0, k.autoSwitches());
    }

    // ---- ARPEGGIO SENS: the reference is the mean pk0 of hops t-37..t-9; the earliest note is at hop 38
    // (slopes of a steady exponential pk0 ramp whose rise over that mean is
    // 11.85 / 12.15 dB: one hop more or less at either end of the window, or
    // a mean over 28 hops, moves r1 by 0.2-0.4 dB and crosses 12 dB)
    {
        auto b = [] { return NoteRule (rp (Style::B, 0.5)); };
        SceneNote n; n.m = 17; n.at = 36; n.amp = 0.03; n.soft = true;
        { NoteRule r = b(); const std::string g = onsOf (runRule (r, scene (120, { n }))); PT_CHECK (g == "17@38a", "earliest: %s", g.c_str()); }
        auto ramp = [] (double g)
        {
            return custom (140, [g] (int t, Frame& f) { f.P[17] = 0.03; f.pk0[17] = 1e-4 * std::pow (10.0, g * (t - 20 > 0 ? t - 20 : 0) / 20); });
        };
        { NoteRule r = b(); const std::string g = onsOf (runRule (r, ramp (0.57063))); PT_CHECK (g.empty(), "ramp 11.85 dB: %s", g.c_str()); }
        { NoteRule r = b(); const std::string g = onsOf (runRule (r, ramp (0.58676))); PT_CHECK (g == "17@53a 17@90a 17@127a", "ramp 12.15 dB: %s", g.c_str()); }
    }

    // ---- ARPEGGIO SENS: share (3 % of the activations), floor (1e-5), level gate and odd guard
    {
        auto got = [] (const std::vector<Frame>& f) { NoteRule r (rp (Style::B, 0.5)); return onsOf (runRule (r, f)); };
        // three loud steady strings (sum of P ~ 0.61): a soft note at P 0.012 or
        // 0.015 is under 3 % of it (0.015 is over 2 %), at 0.02 over it
        auto share = [] (double a)
        {
            return custom (200, [a] (int t, Frame& f)
            {
                for (int m : { 0, 5, 10 }) { f.P[m] = 0.2; f.pk0[m] = 0.2; }
                if (t >= 100) { f.P[17] = a; f.pk0[17] = a; }
            });
        };
        PT_CHECK (got (share (0.012)).empty(), "share 0.012: %s", got (share (0.012)).c_str());
        PT_CHECK (got (share (0.015)).empty(), "share 0.015: %s", got (share (0.015)).c_str());
        PT_CHECK (got (share (0.02)) == "17@101a", "share 0.02: %s", got (share (0.02)).c_str());
        // pk0 from 1e-7 (under the 1e-5 floor) to 4.2e-5 = 12.5 dB over the floor
        // fires, to 3e-5 = 9.5 dB does not; to 3e-3 fires (a 1e-3 floor would make it 9.5 dB)
        auto floorAt = [] (double a)
        {
            return custom (200, [a] (int t, Frame& f) { for (double& x : f.pk0) x = 1e-7; f.P[17] = 0.03; if (t >= 100) f.pk0[17] = a; });
        };
        PT_CHECK (got (floorAt (4.2e-5)) == "17@101a", "floor 4.2e-5: %s", got (floorAt (4.2e-5)).c_str());
        PT_CHECK (got (floorAt (3e-5)).empty(), "floor 3e-5: %s", got (floorAt (3e-5)).c_str());
        PT_CHECK (got (floorAt (3e-3)) == "17@101a", "floor 3e-3: %s", got (floorAt (3e-3)).c_str());
        // the same soft note under the -60 dBFS gate, and with an odd / even ratio under octOdd
        SceneNote sn; sn.m = 17; sn.at = 100; sn.amp = 0.03; sn.soft = true;
        PT_CHECK (got (scene (200, { sn }, -70)).empty(), "gated: %s", got (scene (200, { sn }, -70)).c_str());
        PT_CHECK (got (scene (200, { sn }, -50)) == "17@101a", "-50 dBFS: %s", got (scene (200, { sn }, -50)).c_str());
        SceneNote o2 = sn; o2.odd = 0.2;
        SceneNote o25 = sn; o25.odd = 0.25;
        PT_CHECK (got (scene (200, { o2 })).empty(), "odd 0.2: %s", got (scene (200, { o2 })).c_str());
        PT_CHECK (got (scene (200, { o25 })) == "17@101a", "odd 0.25: %s", got (scene (200, { o25 })).c_str());
    }

    // ---- ARPEGGIO SENS: guards, window note, refractory and switch-off of the arpeggio path
    {
        auto got = [] (const std::vector<Frame>& f, const std::map<int, std::function<void (NoteRule&)>>& at = {})
        {
            NoteRule r (rp (Style::B, 0.5));
            return onsOf (runRuleT (r, f, at));
        };
        // r (pitch 2) sounds from hop 50. At hop 150, q = r + 12 (blocked by the
        // octave guard: under half of r) and m = q + 28 (weaker than q, m - r = 40
        // is no harmonic interval) rise together through the arpeggio path only:
        // m is the ghost of the arpeggio candidate q, so nothing fires
        const auto ghost = custom (260, [] (int t, Frame& f)
        {
            if (t >= 50) { f.P[2] = f.pk0[2] = 0.1; if (t == 50) f.flux = 6; }
            if (t >= 150) { f.P[14] = f.pk0[14] = 0.03; f.P[42] = f.pk0[42] = 0.02; }
        });
        PT_CHECK (got (ghost) == "2@50", "ghost of an arpeggio candidate: %s", got (ghost).c_str());
        // ... but a WINDOW candidate does not look at arpeggio candidates: q steady
        // since hop 0 (no rise over its trough), its pk0 steps x5 at hop 149; m is
        // plucked at hop 150 and fires
        const auto window = custom (260, [] (int t, Frame& f)
        {
            f.P[14] = 0.03; f.pk0[14] = t >= 149 ? 0.15 : 0.03;
            if (t >= 50) { f.P[2] = f.pk0[2] = 0.1; if (t == 50) f.flux = 6; }
            if (t >= 150) { f.P[42] = f.pk0[42] = 0.02; if (t == 150) f.flux = 6; }
        });
        PT_CHECK (got (window) == "2@50 42@150", "window note over an arpeggio candidate: %s", got (window).c_str());
        // an arpeggio note-on inside an open window is the window's note for that
        // pitch: onset at 50, extensions at 60 and 69 (open until 84); pitch 9 comes
        // in at 52 through the arpeggio path (3-12 % of the activations: not a
        // window candidate), then grows into one at 72, after the voice
        // refractory: it is not struck a second time
        const auto inWin = custom (200, [] (int t, Frame& f)
        {
            if (t >= 50) f.P[2] = f.pk0[2] = 0.2;
            if (t == 50 || t == 60 || t == 69) f.flux = 6;
            if (t >= 51) { f.P[9] = t >= 72 ? 0.04 : 0.015; f.pk0[9] = 0.015; }
        });
        PT_CHECK (got (inWin) == "2@50 9@52a", "arpeggio note as the window's note: %s", got (inWin).c_str());
        // no arpeggio note within 37 hops of a note-on of the same pitch: plucked
        // at 50, its pk0 steps up at 85, the arpeggio note waits until hop 87
        const auto refr = custom (200, [] (int t, Frame& f)
        {
            if (t >= 50) { f.P[9] = 0.03; f.pk0[9] = t >= 85 ? 0.2 : 0.01; if (t == 50) f.flux = 6; }
        });
        PT_CHECK (got (refr) == "9@50 9@87a", "arpeggio refractory: %s", got (refr).c_str());
        // switched off for one hop (201) just as A3 rises: back on at 202, it
        // needs two fresh hops (202, 203) instead of firing at 201
        SceneNote c3; c3.m = 8; c3.at = 40; c3.amp = 0.05; c3.decay = 0.999;
        SceneNote a3; a3.m = 17; a3.at = 200; a3.amp = 0.03; a3.ramp = 3; a3.soft = true;
        const auto arp = scene (300, { c3, a3 });
        PT_CHECK (got (arp) == "8@40 17@201a", "A3: %s", got (arp).c_str());
        const std::string g2 = got (arp, { { 201, [] (NoteRule& q) { q.p.arpSens = 0; } }, { 202, [] (NoteRule& q) { q.p.arpSens = 0.5; } } });
        PT_CHECK (g2 == "8@40 17@203a", "off on hop 201: %s", g2.c_str());
    }

    // ---- STYLE: the CHORDS floor is absOn x 0.85 = 0.011475; LINES absOn 0.015 / riseX 4; CHORDS riseDb 4
    {
        auto chords = [] (const std::vector<Frame>& f) { NoteRule r (rp (Style::Chords, 0)); return onsOf (runRule (r, f)); };
        auto two = [] (double a1, double a2)
        {
            SceneNote x; x.m = 17; x.at = 50; x.amp = a1;
            SceneNote y; y.m = 12; y.at = 50; y.amp = a2;
            return scene (200, { x, y });
        };
        PT_CHECK (chords (two (0.04, 0.0118)) == "17@50 12@51", "P 0.0120: %s", chords (two (0.04, 0.0118)).c_str());
        PT_CHECK (chords (two (0.03, 0.0105)) == "17@50", "P 0.0107: %s", chords (two (0.03, 0.0105)).c_str());
        auto got = [] (const std::vector<Frame>& f)
        {
            std::string s;
            for (Style st : { Style::B, Style::Chords, Style::Lines }) { NoteRule r (rp (st, 0)); s += "[" + onsOf (runRule (r, f)) + "]"; }
            return s;
        };
        SceneNote a; a.m = 20; a.at = 50; a.amp = 0.0138; a.decay = 1;
        PT_CHECK (got (scene (150, { a })) == "[20@50][20@50][]", "P 0.0140: %s", got (scene (150, { a })).c_str());
        // a ringing string (P 0.0202) re-struck to 2.2x, 2.98x, 3.5x, 4.5x its level
        auto re = [] (double a2)
        {
            SceneNote x; x.m = 20; x.at = 30; x.amp = 0.02; x.decay = 1;
            SceneNote y; y.m = 20; y.at = 130; y.amp = a2; y.decay = 1;
            return scene (200, { x, y });
        };
        PT_CHECK (got (re (0.02424)) == "[20@30][20@30][20@30]", "x2.2: %s", got (re (0.02424)).c_str());
        PT_CHECK (got (re (0.04)) == "[20@30 20@130][20@30 20@130][20@30]", "x2.98: %s", got (re (0.04)).c_str());
        PT_CHECK (got (re (0.0505)) == "[20@30 20@130][20@30 20@130][20@30]", "x3.5: %s", got (re (0.0505)).c_str());
        PT_CHECK (got (re (0.0707)) == "[20@30 20@130][20@30 20@130][20@30 20@130]", "x4.5: %s", got (re (0.0707)).c_str());
        // flux 3 with a 3.5 / 4.5 / 5.5 / 6 dB level rise
        auto rise = [&] (double dB) { SceneNote x; x.m = 20; x.at = 50; x.amp = 0.03; x.flux = 3; x.rise = dB; return got (scene (150, { x })); };
        PT_CHECK (rise (3.5) == "[][][]", "3.5 dB: %s", rise (3.5).c_str());
        PT_CHECK (rise (4.5) == "[][20@50][]", "4.5 dB: %s", rise (4.5).c_str());
        PT_CHECK (rise (5.5) == "[][20@50][]", "5.5 dB: %s", rise (5.5).c_str());
        PT_CHECK (rise (6) == "[20@50][20@50][20@50]", "6 dB: %s", rise (6).c_str());
    }

    // ---- STYLE AUTO: hysteresis edges and the 750-hop window, hop by hop
    {
        auto note = [] (int m, double at, double amp, double decay, bool soft = false)
        {
            SceneNote n; n.m = m; n.at = at; n.amp = amp; n.decay = decay; n.soft = soft;
            return n;
        };
        auto autoRun = [] (const std::vector<Frame>& f, std::vector<TraceRow>& tr) { NoteRule r (rp (Style::Auto, 0)); return runRuleT (r, f, {}, &tr); };
        std::vector<TraceRow> ta;
        const auto a = autoRun (scene (200, { note (8, 20, 0.05, 0.97), note (12, 80, 0.05, 0.97), note (15, 80, 0.05, 0.97) }), ta);
        PT_CHECK (onsOf (a) == "8@20 12@80 15@80", "1.5: %s", onsOf (a).c_str());
        PT_CHECK (ta[80].est == 1.5 && styleChanges (ta) == "chords@81", "1.5: est %g, %s", ta[80].est, styleChanges (ta).c_str());
        std::vector<SceneNote> notes;
        for (int m : { 8, 12, 15, 18 }) notes.push_back (note (m, 20, 0.05, 0.98));
        for (int k = 1; k <= 13; k++) notes.push_back (note (22 + (k % 5), 20 + 60 * k, 0.05, 0.97));
        std::vector<TraceRow> tb;
        const auto b = autoRun (scene (900, notes), tb);
        size_t ons = 0;
        for (const Ev& e : b) if (e.on) ons++;
        PT_CHECK (ons == 17, "1.3: %zu note-ons", ons);
        PT_CHECK (styleChanges (tb) == "chords@21 lines@561", "1.3: %s", styleChanges (tb).c_str());
        PT_CHECK (tb[500].est == 12.0 / 9 && tb[560].est == 1.3 && tb[770].est == 16.0 / 13 && tb[771].est == 1 && tb[899].est == 1 && tb[899].sw == 2,
                  "1.3: est %g %g %g %g %g, switches %lld", tb[500].est, tb[560].est, tb[770].est, tb[771].est, tb[899].est, tb[899].sw);
        // groups of 1, 1, 1, 2, 2, 1 notes every 60 hops: never 1.5, AUTO stays in LINES
        const int sizes[6] = { 1, 1, 1, 2, 2, 1 }, pitches[5] = { 8, 15, 22, 10, 17 };
        std::vector<SceneNote> mixed;
        int pi = 0;
        for (int i = 0; i < 6; i++) for (int j = 0; j < sizes[i]; j++) mixed.push_back (note (pitches[pi++ % 5], 20 + 60 * i, 0.05, 0.97));
        std::vector<TraceRow> tc;
        const auto c = autoRun (scene (420, mixed), tc);
        PT_CHECK (onsOf (c) == "8@20 15@80 22@140 10@200 17@200 8@260 15@260 22@320", "mixed: %s", onsOf (c).c_str());
        const double want[6] = { 1, 1, 1, 1.25, 1.4, 8.0 / 6 };
        for (int i = 0; i < 6; i++) PT_CHECK (tc[static_cast<size_t> (25 + 60 * i)].est == want[i], "mixed est %d: %g", i, tc[static_cast<size_t> (25 + 60 * i)].est);
        PT_CHECK (styleChanges (tc).empty(), "mixed: %s", styleChanges (tc).c_str());

        // an attack group spans 19 hops from its first note-on (+19 joins it, +20 opens another)
        auto span = [&] (double atB, std::string& ons2, std::string& sc, double& est60)
        {
            auto f = scene (200, { note (8, 20, 0.05, 0.97), note (15, atB, 0.05, 0.97, true) });
            f[34].flux = 6;
            std::vector<TraceRow> tr;
            NoteRule r (rp (Style::Auto, 0));
            ons2 = onsOf (runRuleT (r, f, {}, &tr));
            sc = styleChanges (tr);
            est60 = tr[60].est;
        };
        std::string o1, s1;
        double e1 = 0;
        span (39, o1, s1, e1);
        PT_CHECK (o1 == "8@20 15@39" && s1 == "chords@40" && e1 == 2, "span +19: %s | %s | %g", o1.c_str(), s1.c_str(), e1);
        span (40, o1, s1, e1);
        PT_CHECK (o1 == "8@20 15@40" && s1.empty() && e1 == 1, "span +20: %s | %s | %g", o1.c_str(), s1.c_str(), e1);

        // arpeggio note-ons count in the estimate
        std::vector<SceneNote> an;
        for (int k = 0; k < 6; k++) { an.push_back (note (8 + 2 * k, 40 + 100 * k, 0.05, 0.97)); an.push_back (note (12 + 2 * k, 56 + 100 * k, 0.03, 0.97, true)); }
        const auto af = scene (700, an);
        auto arpRun = [&] (double sens, std::string& o, std::string& sc, double& est)
        {
            std::vector<TraceRow> tr;
            NoteRule r (rp (Style::Auto, sens));
            o = onsOf (runRuleT (r, af, {}, &tr));
            sc = styleChanges (tr);
            est = r.autoEst();
        };
        arpRun (0.5, o1, s1, e1);
        PT_CHECK (o1 == "8@40 12@57a 10@140 14@157a 12@240 16@257a 14@340 18@357a 16@440 20@457a 18@540 22@557a" && s1 == "chords@58" && e1 == 2,
                  "arpeggio notes counted: %s | %s | %g", o1.c_str(), s1.c_str(), e1);
        arpRun (0, o1, s1, e1);
        PT_CHECK (o1 == "8@40 10@140 12@240 14@340 16@440 18@540" && s1.empty() && e1 == 1, "ARPEGGIO off: %s | %s | %g", o1.c_str(), s1.c_str(), e1);

        // re-entering AUTO restarts it in LINES; writing the same style again restarts nothing
        std::vector<SceneNote> rn;
        for (int k = 0; k < 3; k++) for (int m : { 8, 12, 15 }) rn.push_back (note (m, 20 + 100 * k, 0.05, 0.98));
        const int line5[5] = { 20, 22, 24, 26, 28 };
        for (int k = 0; k < 10; k++) rn.push_back (note (line5[k % 5], 300 + 25 * k, 0.05, 0.97));
        const auto rf = scene (700, rn);
        std::vector<TraceRow> tr;
        NoteRule r (rp (Style::Auto, 0));
        runRuleT (r, rf, { { 250, [] (NoteRule& q) { q.p.style = Style::Lines; } }, { 560, [] (NoteRule& q) { q.p.style = Style::Auto; } } }, &tr);
        PT_CHECK (tr[559].est == 19.0 / 13, "estimate before AUTO %g", tr[559].est);
        PT_CHECK (styleChanges (tr) == "chords@21 lines@250" && tr[560].style == Style::Lines && r.autoSwitches() == 1,
                  "re-entering AUTO: %s, hop 560 %s, switches %lld", styleChanges (tr).c_str(), styleName (tr[560].style), r.autoSwitches());
        const std::vector<Frame> rf2 (rf.begin(), rf.begin() + 260);
        std::vector<TraceRow> tr2;
        NoteRule r2 (rp (Style::Auto, 0));
        runRuleT (r2, rf2, { { 200, [] (NoteRule& q) { q.p.style = Style::Auto; } } }, &tr2);
        PT_CHECK (styleChanges (tr2) == "chords@21" && r2.autoSwitches() == 1, "auto written again: %s, switches %lld", styleChanges (tr2).c_str(), r2.autoSwitches());
    }

    // ---- ARPEGGIO hum guard (rule level): frame rise under 12 dB, fundamental 3 dB
    // over the frame, no pk0 on the skirt of a stronger peak; off without its inputs
    {
        // a soft note (no onset) on pitch 17 from hop 100: P 0.03, pk0 steps from
        // 1e-3 by pkDb, the frame amplitude from 1 by frDb at the same hop;
        // pk0Edge[17] = 1 on the hops of `edgeAt`
        auto frames = [] (double pkDb, double frDb, const std::function<bool (int)>& edgeAt)
        {
            return custom (220, [=] (int t, Frame& f)
            {
                f.P[17] = t >= 100 ? 0.03 : 2e-4;
                f.pk0[17] = 1e-3 * (t >= 100 ? std::pow (10.0, pkDb / 20) : 1);
                if (edgeAt (t)) f.edge[17] = 1;
                f.frameAmp = t >= 100 ? std::pow (10.0, frDb / 20) : 1;
            });
        };
        auto never = [] (int) { return false; };
        auto go = [] (double sens, const std::vector<Frame>& fr, bool guard = true)
        {
            NoteRule r (rp (Style::B, sens));
            return onsOf (runRuleT (r, fr, {}, nullptr, guard));
        };
        PT_CHECK (go (0.5, frames (40, 11.9, never)) == "17@101a", "frame +11.9 dB: %s", go (0.5, frames (40, 11.9, never)).c_str());
        PT_CHECK (go (0.5, frames (40, 12.1, never)) == "17@110a", "frame +12.1 dB: %s", go (0.5, frames (40, 12.1, never)).c_str());
        PT_CHECK (go (0.5, frames (14.5, 11.4, never)) == "17@101a", "margin 3.1 dB: %s", go (0.5, frames (14.5, 11.4, never)).c_str());
        PT_CHECK (go (0.5, frames (14.5, 11.6, never)).empty(), "margin 2.9 dB: %s", go (0.5, frames (14.5, 11.6, never)).c_str());
        const auto e100 = frames (30, 0, [] (int t) { return t == 100; });
        const auto eAll = frames (30, 0, [] (int t) { return t >= 100; });
        PT_CHECK (go (0.5, e100) == "17@102a", "edge on hop 100: %s", go (0.5, e100).c_str());
        PT_CHECK (go (0.5, eAll).empty(), "edge held: %s", go (0.5, eAll).c_str());
        const auto off = frames (14.5, 30, [] (int t) { return t >= 100; });
        PT_CHECK (go (0.5, off, false) == "17@101a", "without frameAmp / pk0Edge: %s", go (0.5, off, false).c_str());
        auto onset = frames (14.5, 30, never);
        onset[100].flux = 6;
        PT_CHECK (go (0.5, onset) == "17@100", "window path untouched: %s", go (0.5, onset).c_str());
        PT_CHECK (go (0, frames (40, 0, never)).empty(), "ARPEGGIO OFF: %s", go (0, frames (40, 0, never)).c_str());
    }

    return finish ("test_poly_notes");
}
