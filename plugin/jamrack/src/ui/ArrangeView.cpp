#include "ArrangeView.h"

#include "looper/Looper.h"
#include "looper/LooperParams.h"

#include <cmath>

namespace jamrack::ui
{
    namespace
    {
        namespace lp = jamrack::looper;
        namespace lpp = jamrack::looper::params;
        namespace rk = jamrack::rack;
        using Cmd = lp::Looper::Cmd;

        juce::RangedAudioParameter& param (JamRackProcessor& p, const juce::String& id)
        {
            auto* rp = p.apvts.getParameter (id);
            jassert (rp != nullptr);
            return *rp;
        }
        float plainOf (juce::RangedAudioParameter& p) { return p.convertFrom0to1 (p.getValue()); }

        const juce::Colour laneBg (0xff15120f), laneBgArmed (0xff201a12), gridBar (0xff3a3128), gridBeat (0xff241f19);
    }

    //==============================================================================
    /** A small action / mode button of the toolbar (the JAMRACK face, lit when chosen). */
    class ArrangeView::ToolButton final : public juce::TextButton
    {
    public:
        explicit ToolButton (const juce::String& text) : juce::TextButton (text) { setWantsKeyboardFocus (false); }
        void setLit (bool on) { if (on != lit) { lit = on; repaint(); } }
        void paintButton (juce::Graphics& g, bool hover, bool down) override
        {
            const auto r = getLocalBounds().toFloat().reduced (0.5f);
            drawButtonFace (g, r, 4.0f, hover, down, lit);
            g.setFont (getLookAndFeel().getTextButtonFont (*this, getHeight()));
            g.setColour (lit ? colours::amber : (isEnabled() ? colours::txt : colours::dim));
            g.drawText (getButtonText(), r, juce::Justification::centred, false);
        }
        /** The width that fits its text at height h. */
        int widthFor (int h)
        {
            const auto font = getLookAndFeel().getTextButtonFont (*this, h);
            return (int) std::ceil (juce::GlyphArrangement::getStringWidth (font, getButtonText())) + 14;
        }

    private:
        bool lit = false;
    };

    //==============================================================================
    /** The head of a lane: the track number (ARM), REC / DUB / PLAY, M, S; its sound painted. */
    class ArrangeView::LaneHeader final : public juce::Component
    {
    public:
        LaneHeader (JamRackProcessor& p, int t)
            : processor (p), track (t),
              mute (param (p, lpp::trackParamId (t, lpp::tMute)), "M", colours::red),
              solo (param (p, lpp::trackParamId (t, lpp::tSolo)), "S", colours::amber)
        {
            arm.onClick = [this]
            {
                auto& lo = processor.getLooper();
                lo.post (Cmd::arm, lo.getArmed() == track ? -1 : track);
            };
            state.onClick = [this] { processor.getLooper().post (Cmd::rec, track); };
            arm.setTooltip ("ARM track " + juce::String (track + 1) + ": the guitar and the keyboards play its instrument "
                            "(click again: back to the RACK). Keys 1 to 6.");
            state.setTooltip ("REC / DUB / PLAY (Enter for the armed track): a take of LENGTH bars from the next bar line; "
                              "pressed during a take or an overdub: it ends at the next bar line.");
            mute.setTooltip ("MUTE the track.");
            solo.setTooltip ("SOLO: only the soloed tracks are heard.");
            for (juce::Component* c : std::initializer_list<juce::Component*> { &arm, &state, &mute, &solo })
            {
                c->setWantsKeyboardFocus (false);
                addAndMakeVisible (c);
            }
        }

        void layout (float s)
        {
            scale = s;
            const int h = getHeight();
            const int bh = juce::jmax (16, h - 6);
            const int rowH = juce::jmin (bh, juce::roundToInt (26.0f * s));
            const int y = h >= juce::roundToInt (52.0f * s) ? juce::roundToInt (4.0f * s) : (h - rowH) / 2;
            int x = juce::roundToInt (6.0f * s);
            const auto place = [&x, y, rowH, s] (juce::Component& c, float w)
            {
                const int ww = juce::roundToInt (w * s);
                c.setBounds (x, y, ww, rowH);
                x += ww + juce::roundToInt (4.0f * s);
            };
            place (arm, 30.0f);
            place (state, 62.0f);
            place (mute, 24.0f);
            place (solo, 24.0f);
            nameArea = h >= juce::roundToInt (52.0f * s)
                         ? juce::Rectangle<int> (juce::roundToInt (6.0f * s), y + rowH + 2, getWidth() - juce::roundToInt (10.0f * s), h - y - rowH - 4)
                         : juce::Rectangle<int> (x, 0, juce::jmax (0, getWidth() - x - 4), h);
        }

        void refresh (bool blink)
        {
            auto& m = processor.getLooper().meters;
            const auto relaxed = std::memory_order_relaxed;
            const auto& tm = m.tracks[track];
            const bool isArmed = m.armed.load (relaxed) == track;
            const int mode = tm.mode.load (relaxed), pass = tm.pass.load (relaxed);
            const int countIn = isArmed ? m.countInBeats.load (relaxed) : 0;
            arm.set (isArmed, mode == (int) lp::Mode::rec || mode == (int) lp::Mode::dub);
            state.set (mode, pass, countIn, tm.dirty.load (relaxed), blink, m.running.load (relaxed));
            if (isArmed != armed)
            {
                armed = isArmed;
                repaint();
            }
        }

