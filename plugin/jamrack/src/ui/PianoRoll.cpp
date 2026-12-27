#include "PianoRoll.h"

#include "looper/Looper.h"
#include "looper/LooperParams.h"
#include "ui/ArrangeMath.h"
#include "ui/RackWidgets.h"

#include <algorithm>
#include <cmath>

namespace jamrack::ui
{
    namespace
    {
        namespace lp = jamrack::looper;
        namespace lpp = jamrack::looper::params;
        namespace ne = jamrack::looper::noteedit;
        namespace rk = jamrack::rack;
        using Cmd = lp::Looper::Cmd;

        juce::RangedAudioParameter& param (JamRackProcessor& p, const juce::String& id)
        {
            auto* rp = p.apvts.getParameter (id);
            jassert (rp != nullptr);
            return *rp;
        }
        float plainOf (juce::RangedAudioParameter& p) { return p.convertFrom0to1 (p.getValue()); }
        long long posMod (long long a, long long m) noexcept { return m > 0 ? ((a % m) + m) % m : 0; }
        bool isBlackKey (int key) noexcept
        {
            const int k = ((key % 12) + 12) % 12;
            return k == 1 || k == 3 || k == 6 || k == 8 || k == 10;
        }

        const juce::Colour rowWhite (0xff1a1612), rowBlack (0xff13100d), gridBar (0xff4a4034), gridBeat (0xff2c261f), gridSub (0xff201b16);
        constexpr int maxUndo = 64;
        constexpr long long minNoteFrames = 64;
    }

    //==============================================================================
    /** A toolbar button (the JAMRACK face, lit when chosen). */
    class PianoRoll::Button final : public juce::TextButton
    {
    public:
        explicit Button (const juce::String& text) : juce::TextButton (text) { setWantsKeyboardFocus (false); }
        void setLit (bool on) { if (on != lit) { lit = on; repaint(); } }
        void paintButton (juce::Graphics& g, bool hover, bool down) override
        {
            const auto r = getLocalBounds().toFloat().reduced (0.5f);
            drawButtonFace (g, r, 4.0f, hover && isEnabled(), down, lit);
            g.setFont (getLookAndFeel().getTextButtonFont (*this, getHeight()));
            g.setColour (lit ? colours::amber : (isEnabled() ? colours::txt : colours::dim.withAlpha (0.5f)));
            g.drawText (getButtonText(), r, juce::Justification::centred, false);
        }
        int widthFor (int h)
        {
            const auto font = getLookAndFeel().getTextButtonFont (*this, h);
            return (int) std::ceil (juce::GlyphArrangement::getStringWidth (font, getButtonText())) + 14;
        }

    private:
        bool lit = false;
    };

    //==============================================================================
    PianoRoll::PianoRoll (JamRackProcessor& p) : processor (p)
    {
        setOpaque (true);
        setWantsKeyboardFocus (true);
        backButton = std::make_unique<Button> ("ARRANGE");
        backButton->onClick = [this] { if (onClose) onClose(); };
        backButton->setTooltip ("Back to the arrange view (Escape).");
        for (int k = 0; k < 6; ++k)
        {
            trackButtons[k] = std::make_unique<Button> (juce::String (k + 1));
            trackButtons[k]->onClick = [this, k] { setTrack (k); };
            trackButtons[k]->setTooltip ("The notes of track " + juce::String (k + 1) + ".");
        }
        snapButton = std::make_unique<Button> ("SNAP 1/16");
        snapButton->onClick = [this] { showSnapMenu(); };
        snapButton->setTooltip ("SNAP: the grid the notes are moved, drawn and quantized on (1/4 = the beat; T = triplets; OFF: free).");
        quantizeButton = std::make_unique<Button> ("QUANTIZE");
        quantizeButton->onClick = [this] { quantize(); };
        quantizeButton->setTooltip ("QUANTIZE: the selected notes (all of them when none is selected) start on the nearest SNAP line "
                                    "(1/16 when SNAP is OFF). Their lengths are kept.");
        undoButton = std::make_unique<Button> ("UNDO");
        undoButton->onClick = [this] { undo(); };
        undoButton->setTooltip ("UNDO the last edit (Ctrl+Z).");
        redoButton = std::make_unique<Button> ("REDO");
        redoButton->onClick = [this] { redo(); };
        redoButton->setTooltip ("REDO (Ctrl+Y).");
        deleteButton = std::make_unique<Button> ("DELETE");
        deleteButton->onClick = [this] { deleteSelected(); };
        deleteButton->setTooltip ("DELETE the selected notes (the Delete key; a double-click on a note deletes it).");
        zoomOut = std::make_unique<Button> ("-");
        zoomOut->onClick = [this] { setZoom (zoom / 1.5, start + 0.5 * span); };
        zoomOut->setTooltip ("Zoom out (Ctrl + mouse wheel).");
        zoomIn = std::make_unique<Button> ("+");
        zoomIn->onClick = [this] { setZoom (zoom * 1.5, start + 0.5 * span); };
        zoomIn->setTooltip ("Zoom in (Ctrl + mouse wheel, around the mouse).");
        for (auto* b : { backButton.get(), snapButton.get(), quantizeButton.get(), undoButton.get(), redoButton.get(), deleteButton.get(),
                         zoomOut.get(), zoomIn.get() })
            addAndMakeVisible (*b);
        for (auto& b : trackButtons)
            addAndMakeVisible (*b);
        hbar.setAutoHide (false);
        hbar.addListener (this);
        hbar.setColour (juce::ScrollBar::thumbColourId, colours::line.brighter (0.4f));
        addAndMakeVisible (hbar);
        refusedSeen = processor.getLooper().notesRefused();
        startTimerHz (60);
    }

    PianoRoll::~PianoRoll()
    {
        stopTimer();
        hbar.removeListener (this);
    }

    void PianoRoll::setPanelScale (float s)
    {
        if (std::abs (s - scale) < 1e-4f)
            return;
        scale = s;
        resized();
    }

