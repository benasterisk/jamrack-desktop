// JamRack app (stage B): MIDI LEARN for the looper's hands-free actions.
//
// A footswitch (BOSS Gigcaster 5, Line 6 POD XT Live, any MIDI pedal board) sends a
// CONTROL CHANGE (or a PROGRAM CHANGE) when it is pressed. Learning: the window asks for
// an action (learn (a)), the next CC or PC that arrives is bound to it (its channel and
// number); a binding that another action had moves to the new one. Then every matching
// message triggers the action and is CONSUMED (it does not reach the rack nor the MIDI
// output); every other message, notes first, passes untouched.
//
// Two kinds of switches: momentary ones send 127 when pressed and 0 when released; toggle
// (latching) ones send 127 and 0 on alternate presses. Learning starts as "toggle" (every
// message triggers); if the same CC then comes back below 64 within 3 s after a value of
// 64 or more, the binding becomes "momentary" (only values >= 64 trigger; the release is
// swallowed). The kind can be flipped in the window (setMomentary). A PC always triggers.
//
// Threads: handle() runs on the audio thread (it reads atomics only); learn / clear /
// setMomentary / load on the message thread. Bindings are packed in one atomic per action.
// Saved as text: "recPlay=cc:1:80:m;stop=pc:1:3" (kind:channel:number[:m]).
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace jamrack::looper
{
    enum class Action : int
    {
        recPlay = 0,     // REC / PLAY / OVERDUB of the armed track (the track button)
        stopPlay,        // STOP (PLAY when stopped)
        undo,            // UNDO the armed track's last pass
        clear,           // CLEAR the armed track
        nextTrack,       // arm the next track (RACK -> 1 -> ... -> 6 -> RACK)
        prevTrack,
        metronome,       // METRONOME on / off
        tap,             // TAP TEMPO
        count
    };

    const char* actionKey (Action) noexcept;      // "recPlay" (the saved text)
    const char* actionLabel (Action) noexcept;    // "REC / PLAY / DUB" (the window)

    struct Binding
    {
        enum Kind : int { none = 0, cc = 1, pc = 2 };
        int kind = none;
        int channel = 1;        // 1..16
        int number = 0;         // CC or program number 0..127
        bool momentary = false;

        bool operator== (const Binding& o) const noexcept
        {
            return kind == o.kind && channel == o.channel && number == o.number && momentary == o.momentary;
        }
        bool sameSource (const Binding& o) const noexcept { return kind == o.kind && kind != none && channel == o.channel && number == o.number; }
        uint32_t pack() const noexcept;
        static Binding unpack (uint32_t v) noexcept;
        /** "CC 80 ch 1 (momentary)", "PC 3 ch 1", "-". */
        std::string describe() const;
    };

    class MidiLearn
    {
    public:
        MidiLearn();

        // ---- message thread
        void learn (Action a) noexcept { learning.store ((int) a, std::memory_order_release); }
        void cancelLearn() noexcept { learning.store (-1, std::memory_order_release); }
        int learningAction() const noexcept { return learning.load (std::memory_order_acquire); }
        void clear (Action a) noexcept { slots[(int) a].store (0, std::memory_order_release); }
        void setMomentary (Action a, bool on) noexcept;
        void set (Action a, const Binding& b) noexcept;
        Binding get (Action a) const noexcept { return Binding::unpack (slots[(int) a].load (std::memory_order_acquire)); }
        /** Counts learnt bindings since start (the window refreshes its list when it moves). */
        int changeCount() const noexcept { return changes.load (std::memory_order_acquire); }

        std::string save() const;
        void load (const std::string& text) noexcept;
        void clearAll() noexcept;

        // ---- audio thread
        /**
         * One incoming MIDI message (1..3 bytes) at `time` (frames, any monotonic count;
         * sampleRate tells how long 3 s is). Returns the action to run (or -1); `consumed`
         * says whether the message must be kept from the rack and the MIDI output.
         */
        int handle (const uint8_t* data, int size, long long time, double sampleRate, bool& consumed) noexcept;

    private:
        std::atomic<uint32_t> slots[(int) Action::count];
        std::atomic<int> learning { -1 };
        std::atomic<int> changes { 0 };
        // the momentary probe after a learn (audio thread only)
        int probeAction = -1;
        Binding probe;
        long long probeUntil = 0;
        bool probeHigh = false;
    };
}
