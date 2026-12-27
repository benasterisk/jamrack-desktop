#include "CalibrationDialog.h"

#include "ui/JamrackLookAndFeel.h"

#include <cmath>

namespace jamrack::ui
{
    namespace
    {
        using midpluck::poly::PluckCapture;
        using midpluck::poly::PluckError;
        using midpluck::poly::PluckResult;
        constexpr int OPEN_MIDI[6] = { 40, 45, 50, 55, 59, 64 };    // bank.h OPEN_MIDI, string 0 = low E

        juce::String noteName (int midi)
        {
            static const char* const names[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
            const int m = juce::jlimit (0, 127, midi);
            return juce::String (names[m % 12]) + juce::String (m / 12 - 1);
        }

        juce::String fmtB (double b)
        {
            if (! (b > 0)) return "0";
            const int e = (int) std::floor (std::log10 (b));
            const double m = b / std::pow (10.0, e);
            return juce::String (m, 2) + juce::String (juce::CharPointer_UTF8 ("\xc2\xb7" "10^")) + juce::String (e);
        }

        juce::String fmtCents (double c)
        {
            const int r = juce::roundToInt (c);
            return (r >= 0 ? "+" : "") + juce::String (r);
        }

        const juce::Colour background (0xff1b1713);
    }

    CalibrationDialog::CalibrationDialog (JamRackProcessor& p, std::function<void (const juce::String&)> saved)
        : processor (p), onSaved (std::move (saved))
    {
        block.resize (8192);
        setSize (width, height);
        for (auto* l : { &intro, &title, &status, &hint, &summary, &nameLabel })
        {
            l->setJustificationType (juce::Justification::centredLeft);
            l->setColour (juce::Label::textColourId, colours::txt);
            addAndMakeVisible (l);
        }
        intro.setText ("The POLY engine ships with a generic guitar bank. Calibrating measures YOUR guitar: "
                       "play each string once, open, when asked (then, if you like, at the 12th fret). "
                       "Keep the other strings quiet; the guitar must reach the audio input.",
                       juce::dontSendNotification);
        intro.setJustificationType (juce::Justification::topLeft);
        title.setFont (juce::FontOptions (20.0f, juce::Font::bold));
        status.setFont (juce::FontOptions (15.0f));
        hint.setFont (juce::FontOptions (13.0f));
        hint.setColour (juce::Label::textColourId, colours::dim);
        summary.setFont (juce::FontOptions (13.5f));
        summary.setJustificationType (juce::Justification::topLeft);
        nameLabel.setText ("Name", juce::dontSendNotification);
        nameEditor.setFont (juce::FontOptions (15.0f));
        nameEditor.setInputRestrictions (40);
        addAndMakeVisible (nameEditor);
        for (auto* b : { &startButton, &retryButton, &nextButton, &skipButton, &yesButton, &noButton, &saveButton, &againButton, &closeButton })
        {
            b->setWantsKeyboardFocus (false);
            addAndMakeVisible (b);
        }
        startButton.onClick = [this] { startStep (0, false); };
        retryButton.onClick = [this] { startStep (stepS, stepF12); };
        nextButton.onClick = [this] { advance (true); };
        skipButton.onClick = [this] { advance (false); };
        yesButton.onClick = [this] { startStep (0, true); };
        noButton.onClick = [this] { showSave(); };
        saveButton.onClick = [this] { save(); };
        againButton.onClick = [this]
        {
            for (auto& r : open) r = PluckResult {};
            for (auto& r : fret12) r = PluckResult {};
            startStep (0, false);
        };
        closeButton.onClick = [this]
        {
            if (auto* w = findParentComponentOfClass<juce::DialogWindow>())
                w->exitModalState (0);
            else if (auto* top = getTopLevelComponent())
                top->setVisible (false);
        };
        showIntro();
    }

    CalibrationDialog::~CalibrationDialog()
    {
        stopStep();
    }

