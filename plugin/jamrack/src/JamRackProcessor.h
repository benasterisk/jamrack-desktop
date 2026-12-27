// JamRack 0.2.0 (stage A of "everything JamRack does"): a plugin that listens
// to a guitar and plays the JamRack web rack itself, with a MIDI output like a
// keyboard.
//
//   guitar audio in -> MidPluck's engines (GuitarToMidi: MONO with bend, POLY beta
//   with STYLE / ARPEGGIO) -> note events -> (a) the MIDI output, exactly what
//   MidPluck sends for the same settings, and (b) the rack (rack/Rack.h): 1 to 8
//   modules (ANALOG, GM = FluidSynth + SoundFonts, SFZ), each with its volume,
//   pan, octave, transpose, key range, envelope, filter, sends, mute, solo and
//   note repeat, then the master (reverb, delay, volume, limiter)
//   -> audio out = rack x SYNTH LEVEL (0 with SOUND off) + dry guitar x DRY (0 by default)
//   -> (0.3.0) the SAFETY LIMITER (rack/SafetyLimiter.h: on by default, CEILING -6 dBFS, 1.5 ms of
//      look-ahead reported as latency) over everything that goes out (in the app: + the looper
//      and the metronome). EVEN (0.3.0) sets every guitar note's velocity (sound and MIDI out).
// Notes from the host's MIDI input (Inst), from MIDI devices and the on-screen
// keyboard (app) are played by the rack too and forwarded to the MIDI output.
//
// One source, three builds (plugin/CMakeLists.txt, names in one place there):
//   JamRack FX    audio effect with MIDI out (VST3 + Standalone): the guitar's AUDIO track
//   JamRack Inst  instrument (VST3) with a main audio input and a MIDI input
//   JamRack app   the standalone wrapper of the FX (StandaloneApp.cpp): ASIO / WASAPI,
//                 MIDI in and out ports, the on-screen keyboard; the TEMPO parameter
//                 drives note repeat (the stage-B metronome will drive it too)
//
// Threads:
//   audio      processBlock: no allocation, no lock, no file I/O (GM: FluidSynth calls
//              on preloaded fonts; SFZ: preloaded banks; reverb: JUCE's wait-free load)
//   resources  a background thread of the processor (ResourceThread): loads the SFZ
//              banks, tells the GM host which SoundFonts the modules want, builds new
//              reverb impulses; it needs no message loop (offline renders, the probe)
//   GM builder the GmHost's own thread (creates FluidSynth synths, loads SoundFonts)
//   message    the editor and the module operations (add / remove / move / preset)
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_basics/juce_audio_basics.h>

#include "GuitarToMidi.h"
#include "JamRackParams.h"
#include "gm/GmHost.h"
#include "rack/Rack.h"
#include "rack/SafetyLimiter.h"
#include "sfz/SfzBank.h"
#if JAMRACK_WITH_LOOPER
 #include "looper/Looper.h"
#endif

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

#if JAMRACK_WITH_LOOPER && (JUCE_LINUX || JUCE_MAC)
namespace juce { class MidiOutput; }
#endif

