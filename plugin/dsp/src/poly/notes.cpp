// Port of js/audio/guitar/poly/notes.js (see midpluck/poly/notes.h).

#include "midpluck/poly/notes.h"
#include "midpluck/poly/v8math.h"
#include "midpluck/jsmath.h"

#include <cmath>
#include <limits>

namespace midpluck::poly
{
    namespace
    {
        constexpr int HARMONIC_INTERVALS[5] = { 12, 19, 24, 28, 31 };
        constexpr double INF = std::numeric_limits<double>::infinity();

        // arpeggio path (study VRule defaults arpAgree 2, arpRefr 37, arpShare 0.03,
        // arpPreA 37, arpPreB 9, arpFloor 1e-5, arpRetrig 0, arpFired true)
        constexpr int ARP_PRE_A = 37;      // the reference mean covers hops t-37 .. t-9 (24-99 ms)
        constexpr int ARP_PRE_B = 9;
        constexpr int ARP_N_PRE = ARP_PRE_A - ARP_PRE_B + 1;
        constexpr double ARP_SHARE = 0.03;
        constexpr double ARP_REFR = 37;    // no arpeggio note-on within 37 hops (100 ms) of a note-on of the same pitch
        constexpr double ARP_FLOOR = 1e-5;
        // hum guard (notes.h): the frame may rise less than ARP_FRAME_RISE dB over
        // its own 9..37-hop mean, and the fundamental must out-rise it by ARP_MARGIN dB
        constexpr double ARP_FRAME_RISE = 12;
        constexpr double ARP_MARGIN = 3;
    }

    const char* styleName (Style s) noexcept
    {
        switch (s)
        {
            case Style::B: return "b";
            case Style::Chords: return "chords";
            case Style::Lines: return "lines";
            case Style::Auto: break;
        }
        return "auto";
    }

    double arpThresholdDb (double sens) noexcept
    {
        const double s = js::min (1.0, sens);       // Math.min(1, +sens)
        return s > 0 ? 18 - 12 * s : js::NaN;       // null when off
    }

    NoteRule::NoteRule (const NoteRuleParams& params) noexcept : p (params)
    {
        for (int m = 0; m < N_PITCH; m++) { live[m] = false; orderList[m] = 0; cond[m] = 0; }
        reset();
    }

    void NoteRule::reset() noexcept
    {
        t = 0;
        for (double& l : levels) l = INF;
        for (double& x : Phist) x = 0;
        for (std::uint8_t& x : baseHist) x = 0;
        for (std::uint8_t& x : baseLow) x = 0;
        for (double& x : trough) x = 0;
        for (std::uint8_t& x : fired) x = 0;
        lastOnset = -1e9;
        lastFlux = 0;
        onsetHop = -1e6;
        winHop = -1e6;
        newCount = 0;
        quietHops = 0;
        for (int m = 0; m < N_PITCH; m++) live[m] = false;
        nVoices = 0;
        for (double& x : Khist) x = 0;
        for (double& x : Ehist) x = 0;
        for (std::uint8_t& x : arpPrev) x = 0;
        for (std::uint8_t& x : arpCand) x = 0;
        for (double& x : lastOn) x = -1e9;
        arpOn = false;
        for (double& x : gStart) x = 0;
        for (std::int32_t& x : gCount) x = 0;
        gHead = 0; gLen = 0; gSum = 0;
        autoEst_ = 0;
        autoChords_ = false;
        autoSwitches_ = 0;
        style_ = p.style;
        styleNow_ = modeOf (p.style, false);
    }

    Style NoteRule::modeOf (Style s, bool chords) noexcept
    {
        if (s == Style::B || s == Style::Chords || s == Style::Lines) return s;
        return chords ? Style::Chords : Style::Lines;
    }

    StylePreset NoteRule::styleSource() noexcept
    {
        const Style st = p.style;
        if (st != style_)              // changed since the last hop: entering AUTO restarts it in LINES
        {
            style_ = st;
            autoChords_ = false;
        }
        if (st == Style::B)
        {
            styleNow_ = Style::B;
            return { p.absOn, p.riseX, p.riseDb, p.absChordN, p.absChordK };
        }
        if (st == Style::Chords) { styleNow_ = Style::Chords; return STYLE_CHORDS; }
        if (st == Style::Lines) { styleNow_ = Style::Lines; return STYLE_LINES; }
        // Style::Auto (and any other value)
        const double e = autoEst_;
        if (! autoChords_ && e >= AUTO.on) { autoChords_ = true; autoSwitches_++; }
        else if (autoChords_ && e <= AUTO.off) { autoChords_ = false; autoSwitches_++; }
        styleNow_ = autoChords_ ? Style::Chords : Style::Lines;
        return autoChords_ ? STYLE_CHORDS : STYLE_LINES;
    }

