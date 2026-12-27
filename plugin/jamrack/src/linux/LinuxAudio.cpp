#if defined (__linux__)

#include "LinuxAudio.h"

#include <jack/jack.h>     // the types only: the library is opened at run time, as JUCE does

#include <cerrno>
#include <cstdlib>
#include <dlfcn.h>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>

namespace jamrack::linuxaudio
{
    void RealtimeBooster::audioDeviceAboutToStart (juce::AudioIODevice*)
    {
        // a new start may come with a new audio thread: look at it again on its first callback
        checked.store (false, std::memory_order_release);
    }

    void RealtimeBooster::audioDeviceIOCallbackWithContext (const float* const*, int,
                                                            float* const* outputs, int numOutputs, int numSamples,
                                                            const juce::AudioIODeviceCallbackContext&)
    {
        // the device manager adds this callback's outputs to the mix: silence
        for (int ch = 0; ch < numOutputs; ++ch)
            if (outputs[ch] != nullptr)
                juce::FloatVectorOperations::clear (outputs[ch], numSamples);

        if (checked.exchange (true, std::memory_order_acq_rel))
            return;

        int pol = SCHED_OTHER;
        sched_param sp {};
        pthread_getschedparam (pthread_self(), &pol, &sp);
        if (pol == SCHED_FIFO || pol == SCHED_RR)
        {
            // JACK / PipeWire: already real-time, left as it is
            policy.store (pol);
            priority.store (sp.sched_priority);
            raisedHere.store (false);
            state.store (realtime, std::memory_order_release);
            return;
        }
        rlimit rl {};
        int allowed = 0;
        if (getrlimit (RLIMIT_RTPRIO, &rl) == 0)
            allowed = rl.rlim_cur == RLIM_INFINITY ? sched_get_priority_max (SCHED_FIFO) : (int) rl.rlim_cur;
        const int prio = juce::jmin (wantedPriority, allowed);
        if (prio < 1)
        {
            error.store (EPERM);
            policy.store (pol);
            state.store (failed, std::memory_order_release);
            return;
        }
        sp.sched_priority = prio;
        const int r = pthread_setschedparam (pthread_self(), SCHED_FIFO, &sp);
        if (r == 0)
        {
            policy.store (SCHED_FIFO);
            priority.store (prio);
            raisedHere.store (true);
            state.store (realtime, std::memory_order_release);
        }
        else
        {
            error.store (r);
            policy.store (pol);
            state.store (failed, std::memory_order_release);
        }
    }

    juce::String RealtimeBooster::describe() const
    {
        switch (state.load (std::memory_order_acquire))
        {
            case realtime:
                return juce::String ("real-time (") + (policy.load() == SCHED_RR ? "RR " : "FIFO ") + juce::String (priority.load())
                     + (raisedHere.load() ? ", raised by JamRack)" : ")");
            case failed:
                return error.load() == EPERM ? "NOT real-time (no real-time right: log out and in again after joining the 'audio' group)"
                                             : "NOT real-time (error " + juce::String (error.load()) + ")";
            default:
                return "audio not started";
        }
    }

    juce::String preferredDeviceType (juce::AudioDeviceManager& dm)
    {
        for (auto* type : dm.getAvailableDeviceTypes())
        {
            if (type->getTypeName() != "JACK")
                continue;
            type->scanForDevices();
            if (! type->getDeviceNames (false).isEmpty())
                return type->getTypeName();
        }
        return "ALSA";
    }

    std::unique_ptr<juce::MidiOutput> createVirtualMidiOut()
    {
        return juce::MidiOutput::createNewDevice (virtualMidiOutName);
    }

    void disableOwnPortAsInput (juce::AudioDeviceManager& dm, const juce::MidiOutput* own)
    {
        if (own == nullptr)
            return;
        for (const auto& info : juce::MidiInput::getAvailableDevices())
            if (info.name == own->getName() && dm.isMidiInputDeviceEnabled (info.identifier))
                dm.setMidiInputDeviceEnabled (info.identifier, false);
    }

