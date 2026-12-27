// JamRack: the standalone application (the JamRack FX processor in JUCE's
// StandalonePluginHolder), compiled with JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP=1
// in place of JUCE's default StandaloneFilterApp / StandaloneFilterWindow.
//
// 0.2.0: MIDI inputs (keyboards, controllers) are offered in the settings and play the
// rack (and go to the MIDI output, as with JamRack Inst); an on-screen keyboard under the
// rack; the TEMPO of the OUTPUT panel drives note repeat.
// 0.3.0 (stage B, target jamrack_app, JAMRACK_WITH_LOOPER=1): the LOOPER tab of the
// editor (src/looper, src/ui/LooperPanel); the device's input / output latency given to
// the looper.
// 0.3.1: the computer keyboard plays like the web JamRack (ui/PcKeyboard); the app's keys:
// digit row 1..6 = arm a looper track, Enter = REC / PLAY, Ctrl + Z = UNDO, Backspace =
// CLEAR (asks first).
// 0.3.2: a real Windows window: the native title bar and frame with minimise, maximise /
// restore and close; resizable from every edge and corner (AppContent::minWidth x
// minHeight at least); double-click on the title bar, Win + arrows (snap) and the taskbar
// (with the app's icon) are Windows' own. At launch the window fits the user area (taskbar
// excluded) of its display, title bar included, whatever the resolution and the scaling
// (ui/Layout: placeWindow); its size, position and maximised state are kept in the
// settings, and a saved position that is no longer on a display comes back onto one.
// Closing asks only when something would be lost: a WAV recording running, or loops (they
// are not saved with the app). The content (ui/AppContent) follows the window: the bar,
// the editor (its views arranged and scaled to the space), the PC KEYS line and the
// on-screen keyboard, always at the bottom.
//
// What the default app does and why it is replaced (JUCE 8.0.15,
// juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h):
//   - it MUTES the audio input by default ("Audio input is muted to avoid feedback
//     loop", setting shouldMuteInput = true) for any processor with inputs and
//     outputs: the guitar would never reach the engines. Here the setting is
//     seeded to false on the first run (DRY defaults to 0, so the guitar is not
//     sent back to the speakers: no feedback); the switch stays in the settings;
//   - its settings dialog lists input channels as stereo PAIRS: a guitar on
//     input 2 alone could not be chosen. Here channels are listed one by one
//     (the first channel enabled is the one the engines read);
//   - its dialog does offer the MIDI output selector when the processor produces
//     MIDI (kept here), and AudioProcessorPlayer sends the processor's MIDI to
//     the device manager's default MIDI output (any port: USB synth, USB-MIDI
//     interface, virtual port such as loopMIDI).
// Linux (linux/LinuxAudio.h, plugin/jamrack/README-linux.md): JACK (PipeWire's) on the first
// launch, else ALSA; the JACK buffer asked of PipeWire (setting jackQuantum); the audio thread
// made real-time when the device's own is not (ALSA); the virtual MIDI port "JamRack MIDI Out"
// fed with every note; the status bar adds the audio thread's scheduling and the xrun count.
// The window is an X11 window (XWayland under Wayland), decorated by the desktop.
// Settings persist in a PropertiesFile: %APPDATA%\OpenMindLab\JamRack.settings
// on Windows, ~/.config/OpenMindLab/JamRack.settings on Linux (device type,
// device, channels, rate, buffer, MIDI output, input mute, plugin state, window
// position, size and maximised state, the computer keyboard's layout, octave and
// velocity). Device types: ASIO (JUCE_ASIO=1, the SDK headers bundled with JUCE),
// Windows Audio (WASAPI shared), Windows Audio (Exclusive Mode), Windows Audio (Low
// Latency Mode), DirectSound; on Linux JUCE offers ALSA and JACK the same way.
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include <memory>
#include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>

#include "JamRackProcessor.h"
#include "ui/AppContent.h"
#include "ui/Layout.h"
#if JUCE_LINUX
 #include "linux/LinuxAudio.h"
 #include <csignal>
#endif

#if JucePlugin_Build_Standalone && JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP

#ifndef JAMRACK_APP_NAME
 #define JAMRACK_APP_NAME "JamRack"
#endif

namespace jamrack
{
   #if JUCE_LINUX
    /** SIGTERM (kill, a system shutdown): the app quits as from its close button, its state saved
     *  and the JACK buffer given back (JUCE itself handles only SIGINT, Ctrl + C). */
    namespace
    {
        volatile std::sig_atomic_t terminateRequested = 0;
        void onTerminate (int) { terminateRequested = 1; }
    }
    namespace vport = linuxaudio;
   #elif JUCE_MAC
    /** macOS: the virtual MIDI port "JamRack MIDI Out" (a CoreMIDI source every other program
     *  sees), created at launch and fed with the same MIDI as the MIDI output chosen in the
     *  settings (JamRackProcessor::extraMidiOutput); never an input of JamRack itself (a loop). */
    namespace macmidi
    {
        inline constexpr const char* virtualMidiOutName = "JamRack MIDI Out";

        inline std::unique_ptr<juce::MidiOutput> createVirtualMidiOut()
        {
            return juce::MidiOutput::createNewDevice (virtualMidiOutName);
        }

        inline void disableOwnPortAsInput (juce::AudioDeviceManager& dm, const juce::MidiOutput* own)
        {
            if (own == nullptr)
                return;
            for (const auto& info : juce::MidiInput::getAvailableDevices())
                if (info.name == own->getName() && dm.isMidiInputDeviceEnabled (info.identifier))
                    dm.setMidiInputDeviceEnabled (info.identifier, false);
        }
    }
    namespace vport = macmidi;
   #endif

    /** The audio / MIDI settings: device type and device, input channels one by one,
     *  output channels, sample rate, buffer size, the ASIO control panel, the MIDI
     *  output port, and the input mute switch. */
    class SettingsPanel final : public juce::Component
    {
    public:
        SettingsPanel (juce::StandalonePluginHolder& h)
            : holder (h),
              selector (h.deviceManager,
                        0, 2,          // input channels: the first enabled one feeds the engines
                        1, 2,          // output channels
                        true,          // MIDI inputs: keyboards and controllers play the rack
                        true,          // MIDI output port
                        false,         // channels one by one, not stereo pairs
                        false),
              muteButton ("Mute the audio input (only if the speakers feed back into the guitar input)")
        {
            muteButton.setClickingTogglesState (true);
            muteButton.getToggleStateValue().referTo (holder.getMuteInputValue());
           #if JUCE_LINUX
            hint.setText ("Guitar: enable its input channel (only that one if the guitar is on input 2). "
                          "Lowest latency: JACK (PipeWire), with the smallest JACK buffer below that does not crackle; "
                          "ALSA works too (a hw: device only while no other program uses the card). MIDI inputs: "
                          "keyboards that play the rack. MIDI output: the port that receives the notes; JamRack's own "
                          "port \"JamRack MIDI Out\" always receives them too (connect it in qpwgraph or in the other program).",
                          juce::dontSendNotification);
            quantumLabel.setText ("JACK buffer (PipeWire):", juce::dontSendNotification);
            quantumBox.addItem ("PipeWire's choice", 1);
            for (const int q : linuxaudio::jackQuantumChoices)
                quantumBox.addItem (juce::String (q) + " samples (" + juce::String (1000.0 * q / 48000.0, 2) + " ms at 48 kHz)", q + 1);
            const int saved = holder.settings.get() != nullptr ? holder.settings->getIntValue ("jackQuantum", 0) : 0;
            quantumBox.setSelectedId (saved + 1, juce::dontSendNotification);
            quantumBox.onChange = [this]
            {
                const int q = juce::jmax (0, quantumBox.getSelectedId() - 1);
                if (holder.settings.get() != nullptr)
                    holder.settings->setValue ("jackQuantum", q);
                if (onJackBuffer)
                    onJackBuffer (q);
            };
            addAndMakeVisible (quantumLabel);
            addAndMakeVisible (quantumBox);
           #elif JUCE_MAC
            hint.setText ("Guitar: enable its input channel (only that one if the guitar is on input 2). "
                          "Lowest latency: the same audio interface for input and output, with the smallest buffer "
                          "that does not crackle (64 or 128). MIDI inputs: keyboards that play the rack. MIDI output: "
                          "the port that receives the notes; JamRack's own port \"JamRack MIDI Out\" always receives "
                          "them too (choose it as a MIDI input in the other program).",
                          juce::dontSendNotification);
           #else
            hint.setText ("Guitar: enable its input channel (only that one if the guitar is on input 2). "
                         #if JUCE_ASIO
                          "Lowest latency: ASIO, or Windows Audio (Exclusive Mode), with the smallest buffer "
                         #else
                          "Lowest latency: Windows Audio (Exclusive Mode), with the smallest buffer "
                         #endif
                          "that does not crackle. MIDI inputs: keyboards that play the rack. MIDI output: the port "
                          "that receives the notes (a USB synth, a USB-MIDI interface, or a virtual port such as loopMIDI).",
                          juce::dontSendNotification);
           #endif
            hint.setJustificationType (juce::Justification::topLeft);
            hint.setMinimumHorizontalScale (1.0f);
            addAndMakeVisible (hint);
            addAndMakeVisible (selector);
            addAndMakeVisible (muteButton);
           #if JUCE_LINUX
            setSize (560, 760);
           #else
            setSize (560, 700);
           #endif
        }

