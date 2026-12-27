// JamRack 0.3.1 / 0.3.2: structural checks of a window's components, offscreen (no window
// is opened): used by jamrack_check / jamrack_app_check "layout" (the size matrix, with
// PNGs) and by jamrack_looper_tests "appui" (a few sizes, as a regression test).
//
//   clipping     every visible component lies inside its parent (transforms included):
//                outside the window only inside a viewport's scrolled view, and then the
//                viewport can scroll to it (its scroll bar is shown)
//   overlap      no two interactive components (buttons, knobs, sliders, steppers,
//                selectors, menus, text fields, the keyboard) overlap
//   text         the text of every label and button fits its width (and its height)
//   keyboard     (the app) the on-screen keyboard is visible, inside the window, at least
//                40 pixels high, two octaves or more, with the computer keys' octave
#pragma once

#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/JamrackLookAndFeel.h"
#include "ui/RackWidgets.h"
#include "ui/Widgets.h"

#include <typeinfo>
#include <vector>

namespace jamrack::uicheck
{
    struct Report
    {
        int components = 0, interactive = 0, texts = 0;
        juce::StringArray problems;
        bool ok() const noexcept { return problems.isEmpty(); }
        void add (const juce::String& p) { if (problems.size() < 400) problems.add (p); }
    };

    inline juce::String nameOf (const juce::Component& c)
    {
        juce::String n = typeid (c).name();
        n = n.fromLastOccurrenceOf ("::", false, false).fromLastOccurrenceOf (" ", false, false);
        if (auto* b = dynamic_cast<const juce::Button*> (&c))
            n << " \"" << b->getButtonText() << "\"";
        else if (auto* l = dynamic_cast<const juce::Label*> (&c))
            n << " \"" << l->getText().substring (0, 40) << "\"";
        else if (c.getTitle().isNotEmpty())
            n << " \"" << c.getTitle() << "\"";
        return n;
    }

    inline juce::String pathOf (const juce::Component& c, const juce::Component& top)
    {
        juce::StringArray parts;
        for (auto* p = &c; p != nullptr && p != &top; p = p->getParentComponent())
            parts.insert (0, nameOf (*p));
        return parts.joinIntoString (" / ");
    }

    inline juce::String rectText (juce::Rectangle<float> r)
    {
        return juce::String (r.getX(), 1) + "," + juce::String (r.getY(), 1) + " " + juce::String (r.getWidth(), 1) + "x" + juce::String (r.getHeight(), 1);
    }

    /** Visible, with every parent up to `top` visible. */
    inline bool visibleUpTo (const juce::Component& c, const juce::Component& top)
    {
        for (auto* p = &c; p != nullptr; p = p->getParentComponent())
        {
            if (p == &top)
                return true;           // the window itself: shown by its host
            if (! p->isVisible())
                return false;
        }
        return false;
    }

    inline bool isInteractive (const juce::Component& c)
    {
        return dynamic_cast<const juce::Button*> (&c) != nullptr || dynamic_cast<const juce::Slider*> (&c) != nullptr
            || dynamic_cast<const juce::ComboBox*> (&c) != nullptr || dynamic_cast<const juce::TextEditor*> (&c) != nullptr
            || dynamic_cast<const juce::MidiKeyboardComponent*> (&c) != nullptr || dynamic_cast<const jamrack::Knob*> (&c) != nullptr
            || dynamic_cast<const jamrack::Stepper*> (&c) != nullptr || dynamic_cast<const jamrack::Segmented*> (&c) != nullptr
            || dynamic_cast<const jamrack::ui::ChoiceSelector*> (&c) != nullptr
            || dynamic_cast<const jamrack::ui::CompactStepper*> (&c) != nullptr;
    }

    /** The viewport whose scrolled view holds c (null if none below top). */
    inline const juce::Viewport* scrollingViewport (const juce::Component& c, const juce::Component& top, const juce::Component** viewed)
    {
        for (auto* p = &c; p != nullptr && p != &top; p = p->getParentComponent())
            if (auto* parent = p->getParentComponent())
                if (auto* holderParent = parent->getParentComponent())
                    if (auto* vp = dynamic_cast<const juce::Viewport*> (holderParent))
                        if (vp->getViewedComponent() == p)
                        {
                            *viewed = p;
                            return vp;
                        }
        return nullptr;
    }

