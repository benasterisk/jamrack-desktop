// JamRack app 0.7.0: PROJECTS. A project file keeps a looper session the way a DAW keeps a
// song: the sound of every track, its notes (NOTES tracks, BAND parts, the notes beside a
// recorded sound), the loop's tempo, beats and length, and the whole state of the processor
// (track instruments, mixers, rack, guitar, metronome, BAND, MIDI LEARN...). Opening it puts all
// of that back, the transport stopped at bar 1.
//
// The file "<name>.jamrack" is a ZIP archive (rename it .zip to look inside):
//   project.xml     format, rate, tempo, beats, bars, the loop in frames; per track: its WAV,
//                   NOTES / BAND flags, its notes ("start length key velocity" in frames)
//   state.bin       the processor's state (AudioProcessor::getStateInformation)
//   track<k>.wav    the loop of track k: stereo, 32-bit float, the project's rate, exactly
//                   the loop's length (the files a DAW can import as they are)
// Not kept: the UNDO layers, the WAV recorder's file, the play head.
//
// A project made at another sample rate is brought to the looper's: the loop's length is the
// one of its tempo at the new rate (whole frames), the sound is resampled onto it (windowed
// sinc, the loop taken as a circle), the notes are moved in proportion.
//
// Message thread. The file is written beside its target and renamed (never a half file).
#pragma once

#include "Looper.h"

namespace jamrack::looper::project
{
    inline constexpr const char* extension = ".jamrack";
    inline constexpr int formatVersion = 1;

    /** `in` taken as one turn of a loop, resampled to outFrames frames. */
    std::vector<float> resampleLoop (const std::vector<float>& in, long long outFrames);
    /** The set at `rate` (nothing to do when it is already). */
    bool convertToRate (Looper::LoopSet& set, double rate, juce::String& error);

    bool write (const juce::File& file, const Looper::LoopSet& set, const juce::MemoryBlock& processorState, juce::String& error);
    bool read (const juce::File& file, Looper::LoopSet& set, juce::MemoryBlock& processorState, juce::String& error);

    /** SAVE: the looper's tracks and the processor's state into `file`. */
    bool save (juce::AudioProcessor& processor, Looper& looper, const juce::File& file, juce::String& error);
    /** OPEN: the loops of now are replaced by the file's. `note`: what was adapted (the rate). */
    bool open (juce::AudioProcessor& processor, Looper& looper, const juce::File& file, juce::String& error, juce::String& note);
    /** NEW: every loop cleared (the settings stay). */
    void clear (Looper& looper);
}