        void resized() override
        {
            auto r = getLocalBounds().reduced (10);
           #if JUCE_LINUX
            hint.setBounds (r.removeFromTop (84));
            auto q = r.removeFromTop (28);
            quantumLabel.setBounds (q.removeFromLeft (180));
            quantumBox.setBounds (q);
            r.removeFromTop (6);
           #else
            hint.setBounds (r.removeFromTop (64));
           #endif
            muteButton.setBounds (r.removeFromBottom (28));
            selector.setBounds (r);
        }

        void paint (juce::Graphics& g) override
        {
            g.fillAll (getLookAndFeel().findColour (juce::ResizableWindow::backgroundColourId));
        }

    private:
        juce::StandalonePluginHolder& holder;
        juce::Label hint;
        juce::AudioDeviceSelectorComponent selector;
        juce::ToggleButton muteButton;
       #if JUCE_LINUX
        juce::Label quantumLabel;
        juce::ComboBox quantumBox;

    public:
        std::function<void (int frames)> onJackBuffer;     // the window's JackBuffer
       #endif
    };

    /** The window: native title bar and frame, resizable, placed on the screen. */
    class StandaloneWindow final : public juce::DocumentWindow,
                                   private juce::ChangeListener,
                                   private juce::Timer
    {
    public:
        StandaloneWindow (const juce::String& title, juce::PropertySet* settings)
            : DocumentWindow (title, juce::Colour (0xff0d0b09), DocumentWindow::allButtons)
        {
           #if JUCE_LINUX
            // JACK's buffer is asked for before the device opens (it then opens with it)
            const bool firstRun = settings == nullptr || ! settings->containsKey ("audioSetup");
            juce::String savedType;
            if (settings != nullptr)
            {
                if (auto xml = settings->getXmlValue ("audioSetup"))
                    savedType = xml->getStringAttribute ("deviceType");
                if (! settings->containsKey ("jackQuantum"))
                    settings->setValue ("jackQuantum", linuxaudio::defaultJackQuantum);
            }
            const int quantum = settings != nullptr ? settings->getIntValue ("jackQuantum", 0) : 0;
            if (quantum > 0 && (firstRun || savedType == "JACK"))
                jackBuffer.request (quantum);
           #endif
            holder = std::make_unique<juce::StandalonePluginHolder> (settings, false);
           #if JUCE_LINUX
            // first launch: JACK (PipeWire-JACK) when it answers, else ALSA (JUCE's default)
            if (firstRun)
            {
                const auto type = linuxaudio::preferredDeviceType (holder->deviceManager);
                if (type != holder->deviceManager.getCurrentAudioDeviceType())
                    holder->deviceManager.setCurrentAudioDeviceType (type, true);
            }
            holder->deviceManager.addAudioCallback (&realtimeBooster);
            virtualMidiOut = linuxaudio::createVirtualMidiOut();
            if (auto* jr = processor())
                jr->extraMidiOutput.store (virtualMidiOut.get(), std::memory_order_release);
            linuxaudio::disableOwnPortAsInput (holder->deviceManager, virtualMidiOut.get());
           #elif JUCE_MAC
            virtualMidiOut = macmidi::createVirtualMidiOut();
            if (auto* jr = processor())
                jr->extraMidiOutput.store (virtualMidiOut.get(), std::memory_order_release);
            macmidi::disableOwnPortAsInput (holder->deviceManager, virtualMidiOut.get());
           #endif
            holder->deviceManager.addChangeListener (this);
            setUsingNativeTitleBar (true);     // Windows' own title bar, buttons and borders
            setResizable (true, false);        // from every edge and corner (native borders)
            if (auto* jr = processor())
            {
                content = new ui::AppContent (*jr, holder->settings.get(), [this] { showSettings(); });
                setContentOwned (content, false);   // the content follows the window
                // (0.7.0) the project's name in the title bar, with a star while its loops are not saved
                baseTitle = getName();
                content->onProjectChanged = [this]
                {
                    if (content != nullptr)
                        setName (baseTitle + "  -  " + content->projectTitle());
                };
                content->onProjectChanged();
            }
            placeOnScreen();
            updateInfo();
            startTimer (500);
        }

        ~StandaloneWindow() override
        {
            stopTimer();
            holder->deviceManager.removeChangeListener (this);
            saveWindowPlacement();
            holder->stopPlaying();
           #if JUCE_LINUX
            // processBlock no longer runs (stopPlaying took the player's lock): the port can go
            holder->deviceManager.removeAudioCallback (&realtimeBooster);
            if (auto* jr = processor())
                jr->extraMidiOutput.store (nullptr, std::memory_order_release);
            virtualMidiOut = nullptr;
           #elif JUCE_MAC
            // processBlock no longer runs (stopPlaying took the player's lock): the port can go
            if (auto* jr = processor())
                jr->extraMidiOutput.store (nullptr, std::memory_order_release);
            virtualMidiOut = nullptr;
           #endif
            if (content != nullptr)
                content->onProjectChanged = nullptr;
            clearContentComponent();
            content = nullptr;
            holder->savePluginState();
            holder = nullptr;
           #if JUCE_LINUX
            jackBuffer.restore();       // the JACK buffer found at launch, for the other programs
           #endif
        }

        /** Maximised last time: the app maximises once it is visible. */
        bool startsMaximised() const noexcept { return placement.maximised; }

        void closeButtonPressed() override
        {
            if (confirming)
                return;
            juce::String why;
            bool unsaved = false;
           #if JAMRACK_WITH_LOOPER
            if (auto* jr = processor())
            {
                auto& lo = jr->getLooper();
                // (0.7.0) the loops live in the project: asked only when they changed since SAVE / OPEN
                unsaved = lo.meters.recording.load (std::memory_order_relaxed) || (content != nullptr && content->hasUnsavedLoops());
                if (lo.recorder.isRecording())
                    why << "A WAV recording is running: it stops and its file is kept.\n";
                if (unsaved)
                    why << "The loops of the project are not saved: closing without saving loses them.";
            }
           #endif
            if (why.isEmpty())
            {
                quitNow();
                return;
            }
            confirming = true;
            juce::Component::SafePointer<StandaloneWindow> safe (this);
            if (unsaved && content != nullptr)
            {
                juce::AlertWindow::showYesNoCancelBox (juce::MessageBoxIconType::WarningIcon, "Close JamRack?", why.trim(),
                                                       "Save", "Close without saving", "Cancel", this,
                                                       juce::ModalCallbackFunction::create ([safe] (int result)
                                                       {
                                                           if (safe == nullptr)
                                                               return;
                                                           safe->confirming = false;
                                                           if (result == 2)
                                                               safe->quitNow();
                                                           else if (result == 1 && safe->content != nullptr)
                                                               safe->content->saveProject ([safe] (bool saved)
                                                               {
                                                                   if (safe != nullptr && saved)
                                                                       safe->quitNow();
                                                               });
                                                       }));
                return;
            }
            juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::WarningIcon, "Close JamRack?", why.trim(),
                                                "Close", "Cancel", this,
                                                juce::ModalCallbackFunction::create ([safe] (int result)
                                                {
                                                    if (safe == nullptr)
                                                        return;
                                                    safe->confirming = false;
                                                    if (result == 1)
                                                        safe->quitNow();
                                                }));
        }

