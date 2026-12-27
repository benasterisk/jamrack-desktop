// JamRack app (Linux only): what the app adds to JUCE's audio and MIDI devices on Linux
// (docs/linux-handoff.md, plugin/jamrack/README-linux.md), used by StandaloneApp.cpp:
//   - RealtimeBooster: JUCE's ALSA thread is a normal thread (JUCE 8.0.15 starts it with
//     Thread::Priority::high = SCHED_OTHER); this extra device callback moves the thread that
//     runs the audio callbacks to SCHED_FIFO the first time it runs after each device start
//     (one system call, never again). JACK's thread (PipeWire's) is already real-time: it is
//     left as it is. Its outputs are silence (the device manager adds them to the mix);
//   - the virtual MIDI port "JamRack MIDI Out" (ALSA sequencer, visible to every other program
//     and in PipeWire's graph), created at launch and fed with the same MIDI as the MIDI output
//     chosen in the settings (JamRackProcessor::extraMidiOutput); never offered as an input of
//     JamRack itself (a loop);
//   - the first launch opens JACK (PipeWire-JACK on Ubuntu Studio) when it is there, else ALSA.
#pragma once

#include <juce_audio_devices/juce_audio_devices.h>

#include <atomic>
#include <memory>

namespace jamrack::linuxaudio
{
    /** The name of the virtual MIDI port JamRack creates. */
    inline constexpr const char* virtualMidiOutName = "JamRack MIDI Out";

    class RealtimeBooster final : public juce::AudioIODeviceCallback
    {
    public:
        /** SCHED_FIFO priority asked for (kept under the user's RLIMIT_RTPRIO, and under
         *  PipeWire's own audio thread, 88). */
        static constexpr int wantedPriority = 80;

        void audioDeviceAboutToStart (juce::AudioIODevice*) override;
        void audioDeviceIOCallbackWithContext (const float* const* inputs, int numInputs,
                                               float* const* outputs, int numOutputs, int numSamples,
                                               const juce::AudioIODeviceCallbackContext&) override;
        void audioDeviceStopped() override {}

        /** "real-time (FIFO 80)", "not real-time (...)": what the audio thread got. */
        juce::String describe() const;
        /** True once the audio thread runs with SCHED_FIFO or SCHED_RR. */
        bool isRealtime() const noexcept { return state.load (std::memory_order_acquire) == realtime; }

    private:
        enum : int { unknown = 0, realtime = 1, failed = 2 };
        std::atomic<bool> checked { false };
        std::atomic<int> state { unknown }, policy { -1 }, priority { 0 }, error { 0 };
        std::atomic<bool> raisedHere { false };
    };

    /** The device type for a first launch: "JACK" when JACK answers (PipeWire), else ALSA's. */
    juce::String preferredDeviceType (juce::AudioDeviceManager&);

    /** The virtual MIDI output port; null if the ALSA sequencer is not available. */
    std::unique_ptr<juce::MidiOutput> createVirtualMidiOut();

    /** Disables JamRack's own virtual port where the settings list it among the MIDI inputs. */
    void disableOwnPortAsInput (juce::AudioDeviceManager&, const juce::MidiOutput* own);

    /** JACK's buffer: the server's (PipeWire's), JUCE cannot choose it. JamRack asks for it the
     *  way qjackctl and jack_bufsize do (jack_set_buffer_size through a short-lived client; with
     *  Ubuntu Studio's jack.global-buffer-size = true the whole PipeWire graph follows, as when
     *  the buffer is chosen in Ubuntu Studio Audio Configuration), and also for its own JACK
     *  client (PIPEWIRE_QUANTUM=<frames>/48000, for a PipeWire set up without the global
     *  buffer). The buffer found before is given back when the app quits. Setting "jackQuantum"
     *  of the app; 0 = leave the buffer as it is. */
    inline constexpr int jackQuantumChoices[] = { 32, 64, 128, 256, 512, 1024 };
    /** A first launch asks for this buffer (README-linux.md, "Mesures": the smallest without a
     *  dropout in 10 minutes on the test laptop, its processor held at 1.4 GHz). */
    inline constexpr int defaultJackQuantum = 256;

    class JackBuffer
    {
    public:
        /** Asks for `frames` (0: gives back the buffer found before JamRack changed it). Call it
         *  while no JACK device of JamRack is open, so that the device opens with that buffer. */
        void request (int frames);
        /** Closes the device if it is JACK, requests, opens it again. */
        void change (juce::AudioDeviceManager&, int frames);
        /** The buffer found before JamRack changed it (the app quits). */
        void restore() { request (0); }
        /** The buffer forced now: PipeWire's clock.force-quantum (0: not forced), else the JACK
         *  server's buffer (0: no server). */
        static int current();

    private:
        bool setAndCheck (int frames);
        int original = 0;
        bool changed = false;
    };
}
