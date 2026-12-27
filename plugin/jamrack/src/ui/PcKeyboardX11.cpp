// JamRack app (Linux): the platform part of ui/PcKeyboard on X11 (XWayland under a Wayland
// desktop: JUCE's windows are X11 windows), the counterpart of the Windows code in
// PcKeyboard.cpp, with the same behaviour:
//   - positions: an X keycode is the evdev code + 8, and the evdev codes of the main block are
//     the PC scan codes (set 1) of PcKeyboard's table; a position is down when its bit is set
//     in XQueryKeymap (the server's state of the physical keys, whatever the layout), read once
//     per PcKeyboard::update (snapshotKeys) so that every position sees the same instant;
//   - captions: the keysym the active layout gives the keycode at level 1 of the current group
//     (XKB: XkbGetMap + XkbGetState, read again at each refreshCaptions, as Windows re-reads
//     its layout when the window comes to the front), upper case, as UTF-8; a dead key shows
//     its accent (^ on AZERTY, as ToUnicodeEx gives it);
//   - Ctrl + Z: the keycode whose level-1 keysym is "z" (the key printed Z: on AZERTY the
//     physical W position, on QWERTZ the physical Y position);
//   - Ctrl / Alt / Win: the keycodes of the Control, Mod1 (Alt), Mod4 (Super) and Mod5 (AltGr)
//     modifiers (XGetModifierMapping: a Caps Lock remapped to Ctrl counts as Ctrl).
// It uses its own connection to the X display (message thread only). No display (a console
// tool, a test without xvfb): no key is down, no caption (the tables are used), Ctrl + Z on the
// QWERTY position.
#if defined (__linux__)

#include "PcKeyboard.h"

#include <X11/Xlib.h>
#include <X11/XKBlib.h>
#include <X11/keysym.h>
#include <xkbcommon/xkbcommon.h>

#include <cstring>
#include <memory>
#include <vector>

namespace jamrack::pckeys
{
    namespace
    {
        struct X11Keyboard
        {
            Display* display = nullptr;
            bool opened = false;
            char keymap[32] = {};
            std::vector<int> ctrlCodes, otherModifierCodes;

            Display* get()
            {
                if (! opened)
                {
                    opened = true;
                    int major = XkbMajorVersion, minor = XkbMinorVersion, reason = 0;
                    display = XkbOpenDisplay (nullptr, nullptr, nullptr, &major, &minor, &reason);
                    readModifiers();
                }
                return display;
            }

            void readModifiers()
            {
                ctrlCodes.clear();
                otherModifierCodes.clear();
                if (display == nullptr)
                    return;
                if (XModifierKeymap* m = XGetModifierMapping (display))
                {
                    for (const int index : { ControlMapIndex, Mod1MapIndex, Mod4MapIndex, Mod5MapIndex })
                        for (int i = 0; i < m->max_keypermod; ++i)
                            if (const int kc = m->modifiermap[index * m->max_keypermod + i]; kc != 0)
                                (index == ControlMapIndex ? ctrlCodes : otherModifierCodes).push_back (kc);
                    XFreeModifiermap (m);
                }
            }

            bool bit (int keycode) const noexcept
            {
                return keycode > 0 && keycode < 256 && (keymap[keycode >> 3] & (1 << (keycode & 7))) != 0;
            }

            bool anyDown (const std::vector<int>& codes) const noexcept
            {
                for (const int kc : codes)
                    if (bit (kc))
                        return true;
                return false;
            }
        };

        X11Keyboard& x11()
        {
            static X11Keyboard k;
            return k;
        }

        constexpr int keycodeOfScan (int scan) noexcept { return scan + 8; }

        /** The active layout as XKB sees it: the key symbols of every keycode and the current group. */
        class LayoutView
        {
        public:
            explicit LayoutView (Display* d)
            {
                if (d == nullptr)
                    return;
                xkb = XkbGetMap (d, XkbKeyTypesMask | XkbKeySymsMask, XkbUseCoreKbd);
                XkbStateRec state {};
                if (XkbGetState (d, XkbUseCoreKbd, &state) == Success)
                    group = state.group;
            }

            ~LayoutView()
            {
                if (xkb != nullptr)
                    XkbFreeKeyboard (xkb, 0, True);
            }

            LayoutView (const LayoutView&) = delete;
            LayoutView& operator= (const LayoutView&) = delete;

