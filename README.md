# JamRack desktop and plugins

JamRack is a rack of synths and samplers you play with a guitar, a MIDI keyboard or your computer
keyboard. This repository holds the source code of:

- the **JamRack application** for Windows, macOS and Linux, with its six-track looper and BAND, which
  writes a bass line and drums from the chords you record;
- **JamRack FX** and **JamRack Inst**, the rack as VST® 3 plugins;
- **MidPluck**, a VST® 3 plugin that turns a guitar into MIDI notes.

![The looper: chords on track 4, bass and drums written by BAND on tracks 1 and 5](docs/band.webp)

**Just want to play?** Get the ready-made files on the website, in 20 languages:
[application](https://jamrack.openmindlab.fr/download/) · [plugins](https://jamrack.openmindlab.fr/plugins/) ·
[play in the browser](https://jamrack.openmindlab.fr/play/).
The browser version has its own repository: [jamrack](https://github.com/benasterisk/jamrack).

Everything is free and open source. [Every donation](https://jamrack.openmindlab.fr/don?from=jamrack&lang=en)
is greatly appreciated.

These are test versions. The chord mode of the guitar (POLY) is still in beta, and the plugins have not been
tried in every music software.

## Build

You need CMake 3.22 or later and a C++17 compiler (Visual Studio 2022, Xcode or GCC). CMake downloads
[JUCE](https://github.com/juce-framework/JUCE) 8.0.15 and [FluidSynth](https://github.com/FluidSynth/fluidsynth) 2.5.7.

```
cmake -S plugin -B plugin/build -DJAMRACK_FLUIDSYNTH_SHARED=ON
cmake --build plugin/build --config Release
```

The General MIDI sounds are not in this repository. Put `GeneralUser-GS.sf2` (it is in every JamRack package) in a `soundfonts`
folder next to the application.

On Windows, also copy `libfluidsynth-3.dll` from `plugin/build/_deps/fluidsynth-build/src/Release` next to
`JamRack.exe` (`plugin/build/jamrack_app_artefacts/Release/Standalone`). The tests run with
`ctest --test-dir plugin/build -C Release`; they need that DLL on the `PATH`, and some use sound banks and recordings
that are not in this repository.

| Option | Default | Effect |
| --- | --- | --- |
| `JAMRACK_FLUIDSYNTH_SHARED` | `OFF` | FluidSynth as a separate library, needed for anything you distribute (LGPL) |
| `JAMRACK_ASIO` | `OFF` | ASIO in the Windows application: distributing it needs an agreement with Steinberg |
| `JAMRACK_DSP_ONLY` | `OFF` | only the guitar engines and their tests, without JUCE |
| `CMAKE_OSX_ARCHITECTURES` | this Mac | `"arm64;x86_64"` builds universal macOS files, as published |

## Where things are

| Folder | Contents |
| --- | --- |
| `plugin/dsp` | the guitar engines, one note at a time (MONO) and chords (POLY), without JUCE, and their tests |
| `plugin/src` | MidPluck |
| `plugin/jamrack/src` | the rack, the looper, BAND, the application and its two plugins |
| `plugin/jamrack/release` | notices and packaging |
| `sfz` | the built-in drum and bass banks (CC0 samples), the same as in the browser version |

Some comments mention working documents that are not published.

## Licence

The code is under the [MIT licence](LICENSE). The components it uses keep their own licences, listed in
[THIRD-PARTY-NOTICES.txt](plugin/jamrack/release/THIRD-PARTY-NOTICES.txt). JUCE in particular has its own terms: check
them before you distribute a build.

VST is a registered trademark of Steinberg Media Technologies GmbH.
