// JamRack app 0.6.0 (8 December 2026): the PIANO ROLL of a looper track, shown in place of
// the arrange view (the arrange view's NOTES button, or a double-click on a lane).
//
//   toolbar   ARRANGE (back), the tracks 1..6, SNAP (OFF | 1/4 | 1/8 | 1/8T | 1/16 | 1/16T |
//             1/32), QUANTIZE (the selected notes, or all: their starts to the SNAP grid),
//             UNDO, REDO, DELETE, zoom - / +, what the track is
//   ruler     bars and beats; click or drag: the play head (as the arrange view)
//   keys      the piano on the left (C notes named); the mouse wheel scrolls the pitches
//   grid      the notes of the track's lane: click = select (Shift: add), drag = move in
//             time (snapped) and pitch, the right edge = length, drag on the background = a
//             selection box, double-click on the background = a new note, double-click on a
//             note = delete it; Delete, Ctrl+A, Ctrl+Z / Ctrl+Y, the arrows (Shift + up /
//             down: an octave), Escape = back
//   velocity  one stem per note under the grid; drag = its velocity (the selection's)
//
// An edit is committed to the looper (Looper::setTrackNotes: staged, adopted by the audio
// thread at its next block). On an instrument track that holds a RECORDED SOUND the first
// edit asks: the track then plays its notes through its instrument and the sound is dropped
// (a NOTES track). On an AUDIO IN track the notes stay beside the sound (BAND reads them).
// A track that records shows its notes as they come and refuses edits until the take ends.
// Message thread; the model is the roll's own copy of the lane, read again when the lane
// changes under it (a take, UNDO from a footswitch, BAND).
#pragma once

#include "JamRackProcessor.h"
#include "looper/NoteEdit.h"
#include "ui/JamrackLookAndFeel.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <vector>

namespace jamrack::ui
{
    class PianoRoll final : public juce::Component,
                            private juce::Timer,
                            private juce::ScrollBar::Listener
    {
    public:
        struct Note
        {
            long long start = 0, length = 0;
            int key = 60, velocity = 100;
            bool selected = false;
        };

        explicit PianoRoll (JamRackProcessor&);
        ~PianoRoll() override;

        void setPanelScale (float scale);
        void setTrack (int track);
        int getTrack() const noexcept { return track; }
        /** Back to the arrange view (the ARRANGE button, Escape). */
        std::function<void()> onClose;

        //==============================================================================
        // the edits (the mouse and the keys call these; the tests and tools too). Each one
        // that changes the notes commits them to the looper and can be undone.
        const std::vector<Note>& model() const noexcept { return notes; }
        int selectedCount() const noexcept;
        void selectAll();
        void clearSelection();
        void select (int index, bool add);
        bool addNote (long long start, int key, long long length = 0, int velocity = 100);
        bool deleteSelected();
        bool moveSelected (long long frames, int keys);
        bool resizeSelected (long long frames);
        bool setVelocitySelected (int velocity);
        /** The selected notes' starts (all the notes when none is selected) to the SNAP grid. */
        bool quantize();
        bool undo();
        bool redo();
        bool canUndo() const noexcept { return ! undoStack.empty(); }
        bool canRedo() const noexcept { return ! redoStack.empty(); }
        void setSnap (int grid);
        int snap() const noexcept { return snapGrid; }
        /** The question before a recorded sound is dropped (off: the tests and tools). */
        void setAskBeforeConverting (bool ask) noexcept { askFirst = ask; }
        /** What the toolbar says about the track. */
        juce::String statusText() const { return status; }
        /** Reads the lane again and redraws now (tools: before a snapshot). */
        void refreshNow();
        /** Tools and tests: where things are (this component's coordinates). */
        juce::Rectangle<int> gridArea() const noexcept { return grid; }
        juce::Rectangle<int> velocityArea() const noexcept { return velArea; }
        juce::Rectangle<float> noteBounds (int index) const;
        juce::Point<float> pointFor (long long frame, int key) const;

        void paint (juce::Graphics&) override;
        void resized() override;
        void mouseDown (const juce::MouseEvent&) override;
        void mouseDrag (const juce::MouseEvent&) override;
        void mouseUp (const juce::MouseEvent&) override;
        void mouseDoubleClick (const juce::MouseEvent&) override;
        void mouseMove (const juce::MouseEvent&) override;
        void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
        bool keyPressed (const juce::KeyPress&) override;

    private:
        class Button;
        enum class Drag { none, move, resize, band, velocity, locate };

        void timerCallback() override;
        void scrollBarMoved (juce::ScrollBar*, double newRangeStart) override;
        void update();
        void reload (bool keepSelection);
        bool commit (std::vector<Note> next, const std::vector<Note>& before);
        void apply (const std::vector<Note>& next, const std::vector<Note>& before);
        bool editable() const;
        void setZoom (double zoom, double anchorFrame);
        void fitPitches();
        void renderCache (float physical);
        void showSnapMenu();
        void locateAt (float x, bool free);
        long long snapFrame (double frame) const;
        double gridStep() const;
        int noteAt (juce::Point<float> p, bool& onRightEdge) const;
        float xOf (double frame) const noexcept;
        double frameAt (float x) const noexcept;
        float yOf (int key) const noexcept;
        int keyAt (float y) const noexcept;
        juce::uint64 laneSignature() const;
        juce::String trackName() const;

        JamRackProcessor& processor;
        juce::SharedResourcePointer<Fonts> fonts;
        float scale = 1.0f;
        int track = 0;
        std::unique_ptr<Button> backButton, trackButtons[6], snapButton, quantizeButton, undoButton, redoButton, deleteButton, zoomOut, zoomIn;
        juce::ScrollBar hbar { false };

        // the notes
        std::vector<Note> notes;
        std::vector<std::vector<Note>> undoStack, redoStack;
        juce::uint64 loadedSignature = 0;
        int refusedSeen = 0;
        int snapGrid = looper::noteedit::grid16;
        long long lastLength = 0;         // the length of the last note added or resized (a new note takes it)
        bool askFirst = true, asking = false;
        juce::String status;
        bool statusWarn = false;
        // a word about the last action, shown for a moment in place of the track's description
        void flash (const juce::String& text, bool warning);
        juce::String flashText;
        bool flashWarn = false;
        double flashUntil = 0.0;

        // geometry (logical pixels)
        int toolbarH = 30, rulerH = 24, barH = 10, keysW = 46, velH = 44, rowH = 11;
        juce::Rectangle<int> toolbar, ruler, keysArea, grid, velArea, statusArea;
        int topKey = 84;                  // the key of the first row

        // the view
        double start = 0.0, span = 1.0, zoom = 1.0;
        long long length = 0, bar = 0, beat = 0, pos = 0;
        bool running = false, recording = false, trackRecords = false;
        float lastPlayheadX = -1.0f;

        // the mouse
        Drag drag = Drag::none;
        std::vector<Note> dragBefore;
        int dragNote = -1;
        double dragFrame = 0.0;
        int dragKey = 0;
        bool dragChanged = false;
        juce::Point<float> bandFrom, bandTo;
        long long lastLocate = -1;

        // the cached drawing
        juce::Image cache;
        float cacheScale = 0.0f;
        bool dirty = true;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PianoRoll)
    };
}