    void PianoRoll::resized()
    {
        auto r = getLocalBounds();
        const int rowOfButtons = juce::roundToInt (30.0f * scale);
        rulerH = juce::roundToInt (24.0f * scale);
        barH = juce::jmax (8, juce::roundToInt (10.0f * scale));
        keysW = juce::roundToInt (46.0f * scale);
        velH = juce::roundToInt (44.0f * scale);
        rowH = juce::jmax (7, juce::roundToInt (11.0f * scale));

        // the toolbar: on one row, on two when the view is narrow
        const int bh = juce::jmax (16, rowOfButtons - juce::roundToInt (6.0f * scale));
        const int gap = juce::roundToInt (3.0f * scale), group = juce::roundToInt (12.0f * scale);
        struct Item { Button* b; int w; bool newGroup; };
        std::vector<Item> items;
        const auto add = [&] (Button* b, bool newGroup, float minW)
        {
            items.push_back ({ b, juce::jmax (b->widthFor (bh), juce::roundToInt (minW * scale)), newGroup });
        };
        add (backButton.get(), false, 26.0f);
        for (int k = 0; k < 6; ++k)
            add (trackButtons[k].get(), k == 0, 24.0f);
        add (snapButton.get(), true, 26.0f);
        add (quantizeButton.get(), false, 26.0f);
        add (undoButton.get(), true, 26.0f);
        add (redoButton.get(), false, 26.0f);
        add (deleteButton.get(), false, 26.0f);
        add (zoomOut.get(), true, 26.0f);
        add (zoomIn.get(), false, 26.0f);
        const int left = r.getX() + juce::roundToInt (6.0f * scale), right = r.getRight() - juce::roundToInt (6.0f * scale);
        int x = left, row = 0;
        for (auto& it : items)
        {
            if (it.newGroup)
                x += group;
            if (x + it.w > right && x > left)
            {
                ++row;
                x = left;
            }
            it.b->setBounds (x, r.getY() + row * rowOfButtons + (rowOfButtons - bh) / 2, it.w, bh);
            x += it.w + gap;
        }
        toolbarH = (row + 1) * rowOfButtons;
        toolbar = r.removeFromTop (toolbarH);
        statusArea = juce::Rectangle<int> (x + group, toolbar.getBottom() - rowOfButtons, juce::jmax (0, right - x - group), rowOfButtons);

        ruler = r.removeFromTop (rulerH).withTrimmedLeft (keysW);
        hbar.setBounds (r.removeFromBottom (barH).withTrimmedLeft (keysW));
        velArea = r.removeFromBottom (juce::jmin (velH, r.getHeight() / 3)).withTrimmedLeft (keysW);
        keysArea = r.removeFromLeft (keysW);
        grid = r;
        const int rows = juce::jmax (1, grid.getHeight() / rowH);
        topKey = juce::jlimit (juce::jmin (127, rows - 1), 127, topKey);
        dirty = true;
        repaint();
    }

    //==============================================================================
    float PianoRoll::xOf (double frame) const noexcept
    {
        return (float) grid.getX() + (float) ((frame - start) / juce::jmax (1.0, span) * (double) grid.getWidth());
    }

    double PianoRoll::frameAt (float x) const noexcept
    {
        return start + (double) (x - (float) grid.getX()) / (double) juce::jmax (1, grid.getWidth()) * span;
    }

    float PianoRoll::yOf (int key) const noexcept { return (float) grid.getY() + (float) ((topKey - key) * rowH); }

    int PianoRoll::keyAt (float y) const noexcept
    {
        return juce::jlimit (0, 127, topKey - (int) std::floor ((y - (float) grid.getY()) / (float) rowH));
    }

    juce::Rectangle<float> PianoRoll::noteBounds (int index) const
    {
        if (index < 0 || index >= (int) notes.size())
            return {};
        const auto& n = notes[(size_t) index];
        const float x0 = xOf ((double) n.start), x1 = xOf ((double) juce::jmin (n.start + n.length, juce::jmax (1LL, length)));
        return { x0, yOf (n.key), juce::jmax (2.0f, x1 - x0), (float) rowH };
    }

    juce::Point<float> PianoRoll::pointFor (long long frame, int key) const
    {
        return { xOf ((double) frame), yOf (key) + 0.5f * (float) rowH };
    }

    double PianoRoll::gridStep() const { return ne::gridFrames (snapGrid, beat); }

    long long PianoRoll::snapFrame (double frame) const
    {
        const double g = gridStep();
        return (long long) std::llround (g > 0.0 ? std::round (frame / g) * g : frame);
    }

    juce::String PianoRoll::trackName() const
    {
        auto& p = processor;
        if (plainOf (param (p, lpp::trackParamId (track, lpp::tSrc))) >= 0.5f)
            return "AUDIO IN";
        const int slot = rk::maxModules + track;
        const int engine = juce::jlimit (0, 2, juce::roundToInt (plainOf (p.slotParam (slot, rk::pEngine))));
        const int sp = engine == rk::engineAnalog ? rk::pPreset : (engine == rk::engineGm ? rk::pGmSound : rk::pSfzBank);
        return rk::engineChoices()[engine] + " " + p.slotParam (slot, sp).getCurrentValueAsText();
    }

    juce::uint64 PianoRoll::laneSignature() const
    {
        auto& lo = processor.getLooper();
        const auto& lane = lo.lane (track);
        const auto relaxed = std::memory_order_relaxed;
        juce::uint64 h = 1469598103934665603ull;
        const auto mixIn = [&h] (juce::uint64 v) { h = (h ^ v) * 1099511628211ull; };
        mixIn ((juce::uint64) (track + 1));
        mixIn ((juce::uint64) lane.count.load (relaxed));
        mixIn ((juce::uint64) lane.generation.load (relaxed));
        mixIn ((juce::uint64) (lane.hiddenLayer.load (relaxed) + 2));
        long long ps, pw;
        bool active;
        lo.passProgress (track, ps, pw, active);
        if (active)
            mixIn ((juce::uint64) (pw / 4096));          // a take: the notes that end show their length
        return h;
    }