        /** Keys that reach the window itself (nothing focused): the computer keyboard. */
        bool keyPressed (const juce::KeyPress& key) override
        {
            return content != nullptr && content->keyPressed (key);
        }

        bool keyStateChanged (bool down) override
        {
            return content != nullptr && content->keyStateChanged (down);
        }

        /** To the background: the keys held are released; to the front: the layout is read again. */
        void activeWindowStatusChanged() override
        {
            DocumentWindow::activeWindowStatusChanged();
            if (content != nullptr)
                content->windowActive (isActiveWindow());
        }

        void resized() override
        {
            DocumentWindow::resized();
            if (! isMinimised())
                maximised = isFullScreen();
        }

        void showSettings()
        {
            juce::DialogWindow::LaunchOptions o;
            auto* panel = new SettingsPanel (*holder);
           #if JUCE_LINUX
            juce::Component::SafePointer<StandaloneWindow> safe (this);
            panel->onJackBuffer = [safe] (int frames)
            {
                if (safe != nullptr)
                    safe->jackBuffer.change (safe->holder->deviceManager, frames);
            };
           #endif
            o.content.setOwned (panel);
            o.dialogTitle = "JamRack: audio and MIDI settings";
            o.dialogBackgroundColour = juce::Colour (0xff1b1713);
            o.escapeKeyTriggersCloseButton = true;
            o.useNativeTitleBar = true;
            o.resizable = true;
            o.launchAsync();
        }

