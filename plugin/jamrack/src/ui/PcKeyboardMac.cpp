// JamRack app, macOS: the platform part of PcKeyboard.h (the computer keyboard by PHYSICAL key
// position, as PcKeyboard.cpp does on Windows and PcKeyboardX11.cpp on Linux).
//   - macOS virtual key codes (kVK_ANSI_*) are physical positions, whatever the layout: the PC
//     scan codes of PcKeyboard.h are mapped to them by a table;
//   - the key state comes from CGEventSourceKeyState (the session's combined state: no event
//     tap, no "Input Monitoring" permission asked);
//   - the captions are what the active keyboard layout types for each position (UCKeyTranslate
//     on the layout of TISCopyCurrentKeyboardLayoutInputSource, dead keys shown as their own
//     character), read again when it may have changed;
//   - the UNDO modifier is Command (Cmd + the key printed Z), Control is accepted too.
// Carbon's headers come first: they declare global names (Component, Point) that JUCE's
// namespace also has; nothing here says "using namespace juce".
#if defined (__APPLE__)

#include <Carbon/Carbon.h>
#include <ApplicationServices/ApplicationServices.h>

#include "PcKeyboard.h"

#include <memory>

namespace jamrack::pckeys
{
    namespace
    {
        /** PC scan code (set 1, US positions) -> macOS virtual key code, -1: none. */
        int macKeyOfScan (int scan) noexcept
        {
            switch (scan)
            {
                case 0x02: return kVK_ANSI_1;
                case 0x03: return kVK_ANSI_2;
                case 0x04: return kVK_ANSI_3;
                case 0x05: return kVK_ANSI_4;
                case 0x06: return kVK_ANSI_5;
                case 0x07: return kVK_ANSI_6;
                case 0x08: return kVK_ANSI_7;
                case 0x09: return kVK_ANSI_8;
                case 0x0A: return kVK_ANSI_9;
                case 0x0B: return kVK_ANSI_0;
                case 0x0C: return kVK_ANSI_Minus;
                case 0x0D: return kVK_ANSI_Equal;
                case 0x0E: return kVK_Delete;              // Backspace
                case 0x10: return kVK_ANSI_Q;
                case 0x11: return kVK_ANSI_W;
                case 0x12: return kVK_ANSI_E;
                case 0x13: return kVK_ANSI_R;
                case 0x14: return kVK_ANSI_T;
                case 0x15: return kVK_ANSI_Y;
                case 0x16: return kVK_ANSI_U;
                case 0x17: return kVK_ANSI_I;
                case 0x18: return kVK_ANSI_O;
                case 0x19: return kVK_ANSI_P;
                case 0x1A: return kVK_ANSI_LeftBracket;
                case 0x1B: return kVK_ANSI_RightBracket;
                case 0x1C: return kVK_Return;
                case 0x1E: return kVK_ANSI_A;
                case 0x1F: return kVK_ANSI_S;
                case 0x20: return kVK_ANSI_D;
                case 0x21: return kVK_ANSI_F;
                case 0x22: return kVK_ANSI_G;
                case 0x23: return kVK_ANSI_H;
                case 0x24: return kVK_ANSI_J;
                case 0x25: return kVK_ANSI_K;
                case 0x26: return kVK_ANSI_L;
                case 0x27: return kVK_ANSI_Semicolon;
                case 0x28: return kVK_ANSI_Quote;
                case 0x29: return kVK_ANSI_Grave;
                case 0x2B: return kVK_ANSI_Backslash;      // also the ISO key left of Enter
                case 0x2C: return kVK_ANSI_Z;
                case 0x2D: return kVK_ANSI_X;
                case 0x2E: return kVK_ANSI_C;
                case 0x2F: return kVK_ANSI_V;
                case 0x30: return kVK_ANSI_B;
                case 0x31: return kVK_ANSI_N;
                case 0x32: return kVK_ANSI_M;
                case 0x33: return kVK_ANSI_Comma;
                case 0x34: return kVK_ANSI_Period;
                case 0x35: return kVK_ANSI_Slash;
                case 0x39: return kVK_Space;
                case 0x56: return kVK_ISO_Section;         // the ISO key right of the left Shift
                default:   return -1;
            }
        }