class JamRackProcessor final : public juce::AudioProcessor,
                              #if JAMRACK_WITH_LOOPER
                               private juce::Timer,
                              #endif
                               private juce::MidiKeyboardState::Listener
{
public:
    JamRackProcessor();
    ~JamRackProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void reset() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return isInstrument; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 8.0; }   // the longest reverb (8 s)

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return "Default"; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioProcessorParameter* getBypassParameter() const override { return bypassParam; }

    /** "JamRack FX 0.2.0 (abc1234)" ("+" = uncommitted changes), shown by the editor. */
    static juce::String buildLabel();

    static constexpr bool isInstrument = JucePlugin_IsSynth != 0;
    static constexpr int maxModules = jamrack::rack::maxModules;
    /** The rack's modules, then (the app) the looper tracks' instruments: slot = maxModules + track. */
    static constexpr int numSlots = jamrack::rack::numSlots;

    juce::AudioProcessorValueTreeState apvts;
    jamrack::GuitarToMidi guitar;          // MidPluck's stage (its meters feed the editor)

    //==============================================================================
    // The rack, message-thread API (the editor, the app, the tools)

    int getModuleCount() const noexcept { return shared.count.load(); }
    /** Adds a module of `engine` (rack::Engine) at the end, as the web's addInstance; false when 8. */
    bool addModule (int engine);
    /** Removes module `slot` (the next ones move up); the last module cannot be removed. */
    bool removeModule (int slot);
    /** Swaps module `slot` with its neighbour (delta -1 = up, +1 = down). */
    bool moveModule (int slot, int delta);
    /** The analog preset AND its envelope / filter on the module's knobs (js applyPreset). */
    void selectPreset (int slot, int presetIndex);
    /** A SoundFont file for a GM module (GM FONT = File); an .sfz file for an SFZ module. */
    void setGmFile (int slot, const juce::File& sf2);
    void setSfzFile (int slot, const juce::File& sfz);
    juce::String getGmFile (int slot) const;
    juce::String getSfzFile (int slot) const;

    /** Where GeneralUser-GS.sf2 and MuseScore_General.sf2 are looked for (a setting shared
     *  by the plugins and the app on this computer). */
    juce::File getSoundFontFolder() const;
    void setSoundFontFolder (const juce::File& folder, bool persist = true);
    static juce::File defaultSoundFontFolder();
    /** One of the named SoundFonts in `folder`, or the one shipped with this build when `folder` lacks it. */
    static juce::File soundFontIn (const juce::File& folder, int font);

    /** The tempo note repeat uses when the host gives none (the app): the TEMPO parameter. */
    void setInternalTempo (double bpm);

    /** The POLY bank's guitar profile (29 October 2026, the calibration assistant,
     *  GuitarProfiles.h): the id of a saved profile, or empty for the generic bank. Kept in the
     *  state (child GUITAR); a profile whose file is gone falls back to the generic bank. */
    void setGuitarProfile (const juce::String& id);
    juce::String getGuitarProfileId() const;
    juce::String getGuitarProfileName() const;      // "" for the generic bank
    int getGuitarProfileMeasured() const;           // strings measured, 0..6

    /** What a module card shows under its sound: "ready", "loading", "SoundFont missing"... */
    struct ModuleStatus { juce::String text, detail; bool warning = false; bool busy = false; };
    ModuleStatus getModuleStatus (int slot) const;

    /** Blocks until the SFZ banks and SoundFonts the modules want are loaded (tools, offline). */
    bool waitForResources (int timeoutMs);

    juce::RangedAudioParameter& slotParam (int slot, int p) const;

    /** The app's on-screen keyboard (StandaloneApp.cpp); its notes reach processBlock lock-free. */
    juce::MidiKeyboardState keyboardState;
    /** A controller from the app's computer keyboard (Space = sustain, CC 64), by the same queue
     *  (message thread only, as keyboardState's notes). */
    void sendKeyboardController (int controller, int value);

    jamrack::gm::GmHost& getGmHost() noexcept { return gmHost; }
    const jamrack::rack::RackMeters& getRackMeters() const noexcept { return rack.meters; }
    /** Tests and tools: the rack itself (read it on the audio thread or between blocks). */
    const jamrack::rack::Rack& getRack() const noexcept { return rack; }

    /** Synth readouts, written by the audio thread, read by the editor at 30 Hz. */
    struct SynthMeters
    {
        std::atomic<int> voices { 0 };
        std::atomic<float> peakDb { -200.0f };     // rack output, last block
        std::atomic<int> notesIn { 0 };             // note-ons received from the host / MIDI devices / keyboard
        std::atomic<int> midiInOverflow { 0 };      // incoming events beyond the fixed queue (should stay 0)
    };
    SynthMeters synthMeters;

    /** The safety limiter's gain reduction over the last block, dB (>= 0), for the window. */
    float getLimiterReductionDb() const noexcept { return limiter.blockMaxReductionDb.load (std::memory_order_relaxed); }
    /** The latency the safety limiter adds (frames; reported to the host). */
    int getLimiterLatency() const noexcept { return limiter.latencySamples(); }
    /** Tests and tools: the limiter's statistics (read between blocks). */
    const jamrack::rack::SafetyLimiter& getLimiter() const noexcept { return limiter; }

    /** The guitar's notes sounding now (after octave / transpose, as sent): bit k of word k / 64
     *  = MIDI note k. Written by the audio thread each block, read by the window at 30 Hz. */
    std::atomic<juce::uint64> guitarNotes[2] { { 0 }, { 0 } };

    std::atomic<int> editorWidth { 0 }, editorHeight { 0 };   // the plugin editor's last size (kept in the state)

   #if JAMRACK_WITH_LOOPER
    //==============================================================================
    // The app only (stage B): the looper, its track instruments (slots maxModules..), the
    // metronome, MIDI LEARN, the WAV recorder (looper/Looper.h)
    jamrack::looper::Looper& getLooper() noexcept { return *looper; }
    /** The audio device's latencies (the app's device manager): the looper's compensation.
     *  0.4.0: the processor's own latency (the safety limiter's look-ahead) is added to the
     *  output's: the player hears the click and the loops that much later too. */
    void setDeviceLatency (int inputFrames, int outputFrames) noexcept
    {
        looper->setDeviceLatency (inputFrames, outputFrames + getLatencySamples());
    }
    /** The message-thread work of the looper (the processor's timer calls it; tools call it). */
    void looperIdle() { looper->idle(); }
    static constexpr bool hasLooper = true;
   #if JUCE_LINUX || JUCE_MAC
    /** Linux (linux/LinuxAudio.h) and macOS (CoreMIDI): the virtual MIDI port "JamRack MIDI Out". Each block's MIDI
     *  output is sent there too, from the audio thread, as JUCE's player sends it to the port
     *  chosen in the settings. Set it while the device runs; clear it only once it has stopped. */
    std::atomic<juce::MidiOutput*> extraMidiOutput { nullptr };
   #endif
   #else
    static constexpr bool hasLooper = false;
   #endif