    inline void collect (const juce::Component& c, const juce::Component& top, std::vector<const juce::Component*>& out)
    {
        for (auto* child : c.getChildren())
            if (visibleUpTo (*child, top))
            {
                out.push_back (child);
                collect (*child, top, out);
            }
    }

    /** All the checks; `keyboard` (may be null): the app's on-screen keyboard and the notes
     *  it must show (lo..hi). */
    inline Report check (const juce::Component& top, const juce::MidiKeyboardComponent* keyboard = nullptr,
                         int keyLo = -1, int keyHi = -1, int minWhiteKeys = 14)
    {
        Report r;
        std::vector<const juce::Component*> all;
        collect (top, top, all);
        r.components = (int) all.size();
        constexpr float tol = 0.51f;

        // 1. clipping, and the viewports' reach
        for (auto* c : all)
        {
            auto* parent = c->getParentComponent();
            if (auto* vpParent = parent != nullptr ? parent->getParentComponent() : nullptr)
                if (auto* vp = dynamic_cast<juce::Viewport*> (const_cast<juce::Component*> (vpParent)))
                    if (vp->getViewedComponent() == c)
                    {
                        // the scrolled view: reachable through the scroll bars
                        if (c->getWidth() > vp->getMaximumVisibleWidth() + 1 && ! vp->getHorizontalScrollBar().isVisible())
                            r.add ("viewport cannot scroll sideways to its " + juce::String (c->getWidth()) + "-pixel view (shows "
                                   + juce::String (vp->getMaximumVisibleWidth()) + "): " + pathOf (*c, top));
                        if (c->getHeight() > vp->getMaximumVisibleHeight() + 1 && ! vp->getVerticalScrollBar().isVisible())
                            r.add ("viewport cannot scroll down to its " + juce::String (c->getHeight()) + "-pixel view (shows "
                                   + juce::String (vp->getMaximumVisibleHeight()) + "): " + pathOf (*c, top));
                        continue;
                    }
            if (c->getWidth() <= 0 || c->getHeight() <= 0)
                continue;
            const auto b = parent->getLocalArea (c, c->getLocalBounds().toFloat());
            const auto pb = parent->getLocalBounds().toFloat().expanded (tol);
            if (! pb.contains (b))
                r.add ("clipped: " + pathOf (*c, top) + " at " + rectText (b) + " in " + rectText (parent->getLocalBounds().toFloat()));
        }

        // 2. interactive components that overlap (in the scrolled view's space or the window's)
        struct Item { const juce::Component* c; const juce::Component* space; juce::Rectangle<float> b; };
        std::vector<Item> items;
        for (auto* c : all)
        {
            if (! isInteractive (*c) || c->getWidth() <= 0 || c->getHeight() <= 0)
                continue;
            const juce::Component* viewed = nullptr;
            const juce::Component* space = scrollingViewport (*c, top, &viewed) != nullptr ? viewed : &top;
            items.push_back ({ c, space, space->getLocalArea (c, c->getLocalBounds().toFloat()) });
        }
        r.interactive = (int) items.size();
        // nothing interactive of the window over a scrolled view
        for (auto* c : all)
            if (auto* vp = dynamic_cast<const juce::Viewport*> (c))
            {
                const auto vb = top.getLocalArea (vp, vp->getLocalBounds().toFloat());
                for (const auto& it : items)
                    if (it.space == &top && ! vp->isParentOf (it.c))
                    {
                        const auto x = it.b.getIntersection (vb);
                        if (x.getWidth() > 0.5f && x.getHeight() > 0.5f)
                            r.add ("overlap: " + pathOf (*it.c, top) + " over the scrolled view " + rectText (vb));
                    }
            }
        for (size_t i = 0; i < items.size(); ++i)
            for (size_t j = i + 1; j < items.size(); ++j)
            {
                const auto& a = items[i];
                const auto& b = items[j];
                if (a.space != b.space || a.c->isParentOf (b.c) || b.c->isParentOf (a.c))
                    continue;
                const auto x = a.b.getIntersection (b.b);
                if (x.getWidth() > 0.5f && x.getHeight() > 0.5f)
                    r.add ("overlap: " + pathOf (*a.c, top) + " [" + rectText (a.b) + "] and " + pathOf (*b.c, top) + " [" + rectText (b.b) + "]");
            }

        // 3. text that does not fit
        for (auto* c : all)
        {
            if (auto* l = dynamic_cast<const juce::Label*> (c))
            {
                if (l->getText().isEmpty() || l->isBeingEdited())
                    continue;
                ++r.texts;
                const auto border = l->getBorderSize();
                const float w = juce::GlyphArrangement::getStringWidth (l->getFont(), l->getText());
                const float room = (float) (l->getWidth() - border.getLeftAndRight());
                if (w > room + 0.5f)
                    r.add ("text too wide: " + pathOf (*l, top) + " needs " + juce::String (w, 1) + " px, has " + juce::String (room, 1));
                if (l->getFont().getHeight() > (float) (l->getHeight() - border.getTopAndBottom()) + 1.0f)
                    r.add ("text too tall: " + pathOf (*l, top));
            }
            else if (auto* sq = dynamic_cast<const jamrack::ui::SquareButton*> (c))
            {
                if (sq->getButtonText().isEmpty())
                    continue;
                ++r.texts;
                if (sq->textWidth() > (float) sq->getWidth() - 4.0f)
                    r.add ("text too wide: " + pathOf (*sq, top) + " needs " + juce::String (sq->textWidth(), 1) + " px, has "
                           + juce::String (sq->getWidth() - 4));
            }
            else if (auto* tb = dynamic_cast<const juce::TextButton*> (c))
            {
                if (tb->getButtonText().isEmpty())
                    continue;
                ++r.texts;
                auto& button = const_cast<juce::TextButton&> (*tb);
                const auto font = tb->getLookAndFeel().getTextButtonFont (button, tb->getHeight());
                const float w = juce::GlyphArrangement::getStringWidth (font, tb->getButtonText());
                // JUCE's look indents the text by up to 5 pixels a side; the JAMRACK look centres it in the whole button
                const bool jamrackLook = dynamic_cast<jamrack::LookAndFeel*> (&tb->getLookAndFeel()) != nullptr;
                const float room = (float) tb->getWidth() - (jamrackLook ? 2.0f : 10.0f);
                if (w > room)
                    r.add ("text too wide: " + pathOf (*tb, top) + " needs " + juce::String (w, 1) + " px, has " + juce::String (room, 1));
            }
        }

        // 4. the on-screen keyboard
        if (keyboard != nullptr)
        {
            if (! visibleUpTo (*keyboard, top))
                r.add ("keyboard: not visible");
            const auto kb = top.getLocalArea (keyboard, keyboard->getLocalBounds().toFloat());
            if (! top.getLocalBounds().toFloat().expanded (tol).contains (kb))
                r.add ("keyboard: not inside the window " + rectText (kb));
            if (kb.getHeight() < 40.0f)
                r.add ("keyboard: only " + juce::String (kb.getHeight(), 1) + " pixels high");
            int white = 0;
            for (int n = 21; n <= 108; ++n)
            {
                const int pc = n % 12;
                if (pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10)
                    continue;
                const float x = keyboard->getKeyStartPosition (n);
                white += x >= -0.5f && x + keyboard->getKeyWidth() <= (float) keyboard->getWidth() + 0.5f ? 1 : 0;
            }
            if (white < minWhiteKeys)
                r.add ("keyboard: " + juce::String (white) + " white keys visible");
            if (keyLo >= 0)
            {
                const float x0 = keyboard->getKeyStartPosition (keyLo);
                const float x1 = keyboard->getKeyStartPosition (keyHi) + keyboard->getKeyWidth();
                if (x0 < -0.5f || x1 > (float) keyboard->getWidth() + 0.5f)
                    r.add ("keyboard: the computer keys' notes " + juce::String (keyLo) + ".." + juce::String (keyHi) + " are not all on screen");
            }
        }
        return r;
    }
}