    bool PianoRoll::editable() const
    {
        const auto& m = processor.getLooper().meters;
        return m.length.load (std::memory_order_relaxed) > 0
            && m.tracks[track].pass.load (std::memory_order_relaxed) == (int) lp::BarCore::Pass::none;
    }

    int PianoRoll::selectedCount() const noexcept
    {
        int n = 0;
        for (const auto& note : notes)
            n += note.selected ? 1 : 0;
        return n;
    }

    //==============================================================================
    void PianoRoll::flash (const juce::String& text, bool warning)
    {
        flashText = text;
        flashWarn = warning;
        flashUntil = juce::Time::getMillisecondCounterHiRes() + 2500.0;
        status = text;
        statusWarn = warning;
        repaint();
    }

    void PianoRoll::setTrack (int k)
    {
        track = juce::jlimit (0, 5, k);
        flashUntil = 0.0;
        undoStack.clear();
        redoStack.clear();
        drag = Drag::none;
        reload (false);
        fitPitches();
        dirty = true;
        update();
    }

    void PianoRoll::fitPitches()
    {
        int lo = 127, hi = 0;
        for (const auto& n : notes)
        {
            lo = juce::jmin (lo, n.key);
            hi = juce::jmax (hi, n.key);
        }
        if (lo > hi)
        {
            lo = 55;                    // nothing yet: around middle C
            hi = 67;
        }
        const int rows = juce::jmax (1, grid.getHeight() / juce::jmax (1, rowH));
        const int centre = (lo + hi + 1) / 2;
        topKey = juce::jlimit (juce::jmin (127, rows - 1), 127, juce::jmax (centre + rows / 2, juce::jmin (127, hi + 2)));
        if (topKey - rows + 1 > lo && hi - lo < rows - 2)
            topKey = juce::jlimit (juce::jmin (127, rows - 1), 127, lo - 1 + rows - 1);
    }

    void PianoRoll::reload (bool keepSelection)
    {
        auto& lo = processor.getLooper();
        const auto fresh = lo.notesOf (track);
        std::vector<Note> next;
        next.reserve (fresh.size());
        for (const auto& f : fresh)
        {
            Note n;
            n.start = f.start;
            n.length = f.length;
            n.key = f.key;
            n.velocity = f.velocity;
            if (keepSelection)
                for (const auto& old : notes)
                    if (old.selected && old.start == n.start && old.key == n.key)
                    {
                        n.selected = true;
                        break;
                    }
            next.push_back (n);
        }
        notes.swap (next);
        loadedSignature = laneSignature();
        refusedSeen = lo.notesRefused();
        dirty = true;
    }

    void PianoRoll::refreshNow()
    {
        reload (true);
        update();
        repaint();
    }

    //==============================================================================
    // the edits

    void PianoRoll::apply (const std::vector<Note>& next, const std::vector<Note>& before)
    {
        auto& lo = processor.getLooper();
        const long long len = lo.meters.length.load (std::memory_order_relaxed);
        std::vector<ne::Note> v;
        v.reserve (next.size());
        for (const auto& n : next)
            v.push_back ({ n.start, n.length, n.key, n.velocity });
        ne::clean (v, len, minNoteFrames);
        if (! lo.setTrackNotes (track, v))
        {
            flash ("the edit was refused (the track records, or the audio does not run)", true);
            reload (true);
            return;
        }
        std::vector<Note> cleaned;
        cleaned.reserve (v.size());
        for (const auto& c : v)
        {
            Note n;
            n.start = c.start;
            n.length = c.length;
            n.key = c.key;
            n.velocity = c.velocity;
            for (const auto& s : next)
                if (s.selected && posMod (s.start, len) == c.start && juce::jlimit (0, 127, s.key) == c.key)
                {
                    n.selected = true;
                    break;
                }
            cleaned.push_back (n);
        }
        undoStack.push_back (before);
        if ((int) undoStack.size() > maxUndo)
            undoStack.erase (undoStack.begin());
        redoStack.clear();
        notes.swap (cleaned);
        dirty = true;
        repaint();
    }

    bool PianoRoll::commit (std::vector<Note> next, const std::vector<Note>& before)
    {
        if (! editable())
        {
            flash ("the track records: its notes can be edited when the take ends", true);
            reload (true);
            return false;
        }
        auto& lo = processor.getLooper();
        const auto& tm = lo.meters.tracks[track];
        const bool instrument = plainOf (param (processor, lpp::trackParamId (track, lpp::tSrc))) < 0.5f;
        const bool converts = instrument && tm.audio.load (std::memory_order_relaxed) && ! tm.notes.load (std::memory_order_relaxed);
        if (converts && askFirst)
        {
            if (asking)
                return false;
            asking = true;
            juce::Component::SafePointer<PianoRoll> safe (this);
            juce::AlertWindow::showOkCancelBox (
                juce::MessageBoxIconType::QuestionIcon, "Edit the notes of track " + juce::String (track + 1) + "?",
                "This track holds a recorded sound. To edit its notes, it will play them through its instrument instead: the "
                "recorded sound is dropped and cannot come back (pitch bends and note repeat are not in the notes).",
                "Play the notes", "Cancel", this,
                juce::ModalCallbackFunction::create ([safe, next, before] (int result)
                {
                    if (safe == nullptr)
                        return;
                    safe->asking = false;
                    if (result == 1)
                        safe->apply (next, before);
                    else
                    {
                        safe->reload (true);
                        safe->repaint();
                    }
                }));
            return false;
        }
        apply (next, before);
        return true;
    }

    void PianoRoll::selectAll()
    {
        for (auto& n : notes)
            n.selected = true;
        dirty = true;
        repaint();
    }

    void PianoRoll::clearSelection()
    {
        for (auto& n : notes)
            n.selected = false;
        dirty = true;
        repaint();
    }

    void PianoRoll::select (int index, bool add)
    {
        if (! add)
            for (auto& n : notes)
                n.selected = false;
        if (index >= 0 && index < (int) notes.size())
            notes[(size_t) index].selected = true;
        dirty = true;
        repaint();
    }

