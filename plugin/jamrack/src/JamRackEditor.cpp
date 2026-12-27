#include "JamRackEditor.h"

#include "ui/EngineDisplay.h"
#include "ui/PlayPanel.h"
#include "ui/RackWidgets.h"
#include "ui/Widgets.h"

#include <algorithm>
#include <cmath>

using namespace jamrack;
namespace mid = midpluck::params::id;
namespace jid = jamrack::params::id;
namespace rk = jamrack::rack;

namespace
{
    // ---- the guitar panel: MidPluck's face, same grid (plugin/src/PluginEditor.cpp)
    constexpr int margin = 28;
    constexpr int headerY = 14, headerH = 30;
    constexpr int separatorY = 56;
    constexpr int titleY = 63, titleH = 14;
    constexpr int contentY = 84, contentH = 112;
    constexpr int knobW = 66;
    constexpr int knobY = contentY + (contentH - (knobW + 28)) / 2;
    constexpr int knobBottom = knobY + knobW + 28;
    constexpr int row1Y = knobY + 2;
    constexpr int row2Y = knobY + knobW + 13 - 27;
    constexpr int stepperH = 41;
    constexpr int guitarH = 208;

    struct Span { int x, w; };
    constexpr Span engineSpan { margin, 220 };
    constexpr Span inputSpan  { 266, knobW * 2 + 6 };
    constexpr Span notesSpan  { 420, knobW * 2 + 6 + 15 + 100 };
    constexpr Span styleSpan  { 688, 60 + 6 + knobW };
    constexpr Span midiSpan   { 836, 96 };
    constexpr int bendX = notesSpan.x + 2 * knobW + 6 + 15;
    constexpr int styleSwitchW = 60;
    constexpr int arpX = styleSpan.x + styleSpan.w - knobW;
    constexpr int midiRowH = 36, midiRowGap = 4;
    constexpr int midiY = contentY + (contentH - 3 * midiRowH - 2 * midiRowGap) / 2;
    static_assert (midiSpan.x + midiSpan.w == JamRackEditor::baseWidth - margin, "inside the gutters");

    // ---- the output panel
    constexpr int outputH = 128;
    constexpr int outTitleY = 8, outContentY = 28;
    constexpr int outKnobW = 52;
    constexpr Span soundSpan  { margin, 104 };
    constexpr Span levelSpan  { 150, outKnobW * 2 + 8 };
    constexpr Span masterSpan { 286, outKnobW * 4 + 3 * 8 };
    constexpr Span tempoSpan  { 540, 104 };
    constexpr Span rackSpan   { 664, 156 };
    constexpr Span sendSpan   { 836, 96 };

    // ---- module cards
    constexpr int cardH = 150, cardGap = 6;
    constexpr int addBarH = 58, footerH = 26;

    juce::String gainText (double v)
    {
        if (v <= 0.0)
            return "-inf";
        const double db = 20.0 * std::log10 (v);
        const int r = (int) std::floor (db + 0.5);
        return (v >= 1.0 ? "+" : "") + juce::String (r == 0 && v < 1.0 ? 0 : r) + "dB";
    }
    juce::String percentText (double v) { return juce::String ((int) std::floor (v * 100.0 + 0.5)); }
    juce::String arpText (double v) { return midpluck::params::arpHostText ((float) v); }
    juce::String levelText (double db)
    {
        const int r = (int) std::floor (db + 0.5);
        return (r > 0 ? "+" : "") + juce::String (r) + "dB";
    }
    juce::String dryText (double g)
    {
        if (! (g > 0.0005))
            return "OFF";
        const int r = (int) std::floor (20.0 * std::log10 (g) + 0.5);
        return juce::String (r) + "dB";
    }
    juce::String secText (double v) { return v < 1.0 ? juce::String ((int) std::lround (v * 1000.0)) + "ms" : juce::String (v, 2) + "s"; }
    juce::String panText (double v) { return rk::panText ((float) v); }
    juce::String hzText (double v)
    {
        const double hz = 40.0 * std::pow (450.0, v);
        return hz < 1000.0 ? juce::String ((int) std::lround (hz)) + "Hz" : juce::String (hz / 1000.0, 1) + "k";
    }

    juce::Font titleFont (const Fonts& f) { return f.get (Face::labelSemi, 12.0f, 0.2f); }

    void drawTitle (juce::Graphics& g, const Fonts& f, const juce::String& title, Span span, int y)
    {
        g.setFont (titleFont (f));
        g.setColour (colours::dim);
        g.drawText (title, juce::Rectangle<float> ((float) span.x, (float) y, (float) span.w, (float) titleH),
                    juce::Justification::centred, false);
    }

    void drawRule (juce::Graphics& g, int x, int y0, int y1)
    {
        g.setColour (colours::lineSoft);
        g.fillRect (juce::Rectangle<float> ((float) x, (float) y0, 1.0f, (float) (y1 - y0)));
    }

    /** The panel plate of a section of the rack (a .module of the web page). */
    void drawPlate (juce::Graphics& g, juce::Rectangle<float> all, juce::Colour top, juce::Colour bottom)
    {
        const auto plate = all.reduced (2.0f);
        const float cr = 10.0f;
        g.setColour (juce::Colours::black.withAlpha (0.5f));
        g.fillRoundedRectangle (plate.translated (0.0f, 1.5f), cr);
        g.setGradientFill (juce::ColourGradient (top, 0.0f, plate.getY(), bottom, 0.0f, plate.getBottom(), false));
        g.fillRoundedRectangle (plate, cr);
        g.setGradientFill (juce::ColourGradient (juce::Colours::white.withAlpha (0.04f), 0.0f, plate.getY(),
                                                 juce::Colours::transparentWhite, 0.0f, plate.getY() + plate.getHeight() * 0.3f, false));
        g.fillRoundedRectangle (plate, cr);
        g.setColour (colours::line);
        g.drawRoundedRectangle (plate.reduced (0.5f), cr, 1.0f);
    }

    juce::RangedAudioParameter& param (JamRackProcessor& p, const juce::String& id)
    {
        auto* rp = p.apvts.getParameter (id);
        jassert (rp != nullptr);
        return *rp;
    }

    class ActivityLed final : public juce::Component,
                              public juce::SettableTooltipClient
    {
    public:
        static constexpr int size = 24;
        void setLit (bool on) { if (on != lit) { lit = on; repaint(); } }
        void setColour (juce::Colour c) { colour = c; }
        void paint (juce::Graphics& g) override
        {
            drawLed (g, getLocalBounds().toFloat().getCentre(), 3.5f, colour, lit);
        }

    private:
        bool lit = false;
        juce::Colour colour = colours::amber;
    };

    /** The rack readout: voices sounding and the rack's output level. */
    class RackReadout final : public juce::Component,
                              public juce::SettableTooltipClient
    {
    public:
        RackReadout()
        {
            big = fonts->get (Face::monoMedium, 20.0f);
            small = fonts->get (Face::mono, 11.0f);
            label = fonts->get (Face::labelSemi, 11.0f, 0.2f);
        }

        void setValues (int v, float db, bool on, bool bypass)
        {
            const int rdb = juce::roundToInt (db);
            if (v == voices && rdb == shownDb && on == soundOn && bypass == bypassed)
                return;
            voices = v;
            shownDb = rdb;
            soundOn = on;
            bypassed = bypass;
            repaint();
        }

        void paint (juce::Graphics& g) override
        {
            const auto r = getLocalBounds().toFloat();
            drawRecessed (g, r, 6.0f, colours::lcdBg);
            auto inner = r.reduced (10.0f, 6.0f);
            auto top = inner.removeFromTop (inner.getHeight() * 0.55f);
            g.setFont (label);
            g.setColour (colours::dim);
            g.drawText ("VOICES", top.removeFromLeft (52.0f), juce::Justification::centredLeft, false);
            g.setFont (big);
            g.setColour (soundOn && ! bypassed ? colours::lcdTxt : colours::noteIdle);
            g.drawText (juce::String (voices), top, juce::Justification::centredLeft, false);

            auto bar = inner.removeFromTop (8.0f);
            g.setColour (colours::ledOff);
            g.fillRoundedRectangle (bar, 2.0f);
            const float frac = juce::jlimit (0.0f, 1.0f, ((float) shownDb + 60.0f) / 60.0f);
            if (frac > 0.0f)
            {
                g.setColour (shownDb > -3 ? colours::red : (shownDb > -12 ? colours::amber : colours::green));
                g.fillRoundedRectangle (bar.withWidth (bar.getWidth() * frac), 2.0f);
            }
            g.setFont (small);
            g.setColour (colours::dim);
            const juce::String text = bypassed ? juce::String ("bypassed")
                                    : ! soundOn ? juce::String ("SOUND off: MIDI only")
                                    : "out " + (shownDb <= -60 ? juce::String ("-inf") : juce::String (shownDb)) + " dBFS";
            g.drawText (text, inner, juce::Justification::centredLeft, false);
        }

    private:
        juce::SharedResourcePointer<Fonts> fonts;
        juce::Font big { juce::FontOptions {} }, small { juce::FontOptions {} }, label { juce::FontOptions {} };
        int voices = -1, shownDb = -200;
        bool soundOn = true, bypassed = false;
    };
}

