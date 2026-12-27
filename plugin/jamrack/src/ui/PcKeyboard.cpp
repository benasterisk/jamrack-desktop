#if defined (_WIN32)
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

#include "PcKeyboard.h"

namespace jamrack::pckeys
{
    namespace
    {
        // code, scan code (set 1, US positions), note offset (js NOTE_CODES), QWERTY, AZERTY captions
        const KeyInfo keys[numPos] = {
            { "KeyA", 0x1E, 0, "A", "Q" },
            { "KeyW", 0x11, 1, "W", "Z" },
            { "KeyS", 0x1F, 2, "S", "S" },
            { "KeyE", 0x12, 3, "E", "E" },
            { "KeyD", 0x20, 4, "D", "D" },
            { "KeyF", 0x21, 5, "F", "F" },
            { "KeyT", 0x14, 6, "T", "T" },
            { "KeyG", 0x22, 7, "G", "G" },
            { "KeyY", 0x15, 8, "Y", "Y" },
            { "KeyH", 0x23, 9, "H", "H" },
            { "KeyU", 0x16, 10, "U", "U" },
            { "KeyJ", 0x24, 11, "J", "J" },
            { "KeyK", 0x25, 12, "K", "K" },
            { "KeyO", 0x18, 13, "O", "O" },
            { "KeyL", 0x26, 14, "L", "L" },
            { "KeyP", 0x19, 15, "P", "P" },
            { "Semicolon", 0x27, 16, ";", "M" },
            { "Quote", 0x28, 17, "'", "\xc3\x99" },          // U+00D9
            { "BracketRight", 0x1B, 18, "]", "$" },
            { "Backslash", 0x2B, 19, "\\", "*" },
            { "KeyZ", 0x2C, -1, "Z", "W" },
            { "KeyX", 0x2D, -1, "X", "X" },
            { "KeyC", 0x2E, -1, "C", "C" },
            { "KeyV", 0x2F, -1, "V", "V" },
            { "KeyQ", 0x10, -1, "Q", "A" },
            { "KeyR", 0x13, -1, "R", "R" },
            { "KeyI", 0x17, -1, "I", "I" },
            { "BracketLeft", 0x1A, -1, "[", "^" },
            { "Space", 0x39, -1, "SPACE", "SPACE" },
            { "Digit1", 0x02, -1, "1", "&" },
            { "Digit2", 0x03, -1, "2", "\xc3\x89" },          // U+00C9
            { "Digit3", 0x04, -1, "3", "\"" },
            { "Digit4", 0x05, -1, "4", "'" },
            { "Digit5", 0x06, -1, "5", "(" },
            { "Digit6", 0x07, -1, "6", "-" },
            { "Enter", 0x1C, -1, "ENTER", "ENTER" },
            { "Backspace", 0x0E, -1, "BACKSPACE", "BACKSPACE" },
        };

       #if ! defined (_WIN32) && ! defined (__linux__) && ! defined (__APPLE__)
        /** The portable fallback: the QWERTY key codes of juce::KeyPress. */
        int juceCode (Pos p) noexcept
        {
            switch (p)
            {
                case Pos::Space:     return juce::KeyPress::spaceKey;
                case Pos::Enter:     return juce::KeyPress::returnKey;
                case Pos::Backspace: return juce::KeyPress::backspaceKey;
                default:             break;
            }
            const char* q = keys[(int) p].qwerty;
            return q[1] == 0 ? (int) (unsigned char) q[0] : 0;
        }
       #endif
    }

    const KeyInfo& info (Pos p) noexcept { return keys[juce::jlimit (0, numPos - 1, (int) p)]; }

    Pos posForScan (int scan) noexcept
    {
        for (int i = 0; i < numPos; ++i)
            if (keys[i].scan == scan)
                return (Pos) i;
        return Pos::count;
    }

    int noteForScan (int scan) noexcept
    {
        const Pos p = posForScan (scan);
        return p == Pos::count ? -1 : keys[(int) p].note;
    }

    const char* layoutName (Layout l) noexcept
    {
        switch (l)
        {
            case Layout::azerty: return "AZERTY";
            case Layout::qwerty: return "QWERTY";
            case Layout::automatic:
            default:             return "AUTO";
        }
    }

    Layout layoutFromText (const juce::String& t) noexcept
    {
        const auto s = t.trim().toLowerCase();
        if (s == "azerty") return Layout::azerty;
        if (s == "qwerty") return Layout::qwerty;
        return Layout::automatic;
    }

    juce::String tableCaption (Pos p, bool azerty)
    {
        const auto& k = info (p);
        return juce::String (juce::CharPointer_UTF8 (azerty ? k.azerty : k.qwerty));
    }