private:
    static BusesProperties makeBuses();
    void handleNoteOn (juce::MidiKeyboardState*, int channel, int note, float velocity) override;
    void handleNoteOff (juce::MidiKeyboardState*, int channel, int note, float velocity) override;

    void forwardRelease (juce::MidiBuffer& midi, int at) noexcept;
    void applyEvenAndWatch (juce::MidiBuffer& midi) noexcept;
    void finishOutput (juce::AudioBuffer<float>& buffer, int n) noexcept;
    void renderRack (juce::AudioBuffer<float>& buffer, const juce::MidiBuffer& events, int n,
                     bool withEvents, bool addToBuffer, bool soundOn) noexcept;
    void copySlot (int from, int to);
    void resetSlot (int slot, int engine);
    void bumpEpoch (int slot) noexcept { shared.epoch[slot].fetch_add (1, std::memory_order_acq_rel); }
    void setParamValue (juce::RangedAudioParameter& p, float plainValue);
    void wakeResources() { resourceWake.signal(); }

    class ResourceThread;
    friend class ResourceThread;
    void updateResources();

    juce::AudioParameterBool* bypassParam = nullptr;
    std::atomic<float>* pBypass = nullptr;
    std::atomic<float>* pRange = nullptr;
    std::atomic<float>* pSound = nullptr;
    std::atomic<float>* pLevel = nullptr;
    std::atomic<float>* pDry = nullptr;
    std::atomic<float>* pMidiOut = nullptr;
    std::atomic<float>* pRevDecay = nullptr;
    std::atomic<float>* pEven = nullptr;
    std::atomic<float>* pEvenVel = nullptr;
    std::atomic<float>* pLimiter = nullptr;
    std::atomic<float>* pCeiling = nullptr;

    jamrack::rack::SafetyLimiter limiter;
    std::atomic<bool> limiterResetPending { false };
    /** The guitar's held notes (audio thread). */
    struct NoteBits
    {
        juce::uint64 w[2] = {};
        void set (int note, bool on) noexcept
        {
            const juce::uint64 bit = (juce::uint64) 1 << (note & 63);
            if (on) w[(note >> 6) & 1] |= bit;
            else    w[(note >> 6) & 1] &= ~bit;
        }
        void reset() noexcept { w[0] = w[1] = 0; }
        juce::uint64 word (int i) const noexcept { return w[i & 1]; }
    };
    NoteBits guitarHeld;

    jamrack::gm::GmHost gmHost;
    jamrack::rack::RackShared shared;
    jamrack::rack::Rack rack;

    // message-thread side of the rack (paths, folder), shared with the resource thread
    mutable std::mutex pathsLock;
    juce::String gmFiles[numSlots], sfzFiles[numSlots];
    juce::String guitarProfileId, guitarProfileName;   // under pathsLock (set on the message thread)
    int guitarProfileMeasured = 0;
    juce::String soundFontFolder;
    std::vector<std::shared_ptr<const jamrack::sfz::Bank>> keepAlive;   // never freed while the plugin lives
    std::string sfzWantedKey[numSlots];
    std::string sfzError[numSlots];
    std::atomic<bool> sfzLoading[numSlots];
    juce::WaitableEvent resourceWake;
    std::atomic<int> resourceSerial { 0 }, resourceDone { -1 };
    std::unique_ptr<ResourceThread> resources;
    std::mutex masterLock;                 // rack.master.prepare (prepareToPlay) vs requestReverb (resource thread)
    double requestedReverb = -1.0;
    juce::uint32 reverbChangedAt = 0;

    std::atomic<bool> rackStopPending { false };
    juce::SmoothedValue<float> dryGain;
    bool wasBypassed = false;
    bool soundWasOn = true;
    bool midiOutWasOn = true;
    bool takesMidiIn = false;
    int nIn = 0, nOut = 0;
    double currentRate = 48000.0;
    int chunkSize = jamrack::rack::Rack::maxChunk;

    // the host's MIDI of this block (Inst / app), kept aside before the buffer carries the output
    struct RawEvent
    {
        int pos = 0;
        int size = 0;
        juce::uint8 data[3] = {};
    };
    static constexpr int maxIncoming = 1024;
    RawEvent incoming[maxIncoming];
    int incomingCount = 0;
    midpluck::Sounding forwarded;          // keyboard notes held in the host through our MIDI out

    // the on-screen keyboard's notes (message thread -> audio thread)
    static constexpr int keyboardCapacity = 256;
    juce::AbstractFifo keyboardFifo { keyboardCapacity };
    RawEvent keyboardEvents[keyboardCapacity];

    // the events of the block, for the rack
    static constexpr int maxRackEvents = 2048;
    jamrack::rack::Rack::Event rackEvents[maxRackEvents];
    int rackEventPos[maxRackEvents] = {};

    static constexpr int chunk = jamrack::rack::Rack::maxChunk;
    float dryL[chunk] = {}, dryR[chunk] = {}, synL[chunk] = {}, synR[chunk] = {};
    float blockPeak = 0.0f;

   #if JAMRACK_WITH_LOOPER
    std::vector<float> recL, recR;          // the output without the click (WAV recorder), one block
    bool recFilled = false;
    void timerCallback() override { looper->idle(); }
    bool slotIsTrackInstrument (int slot) const;
    void addLooperOutput (juce::AudioBuffer<float>& buffer, int from, int len) noexcept;
    std::unique_ptr<jamrack::looper::Looper> looper;
   #endif

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (JamRackProcessor)
};
