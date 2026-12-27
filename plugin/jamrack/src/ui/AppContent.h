// JamRack app 0.3.2: everything inside the app's window, apart from the window itself
// (StandaloneApp.cpp: native title bar and borders, placement on the screen). Kept out
// of StandaloneApp.cpp so that the tools can build and render it without opening an
// audio device (jamrack_app_check layout).
//
//   top      Audio / MIDI settings..., the device line (the longest form that fits)
//   middle   the editor (RACK | LOOPER tabs, the views scaled and arranged to the space)
//   bottom   the PC KEYS line (octave, velocity, keys; the longest form that fits),
//            OCT - / OCT + (the octave the computer keys play), AUTO / AZERTY / QWERTY,
//            and the on-screen keyboard: always shown, on both tabs, the number of
//            octaves following the width, the computer keys' octave in the middle with
//            the letters of the keys that play it
// The window sets the size; everything here follows it (no minimum here: the window has
// one, AppContent::minWidth x minHeight).
#pragma once

#include "JamRackProcessor.h"
#include "ui/PcKeyboard.h"

#include <juce_audio_utils/juce_audio_utils.h>

#include <functional>
#include <memory>

class JamRackEditor;

namespace jamrack::ui
{
    /** The on-screen keyboard with the captions of the computer keys that play each note. */
    class CaptionKeyboard final : public juce::MidiKeyboardComponent
    {
    public:
        CaptionKeyboard (juce::MidiKeyboardState&, const pckeys::PcKeyboard&);

        void drawWhiteNote (int note, juce::Graphics&, juce::Rectangle<float> area, bool isDown, bool isOver,
                            juce::Colour lineColour, juce::Colour textColour) override;
        void drawBlackNote (int note, juce::Graphics&, juce::Rectangle<float> area, bool isDown, bool isOver,
                            juce::Colour noteFillColour) override;

        /** The caption replaces the octave name on the keys the computer plays. */
        juce::String getWhiteNoteText (int note) override;

        /** True when the notes lo..hi are all on screen. */
        bool showsNotes (int lo, int hi) const;
        /** Number of white keys on screen. */
        int visibleWhiteKeys() const;

    private:
        const pckeys::PcKeyboard& pc;
    };

    class AppContent final : public juce::Component,
                             private juce::FocusChangeListener,
                             private juce::Timer
    {
    public:
        /** At 100 % (the bars grow with the window's width, layout::chromeScale). */
        static constexpr int barH = 34, stripH = 28;
        static constexpr int minKeyboardH = 56, maxKeyboardH = 110;
        /** The window's resize limit: under 874 pixels the views (90 % of 960 + the scroll
         *  bar) scroll sideways; 540 lets Windows snap the window to half of the screen down to
         *  a 1366 x 768 laptop at 125 % (1093 logical pixels). */
        static constexpr int minWidth = 540, minHeight = 480;

        AppContent (JamRackProcessor&, juce::PropertySet* settings, std::function<void()> showSettings);
        ~AppContent() override;

        /** The audio / MIDI device line of the top bar, longest form first. */
        void setDeviceInfo (const juce::StringArray& variants);

        /** The window to the front (the layout is read again) or to the back (keys released). */
        void windowActive (bool active);

        bool keyPressed (const juce::KeyPress&) override;
        bool keyStateChanged (bool) override;
        void paint (juce::Graphics&) override;
        void resized() override;

        JamRackEditor* getEditor() const noexcept;
        CaptionKeyboard* getKeyboard() const noexcept { return keyboard.get(); }

        // ---- PROJECT (0.7.0): the looper's session in a file, as a DAW keeps a song
        // (looper/Project.h). The PROJECT button of the top bar: New, Open..., Save, Save as...,
        // the recent projects; Ctrl + S (Cmd + S on a Mac) saves.
        /** The project's file (none: never saved). */
        juce::File projectFile() const { return currentProject; }
        /** There are loops or notes, changed since the last SAVE / OPEN / NEW. */
        bool hasUnsavedLoops() const;
        /** "my song", "my song *" (not saved), "untitled". */
        juce::String projectTitle() const;
        /** Without a dialog (the menu's file choosers end here; the tools and the tests). */
        bool saveProjectTo (const juce::File& file, juce::String& error);
        bool openProjectFrom (const juce::File& file, juce::String& error);
        void newProject();
        /** SAVE: the file chooser first when the project has no file; done (true) once saved. */
        void saveProject (std::function<void (bool saved)> done);
        /** The project's name or its "not saved" mark changed (the window's title). */
        std::function<void()> onProjectChanged;
        juce::TextButton& getProjectButton() noexcept { return projectButton; }
        juce::StringArray recentProjects() const;
        pckeys::PcKeyboard& getPcKeys() noexcept { return pcKeys; }
        /** The keyboard's height for a content of height h, the bars at scale cs. */
        static int keyboardHeightFor (int h, float cs) noexcept;

    private:
        JamRackProcessor& processor;
        juce::PropertySet* settings;
        std::unique_ptr<juce::AudioProcessorEditor> editor;
        pckeys::PcKeyboard pcKeys;
        std::unique_ptr<CaptionKeyboard> keyboard;
        juce::Component topBar, keyStrip;      // laid out at 100 %, scaled by layout::chromeScale
        juce::Rectangle<int> topArea, stripArea;
        juce::TextButton layoutButtons[3], octDown { "OCT -" }, octUp { "OCT +" };
        juce::Label keyInfo;
        juce::TextButton settingsButton { "Audio / MIDI settings..." };
        juce::Label info;
        juce::StringArray infoVariants;
        // the project
        juce::TextButton projectButton;
        juce::File currentProject;
        long long savedSerial = 0;
        juce::String shownTitle;
        std::unique_ptr<juce::FileChooser> chooser;
        void showProjectMenu();
        void chooseAndOpen();
        void chooseAndSave (std::function<void (bool)> done);
        void confirmLosingLoops (const juce::String& action, std::function<void()> then);
        void projectError (const juce::String& what, const juce::String& error);
        void rememberProject (const juce::File&);
        juce::File projectFolder() const;
        void refreshProject();
        void layoutProjectButton (juce::Rectangle<int>& bar);
        void timerCallback() override;

        void wireComputerKeyboard();
        void setLayout (pckeys::Layout);
        void shiftOctave (int delta);
        void updateKeyInfo();
        void updateKeyboardRange();
        void fitInfo();
        void loadKeyboardSettings();
        void saveKeyboardSettings();
        void globalFocusChanged (juce::Component*) override;
        int buttonWidth (juce::TextButton&, int height);

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AppContent)
    };
}