        juce::StandalonePluginHolder& getHolder() noexcept { return *holder; }

        void quitNow()
        {
            holder->savePluginState();
            saveWindowPlacement();
            juce::JUCEApplicationBase::quit();
        }

    private:
        JamRackProcessor* processor() const
        {
            return holder != nullptr ? dynamic_cast<JamRackProcessor*> (holder->processor.get()) : nullptr;
        }

        /** Where the window opens: the saved bounds if they are still on a display, else
         *  centred on the main display; never larger than the display's user area. */
        void placeOnScreen()
        {
            layout::WindowRequest rq;
            for (const auto& d : juce::Desktop::getInstance().getDisplays().displays)
                rq.displays.push_back ({ layout::innerPixels (d.userBounds), d.isMain });
            if (auto* props = holder->settings.get())
            {
                const int w = props->getIntValue ("windowW", 0), h = props->getIntValue ("windowH", 0);
                if (w > 0 && h > 0)
                    rq.saved = juce::Rectangle<int> (props->getIntValue ("windowX", 0), props->getIntValue ("windowY", 0), w, h);
                rq.savedMaximised = props->getBoolValue ("windowMaximised", false);
            }
            rq.minimum = { ui::AppContent::minWidth, ui::AppContent::minHeight };
            rq.frame = layout::typicalFrame();
            if (auto* peer = getPeer())
                if (const auto f = peer->getFrameSizeIfPresent())
                    if (f->getTop() > 0)
                        rq.frame = *f;
            placement = layout::placeWindow (rq);
            // no larger than the largest display (maximised, Windows sizes it to the display)
            int maxW = placement.minimum.x, maxH = placement.minimum.y;
            for (const auto& d : rq.displays)
            {
                maxW = juce::jmax (maxW, d.userArea.getWidth() - rq.frame.getLeftAndRight());
                maxH = juce::jmax (maxH, d.userArea.getHeight() - rq.frame.getTopAndBottom());
            }
            setResizeLimits (placement.minimum.x, placement.minimum.y, maxW, maxH);
            setBounds (placement.bounds);
            maximised = placement.maximised;
        }

