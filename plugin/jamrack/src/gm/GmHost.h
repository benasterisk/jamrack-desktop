// JamRack: the General MIDI engine (rack modules on engine GM), FluidSynth 2.5
// driven from the audio thread, the SoundFonts loaded on a background thread.
//
// One FluidSynth synth per plugin instance, shared by its GM modules: module k
// plays on MIDI channel k (drum kits: that channel set to the drum type, bank
// 128), and synth.audio-groups = 8 gives each module its own stereo output
// (channel k -> audio group k), so that every module keeps its own filter,
// volume, pan, mute and sends (rack/ModuleChain.h). The SoundFonts' sample data
// is shared: one synth holds every SoundFont in use, and FluidSynth's sample
// cache shares the samples of a file between the synths of the process (two
// plugin instances, or the old and the new synth during a swap).
//
// The SoundFont set changes (a module picks MuseScore General, a file, the
// host's sample rate changes): the builder thread creates a NEW synth with the
// fonts needed (FluidSynth's file I/O and allocations happen there), then hands
// it to the audio thread through an atomic pointer. The audio thread adopts it
// at the next block; the previous synth keeps rendering its sounding notes (it
// still receives note-offs, sustain and bend) until it is silent, then goes
// back to the builder thread through a lock-free FIFO and is deleted there.
// Program changes within the loaded fonts, ADSR offsets, bend and notes are
// plain FluidSynth calls on the audio thread (no allocation: checked with the
// counting hook of fluid_alloc_hook.c, see jamrack_check rt).
//
// Module ADSR on GM: offsets of the SoundFont's own volume envelope
// (fluid_synth_set_gen adds them to every voice of the channel): at the
// defaults (A 2 ms, D 80 ms, S 100 %, R 350 ms) the instrument plays exactly as
// its author made it; A / D / R scale its times (x2 = +1200 timecents), S
// attenuates its sustain level.
//
// FluidSynth's reverb and chorus are off (the rack's master reverb and delay
// take the sends); interpolation is FluidSynth's default (4th order); 256 voices.
// Limits: FluidSynth renders at 96 kHz at most (above that GM modules are
// silent and say so); note-ons take effect at FluidSynth's 64-sample block
// boundaries (up to 1.3 ms at 48 kHz).
#pragma once

#include <juce_core/juce_core.h>

#include <atomic>
#include <mutex>

namespace jamrack::gm
{
    // The app (JAMRACK_WITH_LOOPER, stage B) adds the six looper tracks' instruments on
    // channels 8..13: 16 channels and audio groups. The VST3 plugins keep 0.2.0's 8.
   #if JAMRACK_WITH_LOOPER
    constexpr int maxSlots = 16;
   #else
    constexpr int maxSlots = 8;
   #endif

    //==============================================================================
    // The GM SOUND choices: the 128 General MIDI programs, then the GS drum kits.

    int numSounds() noexcept;
    const char* soundName (int index) noexcept;          // "Grand piano", ..., "Drums: Standard"
    bool isDrumKit (int index) noexcept;
    int programOf (int index) noexcept;                  // 0..127 (kits: the GS kit program)
    int firstKitIndex() noexcept;                        // 128

    /** The SoundFonts JamRack knows by name (the GM FONT choices), then a file. */
    enum FontChoice : int { fontGeneralUser = 0, fontMuseScore = 1, fontFile = 2 };
    const char* fontFileName (int choice) noexcept;      // "GeneralUser-GS.sf2", "MuseScore_General.sf2", ""
    const char* fontDisplayName (int choice) noexcept;   // "GeneralUser GS", "MuseScore General", "File"

    //==============================================================================
    class GmHost final : private juce::Thread
    {
    public:
        enum class Status : int { none, loading, ready, missing, failed, rateTooHigh };

        GmHost();
        ~GmHost() override;

        // ---- message thread (or prepareToPlay)

        /** Host rate; a rebuild is requested when it changes. */
        void prepare (double sampleRate);

