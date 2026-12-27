// JamRack 0.2.0: the rack of instrument modules (the web app's rack, js/main.js
// + js/audio/instance.js + js/audio/engine.js), audio-thread side.
//
//   note sources (the guitar's MIDI, the host's / the app's MIDI in, the app's keyboard)
//     -> Rack::noteOn / noteOff / setWheel / setSustain (js/main.js routeNoteOn / routeNoteOff /
//        routeBend / routeSustain): a note held by several sources sounds once (held count);
//        it goes to every module whose PLAY is on and whose key range holds it (keyswitch notes
//        of an SFZ bank always pass); the module adds its OCTAVE / TRANSPOSE; MUTE / SOLO are
//        gains of the module chain (15 ms), as on the web: a muted module still plays its notes
//     -> per module (a rack::Instrument): one instrument engine (ANALOG = synth/AnalogSynth, GM =
//        a channel of gm::GmHost, SFZ = sfz::Player) -> ModuleChain (filter, volume, pan,
//        mute, sends) -> dry / reverb / delay buses -> MasterBus -> stereo out
//   note repeat (REPEAT, REPEAT DIV): per module, a clock that re-strikes every held note in
//   its range at its division of the tempo, started by the first note held (js repSync /
//   repTick: the first re-strike one division after it), stopped when no note is held; the
//   tempo is the host's (plugins) or the TEMPO parameter (app, or a host without tempo).
//
// The instrument abstraction (rack/Instrument.h, STAGE-B-NOTES.md): a module is one
// rack::Instrument (engine + chain, its own GM channel) with notes in and a stereo output into
// the buses; the stage-B looper gives one to each looper track. The Rack adds what makes 8 of
// them a rack: the routing, the solo context, note repeat, the GM render pass and the master.
//
// Threads: everything here runs on the audio thread except the constructor. The message
// thread talks to it only through RackShared (atomics) and the APVTS parameters.
#pragma once

#include "Instrument.h"
#include "MasterBus.h"
#include "RackParams.h"
#include "gm/GmHost.h"

#include <atomic>

namespace jamrack::rack
{
    /** Written by the message thread, read by the audio thread (relaxed / acquire atomics). */
    struct RackShared
    {
        std::atomic<int> count { 1 };                       // modules in the rack (1..8): slots 0..count-1
        std::atomic<int> epoch[numSlots];                   // bumped when a slot's content was moved / reset
        std::atomic<const sfz::Bank*> sfzBank[numSlots];    // the SFZ bank each slot plays (kept alive by the processor)
        std::atomic<double> tempo { 100.0 };                // the TEMPO parameter (app) / fallback
        RackShared()
        {
            for (auto& e : epoch) e.store (0);
            for (auto& b : sfzBank) b.store (nullptr);
        }
    };

    /** Readouts for the editor (relaxed atomics, written once per block). */
    struct RackMeters
    {
        std::atomic<int> voices[numSlots];
        std::atomic<float> peakDb[numSlots];
        std::atomic<int> totalVoices { 0 };
        std::atomic<float> outPeakDb { -200.0f };
        std::atomic<double> tempoUsed { 100.0 };
        std::atomic<bool> hostTempo { false };
        RackMeters()
        {
            for (auto& v : voices) v.store (0);
            for (auto& p : peakDb) p.store (-200.0f);
        }
    };

   #if JAMRACK_WITH_LOOPER
    /**
     * The app's looper (looper/Looper.h, stage B), seen from the rack: its six track
     * instruments are the rack's slots maxModules..numSlots-1 (same GM pass, same buses,
     * same master); it decides where the live notes go and adds its tracks to the buses.
     * Audio thread.
     */
    class RackGuest
    {
    public:
        virtual ~RackGuest() = default;
        /** -1: the live notes play the rack's modules; k: they play track k's instrument only. */
        virtual int liveTarget() const noexcept = 0;
        /** Track k's instrument plays (its track records an instrument, not the audio input). */
        virtual bool trackInstrumentActive (int k) const noexcept = 0;
        /** After the modules' chains, before the master: the tracks' instrument outputs (after
         *  their own chain, before the track mixer) in; the looper's tracks ADDED to the buses. */
        virtual void mix (float* const* trackL, float* const* trackR, int n,
                          float* dryL, float* dryR, float* revL, float* revR, float* delL, float* delR) noexcept = 0;
        virtual bool isSilent() const noexcept = 0;
        /** 0.4.0: what the live notes do to the armed track's instrument (the looper stores the
         *  notes of a recording track): kind 0 = a note (value: velocity, 0 = released), 1 = the
         *  sustain pedal (value 0..127), 2 = every note off; offset = the frame of the chunk. */
        virtual void liveEvent (int kind, int key, int value, int offset) noexcept { juce::ignoreUnused (kind, key, value, offset); }