        /** The restored (not maximised) bounds and the maximised state, for the next launch. */
        void saveWindowPlacement()
        {
            auto* props = holder != nullptr ? holder->settings.get() : nullptr;
            if (props == nullptr)
                return;
            // ResizableWindow keeps the restored bounds while maximised: "fs x y w h ..."
            auto normal = getBounds();
            auto tokens = juce::StringArray::fromTokens (getWindowStateAsString(), false);
            tokens.removeString ("fs");
            if (tokens.size() >= 4 && tokens[2].getIntValue() > 0 && tokens[3].getIntValue() > 0)
                normal = { tokens[0].getIntValue(), tokens[1].getIntValue(), tokens[2].getIntValue(), tokens[3].getIntValue() };
            if (normal.getWidth() <= 0 || normal.getHeight() <= 0 || normal.getX() <= -16000)
                return;
            props->setValue ("windowX", normal.getX());
            props->setValue ("windowY", normal.getY());
            props->setValue ("windowW", normal.getWidth());
            props->setValue ("windowH", normal.getHeight());
            props->setValue ("windowMaximised", maximised);
        }

        void updateInfo()
        {
            auto& dm = holder->deviceManager;
            juce::StringArray variants;
            const bool muted = (bool) holder->getMuteInputValue().getValue();
            auto* midiOut = dm.getDefaultMidiOutput();
           #if JUCE_LINUX || JUCE_MAC
            // the virtual port always gets the notes too
            juce::String outName = midiOut != nullptr ? midiOut->getName() : juce::String();
            if (virtualMidiOut != nullptr)
                outName << (outName.isEmpty() ? "" : " + ") << vport::virtualMidiOutName;
            if (outName.isEmpty())
                outName = "none";
           #else
            const juce::String outName = midiOut != nullptr ? midiOut->getName() : juce::String ("none");
           #endif
            if (auto* dev = dm.getCurrentAudioDevice())
            {
                const auto ins = dev->getActiveInputChannels();
                juce::StringArray inNames;
                const auto names = dev->getInputChannelNames();
                for (int i = 0; i < names.size(); ++i)
                    if (ins[i])
                        inNames.add (names[i]);
                const juce::String in = (inNames.isEmpty() ? juce::String ("none") : inNames[0]) + (muted ? " (MUTED)" : "");
                const juce::String rate = juce::String (juce::roundToInt (dev->getCurrentSampleRate())) + " Hz";
                const juce::String buffer = juce::String (dev->getCurrentBufferSizeSamples());
                const juce::String sep ("  |  ");
               #if JUCE_LINUX
                // the audio thread's scheduling and the dropouts counted by the device (JACK, ALSA)
                const int xruns = dev->getXRunCount();
                const juce::String rt = realtimeBooster.describe() + (xruns >= 0 ? ", xruns " + juce::String (xruns) : juce::String());
                variants.add (dm.getCurrentAudioDeviceType() + ": " + dev->getName() + sep + rate + ", buffer " + buffer
                              + sep + "guitar in: " + in + sep + "MIDI out: " + outName + sep + rt);
               #endif
                variants.add (dm.getCurrentAudioDeviceType() + ": " + dev->getName() + sep + rate + ", buffer " + buffer
                              + sep + "guitar in: " + in + sep + "MIDI out: " + outName);
                variants.add (dev->getName() + sep + rate + ", buffer " + buffer + sep + "guitar in: " + in + sep + "MIDI out: " + outName);
                variants.add (dev->getName() + sep + rate + ", " + buffer + sep + "in: " + in);
                variants.add (rate + ", " + buffer + sep + "in: " + in);
                variants.add (rate + ", " + buffer);
            }
            else
            {
                variants.add ("No audio device open: click Audio / MIDI settings");
                variants.add ("No audio device open");
                variants.add ("No device");
            }
            if (content != nullptr)
                content->setDeviceInfo (variants);
           #if JAMRACK_WITH_LOOPER
            // the looper writes its loops this far behind the play head (the player plays
            // along with what they hear)
            if (auto* jr = processor())
            {
                if (auto* dev = dm.getCurrentAudioDevice())
                    jr->setDeviceLatency (dev->getInputLatencyInSamples(), dev->getOutputLatencyInSamples());
                else
                    jr->setDeviceLatency (0, 0);
            }
           #endif
        }

