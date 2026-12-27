#include "AppContent.h"

#include "JamRackEditor.h"
#include "ui/Layout.h"
#if JAMRACK_WITH_LOOPER
 #include "ui/LooperPanel.h"
 #include "looper/Project.h"
#endif

namespace jamrack::ui
{
    namespace
    {
        const juce::Colour barBg (0xff1b1713), windowBg (0xff0d0b09);

        void styleButton (juce::TextButton& b)
        {
            b.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff2a241d));
            b.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xff6b4a1c));
            b.setColour (juce::TextButton::textColourOffId, juce::Colour (0xffd8cbb5));
            b.setColour (juce::TextButton::textColourOnId, juce::Colour (0xffffd28a));
            b.setColour (juce::ComboBox::outlineColourId, juce::Colour (0xff3a3128));
            b.setWantsKeyboardFocus (false);
        }

        // white keys from A0 (MIDI 21) to C8 (108): 52
        constexpr int lowestNote = 21, highestNote = 108, totalWhite = 52;

        bool isWhite (int note) noexcept
        {
            const int pc = ((note % 12) + 12) % 12;
            return pc == 0 || pc == 2 || pc == 4 || pc == 5 || pc == 7 || pc == 9 || pc == 11;
        }

        int whiteIndexOf (int note) noexcept
        {
            int n = 0;
            for (int k = lowestNote; k < note; ++k)
                n += isWhite (k) ? 1 : 0;
            return n;
        }

        int noteOfWhiteIndex (int index) noexcept
        {
            int n = 0;
            for (int k = lowestNote; k <= highestNote; ++k)
                if (isWhite (k))
                {
                    if (n == index)
                        return k;
                    ++n;
                }
            return highestNote;
        }
    }

    //==============================================================================
    CaptionKeyboard::CaptionKeyboard (juce::MidiKeyboardState& state, const pckeys::PcKeyboard& keys)
        : juce::MidiKeyboardComponent (state, juce::MidiKeyboardComponent::horizontalKeyboard), pc (keys)
    {
        clearKeyMappings();          // the computer keys go through PcKeyboard (physical positions)
        setWantsKeyboardFocus (false);
        setScrollButtonsVisible (false);   // OCT - / OCT + move the computer keys' octave, the view follows
    }

    void CaptionKeyboard::drawWhiteNote (int note, juce::Graphics& g, juce::Rectangle<float> area, bool isDown, bool isOver,
                                         juce::Colour lineColour, juce::Colour textColour)
    {
        juce::MidiKeyboardComponent::drawWhiteNote (note, g, area, isDown, isOver, lineColour, textColour);
        const auto cap = pc.captionForNote (note);
        if (cap.isEmpty())
            return;
        // under the black keys, where the octave name of a C would be (getWhiteNoteText)
        g.setColour (juce::Colour (0x22ffb454));
        g.fillRect (area.reduced (1.0f, 0.0f).withTrimmedTop (area.getHeight() * getBlackNoteLengthProportion()));
        g.setColour (juce::Colour (0xff7a5626));
        const float px = juce::jlimit (10.0f, 16.0f, juce::jmin (area.getWidth() * 0.5f, area.getHeight() * 0.24f));
        g.setFont (juce::Font (juce::FontOptions (px, juce::Font::bold)));
        g.drawText (cap, area.withTrimmedBottom (2.0f), juce::Justification::centredBottom, false);
    }

    juce::String CaptionKeyboard::getWhiteNoteText (int note)
    {
        return pc.captionForNote (note).isNotEmpty() ? juce::String() : juce::MidiKeyboardComponent::getWhiteNoteText (note);
    }

    void CaptionKeyboard::drawBlackNote (int note, juce::Graphics& g, juce::Rectangle<float> area, bool isDown, bool isOver,
                                         juce::Colour noteFillColour)
    {
        juce::MidiKeyboardComponent::drawBlackNote (note, g, area, isDown, isOver, noteFillColour);
        const auto cap = pc.captionForNote (note);
        if (cap.isEmpty())
            return;
        g.setColour (juce::Colour (0xffffc46b));
        const float px = juce::jlimit (9.0f, 14.0f, juce::jmin (area.getWidth() * 0.6f, area.getHeight() * 0.3f));
        g.setFont (juce::Font (juce::FontOptions (px, juce::Font::bold)));
        g.drawText (cap, area.withTrimmedTop (area.getHeight() - px - 5.0f), juce::Justification::centred, false);
    }

    bool CaptionKeyboard::showsNotes (int lo, int hi) const
    {
        const float x0 = getKeyStartPosition (lo);
        const float x1 = getKeyStartPosition (hi) + getKeyWidth() * (isWhite (hi) ? 1.0f : getBlackNoteWidthProportion());
        return x0 >= -0.5f && x1 <= (float) getWidth() + 0.5f;
    }

    int CaptionKeyboard::visibleWhiteKeys() const
    {
        int n = 0;
        for (int k = lowestNote; k <= highestNote; ++k)
            if (isWhite (k))
            {
                const float x = getKeyStartPosition (k);
                n += x >= -0.5f && x + getKeyWidth() <= (float) getWidth() + 0.5f ? 1 : 0;
            }
        return n;
    }

    //==============================================================================
    AppContent::AppContent (JamRackProcessor& p, juce::PropertySet* s, std::function<void()> showSettings)
        : processor (p), settings (s)
    {
        setOpaque (true);
        editor.reset (processor.createEditorAndMakeActive());
        if (auto* e = getEditor())
            e->setEmbedded (true);         // the window has the borders and the size
        loadKeyboardSettings();
        keyboard = std::make_unique<CaptionKeyboard> (processor.keyboardState, pcKeys);
        keyboard->setAvailableRange (lowestNote, highestNote);
        keyboard->setOctaveForMiddleC (4);
        keyboard->setColour (juce::MidiKeyboardComponent::keyDownOverlayColourId, juce::Colour (0xffffb454));
        keyboard->setColour (juce::MidiKeyboardComponent::mouseOverKeyOverlayColourId, juce::Colour (0x40ffb454));
        addAndMakeVisible (*keyboard);
        wireComputerKeyboard();
        for (int i = 0; i < 3; ++i)
        {
            auto& b = layoutButtons[i];
            b.setButtonText (pckeys::layoutName ((pckeys::Layout) i));
            b.setClickingTogglesState (false);
            styleButton (b);
            b.onClick = [this, i] { setLayout ((pckeys::Layout) i); };
            b.setTooltip ("Letters of the computer keys on the keyboard: AUTO = the layout Windows uses now "
                          "(read again when the window comes to the front), or AZERTY / QWERTY.");
            keyStrip.addAndMakeVisible (b);
        }
        for (auto* b : { &octDown, &octUp })
        {
            styleButton (*b);
            keyStrip.addAndMakeVisible (*b);
        }
        octDown.onClick = [this] { shiftOctave (-1); };
        octUp.onClick = [this] { shiftOctave (+1); };
        octDown.setTooltip ("The computer keys play one octave lower (also: the key left of X, W on AZERTY, Z on QWERTY).");
        octUp.setTooltip ("The computer keys play one octave higher (also: X).");
        keyInfo.setColour (juce::Label::textColourId, juce::Colour (0xcc94876f));
        keyInfo.setFont (juce::Font (juce::FontOptions (12.0f)));
        keyInfo.setBorderSize ({ 0, 4, 0, 4 });
        keyInfo.setMinimumHorizontalScale (1.0f);
        keyStrip.addAndMakeVisible (keyInfo);
        pcKeys.refreshCaptions();
        juce::Desktop::getInstance().addFocusChangeListener (this);
        styleButton (settingsButton);
        settingsButton.onClick = [cb = std::move (showSettings)] { if (cb) cb(); };
        topBar.addAndMakeVisible (settingsButton);
        info.setColour (juce::Label::textColourId, juce::Colour (0xffece3d3));
        info.setFont (juce::Font (juce::FontOptions (13.0f)));
        info.setBorderSize ({ 0, 4, 0, 4 });
        info.setMinimumHorizontalScale (1.0f);
        topBar.addAndMakeVisible (info);
        styleButton (projectButton);
        projectButton.setTooltip ("The project: the looper's tracks (their sound and their notes) and every setting, in one file. "
                                  "New, Open, Save, Save as. A star: loops not saved yet.");
        projectButton.onClick = [this] { showProjectMenu(); };
        topBar.addAndMakeVisible (projectButton);
        savedSerial = -1;          // nothing saved yet: loops already there are not saved
        refreshProject();
        startTimerHz (4);
        for (auto* c : { &topBar, &keyStrip })
        {
            c->setInterceptsMouseClicks (false, true);
            addAndMakeVisible (*c);
        }
        if (editor != nullptr)
            addAndMakeVisible (*editor);
        setWantsKeyboardFocus (true);
        updateKeyInfo();
    }

    AppContent::~AppContent()
    {
        stopTimer();
        chooser = nullptr;
        juce::Desktop::getInstance().removeFocusChangeListener (this);
        pcKeys.releaseAll();
        if (editor != nullptr)
        {
            processor.editorBeingDeleted (editor.get());
            editor = nullptr;
        }
    }

    JamRackEditor* AppContent::getEditor() const noexcept { return dynamic_cast<JamRackEditor*> (editor.get()); }

    int AppContent::keyboardHeightFor (int h, float cs) noexcept
    {
        return juce::jlimit (minKeyboardH, juce::roundToInt ((float) maxKeyboardH * cs), juce::roundToInt ((float) h * 0.11f));
    }

    void AppContent::setDeviceInfo (const juce::StringArray& variants)
    {
        if (variants == infoVariants)
            return;
        infoVariants = variants;
        fitInfo();
    }

    void AppContent::fitInfo()
    {
        const float w = (float) (info.getWidth() - info.getBorderSize().getLeftAndRight());
        const auto text = layout::firstThatFits (info.getFont(), w, infoVariants);
        if (text != info.getText())
            info.setText (text, juce::dontSendNotification);
    }

    bool AppContent::keyPressed (const juce::KeyPress& key)
    {
        // Ctrl + S (Cmd + S on a Mac): SAVE the project
        if (key.getModifiers().isCommandDown() && ! key.getModifiers().isAltDown()
            && (key.getKeyCode() == 's' || key.getKeyCode() == 'S'))
        {
            saveProject ({});
            return true;
        }
        return pcKeys.update();
    }

    //==============================================================================
    // PROJECT (0.7.0)

    bool AppContent::hasUnsavedLoops() const
    {
        auto& lo = processor.getLooper();
        bool any = false;
        for (const auto& t : lo.meters.tracks)
            any = any || t.has.load (std::memory_order_relaxed);
        return any && lo.contentSerial() != savedSerial;
    }

    juce::String AppContent::projectTitle() const
    {
        auto name = currentProject == juce::File() ? juce::String ("untitled") : currentProject.getFileNameWithoutExtension();
        if (name.length() > 28)
            name = name.substring (0, 25) + "...";
        return name + (hasUnsavedLoops() ? " *" : "");
    }

    juce::File AppContent::projectFolder() const
    {
        if (settings != nullptr)
        {
            const juce::File f (settings->getValue ("projectFolder"));
            if (f.isDirectory())
                return f;
        }
        return juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("JamRack");
    }

    juce::StringArray AppContent::recentProjects() const
    {
        juce::StringArray list;
        if (settings != nullptr)
            list.addLines (settings->getValue ("recentProjects"));
        list.removeEmptyStrings();
        return list;
    }

    void AppContent::rememberProject (const juce::File& file)
    {
        currentProject = file;
        savedSerial = processor.getLooper().contentSerial();
        if (settings != nullptr && file != juce::File())
        {
            auto list = recentProjects();
            list.removeString (file.getFullPathName());
            list.insert (0, file.getFullPathName());
            while (list.size() > 8)
                list.remove (list.size() - 1);
            settings->setValue ("recentProjects", list.joinIntoString ("\n"));
            settings->setValue ("projectFolder", file.getParentDirectory().getFullPathName());
        }
        refreshProject();
    }

    bool AppContent::saveProjectTo (const juce::File& file, juce::String& error)
    {
        const auto target = file.hasFileExtension (looper::project::extension) ? file : file.withFileExtension (looper::project::extension);
        if (! looper::project::save (processor, processor.getLooper(), target, error))
            return false;
        rememberProject (target);
        return true;
    }

    bool AppContent::openProjectFrom (const juce::File& file, juce::String& error)
    {
        juce::String note;
        pcKeys.releaseAll();
        if (! looper::project::open (processor, processor.getLooper(), file, error, note))
        {
            refreshProject();
            return false;
        }
        rememberProject (file);
        if (note.isNotEmpty())
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon, "Project opened",
                                                    file.getFileNameWithoutExtension() + ": " + note + ".", "OK", this);
        return true;
    }

    void AppContent::newProject()
    {
        looper::project::clear (processor.getLooper());
        currentProject = juce::File();
        savedSerial = processor.getLooper().contentSerial();
        refreshProject();
    }

    void AppContent::projectError (const juce::String& what, const juce::String& error)
    {
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, what, error, "OK", this);
    }

    void AppContent::confirmLosingLoops (const juce::String& action, std::function<void()> then)
    {
        if (! hasUnsavedLoops())
        {
            then();
            return;
        }
        juce::Component::SafePointer<AppContent> safe (this);
        juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::WarningIcon, action,
                                            "The loops of now are not saved: they will be lost.", action, "Cancel", this,
                                            juce::ModalCallbackFunction::create ([safe, then] (int result)
                                            {
                                                if (safe != nullptr && result == 1)
                                                    then();
                                            }));
    }

    void AppContent::chooseAndOpen()
    {
        chooser = std::make_unique<juce::FileChooser> ("Open a JamRack project", projectFolder(),
                                                       juce::String ("*") + looper::project::extension);
        juce::Component::SafePointer<AppContent> safe (this);
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [safe] (const juce::FileChooser& fc)
                              {
                                  const auto file = fc.getResult();
                                  if (safe == nullptr || file == juce::File())
                                      return;
                                  juce::String error;
                                  if (! safe->openProjectFrom (file, error))
                                      safe->projectError ("The project was not opened", error);
                              });
    }

    void AppContent::chooseAndSave (std::function<void (bool)> done)
    {
        auto folder = projectFolder();
        folder.createDirectory();
        const auto start = currentProject != juce::File() ? currentProject
                                                          : folder.getChildFile (juce::String ("my song") + looper::project::extension);
        chooser = std::make_unique<juce::FileChooser> ("Save the JamRack project", start,
                                                       juce::String ("*") + looper::project::extension);
        juce::Component::SafePointer<AppContent> safe (this);
        chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                                  | juce::FileBrowserComponent::warnAboutOverwriting,
                              [safe, done] (const juce::FileChooser& fc)
                              {
                                  const auto file = fc.getResult();
                                  if (safe == nullptr)
                                      return;
                                  bool saved = false;
                                  if (file != juce::File())
                                  {
                                      juce::String error;
                                      saved = safe->saveProjectTo (file, error);
                                      if (! saved)
                                          safe->projectError ("The project was not saved", error);
                                  }
                                  if (done)
                                      done (saved);
                              });
    }

    void AppContent::saveProject (std::function<void (bool)> done)
    {
        if (currentProject == juce::File())
        {
            chooseAndSave (std::move (done));
            return;
        }
        juce::String error;
        const bool saved = saveProjectTo (currentProject, error);
        if (! saved)
            projectError ("The project was not saved", error);
        if (done)
            done (saved);
    }

    void AppContent::showProjectMenu()
    {
        juce::PopupMenu menu;
        menu.addItem (1, "New project");
        menu.addItem (2, "Open...");
        menu.addSeparator();
        menu.addItem (3, currentProject == juce::File() ? juce::String ("Save...") : "Save  \"" + currentProject.getFileNameWithoutExtension() + "\"");
        menu.addItem (4, "Save as...");
        const auto recent = recentProjects();
        if (! recent.isEmpty())
        {
            menu.addSeparator();
            menu.addSectionHeader ("Recent projects");
            for (int i = 0; i < recent.size(); ++i)
            {
                const juce::File f (recent[i]);
                menu.addItem (100 + i, f.getFileNameWithoutExtension(), f.existsAsFile());
            }
        }
        juce::Component::SafePointer<AppContent> safe (this);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (projectButton),
                            [safe, recent] (int id)
                            {
                                if (safe == nullptr || id == 0)
                                    return;
                                if (id == 1)
                                    safe->confirmLosingLoops ("New project", [safe] { if (safe != nullptr) safe->newProject(); });
                                else if (id == 2)
                                    safe->confirmLosingLoops ("Open a project", [safe] { if (safe != nullptr) safe->chooseAndOpen(); });
                                else if (id == 3)
                                    safe->saveProject ({});
                                else if (id == 4)
                                    safe->chooseAndSave ({});
                                else if (id >= 100 && id - 100 < recent.size())
                                {
                                    const juce::File file (recent[id - 100]);
                                    safe->confirmLosingLoops ("Open a project", [safe, file]
                                    {
                                        if (safe == nullptr)
                                            return;
                                        juce::String error;
                                        if (! safe->openProjectFrom (file, error))
                                            safe->projectError ("The project was not opened", error);
                                    });
                                }
                            });
    }

    void AppContent::layoutProjectButton (juce::Rectangle<int>& bar)
    {
        // the longest form that fits a third of the bar
        const int room = juce::jmax (0, bar.getWidth() / 3);
        const auto title = projectTitle();
        const juce::String mark = title.endsWith (" *") ? " *" : "";
        const juce::StringArray forms { "PROJECT: " + title, "PROJECT" + mark };
        int w = 0;
        for (const auto& f : forms)
        {
            projectButton.setButtonText (f);
            w = buttonWidth (projectButton, bar.getHeight());
            if (w <= room)
                break;
        }
        projectButton.setBounds (bar.removeFromLeft (juce::jmin (w, bar.getWidth())));
    }

    void AppContent::refreshProject()
    {
        const auto title = projectTitle();
        if (title == shownTitle)
            return;
        shownTitle = title;
        if (getWidth() > 0)
            resized();
        if (onProjectChanged)
            onProjectChanged();
    }

    void AppContent::timerCallback() { refreshProject(); }
    bool AppContent::keyStateChanged (bool) { return pcKeys.update(); }

    void AppContent::windowActive (bool active)
    {
        if (! active)
        {
            pcKeys.releaseAll();
            return;
        }
        pcKeys.refreshCaptions();      // Win + Space may have changed the layout
        grabKeyboardFocus();
    }

    void AppContent::paint (juce::Graphics& g)
    {
        g.fillAll (windowBg);
        g.setColour (barBg);
        g.fillRect (topArea);
        g.fillRect (stripArea);
    }

    int AppContent::buttonWidth (juce::TextButton& b, int height)
    {
        const auto font = getLookAndFeel().getTextButtonFont (b, height);
        return (int) std::ceil (juce::GlyphArrangement::getStringWidth (font, b.getButtonText())) + 2 * juce::jmin (height / 2, 8) + 8;
    }

    void AppContent::resized()
    {
        // the bars at 100 % in a container of the window's width / cs, scaled by cs
        const float cs = layout::chromeScale (getWidth());
        const int designW = (int) std::floor ((float) getWidth() / cs);
        const int barPx = juce::roundToInt ((float) barH * cs), stripPx = juce::roundToInt ((float) stripH * cs);
        const int kbH = keyboardHeightFor (getHeight(), cs);
        topArea = { 0, 0, getWidth(), barPx };
        stripArea = { 0, getHeight() - kbH - stripPx, getWidth(), stripPx };

        topBar.setTransform ({});
        topBar.setBounds (0, 0, designW, barH);
        topBar.setTransform (juce::AffineTransform::scale (cs));
        auto bar = topBar.getLocalBounds().reduced (6, 4);
        settingsButton.setBounds (bar.removeFromLeft (juce::jmin (bar.getWidth() / 2, buttonWidth (settingsButton, bar.getHeight()))));
        bar.removeFromLeft (6);
        layoutProjectButton (bar);
        bar.removeFromLeft (8);
        info.setBounds (bar);
        fitInfo();

        keyStrip.setTransform ({});
        keyStrip.setBounds (0, 0, designW, stripH);
        keyStrip.setTransform (juce::AffineTransform::scale (cs).translated (0.0f, (float) stripArea.getY()));
        auto strip = keyStrip.getLocalBounds().reduced (6, 3);
        for (int i = 2; i >= 0; --i)
        {
            layoutButtons[i].setBounds (strip.removeFromRight (buttonWidth (layoutButtons[i], strip.getHeight())));
            strip.removeFromRight (4);
        }
        strip.removeFromRight (6);
        octUp.setBounds (strip.removeFromRight (buttonWidth (octUp, strip.getHeight())));
        strip.removeFromRight (4);
        octDown.setBounds (strip.removeFromRight (buttonWidth (octDown, strip.getHeight())));
        strip.removeFromRight (6);
        keyInfo.setBounds (strip);

        if (editor != nullptr)
            editor->setBounds (0, barPx, getWidth(), juce::jmax (0, stripArea.getY() - barPx));
        if (keyboard != nullptr)
            keyboard->setBounds (0, getHeight() - kbH, getWidth(), kbH);
        updateKeyInfo();
        updateKeyboardRange();
    }

    void AppContent::updateKeyboardRange()
    {
        if (keyboard == nullptr || keyboard->getWidth() <= 0)
            return;
        const int w = keyboard->getWidth();
        const int n = juce::jlimit (14, totalWhite, juce::roundToInt ((float) w / 26.0f));
        // the computer keys' octave (C to the G above: 12 white keys) in the middle; the
        // keyboard's range is exactly the keys on screen (JUCE scrolls only with its own
        // scroll buttons, replaced here by OCT - / OCT +)
        const int c = 12 * (pcKeys.octave + 1);
        const int start = juce::jlimit (0, totalWhite - n, whiteIndexOf (c) - (n - 12) / 2);
        keyboard->setAvailableRange (noteOfWhiteIndex (start), noteOfWhiteIndex (start + n - 1));
        keyboard->setKeyWidth ((float) w / (float) n);
        keyboard->repaint();
    }

    void AppContent::wireComputerKeyboard()
    {
        auto* proc = &processor;
        pcKeys.noteOn = [proc] (int note, int vel) { proc->keyboardState.noteOn (1, note, (float) vel / 127.0f); };
        pcKeys.noteOff = [proc] (int note) { proc->keyboardState.noteOff (1, note, 0.0f); };
        pcKeys.sustain = [proc] (bool down) { proc->sendKeyboardController (64, down ? 127 : 0); };
        pcKeys.changed = [this]
        {
            updateKeyInfo();
            updateKeyboardRange();
            saveKeyboardSettings();
        };
       #if JAMRACK_WITH_LOOPER
        using Cmd = jamrack::looper::Looper::Cmd;
        pcKeys.armTrack = [proc] (int t)
        {
            auto& lo = proc->getLooper();
            lo.post (Cmd::arm, lo.getArmed() == t ? -1 : t);
        };
        pcKeys.recPlay = [proc] { proc->getLooper().post (Cmd::rec, proc->getLooper().getArmed()); };
        pcKeys.undo = [proc] { proc->getLooper().post (Cmd::undo, -1); };
        pcKeys.clearTrack = [this, proc] { LooperPanel::confirmClearArmed (this, *proc); };
       #endif
    }

    void AppContent::setLayout (pckeys::Layout l)
    {
        pcKeys.layout = l;
        pcKeys.refreshCaptions();
    }

    void AppContent::shiftOctave (int delta)
    {
        const int o = juce::jlimit (1, 6, pcKeys.octave + delta);
        if (o == pcKeys.octave)
            return;
        pcKeys.octave = o;
        if (pcKeys.changed)
            pcKeys.changed();
    }

    void AppContent::updateKeyInfo()
    {
        for (int i = 0; i < 3; ++i)
            layoutButtons[i].setToggleState ((int) pcKeys.layout == i, juce::dontSendNotification);
        const auto autoText = pcKeys.layout == pckeys::Layout::automatic ? pcKeys.layoutLabel() : juce::String ("AUTO");
        if (layoutButtons[0].getButtonText() != autoText)
        {
            layoutButtons[0].setButtonText (autoText);
            if (getWidth() > 0)
                resized();          // its width follows its text
            return;
        }
        octDown.setEnabled (pcKeys.octave > 1);
        octUp.setEnabled (pcKeys.octave < 6);
        const auto cap = [this] (pckeys::Pos p) { return pcKeys.caption (p); };
        const juce::String oct = "octave C" + juce::String (pcKeys.octave) + " (" + cap (pckeys::Pos::KeyZ) + " / " + cap (pckeys::Pos::KeyX) + ")";
        const juce::String vel = "velocity " + juce::String (pcKeys.velocity) + " (" + cap (pckeys::Pos::KeyC) + " / " + cap (pckeys::Pos::KeyV) + ")";
        // the key printed Z, on every layout (Cmd on a Mac)
        const juce::String undoKey = juce::String (pckeys::undoModifierName()).toUpperCase() + "+Z undo";
        juce::StringArray variants;
        variants.add ("PC KEYS: " + oct + "   " + vel + "   SPACE sustain   1-6 arm a track   ENTER rec / play   " + undoKey + "   BACKSPACE clear");
        variants.add ("PC KEYS: " + oct + "   " + vel + "   SPACE sustain   1-6 arm   ENTER rec / play   " + undoKey);
        variants.add ("PC KEYS: " + oct + "   " + vel + "   SPACE sustain");
        variants.add (oct + "   " + vel);
        variants.add ("C" + juce::String (pcKeys.octave) + "  vel " + juce::String (pcKeys.velocity));
        const float w = (float) (keyInfo.getWidth() - keyInfo.getBorderSize().getLeftAndRight());
        const auto text = layout::firstThatFits (keyInfo.getFont(), w, variants);
        keyInfo.setText (text, juce::dontSendNotification);
        keyInfo.setTooltip (variants[0]);
        if (keyboard != nullptr)
            keyboard->repaint();
    }

    void AppContent::loadKeyboardSettings()
    {
        if (settings != nullptr)
        {
            pcKeys.layout = pckeys::layoutFromText (settings->getValue ("kbLayout", "auto"));
            pcKeys.octave = juce::jlimit (1, 6, settings->getIntValue ("kbOctave", 4));
            pcKeys.velocity = juce::jlimit (1, 127, settings->getIntValue ("kbVelocity", 100));
        }
    }

    void AppContent::saveKeyboardSettings()
    {
        if (settings != nullptr)
        {
            const char* names[3] = { "auto", "azerty", "qwerty" };
            settings->setValue ("kbLayout", names[(int) pcKeys.layout]);
            settings->setValue ("kbOctave", pcKeys.octave);
            settings->setValue ("kbVelocity", pcKeys.velocity);
        }
    }

    /** A click on a knob or a button would take the keyboard focus (and its keys): it comes
     *  back here, so that the computer keyboard always plays. */
    void AppContent::globalFocusChanged (juce::Component* focused)
    {
        if (focused == nullptr || focused == this || ! isParentOf (focused) || dynamic_cast<juce::TextEditor*> (focused) != nullptr)
            return;
        juce::Component::SafePointer<AppContent> safe (this);
        juce::MessageManager::callAsync ([safe]
        {
            if (safe != nullptr && safe->isShowing())
                safe->grabKeyboardFocus();
        });
    }
}