        void setName (const juce::String& n)
        {
            if (n != name)
            {
                name = n;
                repaint();
            }
        }

        void paint (juce::Graphics& g) override
        {
            g.setColour (armed ? laneBgArmed.brighter (0.08f) : colours::panel);
            g.fillRect (getLocalBounds());
            if (armed)
            {
                g.setColour (colours::amber);
                g.fillRect (0, 0, juce::jmax (2, juce::roundToInt (3.0f * scale)), getHeight());
            }
            g.setColour (colours::lineSoft);
            g.fillRect (0, getHeight() - 1, getWidth(), 1);
            if (! nameArea.isEmpty())
            {
                g.setFont (fonts->get (Face::label, juce::jlimit (10.0f, 22.0f, 12.5f * scale)));
                g.setColour (armed ? colours::amberHot : colours::dim);
                g.drawText (name, nameArea, juce::Justification::centredLeft, true);
            }
        }

        void resized() override { layout (scale); }

    private:
        class Arm final : public juce::Button
        {
        public:
            Arm (int t) : juce::Button ("ARM"), track (t) {}
            void set (bool a, bool r) { if (a != armed || r != rec) { armed = a; rec = r; repaint(); } }
            void paintButton (juce::Graphics& g, bool hover, bool down) override
            {
                const auto r = getLocalBounds().toFloat().reduced (0.5f);
                drawButtonFace (g, r, 4.0f, hover, down, armed, rec ? colours::red : colours::amber);
                g.setFont (fonts->get (Face::brandHeavy, juce::jmin (16.0f, r.getHeight() * 0.62f)));
                g.setColour (armed ? (rec ? colours::red : colours::amber) : colours::dim);
                g.drawText (juce::String (track + 1), r, juce::Justification::centred, false);
            }
        private:
            juce::SharedResourcePointer<Fonts> fonts;
            int track;
            bool armed = false, rec = false;
        };

        class State final : public juce::Button
        {
        public:
            State() : juce::Button ("REC") {}
            void set (int m, int p, int c, bool d, bool b, bool r)
            {
                if (m == mode && p == pass && c == count && d == dirty && b == blink && r == running)
                    return;
                mode = m; pass = p; count = c; dirty = d; blink = b; running = r;
                repaint();
            }
            void paintButton (juce::Graphics& g, bool hover, bool down) override
            {
                const auto r = getLocalBounds().toFloat().reduced (0.5f);
                const bool rec = mode == (int) lp::Mode::rec || mode == (int) lp::Mode::dub;
                drawButtonFace (g, r, 4.0f, hover, down, rec && pass == (int) lp::BarCore::Pass::writing, colours::red.darker (0.4f));
                juce::Colour led = colours::ledOff;
                bool lit = false;
                if (count > 0)                                         { led = colours::red; lit = blink; }
                else if (pass == (int) lp::BarCore::Pass::waiting)     { led = mode == (int) lp::Mode::dub ? colours::amber : colours::red; lit = blink; }
                else if (mode == (int) lp::Mode::rec)                  { led = colours::red; lit = true; }
                else if (mode == (int) lp::Mode::dub)                  { led = colours::amber; lit = blink; }
                else if (mode == (int) lp::Mode::play)                 { led = colours::teal; lit = running; }
                const float lr = juce::jmin (4.0f, r.getHeight() * 0.16f);
                drawLed (g, { r.getX() + lr + 5.0f, r.getCentreY() }, lr, led, lit);
                g.setFont (fonts->get (Face::labelSemi, juce::jmin (14.0f, r.getHeight() * 0.56f), 0.1f));
                g.setColour (colours::txt);
                juce::String label = mode == (int) lp::Mode::dub ? "DUB" : (mode == (int) lp::Mode::play ? "PLAY" : "REC");
                if (count > 0)
                    label = "IN " + juce::String (count);
                else if (dirty || pass == (int) lp::BarCore::Pass::waiting)
                    label = "WAIT";
                g.drawText (label, r.withTrimmedLeft (2.0f * lr + 6.0f), juce::Justification::centred, false);
            }
        private:
            juce::SharedResourcePointer<Fonts> fonts;
            int mode = 0, pass = 0, count = 0;
            bool dirty = false, blink = false, running = false;
        };

        JamRackProcessor& processor;
        const int track;
        juce::SharedResourcePointer<Fonts> fonts;
        Arm arm { track };
        State state;
        LatchButton mute, solo;
        juce::String name;
        juce::Rectangle<int> nameArea;
        float scale = 1.0f;
        bool armed = false;
    };