        void timerCallback() override
        {
           #if JUCE_LINUX
            if (terminateRequested != 0)
            {
                terminateRequested = 0;
                quitNow();
                return;
            }
           #endif
            updateInfo();
            saveWindowPlacement();      // cheap: the settings file is written only when a value changed
        }

        void changeListenerCallback (juce::ChangeBroadcaster*) override
        {
            // device, channels, rate, buffer or MIDI output changed: store it now
           #if JUCE_LINUX
            linuxaudio::disableOwnPortAsInput (holder->deviceManager, virtualMidiOut.get());   // never a loop
           #elif JUCE_MAC
            macmidi::disableOwnPortAsInput (holder->deviceManager, virtualMidiOut.get());      // never a loop
           #endif
            holder->saveAudioDeviceState();
            updateInfo();
        }

        std::unique_ptr<juce::StandalonePluginHolder> holder;
       #if JUCE_LINUX
        linuxaudio::RealtimeBooster realtimeBooster;
        std::unique_ptr<juce::MidiOutput> virtualMidiOut;
        linuxaudio::JackBuffer jackBuffer;
       #elif JUCE_MAC
        std::unique_ptr<juce::MidiOutput> virtualMidiOut;
       #endif
        ui::AppContent* content = nullptr;      // owned by the window (setContentOwned)
        juce::String baseTitle;
        layout::WindowPlacement placement;
        bool maximised = false;
        bool confirming = false;
    };

    class StandaloneApp final : public juce::JUCEApplication
    {
    public:
        StandaloneApp()
        {
            juce::PropertiesFile::Options options;
            options.applicationName = JAMRACK_APP_NAME;
            options.filenameSuffix = ".settings";
            options.osxLibrarySubFolder = "Application Support";
           #if JUCE_LINUX || JUCE_BSD
            options.folderName = "~/.config/OpenMindLab";
           #else
            options.folderName = "OpenMindLab";
           #endif
            appProperties.setStorageParameters (options);
        }

        const juce::String getApplicationName() override { return JAMRACK_APP_NAME; }
        const juce::String getApplicationVersion() override { return JucePlugin_VersionString; }
        bool moreThanOneInstanceAllowed() override { return false; }   // one app owns the audio device
        void anotherInstanceStarted (const juce::String&) override
        {
            if (window != nullptr)
                window->toFront (true);
        }

        void initialise (const juce::String&) override
        {
            auto* settings = appProperties.getUserSettings();
            // first run: the input is NOT muted (JUCE's default would mute it)
            if (settings != nullptr && ! settings->containsKey ("shouldMuteInput"))
                settings->setValue ("shouldMuteInput", false);

           #if JUCE_LINUX
            std::signal (SIGTERM, onTerminate);
           #endif
            window = std::make_unique<StandaloneWindow> (juce::String (JAMRACK_APP_NAME) + " " + JucePlugin_VersionString,
                                                         settings);
            window->setVisible (true);
            if (window->startsMaximised())
                window->setFullScreen (true);     // Windows: maximised (the restored bounds are kept)
            if (auto* c = window->getContentComponent())
                c->grabKeyboardFocus();           // the computer keyboard plays from the start
        }

        void shutdown() override
        {
            window = nullptr;
            appProperties.saveIfNeeded();
        }

        void systemRequestedQuit() override
        {
            if (window != nullptr)
                window->getHolder().savePluginState();
            if (juce::ModalComponentManager::getInstance()->cancelAllModalComponents())
            {
                juce::Timer::callAfterDelay (100, []
                {
                    if (auto* app = juce::JUCEApplicationBase::getInstance())
                        app->systemRequestedQuit();
                });
            }
            else
            {
                quit();
            }
        }

    private:
        juce::ApplicationProperties appProperties;
        std::unique_ptr<StandaloneWindow> window;
    };
}

juce::JUCEApplicationBase* juce_CreateApplication()
{
    return new jamrack::StandaloneApp();
}

#endif
