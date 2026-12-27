// POLY engine (PolyEngineState) contracts for the plugin shell:
//   - a single pluck gives its note once (sanity, as test/poly-engine.test.mjs)
//   - flush() releases every sounding voice, a second flush() is silent
//   - the note-off carries the midi of its note-on when the shift changes mid-note
//   - reset() then the same input gives the same events (JS reset semantics:
//     the resampler history and the AGC envelope are kept, so the input before
//     the reset ends with enough digital silence for both to settle)
//   - process(), flush() and reset() never allocate (global operator new counted
//     while armed), with the shipped STYLE AUTO + ARPEGGIO SENS 0.5 and with
//     every style, the arpeggio path at 6 dB and setStyle() / setArpSens()
//     called between blocks
//   - STYLE / ARPEGGIO SENS: shipped defaults, the setters reach the rule at the
//     next hop, the meter event reports the thresholds in use, why is poly / arp
//     and swelling notes come in as "arp"
//   - hum guard inputs to the bit (frameAmp, pk0 against a recomputed spectrum,
//     pk0Edge), pk0Edge on hum seen from E2 / F2 and not on an E2 note; mains hum
//     switched on or jumping makes no note (the cases of poly-engine.test.mjs)
//   - ECO budget of rule 3.3-6 and the ECO switch
#include "poly_test_util.h"
#include "midpluck/events.h"
#include "midpluck/poly/engine.h"
#include "midpluck/poly/fft.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>

// ---- allocation counter (armed only around the calls under test)
namespace
{
    std::atomic<bool> g_armed { false };
    std::atomic<long> g_allocs { 0 };

    void* countedAlloc (std::size_t n)
    {
        if (g_armed.load (std::memory_order_relaxed)) g_allocs.fetch_add (1, std::memory_order_relaxed);
        void* p = std::malloc (n ? n : 1);
        if (! p) throw std::bad_alloc();
        return p;
    }
}

void* operator new (std::size_t n) { return countedAlloc (n); }
void* operator new[] (std::size_t n) { return countedAlloc (n); }
void* operator new (std::size_t n, const std::nothrow_t&) noexcept
{
    try { return countedAlloc (n); } catch (...) { return nullptr; }
}
void* operator new[] (std::size_t n, const std::nothrow_t&) noexcept
{
    try { return countedAlloc (n); } catch (...) { return nullptr; }
}
void operator delete (void* p) noexcept { std::free (p); }
void operator delete[] (void* p) noexcept { std::free (p); }
void operator delete (void* p, std::size_t) noexcept { std::free (p); }
void operator delete[] (void* p, std::size_t) noexcept { std::free (p); }

namespace
{
    using namespace polytest;
    using namespace midpluck;
    using namespace midpluck::poly;

    struct Rec
    {
        EventType type;
        int midi, block, sampleOffset, voices;
        long long frame;
        double vel, db, gainDb;
        bool operator== (const Rec& o) const
        {
            // velocities, levels and gains compared bit for bit
            return type == o.type && midi == o.midi && block == o.block && sampleOffset == o.sampleOffset
                && frame == o.frame && voices == o.voices
                && std::memcmp (&vel, &o.vel, 8) == 0 && std::memcmp (&db, &o.db, 8) == 0
                && std::memcmp (&gainDb, &o.gainDb, 8) == 0;
        }
    };

    /** Feeds sig in 128-sample blocks; returns the note and meter events (meter: deterministic fields only). */
    std::vector<Rec> run (PolyEngineState& st, const std::vector<float>& sig, EventList& ev, int block = 128)
    {
        std::vector<Rec> out;
        int bi = 0;
        for (size_t o = 0; o < sig.size(); o += static_cast<size_t> (block), bi++)
        {
            const int n = static_cast<int> (std::min (sig.size() - o, static_cast<size_t> (block)));
            ev.clear();
            st.process (sig.data() + o, n, ev);
            PT_CHECK (ev.dropped == 0, "dropped %d events", ev.dropped);
            for (int i = 0; i < ev.count; i++)
            {
                const Event& e = ev.items[i];
                out.push_back ({ e.type, e.midi, bi, e.sampleOffset, e.voices, e.frame, e.vel, e.db, e.gainDb });
            }
        }
        return out;
    }

