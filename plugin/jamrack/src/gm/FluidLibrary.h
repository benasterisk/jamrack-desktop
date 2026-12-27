// JamRack: is the FluidSynth library there? (jamrack/src/gm/GmHost.cpp asks before its first call.)
//
// The published VST3 plugins carry FluidSynth (LGPL 2.1) as a separate library the user can replace:
//   Windows  Contents/x86_64-win/libfluidsynth-3.dll, next to the plugin
//   macOS    Contents/Frameworks/libfluidsynth.3.dylib   (rpath @loader_path/../Frameworks)
//   Linux    Contents/x86_64-linux/libfluidsynth-jamrack.so.3   (rpath $ORIGIN)
// macOS and Linux resolve it from the plugin's own rpath. Windows looks next to the HOST's program,
// not next to the plugin, so the plugins delay-load it (JAMRACK_FLUIDSYNTH_DELAYLOAD) and
// FluidLibrary.cpp loads it by its full path. When it is missing the GM modules say so and stay
// silent instead of taking the host down.
#pragma once

namespace jamrack::gm
{
    bool fluidLibraryAvailable() noexcept;
}
