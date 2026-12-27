// JamRack SFZ engine, part 1: the .sfz text parser, a C++ port of the web app's
// js/audio/sfz/parser.js (same subset of the format, same defaults, same
// quirks), plus the region helpers of js/audio/sfz/regions.js (matching,
// keyswitches, velocity gain, playback pitch).
//
// SFZ: <header> sections holding opcode=value pairs, values inherited down the
// chain global -> master -> group -> region. Unknown opcodes are kept in no
// structure and ignored: an unsupported opcode never breaks the load. #define
// is resolved here; #include is resolved by the loader (SfzBank.cpp) before
// parsing, as in the JavaScript.
//
// Opcodes the engine acts on (those of the built-in banks in sfz/ first):
//   sample, default_path (control), key, lokey, hikey, pitch_keycenter, lovel,
//   hivel, tune / pitch, transpose, pitch_keytrack, volume, pan, amp_veltrack,
//   offset, loop_mode (no_loop, one_shot, loop_continuous, loop_sustain),
//   loop_start / loopstart, loop_end / loopend, ampeg_delay, ampeg_attack,
//   ampeg_hold, ampeg_decay, ampeg_sustain, ampeg_release, cutoff, resonance,
//   fil_type, seq_length, seq_position, group, off_by / offby, off_mode,
//   trigger (attack, release, release_key, first, legato), lorand, hirand,
//   sw_lokey, sw_hikey, sw_last, sw_default, delay, xfin_lovel, xfin_hivel,
//   xfout_lovel, xfout_hivel, note_offset / octave_offset (control).
// The built-in banks use: default_path, sample, key, lokey, hikey,
// pitch_keycenter, pitch_keytrack, loop_mode=one_shot, ampeg_attack,
// ampeg_release, volume, tune, group, off_by, seq_length, seq_position,
// sw_lokey, sw_hikey, sw_default, sw_last.
//
// JUCE-free. Not real time (std::string, std::vector): parsing happens on a
// loader thread.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace jamrack::sfz
{
    /** "60", "c4", "c#4", "db-1" -> MIDI number; false if not a note (c4 = 60). */
    bool parseNote (const std::string& raw, int& out);

    struct Envelope
    {
        double delay = 0, attack = 0, hold = 0, decay = 0;
        double sustain = 1;        // 0..1 (ampeg_sustain / 100)
        double release = 0.02;     // seconds, at least 0.02 (the ARIA-like floor of the JS)
    };

    struct Region
    {
        std::string sample;        // as written in the file (backslashes kept)
        int lokey = 0, hikey = 127, keycenter = 60;
        double lovel = 0, hivel = 127;
        // pitch
        double tune = 0, transpose = 0, keytrack = 100;
        // level
        double volume = 0, pan = 0, ampVeltrack = 100, rtDecay = 0;
        // playback window (frames of the FILE's sample rate)
        double offset = 0, end = -2;      // -2 = unset, -1 = silent region
        std::string loopMode;             // "" (unset), no_loop, one_shot, loop_continuous, loop_sustain
        bool hasLoopStart = false, hasLoopEnd = false;
        double loopStart = 0, loopEnd = 0;
        Envelope ampeg;
        // filter (no cutoff opcode = no filter)
        bool hasCutoff = false;
        double cutoff = 0, resonance = 0;
        std::string filType = "lpf_2p";
        // round robin & choke groups
        int seqLength = 1, seqPosition = 1;
        int group = 0, offBy = 0;
        std::string offMode = "fast";
        // triggering
        std::string trigger = "attack";
        double loRand = 0, hiRand = 1;
        bool hasSwLast = false, hasSwDefault = false, hasSwLokey = false, hasSwHikey = false;
        int swLast = 0, swDefault = 0, swLokey = 0, swHikey = 0;
        double delay = 0;
        // velocity crossfades
        double xfinLovel = 0, xfinHivel = 0, xfoutLovel = 127, xfoutHivel = 127;

        // derived at parse time (no string work on the audio thread)
        enum class Trigger : unsigned char { attack, release, other };
        enum class Loop : unsigned char { unset, none, oneShot, continuous, sustain };
        enum class Filter : unsigned char { lowpass, highpass, bandpass, notch, allpass, peaking, lowshelf, highshelf };
        Trigger triggerKind = Trigger::attack;
        Loop loopKind = Loop::unset;
        Filter filterKind = Filter::lowpass;
        bool offModeNormal = false;

        // set by the loader: the region's sample in the bank (-1 = none)
        int sampleIndex = -1;
    };

    struct Instrument
    {
        std::string defaultPath;           // <control> default_path
        std::vector<Region> regions;
    };

    /** Parses SFZ text (includes already inlined) into regions with inheritance resolved. */
    Instrument parse (const std::string& text);

    /** default_path + sample, with forward slashes ("samples/kick.ogg"). */
    std::string samplePath (const Region& r, const Instrument& inst);

    //==============================================================================
    // js/audio/sfz/regions.js

    /** Round-robin counters per (choke group, key) and the keyswitch memory. Fixed
     *  size, no allocation (an open-addressing table of 512 entries). */
    class SeqState
    {
    public:
        int next (int group, int key) noexcept;
        void reset() noexcept;
        bool hasKeyswitch = false;
        int lastKeyswitch = 0;

    private:
        static constexpr int capacity = 512;
        struct Entry { int group = 0, key = -1, count = 0; };
        Entry table[capacity];
    };

    /** True when the note falls inside a keyswitch range of the instrument. */
    bool isKeyswitch (const Instrument& inst, int note) noexcept;

    /** Region gain at a MIDI velocity (sfizz curve, amp_veltrack, crossfades, volume dB). */
    double regionGain (const Region& r, int velocity) noexcept;

    /** Pitch ratio of a region at a note (keytrack, tune, transpose), file-rate independent. */
    double pitchRatio (const Region& r, int note) noexcept;

    /**
     * Regions triggered by a note: every region that matches sounds (velocity layers,
     * crossfades). `release` = note-off triggers (release, release_key). `roll` is
     * the one random draw in [0, 1) for lorand / hirand. Writes up to maxOut region
     * indices into out; returns how many. Real-time safe.
     */
    int matchRegions (const Instrument& inst, int note, int velocity, SeqState& seq, bool release,
                      double roll, int* out, int maxOut) noexcept;
}