    std::vector<Rec> flushed (PolyEngineState& st, EventList& ev)
    {
        std::vector<Rec> out;
        ev.clear();
        st.flush (ev);
        for (int i = 0; i < ev.count; i++)
        {
            const Event& e = ev.items[i];
            out.push_back ({ e.type, e.midi, -1, e.sampleOffset, e.voices, e.frame, e.vel, e.db, e.gainDb });
        }
        return out;
    }

    int count (const std::vector<Rec>& v, EventType t, int midi = -1)
    {
        int n = 0;
        for (const Rec& r : v) if (r.type == t && (midi < 0 || r.midi == midi)) n++;
        return n;
    }

    PolyParams quiet()
    {
        PolyParams p;
        p.autoEco = false;   // timing must not change the decisions in a test
        return p;
    }

    /** hum() of poly-engine.test.mjs: harmonics `spec` of f Hz at `db` dBFS RMS, from
     *  `from` dBFS (or silence) at `at` s with a `rampMs` ramp (linear in dB), back
     *  to `from` at `back` s (0: never), over a deterministic -90 dBFS noise floor. */
    struct HumOpts
    {
        double f = 50;
        std::vector<double> spec { 1 };
        double from = -300, db = -50, at = 0.5, rampMs = 20, back = 0, dur = 1.5;
    };

    std::vector<float> hum (double sr, const HumOpts& o)
    {
        const size_t n = static_cast<size_t> (std::floor (o.dur * sr + 0.5));
        std::vector<float> s (n);
        double sq = 0;
        for (double h : o.spec) sq += h * h / 2;
        const double rms0 = std::sqrt (sq);
        std::uint32_t seed = 9;
        for (size_t i = 0; i < n; i++)
        {
            const double t = static_cast<double> (i) / sr;
            const double u = std::min (1.0, std::max (0.0, (t - o.at) / (o.rampMs / 1000)));
            const double d = o.back > 0 && t >= o.back ? o.from : o.from + (o.db - o.from) * u;
            const double g = d <= -200 ? 0 : std::pow (10.0, d / 20) / rms0;
            double x = 0;
            for (size_t k = 0; k < o.spec.size(); k++)
                if (o.spec[k] != 0) x += o.spec[k] * std::sin (2 * kPi * o.f * static_cast<double> (k + 1) * t + static_cast<double> (k));
            seed = seed * 1664525u + 1013904223u;
            s[i] = static_cast<float> (g * x + 3e-5 * (2 * (seed / 4294967296.0) - 1));
        }
        return s;
    }

    /** phraseThenHum() of poly-engine.test.mjs: 5 quiet plucks (the last at 1.8 s),
     *  then a 50 Hz hum steps up -55 -> -40 dBFS at 2.6 s; 4.5 s. */
    std::vector<float> phraseThenHum (double sr)
    {
        const size_t n = static_cast<size_t> (std::floor (4.5 * sr + 0.5));
        std::vector<float> s (n, 0.0f);
        const int midis[5] = { 52, 55, 59, 64, 59 };
        for (int i = 0; i < 5; i++)
        {
            PluckOpts o; o.midi = midis[i]; o.dur = 1.2; o.amp = 0.05; o.seed = static_cast<std::uint32_t> (i + 3);
            const auto p = pluck (sr, o);
            const size_t at = static_cast<size_t> (std::floor ((0.2 + 0.4 * i) * sr + 0.5));
            for (size_t j = 0; j < p.size() && at + j < n; j++) s[at + j] += p[j];
        }
        const double H[9] = { 1, 0, 0.4, 0, 0.25, 0, 0.15, 0, 0.1 };
        double sq = 0;
        for (double h : H) sq += h * h / 2;
        const double rms0 = std::sqrt (sq);
        for (size_t i = 0; i < n; i++)
        {
            const double t = static_cast<double> (i) / sr;
            const double d = t >= 2.6 ? (t < 2.605 ? -55 + 15 * (t - 2.6) / 0.005 : -40) : -55;
            double x = 0;
            for (int k = 0; k < 9; k++) if (H[k] != 0) x += H[k] * std::sin (2 * kPi * 50 * (k + 1) * t + k);
            s[i] = static_cast<float> (s[i] + std::pow (10.0, d / 20) / rms0 * x);
        }
        return s;
    }
}