//==============================================================================
// The guitar panel: the header and the GUITAR -> NOTES row of 0.1.0 (MidPluck's face)
class JamRackEditor::GuitarPanel final : public juce::Component
{
public:
    explicit GuitarPanel (JamRackProcessor& p)
        : power (param (p, mid::bypass), LedButton::Style::power),
          bypass (param (p, mid::bypass), LedButton::Style::bypass),
          mode (param (p, mid::mode), { "MONO", "POLY" }, Segmented::Look::switches),
          gain (param (p, mid::gain), "GAIN", gainText),
          sens (param (p, mid::sens), "SENS", percentText),
          decay (param (p, mid::decay), "DECAY", percentText),
          dyn (param (p, mid::dyn), "DYN", percentText),
          bendAttachment (param (p, mid::bend), bend),
          range (param (p, mid::range), midpluck::params::rangeChoices(), Segmented::Look::lcd, "BEND RANGE"),
          style (param (p, mid::style), midpluck::params::styleChoices(), Segmented::Look::switches),
          arpeggio (param (p, mid::arpeggio), "ARPEGGIO", arpText),
          octave (param (p, mid::octave), "OCTAVE", true),
          transpose (param (p, mid::transpose), "TRANSPOSE", true),
          channel (param (p, mid::channel), "MIDI CH", false),
          resetInput ("Reset INPUT"),
          resetNotes ("Reset NOTES"),
          resetStyle ("Reset STYLE")
    {
        setOpaque (true);
        mode.setSuperscript (1, juce::String (juce::CharPointer_UTF8 ("\xce\xb2")));
        mode.setWheelEnabled (false);
        channel.setWheelEnabled (false);
        bend.setWantsKeyboardFocus (false);
        bend.setTitle ("BEND");
        style.setVertical (true);
        style.setTextSize (12.5f);

        resetInput.onClick = [this] { gain.resetToDefault(); sens.resetToDefault(); };
        resetNotes.onClick = [this] { decay.resetToDefault(); dyn.resetToDefault(); };
        resetStyle.onClick = [this] { style.resetToDefault(); arpeggio.resetToDefault(); };

        power.setTooltip ("Power: click to bypass (the guitar passes unchanged, no sound, no MIDI).");
        bypass.setTooltip ("BYPASS: the guitar passes unchanged; the rack and the MIDI output stop.");
        mode.setTooltip ("MONO: one note at a time, with pitch bend. POLY (beta): several notes, no bend, plucked notes only.");
        display.setTooltip ("MONO (TUNER): the note heard, turning teal while its note is held; TRK = time from the attack "
                            "to the note. POLY (VOICES): notes held; CPU = cost of the analysis against its budget.");
        gain.setTooltip ("GAIN: input level before the engines (the DRY guitar is not changed).");
        sens.setTooltip ("SENS: attack threshold, -36 to -60 dBFS (MONO only).");
        decay.setTooltip ("DECAY: the note ends 15 to 45 dB below its peak (MONO only).");
        dyn.setTooltip ("DYN: velocity dynamics, 0 = every note at full velocity (MONO and POLY).");
        bend.setTooltip ("BEND on: continuous pitch bend (every module follows it); off: chromatic notes (MONO only).");
        range.setTooltip ("BEND RANGE in semitones: the modules use it; set the same range on an external synth.");
        style.setTooltip ("STYLE (POLY only). CHORDS: more chord notes, a few more wrong ones. LINES: cleaner single notes. "
                          "AUTO: switches by itself (recommended); the position it runs on is outlined.");
        arpeggio.setTooltip ("ARPEGGIO (POLY only): also catches soft notes over a ringing chord. OFF = clear attacks only.");
        octave.setTooltip ("OCTAVE shift of the guitar's notes (rack and MIDI). Double-click the number: back to 0.");
        transpose.setTooltip ("TRANSPOSE of the guitar's notes in semitones (rack and MIDI). Double-click: back to 0.");
        channel.setTooltip ("MIDI channel of the notes sent to the host / MIDI port (the rack plays every channel).");
        activity.setTooltip ("Lit while a note is held, flashes at each new note.");
        resetInput.setTooltip ("Reset INPUT: GAIN and SENS back to their defaults.");
        resetNotes.setTooltip ("Reset NOTES: DECAY and DYN back to their defaults.");
        resetStyle.setTooltip ("Reset STYLE: AUTO and ARPEGGIO 12 dB, their defaults.");

        for (juce::Component* c : std::initializer_list<juce::Component*> {
                 &power, &lcd, &mode, &bypass, &display, &gain, &sens, &decay, &dyn, &bend, &range, &style, &arpeggio,
                 &octave, &transpose, &channel, &activity, &resetInput, &resetNotes, &resetStyle })
            addAndMakeVisible (c);
    }

    void resized() override
    {
        power.setBounds (margin, headerY, 30, headerH);
        lcd.setBounds (236, headerY, 376, headerH);
        mode.setBounds (624 - 4, headerY - 4, 176 + 8, headerH + 8);
        bypass.setBounds (812, headerY, baseWidth - margin - 812, headerH);

        display.setBounds (engineSpan.x, contentY, engineSpan.w, contentH);
        const int knobH = Knob::heightForWidth (knobW);
        gain.setBounds (inputSpan.x, knobY, knobW, knobH);
        sens.setBounds (inputSpan.x + knobW + 6, knobY, knobW, knobH);
        decay.setBounds (notesSpan.x, knobY, knobW, knobH);
        dyn.setBounds (notesSpan.x + knobW + 6, knobY, knobW, knobH);
        bend.setBounds (bendX, row1Y + 13 - 18, 100, 36);
        range.setBounds (bendX, row2Y, 100, stepperH);
        style.setBounds (styleSpan.x - 4, knobY - 4, styleSwitchW + 8, knobBottom - knobY + 8);
        arpeggio.setBounds (arpX, knobY, knobW, knobH);
        for (auto [stepper, row] : { std::pair<Stepper*, int> { &octave, 0 }, { &transpose, 1 }, { &channel, 2 } })
            stepper->setBounds (midiSpan.x, midiY + row * (midiRowH + midiRowGap), midiSpan.w, midiRowH);

        for (auto [button, span, title] : { std::tuple<juce::Component*, Span, const char*> { &resetInput, inputSpan, "INPUT" },
                                            { &resetNotes, notesSpan, "NOTES" }, { &resetStyle, styleSpan, "STYLE" } })
        {
            const float x0 = titleX (title, span, (float) resetW);
            button->setBounds (juce::roundToInt (x0 + titleWidth (title) + resetGap), titleY + titleH / 2 - 10, resetW, 20);
        }
        {
            const float x0 = titleX ("MIDI OUT", midiSpan, ledTrailW);
            const int cx = juce::roundToInt (x0 + titleWidth ("MIDI OUT") + resetGap + ledTrailW * 0.5f);
            activity.setBounds (cx - ActivityLed::size / 2, titleY + titleH / 2 - ActivityLed::size / 2,
                                ActivityLed::size, ActivityLed::size);
        }
        cache = {};
    }

    void paint (juce::Graphics& g) override
    {
        const float ps = physicalScale (g);
        if (cache.isNull() || ps != cacheScale || poly != cachePoly)
            renderFace (ps);
        g.drawImageTransformed (cache, juce::AffineTransform::scale (1.0f / cacheScale));
    }

    void setPolyLook (bool isPoly)
    {
        poly = isPoly;
        for (juce::Component* c : std::initializer_list<juce::Component*> { &sens, &decay, &bend, &range })   // DYN serves both engines
            c->setAlpha (poly ? 0.45f : 1.0f);
        for (juce::Component* c : std::initializer_list<juce::Component*> { &style, &arpeggio })
            c->setAlpha (poly ? 1.0f : 0.45f);
        repaint();
    }

    LedButton power, bypass;
    Lcd lcd;
    Segmented mode;
    EngineDisplay display;
    Knob gain, sens, decay, dyn;
    juce::ToggleButton bend { "BEND" };
    juce::ButtonParameterAttachment bendAttachment;
    Segmented range;
    Segmented style;
    Knob arpeggio;
    Stepper octave, transpose, channel;
    ActivityLed activity;
    ResetButton resetInput, resetNotes, resetStyle;

private:
    static constexpr int resetW = 22;
    static constexpr float resetGap = 1.0f;
    static constexpr float ledTrailW = 16.0f;

    float titleWidth (const char* title) const { return juce::GlyphArrangement::getStringWidth (titleFont (*fonts), title); }
    float titleX (const char* title, Span span, float trailingW) const
    {
        return (float) span.x + ((float) span.w - (titleWidth (title) + resetGap + trailingW)) * 0.5f;
    }

    void drawTitleWithReset (juce::Graphics& g, const char* title, Span span, float trailingW = (float) resetW) const
    {
        const float tw = titleWidth (title);
        const float x0 = titleX (title, span, trailingW);
        g.setFont (titleFont (*fonts));
        g.setColour (colours::dim);
        g.drawText (title, juce::Rectangle<float> (x0, (float) titleY, tw + 4.0f, (float) titleH),
                    juce::Justification::centredLeft, false);
    }

    void drawOnlyMark (juce::Graphics& g, const juce::String& text, float x0, float x1) const
    {
        const auto font = fonts->get (jamrack::Face::labelSemi, 10.0f, 0.18f);
        const float tw = juce::GlyphArrangement::getStringWidth (font, text);
        const float y = (float) (contentY + contentH) - 4.0f;
        const float cx = (x0 + x1) * 0.5f;
        const auto colour = colours::amberDim.brighter (0.35f);
        g.setColour (colour.withAlpha (0.8f));
        g.fillRect (juce::Rectangle<float> (x0 + 4.0f, y, cx - tw * 0.5f - 6.0f - (x0 + 4.0f), 1.0f));
        g.fillRect (juce::Rectangle<float> (cx + tw * 0.5f + 6.0f, y, x1 - 4.0f - (cx + tw * 0.5f + 6.0f), 1.0f));
        g.setFont (font);
        g.setColour (colour);
        g.drawText (text, juce::Rectangle<float> (cx - tw * 0.5f - 2.0f, y - 7.0f, tw + 4.0f, 14.0f),
                    juce::Justification::centred, false);
    }

