// JamRack app 0.4.0: the LOOPER's ARRANGE VIEW, as in a DAW.
//
//   toolbar   PAGE | CENTER | MANUAL (how the view follows the play head), FIT, -, + (zoom;
//             Ctrl + mouse wheel too), the play head in bars and beats; (0.6.0) NOTES: the
//             armed track's piano roll (a double-click on a lane: that track's), REC Q: the
//             REC QUANTIZE grid (a take on an empty instrument track becomes quantized notes)
//   ruler     bars and beats over the loop; click or drag: the PLAY HEAD goes there, snapped
//             to the beat (Shift: anywhere); every track jumps with it (5 ms crossfade) and the
//             click follows. Refused while a track records or a count-in runs (said on the ruler)
//   lanes     one per track: its number (ARM), REC / DUB / PLAY, M, S and its sound; then the
//             timeline: bar and beat lines, the recorded NOTES of an instrument track (a mini
//             piano roll, its pitch range fitted to the lane, velocity as brightness; the notes
//             of an undone overdub are hidden), the WAVEFORM of an AUDIO IN track (the worker
//             thread's overview), the pass being recorded (red, as it grows), REVERSE and HALF
//             SPEED as heard; the armed track highlighted. Alt + click in a lane: the play head.
//   scroll    a horizontal scroll bar when zoomed in; Shift + wheel scrolls sideways
// Not scaled by a transform: it takes the width and height the LOOPER panel gives it; its
// header column, toolbar and fonts follow the panels' scale (setPanelScale).
// Drawing: the lanes are rendered into an image when they change (20 Hz at most while
// recording); the play head alone is repainted 60 times a second, as two narrow strips.
// Data: the looper's meters, its MIDI lanes and its waveform overview (atomics; no lock).
#pragma once

#include "JamRackProcessor.h"
#include "ui/ArrangeMath.h"
#include "ui/JamrackLookAndFeel.h"
#include "ui/RackWidgets.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>

namespace jamrack::ui
{
    class ArrangeView final : public juce::Component,
                              private juce::Timer,
                              private juce::ScrollBar::Listener
    {
    public:
        explicit ArrangeView (JamRackProcessor&);
        ~ArrangeView() override;

        /** The scale of the panels around (header column, toolbar and fonts follow it). */
        void setPanelScale (float scale);
        /** Heights at a scale: the least that shows the six lanes, and a comfortable most. */
        static int minimumHeight (float scale) noexcept;
        static int maximumHeight (float scale) noexcept;

        void paint (juce::Graphics&) override;
        void resized() override;
        void mouseDown (const juce::MouseEvent&) override;
        void mouseDrag (const juce::MouseEvent&) override;
        void mouseUp (const juce::MouseEvent&) override;
        void mouseDoubleClick (const juce::MouseEvent&) override;
        void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

        /** (0.6.0) The piano roll of a track is asked for (the NOTES button, a double-click on a lane). */
        std::function<void (int track)> onOpenNotes;

        /** Tools and tests: the view (frames) and the scroll mode. */
        double viewStart() const noexcept { return start; }
        double viewSpan() const noexcept { return span; }
        arrange::Scroll scrollMode() const noexcept;
        /** The timeline area (lanes), in this component's coordinates. */
        juce::Rectangle<int> timelineArea() const noexcept;
        /** Forces a refresh now (tools: before a snapshot). */
        void refreshNow();

    private:
        class LaneHeader;
        class ToolButton;

        void timerCallback() override;
        void update();
        void scrollBarMoved (juce::ScrollBar*, double newRangeStart) override;
        void setScroll (arrange::Scroll);
        void setZoom (double zoom, double anchorFrame);
        void renderCache (float physical);
        void drawLane (juce::Graphics&, int k, juce::Rectangle<float> area);
        void locateAt (float x, bool free);
        float xOf (double frame) const noexcept;
        double frameAt (float x) const noexcept;
        juce::uint64 contentSignature() const;
        juce::String laneName (int k) const;

        JamRackProcessor& processor;
        juce::SharedResourcePointer<Fonts> fonts;
        float scale = 1.0f;
        std::unique_ptr<ToolButton> pageButton, centreButton, manualButton, fitButton, zoomOut, zoomIn, notesButton, quantButton;
        int shownQuant = -1;
        void showQuantMenu();
        std::unique_ptr<LaneHeader> headers[6];
        juce::ScrollBar hbar { false };

        // geometry (logical pixels)
        int toolbarH = 30, rulerH = 24, barH = 10, headerW = 200, laneH = 40;
        juce::Rectangle<int> toolbar, ruler, lanes, readout;

        // the view
        double start = 0.0, span = 1.0;
        long long length = 0, bar = 0, beat = 0, pos = 0;
        bool running = false, recording = false;
        float lastPlayheadX = -1.0f;
        juce::String readoutText;
        int refusedSeen = 0;
        double refusedUntil = 0.0;
        bool dragging = false;
        long long lastLocate = -1;

        // the cached lanes
        juce::Image cache;
        float cacheScale = 0.0f;
        juce::uint64 cacheSignature = 0;
        bool dirty = true;
        double lastRender = 0.0;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ArrangeView)
    };
}
