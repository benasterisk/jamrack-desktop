// Port of js/audio/guitar/poly/notes.js: per-hop note rule of the POLY engine.
// Turns the pitch activations of the decomposer, the level and the spectral
// flux into note-on / note-off decisions (causal port of test/poly/notes.py
// with the thresholds of test/poly/params-merged.json "best", amended by
// rule B of docs/chords-arpeggios-study.md, 11 October 2026):
//   - a raw onset that falls inside the refractory while the decision window
//     is still open EXTENDS the window (it closes windowHops after the last
//     onset or extension) instead of being dropped: the late strings of a
//     strum get their decision;
//   - the per-pitch rise test compares P[m] with riseX times its TROUGH, the
//     lowest of its value 4 hops before the onset and of every hop since (the
//     current hop excluded), so a string that still sounds is re-struck as
//     soon as it climbs again;
//   - NOTE_RULE: riseX 1.2 -> 2.5, fluxThr 2.0 -> 2.25, refractory 10 -> 20,
//     agree 2 -> 1.
//
// Two POLY controls on top of rule B (study section 7; notes.js describes
// them in full, this port follows it line for line):
//   - ARPEGGIO SENS (arpSens 0..1, 0 = off = rule B exactly): a note-on path
//     without onset, from the rise of the pitch's own pre-AGC fundamental peak
//     (the pk0 input) of >= 18 - 12 arpSens dB over its mean 9..37 hops
//     earlier, on this hop and the previous one, no note-on of the pitch in
//     the last 37 hops; same guards, velocity and note-off; why "arp".
//     Hum guard (notes.js, review of 12 October 2026; not in the study's
//     VRule): a candidate must also stand out of a steady signal. The whole
//     medium-window frame (frameAmp, sqrt of the energy of the windowed frame)
//     rose less than 12 dB over its own mean of hops t-37..t-9 (same sum order
//     and 1e-5 floor as the fundamental's rise), the fundamental rose at least
//     3 dB more than the frame, and the fundamental is a real peak, not the
//     skirt of a stronger one just outside its +-1-bin band (pk0Edge). Each
//     part is off when its input is missing (rule-level callers: the study's
//     rule exactly).
//   - STYLE (Style::Chords / Lines / Auto, Style::B = rule B, internal):
//     swaps absOn, riseX, riseDb, absChordN, absChordK at the start of each
//     hop; AUTO picks LINES or CHORDS from the rule's own recent note-ons
//     (attack groups of 19 hops, mean over the groups started in the last 750
//     hops, LINES -> CHORDS at 1.5, back at 1.3; decided from hops < t).
// A style or arpSens written into `p` between two step() calls takes effect
// at the next hop (the JS setParams()).
//
// Deliberate difference: the JS treats ANY unknown style string as 'auto',
// and a change between two unknown strings ('auto' -> 'x') restarts AUTO in
// LINES; here a style is an enum, so only a change of the enum value does.
//
// Real-time port (rule 3.3-3): the JS Map of voices becomes a fixed table of
// N_PITCH slots plus an insertion-ordered list (Map iteration order, which the
// weakest-voice search and flush depend on through ties); events go to a
// fixed-capacity list; the ARPEGGIO and AUTO state live in fixed rings. No
// allocation in step() / flush().
#pragma once

#include "midpluck/poly/bank.h"

#include <cstdint>

namespace midpluck::poly
{
    /** STYLE of notes.js: 'b' (rule B, internal: the raw scalars of NoteRuleParams),
     *  'chords', 'lines', 'auto' (user-facing). The numeric values are stable
     *  (the meter event and the plugin state may carry them). */
    enum class Style : int
    {
        B = 0,
        Chords = 1,
        Lines = 2,
        Auto = 3
    };

    /** "b" | "chords" | "lines" | "auto" (static strings). */
    const char* styleName (Style s) noexcept;

    /** The five thresholds a STYLE sets (STYLE_KEYS of notes.js). */
    struct StylePreset
    {
        double absOn, riseX, riseDb, absChordN, absChordK;
    };

    /** STYLE_PRESETS of notes.js. Since 29 October 2026 (decomposer lambda 400 ->
     *  200, nmf.h): absOn CHORDS 0.008 -> 0.0135, LINES 0.009 -> 0.015 (notes.js
     *  has the measurements). Mutable like the JS export (the golden test puts
     *  the study's values back); the plugin never writes them. */
    inline StylePreset STYLE_CHORDS { 0.0135, 2.5, 4.0, 1, 0.85 };
    inline StylePreset STYLE_LINES { 0.015, 4.0, 6.0, 0, 0.85 };