    bool PianoRoll::addNote (long long at, int key, long long len, int velocity)
    {
        if (length <= 0)
            length = processor.getLooper().meters.length.load (std::memory_order_relaxed);
        if (length <= 0)
            return false;
        if (len <= 0)
        {
            const double g = gridStep();
            len = lastLength > 0 ? lastLength : (long long) std::llround (g > 0.0 ? g : (double) juce::jmax (1LL, beat) / 4.0);
        }
        auto next = notes;
        for (auto& n : next)
            n.selected = false;
        Note n;
        n.start = posMod (at, length);
        n.length = juce::jlimit (minNoteFrames, length, len);
        n.key = juce::jlimit (0, 127, key);
        n.velocity = juce::jlimit (1, 127, velocity);
        n.selected = true;
        next.push_back (n);
        return commit (std::move (next), notes);
    }

    bool PianoRoll::deleteSelected()
    {
        std::vector<Note> next;
        for (const auto& n : notes)
            if (! n.selected)
                next.push_back (n);
        if (next.size() == notes.size())
            return false;
        return commit (std::move (next), notes);
    }

    bool PianoRoll::moveSelected (long long frames, int keys)
    {
        if (selectedCount() == 0 || (frames == 0 && keys == 0) || length <= 0)
            return false;
        auto next = notes;
        for (auto& n : next)
            if (n.selected)
            {
                n.start = posMod (n.start + frames, length);
                n.key = juce::jlimit (0, 127, n.key + keys);
            }
        return commit (std::move (next), notes);
    }

    bool PianoRoll::resizeSelected (long long frames)
    {
        if (selectedCount() == 0 || frames == 0 || length <= 0)
            return false;
        auto next = notes;
        for (auto& n : next)
            if (n.selected)
            {
                n.length = juce::jlimit (minNoteFrames, length, n.length + frames);
                lastLength = n.length;
            }
        return commit (std::move (next), notes);
    }

    bool PianoRoll::setVelocitySelected (int velocity)
    {
        if (selectedCount() == 0)
            return false;
        auto next = notes;
        for (auto& n : next)
            if (n.selected)
                n.velocity = juce::jlimit (1, 127, velocity);
        return commit (std::move (next), notes);
    }

    bool PianoRoll::quantize()
    {
        if (notes.empty() || length <= 0)
            return false;
        const double g = gridStep() > 0.0 ? gridStep() : ne::gridFrames (ne::grid16, beat);
        if (g <= 0.0)
            return false;
        const bool all = selectedCount() == 0;
        auto next = notes;
        bool changed = false;
        for (auto& n : next)
        {
            if (! all && ! n.selected)
                continue;
            const long long q = posMod ((long long) std::llround (std::round ((double) n.start / g) * g), length);
            changed = changed || q != n.start;
            n.start = q;
        }
        if (! changed)
        {
            flash ("already on the grid", false);
            return false;
        }
        return commit (std::move (next), notes);
    }

    bool PianoRoll::undo()
    {
        if (undoStack.empty() || ! editable())
            return false;
        auto target = undoStack.back();
        std::vector<ne::Note> v;
        for (const auto& n : target)
            v.push_back ({ n.start, n.length, n.key, n.velocity });
        if (! processor.getLooper().setTrackNotes (track, v))
            return false;
        undoStack.pop_back();
        redoStack.push_back (notes);
        notes.swap (target);
        dirty = true;
        repaint();
        return true;
    }

    bool PianoRoll::redo()
    {
        if (redoStack.empty() || ! editable())
            return false;
        auto target = redoStack.back();
        std::vector<ne::Note> v;
        for (const auto& n : target)
            v.push_back ({ n.start, n.length, n.key, n.velocity });
        if (! processor.getLooper().setTrackNotes (track, v))
            return false;
        redoStack.pop_back();
        undoStack.push_back (notes);
        notes.swap (target);
        dirty = true;
        repaint();
        return true;
    }

    void PianoRoll::setSnap (int g)
    {
        snapGrid = juce::jlimit (0, (int) ne::gridCount - 1, g);
        snapButton->setButtonText ("SNAP " + juce::String (ne::gridName (snapGrid)));
        resized();
    }

