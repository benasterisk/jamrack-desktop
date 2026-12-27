// POLY note rule against the frozen golden reference (golden/poly_rule_golden.txt,
// format in golden/poly_rule_golden.mjs): STYLE, ARPEGGIO SENS and the hum
// guard as decided by the study's own VRule / AutoRule, NOT by notes.js. The
// JS rule is checked against the same file by golden/poly_rule_golden.mjs
// (run by test/render-plucks.mjs --check, ctest oracle_synthetic), so a bug
// made the same way in notes.js and notes.cpp fails here, which the JS / C++
// oracle cannot see.
//
// Per case: the feature stream is expanded exactly as poly_rule_golden.mjs
// does (IEEE + - * /, min, max, a 32-bit LCG), the schedule applied through
// rule.p before its hop, and every note-on (hop, pitch, why, velocity bits),
// note-off, the final flush, the styleNow changes, the autoEst changes (bits)
// and the AUTO switch count compared.
//
//   test_poly_rule_golden [<golden.txt>]   (default: golden/ next to this source)
#include "poly_test_util.h"
#include "midpluck/poly/notes.h"
#include "midpluck/jsmath.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    using namespace midpluck;
    using namespace midpluck::poly;

    constexpr int HI[5] = { 12, 19, 24, 28, 31 };

    double fromHex (const std::string& h)
    {
        const std::uint64_t u = std::strtoull (h.c_str(), nullptr, 16);
        double x;
        std::memcpy (&x, &u, 8);
        return x;
    }

    std::string hexOf (double x)
    {
        std::uint64_t u;
        std::memcpy (&u, &x, 8);
        char b[20];
        std::snprintf (b, sizeof b, "%016llx", static_cast<unsigned long long> (u));
        return b;
    }

    struct Note { int m; long long at; double amp, decay, ramp, pkMul, pkBase; bool soft; double flux, rise, odd; long long until; };
    struct Over { std::string kind; int m = 0; long long from = 0, to = 0; double v = 0; };
    struct Sched { long long hop; bool style; std::string s; double v; };

    struct Case
    {
        std::string name;
        long long hops = 0;
        std::string style = "auto";
        double sens = 0.5;
        bool pk0 = true, guard = false;
        double level = -20, lRand = 0, flux = 0.5, fRand = 0, pNoise = 2e-4, kNoise = 2e-4;
        std::uint32_t seed = 1;
        double ghost[5] = { 0, 0, 0, 0, 0 };
        double fbase = 1, fgain = 0;
        std::vector<Note> notes;
        std::vector<Over> over;
        std::vector<Sched> sched;
        std::vector<std::string> events, sty, est;   // expected, in the golden's own text form
        long long switches = -1;
    };

    bool parseStyle (const std::string& s, Style& out)
    {
        if (s == "b") { out = Style::B; return true; }
        if (s == "chords") { out = Style::Chords; return true; }
        if (s == "lines") { out = Style::Lines; return true; }
        if (s == "auto") { out = Style::Auto; return true; }
        return false;
    }

    char styChar (Style s) { return s == Style::B ? 'b' : s == Style::Chords ? 'c' : s == Style::Lines ? 'l' : '?'; }

    /** Reads the golden file; returns false with a message on a format error. */
    bool parse (const std::string& path, std::vector<Case>& cases, int& declared, std::string& err)
    {
        std::ifstream in (path, std::ios::binary);
        if (! in) { err = "cannot open " + path; return false; }
        std::string line;
        Case* c = nullptr;
        bool inExpect = false;
        int version = 0, ln = 0;
        declared = -1;
        while (std::getline (in, line))
        {
            ln++;
            const size_t hash = line.find ('#');
            if (hash != std::string::npos) line.resize (hash);
            std::istringstream ss (line);
            std::vector<std::string> k;
            std::string tok;
            while (ss >> tok) k.push_back (tok);
            if (k.empty()) continue;
            auto num = [&] (size_t i) -> double
            {
                if (i >= k.size()) { err = "line " + std::to_string (ln) + ": missing field"; throw 1; }
                char* end = nullptr;
                const double x = std::strtod (k[i].c_str(), &end);
                if (end == k[i].c_str() || *end != '\0') { err = "line " + std::to_string (ln) + ": bad number " + k[i]; throw 1; }
                return x;
            };
            auto hops = [&] (size_t i) { return static_cast<long long> (num (i)); };
            try
            {
                if (k[0] == "golden")
                {
                    if (k.size() < 3 || k[1] != "poly-rule") { err = "not a poly-rule golden file"; return false; }
                    version = static_cast<int> (num (2));
                    if (k.size() >= 5 && k[3] == "cases") declared = static_cast<int> (num (4));
                    continue;
                }
                if (k[0] == "case")
                {
                    cases.emplace_back();
                    c = &cases.back();
                    c->name = k.size() > 1 ? k[1] : "?";
                    inExpect = false;
                    continue;
                }
                if (c == nullptr) { err = "line " + std::to_string (ln) + ": outside a case"; return false; }
                if (k[0] == "end") { c = nullptr; continue; }
                if (k[0] == "expect") { inExpect = true; continue; }
                if (inExpect)
                {
                    if (k[0] == "on" || k[0] == "off" || k[0] == "flush") c->events.push_back (line.substr (line.find_first_not_of (" \t")));
                    else if (k[0] == "sty") c->sty.push_back ("sty " + k.at (1) + " " + k.at (2));
                    else if (k[0] == "est") c->est.push_back ("est " + k.at (1) + " " + k.at (2));
                    else if (k[0] == "switches") c->switches = hops (1);
                    else { err = "line " + std::to_string (ln) + ": unknown expect line " + k[0]; return false; }
                    // normalise the event text (single spaces) for the comparison
                    if (k[0] == "on" || k[0] == "off" || k[0] == "flush")
                    {
                        std::string s;
                        for (size_t i = 0; i < k.size(); i++) s += (i ? " " : "") + k[i];
                        c->events.back() = s;
                    }
                    continue;
                }
                const std::string& d = k[0];
                if (d == "hops") c->hops = hops (1);
                else if (d == "start") { c->style = k.at (1); c->sens = num (2); }
                else if (d == "inputs") { c->pk0 = num (1) != 0; c->guard = num (2) != 0; }
                else if (d == "base")
                {
                    c->level = num (1); c->lRand = num (2); c->flux = num (3); c->fRand = num (4);
                    c->pNoise = num (5); c->kNoise = num (6); c->seed = static_cast<std::uint32_t> (num (7));
                }
                else if (d == "ghost") for (int i = 0; i < 5; i++) c->ghost[i] = num (static_cast<size_t> (i + 1));
                else if (d == "fbase") c->fbase = num (1);
                else if (d == "fgain") c->fgain = num (1);
                else if (d == "n")
                    c->notes.push_back ({ static_cast<int> (num (1)), hops (2), num (3), num (4), num (5), num (6), num (7),
                                          num (8) != 0, num (9), num (10), num (11), hops (12) });
                else if (d == "gate") c->over.push_back ({ d, 0, hops (1), hops (2), 0 });
                else if (d == "lvl" || d == "flx") c->over.push_back ({ d, 0, hops (1), hops (2), num (3) });
                else if (d == "setp" || d == "setk") c->over.push_back ({ d, static_cast<int> (num (1)), hops (2), hops (3), fromHex (k.at (4)) });
                else if (d == "odd") c->over.push_back ({ d, static_cast<int> (num (1)), hops (2), hops (3), num (4) });
                else if (d == "edge") c->over.push_back ({ d, static_cast<int> (num (1)), hops (2), hops (3), 0 });
                else if (d == "frame") c->over.push_back ({ d, 0, hops (1), hops (2), fromHex (k.at (3)) });
                else if (d == "at")
                {
                    if (k.at (2) == "style") c->sched.push_back ({ hops (1), true, k.at (3), 0 });
                    else if (k.at (2) == "sens") c->sched.push_back ({ hops (1), false, "", num (3) });
                    else { err = "line " + std::to_string (ln) + ": at " + k[2] + "?"; return false; }
                }
                else { err = "line " + std::to_string (ln) + ": unknown directive " + d; return false; }
            }
            catch (int) { return false; }
            catch (const std::out_of_range&) { err = "line " + std::to_string (ln) + ": missing field"; return false; }
        }
        if (c != nullptr) { err = "the last case has no end"; return false; }
        if (version != 1) { err = "golden version " + std::to_string (version) + ", this test reads 1"; return false; }
        return true;
    }

    struct Frame
    {
        double P[N_PITCH], pk0[N_PITCH], odd[N_PITCH], low[N_PITCH];
        std::uint8_t edge[N_PITCH];
        double level = 0, flux = 0, frameAmp = 0;
    };

    /** makeStream() of poly_rule_golden.mjs, operation for operation. */
    class Stream
    {
    public:
        explicit Stream (const Case& cs) : c (cs), s (cs.seed), D (cs.notes.size(), 0.0) {}

        const Frame& next()
        {
            for (int m = 0; m < N_PITCH; m++) { nP[m] = c.pNoise * r(); nK[m] = c.kNoise * r(); }
            double flux = c.flux + c.fRand * r();
            double level = c.level + c.lRand * (r() - 0.5);
            for (int m = 0; m < N_PITCH; m++) { A[m] = 0; K[m] = 0; B[m] = 0; f.odd[m] = 1; f.low[m] = 1; f.edge[m] = 0; }
            for (size_t i = 0; i < c.notes.size(); i++)
            {
                const Note& nt = c.notes[i];
                if (t >= nt.at - 40 && (nt.until < 0 || t < nt.until)) B[nt.m] += nt.pkBase;
                if (t < nt.at) continue;
                const long long k = t - nt.at;
                D[i] = k == 0 ? 1.0 : D[i] * nt.decay;
                if (nt.until >= 0 && t >= nt.until) continue;
                const double a = nt.amp * js::min (1.0, static_cast<double> (k + 1) / nt.ramp) * D[i];
                A[nt.m] += a;
                K[nt.m] += a * nt.pkMul;
                if (nt.odd >= 0) f.odd[nt.m] = nt.odd;
                if (k == 0 && ! nt.soft) { flux = js::max (flux, nt.flux); level += nt.rise; }
            }
            for (int m = 0; m < N_PITCH; m++)
            {
                double x = A[m];
                for (int i = 0; i < 5; i++) if (m - HI[i] >= 0) x += c.ghost[i] * A[m - HI[i]];
                f.P[m] = nP[m] + x;
                f.pk0[m] = nK[m] + B[m] + K[m];
            }
            double fb = c.fbase;
            for (const Over& o : c.over)
            {
                if (t < o.from || t >= o.to) continue;
                if (o.kind == "gate") level = -75;
                else if (o.kind == "lvl") level = o.v;
                else if (o.kind == "flx") flux = o.v;
                else if (o.kind == "setp") f.P[o.m] = o.v;
                else if (o.kind == "setk") f.pk0[o.m] = o.v;
                else if (o.kind == "odd") f.odd[o.m] = o.v;
                else if (o.kind == "edge") f.edge[o.m] = 1;
                else if (o.kind == "frame") fb = o.v;
            }
            double S = 0;
            for (int m = 0; m < N_PITCH; m++) S += f.P[m];
            f.level = level;
            f.flux = flux;
            f.frameAmp = fb + c.fgain * S;
            t++;
            return f;
        }

    private:
        double r() { s = s * 1664525u + 1013904223u; return s / 4294967296.0; }
        const Case& c;
        std::uint32_t s;
        std::vector<double> D;
        double nP[N_PITCH], nK[N_PITCH], A[N_PITCH], K[N_PITCH], B[N_PITCH];
        Frame f;
        long long t = 0;
    };

    struct Result { std::vector<std::string> events, sty, est; long long switches = 0; };

    bool run (const Case& c, Result& res, std::string& err)
    {
        NoteRuleParams p;
        if (! parseStyle (c.style, p.style)) { err = "style " + c.style; return false; }
        p.arpSens = c.sens;
        p.velMode = VelMode::P;                     // the reference's velocity formula and ghost guard
        p.harmUp = 1.0;
        auto rule = std::make_unique<NoteRule> (p);
        auto out = std::make_unique<RuleEventList>();
        std::vector<Sched> sched = c.sched;
        std::stable_sort (sched.begin(), sched.end(), [] (const Sched& a, const Sched& b) { return a.hop < b.hop; });
        auto take = [&]
        {
            if (out->dropped) { err = "event list overflow"; return false; }
            for (int i = 0; i < out->count; i++)
            {
                const RuleEvent& e = out->items[i];
                const int m = e.midi - PITCH_LO;
                res.events.push_back (e.on ? "on " + std::to_string (e.hop) + " " + std::to_string (m) + (e.arp ? " a " : " p ") + hexOf (e.vel)
                                           : "off " + std::to_string (e.hop) + " " + std::to_string (m));
            }
            return true;
        };
        Stream stream (c);
        size_t si = 0;
        char lastSty = 0;
        std::string lastEst = hexOf (0.0);
        for (long long t = 0; t < c.hops; t++)
        {
            for (; si < sched.size() && sched[si].hop == t; si++)
            {
                if (sched[si].style) { if (! parseStyle (sched[si].s, rule->p.style)) { err = "style " + sched[si].s; return false; } }
                else rule->p.arpSens = sched[si].v;
            }
            const Frame& f = stream.next();
            out->clear();
            rule->step (f.P, f.level, f.flux, f.odd, f.low, *out, c.pk0 ? f.pk0 : nullptr,
                        c.guard ? &f.frameAmp : nullptr, c.guard ? f.edge : nullptr);
            if (! take()) return false;
            const char st = styChar (rule->styleNow());
            if (st != lastSty) { res.sty.push_back ("sty " + std::to_string (t) + " " + st); lastSty = st; }
            const std::string e = hexOf (rule->autoEst());
            if (e != lastEst) { res.est.push_back ("est " + std::to_string (t) + " " + e); lastEst = e; }
        }
        out->clear();
        rule->flush (*out);
        res.events.push_back ("flush");
        if (! take()) return false;
        res.switches = rule->autoSwitches();
        return true;
    }

    /** First difference, or "" when identical. */
    std::string compare (const Case& c, const Result& r)
    {
        struct L { const char* what; const std::vector<std::string>& a; const std::vector<std::string>& b; };
        const L lists[3] = { { "event", c.events, r.events }, { "styleNow change", c.sty, r.sty }, { "autoEst change", c.est, r.est } };
        for (const L& l : lists)
        {
            const size_t n = std::max (l.a.size(), l.b.size());
            for (size_t i = 0; i < n; i++)
            {
                const std::string a = i < l.a.size() ? l.a[i] : "(none)", b = i < l.b.size() ? l.b[i] : "(none)";
                if (a != b)
                    return std::string (l.what) + " #" + std::to_string (i + 1) + " of " + std::to_string (l.a.size()) + ": expected \"" + a + "\", got \"" + b + "\"";
            }
        }
        if (c.switches != r.switches)
            return "AUTO switches: expected " + std::to_string (c.switches) + ", got " + std::to_string (r.switches);
        return "";
    }

    std::string defaultPath()
    {
        std::string f = __FILE__;
        const size_t cut = f.find_last_of ("/\\");
        return (cut == std::string::npos ? std::string (".") : f.substr (0, cut)) + "/golden/poly_rule_golden.txt";
    }
}