        /**
         * The fonts the modules want: path per slot (empty = not a GM module). The
         * default font (`defaultPath`, GeneralUser GS) is always loaded when it exists,
         * so that switching a module to GM needs no load.
         */
        void setWanted (const juce::String (&slotPaths)[maxSlots], const juce::String& defaultPath);

        /** Blocks until the latest request is built and adopted-ready (tests, offline renders). */
        bool waitUntilReady (int timeoutMs);

        Status slotStatus (int slot) const noexcept { return (Status) status[slot].load (std::memory_order_relaxed); }
        /** Bytes of SoundFont files loaded in the newest synth (their sample data in memory). */
        juce::int64 loadedFontBytes() const noexcept { return fontBytes.load (std::memory_order_relaxed); }
        int loadedFontCount() const noexcept { return fontCount.load (std::memory_order_relaxed); }

        // ---- audio thread

        /** Adopts a new synth, retires a silent old one. Call once per block. */
        void beginBlock() noexcept;
        bool usable() const noexcept { return playable (current); }

        void noteOn (int slot, int note, int velocity) noexcept;
        void noteOff (int slot, int note) noexcept;
        void setSustain (int slot, bool down) noexcept;
        void setBend (int slot, int wheel14, int rangeSemis) noexcept;
        /** fast: the slot's output fades in 6 ms, then its voices are cut; else their releases run. */
        void allNotesOff (int slot, bool fast) noexcept;
        /** GM SOUND index and the module's ADSR (applied when they change). */
        void setSound (int slot, int soundIndex) noexcept;
        void setEnvelope (int slot, double a, double d, double s, double r) noexcept;

        /**
         * Renders n samples (n <= maxBlock) of every slot, ADDED into left[slot] /
         * right[slot] (8 stereo pairs).
         */
        static constexpr int maxBlock = 512;
        void render (float* const* left, float* const* right, int n) noexcept;

        int activeVoices() const noexcept;
        bool slotSilent (int slot) const noexcept;

    private:
        struct Synth;
        struct Applied
        {
            int sound = -1, sfont = -2, range = -1, wheel = -1, sustain = -1;
            double a = -1, d = -1, s = -1, r = -1;
        };

        void run() override;
        /** A synth built at the host's current rate (one at an older rate stays silent until replaced). */
        bool playable (const Synth* s) const noexcept;
        Synth* build (double rate, const juce::StringArray& paths);
        static void destroy (Synth*);
        void applySlot (Synth& s, int slot) noexcept;

        // the host's rate (prepare), read by the audio thread
        std::atomic<double> hostRate { 0.0 };

        // requests (message thread -> builder), under requestLock
        std::mutex requestLock;
        double wantedRate = 0.0;
        juce::String wantedPaths[maxSlots];
        juce::String wantedDefault;
        int requestSerial = 0, builtSerial = -1;
        juce::WaitableEvent wake, builtEvent;

        // builder state
        Synth* latest = nullptr;          // newest synth built (current or pending), builder thread only
        juce::uint32 extraSince = 0;      // since when `latest` holds fonts nobody wants (ms)

        // hand-over
        std::atomic<Synth*> pending { nullptr };
        static constexpr int retireCapacity = 8;
        juce::AbstractFifo retireFifo { retireCapacity };
        Synth* retireSlots[retireCapacity] = {};

        // audio thread
        Synth* current = nullptr;
        Synth* draining = nullptr;
        Applied applied[maxSlots];
        int wantSound[maxSlots] = {};
        double wantA[maxSlots] = {}, wantD[maxSlots] = {}, wantS[maxSlots] = {}, wantR[maxSlots] = {};
        int wantWheel[maxSlots] = {}, wantRange[maxSlots] = {};
        bool wantSustain[maxSlots] = {};
        float fade[maxSlots] = {};        // 1 = playing; ramps to 0 after a fast stop
        bool fading[maxSlots] = {};
        float fadeStep = 0.0f;
        double rate = 48000.0;
        float scratch[2 * maxSlots][maxBlock] = {};

        std::atomic<int> status[maxSlots];
        std::atomic<juce::int64> fontBytes { 0 };
        std::atomic<int> fontCount { 0 };

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GmHost)
    };
}