    //==============================================================================
    ArrangeView::ArrangeView (JamRackProcessor& p) : processor (p)
    {
        setOpaque (true);
        pageButton = std::make_unique<ToolButton> ("PAGE");
        centreButton = std::make_unique<ToolButton> ("CENTER");
        manualButton = std::make_unique<ToolButton> ("MANUAL");
        fitButton = std::make_unique<ToolButton> ("FIT");
        zoomOut = std::make_unique<ToolButton> ("-");
        zoomIn = std::make_unique<ToolButton> ("+");
        pageButton->onClick = [this] { setScroll (arrange::Scroll::page); };
        centreButton->onClick = [this] { setScroll (arrange::Scroll::centre); };
        manualButton->onClick = [this] { setScroll (arrange::Scroll::manual); };
        fitButton->onClick = [this] { setZoom (1.0, start + 0.5 * span); };
        zoomOut->onClick = [this] { setZoom (processor.getLooper().uiZoom.load() / 1.5, start + 0.5 * span); };
        zoomIn->onClick = [this] { setZoom (processor.getLooper().uiZoom.load() * 1.5, start + 0.5 * span); };
        pageButton->setTooltip ("PAGE: the view turns a page when the play head reaches its edge.");
        centreButton->setTooltip ("CENTER: the play head stays in the middle, the tracks scroll.");
        manualButton->setTooltip ("MANUAL: the view stays where it is (scroll bar, Shift + wheel).");
        fitButton->setTooltip ("FIT: the whole loop in the view.");
        zoomOut->setTooltip ("Zoom out (Ctrl + mouse wheel).");
        zoomIn->setTooltip ("Zoom in (Ctrl + mouse wheel, around the mouse).");
        notesButton = std::make_unique<ToolButton> ("NOTES");
        notesButton->onClick = [this]
        {
            // the armed track's notes, else the first track that holds notes
            auto& lo = processor.getLooper();
            int k = lo.getArmed();
            for (int i = 0; k < 0 && i < 6; ++i)
                if (lo.lane (i).count.load (std::memory_order_relaxed) > 0)
                    k = i;
            if (onOpenNotes)
                onOpenNotes (juce::jmax (0, k));
        };
        notesButton->setTooltip ("NOTES: the piano roll of the armed track: move, stretch, add, delete and QUANTIZE its notes. "
                                 "A double-click on a lane opens that track's.");
        quantButton = std::make_unique<ToolButton> ("REC Q OFF");
        quantButton->onClick = [this] { showQuantMenu(); };
        quantButton->setTooltip ("REC QUANTIZE: with a grid chosen, a take on an empty instrument track becomes its NOTES, put on the "
                                 "grid when the take ends: the track then plays them through its instrument (no recorded sound; "
                                 "pitch bends are not kept). OFF: the take is the recorded sound.");
        for (auto* b : { pageButton.get(), centreButton.get(), manualButton.get(), fitButton.get(), zoomOut.get(), zoomIn.get(),
                         notesButton.get(), quantButton.get() })
            addAndMakeVisible (*b);
        for (int k = 0; k < 6; ++k)
        {
            headers[k] = std::make_unique<LaneHeader> (p, k);
            addAndMakeVisible (*headers[k]);
        }
        hbar.setAutoHide (false);
        hbar.addListener (this);
        hbar.setColour (juce::ScrollBar::thumbColourId, colours::line.brighter (0.4f));
        addAndMakeVisible (hbar);
        refusedSeen = processor.getLooper().meters.locateRefused.load();
        startTimerHz (60);
    }

    ArrangeView::~ArrangeView()
    {
        stopTimer();
        hbar.removeListener (this);
    }

    int ArrangeView::minimumHeight (float s) noexcept
    {
        return juce::roundToInt ((30.0f + 24.0f + 10.0f) * s) + 6 * juce::roundToInt (34.0f * s) + 8;
    }

    int ArrangeView::maximumHeight (float s) noexcept
    {
        return juce::roundToInt ((30.0f + 24.0f + 10.0f) * s) + 6 * juce::roundToInt (110.0f * s) + 8;
    }

    arrange::Scroll ArrangeView::scrollMode() const noexcept
    {
        return (arrange::Scroll) juce::jlimit (0, 2, processor.getLooper().uiScrollMode.load());
    }

    juce::Rectangle<int> ArrangeView::timelineArea() const noexcept { return lanes; }

    void ArrangeView::setPanelScale (float s)
    {
        if (std::abs (s - scale) < 1e-4f)
            return;
        scale = s;
        resized();
    }