    //==============================================================================
   #if defined (_WIN32)
    namespace
    {
        UINT vkOf (Pos p) noexcept
        {
            return MapVirtualKeyExW ((UINT) keys[(int) p].scan, MAPVK_VSC_TO_VK_EX, GetKeyboardLayout (0));
        }
    }

    bool isDown (Pos p) noexcept
    {
        const UINT vk = vkOf (p);
        return vk != 0 && (GetAsyncKeyState ((int) vk) & 0x8000) != 0;
    }

    bool isScanDown (int scan) noexcept
    {
        const UINT vk = MapVirtualKeyExW ((UINT) scan, MAPVK_VSC_TO_VK_EX, GetKeyboardLayout (0));
        return vk != 0 && (GetAsyncKeyState ((int) vk) & 0x8000) != 0;
    }

    int logicalZScan()
    {
        // the key whose character is "z" (no modifier), whatever the layout
        const HKL hkl = GetKeyboardLayout (0);
        BYTE state[256] = {};
        for (int scan = 0x01; scan < 0x60; ++scan)
        {
            const UINT vk = MapVirtualKeyExW ((UINT) scan, MAPVK_VSC_TO_VK_EX, hkl);
            if (vk == 0)
                continue;
            WCHAR buf[8] = {};
            // flag 4: the keyboard state (dead keys) is left as it is
            if (ToUnicodeEx (vk, (UINT) scan, state, buf, 8, 4, hkl) == 1 && (buf[0] == L'z' || buf[0] == L'Z'))
                return scan;
        }
        const UINT viaVk = MapVirtualKeyExW ((UINT) 'Z', MAPVK_VK_TO_VSC, hkl);   // the layout's VK_Z
        return viaVk != 0 ? (int) viaVk : 0x2C;
    }

    bool isLogicalZDown (int zScan) noexcept { return isScanDown (zScan); }

    juce::String systemCaption (Pos p)
    {
        if (p == Pos::Space || p == Pos::Enter || p == Pos::Backspace)
            return tableCaption (p, false);
        const HKL hkl = GetKeyboardLayout (0);
        const UINT vk = MapVirtualKeyExW ((UINT) keys[(int) p].scan, MAPVK_VSC_TO_VK_EX, hkl);
        if (vk == 0)
            return {};
        BYTE state[256] = {};
        WCHAR buf[8] = {};
        // flag 4: do not change the keyboard state (a dead key such as ^ stays out of the buffer)
        const int r = ToUnicodeEx (vk, (UINT) keys[(int) p].scan, state, buf, 8, 4, hkl);
        if (r == 0)
            return {};
        const int len = r < 0 ? 1 : juce::jmin (r, 7);
        CharUpperBuffW (buf, (DWORD) len);      // the system's upper case (u grave -> U grave)
        juce::String s;
        for (int i = 0; i < len; ++i)
            s += juce::String::charToString ((juce::juce_wchar) buf[i]);
        return s.trim().toUpperCase();
    }

    bool isModifierDown() noexcept
    {
        return (GetAsyncKeyState (VK_CONTROL) & 0x8000) != 0 || (GetAsyncKeyState (VK_MENU) & 0x8000) != 0
            || (GetAsyncKeyState (VK_LWIN) & 0x8000) != 0 || (GetAsyncKeyState (VK_RWIN) & 0x8000) != 0;
    }

    bool isCtrlDown() noexcept { return (GetAsyncKeyState (VK_CONTROL) & 0x8000) != 0; }
   #elif defined (__linux__)
    // PcKeyboardX11.cpp
   #elif defined (__APPLE__)
    // PcKeyboardMac.cpp
   #else
    bool isDown (Pos p) noexcept
    {
        const int code = juceCode (p);
        return code != 0 && juce::KeyPress::isKeyCurrentlyDown (code);
    }

    juce::String systemCaption (Pos) { return {}; }

    bool isModifierDown() noexcept
    {
        const auto m = juce::ModifierKeys::getCurrentModifiersRealtime();
        return m.isCtrlDown() || m.isAltDown() || m.isCommandDown();
    }

    bool isCtrlDown() noexcept { return juce::ModifierKeys::getCurrentModifiersRealtime().isCtrlDown(); }

    bool isScanDown (int scan) noexcept
    {
        const Pos p = posForScan (scan);
        return p != Pos::count && isDown (p);
    }

    int logicalZScan() { return 0x2C; }

    /** juce::KeyPress codes are the layout's characters here: 'z' is the key printed Z. */
    bool isLogicalZDown (int) noexcept { return juce::KeyPress::isKeyCurrentlyDown ('z'); }
   #endif

    juce::String systemLayoutName()
    {
        const auto q = systemCaption (Pos::KeyQ), y = systemCaption (Pos::KeyY);
        if (q.isEmpty())
            return {};
        if (q == "A")
            return "AZERTY";
        if (y == "Z")
            return "QWERTZ";
        return "QWERTY";
    }