    /** AUTO of notes.js: group span (hops), window (hops), hysteresis. */
    struct AutoParams
    {
        double group, win, on, off;
    };
    constexpr AutoParams AUTO { 19, 750, 1.5, 1.3 };

    /** velMode of notes.js: P = from the pitch's activation at the note-on hop
     *  ((20 log10 P + 50) / 30 clamped 0.1..1, the prototype's); Level = from
     *  the hop level in dBFS like the MONO tracker (velLoDb -> 0, velHiDb ->
     *  1, then 1 - velDyn + velDyn * raw, clamped 0.05..1). */
    enum class VelMode : int
    {
        P = 0,
        Level = 1
    };

    /** arpThresholdDb() of notes.js: ARPEGGIO SENS -> rise threshold in dB
     *  (18 - 12 s: 0.5 = 12 dB, 1 = 6 dB; above 1 counts as 1), NaN when the
     *  path is off (s <= 0 or NaN; the JS returns null). */
    double arpThresholdDb (double sens) noexcept;

    /** NOTE_RULE of notes.js (params-merged.json "best", then rule B, then the
     *  shipped STYLE / ARPEGGIO SENS); every field mutable at run time. */
    struct NoteRuleParams
    {
        double absOn = 0.008;
        double frac = 0.12;
        double riseX = 2.5;
        double fluxThr = 2.25;
        double riseDb = 6.0;
        double releaseDb = 20.0;
        double offHops = 9;
        double windowHops = 15;
        double refractory = 20;
        double octOdd = 0.25;
        double octUp = 0.5;
        double maxVoices = 6;
        double agree = 1;
        double minDelay = 0;
        double lowGuard = 0.0;
        double harmUp = 2.0;        // 1.0 until 29 October 2026 (notes.js has the measurement)
        // CHORDS floor: once absChordN notes fired in the current onset window
        // (0 = off), the base condition of the remaining candidates uses
        // absOn * absChordK. Read from here with Style::B only; the other
        // styles take it from STYLE_CHORDS / STYLE_LINES.
        double absChordN = 0;
        double absChordK = 0.85;
        // STYLE (Style::Auto shipped) and ARPEGGIO SENS 0..1 (0 = off, else
        // threshold 18 - 12 * arpSens dB; 0.5 shipped).
        Style style = Style::Auto;
        double arpSens = 0.5;
        // Velocity (29 October 2026, notes.js velMode): the activation at the
        // note-on hop is the first value over absOn (median 0.009 on GuitarSet
        // comp, 0.016 twelve hops later), so VelMode::P gave 0.3 to most notes,
        // strummed chords included, which a GM piano barely plays. Level is the
        // MONO tracker's mapping; velDyn is the DYN control (shared with MONO).
        VelMode velMode = VelMode::Level;
        double velLoDb = -48;
        double velHiDb = -12;
        double velDyn = 0.7;
        // Not in the prototype: no note-on while the hop level is under gateDb,
        // and every voice is released after silenceHops hops under it.
        double gateDb = -60;
        double silenceHops = 190;   // ~0.5 s
    };

    /** A decision of the rule: { t: 'on', midi, vel, why, hop } or { t: 'off', midi, hop }. */
    struct RuleEvent
    {
        bool on = false;
        bool arp = false;       // note-on: why 'arp' (arpeggio path) rather than 'poly'
        int midi = 0;           // raw pitch (m + PITCH_LO), before the octave / transpose shift
        double vel = 0;
        long long hop = 0;
    };

    struct RuleEventList
    {
        // per hop at most: N_PITCH silence offs + N_PITCH decay offs + 3 x N_PITCH
        // note-on path events (repick off, weakest off, on); the arpeggio path
        // shares the note-on loop (one decision per pitch per hop)
        static constexpr int capacity = 5 * N_PITCH + 8;
        RuleEvent items[capacity];
        int count = 0;
        int dropped = 0;
        void clear() noexcept { count = 0; dropped = 0; }
        void push (const RuleEvent& e) noexcept
        {
            if (count < capacity) items[count++] = e;
            else ++dropped;
        }
    };

    class NoteRule
    {
    public:
        explicit NoteRule (const NoteRuleParams& params = {}) noexcept;

        /** Clears everything, AUTO restarts in LINES (estimator history, pk0 and
         *  frameAmp rings, arpeggio state and last note-on hops cleared too). */
        void reset() noexcept;