    void ArrangeView::resized()
    {
        auto r = getLocalBounds();
        toolbarH = juce::roundToInt (30.0f * scale);
        rulerH = juce::roundToInt (24.0f * scale);
        barH = juce::jmax (8, juce::roundToInt (10.0f * scale));
        headerW = juce::jmin (juce::roundToInt (200.0f * scale), r.getWidth() / 3);
        toolbar = r.removeFromTop (toolbarH);
        ruler = r.removeFromTop (rulerH).withTrimmedLeft (headerW);
        auto sb = r.removeFromBottom (barH);
        hbar.setBounds (sb.withTrimmedLeft (headerW));
        lanes = r.withTrimmedLeft (headerW);
        laneH = juce::jmax (1, r.getHeight() / 6);
        for (int k = 0; k < 6; ++k)
        {
            headers[k]->setBounds (r.getX(), r.getY() + k * laneH, headerW, laneH);
            headers[k]->layout (scale);
        }
        // the toolbar: scroll modes, then zoom, then the read-out
        const int bh = juce::jmax (16, toolbarH - juce::roundToInt (6.0f * scale));
        const int by = toolbar.getY() + (toolbarH - bh) / 2;
        int x = toolbar.getX() + juce::roundToInt (6.0f * scale);
        for (auto* b : { pageButton.get(), centreButton.get(), manualButton.get(), fitButton.get(), zoomOut.get(), zoomIn.get(),
                         notesButton.get(), quantButton.get() })
        {
            const int w = juce::jmax (b->widthFor (bh), juce::roundToInt (26.0f * scale));
            if (b == fitButton.get() || b == notesButton.get())
                x += juce::roundToInt (12.0f * scale);
            b->setBounds (x, by, w, bh);
            x += w + juce::roundToInt (3.0f * scale);
        }
        readout = juce::Rectangle<int> (x + juce::roundToInt (10.0f * scale), toolbar.getY(),
                                        juce::jmax (0, toolbar.getRight() - x - juce::roundToInt (16.0f * scale)), toolbarH);
        dirty = true;
        repaint();
    }

    //==============================================================================
    void ArrangeView::setScroll (arrange::Scroll mode)
    {
        processor.getLooper().uiScrollMode.store ((int) mode);
        dirty = true;
        update();
    }

    void ArrangeView::setZoom (double zoom, double anchorFrame)
    {
        auto& lo = processor.getLooper();
        const double z = arrange::clampZoom (zoom, (double) length, (double) beat);
        lo.uiZoom.store ((float) z);
        const double newSpan = arrange::spanFor (z, (double) length, (double) beat);
        start = arrange::zoomAround (start, span, newSpan, anchorFrame, (double) length);
        span = newSpan;
        dirty = true;
        update();
    }

    void ArrangeView::scrollBarMoved (juce::ScrollBar*, double newRangeStart)
    {
        if (std::abs (newRangeStart - start) < 0.5)
            return;
        start = arrange::clampStart (newRangeStart, span, (double) length);
        dirty = true;
        repaint();
    }

    float ArrangeView::xOf (double frame) const noexcept
    {
        return (float) lanes.getX() + (float) ((frame - start) / juce::jmax (1.0, span) * (double) lanes.getWidth());
    }

    double ArrangeView::frameAt (float x) const noexcept
    {
        return start + (double) (x - (float) lanes.getX()) / (double) juce::jmax (1, lanes.getWidth()) * span;
    }

    juce::String ArrangeView::laneName (int k) const
    {
        auto& p = processor;
        const bool audioIn = plainOf (param (p, lpp::trackParamId (k, lpp::tSrc))) >= 0.5f;
        if (audioIn)
            return "AUDIO IN (guitar)";
        const int slot = rk::maxModules + k;
        const int engine = juce::jlimit (0, 2, juce::roundToInt (plainOf (p.slotParam (slot, rk::pEngine))));
        const int sp = engine == rk::engineAnalog ? rk::pPreset : (engine == rk::engineGm ? rk::pGmSound : rk::pSfzBank);
        return rk::engineChoices()[engine] + " " + p.slotParam (slot, sp).getCurrentValueAsText();
    }

    juce::uint64 ArrangeView::contentSignature() const
    {
        auto& lo = processor.getLooper();
        const auto& m = lo.meters;
        const auto relaxed = std::memory_order_relaxed;
        juce::uint64 h = 1469598103934665603ull;
        const auto mixIn = [&h] (juce::uint64 v) { h = (h ^ v) * 1099511628211ull; };
        mixIn ((juce::uint64) length);
        mixIn ((juce::uint64) bar);
        mixIn ((juce::uint64) std::llround (start));
        mixIn ((juce::uint64) std::llround (span));
        mixIn ((juce::uint64) (m.armed.load (relaxed) + 2));
        mixIn ((juce::uint64) lo.overviewSerial());
        for (int k = 0; k < 6; ++k)
        {
            const auto& lane = lo.lane (k);
            mixIn ((juce::uint64) lane.count.load (relaxed));
            mixIn ((juce::uint64) lane.generation.load (relaxed));
            mixIn ((juce::uint64) (lane.hiddenLayer.load (relaxed) + 2));
            const auto& tm = m.tracks[k];
            mixIn ((juce::uint64) (tm.mode.load (relaxed) * 4 + tm.pass.load (relaxed)));
            mixIn ((juce::uint64) tm.has.load (relaxed));
            long long ps, pw;
            bool act;
            lo.passProgress (k, ps, pw, act);
            if (act)
                mixIn ((juce::uint64) (pw / 512));
            mixIn ((juce::uint64) (plainOf (param (processor, lpp::trackParamId (k, lpp::tReverse))) >= 0.5f));
            const bool half = plainOf (param (processor, lpp::trackParamId (k, lpp::tHalf))) >= 0.5f;
            mixIn ((juce::uint64) half);
            if (half && length > 0)
                mixIn ((juce::uint64) arrange::halfCycle (tm.readHead.load (relaxed), (double) pos, (double) length, false));
            mixIn ((juce::uint64) (plainOf (param (processor, lpp::trackParamId (k, lpp::tSrc))) >= 0.5f));
        }
        return h;
    }