    void renderFace (float scale)
    {
        const int w = (int) std::ceil ((float) baseWidth * scale);
        const int h = (int) std::ceil ((float) guitarH * scale);
        cache = juce::Image (juce::Image::ARGB, w, h, true);
        cacheScale = scale;
        cachePoly = poly;
        juce::Graphics g (cache);
        g.addTransform (juce::AffineTransform::scale (scale));
        drawFace (g);
        drawTitle (g, *fonts, poly ? "VOICES" : "TUNER", engineSpan, titleY);
        if (poly)
        {
            drawOnlyMark (g, "MONO ONLY", (float) sens.getX(), (float) sens.getRight());
            drawOnlyMark (g, "MONO ONLY", (float) decay.getX(), (float) decay.getRight());   // DYN serves both engines
        }
        else
        {
            drawOnlyMark (g, "POLY ONLY", (float) styleSpan.x, (float) (styleSpan.x + styleSpan.w));
        }
    }

    void drawFace (juce::Graphics& g)
    {
        using namespace colours;
        const auto all = juce::Rectangle<float> ((float) baseWidth, (float) guitarH);
        g.setColour (bg);
        g.fillRect (all);
        drawPlate (g, all, faceTop, faceBottom);

        const float sx[2] = { 13.0f, (float) baseWidth - 13.0f };
        const float sy[2] = { (float) (headerY + headerH / 2), (float) guitarH - 16.0f };
        const float turn[4] = { 0.62f, -0.35f, 0.21f, 0.95f };
        for (int i = 0; i < 4; ++i)
            drawScrew (g, { sx[i % 2], sy[i / 2] }, 6.0f, turn[i]);

        g.setColour (lineSoft);
        g.fillRect (juce::Rectangle<float> ((float) margin, (float) separatorY, (float) (baseWidth - 2 * margin), 1.0f));
        g.setColour (juce::Colours::white.withAlpha (0.025f));
        g.fillRect (juce::Rectangle<float> ((float) margin, (float) separatorY + 1.0f, (float) (baseWidth - 2 * margin), 1.0f));

        drawTitleWithReset (g, "INPUT", inputSpan);
        drawTitleWithReset (g, "NOTES", notesSpan);
        drawTitleWithReset (g, "STYLE", styleSpan);
        drawTitleWithReset (g, "MIDI OUT", midiSpan, ledTrailW);
        for (const int x : { (engineSpan.x + engineSpan.w + inputSpan.x) / 2, (inputSpan.x + inputSpan.w + notesSpan.x) / 2,
                             (notesSpan.x + notesSpan.w + styleSpan.x) / 2, (styleSpan.x + styleSpan.w + midiSpan.x) / 2 })
            drawRule (g, x, titleY, contentY + contentH);

        // brand: JAM in cream, RACK in amber (the web wordmark), the subtitle under it
        const auto brandFont = fonts->get (jamrack::Face::brandHeavy, 20.0f, 0.02f);
        const auto brandArea = juce::Rectangle<float> (70.0f, 9.0f, 160.0f, 24.0f);
        const float jamW = juce::GlyphArrangement::getStringWidth (brandFont, "JAM");
        GlowText glowA, glowB;
        glowA.draw (g, "JAM", brandFont, brandArea, juce::Justification::centredLeft, txt, amber.withAlpha (0.15f), 12.0f);
        glowB.draw (g, "RACK", brandFont, brandArea.withTrimmedLeft (jamW), juce::Justification::centredLeft,
                    amber, amber.withAlpha (0.3f), 12.0f);

        const auto subFont = fonts->get (jamrack::Face::labelSemi, 11.0f, 0.24f);
        const auto arrowFont = fonts->get (jamrack::Face::brand, 9.0f);
        const float y = 33.0f, hh = 12.0f;
        float x = 71.0f;
        g.setColour (dim);
        g.setFont (subFont);
        g.drawText ("GUITAR", juce::Rectangle<float> (x, y, 60.0f, hh), juce::Justification::centredLeft, false);
        x += juce::GlyphArrangement::getStringWidth (subFont, "GUITAR") + 3.0f;
        g.setFont (arrowFont);
        const auto arrow = juce::String (juce::CharPointer_UTF8 ("\xe2\x86\x92"));
        g.drawText (arrow, juce::Rectangle<float> (x, y, 20.0f, hh), juce::Justification::centredLeft, false);
        x += juce::GlyphArrangement::getStringWidth (arrowFont, arrow) + 6.0f;
        g.setFont (subFont);
        g.drawText ("RACK + MIDI", juce::Rectangle<float> (x, y, 90.0f, hh), juce::Justification::centredLeft, false);
    }

    juce::SharedResourcePointer<Fonts> fonts;
    juce::Image cache;
    float cacheScale = 0.0f;
    bool cachePoly = false;
    bool poly = false;
};

//==============================================================================
// SOUND, LEVELS, MASTER, TEMPO, the rack readout, SEND MIDI
class JamRackEditor::OutputPanel final : public juce::Component
{
public:
    explicit OutputPanel (JamRackProcessor& p)
        : soundAttachment (param (p, jid::sound), sound),
          level (param (p, jid::level), "SYNTH", levelText),
          dry (param (p, jid::dry), "DRY", dryText),
          volume (param (p, rk::master::volume), "VOLUME", percentText),
          reverb (param (p, rk::master::revDecay), "REVERB", secText),
          delay (param (p, rk::master::delTime), "DELAY", secText),
          feedback (param (p, rk::master::delFb), "FDBK", percentText),
          tempo (param (p, rk::master::tempo), "BPM", false),
          midiOutAttachment (param (p, jid::midiOut), midiOut)
    {
        setOpaque (true);
        for (auto* b : { &sound, &midiOut })
            b->setWantsKeyboardFocus (false);
        sound.setTooltip ("SOUND: the rack plays. Off: muted, the MIDI output goes on (drive another synth).");
        level.setTooltip ("SYNTH LEVEL: output level of the rack, -48 to +24 dB; 0 dB = the level of the JAMRACK web "
                          "rack (a limiter keeps the peaks under 0 dBFS).");
        dry.setTooltip ("DRY: the guitar itself in the output. OFF by default (the guitar is not heard: no feedback).");
        volume.setTooltip ("Master VOLUME (the web rack's master).");
        reverb.setTooltip ("REVERB: decay of the master reverb, 0.3 to 8 s (each module sends to it with its REV knob).");
        delay.setTooltip ("DELAY: time of the master delay, 60 ms to 1.5 s (each module sends to it with its DEL knob).");
        feedback.setTooltip ("FEEDBACK of the master delay (repeats), through a 3.8 kHz low-pass.");
        tempo.setTooltip ("TEMPO for note repeat when the host gives none (the app; the metronome will drive it). "
                          "In a DAW, note repeat follows the DAW's tempo.");
        readout.setTooltip ("The rack: voices sounding (all modules) and its output level.");
        midiOut.setTooltip ("MIDI OUT: the notes go to the host (a MIDI track, another synth) or, in the app, to the "
                            "MIDI output port. Off: nothing is sent, the rack goes on.");
        for (juce::Component* c : std::initializer_list<juce::Component*> {
                 &sound, &level, &dry, &volume, &reverb, &delay, &feedback, &tempo, &readout, &midiOut })
            addAndMakeVisible (c);
        hostLabelFont = fonts->get (Face::mono, 11.0f);
    }

    void resized() override
    {
        const int pillY = outContentY + 26;
        sound.setBounds (soundSpan.x + 6, pillY, soundSpan.w - 6, 36);
        const int kh = Knob::heightForWidth (outKnobW);
        level.setBounds (levelSpan.x, outContentY, outKnobW, kh);
        dry.setBounds (levelSpan.x + outKnobW + 8, outContentY, outKnobW, kh);
        Knob* masterKnobs[4] = { &volume, &reverb, &delay, &feedback };
        for (int i = 0; i < 4; ++i)
            masterKnobs[i]->setBounds (masterSpan.x + i * (outKnobW + 8), outContentY, outKnobW, kh);
        tempo.setBounds (tempoSpan.x + 4, outContentY + 14, tempoSpan.w - 8, 42);
        readout.setBounds (rackSpan.x, outContentY + 8, rackSpan.w, 64);
        midiOut.setBounds (sendSpan.x, pillY, sendSpan.w, 36);
    }

    void paint (juce::Graphics& g) override
    {
        const auto all = getLocalBounds().toFloat();
        g.fillAll (colours::bg);
        drawPlate (g, all, colours::faceTop, colours::faceBottom);
        drawTitle (g, *fonts, "OUTPUT", soundSpan, outTitleY);
        drawTitle (g, *fonts, "LEVELS", levelSpan, outTitleY);
        drawTitle (g, *fonts, "MASTER", masterSpan, outTitleY);
        drawTitle (g, *fonts, "TEMPO", tempoSpan, outTitleY);
        drawTitle (g, *fonts, "RACK", rackSpan, outTitleY);
        drawTitle (g, *fonts, "SEND", sendSpan, outTitleY);
        for (const int x : { (soundSpan.x + soundSpan.w + levelSpan.x) / 2, (levelSpan.x + levelSpan.w + masterSpan.x) / 2,
                             (masterSpan.x + masterSpan.w + tempoSpan.x) / 2, (tempoSpan.x + tempoSpan.w + rackSpan.x) / 2,
                             (rackSpan.x + rackSpan.w + sendSpan.x) / 2 })
            drawRule (g, x, outTitleY, outputH - 10);
        g.setFont (hostLabelFont);
        g.setColour (hostTempo ? colours::teal : colours::dim);
        g.drawText (hostTempo ? "HOST " + juce::String (tempoUsed, 1) : juce::String ("internal"),
                    juce::Rectangle<float> ((float) tempoSpan.x, (float) outContentY + 64.0f, (float) tempoSpan.w, 14.0f),
                    juce::Justification::centred, false);
    }