int main (int argc, char** argv)
{
    // the reference was decided with the study's presets (decomposer lambda 400);
    // since 29 October 2026 the shipped ones are 0.0135 / 0.015 (notes.h)
    STYLE_CHORDS.absOn = 0.008;
    STYLE_LINES.absOn = 0.009;
    const std::string path = argc > 1 ? argv[1] : defaultPath();
    std::vector<Case> cases;
    int declared = -1;
    std::string err;
    if (! parse (path, cases, declared, err))
    {
        std::fprintf (stderr, "FAIL %s: %s\n", path.c_str(), err.c_str());
        return 1;
    }
    PT_CHECK (static_cast<int> (cases.size()) == declared, "%zu cases read, %d declared (truncated file?)", cases.size(), declared);
    PT_CHECK (cases.size() >= 40, "only %zu cases", cases.size());
    long long hops = 0, ons = 0, arp = 0;
    int failed = 0;
    for (const Case& c : cases)
    {
        Result r;
        std::string e;
        if (! run (c, r, e)) { PT_CHECK (false, "%s: %s", c.name.c_str(), e.c_str()); failed++; continue; }
        const std::string d = compare (c, r);
        if (! d.empty()) { PT_CHECK (false, "%s: %s", c.name.c_str(), d.c_str()); failed++; }
        hops += c.hops;
        for (const std::string& s : c.events)
            if (s.rfind ("on ", 0) == 0) { ons++; if (s.find (" a ") != std::string::npos) arp++; }
    }
    std::printf ("test_poly_rule_golden: %s: %zu cases, %lld hops, %lld note-ons (%lld arpeggio); %d case(s) differ\n",
                 path.c_str(), cases.size(), hops, ons, arp, failed);
    return polytest::finish ("test_poly_rule_golden");
}