    void ArrangeView::refreshNow()
    {
        dirty = true;
        update();
    }

    void ArrangeView::timerCallback()
    {
        if (isShowing())            // the RACK tab shown: nothing to do
            update();
    }

    void ArrangeView::update()
    {
        auto& lo = processor.getLooper();
        const auto& m = lo.meters;
        const auto relaxed = std::memory_order_relaxed;
        const long long newLength = m.length.load (relaxed);
        const long long newBar = m.bar.load (relaxed), newBeat = m.beat.load (relaxed);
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

        // the view: the zoom, then the follow
        const double z = arrange::clampZoom (lo.uiZoom.load(), (double) length, (double) beat);
        const double newSpan = length > 0 ? arrange::spanFor (z, (double) length, (double) beat) : 1.0;
        if (std::abs (newSpan - span) > 0.5)
        {
            start = arrange::zoomAround (start, span, newSpan, start + 0.5 * span, (double) length);
            span = newSpan;
            dirty = true;
        }
        const double newStart = length > 0 ? arrange::followStart (scrollMode(), (double) pos, start, span, (double) length) : 0.0;
        if (std::abs (newStart - start) > 0.5)
        {
            start = newStart;
            dirty = true;
        }
        hbar.setRangeLimits (0.0, (double) juce::jmax (1LL, length), juce::dontSendNotification);
        hbar.setCurrentRange (start, span, juce::dontSendNotification);
        if (const int q = lo.noteSettings.recQuantize.load (relaxed); q != shownQuant)
        {
            shownQuant = q;
            quantButton->setButtonText ("REC Q " + juce::String (lp::noteedit::gridName (q)));
            quantButton->setLit (q != lp::noteedit::gridOff);
            resized();
        }
        pageButton->setLit (scrollMode() == arrange::Scroll::page);
        centreButton->setLit (scrollMode() == arrange::Scroll::centre);
        manualButton->setLit (scrollMode() == arrange::Scroll::manual);

        const bool blink = (juce::Time::getMillisecondCounter() / 270) % 2 == 0;
        for (int k = 0; k < 6; ++k)
        {
            headers[k]->refresh (blink);
            headers[k]->setName (laneName (k));
        }

        // the read-out: bar . beat of the play head, the loop
        juce::String text;
        if (length > 0 && bar > 0 && beat > 0)
        {
            const long long b = pos / bar, bt = (pos % bar) / beat;
            const double rate = m.sampleRate.load (relaxed);
            text << "BAR " << (b + 1) << "." << (bt + 1) << "  /  " << (length / bar) << " bars, "
                 << juce::String ((double) length / juce::jmax (1.0, rate), 1) << " s";
        }
        else
        {
            text = m.memoryPending.load (relaxed) ? "making the loop memory..." : "no loop memory";
        }
        if (text != readoutText)
        {
            readoutText = text;
            repaint (readout);
        }

        // a jump refused (a track records): said on the ruler for 1.5 s
        const int refused = m.locateRefused.load (relaxed);
        if (refused != refusedSeen)
        {
            refusedSeen = refused;
            refusedUntil = juce::Time::getMillisecondCounterHiRes() + 1500.0;
            repaint (ruler);
        }

        const auto sig = contentSignature();
        const double now = juce::Time::getMillisecondCounterHiRes();
        if (sig != cacheSignature && now - lastRender > (recording ? 50.0 : 16.0))
            dirty = true;
        if (dirty)
        {
            repaint();
            lastPlayheadX = xOf ((double) pos);
            return;
        }
        const float px = xOf ((double) pos);
        if (std::abs (px - lastPlayheadX) >= 0.5f)
        {
            const int top = ruler.getY(), h = lanes.getBottom() - top;
            const int w = juce::roundToInt (8.0f * scale) + 6;
            repaint (juce::roundToInt (lastPlayheadX) - w / 2, top, w, h);
            repaint (juce::roundToInt (px) - w / 2, top, w, h);
            lastPlayheadX = px;
        }
        if (now < refusedUntil + 100.0 && now > refusedUntil)
            repaint (ruler);
    }