    void NoteRule::addVoice (int m, const Voice& v) noexcept
    {
        // Map.set on an absent key: appended at the end of the iteration order
        voices[m] = v;
        live[m] = true;
        orderList[nVoices++] = m;
    }

    void NoteRule::removeVoice (int m) noexcept
    {
        if (! has (m)) return;
        live[m] = false;
        int i = 0;
        while (i < nVoices && orderList[i] != m) i++;
        for (; i + 1 < nVoices; i++) orderList[i] = orderList[i + 1];
        nVoices--;
    }

    void NoteRule::noteOff (int m, long long hop, RuleEventList& out) noexcept
    {
        removeVoice (m);
        RuleEvent e;
        e.on = false;
        e.midi = m + PITCH_LO;
        e.hop = hop;
        out.push (e);
    }

    void NoteRule::flush (RuleEventList& out, long long hop) noexcept
    {
        const long long h = hop > 0 ? hop : 0;     // Math.max(0, hop)
        while (nVoices > 0) noteOff (orderList[0], h, out);
    }

    void NoteRule::step (const double* P, double level, double flux, const double* odd, const double* low,
                         RuleEventList& out, const double* pk0, const double* frameAmp,
                         const std::uint8_t* pk0Edge) noexcept
    {
        const long long tt = t;
        const double td = static_cast<double> (tt);
        const StylePreset sty = styleSource();
        const double absOn = sty.absOn, riseX = sty.riseX, riseDb = sty.riseDb;
        const double absChordN = sty.absChordN, absChordK = sty.absChordK;
        if (pk0 != nullptr)
        {
            double* row = Khist + static_cast<int> (tt % K_RING) * N_PITCH;
            for (int m = 0; m < N_PITCH; m++) row[m] = pk0[m];
        }
        const bool hasFrame = frameAmp != nullptr;
        if (hasFrame) Ehist[static_cast<int> (tt % K_RING)] = *frameAmp;

        // ---- level gate (see gateDb)
        const bool gated = level < p.gateDb;
        if (gated)
        {
            if (++quietHops >= p.silenceHops && nVoices > 0) flush (out, tt);
        }
        else
        {
            quietHops = 0;
        }

        // ---- onset detection
        levels[tt & 7] = level;
        double past = INF;
        for (int d = 3; d <= 6; d++)
            if (tt - d >= 0) past = js::min (past, levels[(tt - d) & 7]);
        const double rise = level - past;
        const bool raw = (flux >= p.fluxThr && rise >= riseDb) || flux >= 2 * p.fluxThr;
        // P of this hop into the ring before reading "4 hops ago"
        const int pRow = static_cast<int> (tt % P_RING) * N_PITCH;
        for (int m = 0; m < N_PITCH; m++) Phist[pRow + m] = P[m];
        if (raw && (td - lastOnset >= p.refractory || (td - lastOnset <= 4 && flux >= 1.5 * lastFlux)))
        {
            lastOnset = td;
            lastFlux = flux;
            onsetHop = td;
            winHop = td;
            newCount = 0;
            for (std::uint8_t& f : fired) f = 0;
            // the trough starts at P 4 hops before the onset (Math.max(0, t - 4))
            const long long bh = tt - 4 > 0 ? tt - 4 : 0;
            const int bRow0 = static_cast<int> (bh % P_RING) * N_PITCH;
            for (int m = 0; m < N_PITCH; m++) trough[m] = Phist[bRow0 + m];
        }
        else if (raw && td - winHop <= p.windowHops)
        {
            winHop = td;              // a later string of the same strum: keep the window open
        }

        // ---- base condition (and the CHORDS floor once the window has fired absChordN notes)
        double S = 0;
        for (int m = 0; m < N_PITCH; m++) S += P[m];
        const double relThr = p.frac * S;
        const int bRow = static_cast<int> (tt % B_RING) * N_PITCH;
        for (int m = 0; m < N_PITCH; m++) baseHist[bRow + m] = (P[m] > absOn && P[m] > relThr) ? 1 : 0;
        const bool lowMode = absChordN > 0 && newCount >= absChordN;
        if (absChordN > 0)
        {
            const double a2 = absOn * absChordK;
            for (int m = 0; m < N_PITCH; m++) baseLow[bRow + m] = (P[m] > a2 && P[m] > relThr) ? 1 : 0;
        }
        const std::uint8_t* baseUse = lowMode ? baseLow : baseHist;

        // ---- arpeggio path: candidates from the fundamental's own rise (no onset needed)
        bool anyArp = false;
        const double X = arpThresholdDb (p.arpSens);
        if (! std::isnan (X) && pk0 != nullptr)
        {
            arpOn = true;
            const double shareThr = ARP_SHARE * S;
            // hum guard: rise of the whole frame over the same reference hops as r1
            double eRise = 0;
            const bool frameOk = hasFrame && ! gated && tt >= ARP_PRE_A;
            if (frameOk)
            {
                double s = 0;
                for (int d = ARP_PRE_B; d <= ARP_PRE_A; d++) s += Ehist[static_cast<int> ((tt - d) % K_RING)];
                eRise = 20 * v8math::log10 (js::max (*frameAmp, ARP_FLOOR))
                      - 20 * v8math::log10 (js::max (s / ARP_N_PRE, ARP_FLOOR));
            }
            for (int m = 0; m < N_PITCH; m++)
            {
                std::uint8_t c = 0;
                if (! gated && tt >= ARP_PRE_A)
                {
                    // summed in this order (no running sum): bit-exact with notes.js and the study
                    double s = 0;
                    for (int d = ARP_PRE_B; d <= ARP_PRE_A; d++)
                        s += Khist[static_cast<int> ((tt - d) % K_RING) * N_PITCH + m];
                    const double r1 = 20 * v8math::log10 (js::max (pk0[m], ARP_FLOOR))
                                    - 20 * v8math::log10 (js::max (s / ARP_N_PRE, ARP_FLOOR));
                    c = (r1 >= X && P[m] > absOn && P[m] >= shareThr && odd[m] >= p.octOdd) ? 1 : 0;
                    if (c && frameOk && ! (eRise < ARP_FRAME_RISE && r1 - eRise >= ARP_MARGIN)) c = 0;
                    if (c && pk0Edge != nullptr && pk0Edge[m]) c = 0;
                }
                const std::uint8_t fire = (c && arpPrev[m] && td - lastOn[m] >= ARP_REFR) ? 1 : 0;   // this hop and the previous one
                arpPrev[m] = c;
                arpCand[m] = fire;
                if (fire) anyArp = true;
            }
        }
        else if (arpOn)               // switched off: the next switch-on needs two fresh hops
        {
            arpOn = false;
            for (std::uint8_t& x : arpPrev) x = 0;
            for (std::uint8_t& x : arpCand) x = 0;
        }

        // ---- window candidates
        // the window is measured from the last onset or extension; minDelay from the onset itself
        const double since = td - winHop;
        const bool inWin = ! gated && onsetHop >= 0 && since <= p.windowHops && td - onsetHop >= p.minDelay;
        bool any = false;
        if (inWin)
        {
            const double riseFloor = absOn / 4;
            for (int m = 0; m < N_PITCH; m++)
            {
                std::uint8_t c = 1;
                for (int d = 0; d < p.agree && c; d++)
                {
                    if (tt - d < 0) { c = 0; break; }
                    c = baseUse[static_cast<int> ((tt - d) % B_RING) * N_PITCH + m];
                }
                if (c && p.lowGuard > 0 && ! (low[m] >= p.lowGuard)) c = 0;
                if (c && ! (P[m] >= riseX * js::max (trough[m], riseFloor))) c = 0;
                if (c && ! (odd[m] >= p.octOdd)) c = 0;
                cond[m] = c;
                if (c) any = true;
            }
        }
        else
        {
            for (std::uint8_t& c : cond) c = 0;
        }
        // the trough follows the lowest activation since the onset (this hop
        // counts from the next one on); reset at the next onset
        for (int m = 0; m < N_PITCH; m++) if (P[m] < trough[m]) trough[m] = P[m];

        // ---- note-off (before note-on, like the prototype)
        if (nVoices > 0)
        {
            const double offGain = std::pow (10.0, -p.releaseDb / 20);
            const double floor = absOn / 4;
            int i = 0;
            while (i < nVoices)
            {
                const int m = orderList[i];
                Voice& v = voices[m];
                const double x = P[m];
                if (x > v.peak) v.peak = x;
                bool removed = false;
                if (x < v.peak * offGain || x < floor)
                {
                    if (++v.below >= p.offHops) { noteOff (m, tt, out); removed = true; }
                }
                else
                {
                    v.below = 0;
                }
                if (! removed) i++;   // a deleted entry: the Map iterator moves on to the next one
            }
        }

        // ---- note-on
        int nOn = 0;
        if (any || anyArp)
        {
            for (int m = 0; m < N_PITCH; m++)
            {
                const bool gw = cond[m] && ! fired[m];     // the window's note for m (cond implies inWin)
                if (! gw && ! arpCand[m]) continue;
                const bool viaArp = ! gw;                  // arpeggio path only
                const bool hasV = live[m];
                if (hasV && td - static_cast<double> (voices[m].on) < p.refractory) continue;
                if (m - 12 >= 0 && p.octUp > 0 && live[m - 12] && P[m] < p.octUp * P[m - 12]) continue;
                if (p.harmUp > 0)
                {
                    bool ghost = false;
                    for (int d : HARMONIC_INTERVALS)
                    {
                        const int q = m - d;
                        if (q >= 0 && (live[q] || cond[q] || (viaArp && arpCand[q])) && P[q] > p.harmUp * P[m]) { ghost = true; break; }
                    }
                    if (ghost) continue;
                }
                if (hasV) noteOff (m, tt, out);              // repick
                if (nVoices >= p.maxVoices)
                {
                    int weakest = -1;
                    double wval = INF;
                    for (int i = 0; i < nVoices; i++)
                    {
                        const int q = orderList[i];
                        if (P[q] < wval) { wval = P[q]; weakest = q; }
                    }
                    if (wval >= P[m]) continue;
                    noteOff (weakest, tt, out);
                }
                double vel;
                if (p.velMode == VelMode::Level)
                {
                    const double raw = js::min (1.0, js::max (0.0, (level - p.velLoDb) / (p.velHiDb - p.velLoDb)));
                    vel = js::min (1.0, js::max (0.05, 1 - p.velDyn + p.velDyn * raw));
                }
                else
                {
                    vel = js::min (1.0, js::max (0.1, (20 * v8math::log10 (js::max (P[m], 1e-9)) + 50) / 30));
                }
                Voice nv;
                nv.on = tt;
                nv.peak = P[m];
                nv.below = 0;
                nv.vel = vel;
                addVoice (m, nv);
                lastOn[m] = td;
                if (inWin) fired[m] = 1;                   // an arpeggio note-on also counts as the window's note
                newCount++;
                nOn++;
                RuleEvent e;
                e.on = true;
                e.arp = viaArp;
                e.midi = m + PITCH_LO;
                e.vel = vel;
                e.hop = tt;
                out.push (e);
            }
        }

        // ---- AUTO estimator: mean note-ons per attack group over the last AUTO.win hops
        if (nOn > 0)
        {
            const int last = (gHead + gLen - 1) & (G_RING - 1);
            if (gLen > 0 && td - gStart[last] <= AUTO.group)
            {
                gCount[last] += nOn;
            }
            else
            {
                if (gLen == G_RING)          // cannot happen with AUTO.group >= 11 (see G_RING)
                {
                    gSum -= gCount[gHead];
                    gHead = (gHead + 1) & (G_RING - 1);
                    gLen--;
                }
                const int k = (gHead + gLen) & (G_RING - 1);
                gStart[k] = td;
                gCount[k] = nOn;
                gLen++;
            }
            gSum += nOn;
        }
        while (gLen > 0 && gStart[gHead] < td - AUTO.win)
        {
            gSum -= gCount[gHead];
            gHead = (gHead + 1) & (G_RING - 1);
            gLen--;
        }
        autoEst_ = gLen > 0 ? static_cast<double> (gSum) / gLen : 0;
        t = tt + 1;
    }
}