    void CalibrationDialog::show (JamRackProcessor& p, std::function<void (const juce::String&)> onSaved)
    {
        juce::DialogWindow::LaunchOptions o;
        o.content.setOwned (new CalibrationDialog (p, std::move (onSaved)));
        o.dialogTitle = "Calibrate the POLY bank to your guitar";
        o.dialogBackgroundColour = background;
        o.escapeKeyTriggersCloseButton = true;
        o.useNativeTitleBar = true;
        o.resizable = false;
        o.launchAsync();
    }

    //==============================================================================
    juce::String CalibrationDialog::stringLabel (int s, bool atFret12) const
    {
        const int number = 6 - s;                      // string 6 = low E
        const int midi = OPEN_MIDI[s] + (atFret12 ? 12 : 0);
        return "String " + juce::String (number) + " (" + noteName (midi) + "): play it " + (atFret12 ? "at the 12th fret" : "open");
    }

    void CalibrationDialog::setPageVisibility()
    {
        const bool isIntro = pg == Page::intro, isStep = pg == Page::step, isAsk = pg == Page::askFret12, isSave = pg == Page::save;
        intro.setVisible (isIntro || isAsk);
        startButton.setVisible (isIntro);
        title.setVisible (isStep || isSave);
        status.setVisible (isStep);
        hint.setVisible (isStep);
        retryButton.setVisible (isStep);
        nextButton.setVisible (isStep);
        skipButton.setVisible (isStep);
        yesButton.setVisible (isAsk);
        noButton.setVisible (isAsk);
        summary.setVisible (isSave);
        nameLabel.setVisible (isSave);
        nameEditor.setVisible (isSave);
        saveButton.setVisible (isSave);
        againButton.setVisible (isSave);
        repaint();
    }

    void CalibrationDialog::resized()
    {
        auto r = getLocalBounds().reduced (18);
        auto bottom = r.removeFromBottom (30);
        closeButton.setBounds (bottom.removeFromRight (90));
        bottom.removeFromRight (10);
        // the step's buttons share the bottom row
        skipButton.setBounds (bottom.removeFromLeft (130));
        bottom.removeFromLeft (10);
        retryButton.setBounds (bottom.removeFromLeft (90));
        bottom.removeFromLeft (10);
        nextButton.setBounds (bottom.removeFromLeft (90));
        r.removeFromBottom (14);

        // intro / ask pages
        intro.setBounds (r.withHeight (96));
        startButton.setBounds (r.getX(), r.getY() + 110, 120, 30);
        yesButton.setBounds (r.getX(), r.getY() + 110, 170, 30);
        noButton.setBounds (r.getX() + 182, r.getY() + 110, 150, 30);

        // step page
        title.setBounds (r.removeFromTop (30));
        r.removeFromTop (8);
        meterArea = r.removeFromTop (14);
        r.removeFromTop (10);
        status.setBounds (r.removeFromTop (26));
        hint.setBounds (r.removeFromTop (40));

        // save page (shares the title)
        auto s = getLocalBounds().reduced (18);
        s.removeFromTop (38);
        summary.setBounds (s.removeFromTop (120));
        auto nameRow = s.removeFromTop (28);
        nameLabel.setBounds (nameRow.removeFromLeft (50));
        nameEditor.setBounds (nameRow.removeFromLeft (250));
        s.removeFromTop (10);
        auto saveRow = s.removeFromTop (30);
        saveButton.setBounds (saveRow.removeFromLeft (110));
        saveRow.removeFromLeft (10);
        againButton.setBounds (saveRow.removeFromLeft (130));
    }

