// JamRack app 0.3.1: the computer keyboard plays like the web JamRack (js/input/pckeys.js),
// by PHYSICAL key position, so that it works the same on any layout:
//   home row  (QWERTY a s d f g h j k l ; ' \  = AZERTY q s d f g h j k l m ù *) = white keys
//   row above (QWERTY w e t y u o p ]          = AZERTY z e t y u o p $)        = black keys
//   offsets exactly as the web's NOTE_CODES (KeyA = C, KeyW = C#, ... Backslash = G + 1 octave)
//   Space = sustain, physical Z / X = octave - / +, physical C / V = velocity - / + 10
//   Ctrl / Alt / Win combinations are never taken; keys held when the window loses the focus
//   are released.
// The app's own keys (not note keys): the digit row 1..6 (physical: AZERTY & é " ' ( -) arms a
// looper track, Enter = REC / PLAY of the armed track, Backspace = CLEAR the armed track (asks
// first), and Ctrl + Z = UNDO (0.3.3: on the key PRINTED Z of the active layout, found by the
// character it types, as every Windows program does: on AZERTY the key left of E; Ctrl + the
// physical Z position, printed W on AZERTY, does nothing).
//
// The physical positions are the PC scan codes of a US keyboard (set 1). Windows: the key
// state of a position is read through the virtual key the active layout gives that scan code
// (MapVirtualKeyEx + GetAsyncKeyState), and the captions are what the active layout types
// for each scan code (ToUnicodeEx without touching the dead-key state); the layout is
// re-read when the window comes to the front (Win + Space may have changed it).
// Linux (PcKeyboardX11.cpp, X11 or XWayland): X keycodes are physical (evdev + 8), the key
// state comes from XQueryKeymap and the captions from the active XKB layout, the same way.
// macOS (PcKeyboardMac.cpp): the virtual key codes are physical, the key state comes from
// CGEventSourceKeyState and the captions from the active layout (UCKeyTranslate); UNDO is
// Cmd + the key printed Z (Control too).
// Elsewhere: the QWERTY characters through juce::KeyPress, and the caption tables.
//
// Pure mapping (positions, offsets, tables) + PcKeyboard (the edge detector, message thread).
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

namespace jamrack::pckeys
{
    enum class Pos : int
    {
        // the note keys (NOTE_CODES order)
        KeyA, KeyW, KeyS, KeyE, KeyD, KeyF, KeyT, KeyG, KeyY, KeyH, KeyU, KeyJ, KeyK, KeyO, KeyL, KeyP,
        Semicolon, Quote, BracketRight, Backslash,
        // the other keys of the web's map and of the captions
        KeyZ, KeyX, KeyC, KeyV, KeyQ, KeyR, KeyI, BracketLeft,
        Space, Digit1, Digit2, Digit3, Digit4, Digit5, Digit6, Enter, Backspace,
        count
    };
    constexpr int numPos = (int) Pos::count;
    constexpr int numNoteKeys = 20;

    struct KeyInfo
    {
        const char* code;        // the web's event.code
        int scan;                // PC scan code (set 1) of that position
        int note;                // semitones above the keyboard's base C, -1: not a note key
        const char* qwerty;      // caption on QWERTY (the web's QWERTY_LABELS)
        const char* azerty;      // caption on AZERTY (the web's AZERTY_LABELS, UTF-8)
    };

    const KeyInfo& info (Pos p) noexcept;
    /** The position of a scan code, or Pos::count. */
    Pos posForScan (int scan) noexcept;
    /** The note offset of a scan code (-1: not a note key). */
    int noteForScan (int scan) noexcept;

    enum class Layout : int { automatic = 0, azerty = 1, qwerty = 2 };
    /** "AUTO", "AZERTY", "QWERTY" (the selector); text "auto" / "azerty" / "qwerty" (settings). */
    const char* layoutName (Layout) noexcept;
    Layout layoutFromText (const juce::String&) noexcept;

    /** The caption of a position from the web's tables (AZERTY or QWERTY). */
    juce::String tableCaption (Pos p, bool azerty);

    // ---- the platform part (Windows; Linux: PcKeyboardX11.cpp; macOS: PcKeyboardMac.cpp;
    //      portable fallback elsewhere)
    /** The name of the UNDO modifier on this system: "Cmd" on a Mac, else "Ctrl". */
    inline const char* undoModifierName() noexcept
    {
       #if defined (__APPLE__)
        return "Cmd";
       #else
        return "Ctrl";
       #endif
    }
   #if defined (__linux__)
    /** Reads the state of every key once (XQueryKeymap): isDown and the others below answer from it. */
    void snapshotKeys() noexcept;
   #endif
    /** Is the key at this physical position down now? */
    bool isDown (Pos p) noexcept;
    /** What the active layout types for this physical position (upper case), empty if unknown. */
    juce::String systemCaption (Pos p);
    /** The active layout seen through its letters: "AZERTY", "QWERTZ", "QWERTY", or "" (unknown). */
    juce::String systemLayoutName();
    bool isModifierDown() noexcept;          // Ctrl, Alt or Win (macOS: Control, Option or Command)
    bool isCtrlDown() noexcept;              // the UNDO modifier (macOS: Command, Control too)
    /** Is the key at this scan code down now? */
    bool isScanDown (int scan) noexcept;
    /** The scan code of the key that types "z" on the active layout (ToUnicodeEx over the
     *  keys; QWERTY's 0x2C when unknown): the key of Ctrl + Z. */
    int logicalZScan();
    /** Is the key printed Z down (zScan: logicalZScan())? */
    bool isLogicalZDown (int zScan) noexcept;

    //==============================================================================
    /** The edge detector: the window calls update() on every key change; the callbacks fire on
     *  the message thread. */
    class PcKeyboard
    {
    public:
        std::function<void (int note, int velocity)> noteOn;
        std::function<void (int note)> noteOff;
        std::function<void (bool down)> sustain;
        std::function<void()> changed;                 // octave, velocity or captions
        std::function<void (int track)> armTrack;      // digit 1..6 (0-based)
        std::function<void()> recPlay, undo, clearTrack;

        int octave = 4;           // the row starts at C4 (the web's state.kb.octave), 1..6
        int velocity = 100;       // 1..127
        Layout layout = Layout::automatic;

        /** Reads every position; fires the edges. True when one of its keys is down or changed
         *  (the window then keeps the key from the other components). */
        bool update();
        /** The window lost the focus: every note held ends, the pedal goes up. */
        void releaseAll();
        /** The captions for the current layout choice (AUTO: the system's, else the tables). */
        void refreshCaptions();
        juce::String caption (Pos p) const { return captions[(int) p]; }
        /** The caption of the PC key that plays this MIDI note now ("" if none). */
        juce::String captionForNote (int midi) const;
        /** "AUTO (AZERTY)", "QWERTY"... */
        juce::String layoutLabel() const;

        /** Tests: the edge logic with a given key state (true = down); logicalZ: the key printed
         *  Z (Ctrl + it = UNDO), whatever its position. */
        bool updateWith (const bool (&down)[numPos], bool modifier, bool ctrl, bool logicalZ = false);
        /** The scan code of the key printed Z, read with the captions. */
        int undoScan() const noexcept { return zScan; }

    private:
        bool was[numPos] = {};
        int heldNote[numNoteKeys];
        bool sustainDown = false;
        bool zWas = false;
        int zScan = 0x2C;
        juce::String captions[numPos];
        juce::String detected;
        bool initialised = false;
    };
}
