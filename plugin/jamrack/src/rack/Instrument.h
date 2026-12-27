// JamRack: ONE instrument of the rack, the C++ counterpart of a web rack
// instance (js/audio/instance.js Instrument): an engine (ANALOG = AnalogSynth,
// GM = one MIDI channel of the processor's gm::GmHost, SFZ = sfz::Player) and
// the module chain after it (filter, volume x make-up, pan, mute / solo,
// reverb and delay sends: ModuleChain), driven by the 24 parameters of
// RackParams' slot layout.
//
// It is the unit a rack module is made of (rack/Rack.h owns 8 of them, slot k
// on GM channel k) and the unit a stage-B looper track will own (one more
// Instrument per track, on its own GM channel, its own parameter block): see
// plugin/jamrack/STAGE-B-NOTES.md.
//
// Contract (all on the audio thread, no allocation, no lock):
//   beginBlock()   once per block, before any note: reads the parameters
//                  (engine switch, sound, envelope, key range, OCTAVE /
//                  TRANSPOSE, REPEAT), the SFZ bank to play, the solo context
//   noteOn / noteOff / setWheel / setSustain / allNotesOff   between spans
//   clear (n), then for each span renderEngines (from, to) (ANALOG and SFZ add
//   into the instrument's buffers; GM is rendered by GmHost::render for every
//   channel at once into the SAME buffers: the owner passes bufferL / bufferR
//   of each instrument to it), then processChain (n, buses) at the end of the
//   chunk.
// Notes are keyed by the INPUT key (before OCTAVE / TRANSPOSE), as the web's
// Instrument.voices: a note-off finds its note even if OCTAVE moved meanwhile.
#pragma once

#include "ModuleChain.h"
#include "RackParams.h"
#include "gm/GmHost.h"
#include "sfz/SfzPlayer.h"
#include "synth/AnalogSynth.h"

#include <atomic>

namespace jamrack::rack
{
    /** The raw values of one instrument's parameters (APVTS getRawParameterValue). */
    struct InstrumentParams
    {
        std::atomic<float>* p[numSlotParams] = {};
        /** The slot layout of RackParams for slot `s` ("m<s+1>_..."). */
        static InstrumentParams forSlot (juce::AudioProcessorValueTreeState& apvts, int s);
    };

    class Instrument
    {
    public:
        static constexpr int maxBlock = 512;

        Instrument() = default;

        /** Once, before prepare: its GM host and channel (0..gm::maxSlots-1), its parameters. */
        void bind (gm::GmHost& host, int gmChannel, const InstrumentParams& params) noexcept;
        void prepare (double sampleRate);
        void reset() noexcept;

        /**
         * Block start. active = false: the instrument fades out and plays nothing;
         * a new `epoch` cuts what it plays (its content was replaced); `bank` is the SFZ
         * bank it plays (kept alive by its owner); `anySolo`: another instrument of the
         * same group is soloed.
         */
        void beginBlock (bool active, int epoch, const sfz::Bank* bank, int wheel14, int bendRangeSemis,
                         bool anySolo) noexcept;

        // ---- notes (key = the input note, 0..127; velocity 1..127)
        /** PLAY is on and the key is in LOW..HIGH (an SFZ keyswitch always passes). */
        bool accepts (int key) const noexcept;
        bool isKeyswitch (int key) const noexcept;
        void noteOn (int key, int velocity) noexcept;
        void noteOff (int key) noexcept;
        void setWheel (int wheel14, int rangeSemis) noexcept;
        void setSustain (bool down) noexcept;
        /** fast: a 4..6 ms fade (bypass, SOUND off, the instrument replaced); else the
         *  releases (60 ms, the web's allNotesOff). */
        void allNotesOff (bool fast) noexcept;

        // ---- audio
        float* bufferL() noexcept { return bufL; }
        float* bufferR() noexcept { return bufR; }
        void clear (int n) noexcept;
        /** ANALOG and SFZ voices of [from, to), added to the buffers. */
        void renderEngines (int from, int to) noexcept;
        /** The chain over the chunk's n samples, ADDED to the buses; false when skipped (silent). */
        bool processChain (int n, float* dryL, float* dryR, float* revL, float* revR, float* delL, float* delR) noexcept;

        // ---- state
        bool isActive() const noexcept { return active; }
        bool isSoloed() const noexcept;
        int engine() const noexcept { return engineNow; }
        int soundingNote (int key) const noexcept { return sounding[key & 127]; }
        const sfz::Bank* sfzBank() const noexcept { return sfz.getBank(); }
        int activeVoices() const noexcept;
        float lastPeak() const noexcept { return peak; }

        // ---- note repeat (REPEAT, REPEAT DIV), clocked by the owner (Rack)
        bool repeatOn() const noexcept { return repeat; }
        int repeatDivision() const noexcept { return repeatDiv; }
        struct RepeatClock
        {
            bool running = false;
            double countdown = 0.0;           // samples to the next re-strike
            long long strikes = 0;
            long long times[64] = {};         // sample of the last strikes (tests)
        };
        RepeatClock clock;

    private:
        float read (int param) const noexcept;
        int readInt (int param) const noexcept;
        bool readBool (int param) const noexcept;

        gm::GmHost* gm = nullptr;
        int channel = 0;
        InstrumentParams params;

        synth::AnalogSynth analog;
        sfz::Player sfz;
        ModuleChain chain;
        int engineNow = engineGm;
        int seenEpoch = 0;
        bool active = false, play = true, repeat = false, sustain = false;
        int lo = 21, hi = 108, octave = 0, transpose = 0, repeatDiv = 3;
        signed char sounding[128] = {};       // per input key: the note sent to the engine (-1 none)
        float bufL[maxBlock] = {}, bufR[maxBlock] = {};
        float peak = 0.0f;
    };
}