        constexpr CGEventSourceStateID keySource = kCGEventSourceStateCombinedSessionState;

        bool macKeyDown (int key) noexcept
        {
            return key >= 0 && CGEventSourceKeyState (keySource, (CGKeyCode) key);
        }

        /** The active keyboard layout (its Unicode table), kept for a quarter of a second:
         *  refreshCaptions asks about forty keys in a row. Message thread only (TIS). */
        class LayoutView
        {
        public:
            LayoutView()
            {
                source = TISCopyCurrentKeyboardLayoutInputSource();
                if (source != nullptr)
                    if (auto data = (CFDataRef) TISGetInputSourceProperty (source, kTISPropertyUnicodeKeyLayoutData))
                        layout = static_cast<const UCKeyboardLayout*> (static_cast<const void*> (CFDataGetBytePtr (data)));
            }

            ~LayoutView()
            {
                if (source != nullptr)
                    CFRelease (source);
            }

            LayoutView (const LayoutView&) = delete;
            LayoutView& operator= (const LayoutView&) = delete;

            /** What the key types without a modifier ("" if nothing printable); a dead key gives
             *  its own character. `upper`: through the system's upper case. */
            juce::String typed (int key, bool upper) const
            {
                if (layout == nullptr || key < 0)
                    return {};
                UInt32 deadKeys = 0;
                UniChar chars[8] = {};
                UniCharCount length = 0;
                const OSStatus status = UCKeyTranslate (layout, (UInt16) key, kUCKeyActionDisplay, 0, LMGetKbdType(),
                                                        kUCKeyTranslateNoDeadKeysMask, &deadKeys, 8, &length, chars);
                if (status != noErr || length == 0)
                    return {};
                if (chars[0] < 0x21 || chars[0] == 0x7F || (chars[0] >= 0x80 && chars[0] < 0xA0))
                    return {};
                CFMutableStringRef text = CFStringCreateMutable (kCFAllocatorDefault, 0);
                if (text == nullptr)
                    return {};
                CFStringAppendCharacters (text, chars, (CFIndex) length);
                if (upper)
                    CFStringUppercase (text, nullptr);
                const auto result = juce::String::fromCFString (text);
                CFRelease (text);
                return result.trim();
            }

        private:
            TISInputSourceRef source = nullptr;
            const UCKeyboardLayout* layout = nullptr;
        };

        const LayoutView& currentLayout()
        {
            static std::unique_ptr<LayoutView> view;
            static double readAt = -1.0e9;
            const double now = juce::Time::getMillisecondCounterHiRes();
            if (view == nullptr || now - readAt > 250.0)
            {
                view = std::make_unique<LayoutView>();
                readAt = now;
            }
            return *view;
        }
    }

    bool isScanDown (int scan) noexcept { return macKeyDown (macKeyOfScan (scan)); }

    bool isDown (Pos p) noexcept { return isScanDown (info (p).scan); }

    bool isModifierDown() noexcept
    {
        const CGEventFlags flags = CGEventSourceFlagsState (keySource);
        return (flags & (kCGEventFlagMaskControl | kCGEventFlagMaskAlternate | kCGEventFlagMaskCommand)) != 0;
    }

    /** The UNDO modifier: Command on a Mac (Control too). */
    bool isCtrlDown() noexcept
    {
        const CGEventFlags flags = CGEventSourceFlagsState (keySource);
        return (flags & (kCGEventFlagMaskCommand | kCGEventFlagMaskControl)) != 0;
    }

    bool isLogicalZDown (int zScan) noexcept { return isScanDown (zScan); }

    juce::String systemCaption (Pos p)
    {
        if (p == Pos::Space || p == Pos::Enter || p == Pos::Backspace)
            return tableCaption (p, false);
        return currentLayout().typed (macKeyOfScan (info (p).scan), true);
    }

    int logicalZScan()
    {
        // the key whose character is "z" (no modifier), whatever the layout
        const auto& layout = currentLayout();
        for (int scan = 0x01; scan < 0x60; ++scan)
            if (layout.typed (macKeyOfScan (scan), false).equalsIgnoreCase ("z"))
                return scan;
        return 0x2C;
    }
}

#endif