        /** One hop. P: pitch activations (N_PITCH), level in dBFS, flux, odd and
         *  low partial ratios per pitch; pk0 (N_PITCH, may be null): the
         *  medium-window fundamental peak of every pitch before the input AGC
         *  (the arpeggio path stays off without it); frameAmp (ONE value, may
         *  be null: the JS null): sqrt of the energy of the Hann-windowed
         *  medium frame; pk0Edge (N_PITCH, 0 / 1, may be null): 1 when a
         *  pitch's pk0 sits on the skirt of a stronger peak outside its band.
         *  frameAmp and pk0Edge feed the arpeggio hum guard, each part of it
         *  off without its input. Appends to out. */
        void step (const double* P, double level, double flux, const double* odd, const double* low,
                   RuleEventList& out, const double* pk0 = nullptr, const double* frameAmp = nullptr,
                   const std::uint8_t* pk0Edge = nullptr) noexcept;

        /** Releases every voice at hop `hop` (Math.max(0, hop)), in insertion order.
         *  The STYLE / AUTO and ARPEGGIO state is kept (reset() clears it). */
        void flush (RuleEventList& out, long long hop) noexcept;
        void flush (RuleEventList& out) noexcept { flush (out, t - 1); }

        int voiceCount() const noexcept { return nVoices; }

        /** Thresholds in use at the last hop: Style::B, Chords or Lines (never
         *  Auto: what AUTO chose). The JS styleNow. */
        Style styleNow() const noexcept { return styleNow_; }
        /** AUTO estimate after the last hop (mean note-ons per attack group). */
        double autoEst() const noexcept { return autoEst_; }
        /** AUTO LINES <-> CHORDS changes since the reset. */
        long long autoSwitches() const noexcept { return autoSwitches_; }
        /** AUTO decision: false = LINES (start), true = CHORDS. */
        bool autoChords() const noexcept { return autoChords_; }

        NoteRuleParams p;
        long long t = 0;

    private:
        struct Voice { long long on = 0; double peak = 0; int below = 0; double vel = 0; };

        bool has (int m) const noexcept { return m >= 0 && m < N_PITCH && live[m]; }
        void addVoice (int m, const Voice& v) noexcept;
        void removeVoice (int m) noexcept;
        void noteOff (int m, long long hop, RuleEventList& out) noexcept;
        static Style modeOf (Style s, bool chords) noexcept;
        StylePreset styleSource() noexcept;

        static constexpr int P_RING = 8;   // hops of P kept for the "before the onset" reference
        static constexpr int B_RING = 4;   // hops of the base condition kept for `agree`
        static constexpr int K_RING = 64;  // hops of pk0 kept (> ARP_PRE_A)
        // AUTO attack groups alive at once: groups start >= AUTO.group + 1 hops
        // apart, so at most ceil(750 / 20) + 2 = 40 lie in the window
        static constexpr int G_RING = 64;

        double levels[8];
        double Phist[P_RING * N_PITCH];
        std::uint8_t baseHist[B_RING * N_PITCH];
        std::uint8_t baseLow[B_RING * N_PITCH];   // base condition at absOn * absChordK
        double trough[N_PITCH];            // lowest P per pitch since just before the onset (Float64Array in the JS)
        std::uint8_t fired[N_PITCH];
        std::uint8_t cond[N_PITCH];
        double lastOnset = -1e9;
        double lastFlux = 0;
        double onsetHop = -1e6;            // last accepted onset
        double winHop = -1e6;              // last onset or extension: the window closes windowHops after it
        double newCount = 0;               // note-ons since the last accepted onset (CHORDS floor)
        long long quietHops = 0;

        // arpeggio path
        double Khist[K_RING * N_PITCH];    // pk0 ring (Float64Array in the JS)
        double Ehist[K_RING];              // frameAmp ring (arpeggio hum guard; Float64Array in the JS)
        std::uint8_t arpPrev[N_PITCH];     // arpeggio base condition at t - 1
        std::uint8_t arpCand[N_PITCH];
        double lastOn[N_PITCH];            // hop of the last note-on of each pitch (either path)
        bool arpOn = false;

        // STYLE / AUTO
        double gStart[G_RING];             // AUTO attack groups: first hop, note-on count
        std::int32_t gCount[G_RING];
        int gHead = 0, gLen = 0;
        long long gSum = 0;
        double autoEst_ = 0;
        bool autoChords_ = false;
        long long autoSwitches_ = 0;
        Style style_ = Style::Auto;        // p.style at the last hop (a change restarts AUTO in LINES)
        Style styleNow_ = Style::Lines;

        // Map pitch index -> voice, insertion-ordered
        Voice voices[N_PITCH];
        bool live[N_PITCH];
        int orderList[N_PITCH];
        int nVoices = 0;
    };
}
