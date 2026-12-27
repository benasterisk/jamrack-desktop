#include "MidiLearn.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace jamrack::looper
{
    const char* actionKey (Action a) noexcept
    {
        static const char* const keys[(int) Action::count] = {
            "recPlay", "stopPlay", "undo", "clear", "nextTrack", "prevTrack", "metronome", "tap"
        };
        const int i = (int) a;
        return i >= 0 && i < (int) Action::count ? keys[i] : "";
    }

    const char* actionLabel (Action a) noexcept
    {
        static const char* const labels[(int) Action::count] = {
            "REC / PLAY / DUB", "STOP / PLAY", "UNDO", "CLEAR TRACK", "NEXT TRACK", "PREVIOUS TRACK",
            "METRONOME ON / OFF", "TAP TEMPO"
        };
        const int i = (int) a;
        return i >= 0 && i < (int) Action::count ? labels[i] : "";
    }

    //==============================================================================
    uint32_t Binding::pack() const noexcept
    {
        if (kind == none)
            return 0;
        const uint32_t ch = (uint32_t) ((channel < 1 ? 1 : (channel > 16 ? 16 : channel)) - 1);
        const uint32_t num = (uint32_t) (number < 0 ? 0 : (number > 127 ? 127 : number));
        return (uint32_t) (kind & 3) | ((momentary ? 1u : 0u) << 2) | (ch << 3) | (num << 7);
    }

    Binding Binding::unpack (uint32_t v) noexcept
    {
        Binding b;
        b.kind = (int) (v & 3);
        if (b.kind != cc && b.kind != pc)
        {
            b.kind = none;
            return b;
        }
        b.momentary = ((v >> 2) & 1) != 0;
        b.channel = (int) ((v >> 3) & 15) + 1;
        b.number = (int) ((v >> 7) & 127);
        return b;
    }

    std::string Binding::describe() const
    {
        if (kind == none)
            return "-";
        char text[64];
        if (kind == cc)
            std::snprintf (text, sizeof (text), "CC %d  ch %d  (%s)", number, channel, momentary ? "momentary" : "toggle");
        else
            std::snprintf (text, sizeof (text), "PC %d  ch %d", number + 1, channel);
        return text;
    }

    //==============================================================================
    MidiLearn::MidiLearn()
    {
        for (auto& s : slots)
            s.store (0);
    }

    void MidiLearn::setMomentary (Action a, bool on) noexcept
    {
        auto b = get (a);
        if (b.kind != Binding::cc)
            return;
        b.momentary = on;
        set (a, b);
    }

    void MidiLearn::set (Action a, const Binding& b) noexcept
    {
        const int ai = (int) a;
        if (ai < 0 || ai >= (int) Action::count)
            return;
        if (b.kind != Binding::none)
            for (int k = 0; k < (int) Action::count; ++k)
                if (k != ai && Binding::unpack (slots[k].load()).sameSource (b))
                    slots[k].store (0, std::memory_order_release);
        slots[ai].store (b.pack(), std::memory_order_release);
        changes.fetch_add (1, std::memory_order_acq_rel);
    }

    void MidiLearn::clearAll() noexcept
    {
        for (auto& s : slots)
            s.store (0, std::memory_order_release);
        changes.fetch_add (1, std::memory_order_acq_rel);
    }

    std::string MidiLearn::save() const
    {
        std::string out;
        for (int k = 0; k < (int) Action::count; ++k)
        {
            const auto b = Binding::unpack (slots[k].load (std::memory_order_acquire));
            if (b.kind == Binding::none)
                continue;
            char item[64];
            std::snprintf (item, sizeof (item), "%s=%s:%d:%d%s", actionKey ((Action) k), b.kind == Binding::cc ? "cc" : "pc",
                           b.channel, b.number, b.momentary ? ":m" : "");
            if (! out.empty())
                out += ';';
            out += item;
        }
        return out;
    }

    void MidiLearn::load (const std::string& text) noexcept
    {
        for (auto& s : slots)
            s.store (0, std::memory_order_release);
        size_t start = 0;
        while (start < text.size())
        {
            size_t end = text.find (';', start);
            if (end == std::string::npos)
                end = text.size();
            const std::string item = text.substr (start, end - start);
            start = end + 1;
            const size_t eq = item.find ('=');
            if (eq == std::string::npos)
                continue;
            const std::string key = item.substr (0, eq), value = item.substr (eq + 1);
            int action = -1;
            for (int k = 0; k < (int) Action::count; ++k)
                if (key == actionKey ((Action) k))
                    action = k;
            if (action < 0 || value.size() < 4)
                continue;
            Binding b;
            b.kind = value.compare (0, 3, "cc:") == 0 ? Binding::cc : (value.compare (0, 3, "pc:") == 0 ? Binding::pc : Binding::none);
            if (b.kind == Binding::none)
                continue;
            const char* p = value.c_str() + 3;
            char* next = nullptr;
            b.channel = (int) std::strtol (p, &next, 10);
            if (next == p || *next != ':')
                continue;
            p = next + 1;
            b.number = (int) std::strtol (p, &next, 10);
            if (next == p)
                continue;
            b.momentary = std::strcmp (next, ":m") == 0;
            if (b.channel < 1 || b.channel > 16 || b.number < 0 || b.number > 127)
                continue;
            slots[action].store (b.pack(), std::memory_order_release);
        }
        changes.fetch_add (1, std::memory_order_acq_rel);
    }

    //==============================================================================
    int MidiLearn::handle (const uint8_t* d, int size, long long time, double sampleRate, bool& consumed) noexcept
    {
        consumed = false;
        if (size < 2)
            return -1;
        const int status = d[0] & 0xF0;
        Binding in;
        in.kind = status == 0xB0 && size >= 3 ? Binding::cc : (status == 0xC0 ? Binding::pc : Binding::none);
        if (in.kind == Binding::none)
            return -1;
        in.channel = (d[0] & 0x0F) + 1;
        in.number = d[1] & 0x7F;
        const int value = in.kind == Binding::cc ? (d[2] & 0x7F) : 127;

        // learning: this message names the switch
        int la = learning.load (std::memory_order_acquire);
        if (la >= 0 && la < (int) Action::count && learning.compare_exchange_strong (la, -1, std::memory_order_acq_rel))
        {
            for (int k = 0; k < (int) Action::count; ++k)
                if (k != la && Binding::unpack (slots[k].load()).sameSource (in))
                    slots[k].store (0, std::memory_order_release);
            slots[la].store (in.pack(), std::memory_order_release);
            changes.fetch_add (1, std::memory_order_acq_rel);
            probeAction = in.kind == Binding::cc ? la : -1;
            probe = in;
            probeUntil = time + (long long) (3.0 * (sampleRate > 0 ? sampleRate : 48000.0));
            probeHigh = value >= 64;
            consumed = true;
            return -1;
        }

        // just after a learn: a release below 64 marks a momentary switch
        if (probeAction >= 0)
        {
            if (time > probeUntil)
            {
                probeAction = -1;
            }
            else if (probe.sameSource (in))
            {
                const bool release = probeHigh && value < 64;
                const int a = probeAction;
                probeAction = -1;
                if (release)
                {
                    auto b = Binding::unpack (slots[a].load (std::memory_order_acquire));
                    if (b.sameSource (probe))
                    {
                        b.momentary = true;
                        slots[a].store (b.pack(), std::memory_order_release);
                        changes.fetch_add (1, std::memory_order_acq_rel);
                    }
                    consumed = true;
                    return -1;
                }
            }
        }

        for (int k = 0; k < (int) Action::count; ++k)
        {
            const auto b = Binding::unpack (slots[k].load (std::memory_order_acquire));
            if (! b.sameSource (in))
                continue;
            consumed = true;
            if (b.kind == Binding::cc && b.momentary && value < 64)
                return -1;          // the release of a momentary switch
            return k;
        }
        return -1;
    }
}