    void setTempoInfo (bool host, double bpm)
    {
        if (host == hostTempo && std::abs (bpm - tempoUsed) < 0.05)
            return;
        hostTempo = host;
        tempoUsed = bpm;
        tempo.setAlpha (host ? 0.45f : 1.0f);
        repaint (tempoSpan.x, outContentY + 60, tempoSpan.w, 20);
    }

    juce::ToggleButton sound { "SOUND" };
    juce::ButtonParameterAttachment soundAttachment;
    Knob level, dry, volume, reverb, delay, feedback;
    Stepper tempo;
    RackReadout readout;
    juce::ToggleButton midiOut { "MIDI" };     // under the SEND title: "SEND MIDI" (the MIDI OUT parameter)
    juce::ButtonParameterAttachment midiOutAttachment;

private:
    juce::SharedResourcePointer<Fonts> fonts;
    juce::Font hostLabelFont { juce::FontOptions {} };
    bool hostTempo = false;
    double tempoUsed = 100.0;
};

//==============================================================================
// One module of the rack (a .module card of the web page), bound to slot `slot`.
class JamRackEditor::ModuleCard final : public juce::Component
{
public:
    // x positions of the body sections
    static constexpr int bodyTitleY = 46, bodyY = 62;
    static constexpr int kw = 44;                   // envelope / filter / send knobs
    static constexpr int vw = 48;                   // VOL / PAN
    static constexpr int sw = 58;                   // compact steppers (OCT, TRANS, LOW, HIGH)
    static constexpr Span levelS  { margin, vw * 2 + 6 };
    static constexpr Span keysS   { 142, sw * 4 + 3 * 4 };
    static constexpr Span envS    { 404, kw * 4 + 3 * 4 };
    static constexpr Span filterS { 610, kw * 2 + 4 };
    static constexpr Span sendS   { 716, kw * 2 + 4 };
    static constexpr Span repS    { 824, 104 };

    ModuleCard (JamRackProcessor& p, int s)
        : processor (p), slot (s),
          power (sp (rk::pMute), LedButton::Style::power),
          engine (sp (rk::pEngine), rk::engineChoices(), Segmented::Look::switches),
          preset (sp (rk::pPreset), {}, [this] (int i) { processor.selectPreset (slot, i); }),
          gmSound (sp (rk::pGmSound), [] (int cur) { return ui::gmSoundMenu (cur); }),
          gmFont (sp (rk::pGmFont)),
          sfzBank (sp (rk::pSfzBank)),
          loadButton (juce::String (juce::CharPointer_UTF8 ("\xe2\x80\xa6")), 16.0f),
          playAttachment (sp (rk::pPlay), play),
          solo (sp (rk::pSolo), "S", colours::amber),
          up (juce::String (juce::CharPointer_UTF8 ("\xe2\x96\xb2")), 11.0f),
          down (juce::String (juce::CharPointer_UTF8 ("\xe2\x96\xbc")), 11.0f),
          remove (juce::String (juce::CharPointer_UTF8 ("\xe2\x9c\x95")), 13.0f),
          volume (sp (rk::pVolume), "VOL", percentText),
          pan (sp (rk::pPan), "PAN", panText),
          octave (sp (rk::pOctave), "OCT", ui::signedText),
          transpose (sp (rk::pTranspose), "TRANS", ui::signedText),
          lowKey (sp (rk::pLowKey), "LOW", [] (int v) { return rk::noteName (v); }),
          highKey (sp (rk::pHighKey), "HIGH", [] (int v) { return rk::noteName (v); }),
          attack (sp (rk::pAttack), "A", secText),
          decay (sp (rk::pDecay), "D", secText),
          sustain (sp (rk::pSustain), "S", percentText),
          release (sp (rk::pRelease), "R", secText),
          cutoff (sp (rk::pCutoff), "CUT", hzText),
          reso (sp (rk::pReso), "RES", percentText),
          rev (sp (rk::pReverb), "REV", percentText),
          del (sp (rk::pDelay), "DEL", percentText),
          repeatAttachment (sp (rk::pRepeat), repeat),
          repeatDiv (sp (rk::pRepeatDiv))
    {
        setOpaque (true);
        engine.setWheelEnabled (false);
        engine.setTextSize (12.5f);
        for (auto* c : { &gmFont, &sfzBank, &repeatDiv })
            c->setArrowWidth (16);
        for (auto* b : { &play, &repeat })
            b->setWantsKeyboardFocus (false);
        loadButton.onClick = [this] { chooseFile(); };
        up.onClick = [this] { processor.moveModule (slot, -1); };
        down.onClick = [this] { processor.moveModule (slot, 1); };
        remove.onClick = [this] { processor.removeModule (slot); };

        power.setTooltip ("Module on / MUTE (the module keeps playing its notes, silently, as on the web rack).");
        engine.setTooltip ("ENGINE: ANALOG (the JAMRACK synth), GM (General MIDI: FluidSynth and a SoundFont), "
                           "SFZ (sample banks: the web's 808 Kit, Analog Drums, Synth Basses, or a .sfz file).");
        preset.setTooltip ("PRESET of the analog synth: picking one also sets its envelope and filter knobs.");
        gmSound.setTooltip ("GM SOUND: the 128 General MIDI instruments by family, then the drum kits. Click the name for the list.");
        gmFont.setTooltip ("SoundFont of this module: GeneralUser GS (default, light), MuseScore General (206 MB, richer), "
                           "or a .sf2 file (the ... button).");
        sfzBank.setTooltip ("SFZ BANK: the three built-in banks of the web rack, or a .sfz file (the ... button). "
                            "Synth Basses: C0 / C#0 / D0 choose Reese / Sub / Acid.");
        loadButton.setTooltip ("Load a file: .sf2 SoundFont (GM) or .sfz bank (SFZ).");
        play.setTooltip ("PLAY: the module plays the guitar and the keyboard (off: silent, kept).");
        solo.setTooltip ("SOLO: only the soloed modules are heard.");
        up.setTooltip ("Move the module up.");
        down.setTooltip ("Move the module down.");
        remove.setTooltip ("Remove the module (its notes stop).");
        volume.setTooltip ("VOLUME of the module.");
        pan.setTooltip ("PAN (balance) of the module.");
        octave.setTooltip ("OCTAVE of this module (on top of the guitar's).");
        transpose.setTooltip ("TRANSPOSE of this module in semitones.");
        lowKey.setTooltip ("LOW / HIGH: the key range this module plays (split: give two modules two ranges). "
                           "The range is checked on the incoming note.");
        highKey.setTooltip ("LOW / HIGH: the key range this module plays (split: give two modules two ranges).");
        cutoff.setTooltip ("CUTOFF of the module's low-pass filter (40 Hz to 18 kHz).");
        reso.setTooltip ("RESONANCE of the module's filter.");
        rev.setTooltip ("Send to the master REVERB.");
        del.setTooltip ("Send to the master DELAY.");
        repeat.setTooltip ("REPEAT: while a note is held, it is struck again at the division (tempo: the host's, or TEMPO).");
        repeatDiv.setTooltip ("Division of the note repeat.");

        for (juce::Component* c : std::initializer_list<juce::Component*> {
                 &power, &engine, &preset, &gmSound, &gmFont, &sfzBank, &loadButton, &play, &solo, &up, &down, &remove,
                 &volume, &pan, &octave, &transpose, &lowKey, &highKey, &attack, &decay, &sustain, &release, &cutoff,
                 &reso, &rev, &del, &repeat, &repeatDiv, &activity, &statusTip })
            addAndMakeVisible (c);
        statusTip.setInterceptsMouseClicks (true, false);
       #if JAMRACK_WITH_LOOPER
        if (slot >= rk::maxModules)
        {
            // a looper track's instrument (the app): the track strip has the mute, the solo and
            // the sends; it is not a rack module (no PLAY, no move, no remove)
            for (juce::Component* c : std::initializer_list<juce::Component*> { &power, &play, &solo, &up, &down, &remove, &rev, &del })
                c->setVisible (false);
        }
       #endif
        activity.setColour (colours::teal);
        statusFont = fonts->get (Face::mono, 11.0f);
        numberFont = fonts->get (Face::brandHeavy, 13.0f);
        refresh();
    }