    void CalibrationDialog::paint (juce::Graphics& g)
    {
        g.fillAll (background);
        if (pg != Page::step)
            return;
        // the level meter of the capture: -60..0 dBFS
        const auto bar = meterArea.toFloat();
        g.setColour (colours::ledOff);
        g.fillRoundedRectangle (bar, 3.0f);
        const float frac = juce::jlimit (0.0f, 1.0f, (meterDb + 60.0f) / 60.0f);
        if (frac > 0.0f)
        {
            g.setColour (meterDb > -50.0f ? colours::teal : colours::amber);
            g.fillRoundedRectangle (bar.withWidth (juce::jmax (3.0f, bar.getWidth() * frac)), 3.0f);
        }
        // the -50 dBFS mark: the silence the capture waits for
        const float x50 = bar.getX() + bar.getWidth() * (10.0f / 60.0f);
        g.setColour (colours::dim);
        g.fillRect (juce::Rectangle<float> (x50 - 0.5f, bar.getY() - 3.0f, 1.0f, bar.getHeight() + 6.0f));
    }

    //==============================================================================
    void CalibrationDialog::showIntro()
    {
        stopStep();
        pg = Page::intro;
        setPageVisibility();
    }

    void CalibrationDialog::startStep (int s, bool atFret12)
    {
        stopStep();
        pg = Page::step;
        stepS = s;
        stepF12 = atFret12;
        const int done = [this] { int n = 0; for (const auto& r : open) n += r.ok ? 1 : 0; return n; }();
        title.setText (stringLabel (s, atFret12) + "    " + juce::String (done) + "/6" + (atFret12 ? "  (12th fret pass)" : ""),
                       juce::dontSendNotification);
        status.setText (juce::String (juce::CharPointer_UTF8 ("Mute the strings\xe2\x80\xa6")), juce::dontSendNotification);
        status.setColour (juce::Label::textColourId, colours::dim);
        hint.setText ("", juce::dontSendNotification);
        retryButton.setEnabled (false);
        nextButton.setEnabled (false);
        nextButton.setButtonText (s < 5 ? "Next" : "Accept");
        const int midi = OPEN_MIDI[s] + (atFret12 ? 12 : 0);
        const double rate = processor.getSampleRate() > 0 ? processor.getSampleRate() : 48000.0;
        cap = std::make_unique<PluckCapture> (rate, midi);
        lastState = PluckCapture::State::quiet;
        armedAtMs = 0;
        meterDb = -120.0f;
        inputSeen = false;
        processor.guitar.startCapture();
        setPageVisibility();
        startTimer (20);
    }

    void CalibrationDialog::stopStep()
    {
        stopTimer();
        processor.guitar.stopCapture();
        cap.reset();
    }

    void CalibrationDialog::timerCallback()
    {
        if (cap == nullptr)
            return;
        bool done = false;
        for (int guard = 0; guard < 64 && ! done; ++guard)
        {
            const int n = processor.guitar.readCapture (block.data(), (int) block.size());
            if (n <= 0) break;
            inputSeen = true;
            done = cap->push (block.data(), n);
        }
        meterDb = (float) cap->levelDb();
        repaint (meterArea.expanded (2, 6));
        const auto st = cap->state();
        if (st != lastState)
        {
            lastState = st;
            if (st == PluckCapture::State::quiet)
            {
                status.setText (juce::String (juce::CharPointer_UTF8 ("Mute the strings\xe2\x80\xa6")), juce::dontSendNotification);
                status.setColour (juce::Label::textColourId, colours::dim);
            }
            else if (st == PluckCapture::State::armed)
            {
                status.setText ("Play now", juce::dontSendNotification);
                status.setColour (juce::Label::textColourId, colours::teal);
                armedAtMs = juce::Time::getMillisecondCounterHiRes();
            }
            else
            {
                status.setText (juce::String (juce::CharPointer_UTF8 ("Analysing\xe2\x80\xa6")), juce::dontSendNotification);
                status.setColour (juce::Label::textColourId, colours::dim);
            }
        }
        // armed for a while and still nothing loud enough: the level is the problem
        juce::String h;
        if (! inputSeen && juce::Time::getMillisecondCounterHiRes() > 0)
            h = processor.getSampleRate() > 0 ? juce::String ("No audio reaches the guitar input: is the audio device running?")
                                               : juce::String ("Audio is not running: open the settings and choose a device.");
        else if (st == PluckCapture::State::armed && juce::Time::getMillisecondCounterHiRes() - armedAtMs > 4000 && cap->peakDb() < -55)
            h = "Nothing above -55 dBFS: check the input and the gain of your interface.";
        if (h != hint.getText())
            hint.setText (h, juce::dontSendNotification);
        if (done)
        {
            const PluckResult r = cap->result();
            stopStep();
            finishStep (r);
        }
    }