    void PianoRoll::showSnapMenu()
    {
        juce::PopupMenu m;
        for (int g = 0; g < (int) ne::gridCount; ++g)
            m.addItem (1 + g, ne::gridName (g), true, g == snapGrid);
        juce::Component::SafePointer<PianoRoll> safe (this);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (snapButton.get()), [safe] (int r)
        {
            if (safe != nullptr && r > 0)
                safe->setSnap (r - 1);
        });
    }

    //==============================================================================
    void PianoRoll::setZoom (double z, double anchorFrame)
    {
        if (length <= 0)
            return;
        zoom = arrange::clampZoom (z, (double) length, (double) juce::jmax (1LL, beat));
        const double newSpan = arrange::spanFor (zoom, (double) length, (double) juce::jmax (1LL, beat));
        start = arrange::zoomAround (start, span, newSpan, anchorFrame, (double) length);
        span = newSpan;
        dirty = true;
        update();
    }

    void PianoRoll::scrollBarMoved (juce::ScrollBar*, double newRangeStart)
    {
        if (std::abs (newRangeStart - start) < 0.5)
            return;
        start = arrange::clampStart (newRangeStart, span, (double) length);
        dirty = true;
        repaint();
    }

    void PianoRoll::timerCallback()
    {
        if (isShowing())
            update();
    }

    void PianoRoll::update()
    {
        auto& lo = processor.getLooper();
        const auto& m = lo.meters;
        const auto relaxed = std::memory_order_relaxed;
        const long long newLength = m.length.load (relaxed), newBar = m.bar.load (relaxed), newBeat = m.beat.load (relaxed);
        if (newLength != length || newBar != bar || newBeat != beat)
        {
            length = newLength;
            bar = newBar;
            beat = newBeat;
            dirty = true;
        }
        pos = m.pos.load (relaxed);
        running = m.running.load (relaxed);
        recording = m.recording.load (relaxed);
        trackRecords = m.tracks[track].pass.load (relaxed) != (int) lp::BarCore::Pass::none;

        const double newSpan = length > 0 ? arrange::spanFor (arrange::clampZoom (zoom, (double) length, (double) juce::jmax (1LL, beat)),
                                                              (double) length, (double) juce::jmax (1LL, beat)) : 1.0;
        if (std::abs (newSpan - span) > 0.5)
        {
            span = newSpan;
            dirty = true;
        }
        const double clamped = length > 0 ? arrange::clampStart (start, span, (double) length) : 0.0;
        if (std::abs (clamped - start) > 0.5)
        {
            start = clamped;
            dirty = true;
        }
        hbar.setRangeLimits (0.0, (double) juce::jmax (1LL, length), juce::dontSendNotification);
        hbar.setCurrentRange (start, span, juce::dontSendNotification);

        // the lane changed under the roll (a take, UNDO from a footswitch, BAND, a refused edit)
        if (drag == Drag::none && ! asking && (laneSignature() != loadedSignature || lo.notesRefused() != refusedSeen))
            reload (true);

        // what the track is
        const auto& tm = m.tracks[track];
        const bool instrument = plainOf (param (processor, lpp::trackParamId (track, lpp::tSrc))) < 0.5f;
        juce::String text = "TRACK " + juce::String (track + 1) + "  " + trackName() + "  -  ";
        bool warn = false;
        if (length <= 0)
            text << "no loop yet";
        else if (trackRecords)
        {
            text << "recording: edit when the take ends";
            warn = true;
        }
        else if (! instrument)
            text << juce::String ((int) notes.size()) << " notes beside the sound (BAND reads them)";
        else if (tm.audio.load (relaxed) && ! tm.notes.load (relaxed))
            text << juce::String ((int) notes.size()) << " notes, recorded sound: an edit makes the track play its notes";
        else
            text << juce::String ((int) notes.size()) << " notes" << (selectedCount() > 0 ? ", " + juce::String (selectedCount()) + " selected" : juce::String());
        if (juce::Time::getMillisecondCounterHiRes() < flashUntil)
        {
            text = flashText;
            warn = flashWarn;
        }
        if (text != status || warn != statusWarn)
        {
            status = text;
            statusWarn = warn;
            repaint (statusArea);
        }
        for (int k = 0; k < 6; ++k)
            trackButtons[k]->setLit (k == track);
        const bool canEdit = editable();
        undoButton->setEnabled (canEdit && ! undoStack.empty());
        redoButton->setEnabled (canEdit && ! redoStack.empty());
        deleteButton->setEnabled (canEdit && selectedCount() > 0);
        quantizeButton->setEnabled (canEdit && ! notes.empty());

        if (dirty)
        {
            repaint();
            lastPlayheadX = xOf ((double) pos);
            return;
        }
        const float px = xOf ((double) pos);
        if (std::abs (px - lastPlayheadX) >= 0.5f)
        {
            const int top = ruler.getY(), h = velArea.getBottom() - top;
            const int w = juce::roundToInt (8.0f * scale) + 6;
            repaint (juce::roundToInt (lastPlayheadX) - w / 2, top, w, h);
            repaint (juce::roundToInt (px) - w / 2, top, w, h);
            lastPlayheadX = px;
        }
    }

    //==============================================================================
    void PianoRoll::renderCache (float ps)
    {
        const int w = juce::jmax (1, (int) std::ceil ((float) getWidth() * ps));
        const int h = juce::jmax (1, (int) std::ceil ((float) getHeight() * ps));
        if (cache.isNull() || cache.getWidth() != w || cache.getHeight() != h)
            cache = juce::Image (juce::Image::RGB, w, h, false);
        cacheScale = ps;
        juce::Graphics g (cache);
        g.addTransform (juce::AffineTransform::scale (ps));
        g.fillAll (colours::bgDeep);
        g.setColour (colours::panel);
        g.fillRect (toolbar);
        g.setColour (colours::panelLo);
        g.fillRect (juce::Rectangle<int> (0, ruler.getY(), getWidth(), rulerH));
        g.setColour (colours::lineSoft);
        g.fillRect (0, toolbar.getBottom() - 1, getWidth(), 1);

        // the rows and the keys
        const int rows = grid.getHeight() / juce::jmax (1, rowH) + 1;
        const auto keyFont = fonts->get (Face::mono, juce::jlimit (8.0f, 12.0f, 9.5f * scale));
        g.saveState();
        g.reduceClipRegion (keysArea.getUnion (grid));
        for (int r = 0; r < rows; ++r)
        {
            const int key = topKey - r;
            if (key < 0)
                break;
            const float y = yOf (key);
            const bool black = isBlackKey (key);
            g.setColour (black ? rowBlack : rowWhite);
            g.fillRect (juce::Rectangle<float> ((float) grid.getX(), y, (float) grid.getWidth(), (float) rowH));
            // the piano: ivory all the way, the black keys shorter, a line between two white keys (E|F, B|C)
            g.setColour (juce::Colour (0xffd8d0c0));
            g.fillRect (juce::Rectangle<float> ((float) keysArea.getX(), y, (float) keysW - 1.0f, (float) rowH));
            if (black)
            {
                g.setColour (juce::Colour (0xff0c0a08));
                g.fillRect (juce::Rectangle<float> ((float) keysArea.getX(), y + 0.5f, ((float) keysW - 1.0f) * 0.62f, (float) rowH - 1.0f));
            }
            else if (key % 12 == 4 || key % 12 == 11)
            {
                g.setColour (juce::Colour (0xff8a8172));
                g.fillRect (juce::Rectangle<float> ((float) keysArea.getX(), y, (float) keysW - 1.0f, 0.75f));
            }
            if (key % 12 == 0)
            {
                g.setColour (colours::lineSoft);
                g.fillRect (juce::Rectangle<float> ((float) grid.getX(), y + (float) rowH - 0.5f, (float) grid.getWidth(), 1.0f));
                g.setColour (juce::Colour (0xff3a3128));
                g.setFont (keyFont);
                g.drawText ("C" + juce::String (key / 12 - 1), juce::Rectangle<float> ((float) keysArea.getX(), y, (float) keysW - 4.0f, (float) rowH),
                            juce::Justification::centredRight, false);
            }
        }
        g.restoreState();
        g.setColour (colours::panelLo);
        g.fillRect (velArea);
        g.setColour (colours::panel);
        g.fillRect (juce::Rectangle<int> (0, velArea.getY(), keysW, velArea.getHeight() + barH));
        g.setFont (fonts->get (Face::labelSemi, juce::jlimit (8.0f, 12.0f, 10.0f * scale), 0.1f));
        g.setColour (colours::dim);
        g.drawText ("VEL", juce::Rectangle<int> (0, velArea.getY(), keysW - 4, velArea.getHeight()), juce::Justification::centredRight, false);

        if (length > 0 && bar > 0 && beat > 0)
        {
            // the lines: SNAP steps (when there is room), beats, bars; the ruler's numbers
            const double pxPerFrame = (double) grid.getWidth() / span;
            const double step = gridStep();
            const auto lines = [&] (double every, juce::Colour c, float thickness, int top, int bottom)
            {
                if (every <= 0.0 || every * pxPerFrame < 5.0)
                    return;
                g.setColour (c);
                for (double f = std::floor (start / every) * every; f <= start + span + 1.0; f += every)
                {
                    if (f < -0.5 || f > (double) length + 0.5)
                        continue;
                    const float x = xOf (f);
                    if (x < (float) grid.getX() - 0.5f || x > (float) grid.getRight() + 0.5f)
                        continue;
                    g.fillRect (juce::Rectangle<float> (x - thickness * 0.5f, (float) top, thickness, (float) (bottom - top)));
                }
            };
            lines (step, gridSub, 1.0f, grid.getY(), velArea.getBottom());
            lines ((double) beat, gridBeat, 1.0f, ruler.getY() + rulerH / 2, velArea.getBottom());
            lines ((double) bar, gridBar, 1.0f, ruler.getY(), velArea.getBottom());
            const double pxPerBar = pxPerFrame * (double) bar;
            int barStep = 1;
            while (pxPerBar * barStep < 28.0 * scale && barStep < 64)
                barStep *= 2;
            g.setFont (fonts->get (Face::monoMedium, juce::jlimit (9.0f, 14.0f, 11.0f * scale)));
            g.setColour (colours::dim);
            for (long long b = juce::jmax (0LL, (long long) std::floor (start / (double) bar)); b * bar < length && (double) (b * bar) <= start + span; b += barStep)
            {
                const float x = xOf ((double) (b * bar));
                if (x >= (float) grid.getX() - 1.0f)
                    g.drawText (juce::String (b + 1), juce::Rectangle<float> (x + 4.0f, (float) ruler.getY(), 60.0f, (float) rulerH),
                                juce::Justification::centredLeft, false);
            }

            // the notes (a note across the loop's end in two parts), then their velocities
            g.saveState();
            g.reduceClipRegion (grid);
            for (const auto& n : notes)
            {
                const float y = yOf (n.key);
                if (y + (float) rowH < (float) grid.getY() || y > (float) grid.getBottom())
                    continue;
                const juce::Colour body = (n.selected ? colours::amberHot : colours::amber).withAlpha (0.45f + 0.55f * (float) n.velocity / 127.0f);
                const auto part = [&] (double f0, double f1)
                {
                    const float x0 = xOf (f0), x1 = xOf (f1);
                    if (x1 < (float) grid.getX() || x0 > (float) grid.getRight())
                        return;
                    const juce::Rectangle<float> r (x0, y + 0.5f, juce::jmax (2.0f, x1 - x0 - 0.5f), (float) rowH - 1.0f);
                    g.setColour (body);
                    g.fillRect (r);
                    g.setColour (n.selected ? juce::Colours::white : colours::amberDim);
                    g.drawRect (r, n.selected ? 1.2f : 0.6f);
                };
                const long long end = n.start + n.length;
                part ((double) n.start, (double) juce::jmin (end, length));
                if (end > length)
                    part (0.0, (double) (end - length));
            }
            g.restoreState();
            g.saveState();
            g.reduceClipRegion (velArea);
            const float stem = juce::jmax (2.0f, 3.0f * scale);
            for (const auto& n : notes)
            {
                const float x = xOf ((double) n.start);
                if (x < (float) velArea.getX() - stem || x > (float) velArea.getRight())
                    continue;
                const float hh = (float) (velArea.getHeight() - 4) * (float) n.velocity / 127.0f;
                g.setColour (n.selected ? colours::amberHot : colours::amber.withAlpha (0.75f));
                g.fillRect (juce::Rectangle<float> (x, (float) velArea.getBottom() - 2.0f - hh, stem, hh));
            }
            g.restoreState();

            // the loop's end
            const float ex = xOf ((double) length);
            if (ex <= (float) grid.getRight())
            {
                g.setColour (colours::amberDim);
                g.fillRect (juce::Rectangle<float> (ex - 1.0f, (float) ruler.getY(), 2.0f, (float) (velArea.getBottom() - ruler.getY())));
            }
        }
        g.setColour (colours::lineSoft);
        g.fillRect (keysW - 1, ruler.getY(), 1, velArea.getBottom() - ruler.getY());
        g.fillRect (0, velArea.getY(), getWidth(), 1);
        dirty = false;
    }

    void PianoRoll::paint (juce::Graphics& g)
    {
        const float ps = physicalScale (g);
        if (dirty || cache.isNull() || ps != cacheScale)
            renderCache (ps);
        g.drawImageTransformed (cache, juce::AffineTransform::scale (1.0f / cacheScale));

        g.setFont (fonts->get (Face::mono, juce::jlimit (9.0f, 14.0f, 11.5f * scale)));
        g.setColour (statusWarn ? colours::warnText : colours::lcdTxt);
        g.drawText (status, statusArea, juce::Justification::centredRight, true);

        if (length <= 0)
        {
            g.setFont (fonts->get (Face::labelSemi, juce::jlimit (10.0f, 18.0f, 14.0f * scale), 0.1f));
            g.setColour (colours::dim);
            g.drawText ("Record a loop first: its notes show here.", grid, juce::Justification::centred, true);
            return;
        }
        if (drag == Drag::band)
        {
            const auto r = juce::Rectangle<float> (bandFrom, bandTo).getIntersection (grid.toFloat());
            g.setColour (colours::teal.withAlpha (0.15f));
            g.fillRect (r);
            g.setColour (colours::teal);
            g.drawRect (r, 1.0f);
        }
        const float x = xOf ((double) pos);
        if (x >= (float) grid.getX() - 1.0f && x <= (float) grid.getRight() + 1.0f)
        {
            const juce::Colour c = recording ? colours::red : (running ? colours::teal : colours::amber);
            g.setColour (c);
            g.fillRect (juce::Rectangle<float> (x - 0.75f, (float) ruler.getY(), 1.5f, (float) (velArea.getBottom() - ruler.getY())));
            juce::Path tri;
            const float ts = 6.0f * scale;
            tri.addTriangle (x - ts, (float) ruler.getY(), x + ts, (float) ruler.getY(), x, (float) ruler.getY() + ts * 1.3f);
            g.fillPath (tri);
        }
    }

    //==============================================================================
    // the mouse and the keys

    int PianoRoll::noteAt (juce::Point<float> p, bool& onRightEdge) const
    {
        onRightEdge = false;
        if (length <= 0 || ! grid.toFloat().contains (p))
            return -1;
        const int key = keyAt (p.y);
        const float edge = juce::jmax (4.0f, 5.0f * scale);
        for (int i = (int) notes.size() - 1; i >= 0; --i)
        {
            const auto& n = notes[(size_t) i];
            if (n.key != key)
                continue;
            const long long end = n.start + n.length;
            const auto inside = [&] (double f0, double f1, bool realEnd)
            {
                const float x0 = xOf (f0), x1 = juce::jmax (x0 + 2.0f, xOf (f1));
                if (p.x < x0 || p.x > x1)
                    return false;
                onRightEdge = realEnd && x1 - x0 > 2.5f * edge && p.x >= x1 - edge;
                return true;
            };
            if (inside ((double) n.start, (double) juce::jmin (end, length), end <= length))
                return i;
            if (end > length && inside (0.0, (double) (end - length), true))
                return i;
        }
        return -1;
    }

    void PianoRoll::locateAt (float x, bool free)
    {
        if (length <= 0)
            return;
        auto& lo = processor.getLooper();
        if (lo.meters.recording.load (std::memory_order_relaxed))
            return;
        const double f = juce::jlimit (0.0, (double) length - 1.0, frameAt (x));
        const long long to = free ? (long long) f : arrange::snapToBeat (f, beat, length);
        if (to == lastLocate)
            return;
        lastLocate = to;
        lo.post (Cmd::locate, -1, to);
    }

    void PianoRoll::mouseDown (const juce::MouseEvent& e)
    {
        grabKeyboardFocus();
        drag = Drag::none;
        dragChanged = false;
        lastLocate = -1;
        const auto p = e.position;
        if (ruler.toFloat().contains (p))
        {
            drag = Drag::locate;
            locateAt (p.x, e.mods.isShiftDown());
            return;
        }
        if (length <= 0 || ! editable())
            return;
        if (velArea.toFloat().contains (p))
        {
            // the note whose stem is nearest (a selected one first)
            int best = -1;
            float bestD = juce::jmax (6.0f, 8.0f * scale);
            for (int i = 0; i < (int) notes.size(); ++i)
            {
                const float d = std::abs (xOf ((double) notes[(size_t) i].start) + 1.5f * scale - p.x) - (notes[(size_t) i].selected ? 0.5f : 0.0f);
                if (d < bestD)
                {
                    bestD = d;
                    best = i;
                }
            }
            if (best < 0)
                return;
            dragBefore = notes;
            if (! notes[(size_t) best].selected)
                select (best, false);
            drag = Drag::velocity;
            mouseDrag (e);
            return;
        }
        if (! grid.toFloat().contains (p))
            return;
        bool edge = false;
        const int i = noteAt (p, edge);
        if (i >= 0)
        {
            if (e.mods.isShiftDown())
            {
                notes[(size_t) i].selected = ! notes[(size_t) i].selected;
                dirty = true;
                repaint();
                if (! notes[(size_t) i].selected)
                    return;
            }
            else if (! notes[(size_t) i].selected)
                select (i, false);
            dragBefore = notes;
            dragNote = i;
            dragFrame = frameAt (p.x);
            dragKey = keyAt (p.y);
            drag = edge ? Drag::resize : Drag::move;
            return;
        }
        if (! e.mods.isShiftDown())
            clearSelection();
        dragBefore = notes;
        drag = Drag::band;
        bandFrom = bandTo = p;
    }

    void PianoRoll::mouseDrag (const juce::MouseEvent& e)
    {
        const auto p = e.position;
        if (drag == Drag::locate)
        {
            locateAt (juce::jlimit ((float) grid.getX(), (float) grid.getRight(), p.x), e.mods.isShiftDown());
            return;
        }
        if (drag == Drag::none || length <= 0)
            return;
        if (drag == Drag::velocity)
        {
            const int v = juce::jlimit (1, 127, juce::roundToInt (127.0f * ((float) velArea.getBottom() - 2.0f - p.y) / (float) juce::jmax (1, velArea.getHeight() - 4)));
            for (auto& n : notes)
                if (n.selected && n.velocity != v)
                {
                    n.velocity = v;
                    dragChanged = true;
                }
        }
        else if (drag == Drag::band)
        {
            bandTo = p;
            const auto r = juce::Rectangle<float> (bandFrom, bandTo);
            for (size_t i = 0; i < notes.size(); ++i)
            {
                auto& n = notes[i];
                const juce::Rectangle<float> nr (xOf ((double) n.start), yOf (n.key), juce::jmax (2.0f, xOf ((double) (n.start + n.length)) - xOf ((double) n.start)), (float) rowH);
                n.selected = (i < dragBefore.size() && dragBefore[i].selected) || r.intersects (nr);
            }
        }
        else if (dragNote >= 0 && dragNote < (int) dragBefore.size())
        {
            const auto& anchor = dragBefore[(size_t) dragNote];
            const double df = frameAt (p.x) - dragFrame;
            if (drag == Drag::move)
            {
                const long long shift = snapFrame ((double) anchor.start + df) - anchor.start;
                const int dk = keyAt (p.y) - dragKey;
                for (size_t i = 0; i < notes.size() && i < dragBefore.size(); ++i)
                    if (dragBefore[i].selected)
                    {
                        notes[i].start = posMod (dragBefore[i].start + shift, length);
                        notes[i].key = juce::jlimit (0, 127, dragBefore[i].key + dk);
                    }
                dragChanged = shift != 0 || dk != 0;
            }
            else
            {
                const long long newEnd = snapFrame ((double) (anchor.start + anchor.length) + df);
                const long long grow = newEnd - (anchor.start + anchor.length);
                for (size_t i = 0; i < notes.size() && i < dragBefore.size(); ++i)
                    if (dragBefore[i].selected)
                        notes[i].length = juce::jlimit (minNoteFrames, length, dragBefore[i].length + grow);
                dragChanged = grow != 0;
            }
        }
        dirty = true;
        repaint();
    }

    void PianoRoll::mouseUp (const juce::MouseEvent&)
    {
        const auto was = drag;
        drag = Drag::none;
        if (was == Drag::move || was == Drag::resize || was == Drag::velocity)
        {
            if (dragChanged)
            {
                if (was == Drag::resize && dragNote >= 0 && dragNote < (int) notes.size())
                    lastLength = notes[(size_t) dragNote].length;
                auto next = notes;
                commit (std::move (next), dragBefore);
            }
        }
        dragNote = -1;
        dragChanged = false;
        dirty = true;
        repaint();
    }

    void PianoRoll::mouseDoubleClick (const juce::MouseEvent& e)
    {
        const auto p = e.position;
        if (length <= 0 || ! grid.toFloat().contains (p) || ! editable())
            return;
        drag = Drag::none;
        bool edge = false;
        const int i = noteAt (p, edge);
        if (i >= 0)
        {
            select (i, false);
            deleteSelected();
            return;
        }
        // a new note on the SNAP line at or before the click
        const double g = gridStep();
        const double f = juce::jlimit (0.0, (double) length - 1.0, frameAt (p.x));
        addNote ((long long) std::llround (g > 0.0 ? std::floor (f / g + 1e-9) * g : f), keyAt (p.y));
    }

    void PianoRoll::mouseMove (const juce::MouseEvent& e)
    {
        bool edge = false;
        const int i = noteAt (e.position, edge);
        setMouseCursor (i >= 0 && edge ? juce::MouseCursor::LeftRightResizeCursor
                                       : (i >= 0 ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor));
    }

    void PianoRoll::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
    {
        if (e.mods.isCtrlDown() || e.mods.isCommandDown())
        {
            const double anchor = grid.contains (e.getPosition()) ? frameAt ((float) e.getPosition().x) : start + 0.5 * span;
            setZoom (zoom * (wheel.deltaY > 0.0f ? 1.25 : 0.8), anchor);
            return;
        }
        if (e.mods.isShiftDown() || std::abs (wheel.deltaX) > std::abs (wheel.deltaY))
        {
            const float d = std::abs (wheel.deltaX) > std::abs (wheel.deltaY) ? wheel.deltaX : wheel.deltaY;
            start = arrange::clampStart (start - (double) d * span * 0.5, span, (double) length);
            dirty = true;
            repaint();
            return;
        }
        // the pitches
        const int rows = juce::jmax (1, grid.getHeight() / juce::jmax (1, rowH));
        const int step = juce::jmax (1, juce::roundToInt (std::abs (wheel.deltaY) * 12.0f));
        topKey = juce::jlimit (juce::jmin (127, rows - 1), 127, topKey + (wheel.deltaY > 0.0f ? step : -step));
        dirty = true;
        repaint();
    }

    bool PianoRoll::keyPressed (const juce::KeyPress& key)
    {
        const auto mods = key.getModifiers();
        const bool ctrl = mods.isCommandDown() || mods.isCtrlDown();
        const int code = key.getKeyCode();
        if (code == juce::KeyPress::escapeKey)
        {
            if (onClose)
                onClose();
            return true;
        }
        if (code == juce::KeyPress::deleteKey || (code == juce::KeyPress::backspaceKey && selectedCount() > 0))
        {
            deleteSelected();
            return true;
        }
        if (ctrl && (code == 'a' || code == 'A'))
        {
            selectAll();
            return true;
        }
        if (ctrl && (code == 'z' || code == 'Z'))
        {
            if (mods.isShiftDown()) redo(); else undo();
            return true;
        }
        if (ctrl && (code == 'y' || code == 'Y'))
        {
            redo();
            return true;
        }
        if (selectedCount() > 0 && ! ctrl)
        {
            const double g = gridStep() > 0.0 ? gridStep() : (double) juce::jmax (1LL, beat) / 4.0;
            if (code == juce::KeyPress::upKey)    { moveSelected (0, mods.isShiftDown() ? 12 : 1); return true; }
            if (code == juce::KeyPress::downKey)  { moveSelected (0, mods.isShiftDown() ? -12 : -1); return true; }
            if (code == juce::KeyPress::leftKey)  { moveSelected (-(long long) std::llround (g), 0); return true; }
            if (code == juce::KeyPress::rightKey) { moveSelected ((long long) std::llround (g), 0); return true; }
        }
        return false;
    }
}