    void resized() override
    {
        // header: power, number, ENGINE, sound, [font] [...], status, LED, PLAY, S, up, down, remove
        const int y = 10, h = 28;
        power.setBounds (margin, y, 28, h);
        engine.setBounds (margin + 52 - 4, y - 4, 168 + 8, h + 8);
        const int soundX = margin + 52 + 168 + 10;          // 258
        const int soundW = 204;
        preset.setBounds (soundX, y, soundW, h);
        gmSound.setBounds (soundX, y, soundW, h);
        sfzBank.setBounds (soundX, y, soundW, h);
        const bool gm = currentEngine == rk::engineGm;
        gmFont.setBounds (soundX + soundW + 6, y, 136, h);
        const int loadX = gm ? soundX + soundW + 6 + 140 : soundX + soundW + 6;
        loadButton.setBounds (loadX, y + 1, 24, h - 2);
        const int rightX = baseWidth - margin - 3 * 26 - 28 - 92;   // PLAY's left
        statusArea = juce::Rectangle<float> ((float) (currentEngine == rk::engineAnalog ? soundX + soundW + 6 : loadX + 28),
                                             (float) y, 0.0f, (float) h).withRight ((float) (rightX - ActivityLed::size));
        activity.setBounds (rightX - ActivityLed::size, y + h / 2 - ActivityLed::size / 2, ActivityLed::size, ActivityLed::size);
        statusTip.setBounds (statusArea.getSmallestIntegerContainer());
        play.setBounds (rightX, y + 2, 88, h - 4);
        solo.setBounds (rightX + 92, y + 2, 24, h - 4);
        up.setBounds (baseWidth - margin - 3 * 26 + 4, y + 2, 22, h - 4);
        down.setBounds (baseWidth - margin - 2 * 26 + 4, y + 2, 22, h - 4);
        remove.setBounds (baseWidth - margin - 26 + 4, y + 2, 22, h - 4);

        const int kvh = Knob::heightForWidth (vw), kh = Knob::heightForWidth (kw);
        volume.setBounds (levelS.x, bodyY, vw, kvh);
        pan.setBounds (levelS.x + vw + 6, bodyY, vw, kvh);
        const int stY = bodyY + 12;
        octave.setBounds (keysS.x, stY, sw, 40);
        transpose.setBounds (keysS.x + (sw + 4), stY, sw, 40);
        lowKey.setBounds (keysS.x + 2 * (sw + 4), stY, sw, 40);
        highKey.setBounds (keysS.x + 3 * (sw + 4), stY, sw, 40);
        Knob* env[4] = { &attack, &decay, &sustain, &release };
        for (int i = 0; i < 4; ++i)
            env[i]->setBounds (envS.x + i * (kw + 4), bodyY + 4, kw, kh);
        cutoff.setBounds (filterS.x, bodyY + 4, kw, kh);
        reso.setBounds (filterS.x + kw + 4, bodyY + 4, kw, kh);
        rev.setBounds (sendS.x, bodyY + 4, kw, kh);
        del.setBounds (sendS.x + kw + 4, bodyY + 4, kw, kh);
        repeat.setBounds (repS.x, bodyY + 6, repS.w, 26);
        repeatDiv.setBounds (repS.x, bodyY + 40, repS.w, 26);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (colours::bg);
        drawPlate (g, getLocalBounds().toFloat(), colours::panelHi, colours::panel);
        g.setFont (numberFont);
        g.setColour (colours::amber.withAlpha (0.8f));
        if (slot < rk::maxModules)
            g.drawText (juce::String (slot + 1), juce::Rectangle<float> ((float) margin + 30.0f, 10.0f, 18.0f, 28.0f),
                        juce::Justification::centred, false);
        else
            g.drawText ("T" + juce::String (slot - rk::maxModules + 1), juce::Rectangle<float> ((float) margin, 10.0f, 46.0f, 28.0f),
                        juce::Justification::centred, false);

        g.setFont (statusFont);
        g.setColour (statusWarning ? colours::warnText : colours::dim);
        g.drawText (statusText, statusArea.reduced (4.0f, 0.0f), juce::Justification::centredLeft, true);

        g.setColour (colours::lineSoft);
        g.fillRect (juce::Rectangle<float> ((float) margin, 42.0f, (float) (baseWidth - 2 * margin), 1.0f));
        drawTitle (g, *fonts, "LEVEL", levelS, bodyTitleY);
        drawTitle (g, *fonts, "KEYS", keysS, bodyTitleY);
        drawTitle (g, *fonts, currentEngine == rk::engineSfz ? "ENVELOPE (bank's own)" : "ENVELOPE", envS, bodyTitleY);
        drawTitle (g, *fonts, "FILTER", filterS, bodyTitleY);
        if (slot < rk::maxModules)
            drawTitle (g, *fonts, "SENDS", sendS, bodyTitleY);
        drawTitle (g, *fonts, "REPEAT", repS, bodyTitleY);
        for (const int x : { (levelS.x + levelS.w + keysS.x) / 2, (keysS.x + keysS.w + envS.x) / 2,
                             (envS.x + envS.w + filterS.x) / 2, (filterS.x + filterS.w + sendS.x) / 2,
                             (sendS.x + sendS.w + repS.x) / 2 })
            drawRule (g, x, bodyTitleY, cardH - 10);
    }

    /** Engine-specific controls, status, activity (the editor's 30 Hz timer). */
    void refresh()
    {
        const int e = juce::jlimit (0, 2, juce::roundToInt (sp (rk::pEngine).convertFrom0to1 (sp (rk::pEngine).getValue())));
        if (e != currentEngine)
        {
            currentEngine = e;
            preset.setVisible (e == rk::engineAnalog);
            gmSound.setVisible (e == rk::engineGm);
            gmFont.setVisible (e == rk::engineGm);
            sfzBank.setVisible (e == rk::engineSfz);
            loadButton.setVisible (e != rk::engineAnalog);
            for (juce::Component* c : std::initializer_list<juce::Component*> { &attack, &decay, &sustain, &release })
                c->setAlpha (e == rk::engineSfz ? 0.45f : 1.0f);
            const juce::String envTip = e == rk::engineGm
                ? "Envelope, relative to the SoundFont's own: at the defaults (2 ms, 80 ms, 100 %, 350 ms) the instrument "
                  "plays as designed; turning A / D / R scales its times, S lowers its sustain."
                : e == rk::engineSfz ? "Not used by SFZ banks: each region has its own envelope (as on the web rack)."
                                     : "Amp envelope of the analog synth (attack, decay, sustain, release).";
            for (auto* k : { &attack, &decay, &sustain, &release })
                k->setTooltip (envTip);
            resized();
            repaint();
        }
        const auto st = processor.getModuleStatus (slot);
        juce::String text = st.text;
        if (st.detail != shownDetail)
        {
            shownDetail = st.detail;
            statusTip.setTooltip (st.detail);
        }
        if (e == rk::engineGm)
        {
            const int font = juce::roundToInt (sp (rk::pGmFont).convertFrom0to1 (sp (rk::pGmFont).getValue()));
            const auto file = processor.getGmFile (slot);
            gmFont.setOverride (font == gm::fontFile && file.isNotEmpty() ? juce::File (file).getFileNameWithoutExtension()
                                                                          : juce::String());
        }
        else if (e == rk::engineSfz)
        {
            const int bank = juce::roundToInt (sp (rk::pSfzBank).convertFrom0to1 (sp (rk::pSfzBank).getValue()));
            const auto file = processor.getSfzFile (slot);
            sfzBank.setOverride (bank == rk::sfzFileChoice() && file.isNotEmpty() ? juce::File (file).getFileNameWithoutExtension()
                                                                                  : juce::String());
        }
        if (text != statusText || st.warning != statusWarning)
        {
            statusText = text;
            statusWarning = st.warning;
            repaint (statusArea.getSmallestIntegerContainer());
        }
        const float db = processor.getRackMeters().peakDb[slot].load (std::memory_order_relaxed);
        activity.setLit (db > -60.0f);
        up.setEnabled (slot > 0);
        down.setEnabled (slot < processor.getModuleCount() - 1);
        remove.setEnabled (processor.getModuleCount() > 1);
    }

private:
    juce::RangedAudioParameter& sp (int p) const { return processor.slotParam (slot, p); }

    void chooseFile()
    {
        const bool gmEngine = currentEngine == rk::engineGm;
        chooser = std::make_unique<juce::FileChooser> (gmEngine ? "Load a SoundFont (.sf2)" : "Load an SFZ bank (.sfz)",
                                                       gmEngine ? processor.getSoundFontFolder() : juce::File(),
                                                       gmEngine ? "*.sf2" : "*.sfz");
        juce::Component::SafePointer<ModuleCard> safe (this);
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [safe, gmEngine] (const juce::FileChooser& fc)
                              {
                                  if (safe == nullptr)
                                      return;
                                  const auto f = fc.getResult();
                                  if (! f.existsAsFile())
                                      return;
                                  if (gmEngine)
                                      safe->processor.setGmFile (safe->slot, f);
                                  else
                                      safe->processor.setSfzFile (safe->slot, f);
                              });
    }

    JamRackProcessor& processor;
    const int slot;
    LedButton power;
    Segmented engine;
    ui::ChoiceSelector preset, gmSound, gmFont, sfzBank;
    ui::SquareButton loadButton;
    juce::ToggleButton play { "PLAY" };
    juce::ButtonParameterAttachment playAttachment;
    ui::LatchButton solo;
    ui::SquareButton up, down, remove;
    Knob volume, pan;
    ui::CompactStepper octave, transpose, lowKey, highKey;
    Knob attack, decay, sustain, release, cutoff, reso, rev, del;
    juce::ToggleButton repeat { "ON" };
    juce::ButtonParameterAttachment repeatAttachment;
    ui::ChoiceSelector repeatDiv;
    ActivityLed activity;
    struct TipArea final : public juce::Component, public juce::SettableTooltipClient {} statusTip;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::SharedResourcePointer<Fonts> fonts;
    juce::Font statusFont { juce::FontOptions {} }, numberFont { juce::FontOptions {} };
    juce::Rectangle<float> statusArea;
    juce::String statusText, shownDetail;
    bool statusWarning = false;
    int currentEngine = -1;
};

//==============================================================================
// + ANALOG / + GM / + SFZ, the SoundFont folder, the build label
class JamRackEditor::AddBar final : public juce::Component
{
public:
    explicit AddBar (JamRackProcessor& p)
        : processor (p),
          addAnalog ("+ ANALOG", 14.0f), addGm ("+ GM", 14.0f), addSfz ("+ SFZ", 14.0f), folderButton ("Folder...", 13.0f),
          footer (JamRackProcessor::buildLabel())
    {
        setOpaque (true);
        addAnalog.onClick = [this] { processor.addModule (rk::engineAnalog); };
        addGm.onClick = [this] { processor.addModule (rk::engineGm); };
        addSfz.onClick = [this] { processor.addModule (rk::engineSfz); };
        folderButton.onClick = [this] { chooseFolder(); };
        addAnalog.setTooltip ("Add an ANALOG module (Supersaw Lead), at the end of the rack (8 modules at most).");
        addGm.setTooltip ("Add a GM module (General MIDI, GeneralUser GS).");
        addSfz.setTooltip ("Add an SFZ module (808 Kit).");
        folderButton.setTooltip ("The folder where GeneralUser-GS.sf2 and MuseScore_General.sf2 are found "
                                 "(shared by JamRack FX, Inst and the app on this computer).");
        for (juce::Component* c : std::initializer_list<juce::Component*> { &addAnalog, &addGm, &addSfz, &folderButton, &footer })
            addAndMakeVisible (c);
        labelFont = fonts->get (Face::labelSemi, 12.0f, 0.2f);
        pathFont = fonts->get (Face::mono, 11.5f);
    }