int main()
{
    const double SR48 = 48000;
    auto ev = std::make_unique<EventList>();

    // ---- a single pluck: its note, once; flush releases it
    {
        PolyEngineState st (SR48, quiet());
        PluckOpts o; o.midi = 55; o.dur = 0.6; o.stiffness = 1e-4;   // no cut: still sounding at the end
        const auto sig = concat ({ silence (SR48, 0.1), pluck (SR48, o) });
        const auto evs = run (st, sig, *ev);
        const int ons = count (evs, EventType::NoteOn), offs = count (evs, EventType::NoteOff);
        PT_CHECK (count (evs, EventType::NoteOn, 55) == 1, "expected one G3, got %d note-ons (%d total)", count (evs, EventType::NoteOn, 55), ons);
        PT_CHECK (ons <= 2, "%d note-ons", ons);
        for (const Rec& r : evs)
            if (r.type == EventType::NoteOn && r.midi == 55)
            {
                const double ms = (r.frame + 1) * 1000.0 * HOP / SR + 1000 * PolyEngineState::delaySeconds (SR48);
                PT_CHECK (ms - 100 > 0 && ms - 100 < 60, "note-on latency %.1f ms", ms - 100);
                PT_CHECK (r.sampleOffset >= 0 && r.sampleOffset < 128, "sampleOffset %d", r.sampleOffset);
                PT_CHECK (r.vel >= 0.1 && r.vel <= 1, "velocity %g", r.vel);
            }
        PT_CHECK (ons - offs >= 1, "the note should still sound before the flush (%d on, %d off)", ons, offs);
        const auto fl = flushed (st, *ev);
        PT_CHECK (count (fl, EventType::NoteOff) == ons - offs, "flush released %d of %d sounding notes", count (fl, EventType::NoteOff), ons - offs);
        PT_CHECK (count (fl, EventType::NoteOn) == 0, "flush emitted a note-on");
        PT_CHECK (st.tracker.rule.voiceCount() == 0, "%d voices left after flush", st.tracker.rule.voiceCount());
        PT_CHECK (flushed (st, *ev).empty(), "second flush is not silent");
    }

    // ---- shift change mid-note: the note-off names the midi that was sent
    {
        PolyEngineState st (SR48, quiet());
        st.setParams (1, 2);   // +14
        PluckOpts o; o.midi = 50; o.dur = 0.5; o.stiffness = 1e-4;
        const auto evs = run (st, concat ({ silence (SR48, 0.1), pluck (SR48, o) }), *ev);
        st.setParams (0, 0);
        const auto fl = flushed (st, *ev);
        PT_CHECK (count (evs, EventType::NoteOn, 64) == 1, "D3 + 14 = 64 expected once, got %d", count (evs, EventType::NoteOn, 64));
        PT_CHECK (count (fl, EventType::NoteOff, 64) == 1, "the flush must release 64 (the shifted midi), got %d", count (fl, EventType::NoteOff, 64));
    }

    // ---- reset then the same input: the same events
    {
        PluckOpts a; a.midi = 45; a.dur = 0.5; a.cut = 0.4; a.stiffness = 1e-4; a.seed = 2;
        PluckOpts b; b.midi = 59; b.dur = 0.6; b.stiffness = 1e-4; b.seed = 5;
        const auto X = concat ({ silence (SR48, 0.1), pluck (SR48, a), silence (SR48, 0.05), pluck (SR48, b), silence (SR48, 0.3) });
        PluckOpts c; c.midi = 48; c.dur = 0.6; c.stiffness = 1e-4; c.seed = 9;
        // 12 s of digital silence: the AGC envelope falls back to its -70 dB floor
        // and the resampler history to zeros, the two states reset() keeps (as the JS)
        const auto Y = concat ({ silence (SR48, 0.1), pluck (SR48, c), silence (SR48, 12.0, 0.0) });

        PolyEngineState fresh (SR48, quiet());
        auto ref = run (fresh, X, *ev);
        const auto refFlush = flushed (fresh, *ev);
        ref.insert (ref.end(), refFlush.begin(), refFlush.end());

        PolyEngineState used (SR48, quiet());
        run (used, Y, *ev);
        flushed (used, *ev);
        used.reset();
        auto again = run (used, X, *ev);
        const auto againFlush = flushed (used, *ev);
        again.insert (again.end(), againFlush.begin(), againFlush.end());

        PT_CHECK (count (ref, EventType::NoteOn) >= 2, "X should give its two notes, got %d", count (ref, EventType::NoteOn));
        PT_CHECK (ref.size() == again.size(), "%zu events fresh, %zu after reset", ref.size(), again.size());
        size_t same = 0;
        for (size_t i = 0; i < ref.size() && i < again.size(); i++) if (ref[i] == again[i]) same++;
        PT_CHECK (same == ref.size() && same == again.size(), "%zu of %zu events identical after reset", same, ref.size());
    }

    // ---- setSampleRate (prepareToPlay): a 48 kHz state moved to 44.1 kHz behaves like a 44.1 kHz one
    {
        const double SR44 = 44100;
        PluckOpts a; a.midi = 52; a.dur = 0.5; a.stiffness = 1e-4;
        const auto X = concat ({ silence (SR44, 0.1), pluck (SR44, a), silence (SR44, 0.2) });
        PolyEngineState native (SR44, quiet());
        PolyEngineState moved (SR48, quiet());
        moved.setSampleRate (SR44);
        const auto r1 = run (native, X, *ev);
        const auto r2 = run (moved, X, *ev);
        PT_CHECK (r1.size() == r2.size() && std::equal (r1.begin(), r1.end(), r2.begin()), "setSampleRate(44100): %zu vs %zu events", r1.size(), r2.size());
        PT_CHECK (moved.tracker.delaySeconds() == PolyEngineState::delaySeconds (SR44), "delay after setSampleRate");
    }

    // ---- no allocation in process(), flush(), reset() (44.1 kHz: the 80/147 polyphase path)
    {
        const double SR44 = 44100;
        PolyEngineState st (SR44, PolyParams {});   // autoEco on: the timing path is exercised too
        PluckOpts a; a.midi = 40; a.dur = 1.0; a.stiffness = 1e-4;
        PluckOpts b; b.midi = 64; b.dur = 1.0; b.stiffness = 1e-4; b.seed = 4;
        auto sig = concat ({ silence (SR44, 0.1), pluck (SR44, a) });
        const auto pb = pluck (SR44, b);
        for (size_t i = 0; i < pb.size(); i++) sig[i + 4410] += 0.8f * pb[i];
        std::vector<float> chunk (512);
        long notesSeen = 0;
        for (int block : { 32, 128, 512, 127 })
        {
            for (size_t o = 0; o < sig.size(); o += static_cast<size_t> (block))
            {
                const int n = static_cast<int> (std::min (sig.size() - o, static_cast<size_t> (block)));
                ev->clear();
                g_armed = true;
                st.process (sig.data() + o, n, *ev);
                g_armed = false;
                for (int i = 0; i < ev->count; i++) if (ev->items[i].type == EventType::NoteOn) notesSeen++;
            }
            ev->clear();
            g_armed = true;
            st.flush (*ev);
            st.reset();
            g_armed = false;
        }
        PT_CHECK (g_allocs.load() == 0, "%ld allocation(s) inside process/flush/reset", g_allocs.load());
        PT_CHECK (notesSeen >= 4, "the allocation run should play notes (%ld note-ons)", notesSeen);

        // STYLE / ARPEGGIO SENS paths: every style, the arpeggio path at 6 dB,
        // the setters called between blocks (as the shell does) inside the armed region
        PolyParams pp;
        pp.rule.style = Style::Chords;
        pp.rule.arpSens = 1;
        PolyEngineState sa (SR44, pp);
        const Style cycle[4] = { Style::Chords, Style::Auto, Style::Lines, Style::B };
        long blocks = 0;
        for (size_t o = 0; o < sig.size(); o += 128, blocks++)
        {
            const int n = static_cast<int> (std::min (sig.size() - o, static_cast<size_t> (128)));
            ev->clear();
            g_armed = true;
            if (blocks % 40 == 0) sa.setStyle (cycle[(blocks / 40) % 4]);
            if (blocks % 25 == 0) sa.setArpSens ((blocks / 25) % 3 == 2 ? 0.0 : 1.0);
            sa.process (sig.data() + o, n, *ev);
            g_armed = false;
        }
        ev->clear();
        g_armed = true;
        sa.flush (*ev);
        sa.reset();
        g_armed = false;
        PT_CHECK (g_allocs.load() == 0, "%ld allocation(s) with the STYLE / ARPEGGIO paths and setters", g_allocs.load());
        // the engine's own building allocates (it is built on a background thread in the shell)
        g_armed = true;
        { PolyEngineState other (SR44, PolyParams {}); (void) other; }
        g_armed = false;
        PT_CHECK (g_allocs.load() > 0, "the allocation counter is not wired (constructor counted 0)");
    }

    // ---- STYLE / ARPEGGIO SENS through the engine: shipped defaults, setters, meter style, why
    {
        const PolyParams def;
        PT_CHECK (def.rule.style == Style::Auto && def.rule.arpSens == 0.5, "shipped default: style %s, arpSens %g", styleName (def.rule.style), def.rule.arpSens);
        PolyEngineState st (SR48, quiet());
        PT_CHECK (st.styleNow() == Style::Lines, "AUTO starts in LINES");
        auto meters = [&] (const std::vector<float>& sig, int& nMeter, int& style)
        {
            nMeter = 0; style = -2;
            bool same = true;
            for (size_t o = 0; o < sig.size(); o += 128)
            {
                const int n = static_cast<int> (std::min (sig.size() - o, static_cast<size_t> (128)));
                ev->clear();
                st.process (sig.data() + o, n, *ev);
                for (int i = 0; i < ev->count; i++)
                {
                    const Event& e = ev->items[i];
                    if (e.type == EventType::Meter)
                    {
                        if (style != -2 && e.style != style) same = false;
                        style = e.style;
                        nMeter++;
                    }
                    if (e.type == EventType::NoteOn)
                        PT_CHECK (std::strcmp (e.why, "poly") == 0 || std::strcmp (e.why, "arp") == 0, "why %s", e.why);
                }
            }
            return same;
        };
        int nm = 0, sty = 0;
        PT_CHECK (meters (silence (SR48, 0.1), nm, sty) && nm > 0 && sty == static_cast<int> (Style::Lines), "meters before: %d, style %d", nm, sty);
        st.setStyle (Style::Chords);
        st.setArpSens (0);
        PT_CHECK (st.tracker.rule.p.style == Style::Chords && st.tracker.rule.p.arpSens == 0, "setters reach the rule");
        PT_CHECK (meters (silence (SR48, 0.1), nm, sty) && nm > 0 && sty == static_cast<int> (Style::Chords), "meters after setStyle(Chords): %d, style %d", nm, sty);
        st.setStyle (Style::B);
        PT_CHECK (meters (silence (SR48, 0.05), nm, sty) && sty == static_cast<int> (Style::B), "meters after setStyle(B): style %d", sty);
        st.setStyle (Style::Auto);
        st.setArpSens (0.5);
        PT_CHECK (meters (silence (SR48, 0.05), nm, sty) && sty == static_cast<int> (Style::Lines), "meters after setStyle(Auto): style %d", sty);
        st.reset();
        PT_CHECK (st.styleNow() == Style::Lines && st.tracker.rule.autoSwitches() == 0, "reset restarts AUTO in LINES");
    }

    // ---- hum guard inputs, to the bit: frameAmp = sqrt of the windowed medium frame's
    // energy, pk0 = the +-1-bin max of the fundamental in the medium spectrum
    // before the AGC (recomputed here from the frame), pk0Edge = that max taken at
    // a band edge with the next bin out larger; pk0Edge flags 50 Hz hum seen
    // from E2 / F2, not an E2 note
    {
        struct Probe { long hops = 0, ampMism = 0, pkMism = 0, edgeMism = 0, e2 = 0, f2 = 0; };
        auto probe = [&] (const std::vector<float>& sig)
        {
            Probe st;
            PolyEngineState eng (SR48, quiet());
            PolyTracker& tr = eng.tracker;
            RealFFT fft (NFFT);
            std::vector<double> V0 (NBINS);
            for (size_t i = 0; i < sig.size(); i++)
            {
                const long long before = tr.hop;
                ev->clear();
                eng.process (sig.data() + i, 1, *ev);
                if (tr.hop == before) continue;
                const double* fr = tr.windowedFrame();
                const int nM = tr.windowedFrameSize();
                double e = 0;
                for (int k = 0; k < nM; k++) e += fr[k] * fr[k];
                const double amp = std::sqrt (e), got = tr.windowedFrameAmp();
                if (std::memcmp (&amp, &got, 8) != 0) st.ampMism++;
                fft.magnitude (fr, nM, V0.data());
                const int* pb = tr.partialBins();
                for (int j = 0; j < N_PITCH; j++)
                {
                    const int c = pb[j * 6];
                    const double a = V0[static_cast<size_t> (c - 1)], b2 = V0[static_cast<size_t> (c)], c2 = V0[static_cast<size_t> (c + 1)];
                    const double pk = a > b2 ? (a > c2 ? a : c2) : (b2 > c2 ? b2 : c2);
                    if (std::memcmp (&pk, &tr.fundamentalPeaks()[j], 8) != 0) st.pkMism++;
                    const bool lower = a > b2 && a > c2, upper = a > b2 ? ! (a > c2) : ! (b2 > c2);
                    const int want = (lower && c >= 2 && V0[static_cast<size_t> (c - 2)] > a) || (upper && c + 2 < NBINS && V0[static_cast<size_t> (c + 2)] > c2) ? 1 : 0;
                    if (want != tr.fundamentalOnSkirt()[j]) st.edgeMism++;
                }
                st.hops++;
                st.e2 += tr.fundamentalOnSkirt()[0];
                st.f2 += tr.fundamentalOnSkirt()[1];
            }
            return st;
        };
        HumOpts h; h.f = 50; h.spec = { 1 }; h.db = -40; h.at = 0.05; h.dur = 0.6;
        const Probe a = probe (hum (SR48, h));
        PT_CHECK (a.hops > 200 && a.ampMism == 0 && a.pkMism == 0 && a.edgeMism == 0, "hum: %ld hops, frameAmp %ld, pk0 %ld, pk0Edge %ld mismatches", a.hops, a.ampMism, a.pkMism, a.edgeMism);
        PT_CHECK (a.e2 > 0.9 * a.hops && a.f2 > 0.9 * a.hops, "hum: E2 flagged on %ld, F2 on %ld of %ld hops", a.e2, a.f2, a.hops);
        PluckOpts e2; e2.midi = 40; e2.dur = 0.6; e2.amp = 0.3; e2.stiffness = 1e-4;
        const Probe n = probe (concat ({ silence (SR48, 0.05), pluck (SR48, e2) }));
        PT_CHECK (n.hops > 200 && n.ampMism == 0 && n.pkMism == 0 && n.edgeMism == 0, "E2 note: %ld hops, frameAmp %ld, pk0 %ld, pk0Edge %ld mismatches", n.hops, n.ampMism, n.pkMism, n.edgeMism);
        PT_CHECK (n.e2 < 0.1 * n.hops, "E2 note: E2 flagged on %ld of %ld hops", n.e2, n.hops);
    }

    // ---- hum guard through the engine: mains hum switched on, or jumping 15 dB and
    // falling back, makes no note (shipped default, and ARPEGGIO 1 on two cases)
    {
        auto onsFrom = [&] (PolyParams pp, const std::vector<float>& sig, double fromMs)
        {
            PolyEngineState st (SR48, pp);
            const auto evs = run (st, sig, *ev);
            std::string s;
            for (const Rec& r : evs)
            {
                const double ms = (r.frame + 1) * 1000.0 * HOP / SR + 1000 * PolyEngineState::delaySeconds (SR48);
                if (r.type == EventType::NoteOn && ms >= fromMs) s += (s.empty() ? "" : " ") + std::to_string (r.midi) + "@" + std::to_string (static_cast<int> (ms));
            }
            return s;
        };
        struct HumCase { const char* label; HumOpts h; bool arp1; };
        const std::vector<double> buzz { 1, 0.6, 0.5, 0.25, 0.3, 0.12, 0.15 }, pure { 1 }, odd { 1, 0, 0.5, 0, 0.3, 0, 0.15 };
        const std::vector<double> rich { 1, 0.8, 0.7, 0.6, 0.5, 0.4, 0.35, 0.3, 0.25, 0.2 }, twoF { 0.3, 1, 0.4, 0.5, 0.2, 0.25, 0.1 };
        std::vector<HumCase> cases;
        { HumOpts h; h.f = 50; h.spec = buzz; h.db = -50; cases.push_back ({ "50 Hz buzz on at -50 dBFS", h, true }); }
        { HumOpts h; h.f = 60; h.spec = pure; h.db = -55; cases.push_back ({ "60 Hz pure on at -55 dBFS", h, false }); }
        { HumOpts h; h.f = 50; h.spec = odd; h.from = -58; h.db = -43; h.rampMs = 30; h.back = 1.5; h.dur = 2; cases.push_back ({ "50 Hz odd -58 -> -43 dBFS, back at 1.5 s", h, true }); }
        { HumOpts h; h.f = 60; h.spec = rich; h.from = -55; h.db = -40; h.rampMs = 30; h.back = 1.5; h.dur = 2; cases.push_back ({ "60 Hz rich -55 -> -40 dBFS, back at 1.5 s", h, false }); }
        { HumOpts h; h.f = 50; h.spec = twoF; h.from = -58; h.db = -43; h.rampMs = 30; cases.push_back ({ "50 Hz 2f-dominant -58 -> -43 dBFS", h, false }); }
        for (const HumCase& c : cases)
        {
            const auto sig = hum (SR48, c.h);
            const std::string d = onsFrom (quiet(), sig, 0);
            PT_CHECK (d.empty(), "%s, shipped default: %s", c.label, d.c_str());
            if (c.arp1)
            {
                PolyParams p1 = quiet();
                p1.rule.arpSens = 1;
                const std::string a = onsFrom (p1, sig, 0);
                PT_CHECK (a.empty(), "%s, ARPEGGIO 1: %s", c.label, a.c_str());
            }
        }
        // a quiet phrase (5 plucks, the last at 1.8 s), then a 50 Hz hum steps up
        // -55 -> -40 dBFS at 2.6 s while the phrase still decays: nothing after it
        const std::string p = onsFrom (quiet(), phraseThenHum (SR48), 2550);
        PT_CHECK (p.empty(), "phrase then hum: %s", p.c_str());
    }

    // ---- why: soft notes swelling in over 90 ms come in through the arpeggio path
    // (why "arp"), the others are "poly" (test/render-plucks.mjs arp-swell-line)
    {
        const double sr = SR48;
        std::vector<float> sig (static_cast<size_t> (2.0 * sr), 0.0f);
        const int midis[5] = { 57, 62, 65, 69, 72 };
        for (int i = 0; i < 5; i++)
        {
            PluckOpts o; o.midi = midis[i]; o.dur = 0.6; o.amp = 0.15; o.stiffness = 1e-4; o.seed = static_cast<std::uint32_t> (30 + i);
            auto p = pluck (sr, o);
            const int fade = static_cast<int> (std::floor (90 * sr / 1000 + 0.5));
            for (int k = 0; k < fade && k < static_cast<int> (p.size()); k++) p[static_cast<size_t> (k)] *= static_cast<float> (static_cast<double> (k) / fade);
            const size_t at = static_cast<size_t> (std::floor ((0.1 + 0.3 * i) * sr + 0.5));
            for (size_t k = 0; k < p.size() && at + k < sig.size(); k++) sig[at + k] += p[k];
        }
        PolyEngineState st (SR48, quiet());
        int arp = 0, poly = 0, other = 0;
        for (size_t o = 0; o < sig.size(); o += 128)
        {
            const int n = static_cast<int> (std::min (sig.size() - o, static_cast<size_t> (128)));
            ev->clear();
            st.process (sig.data() + o, n, *ev);
            for (int i = 0; i < ev->count; i++)
            {
                const Event& e = ev->items[i];
                if (e.type != EventType::NoteOn) continue;
                if (std::strcmp (e.why, "arp") == 0) arp++;
                else if (std::strcmp (e.why, "poly") == 0) poly++;
                else other++;
            }
        }
        PT_CHECK (arp >= 1 && other == 0, "swelling notes: %d arp, %d poly, %d other note-ons", arp, poly, other);
        // the same with ARPEGGIO OFF: no "arp" note
        PolyParams off = quiet();
        off.rule.arpSens = 0;
        PolyEngineState s0 (SR48, off);
        int arp0 = 0;
        for (size_t o = 0; o < sig.size(); o += 128)
        {
            const int n = static_cast<int> (std::min (sig.size() - o, static_cast<size_t> (128)));
            ev->clear();
            s0.process (sig.data() + o, n, *ev);
            for (int i = 0; i < ev->count; i++)
                if (ev->items[i].type == EventType::NoteOn && std::strcmp (ev->items[i].why, "arp") == 0) arp0++;
        }
        PT_CHECK (arp0 == 0, "ARPEGGIO OFF: %d arp note-ons", arp0);
    }

    // ---- ECO budget (rule 3.3-6) and switch
    {
        struct Case { double sr; int block; double ms; };
        for (const Case& c : { Case { 48000, 64, 1.3333 }, Case { 48000, 128, 2.6667 }, Case { 48000, 256, 2.6667 },
                               Case { 44100, 64, 1.4512 }, Case { 44100, 128, 1.4512 }, Case { 44100, 256, 1.9349 } })
        {
            const double b = PolyEngineState::ecoBudgetMs (c.sr, c.block);
            PT_CHECK (std::fabs (b - c.ms) < 1e-3, "budget %g Hz / %d: %.4f ms, expected %.4f", c.sr, c.block, b, c.ms);
        }
        PolyEngineState st (SR48, quiet());
        PT_CHECK (! st.eco(), "ECO on at start");
        PT_CHECK (st.tracker.decomposer.iter == 8 && st.tracker.decomposer.active == 60, "shipped decomposer");
        st.tracker.setEco (true);
        PT_CHECK (st.eco() && st.tracker.decomposer.iter == 5 && st.tracker.decomposer.active == 40, "ECO setting");
        st.tracker.setEco (false);
        PT_CHECK (! st.eco() && st.tracker.decomposer.iter == 8 && st.tracker.decomposer.active == 60, "back to full");
        st.setBudgetMs (1.25);
        PT_CHECK (st.tracker.budgetMs() == 1.25, "setBudgetMs");
    }

    return finish ("test_poly_engine");
}
