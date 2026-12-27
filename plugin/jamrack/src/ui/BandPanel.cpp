#include "BandPanel.h"

#include "looper/Band.h"
#include "looper/Chords.h"

namespace jamrack::ui
{
    namespace
    {
        namespace lp = jamrack::looper;
        constexpr int margin = 28;
        constexpr int titleY = 8, titleH = 14;
        constexpr int rowY = 26, rowH = 26;
        constexpr int lineY = 56;

        juce::String trackName (int k) { return k < 0 ? juce::String ("OFF") : "TRACK " + juce::String (k + 1); }

        void drawPlate (juce::Graphics& g, juce::Rectangle<float> all)
        {
            const auto plate = all.reduced (2.0f);
            const float cr = 10.0f;
            g.setColour (juce::Colours::black.withAlpha (0.5f));
            g.fillRoundedRectangle (plate.translated (0.0f, 1.5f), cr);
            g.setGradientFill (juce::ColourGradient (colours::panelHi, 0.0f, plate.getY(), colours::panel, 0.0f, plate.getBottom(), false));
            g.fillRoundedRectangle (plate, cr);
            g.setColour (colours::line);
            g.drawRoundedRectangle (plate.reduced (0.5f), cr, 1.0f);
        }
    }

    BandPanel::BandPanel (JamRackProcessor& p) : processor (p)
    {
        setOpaque (true);
        for (juce::TextButton* b : { &chordTrack, &style, &intensity, &bassTrack, &drumTrack, &autoButton, &generateButton, &clearButton })
        {
            b->setWantsKeyboardFocus (false);
            addAndMakeVisible (b);
        }
        generateButton.setColour (juce::TextButton::buttonColourId, colours::amberDim);
        chordTrack.setTooltip ("CHORDS FROM: the track whose notes give the chords (AUTO: the one with the most notes). Record the "
                               "progression there first: the guitar through POLY, or the keyboard; on an AUDIO IN track the notes "
                               "are kept beside the audio.");
        style.setTooltip ("STYLE of the bass and drums: ROCK, POP, FUNK, SHUFFLE (swung blues), BALLAD, BOSSA.");
        intensity.setTooltip ("INTENSITY 1 to 3: how busy the parts are.");
        bassTrack.setTooltip ("The track that plays the BASS (its instrument; OFF: no bass). It must be empty: the part is notes, not audio.");
        drumTrack.setTooltip ("The track that plays the DRUMS (its instrument: the 808 kit or a GM drum kit; OFF: no drums). It must be empty.");
        generateButton.setTooltip ("GENERATE: read the chords, write the bass and drums for the whole loop and play them with the loop. "
                                   "Press again for another take.");
        clearButton.setTooltip ("CLEAR BAND: drop the bass and drum parts (the tracks go back to empty).");
        autoButton.setTooltip ("AUTO: the band starts by itself when the chord take ends (its LENGTH bars recorded, or REC pressed "
                               "again), without touching GENERATE. Only when no band plays yet: CLEAR, or GENERATE, for another one.");
        autoButton.setClickingTogglesState (true);
        autoButton.setColour (juce::TextButton::buttonOnColourId, colours::amber);
        autoButton.setColour (juce::TextButton::textColourOnId, colours::bgDeep);

        auto& bs = processor.getLooper().bandSettings;
        chordTrack.onClick = [this, &bs]
        {
            juce::PopupMenu m;
            m.addItem (1, "AUTO (the track with the most notes)", true, bs.chordTrack.load() < 0);
            for (int k = 0; k < lp::numTracks; ++k)
                m.addItem (10 + k, trackName (k), true, bs.chordTrack.load() == k);
            juce::Component::SafePointer<BandPanel> safe (this);
            m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&chordTrack), [safe, &bs] (int r)
            {
                if (safe == nullptr || r == 0) return;
                bs.chordTrack.store (r == 1 ? -1 : r - 10);
                safe->updateLabels();
            });
        };
        style.onClick = [this, &bs]
        {
            juce::PopupMenu m;
            for (int s = 0; s < (int) lp::band::Style::count; ++s)
                m.addItem (1 + s, lp::band::styleName ((lp::band::Style) s), true, bs.style.load() == s);
            juce::Component::SafePointer<BandPanel> safe (this);
            m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&style), [safe, &bs] (int r)
            {
                if (safe == nullptr || r == 0) return;
                bs.style.store (r - 1);
                safe->updateLabels();
            });
        };
        intensity.onClick = [this, &bs]
        {
            bs.intensity.store (bs.intensity.load() % 3 + 1);
            updateLabels();
        };
        const auto trackMenu = [this] (juce::TextButton& button, std::atomic<int>& target)
        {
            juce::PopupMenu m;
            m.addItem (1, "OFF", true, target.load() < 0);
            for (int k = 0; k < lp::numTracks; ++k)
                m.addItem (10 + k, trackName (k), true, target.load() == k);
            juce::Component::SafePointer<BandPanel> safe (this);
            m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&button), [safe, &target] (int r)
            {
                if (safe == nullptr || r == 0) return;
                target.store (r == 1 ? -1 : r - 10);
                safe->updateLabels();
            });
        };
        bassTrack.onClick = [this, trackMenu, &bs] { trackMenu (bassTrack, bs.bassTrack); };
        drumTrack.onClick = [this, trackMenu, &bs] { trackMenu (drumTrack, bs.drumTrack); };
        autoButton.onClick = [this, &bs]
        {
            bs.autoStart.store (autoButton.getToggleState());
            shownAuto = autoButton.getToggleState();
            status = shownAuto ? "AUTO: the band starts when the chord take ends." : "Record the chords on a track, then GENERATE.";
            statusWarn = false;
            repaint();
        };
        generateButton.onClick = [this] { generate(); };
        clearButton.onClick = [this] { clearParts(); };
        shownAuto = bs.autoStart.load();
        autoButton.setToggleState (shownAuto, juce::dontSendNotification);
        shownReport = processor.getLooper().bandReportSerial();
        status = shownAuto ? "AUTO: the band starts when the chord take ends." : "Record the chords on a track, then GENERATE.";
        updateLabels();
    }

    void BandPanel::updateLabels()
    {
        auto& bs = processor.getLooper().bandSettings;
        chordTrack.setButtonText ("CHORDS: " + (bs.chordTrack.load() < 0 ? juce::String ("AUTO") : trackName (bs.chordTrack.load())));
        style.setButtonText (lp::band::styleName ((lp::band::Style) juce::jlimit (0, (int) lp::band::Style::count - 1, bs.style.load())));
        intensity.setButtonText ("INTENSITY " + juce::String (bs.intensity.load()));
        bassTrack.setButtonText ("BASS: " + trackName (bs.bassTrack.load()));
        drumTrack.setButtonText ("DRUMS: " + trackName (bs.drumTrack.load()));
        repaint();
    }

    void BandPanel::resized()
    {
        int x = 82;
        const auto place = [&x] (juce::Component& c, int w) { c.setBounds (x, rowY, w, rowH); x += w + 8; };
        place (chordTrack, 128);
        place (style, 96);
        place (intensity, 104);
        place (bassTrack, 118);
        place (drumTrack, 124);
        place (autoButton, 62);
        place (generateButton, 100);
        place (clearButton, 62);
    }

    void BandPanel::paint (juce::Graphics& g)
    {
        using namespace colours;
        g.fillAll (bg);
        drawPlate (g, getLocalBounds().toFloat());
        g.setFont (fonts->get (Face::labelSemi, 12.0f, 0.2f));
        g.setColour (dim);
        g.drawText ("CHORDS FROM A TRACK'S NOTES  >  BASS + DRUMS", juce::Rectangle<int> (margin, titleY, 400, titleH),
                    juce::Justification::centredLeft, false);
        g.setFont (fonts->get (Face::labelSemi, 14.0f, 0.1f));
        g.setColour (amber);
        g.drawText ("BAND", juce::Rectangle<int> (margin, rowY, 52, rowH), juce::Justification::centredLeft, false);
        g.setFont (fonts->get (Face::mono, 11.5f));
        g.setColour (chordLine.isEmpty() ? dim : lcdTxt);
        g.drawText (chordLine.isEmpty() ? juce::String ("chords: -") : "chords: " + chordLine,
                    juce::Rectangle<int> (margin, lineY, 470, 16), juce::Justification::centredLeft, true);
        g.setColour (statusWarn ? warnText : dim);
        g.drawText (status, juce::Rectangle<int> (510, lineY, getWidth() - 510 - margin, 16), juce::Justification::centredRight, true);
    }

    void BandPanel::showReport()
    {
        const auto r = processor.getLooper().bandReport();
        shownReport = r.serial;
        status = r.status;
        chordLine = r.chords;
        statusWarn = r.warning;
        repaint();
    }

    void BandPanel::refresh()
    {
        auto& lo = processor.getLooper();
        if (lo.bandReportSerial() != shownReport)
            showReport();                       // AUTO generated (the worker), or another panel did
        if (const bool on = lo.bandSettings.autoStart.load(); on != shownAuto)
        {
            shownAuto = on;                     // the state restored
            autoButton.setToggleState (on, juce::dontSendNotification);
        }
        bool changed = false;
        for (int k = 0; k < lp::numTracks; ++k)
        {
            const bool gen = lo.isGenerated (k);
            if (gen != shownGenerated[k]) { shownGenerated[k] = gen; changed = true; }
        }
        if (changed)
        {
            bool any = false;
            for (bool gen : shownGenerated) any = any || gen;
            clearButton.setEnabled (any);
            if (! any && chordLine.isNotEmpty())
            {
                chordLine.clear();
                repaint();
            }
        }
    }

    bool BandPanel::generate()
    {
        const bool ok = processor.getLooper().generateBand();
        showReport();
        return ok;
    }

    void BandPanel::clearParts()
    {
        processor.getLooper().clearBand();
        showReport();
    }
}