    void resized() override
    {
        addAnalog.setBounds (margin, 10, 110, 30);
        addGm.setBounds (margin + 118, 10, 80, 30);
        addSfz.setBounds (margin + 206, 10, 80, 30);
        folderButton.setBounds (baseWidth - margin - 96, 10, 96, 30);
        footer.setBounds (margin, addBarH + 2, baseWidth - 2 * margin, 16);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (colours::bg);
        g.setFont (labelFont);
        g.setColour (colours::dim);
        g.drawText ("SOUNDFONTS", juce::Rectangle<float> ((float) margin + 310.0f, 10.0f, 90.0f, 30.0f),
                    juce::Justification::centredLeft, false);
        g.setFont (pathFont);
        g.setColour (folderOk ? colours::lcdTxt : colours::warnText);
        g.drawText (folderText, juce::Rectangle<float> ((float) margin + 400.0f, 10.0f, (float) (baseWidth - margin - 100) - (margin + 400.0f), 30.0f),
                    juce::Justification::centredLeft, true);
    }

    void refresh()
    {
        const int n = processor.getModuleCount();
        for (auto* b : { &addAnalog, &addGm, &addSfz })
            b->setEnabled (n < JamRackProcessor::maxModules);
        const auto folder = processor.getSoundFontFolder();
        const bool gu = folder.getChildFile (gm::fontFileName (gm::fontGeneralUser)).existsAsFile();
        const bool ms = folder.getChildFile (gm::fontFileName (gm::fontMuseScore)).existsAsFile();
        const juce::String text = folder.getFullPathName() + "   (" + (gu ? "GeneralUser GS" : "no GeneralUser GS")
                                + (ms ? ", MuseScore General)" : ", no MuseScore General)");
        if (text != folderText || gu != folderOk)
        {
            folderText = text;
            folderOk = gu;
            repaint();
        }
    }

private:
    void chooseFolder()
    {
        chooser = std::make_unique<juce::FileChooser> ("SoundFont folder", processor.getSoundFontFolder());
        juce::Component::SafePointer<AddBar> safe (this);
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                              [safe] (const juce::FileChooser& fc)
                              {
                                  if (safe != nullptr && fc.getResult().isDirectory())
                                      safe->processor.setSoundFontFolder (fc.getResult());
                              });
    }

    JamRackProcessor& processor;
    ui::SquareButton addAnalog, addGm, addSfz, folderButton;
    Footer footer;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::SharedResourcePointer<Fonts> fonts;
    juce::Font labelFont { juce::FontOptions {} }, pathFont { juce::FontOptions {} };
    juce::String folderText;
    bool folderOk = false;
};

//==============================================================================
class JamRackEditor::Content final : public juce::Component
{
public:
    explicit Content (JamRackProcessor& p) : guitar (p), play (p), output (p), addBar (p)
    {
        setOpaque (true);
        addAndMakeVisible (guitar);
        addAndMakeVisible (play);
        addAndMakeVisible (output);
        for (int s = 0; s < JamRackProcessor::maxModules; ++s)
        {
            cards[s] = std::make_unique<ModuleCard> (p, s);
            addChildComponent (*cards[s]);
        }
        addAndMakeVisible (addBar);
    }

    void paint (juce::Graphics& g) override { g.fillAll (colours::bg); }

    /** Group A (GUITAR, PLAY, OUTPUT) and group B (the modules, the add bar), at 100 %. */
    static int heightA() { return guitarH + jamrack::ui::PlayPanel::height + outputH; }
    static int heightB (int count) { return count * (cardH + cardGap) + addBarH + footerH; }
    static int heightFor (int count) { return heightA() + heightB (count); }

    /** At 100 %: one column (A over B) or two (A | B). */
    void layout (int count, int columns = 1)
    {
        int y = 0;
        guitar.setBounds (0, y, baseWidth, guitarH);
        y += guitarH;
        play.setBounds (0, y, baseWidth, jamrack::ui::PlayPanel::height);
        y += jamrack::ui::PlayPanel::height;
        output.setBounds (0, y, baseWidth, outputH);
        y += outputH;
        int x = 0;
        if (columns == 2)
        {
            x = baseWidth + jamrack::layout::ArrangeParams().gap;
            y = 0;
        }
        for (int s = 0; s < JamRackProcessor::maxModules; ++s)
        {
            cards[s]->setVisible (s < count);
            if (s < count)
            {
                cards[s]->setBounds (x, y, baseWidth, cardH);
                y += cardH + cardGap;
            }
        }
        addBar.setBounds (x, y, baseWidth, addBarH + footerH);
        if (columns == 2)
            setSize (2 * baseWidth + jamrack::layout::ArrangeParams().gap, juce::jmax (heightA(), heightB (count)));
        else
            setSize (baseWidth, heightFor (count));
    }

    GuitarPanel guitar;
    jamrack::ui::PlayPanel play;
    OutputPanel output;
    std::unique_ptr<ModuleCard> cards[JamRackProcessor::maxModules];
    AddBar addBar;
};

#if JAMRACK_WITH_LOOPER
//==============================================================================
// The app: RACK | LOOPER, the PLAY INTO indication, the looper's state in a word, the keys
class JamRackEditor::TabBar final : public juce::Component
{
public:
    explicit TabBar (JamRackEditor& e)
        : editor (e), rackTab ("RACK", 13.0f), looperTab ("LOOPER", 13.0f)
    {
        setOpaque (true);
        rackTab.setClickingTogglesState (false);
        rackTab.onClick = [this] { editor.showLooper (false); };
        looperTab.onClick = [this] { editor.showLooper (true); };
        rackTab.setTooltip ("The rack: the guitar, the output, the modules.");
        looperTab.setTooltip ("The looper: six tracks, one instrument each, the metronome, the footswitches, the recorder.");
        for (auto* b : { &rackTab, &looperTab })
        {
            b->setWantsKeyboardFocus (false);
            addAndMakeVisible (*b);
        }
        playLabel.setFont (fonts->get (Face::monoMedium, 13.0f));
        stateLabel.setFont (fonts->get (Face::mono, 11.0f));
        stateLabel.setColour (juce::Label::textColourId, colours::dim);
        for (auto* l : { &playLabel, &stateLabel })
        {
            l->setBorderSize ({ 0, 0, 0, 0 });
            l->setMinimumHorizontalScale (1.0f);
            l->setInterceptsMouseClicks (false, false);
            l->setJustificationType (juce::Justification::centredLeft);
            addAndMakeVisible (*l);
        }
    }

    void resized() override
    {
        rackTab.setBounds (margin, 5, 84, 28);
        looperTab.setBounds (margin + 90, 5, 96, 28);
        const int x = margin + 200;
        const int avail = juce::jmax (0, getWidth() - margin - x);
        // the PLAY INTO box: up to 520, leaving up to 330 to the looper's state
        const int boxW = juce::jlimit (juce::jmin (avail, 220), 520, avail - 340);
        box = juce::Rectangle<float> ((float) x, 5.0f, (float) boxW, 28.0f);
        playLabel.setBounds (box.reduced (10.0f, 0.0f).toNearestInt());
        stateLabel.setBounds (juce::Rectangle<int> (x + boxW + 10, 5, juce::jmax (0, avail - boxW - 10), 28));
        fitTexts();
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (colours::bgDeep);
        const bool looper = editor.isShowingLooper();
        const auto tab = (looper ? looperTab : rackTab).getBounds().toFloat();
        g.setColour (colours::amber);
        g.fillRect (tab.getX() + 6.0f, tab.getBottom() + 1.0f, tab.getWidth() - 12.0f, 2.0f);
        if (box.getWidth() > 20.0f)
            drawRecessed (g, box, 5.0f, colours::lcdBg);
    }