    //==============================================================================
    void ArrangeView::renderCache (float ps)
    {
        const int w = juce::jmax (1, (int) std::ceil ((float) getWidth() * ps));
        const int h = juce::jmax (1, (int) std::ceil ((float) getHeight() * ps));
        if (cache.isNull() || cache.getWidth() != w || cache.getHeight() != h)
            cache = juce::Image (juce::Image::RGB, w, h, false);
        cacheScale = ps;
        juce::Graphics g (cache);
        g.addTransform (juce::AffineTransform::scale (ps));
        g.fillAll (colours::bgDeep);
        // toolbar and ruler backgrounds
        g.setColour (colours::panel);
        g.fillRect (toolbar);
        g.setColour (colours::panelLo);
        g.fillRect (juce::Rectangle<int> (0, ruler.getY(), getWidth(), rulerH));
        g.setColour (colours::lineSoft);
        g.fillRect (0, toolbar.getBottom() - 1, getWidth(), 1);

        if (length > 0 && bar > 0 && beat > 0)
        {
            // the ruler: bars (numbered when there is room) and beats
            const double pxPerBar = (double) lanes.getWidth() * (double) bar / span;
            const double pxPerBeat = pxPerBar * (double) beat / (double) bar;
            int barStep = 1;
            while (pxPerBar * barStep < 28.0 * scale && barStep < 64)
                barStep *= 2;
            const auto labelFont = fonts->get (Face::monoMedium, juce::jlimit (9.0f, 14.0f, 11.0f * scale));
            g.setFont (labelFont);
            const long long firstBar = (long long) std::floor (start / (double) bar);
            const long long lastBar = (long long) std::ceil ((start + span) / (double) bar);
            for (long long b = juce::jmax (0LL, firstBar); b <= lastBar && b * bar <= length; ++b)
            {
                const float x = xOf ((double) (b * bar));
                if (x < (float) lanes.getX() - 1.0f || x > (float) lanes.getRight() + 1.0f)
                    continue;
                const bool numbered = b % barStep == 0;
                g.setColour (numbered ? colours::dim : colours::line);
                g.fillRect (juce::Rectangle<float> (x, (float) ruler.getY() + (numbered ? 2.0f : (float) rulerH * 0.5f), 1.0f,
                                                    numbered ? (float) rulerH - 2.0f : (float) rulerH * 0.5f));
                // the bar line across the lanes
                g.setColour (gridBar);
                g.fillRect (juce::Rectangle<float> (x, (float) lanes.getY(), 1.0f, (float) lanes.getHeight()));
                if (numbered && b * bar < length)
                {
                    g.setColour (colours::txt.withAlpha (0.85f));
                    g.drawText (juce::String (b + 1), juce::Rectangle<float> (x + 3.0f, (float) ruler.getY(), 40.0f * scale, (float) rulerH),
                                juce::Justification::centredLeft, false);
                }
                if (pxPerBeat >= 6.0)
                    for (long long bt = 1; bt < bar / beat; ++bt)
                    {
                        const float bx = xOf ((double) (b * bar + bt * beat));
                        if (bx < (float) lanes.getX() || bx > (float) lanes.getRight() || b * bar + bt * beat >= length)
                            continue;
                        g.setColour (colours::lineSoft);
                        g.fillRect (juce::Rectangle<float> (bx, (float) ruler.getBottom() - (float) rulerH * 0.3f, 1.0f, (float) rulerH * 0.3f));
                        g.setColour (gridBeat);
                        g.fillRect (juce::Rectangle<float> (bx, (float) lanes.getY(), 1.0f, (float) lanes.getHeight()));
                    }
            }
        }

        for (int k = 0; k < 6; ++k)
        {
            const auto area = juce::Rectangle<float> ((float) lanes.getX(), (float) (lanes.getY() + k * laneH),
                                                      (float) lanes.getWidth(), (float) laneH);
            drawLane (g, k, area);
            g.setColour (colours::lineSoft);
            g.fillRect (juce::Rectangle<float> (area.getX(), area.getBottom() - 1.0f, area.getWidth(), 1.0f));
        }
        // the loop's end
        if (length > 0)
        {
            const float ex = xOf ((double) length);
            if (ex <= (float) lanes.getRight())
            {
                g.setColour (colours::amberDim);
                g.fillRect (juce::Rectangle<float> (ex - 1.0f, (float) ruler.getY(), 2.0f, (float) (lanes.getBottom() - ruler.getY())));
            }
        }
        cacheSignature = contentSignature();
        dirty = false;
        lastRender = juce::Time::getMillisecondCounterHiRes();
    }