    namespace
    {
        /** The few JACK functions needed, from the libjack JUCE loads too (PipeWire's on Ubuntu). */
        struct JackApi
        {
            decltype (&::jack_client_open) open = nullptr;
            decltype (&::jack_client_close) close = nullptr;
            decltype (&::jack_set_buffer_size) setBufferSize = nullptr;
            decltype (&::jack_get_buffer_size) getBufferSize = nullptr;

            bool ok() const noexcept { return open != nullptr && close != nullptr && setBufferSize != nullptr && getBufferSize != nullptr; }

            static const JackApi& get()
            {
                static const JackApi api = []
                {
                    JackApi a;
                    void* lib = dlopen ("libjack.so.0", RTLD_LAZY | RTLD_LOCAL);
                    if (lib == nullptr)
                        lib = dlopen ("libjack.so", RTLD_LAZY | RTLD_LOCAL);
                    if (lib != nullptr)
                    {
                        a.open = reinterpret_cast<decltype (a.open)> (dlsym (lib, "jack_client_open"));
                        a.close = reinterpret_cast<decltype (a.close)> (dlsym (lib, "jack_client_close"));
                        a.setBufferSize = reinterpret_cast<decltype (a.setBufferSize)> (dlsym (lib, "jack_set_buffer_size"));
                        a.getBufferSize = reinterpret_cast<decltype (a.getBufferSize)> (dlsym (lib, "jack_get_buffer_size"));
                    }
                    return a;
                }();
                return api;
            }
        };

        /** A JACK client for one request; null when no server answers (never starts one). */
        struct ShortClient
        {
            jack_client_t* client = nullptr;

            ShortClient()
            {
                const auto& j = JackApi::get();
                if (j.ok())
                {
                    jack_status_t status {};
                    client = j.open ("JamRack buffer", JackNoStartServer, &status);
                }
            }

            ~ShortClient()
            {
                if (client != nullptr)
                    JackApi::get().close (client);
            }
        };
    }

    int JackBuffer::current()
    {
        // PipeWire: the buffer forced on the graph (0: none), from its settings. A JACK client that
        // is not active reads its own request there (node.latency), not the graph's buffer.
        juce::ChildProcess pw;
        if (pw.start (juce::StringArray { "pw-metadata", "-n", "settings", "0", "clock.force-quantum" }))
        {
            const auto out = pw.readAllProcessOutput();
            if (out.contains ("\"settings\""))
                return out.fromFirstOccurrenceOf ("key:'clock.force-quantum' value:'", false, false).getIntValue();
        }
        // a JACK server (jackd): its buffer
        ShortClient c;
        return c.client != nullptr ? (int) JackApi::get().getBufferSize (c.client) : 0;
    }

    void JackBuffer::request (int frames)
    {
        // JamRack's own JACK client asks for it too (a PipeWire without the global buffer)
        if (frames > 0)
            setenv ("PIPEWIRE_QUANTUM", (juce::String (frames) + "/48000").toRawUTF8(), 1);
        else
            unsetenv ("PIPEWIRE_QUANTUM");

        if (frames > 0)
        {
            if (! changed)
                original = current();
            changed = setAndCheck (frames) || changed;
        }
        else if (changed)
        {
            // back to what was there: PipeWire takes 0 as "not forced"
            changed = false;
            setAndCheck (original);
        }
    }

    bool JackBuffer::setAndCheck (int frames)
    {
        // PipeWire applies the request after the short client has gone: it is read back from its
        // settings and asked again if it did not arrive (a server without them: asked once)
        for (int attempt = 0; attempt < 3; ++attempt)
        {
            {
                ShortClient c;
                if (c.client == nullptr)
                    return false;
                JackApi::get().setBufferSize (c.client, (jack_nframes_t) frames);
                juce::Thread::sleep (30);
            }
            for (int wait = 0; wait < 10; ++wait)
            {
                const int now = current();
                if (now == frames)
                    return true;
                juce::Thread::sleep (20);
            }
        }
        return true;
    }

    void JackBuffer::change (juce::AudioDeviceManager& dm, int frames)
    {
        const bool reopen = dm.getCurrentAudioDeviceType() == "JACK" && dm.getCurrentAudioDevice() != nullptr;
        if (reopen)
            dm.closeAudioDevice();
        request (frames);
        if (reopen)
            dm.restartLastAudioDevice();
    }
}

#endif