    void refresh()
    {
        auto& p = editor.processor;
        auto& m = p.getLooper().meters;
        const auto relaxed = std::memory_order_relaxed;
        const int a = m.armed.load (relaxed);
        const auto text = jamrack::ui::LooperPanel::playIntoText (p, a);
        bool rec = false;
        if (a >= 0)
        {
            const int mode = m.tracks[a].mode.load (relaxed);
            rec = mode == (int) jamrack::looper::Mode::rec || mode == (int) jamrack::looper::Mode::dub || m.countInBeats.load (relaxed) > 0;
        }
        juce::StringArray st;
        if (m.countInBeats.load (relaxed) > 0)
            st.add ("COUNT-IN " + juce::String (m.countInBeats.load (relaxed)));
        else if (m.recording.load (relaxed))
            st.addArray (juce::StringArray { "recording", "rec" });
        else if (m.running.load (relaxed))
            st.addArray (juce::StringArray { "playing", "play" });
        else if (std::any_of (std::begin (m.tracks), std::end (m.tracks), [] (const auto& t) { return t.has.load (std::memory_order_relaxed); }))
            st.addArray (juce::StringArray { "loops stopped", "stopped" });
        else
            st.addArray (juce::StringArray { "keys: 1-6 arm, Enter rec / play, Ctrl+Z undo", "1-6 arm, Enter rec, Ctrl+Z undo", "1-6 arm, Enter rec", "" });
        if (text != playInto || st != state || a != armed || rec != recording)
        {
            playInto = text;
            state = st;
            armed = a;
            recording = rec;
            playLabel.setColour (juce::Label::textColourId, armed >= 0 ? (recording ? colours::red : colours::amber) : colours::lcdTxt);
            fitTexts();
            repaint();
        }
    }

private:
    void fitTexts()
    {
        // "PLAY INTO: TRACK 3 · ANALOG Supersaw Lead", then without "PLAY INTO: ", then the track alone
        juce::StringArray play { playInto };
        const auto rest = playInto.fromFirstOccurrenceOf ("PLAY INTO: ", false, false);
        if (rest.isNotEmpty())
            play.add (rest);
        const juce::String dot (juce::CharPointer_UTF8 (" \xc2\xb7 "));
        if (rest.contains (dot))
            play.add (rest.upToFirstOccurrenceOf (dot, false, false));
        playLabel.setText (jamrack::layout::firstThatFits (playLabel.getFont(), (float) playLabel.getWidth(), play), juce::dontSendNotification);
        stateLabel.setText (jamrack::layout::firstThatFits (stateLabel.getFont(), (float) stateLabel.getWidth(), state), juce::dontSendNotification);
    }

    JamRackEditor& editor;
    juce::SharedResourcePointer<Fonts> fonts;
    ui::SquareButton rackTab, looperTab;
    juce::Label playLabel, stateLabel;
    juce::Rectangle<float> box;
    juce::String playInto;
    juce::StringArray state;
    int armed = -2;
    bool recording = false;
};

std::unique_ptr<juce::Component> JamRackEditor::createTrackCard (int track)
{
    auto card = std::make_unique<ModuleCard> (processor, rk::maxModules + juce::jlimit (0, rk::numTracks - 1, track));
    card->setSize (baseWidth, cardH);
    trackCard = card.get();
    return card;
}

void JamRackEditor::showLooper (bool on)
{
    if (on == looperShown)
        return;
    looperShown = on;
    viewport.setViewPosition (0, 0);
    layoutContent();
    tabBar->repaint();
    refresh (true);
}

void JamRackEditor::editTrack (int track)
{
    looperPanel->editTrack (track);
}

void JamRackEditor::showTrackNotes (int track)
{
    if (track >= 0)
        looperPanel->showNotes (track);
    else
        looperPanel->hideNotes();
}

jamrack::ui::PianoRoll* JamRackEditor::getPianoRoll() const { return looperPanel != nullptr ? looperPanel->getPianoRoll() : nullptr; }
#endif

//==============================================================================
JamRackEditor::JamRackEditor (JamRackProcessor& p)
    : AudioProcessorEditor (p),
      processor (p)
{
    setLookAndFeel (&lnf);
    setOpaque (true);
    content = std::make_unique<Content> (p);
    holder.addAndMakeVisible (*content);
    viewport.setViewedComponent (&holder, false);
    viewport.setScrollBarsShown (true, true);      // each one only when needed
    viewport.setScrollBarThickness (scrollbarWidth);
    for (auto* bar : { &viewport.getVerticalScrollBar(), &viewport.getHorizontalScrollBar() })
        bar->setColour (juce::ScrollBar::thumbColourId, colours::line.brighter (0.4f));
    addAndMakeVisible (viewport);

    // a host's frame or the corner: any size from minWidth x minHeight (the view scrolls)
    constrainer.setSizeLimits (minWidth, minHeight, maxSize, maxSize);
    setConstrainer (&constrainer);
    setResizable (true, false);
    grip = std::make_unique<juce::ResizableCornerComponent> (this, &constrainer);
    grip->setTitle ("Resize");
    addAndMakeVisible (*grip);

    lastBad = p.guitar.meters.badSamples.load (std::memory_order_relaxed);
    lastDropped = p.guitar.meters.droppedEvents.load (std::memory_order_relaxed);
    shownCount = p.getModuleCount();
    content->layout (shownCount);
   #if JAMRACK_WITH_LOOPER
    // the app: RACK | LOOPER tabs over the view, the PLAY INTO indication
    tabBar = std::make_unique<TabBar> (*this);
    addAndMakeVisible (*tabBar);
    looperPanel = std::make_unique<jamrack::ui::LooperPanel> (p, [this] (int track) { return createTrackCard (track); });
    looperPanel->onHeightChange = [this] { layoutContent(); };
    holder.addChildComponent (*looperPanel);
   #endif
    // the size kept in the state, else the default (smaller on a small screen)
    int w = p.editorWidth.load(), h = p.editorHeight.load();
    if (w <= 0 || h <= 0)
    {
        w = defaultWidth;
        h = defaultHeight;
        if (const auto* d = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())
        {
            w = juce::jmin (w, juce::roundToInt (d->userBounds.getWidth() * 0.9f));
            h = juce::jmin (h, juce::roundToInt (d->userBounds.getHeight() * 0.85f));
        }
    }
    setSize (juce::jlimit (minWidth, maxSize, w), juce::jlimit (minHeight, maxSize, h));
    refresh (true);
    startTimerHz (30);
}

JamRackEditor::~JamRackEditor()
{
    stopTimer();
    grip = nullptr;
    viewport.setViewedComponent (nullptr, false);
   #if JAMRACK_WITH_LOOPER
    looperPanel = nullptr;
    tabBar = nullptr;
   #endif
    content = nullptr;
    setLookAndFeel (nullptr);
}

int JamRackEditor::contentHeight() const { return Content::heightFor (processor.getModuleCount()); }

void JamRackEditor::setEmbedded (bool e)
{
    embedded = e;
    if (grip != nullptr)
        grip->setVisible (! embedded);
    resized();
}

juce::Component* JamRackEditor::getViewComponent() const noexcept
{
   #if JAMRACK_WITH_LOOPER
    if (looperShown && looperPanel != nullptr)
        return looperPanel.get();
   #endif
    return content.get();
}

void JamRackEditor::paint (juce::Graphics& g)
{
    g.fillAll (colours::bg);
}

float JamRackEditor::getDisplayScale() const
{
    if (displayScaleOverride > 0.0f)
        return displayScaleOverride;
    // the window's display (Windows' 100 / 125 / 150 %), times any transform the host puts on the editor
    float s = juce::Component::getApproximateScaleFactorForComponent (this);
    if (auto* peer = getPeer())
        s *= (float) peer->getPlatformScaleFactor();
    else if (const auto* d = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())
        s *= (float) d->scale;
    return std::isfinite (s) ? juce::jlimit (0.5f, 4.0f, s) : 1.0f;
}

void JamRackEditor::setDisplayScaleOverride (float scale)
{
    displayScaleOverride = juce::jmax (0.0f, scale);
    layoutContent();
}

void JamRackEditor::arrangeView (int viewW, int viewH)
{
    jamrack::layout::ArrangeParams params;
    params.minScale = jamrack::layout::minScaleFor (layoutDisplayScale);
    arrangement = jamrack::layout::arrange (viewW, viewH, Content::heightA(), Content::heightB (shownCount), params);
}

void JamRackEditor::layoutContent()
{
    if (content == nullptr || inLayout)
        return;
    const juce::ScopedValueSetter<bool> guard (inLayout, true);
    const int vw = viewport.getWidth(), vh = viewport.getHeight();
    layoutDisplayScale = getDisplayScale();
   #if JAMRACK_WITH_LOOPER
    if (looperPanel != nullptr)
    {
        content->setVisible (! looperShown);
        looperPanel->setVisible (looperShown);
        if (looperShown)
        {
            // the LOOPER lays itself out (its arrange view takes the height left)
            looperPanel->setMinScale (jamrack::layout::minScaleFor (layoutDisplayScale));
            looperPanel->setTransform ({});
            looperPanel->layoutFor (vw, vh);
            bool vScroll = looperPanel->getHeight() > vh;
            if (vScroll)
                looperPanel->layoutFor (vw - scrollbarWidth, vh);
            const bool hScroll = looperPanel->getWidth() > vw - (vScroll ? scrollbarWidth : 0);
            if (hScroll && ! vScroll && looperPanel->getHeight() > vh - scrollbarWidth)
            {
                vScroll = true;
                looperPanel->layoutFor (vw - scrollbarWidth, vh - scrollbarWidth);
            }
            const int viewW = vw - (vScroll ? scrollbarWidth : 0);
            const int viewH = vh - (hScroll ? scrollbarWidth : 0);
            arrangement.columns = looperPanel->columnsUsed();
            arrangement.scale = looperPanel->panelScale();
            arrangement.width = looperPanel->getWidth();
            arrangement.height = looperPanel->getHeight();
            arrangement.designWidth = baseWidth;
            arrangement.designHeight = arrangement.height;
            arrangement.visible = juce::jmin (1.0f, (float) viewH / (float) juce::jmax (1, arrangement.height));
            looperPanel->setTopLeftPosition (0, 0);
            holder.setSize (juce::jmax (viewW, arrangement.width), juce::jmax (viewH, arrangement.height));
            return;
        }
    }
   #endif
    // without the vertical scroll bar if everything fits, else with it; sideways only under 90 %
    arrangeView (vw, vh);
    if (arrangement.height > vh)
        arrangeView (vw - scrollbarWidth, vh);
    bool vScroll = arrangement.height > vh;
    const bool hScroll = arrangement.width > vw - (vScroll ? scrollbarWidth : 0);
    if (hScroll && arrangement.height > vh - scrollbarWidth)
        vScroll = true;
    const int viewW = vw - (vScroll ? scrollbarWidth : 0);
    const int viewH = vh - (hScroll ? scrollbarWidth : 0);
    content->layout (shownCount, arrangement.columns);
    const float s = arrangement.scale;
    const int holderW = juce::jmax (viewW, arrangement.width);
    const int x0 = (holderW - arrangement.width) / 2;
    content->setTransform (juce::AffineTransform::scale (s).translated ((float) x0, 0.0f));
    holder.setSize (holderW, juce::jmax (viewH, arrangement.height));
}