    void ArrangeView::drawLane (juce::Graphics& g, int k, juce::Rectangle<float> area)
    {
        auto& lo = processor.getLooper();
        const auto& m = lo.meters;
        const auto relaxed = std::memory_order_relaxed;
        const bool armed = m.armed.load (relaxed) == k;
        const auto& tm = m.tracks[k];
        // the background: the armed lane warmer (drawn translucent over the grid)
        g.setColour ((armed ? laneBgArmed : laneBg).withAlpha (0.55f));
        g.fillRect (area);
        if (length <= 0)
            return;
        const auto clip = area.reduced (0.0f, 2.0f);
        g.saveState();
        g.reduceClipRegion (clip.toNearestInt());

        // the pass being recorded, as it grows
        long long ps = 0, pw = 0;
        bool active = false;
        lo.passProgress (k, ps, pw, active);
        if (active && pw > 0)
        {
            g.setColour (colours::red.withAlpha (0.16f));
            const long long a = ps % length, n = juce::jmin (pw, length);
            const auto fillSpan = [&] (double f0, double f1)
            {
                const float x0 = juce::jmax (area.getX(), xOf (f0)), x1 = juce::jmin (area.getRight(), xOf (f1));
                if (x1 > x0)
                    g.fillRect (juce::Rectangle<float> (x0, clip.getY(), x1 - x0, clip.getHeight()));
            };
            fillSpan ((double) a, (double) juce::jmin (length, a + n));
            if (a + n > length)
                fillSpan (0.0, (double) (a + n - length));
        }

        const bool reverse = plainOf (param (processor, lpp::trackParamId (k, lpp::tReverse))) >= 0.5f;
        const bool half = plainOf (param (processor, lpp::trackParamId (k, lpp::tHalf))) >= 0.5f;
        const int cycle = half ? arrange::halfCycle (tm.readHead.load (relaxed), (double) pos, (double) length, reverse) : 0;
        const bool audioIn = plainOf (param (processor, lpp::trackParamId (k, lpp::tSrc))) >= 0.5f;
        const auto& lane = lo.lane (k);
        const int count = lane.count.load (std::memory_order_acquire);
        const int hidden = lane.hiddenLayer.load (relaxed);

        if (audioIn || count == 0)
        {
            // the waveform (AUDIO IN; an instrument track recorded without notes too)
            if (! tm.has.load (relaxed) && ! active)
            {
                g.restoreState();
                return;
            }
            const int bins = lo.overviewBins();
            float peak = 0.0f;
            for (int b = 0; b < bins; ++b)
            {
                float lo2, hi2;
                lo.readOverview (k, b, lo2, hi2);
                peak = juce::jmax (peak, -lo2, hi2);
            }
            const float gain = peak > 0.0f ? juce::jlimit (1.0f, 8.0f, 0.9f / peak) : 1.0f;
            const float mid = clip.getCentreY(), half2 = clip.getHeight() * 0.5f;
            g.setColour ((audioIn ? colours::teal : colours::amber).withAlpha (0.8f));
            const int x0 = (int) std::floor (area.getX()), x1 = (int) std::ceil (area.getRight());
            for (int x = x0; x < x1; ++x)
            {
                const double t0 = frameAt ((float) x), t1 = frameAt ((float) x + 1.0f);
                if (t1 <= 0.0 || t0 >= (double) length)
                    continue;
                double f0 = arrange::bufferFrameAt (juce::jmax (0.0, t0), (double) length, reverse, half, cycle);
                double f1 = arrange::bufferFrameAt (juce::jmin ((double) length, t1), (double) length, reverse, half, cycle);
                if (f1 < f0)
                    std::swap (f0, f1);
                const int b0 = (int) (f0 / lp::Looper::overviewBinFrames);
                const int b1 = juce::jmax (b0, (int) (f1 / lp::Looper::overviewBinFrames));
                float vlo = 0.0f, vhi = 0.0f;
                for (int b = b0; b <= b1 && b < bins; ++b)
                {
                    float l2, h2;
                    lo.readOverview (k, b, l2, h2);
                    vlo = juce::jmin (vlo, l2);
                    vhi = juce::jmax (vhi, h2);
                }
                const float top = mid - juce::jmin (1.0f, vhi * gain) * half2, bottom = mid - juce::jmax (-1.0f, vlo * gain) * half2;
                g.fillRect (juce::Rectangle<float> ((float) x, top, 1.0f, juce::jmax (1.0f, bottom - top)));
            }
            g.restoreState();
            return;
        }

        // the notes: the pitch range of the lane (all its notes, so that it does not jump)
        int lowKey = 127, highKey = 0;
        for (int i = 0; i < count; ++i)
        {
            const auto wd = lane.entries[i].word.load (relaxed);
            if (lp::MidiLane::kindOf (wd) != lp::MidiLane::note || lp::MidiLane::layerOf (wd) == hidden)
                continue;
            lowKey = juce::jmin (lowKey, lp::MidiLane::keyOf (wd));
            highKey = juce::jmax (highKey, lp::MidiLane::keyOf (wd));
        }
        if (lowKey > highKey)
        {
            g.restoreState();
            return;
        }
        lowKey = juce::jmax (0, lowKey - 1);
        highKey = juce::jmin (127, highKey + 1);
        if (highKey - lowKey < 11)
        {
            const int grow = (11 - (highKey - lowKey) + 1) / 2;
            lowKey = juce::jmax (0, lowKey - grow);
            highKey = juce::jmin (127, highKey + grow);
        }
        const float rowH = clip.getHeight() / (float) (highKey - lowKey + 1);
        const long long writeHead = active ? (ps + pw) % length : 0;
        const juce::Colour noteColour = armed ? colours::amber : colours::amberHot.interpolatedWith (colours::teal, 0.35f);
        for (int i = 0; i < count; ++i)
        {
            const auto wd = lane.entries[i].word.load (relaxed);
            if (lp::MidiLane::kindOf (wd) != lp::MidiLane::note || lp::MidiLane::layerOf (wd) == hidden)
                continue;
            const long long s = lp::MidiLane::startOf (wd);
            long long len = lane.entries[i].length.load (relaxed);
            if (len < 0)
            {
                len = active ? ((writeHead - s) % length + length) % length : 0;
                if (len == 0)
                    len = 1;
            }
            double spans[4][2];
            const int n = arrange::playbackSpans ((double) s, (double) (s + len), (double) length, reverse, half, cycle, spans);
            const int key = lp::MidiLane::keyOf (wd), vel = lp::MidiLane::velocityOf (wd);
            const float y = clip.getBottom() - (float) (key - lowKey + 1) * rowH;
            g.setColour (noteColour.withAlpha (0.3f + 0.7f * (float) vel / 127.0f));
            for (int p = 0; p < n; ++p)
            {
                const float x0 = xOf (spans[p][0]), x1 = xOf (spans[p][1]);
                if (x1 < area.getX() || x0 > area.getRight())
                    continue;
                g.fillRect (juce::Rectangle<float> (x0, y, juce::jmax (1.5f, x1 - x0), juce::jmax (1.5f, rowH - 0.5f)));
            }
        }
        g.restoreState();
    }