        /** (29 October 2026, BAND) A note the looper plays through track `track`'s instrument
         *  itself (the notes of its lane: the generated bass and drums), at frame `offset` of
         *  the chunk; velocity 0 = note off. */
        struct TrackNote { int offset = 0, track = 0, key = 0, velocity = 0; };
        /** Asked once per rack chunk of n frames, before anything is rendered: the track notes
         *  of frames 0..n-1, sorted by offset, at most `max` (the rest is dropped). */
        virtual int trackNotes (int n, TrackNote* out, int max) noexcept { juce::ignoreUnused (n, out, max); return 0; }
    };
   #endif

    class Rack
    {
    public:
        static constexpr int maxChunk = 512;
        static constexpr int maxTrackNotes = 128;     // the looper's own track notes per chunk (BAND)

        Rack (juce::AudioProcessorValueTreeState& apvts, RackShared& shared, gm::GmHost& gmHost);

        void prepare (double sampleRate, int maxBlock);
        void reset() noexcept;

        /** Once per host block, before events: reads the parameters, applies engine and
         *  sound changes. bpm: the host's tempo, or <= 0 to use the TEMPO parameter. */
        void beginBlock (double hostBpm, int bendRangeSemis) noexcept;

        // ---- note input (sample-accurate: call between render() calls)
        void noteOn (int key, int velocity) noexcept;      // velocity 1..127
        void noteOff (int key) noexcept;
        void setWheel (int wheel14) noexcept;              // 0..16383, BEND RANGE from beginBlock
        void setSustain (bool down) noexcept;
        /** CC 120 / 123 from a keyboard: every module releases (60 ms), held notes forgotten. */
        void allNotesOff() noexcept;
        /** Bypass, SOUND off, a module moved: everything fades out in ~6 ms, held notes forgotten. */
        void hardStop() noexcept;

        /**
         * Renders `n` samples (n <= maxChunk) into out (OVERWRITTEN). `events` are the
         * note events of this span, at offsets 0..n-1, sorted; note repeat ticks are
         * interleaved by the rack itself.
         */
        struct Event { int offset; unsigned char data[3]; int size; };
        void render (const Event* events, int numEvents, float* outL, float* outR, int n) noexcept;

        bool isSilent() const noexcept;
        RackMeters meters;
        MasterBus master;

        /** Tests and tools (read on the audio thread or when it is stopped): the note module
         *  `slot` plays for the input `key` (-1 none), and its note-repeat strikes. */
        int soundingNote (int slot, int key) const noexcept { return modules[slot].soundingNote (key); }
        long long repeatStrikes (int slot) const noexcept { return modules[slot].clock.strikes; }
        /** Sample (counted from prepare) of the last re-strikes of `slot`, most recent last. */
        static constexpr int strikeLog = 64;
        long long strikeAt (int slot, int i) const noexcept { return modules[slot].clock.times[i & (strikeLog - 1)]; }
        long long samplesRendered() const noexcept { return clock; }

        /** The module in slot `slot` (0..7; app: 8..13 are the looper tracks' instruments). */
        const Instrument& module (int slot) const noexcept { return modules[slot]; }

       #if JAMRACK_WITH_LOOPER
        /** The app's looper (null: none). Message thread, before prepare. */
        void setGuest (RackGuest* g) noexcept { guest = g; }
        int liveTarget() const noexcept { return target; }
       #endif

    private:
        void handle (const Event& e) noexcept;
        void renderInstruments (int from, int to) noexcept;
        double repeatInterval (const Instrument& m) const noexcept;
        void repeatSync() noexcept;
        void repeatTick (int s) noexcept;

        juce::AudioProcessorValueTreeState& apvts;
        RackShared& shared;
        gm::GmHost& gm;
        std::atomic<float>* pMasterVol = nullptr;
        std::atomic<float>* pDelTime = nullptr;
        std::atomic<float>* pDelFb = nullptr;
        std::atomic<float>* pTempo = nullptr;

        double sr = 48000.0;
        double bpm = 100.0;
        int bendRange = 2;
        int wheel = 8192;
        bool sustain = false;
        int count = 1;
        long long clock = 0;          // samples rendered since prepare
        int chunkPos = 0;             // position of the event being handled in the current span

        // js/main.js `held` (sources holding a note) and `rep.held` (insertion order, velocity)
        unsigned char held[128] = {};
        int heldOrder[128] = {};
        unsigned char heldVel[128] = {};
        int numHeld = 0;

        Instrument modules[numSlots];                       // the modules, then (app) the looper tracks' instruments
        int target = -1;                                    // where the live notes go: -1 the modules, k track k (app)
        float sinkL[maxChunk] = {}, sinkR[maxChunk] = {};   // GM channels no slot owns
       #if JAMRACK_WITH_LOOPER
        RackGuest* guest = nullptr;
        float trackL[numTracks][maxChunk] = {}, trackR[numTracks][maxChunk] = {};
        float discardL[maxChunk] = {}, discardR[maxChunk] = {};
       #endif
        float dryL[maxChunk] = {}, dryR[maxChunk] = {}, revL[maxChunk] = {}, revR[maxChunk] = {},
              delL[maxChunk] = {}, delR[maxChunk] = {};
    };
}