            /** The symbol at level 1 (no modifier) in the current group, NoSymbol if none. */
            KeySym symbol (int keycode) const
            {
                if (xkb == nullptr || keycode < xkb->min_key_code || keycode > xkb->max_key_code)
                    return NoSymbol;
                const int groups = XkbKeyNumGroups (xkb, keycode);
                if (groups <= 0)
                    return NoSymbol;
                int g = group;
                if (g >= groups)
                {
                    const unsigned char groupInfo = XkbKeyGroupInfo (xkb, keycode);
                    switch (XkbOutOfRangeGroupAction (groupInfo))
                    {
                        case XkbClampIntoRange:    g = groups - 1; break;
                        case XkbRedirectIntoRange: g = XkbOutOfRangeGroupNumber (groupInfo); if (g >= groups) g = 0; break;
                        default:                   g = group % groups; break;
                    }
                }
                if (XkbKeyGroupWidth (xkb, keycode, g) < 1)
                    return NoSymbol;
                return XkbKeySymEntry (xkb, keycode, 0, g);
            }

        private:
            XkbDescPtr xkb = nullptr;
            int group = 0;
        };

        /** What a key symbol prints, upper case ("" for a control key such as Tab). */
        juce::String captionOf (KeySym sym)
        {
            switch (sym)
            {
                case NoSymbol:            return {};
                // dead keys: the accent itself, as Windows' ToUnicodeEx gives it
                case XK_dead_grave:       return juce::String::charToString ((juce::juce_wchar) 0x60);
                case XK_dead_acute:       return juce::String::charToString ((juce::juce_wchar) 0xB4);
                case XK_dead_circumflex:  return juce::String::charToString ((juce::juce_wchar) 0x5E);
                case XK_dead_tilde:       return juce::String::charToString ((juce::juce_wchar) 0x7E);
                case XK_dead_macron:      return juce::String::charToString ((juce::juce_wchar) 0xAF);
                case XK_dead_diaeresis:   return juce::String::charToString ((juce::juce_wchar) 0xA8);
                case XK_dead_abovering:   return juce::String::charToString ((juce::juce_wchar) 0xB0);
                case XK_dead_cedilla:     return juce::String::charToString ((juce::juce_wchar) 0xB8);
                case XK_dead_caron:       return juce::String::charToString ((juce::juce_wchar) 0x2C7);
                default:                  break;
            }
            const auto code = xkb_keysym_to_utf32 (xkb_keysym_to_upper ((xkb_keysym_t) sym));
            if (code < 0x21 || code == 0x7F || (code >= 0x80 && code < 0xA0))
                return {};
            return juce::String::charToString ((juce::juce_wchar) code);
        }

        /** The layout is read again only when it may have changed (refreshCaptions asks ~40 keys). */
        const LayoutView& currentLayout()
        {
            static std::unique_ptr<LayoutView> view;
            static double readAt = -1.0e9;
            const double now = juce::Time::getMillisecondCounterHiRes();
            if (view == nullptr || now - readAt > 250.0)
            {
                view = std::make_unique<LayoutView> (x11().get());
                readAt = now;
            }
            return *view;
        }
    }

    void snapshotKeys() noexcept
    {
        auto& k = x11();
        if (Display* d = k.get())
            XQueryKeymap (d, k.keymap);
        else
            std::memset (k.keymap, 0, sizeof (k.keymap));
    }

    bool isDown (Pos p) noexcept { return isScanDown (info (p).scan); }

    bool isScanDown (int scan) noexcept { return x11().bit (keycodeOfScan (scan)); }

    bool isModifierDown() noexcept
    {
        const auto& k = x11();
        return k.anyDown (k.ctrlCodes) || k.anyDown (k.otherModifierCodes);
    }

    bool isCtrlDown() noexcept { return x11().anyDown (x11().ctrlCodes); }

    bool isLogicalZDown (int zScan) noexcept { return isScanDown (zScan); }

    juce::String systemCaption (Pos p)
    {
        if (p == Pos::Space || p == Pos::Enter || p == Pos::Backspace)
            return tableCaption (p, false);
        if (x11().get() == nullptr)
            return {};
        return captionOf (currentLayout().symbol (keycodeOfScan (info (p).scan)));
    }

    int logicalZScan()
    {
        auto& k = x11();
        if (k.get() == nullptr)
            return 0x2C;
        k.readModifiers();          // the window came to the front: the modifier keys may have been remapped
        const auto& layout = currentLayout();
        for (int scan = 0x01; scan < 0x60; ++scan)
        {
            const KeySym s = layout.symbol (keycodeOfScan (scan));
            if (s == XK_z || s == XK_Z)
                return scan;
        }
        return 0x2C;
    }
}

#endif