    void ArrangeView::paint (juce::Graphics& g)
    {
        const float ps = physicalScale (g);
        if (dirty || cache.isNull() || ps != cacheScale)
            renderCache (ps);
        g.drawImageTransformed (cache, juce::AffineTransform::scale (1.0f / cacheScale));

        // the read-out
        g.setFont (fonts->get (Face::monoMedium, juce::jlimit (9.0f, 15.0f, 12.0f * scale)));
        g.setColour (colours::lcdTxt);
        g.drawText (readoutText, readout, juce::Justification::centredRight, true);

        if (length <= 0)
            return;
        // the play head
        const float x = xOf ((double) pos);
        if (x >= (float) lanes.getX() - 1.0f && x <= (float) lanes.getRight() + 1.0f)
        {
            const juce::Colour c = recording ? colours::red : (running ? colours::teal : colours::amber);
            g.setColour (c);
            g.fillRect (juce::Rectangle<float> (x - 0.75f, (float) ruler.getY(), 1.5f, (float) (lanes.getBottom() - ruler.getY())));
            juce::Path tri;
            const float ts = 6.0f * scale;
            tri.addTriangle (x - ts, (float) ruler.getY(), x + ts, (float) ruler.getY(), x, (float) ruler.getY() + ts * 1.3f);
            g.fillPath (tri);
        }
        if (juce::Time::getMillisecondCounterHiRes() < refusedUntil)
        {
            g.setFont (fonts->get (Face::labelSemi, juce::jlimit (10.0f, 15.0f, 12.0f * scale), 0.1f));
            g.setColour (colours::warnText);
            g.drawText ("the play head stays put while a track records", ruler.reduced (8, 0), juce::Justification::centredRight, true);
        }
    }

    //==============================================================================
    void ArrangeView::locateAt (float x, bool free)
    {
        if (length <= 0)
            return;
        auto& lo = processor.getLooper();
        if (lo.meters.recording.load (std::memory_order_relaxed))
        {
            refusedUntil = juce::Time::getMillisecondCounterHiRes() + 1500.0;
            repaint (ruler);
            return;
        }
        const double f = juce::jlimit (0.0, (double) length - 1.0, frameAt (x));
        const long long to = free ? (long long) f : arrange::snapToBeat (f, beat, length);
        if (to == lastLocate)
            return;
        lastLocate = to;
        lo.post (Cmd::locate, -1, to);
    }

    void ArrangeView::mouseDown (const juce::MouseEvent& e)
    {
        lastLocate = -1;
        dragging = false;
        const auto p = e.getPosition();
        if (ruler.contains (p) || (lanes.contains (p) && e.mods.isAltDown()))
        {
            dragging = true;
            locateAt ((float) p.x, e.mods.isShiftDown());
        }
    }

    void ArrangeView::mouseDrag (const juce::MouseEvent& e)
    {
        if (dragging)
            locateAt ((float) juce::jlimit (lanes.getX(), lanes.getRight(), e.getPosition().x), e.mods.isShiftDown());
    }

    void ArrangeView::mouseUp (const juce::MouseEvent&) { dragging = false; }

    void ArrangeView::mouseDoubleClick (const juce::MouseEvent& e)
    {
        // a lane: its piano roll
        const auto p = e.getPosition();
        if (lanes.contains (p) && ! e.mods.isAltDown() && laneH > 0 && onOpenNotes)
            onOpenNotes (juce::jlimit (0, 5, (p.y - lanes.getY()) / laneH));
    }

    void ArrangeView::showQuantMenu()
    {
        juce::PopupMenu m;
        const int now = processor.getLooper().noteSettings.recQuantize.load();
        for (int g = 0; g < (int) lp::noteedit::gridCount; ++g)
            m.addItem (1 + g, g == 0 ? juce::String ("OFF (the take is the recorded sound)") : juce::String (lp::noteedit::gridName (g)), true, g == now);
        juce::Component::SafePointer<ArrangeView> safe (this);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (quantButton.get()), [safe] (int r)
        {
            if (safe != nullptr && r > 0)
                safe->processor.getLooper().noteSettings.recQuantize.store (r - 1);
        });
    }

    void ArrangeView::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
    {
        if (e.mods.isCtrlDown() || e.mods.isCommandDown())
        {
            const double anchor = lanes.contains (e.getPosition()) ? frameAt ((float) e.getPosition().x) : start + 0.5 * span;
            setZoom (processor.getLooper().uiZoom.load() * (wheel.deltaY > 0.0f ? 1.25 : 0.8), anchor);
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
        juce::Component::mouseWheelMove (e, wheel);       // the window scrolls
    }
}
