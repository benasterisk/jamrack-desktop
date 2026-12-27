// JamRack: the calibration assistant of the POLY bank (29 October 2026), the window's
// counterpart of js/ui/calibration.js. A dialog that asks for one pluck per string (then,
// optionally, one at the 12th fret), measures it with dsp/poly/calibrate (PluckCapture on the
// raw input the processor taps: GuitarToMidi::startCapture), shows the result and lets the
// player decide (Next / Retry / Skip: nothing advances by itself), then saves the profile
// (GuitarProfiles.h) and selects it (JamRackProcessor::setGuitarProfile).
// Message thread; a 50 Hz timer drains the tap into the capture.
#pragma once

#include "JamRackProcessor.h"
#include "GuitarProfiles.h"
#include "midpluck/poly/calibrate.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>

namespace jamrack::ui
{
    class CalibrationDialog final : public juce::Component,
                                    private juce::Timer
    {
    public:
        static constexpr int width = 460, height = 330;

        /** onSaved(id): a profile was saved and selected (the panel refreshes its list). */
        CalibrationDialog (JamRackProcessor&, std::function<void (const juce::String& id)> onSaved);
        ~CalibrationDialog() override;

        /** Opens the dialog in its own window (DialogWindow, non-modal). */
        static void show (JamRackProcessor&, std::function<void (const juce::String& id)> onSaved);

        void resized() override;
        void paint (juce::Graphics&) override;

        // tests: the page shown and the step
        enum class Page : int { intro = 0, step = 1, askFret12 = 2, save = 3 };
        Page page() const noexcept { return pg; }
        int stepString() const noexcept { return stepS; }
        bool stepAtFret12() const noexcept { return stepF12; }

    private:
        void timerCallback() override;
        void showIntro();
        void startStep (int s, bool atFret12);
        void stopStep();
        void finishStep (const midpluck::poly::PluckResult& r);
        void advance (bool keepResult);
        void showAskFret12();
        void showSave();
        void save();
        void setPageVisibility();
        juce::String stringLabel (int s, bool atFret12) const;

        JamRackProcessor& processor;
        std::function<void (const juce::String&)> onSaved;
        midpluck::poly::PluckResult open[6] = {}, fret12[6] = {}, lastResult;
        Page pg = Page::intro;
        int stepS = 0;
        bool stepF12 = false;
        std::unique_ptr<midpluck::poly::PluckCapture> cap;
        std::vector<float> block;
        midpluck::poly::PluckCapture::State lastState = midpluck::poly::PluckCapture::State::quiet;
        double armedAtMs = 0;
        float meterDb = -120.0f;
        bool inputSeen = false;

        juce::Label intro, title, status, hint, summary, nameLabel;
        juce::TextButton startButton { "Start" }, retryButton { "Retry" }, nextButton { "Next" }, skipButton { "Skip this string" },
                         yesButton { "Yes, 12th fret too" }, noButton { "No, save now" }, saveButton { "Save" }, againButton { "Measure again" },
                         closeButton { "Close" };
        juce::TextEditor nameEditor;
        juce::Rectangle<int> meterArea;
    };
}