    //==============================================================================
    bool PcKeyboard::update()
    {
       #if defined (__linux__)
        snapshotKeys();
       #endif
        bool down[numPos];
        for (int i = 0; i < numPos; ++i)
            down[i] = isDown ((Pos) i);
        return updateWith (down, isModifierDown(), isCtrlDown(), isLogicalZDown (zScan));
    }

    bool PcKeyboard::updateWith (const bool (&down)[numPos], bool modifier, bool ctrl, bool logicalZ)
    {
        if (! initialised)
        {
            for (auto& n : heldNote) n = -1;
            initialised = true;
        }
        bool ours = false;
        // Ctrl + the key printed Z (any layout, any position): UNDO
        if (logicalZ != zWas)
        {
            zWas = logicalZ;
            ours = true;
            if (logicalZ && ctrl && undo)
                undo();
        }
        else if (logicalZ)
        {
            ours = true;
        }
        for (int i = 0; i < numPos; ++i)
        {
            const bool d = down[i];
            if (d)
                ours = true;
            if (d == was[i])
                continue;
            ours = true;
            was[i] = d;
            const Pos p = (Pos) i;
            if (i < numNoteKeys)
            {
                if (d)
                {
                    if (! modifier && heldNote[i] < 0)
                    {
                        const int note = juce::jlimit (0, 127, 12 * (octave + 1) + keys[i].note);
                        heldNote[i] = note;
                        if (noteOn) noteOn (note, velocity);
                    }
                }
                else if (heldNote[i] >= 0)
                {
                    const int note = heldNote[i];
                    heldNote[i] = -1;
                    if (noteOff) noteOff (note);
                }
                continue;
            }
            if (p == Pos::Space)
            {
                if (d && ! modifier && ! sustainDown)
                {
                    sustainDown = true;
                    if (sustain) sustain (true);
                }
                else if (! d && sustainDown)
                {
                    sustainDown = false;
                    if (sustain) sustain (false);
                }
                continue;
            }
            if (! d || modifier)
                continue;      // Ctrl + the physical Z position (printed W on AZERTY) is not UNDO
            switch (p)
            {
                case Pos::KeyZ: octave = juce::jlimit (1, 6, octave - 1); if (changed) changed(); break;
                case Pos::KeyX: octave = juce::jlimit (1, 6, octave + 1); if (changed) changed(); break;
                case Pos::KeyC: velocity = juce::jlimit (1, 127, velocity - 10); if (changed) changed(); break;
                case Pos::KeyV: velocity = juce::jlimit (1, 127, velocity + 10); if (changed) changed(); break;
                case Pos::Digit1: case Pos::Digit2: case Pos::Digit3: case Pos::Digit4: case Pos::Digit5: case Pos::Digit6:
                    if (armTrack) armTrack (i - (int) Pos::Digit1);
                    break;
                case Pos::Enter:     if (recPlay) recPlay(); break;
                case Pos::Backspace: if (clearTrack) clearTrack(); break;
                default: break;
            }
        }
        return ours;
    }

    void PcKeyboard::releaseAll()
    {
        if (! initialised)
            return;
        for (int i = 0; i < numNoteKeys; ++i)
            if (heldNote[i] >= 0)
            {
                const int note = heldNote[i];
                heldNote[i] = -1;
                if (noteOff) noteOff (note);
            }
        if (sustainDown)
        {
            sustainDown = false;
            if (sustain) sustain (false);
        }
        for (auto& w : was) w = false;
        zWas = false;
    }

    void PcKeyboard::refreshCaptions()
    {
        zScan = logicalZScan();
        detected = systemLayoutName();
        const bool tableAzerty = layout == Layout::azerty || (layout == Layout::automatic && detected == "AZERTY");
        for (int i = 0; i < numPos; ++i)
        {
            juce::String c;
            if (layout == Layout::automatic)
                c = systemCaption ((Pos) i);
            if (c.isEmpty())
                c = tableCaption ((Pos) i, tableAzerty);
            captions[i] = c;
        }
        if (changed) changed();
    }

    juce::String PcKeyboard::captionForNote (int midi) const
    {
        const int offset = midi - 12 * (octave + 1);
        if (offset < 0 || offset >= numNoteKeys)
            return {};
        for (int i = 0; i < numNoteKeys; ++i)
            if (keys[i].note == offset)
                return captions[i].isNotEmpty() ? captions[i] : tableCaption ((Pos) i, false);
        return {};
    }

    juce::String PcKeyboard::layoutLabel() const
    {
        if (layout != Layout::automatic)
            return layoutName (layout);
        return detected.isNotEmpty() ? "AUTO (" + detected + ")" : juce::String ("AUTO");
    }
}