void JamRackEditor::resized()
{
    auto r = getLocalBounds();
   #if JAMRACK_WITH_LOOPER
    if (tabBar != nullptr)
    {
        // the tab bar at the window's width, a little larger on large windows
        tabScale = jamrack::layout::chromeScale (getWidth());
        const int barH = juce::roundToInt ((float) tabBarHeight * tabScale);
        tabBar->setTransform (juce::AffineTransform::scale (tabScale));
        tabBar->setBounds (0, 0, (int) std::floor ((float) getWidth() / tabScale), tabBarHeight);
        r.removeFromTop (barH);
    }
   #endif
    viewport.setBounds (r);
    layoutContent();
    if (grip != nullptr)
        grip->setBounds (getWidth() - 16, getHeight() - 16, 16, 16);
    if (! embedded)
    {
        processor.editorWidth.store (getWidth());
        processor.editorHeight.store (getHeight());
    }
}

juce::String JamRackEditor::statusText (const jamrack::GuitarToMidi::Meters& m, bool poly, bool bypassed, int shift,
                                        bool soundOn, bool midiOutOn)
{
    const auto relaxed = std::memory_order_relaxed;
    const juce::String dot (juce::CharPointer_UTF8 (" \xc2\xb7 "));
    if (bypassed)
        return "BYPASSED" + dot + "guitar passes, no sound, no MIDI";
    if (! soundOn && ! midiOutOn)
        return "SOUND and MIDI OUT off" + dot + "nothing plays";
    if (poly)
    {
        const juce::String polyBeta (juce::CharPointer_UTF8 ("POLY \xce\xb2"));
        if (! m.polyReady.load (relaxed))
            return polyBeta + dot + juce::String (juce::CharPointer_UTF8 ("loading\xe2\x80\xa6"));
        if (m.eco.load (relaxed))
            return polyBeta + dot + "ECO: lighter analysis";
        return polyBeta + dot + (! soundOn ? "MIDI only (SOUND off)" : ! midiOutOn ? "sound only (MIDI OUT off)" : "plucked notes only");
    }
    const int out = m.noteOut.load (relaxed);
    if (shift != 0 && m.notesHeld.load (relaxed) > 0 && out >= 0)
        return EngineDisplay::noteName (out - shift) + juce::String (juce::CharPointer_UTF8 (" \xe2\x86\x92 "))
             + EngineDisplay::noteName (out) + dot + "MIDI " + juce::String (out);
    if (! soundOn)
        return "Listening" + dot + "MIDI only (SOUND off)";
    if (! midiOutOn)
        return "Listening" + dot + "sound only (MIDI OUT off)";
    return "Listening";
}

void JamRackEditor::refresh (bool instant)
{
    if (content == nullptr)
        return;
    const auto relaxed = std::memory_order_relaxed;
    auto& gp = content->guitar;
    const auto& m = processor.guitar.meters;
    const auto value = [this] (const char* id) { return processor.apvts.getRawParameterValue (id)->load (std::memory_order_relaxed); };
    const bool poly = value (mid::mode) >= 0.5f;
    const bool bypassed = value (mid::bypass) >= 0.5f;
    const bool soundOn = value (jid::sound) >= 0.5f;
    const bool midiOutOn = value (jid::midiOut) >= 0.5f;
    const int held = m.notesHeld.load (relaxed);
    const int noteOut = m.noteOut.load (relaxed);

    // the module count: cards shown / hidden, the content's height
    const int count = processor.getModuleCount();
    if (count != shownCount)
    {
        shownCount = count;
        content->layout (count, arrangement.columns);
        layoutContent();
    }
    // the window moved to a display of another scale (100 / 125 / 150 %): another readable minimum
    if (std::abs (getDisplayScale() - layoutDisplayScale) > 0.01f)
        layoutContent();

    float db = m.db.load (relaxed);
    db = std::isfinite (db) ? juce::jmax (db, -60.0f) : -60.0f;
    shownDb = (instant || db >= shownDb) ? db : juce::jmax (db, shownDb - 1.2f);

    EngineView v;
    v.poly = poly;
    v.bypassed = bypassed;
    v.polyReady = m.polyReady.load (relaxed);
    if (const float midiF = m.midiF.load (relaxed); ! poly && std::isfinite (midiF))
    {
        v.note = juce::jlimit (0, 127, (int) std::lround (midiF));
        v.cents = juce::jlimit (-50, 50, (int) std::lround ((midiF - (float) v.note) * 100.0f));
    }
    if (! poly && ! bypassed && held > 0 && noteOut >= 0)
        v.heldNote = noteOut;
    v.litSegments = EngineDisplay::segmentsForDb (shownDb);
    v.levelDb = juce::roundToInt (shownDb);
    v.notes = m.notesSent.load (relaxed);
    if (const float lat = m.latMs.load (relaxed); lat > 0.0f && std::isfinite (lat))
        v.trkMs = juce::roundToInt (lat);
    v.voices = m.voices.load (relaxed);
    if (const float budget = m.budgetMs.load (relaxed), hop = m.hopMs.load (relaxed);
        budget > 0.0f && std::isfinite (budget) && std::isfinite (hop))
        v.cpuPct = juce::jlimit (0, 999, juce::roundToInt (100.0f * hop / budget));
    v.eco = m.eco.load (relaxed);
    if (! viewShown || v != gp.display.getView())
        gp.display.setView (v);

    // the rack readout (its level falls ~36 dB/s like the input meter)
    float sdb = processor.synthMeters.peakDb.load (relaxed);
    sdb = std::isfinite (sdb) ? juce::jmax (sdb, -60.0f) : -60.0f;
    shownSynthDb = (instant || sdb >= shownSynthDb) ? sdb : juce::jmax (sdb, shownSynthDb - 1.2f);
    content->output.readout.setValues (processor.synthMeters.voices.load (relaxed), shownSynthDb, soundOn, bypassed);
    const auto& rm = processor.getRackMeters();
    content->output.setTempoInfo (rm.hostTempo.load (relaxed), rm.tempoUsed.load (relaxed));
    for (auto* c : { &content->output.level, &content->output.volume })
        c->setAlpha (soundOn ? 1.0f : 0.45f);

    for (int s = 0; s < count; ++s)
        content->cards[s]->refresh();
    content->addBar.refresh();
    content->play.refresh();
   #if JAMRACK_WITH_LOOPER
    tabBar->refresh();
    if (looperShown)
    {
        looperPanel->refresh();
        if (instant && looperPanel->getArrange() != nullptr)
            looperPanel->getArrange()->refreshNow();      // the tools: no message loop, no timer
        if (trackCard != nullptr)
            trackCard->refresh();
    }
   #endif

    const int bad = m.badSamples.load (relaxed), dropped = m.droppedEvents.load (relaxed);
    if (bad != lastBad || dropped != lastDropped || ! viewShown)
    {
        if (bad > lastBad)
            warning = "Input glitch: bad samples silenced";
        if (dropped > lastDropped)
            warning = "MIDI overflow: events dropped";
        if (bad > lastBad || dropped > lastDropped)
            warningLeft = 90;
        lastBad = bad;
        lastDropped = dropped;
        juce::String tip ("Status of the engine.");
        if (bad > 0)
            tip << " Since the plugin was loaded: " << bad << " bad input samples (NaN or infinite) replaced by silence.";
        if (dropped > 0)
            tip << " Engine events dropped: " << dropped << " (should stay 0).";
        gp.lcd.setTooltip (tip);
    }

    const int shift = juce::roundToInt (value (mid::octave)) * 12 + juce::roundToInt (value (mid::transpose));
    const bool shiftedNote = ! poly && shift != 0 && held > 0 && noteOut >= 0;
    const juce::int64 key = (juce::int64) bypassed | ((juce::int64) poly << 1) | ((juce::int64) v.polyReady << 2)
                          | ((juce::int64) (poly && v.eco) << 3) | ((juce::int64) soundOn << 4) | ((juce::int64) midiOutOn << 5)
                          | (shiftedNote ? (((juce::int64) (noteOut + 1) << 6) | ((juce::int64) (shift + 64) << 14)) : 0);
    if (key != lastStatusKey)
    {
        lastStatusKey = key;
        status = statusText (m, poly, bypassed, shift, soundOn, midiOutOn);
    }
    if (warningLeft > 0)
    {
        --warningLeft;
        gp.lcd.setText (warning, true);
    }
    else
    {
        gp.lcd.setText (status, false);
    }
    viewShown = true;

    if ((int) poly != lastPoly)
    {
        lastPoly = (int) poly;
        gp.setPolyLook (poly);
    }

    int mark = -1;
    if (poly && ! bypassed && v.polyReady && juce::roundToInt (value (mid::style)) == midpluck::params::styleAuto)
    {
        const int now = m.polyStyle.load (relaxed);
        if (now == (int) midpluck::poly::Style::Chords) mark = midpluck::params::styleChords;
        else if (now == (int) midpluck::poly::Style::Lines) mark = midpluck::params::styleLines;
    }
    gp.style.setMarked (mark);

    if (lastNotes >= 0 && v.notes != lastNotes && ! bypassed)
        activityFrames = 5;
    else if (activityFrames > 0)
        --activityFrames;
    lastNotes = v.notes;
    gp.activity.setLit (! bypassed && (held > 0 || activityFrames > 0));
}
