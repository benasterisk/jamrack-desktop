// JamRack 0.2.0 editor: the rack view, in the JAMRACK look (MidPluck's
// look-and-feel and widgets, plugin/src/ui, compiled unchanged, plus ui/RackWidgets).
//   GUITAR   power LED, JAMRACK brand, status LCD, MODE (MONO | POLY beta), BYPASS;
//            TUNER / VOICES display, INPUT, NOTES, STYLE, MIDI OUT (as MidPluck)
//   OUTPUT   SOUND, LEVELS (SYNTH LEVEL, DRY), MASTER (VOLUME, REVERB decay, DELAY time,
//            FEEDBACK), TEMPO (note repeat when the host gives none), the rack readout,
//            SEND MIDI
//   MODULES  one card per module (1..8): power (mute), engine ANALOG | GM | SFZ, its
//            sound (preset / GM program or kit / SFZ bank), the SoundFont or file, status,
//            PLAY, SOLO, move up / down, remove; LEVEL (VOL, PAN), KEYS (OCT, TRANS, LOW,
//            HIGH), ENVELOPE (A D S R), FILTER (CUT, RES), SENDS (REV, DEL), REPEAT
//   + ANALOG / + GM / + SFZ, the SoundFont folder; the build label
// The panels are drawn at 960 logical pixels wide (MidPluck's grid) and arranged to the
// window (0.3.1, ui/Layout): one column, or two side by side when the window is wide,
// scaled to the width and the height (0.5.1: everything in view), from the readable
// minimum (90 % on a 100 % display, 72 % at Windows' 125 %) to 200 %, centred; a viewport
// scrolls what does not fit at the minimum (vertically; sideways only under it).
// In a host the editor is resizable (corner, or the host's frame), from minWidth x
// minHeight up; its size is kept in the plugin's state. In the app (setEmbedded) the
// window owns the size and the borders. Message thread only; reads the processor's
// meters (relaxed atomics) at 30 Hz.
#pragma once

#include "JamRackProcessor.h"
#include "ui/JamrackLookAndFeel.h"   // plugin/src/ui (MidPluck's look, shared)
#include "ui/Layout.h"
#if JAMRACK_WITH_LOOPER
 #include "ui/LooperPanel.h"
#endif

#include <juce_audio_processors/juce_audio_processors.h>

#include <memory>

class JamRackEditor final : public juce::AudioProcessorEditor,
                            private juce::Timer
{
public:
    static constexpr int baseWidth = 960;
    static constexpr int scrollbarWidth = 10;
    /** The plugin window's limits (a host's frame or the corner): under 874 pixels the
     *  view scrolls sideways (90 % of 960 + the scroll bar). */
    static constexpr int minWidth = 640, minHeight = 400, maxSize = 8192;
    /** The plugin window at its first opening (smaller on a small screen). */
    static constexpr int defaultWidth = 1100, defaultHeight = 780;

    explicit JamRackEditor (JamRackProcessor&);
    ~JamRackEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    /** The LCD status line: "Listening", "POLY β · plucked notes only", "SOUND OFF · MIDI only"... */
    static juce::String statusText (const jamrack::GuitarToMidi::Meters&, bool poly, bool bypassed, int shift,
                                    bool soundOn, bool midiOutOn);

    void refresh (bool instant = false);

    /** Height of the whole rack at 100 % in one column (it grows with the modules). */
    int contentHeight() const;

    /** The app: no corner resizer, no size kept in the state (the window has both). */
    void setEmbedded (bool embedded);
    bool isEmbedded() const noexcept { return embedded; }

    /** Physical pixels per logical pixel (Windows at 125 % = 1.25, times any scale the host
     *  applies): sets the panels' readable minimum. The tools set it (0 = the screen's). */
    float getDisplayScale() const;
    void setDisplayScaleOverride (float scale);

    /** How the view is arranged now (columns, scale), for the tools. */
    const jamrack::layout::Arrangement& getArrangement() const noexcept { return arrangement; }
    juce::Viewport& getViewport() noexcept { return viewport; }
    /** The visible view's panels (the rack or the looper), for the tools. */
    juce::Component* getViewComponent() const noexcept;
    /** The scale of the tab bar (the app), 1 elsewhere. */
    float getTabBarScale() const noexcept { return tabScale; }

   #if JAMRACK_WITH_LOOPER
    // The app (stage B): a tab bar (RACK | LOOPER, PLAY INTO) over the view
    static constexpr int tabBarHeight = 38;
    void showLooper (bool on);
    bool isShowingLooper() const noexcept { return looperShown; }
    /** The module card of looper track k's instrument (rack slot maxModules + k). */
    std::unique_ptr<juce::Component> createTrackCard (int track);
    /** Opens (or closes) looper track k's instrument under the strips (the strip's EDIT). */
    void editTrack (int track);
    /** (0.6.0) The LOOPER tab's piano roll of track k (-1: back to the arrange view); the tools. */
    void showTrackNotes (int track);
    jamrack::ui::PianoRoll* getPianoRoll() const;
   #endif

private:
    class GuitarPanel;
    class OutputPanel;
    class ModuleCard;
    class AddBar;
    class Content;
   #if JAMRACK_WITH_LOOPER
    class TabBar;
    std::unique_ptr<TabBar> tabBar;
    std::unique_ptr<jamrack::ui::LooperPanel> looperPanel;
    juce::Component::SafePointer<ModuleCard> trackCard;
    bool looperShown = false;
   #endif

    void timerCallback() override { refresh(); }
    void layoutContent();
    void arrangeView (int viewW, int viewH);

    JamRackProcessor& processor;
    jamrack::LookAndFeel lnf;
    juce::Viewport viewport;
    juce::Component holder;
    std::unique_ptr<Content> content;
    juce::ComponentBoundsConstrainer constrainer;
    std::unique_ptr<juce::ResizableCornerComponent> grip;
    juce::TooltipWindow tooltips { this, 800 };
    int shownCount = -1;
    bool embedded = false;
    bool inLayout = false;
    float tabScale = 1.0f;
    float displayScaleOverride = 0.0f, layoutDisplayScale = 1.0f;
    jamrack::layout::Arrangement arrangement;

    // guitar readouts (as 0.1.0)
    bool viewShown = false;
    float shownDb = -60.0f, shownSynthDb = -60.0f;
    int lastNotes = -1;
    int activityFrames = 0;
    int lastPoly = -1;
    int lastBad = 0, lastDropped = 0;
    int warningLeft = 0;
    juce::String warning;
    juce::int64 lastStatusKey = -1;
    juce::String status;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (JamRackEditor)
};