    void CalibrationDialog::finishStep (const PluckResult& r)
    {
        lastResult = r;
        hint.setText ("", juce::dontSendNotification);
        retryButton.setEnabled (true);
        if (r.ok)
        {
            status.setColour (juce::Label::textColourId, colours::teal);
            status.setText ("B " + fmtB (r.B) + "  " + juce::String (juce::CharPointer_UTF8 ("\xc2\xb7")) + "  " + fmtCents (r.cents)
                            + " cents  " + juce::String (juce::CharPointer_UTF8 ("\xc2\xb7")) + "  " + juce::String (r.n) + " partials",
                            juce::dontSendNotification);
            nextButton.setEnabled (true);
            return;
        }
        status.setColour (juce::Label::textColourId, colours::warnText);
        switch (r.error)
        {
            case PluckError::tooQuiet:   status.setText ("Too quiet: raise the input level, then Retry.", juce::dontSendNotification); break;
            case PluckError::noPartials: status.setText ("No clear partials: play one string and let it ring.", juce::dontSendNotification); break;
            case PluckError::timeout:    status.setText ("Nothing heard for 30 s.", juce::dontSendNotification); break;
            case PluckError::wrongNote:
            case PluckError::none:
            default:
                status.setText ("Heard " + noteName (r.heardMidi) + " instead of string " + juce::String (6 - stepS) + ": play string "
                                + juce::String (6 - stepS) + ".", juce::dontSendNotification);
                break;
        }
    }

    void CalibrationDialog::advance (bool keepResult)
    {
        if (pg != Page::step)
            return;
        (stepF12 ? fret12 : open)[stepS] = keepResult ? lastResult : PluckResult {};
        if (stepS < 5)
        {
            startStep (stepS + 1, stepF12);
            return;
        }
        if (! stepF12) showAskFret12();
        else showSave();
    }

    void CalibrationDialog::showAskFret12()
    {
        stopStep();
        pg = Page::askFret12;
        intro.setText ("Also measure the 12th fret? One more pluck per string: it sets how the stiffness grows up the "
                       "neck (optional; the generic slope is used otherwise).", juce::dontSendNotification);
        setPageVisibility();
    }

    void CalibrationDialog::showSave()
    {
        stopStep();
        pg = Page::save;
        const auto p = midpluck::poly::makeProfile (open, fret12);
        title.setText ("Your guitar's profile", juce::dontSendNotification);
        juce::String rows;
        for (int s = 0; s < 6; s++)
        {
            rows << "String " << (6 - s) << " (" << noteName (OPEN_MIDI[s]) << ")   ";
            if (p.measured[s])
                rows << "B " << fmtB (p.profile.bLaw[s][0]) << "   " << fmtCents (p.tuning[s]) << " cents";
            else
                rows << "generic (not measured)";
            rows << "\n";
        }
        summary.setText (rows, juce::dontSendNotification);
        const auto d = juce::Time::getCurrentTime();
        nameEditor.setText ("My guitar " + d.formatted ("%Y-%m-%d"), false);
        setPageVisibility();
    }

    void CalibrationDialog::save()
    {
        GuitarProfile p;
        p.data = midpluck::poly::makeProfile (open, fret12);
        p.name = nameEditor.getText().trim();
        if (p.name.isEmpty()) p.name = "My guitar";
        p.created = juce::Time::currentTimeMillis();
        juce::String error;
        if (! GuitarProfileStore::save (p, error))
        {
            summary.setText (error, juce::dontSendNotification);
            summary.setColour (juce::Label::textColourId, colours::warnText);
            return;
        }
        processor.setGuitarProfile (p.id);
        if (onSaved) onSaved (p.id);
        closeButton.triggerClick();
    }
}
