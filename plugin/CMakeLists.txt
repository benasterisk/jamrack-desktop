# MidPluck: guitar -> MIDI, VST3 audio effect (Windows, macOS, Linux), MIT licence (LICENSE).
#
# Targets:
#   midpluck_dsp        static library, JUCE-free: the C++ ports of the browser
#                       engines (dsp/: MONO = js/audio/guitar/tracker.js,
#                       POLY = js/audio/guitar/poly/*.js)
#   test_*              closed-form tests, one ctest each (dsp/tests)
#   dump_events         WAV -> note-event JSON, the oracle against the JS (tools/dump_*.cpp)
#   midpluck            the plugin (src/): "MidPluck", VST3 audio effect with MIDI
#                       output, OpenMindLab / Omlb / Mdpk; bundle MidPluck.vst3
#   jamrack_vst3_probe  command-line VST3 host that runs an installed plugin on a
#                       WAV and records its MIDI (tools/vst3_probe.cpp)
#   midpluck_ui_snapshot  renders the editor to PNG in every display state, no DAW
#                       needed (tools/ui_snapshot.cpp)
#   jamrack_fx, jamrack_inst, jamrack_check, jamrack_tests  JamRack (guitar -> the
#                       JamRack rack + MIDI): see the JamRack section at the end of
#                       this file
#
#   cmake -S plugin -B plugin/build -G "Visual Studio 17 2022" -A x64
#   cmake --build plugin/build --config Release
#
# Options:
#   JAMRACK_COPY_AFTER_BUILD  OFF copy each .vst3 into JAMRACK_VST3_DIR after the build
#                                 (close Live and REAPER first: a loaded DLL is locked)
#   JAMRACK_VST3_DIR          D:/VST3
#   JAMRACK_DSP_ONLY          OFF build only the JUCE-free DSP library and tools (no JUCE download)
#   JAMRACK_ASAN              OFF MSVC /fsanitize=address (RelWithDebInfo, never Debug; rule 3.3-7)

cmake_minimum_required(VERSION 3.22)
# macOS (jamrack/README-mac.md): the oldest system the build runs on, and the processor it is
# built for (the build machine's by default: an Intel Mac gives an Intel program)
if(CMAKE_HOST_APPLE)
  set(CMAKE_OSX_DEPLOYMENT_TARGET "10.15" CACHE STRING "Oldest macOS the build runs on")
endif()
project(midpluck VERSION 0.3.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(JAMRACK_COPY_AFTER_BUILD "Copy the built .vst3 bundles into JAMRACK_VST3_DIR" OFF)
set(JAMRACK_VST3_DIR "D:/VST3" CACHE PATH "Folder the .vst3 bundles are copied to after the build")
option(JAMRACK_DSP_ONLY "Build only the JUCE-free DSP library and tools" OFF)
option(JAMRACK_ASAN "Build with AddressSanitizer (MSVC /fsanitize=address)" OFF)

# Static MSVC runtime: a downloaded .vst3 then loads without the VC++
# redistributable (otherwise Live skips it silently).
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Numerical portability with the JavaScript reference (rule 3.3-9): no fused
# multiply-add, no fast-math, no instruction set beyond baseline x86-64.
if(MSVC)
  add_compile_options(/fp:precise /utf-8 /W3)
else()
  add_compile_options(-ffp-contract=off -fno-fast-math)
endif()

if(JAMRACK_ASAN)
  if(MSVC)
    foreach(flag_var CMAKE_CXX_FLAGS_DEBUG CMAKE_CXX_FLAGS_RELWITHDEBINFO CMAKE_C_FLAGS_DEBUG CMAKE_C_FLAGS_RELWITHDEBINFO)
      string(REPLACE "/RTC1" "" ${flag_var} "${${flag_var}}")
      string(REPLACE "/ZI" "/Zi" ${flag_var} "${${flag_var}}")
    endforeach()
    add_compile_options(/fsanitize=address /Zi)
    add_link_options(/INCREMENTAL:NO)
  else()
    add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
  endif()
endif()

# Short git hash of the build, shown in the plugin editor so that every
# owner's report names the exact build it tested ("+" = uncommitted changes).
# Computed at EVERY build (not at configure time) by a custom target that
# rewrites a generated header only when the hash changes; only the editor and
# the processor's label function include it, so a new commit recompiles two
# files, not JUCE.
set(JAMRACK_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
add_custom_target(jamrack_git_hash ALL
  COMMAND "${CMAKE_COMMAND}" "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUT=${JAMRACK_GEN_DIR}/jamrack_git_hash.h"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/git_hash.cmake"
  BYPRODUCTS "${JAMRACK_GEN_DIR}/jamrack_git_hash.h"
  COMMENT "JAMRACK: git hash of the build"
  VERBATIM)

# ---- MidPluck engines, JUCE-free (plan section 2): dsp/ holds the C++ ports of
# js/audio/guitar/tracker.js (MONO) and js/audio/guitar/poly/*.js (POLY).
# Sources are globbed so that each engine adds files without touching this one.
file(GLOB_RECURSE MIDPLUCK_DSP_SOURCES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/dsp/src/*.cpp")
add_library(midpluck_dsp STATIC ${MIDPLUCK_DSP_SOURCES})
target_include_directories(midpluck_dsp
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/dsp/include"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/dsp/src")
set_target_properties(midpluck_dsp PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Closed-form tests: one executable per dsp/tests/test_*.cpp (asserts, exit 1 on failure).
enable_testing()
file(GLOB MIDPLUCK_DSP_TESTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/dsp/tests/test_*.cpp")
foreach(test_src ${MIDPLUCK_DSP_TESTS})
  get_filename_component(test_name "${test_src}" NAME_WE)
  add_executable(${test_name} "${test_src}")
  target_link_libraries(${test_name} PRIVATE midpluck_dsp)
  add_test(NAME ${test_name} COMMAND ${test_name})
  set_tests_properties(${test_name} PROPERTIES ENVIRONMENT "ASAN_OPTIONS=halt_on_error=1")
endforeach()

# dump_events: WAV -> note-event JSON, same format as test/dump-events.mjs (plan 2, 4).
file(GLOB MIDPLUCK_DUMP_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/dump_*.cpp")
add_executable(dump_events ${MIDPLUCK_DUMP_SOURCES})
target_link_libraries(dump_events PRIVATE midpluck_dsp)
set_target_properties(dump_events PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/tools/Release"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/tools/Debug"
  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_BINARY_DIR}/tools/RelWithDebInfo")

# Equivalence oracle on the synthetic corpus (plan 4.1): renders the recipes,
# runs the JS engines and dump_events on the same WAVs, diffs note for note.
find_program(NODE node)
if(NODE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../test/render-plucks.mjs")
  add_test(NAME oracle_synthetic
    COMMAND "${NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/../test/render-plucks.mjs"
            --check --dump "$<TARGET_FILE:dump_events>" --out "${CMAKE_BINARY_DIR}/oracle")
endif()

# calib_probe + the calibration oracle (29 October 2026): PluckCapture / makeProfile of
# dsp/poly/calibrate against js/audio/guitar/poly/calibrate.js on synthetic plucks, to the bit.
add_executable(calib_probe tools/calib_probe.cpp tools/dump_common.cpp)
target_link_libraries(calib_probe PRIVATE midpluck_dsp)
target_include_directories(calib_probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tools")
set_target_properties(calib_probe PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/tools/Release"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/tools/Debug"
  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_BINARY_DIR}/tools/RelWithDebInfo")
if(NODE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../test/poly-calibrate-oracle.mjs")
  add_test(NAME oracle_calibrate
    COMMAND "${NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/../test/poly-calibrate-oracle.mjs"
            --check --probe "$<TARGET_FILE:calib_probe>" --out "${CMAKE_BINARY_DIR}/oracle-calibrate")
endif()

if(JAMRACK_DSP_ONLY)
  message(STATUS "JAMRACK_DSP_ONLY: JUCE not fetched, engines, tests and dump_events only")
  return()
endif()

include(FetchContent)
FetchContent_Declare(JUCE
  GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
  GIT_TAG 8.0.15
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(JUCE)

# The plugin (plan sections 2 and 3). An audio effect, not an instrument: it
# needs the audio input of the guitar track (owner decision, 8 October; the M0
# instrument variant was dropped). PLUGIN_CODE Mdpk is MidPluck's own: JUCE
# derives the VST3 class id from manufacturer + plugin codes, so it never
# collides with the M0 prototypes (Jamr Gtm0 / Gtm9) a host may still list.
juce_add_plugin(midpluck
  PRODUCT_NAME "MidPluck"
  COMPANY_NAME "OpenMindLab"
  PLUGIN_MANUFACTURER_CODE Omlb
  PLUGIN_CODE Mdpk
  VERSION ${PROJECT_VERSION}
  FORMATS VST3
  IS_SYNTH FALSE
  NEEDS_MIDI_INPUT FALSE
  NEEDS_MIDI_OUTPUT TRUE
  IS_MIDI_EFFECT FALSE
  EDITOR_WANTS_KEYBOARD_FOCUS FALSE
  VST3_CATEGORIES "Fx" "Tools"
  # the copy step is enabled below, after the licence files are in the bundle
  COPY_PLUGIN_AFTER_BUILD FALSE
  VST3_COPY_DIR "${JAMRACK_VST3_DIR}")

# The fonts embedded in the editor are under the SIL OFL 1.1, whose condition 2
# asks every copy to carry the copyright notice and the licence: the three
# OFL.txt files go into the bundle (MidPluck.vst3/Contents/Resources), so any
# zip or Release of the bundle ships them. POST_BUILD commands run in the order
# they are added: this one before JUCE's copy into JAMRACK_VST3_DIR.
get_target_property(MIDPLUCK_VST3_BUNDLE midpluck_VST3 JUCE_PLUGIN_ARTEFACT_FILE)
add_custom_command(TARGET midpluck_VST3 POST_BUILD
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${MIDPLUCK_VST3_BUNDLE}/Contents/Resources"
  COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/unbounded/OFL.txt"
          "${MIDPLUCK_VST3_BUNDLE}/Contents/Resources/OFL-Unbounded.txt"
  COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/barlowcondensed/OFL.txt"
          "${MIDPLUCK_VST3_BUNDLE}/Contents/Resources/OFL-BarlowCondensed.txt"
  COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/splinesansmono/OFL.txt"
          "${MIDPLUCK_VST3_BUNDLE}/Contents/Resources/OFL-SplineSansMono.txt"
  COMMENT "MidPluck: font licences into the bundle"
  VERBATIM)
if(JAMRACK_COPY_AFTER_BUILD)
  juce_enable_copy_plugin_step(midpluck)
endif()

# The editor (src/PluginEditor.cpp + src/ui/): the JAMRACK look, with the web
# app's three typefaces embedded as binary data (resources/fonts, SIL OFL 1.1,
# static Latin subsets: about 270 kB, see resources/fonts/README.md).
juce_add_binary_data(midpluck_ui_assets
  HEADER_NAME "MidPluckAssets.h"
  NAMESPACE MidPluckAssets
  SOURCES
    resources/fonts/unbounded/Unbounded-Medium.ttf
    resources/fonts/unbounded/Unbounded-ExtraBold.ttf
    resources/fonts/barlowcondensed/BarlowCondensed-Regular.ttf
    resources/fonts/barlowcondensed/BarlowCondensed-Medium.ttf
    resources/fonts/barlowcondensed/BarlowCondensed-SemiBold.ttf
    resources/fonts/splinesansmono/SplineSansMono-Regular.ttf
    resources/fonts/splinesansmono/SplineSansMono-Medium.ttf)
set_target_properties(midpluck_ui_assets PROPERTIES POSITION_INDEPENDENT_CODE ON)

set(MIDPLUCK_EDITOR_SOURCES
  src/PluginEditor.cpp
  src/ui/JamrackLookAndFeel.cpp
  src/ui/Widgets.cpp
  src/ui/EngineDisplay.cpp)

target_sources(midpluck PRIVATE
  src/PluginProcessor.cpp
  ${MIDPLUCK_EDITOR_SOURCES})

target_compile_definitions(midpluck PUBLIC
  JUCE_WEB_BROWSER=0
  JUCE_USE_CURL=0
  JUCE_VST3_CAN_REPLACE_VST2=0
  JUCE_DISPLAY_SPLASH_SCREEN=0)

add_dependencies(midpluck jamrack_git_hash)
target_include_directories(midpluck PRIVATE "${JAMRACK_GEN_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")

target_link_libraries(midpluck PRIVATE
  midpluck_dsp
  midpluck_ui_assets
  juce::juce_audio_utils
  PUBLIC
  juce::juce_recommended_config_flags
  juce::juce_recommended_lto_flags
  juce::juce_recommended_warning_flags)

# vst3_probe: a command-line VST3 host that loads an installed .vst3, feeds
# it a WAV and records the MIDI it emits (plugin/tools/vst3_probe.cpp). Used
# to check the plugins headlessly, without a DAW.
juce_add_console_app(jamrack_vst3_probe PRODUCT_NAME "vst3_probe")
target_sources(jamrack_vst3_probe PRIVATE tools/vst3_probe.cpp)
target_compile_definitions(jamrack_vst3_probe PRIVATE
  JUCE_PLUGINHOST_VST3=1
  JUCE_WEB_BROWSER=0
  JUCE_USE_CURL=0)
target_link_libraries(jamrack_vst3_probe PRIVATE
  juce::juce_audio_utils
  PUBLIC
  juce::juce_recommended_config_flags
  juce::juce_recommended_warning_flags)

# midpluck_ui_snapshot: renders the editor to PNG without a DAW, for every
# display state (MONO idle / playing, POLY, POLY loading, ECO, BYPASSED,
# warnings) at 100 % and 150 % scaling (plugin/tools/ui_snapshot.cpp). It
# compiles the plugin's own processor and editor sources with the plugin's
# JucePlugin_Name and version, so what it renders is what the host shows.
#   midpluck_ui_snapshot <output folder>
juce_add_console_app(midpluck_ui_snapshot PRODUCT_NAME "midpluck_ui_snapshot")
target_sources(midpluck_ui_snapshot PRIVATE
  tools/ui_snapshot.cpp
  src/PluginProcessor.cpp
  ${MIDPLUCK_EDITOR_SOURCES})
target_compile_definitions(midpluck_ui_snapshot PRIVATE
  JucePlugin_Name="MidPluck"
  JucePlugin_VersionString="${PROJECT_VERSION}"
  JUCE_WEB_BROWSER=0
  JUCE_USE_CURL=0)
add_dependencies(midpluck_ui_snapshot jamrack_git_hash)
target_include_directories(midpluck_ui_snapshot PRIVATE "${JAMRACK_GEN_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(midpluck_ui_snapshot PRIVATE
  midpluck_dsp
  midpluck_ui_assets
  juce::juce_audio_utils
  PUBLIC
  juce::juce_recommended_config_flags
  juce::juce_recommended_warning_flags)

# ==============================================================================
# JamRack (0.2.0, stage A of the full JamRack; plugin/jamrack/README.md): the
# guitar -> MidPluck's engines -> the JamRack rack (1 to 8 modules: ANALOG, GM =
# FluidSynth + SoundFonts, SFZ; master reverb / delay) + MIDI out, like a
# keyboard. One source (jamrack/src, plus MidPluck's Params.h, Sounding.h and
# ui/ used unchanged), three products:
#   jamrack_fx          "JamRack FX", audio effect with MIDI out: VST3 (jamrack_fx_VST3)
#   jamrack_inst        "JamRack Inst", instrument with an audio input and MIDI in/out: VST3
#   jamrack_app         the app "JamRack.exe" (jamrack_app_Standalone, 0.3.0, stage B): the FX
#                       processor compiled with JAMRACK_WITH_LOOPER=1 (the looper with one
#                       instrument per track, the metronome, MIDI LEARN, the WAV recorder:
#                       jamrack/src/looper); the VST3s are compiled without it
#   jamrack_check       console tool: real-time check (allocations, cost), renders, states,
#                       memory and editor snapshots, no DAW (jamrack/tools/jamrack_check.cpp)
#   jamrack_app_check   the same tool on the app's processor (looper included): + the scripted
#                       looper session (jamrack_app_check looper ...)
#   jamrack_tests       the rack's tests (jamrack/tests): SFZ parser, routing, note repeat,
#                       GM renders, state round trip; one ctest per group
#   jamrack_looper_tests  the app's tests: metronome, MIDI learn, recorder, looper in the app
#   jamrack_looper_core_test  the LooperCore port against the web's test cases (JUCE-free)
# The working names live HERE only (the owner may rename them): the C++ reads
# them through JucePlugin_Name and JAMRACK_APP_NAME.
# FluidSynth (the General MIDI engine): jamrack/cmake/fluidsynth.cmake, target jamrack_fluidsynth
include(jamrack/cmake/fluidsynth.cmake)

set(JAMRACK_BRAND "JamRack")
set(JAMRACK_VERSION 0.4.0)
set(JAMRACK_APP_VERSION 0.7.1)
set(JAMRACK_FX_NAME "${JAMRACK_BRAND} FX")
set(JAMRACK_INST_NAME "${JAMRACK_BRAND} Inst")
set(JAMRACK_APP_NAME "${JAMRACK_BRAND}")
set(JAMRACK_FX_CODE Jrfx)
set(JAMRACK_INST_CODE Jrin)
# Separate from JAMRACK_COPY_AFTER_BUILD (MidPluck's) so that a session can rebuild
# MidPluck for a check without replacing the installed MidPluck build.
option(JAMRACK_APP_COPY_AFTER_BUILD "Copy the JamRack bundles into JAMRACK_VST3_DIR and the app into JAMRACK_APP_DIR" ${JAMRACK_COPY_AFTER_BUILD})
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE)
  # Linux (docs/linux-handoff.md) and macOS: the self-contained folder ~/JamRack-app; the default
  # SoundFont folder is written with "~" (juce::File expands it), so the build works for any user
  set(JAMRACK_APP_DIR "$ENV{HOME}/JamRack-app" CACHE PATH "Folder the JamRack standalone app is copied to after the build")
  set(JAMRACK_SOUNDFONT_DIR "~/JamRack-app/soundfonts" CACHE STRING "Default SoundFont folder of JamRack")
else()
  set(JAMRACK_APP_DIR "D:/JamRack-app" CACHE PATH "Folder the JamRack standalone app is copied to after the build")
  # Where the plugins and the app look for GeneralUser-GS.sf2 and MuseScore_General.sf2
  # by default (changeable in the window; the SoundFonts are never in git).
  set(JAMRACK_SOUNDFONT_DIR "${JAMRACK_APP_DIR}/soundfonts" CACHE PATH "Default SoundFont folder of JamRack")
endif()

# The web app's built-in SFZ banks (../sfz: 808 Kit, Analog Drums, Synth Basses, about
# 1.2 MB of OGG), embedded in the plugins and the app. BinaryData keeps only file names,
# so the files are staged with their path flattened ("808/samples/kick.ogg" ->
# "808__samples__kick.ogg"); sfz/SfzBank.cpp maps them back.
set(JAMRACK_SFZ_STAGE "${CMAKE_CURRENT_BINARY_DIR}/jamrack_sfz_stage")
file(GLOB_RECURSE JAMRACK_SFZ_FILES RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/../sfz" CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/../sfz/*.sfz" "${CMAKE_CURRENT_SOURCE_DIR}/../sfz/*.ogg" "${CMAKE_CURRENT_SOURCE_DIR}/../sfz/*.wav")
set(JAMRACK_SFZ_STAGED)
foreach(rel ${JAMRACK_SFZ_FILES})
  string(REPLACE "/" "__" flat "${rel}")
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/../sfz/${rel}" "${JAMRACK_SFZ_STAGE}/${flat}" COPYONLY)
  list(APPEND JAMRACK_SFZ_STAGED "${JAMRACK_SFZ_STAGE}/${flat}")
endforeach()
juce_add_binary_data(jamrack_sfz_banks
  HEADER_NAME "JamRackSfzBanks.h"
  NAMESPACE JamRackSfzBanks
  SOURCES ${JAMRACK_SFZ_STAGED})
set_target_properties(jamrack_sfz_banks PROPERTIES POSITION_INDEPENDENT_CODE ON)

set(JAMRACK_SOURCES
  jamrack/src/GuitarToMidi.cpp
  jamrack/src/GuitarProfiles.cpp
  jamrack/src/JamRackProcessor.cpp
  jamrack/src/JamRackEditor.cpp
  jamrack/src/synth/AnalogSynth.cpp
  jamrack/src/synth/Presets.cpp
  jamrack/src/sfz/SfzParser.cpp
  jamrack/src/sfz/SfzBank.cpp
  jamrack/src/sfz/SfzPlayer.cpp
  jamrack/src/gm/GmHost.cpp
  jamrack/src/gm/FluidLibrary.cpp
  jamrack/src/rack/ModuleChain.cpp
  jamrack/src/rack/Instrument.cpp
  jamrack/src/rack/MasterBus.cpp
  jamrack/src/rack/Rack.cpp
  jamrack/src/rack/SafetyLimiter.cpp
  jamrack/src/ui/RackWidgets.cpp
  jamrack/src/ui/PlayPanel.cpp
  jamrack/src/ui/CalibrationDialog.cpp
  jamrack/src/ui/Layout.cpp
  ${MIDPLUCK_EDITOR_SOURCES})
list(REMOVE_ITEM JAMRACK_SOURCES src/PluginEditor.cpp)
# The app only (JAMRACK_WITH_LOOPER=1): the looper, the metronome, MIDI LEARN, the recorder
# and their window.
set(JAMRACK_LOOPER_SOURCES
  jamrack/src/looper/LooperCore.cpp
  jamrack/src/looper/BarCore.cpp
  jamrack/src/looper/Metronome.cpp
  jamrack/src/looper/MidiLearn.cpp
  jamrack/src/looper/WavRecorder.cpp
  jamrack/src/looper/Chords.cpp
  jamrack/src/looper/Band.cpp
  jamrack/src/looper/NoteEdit.cpp
  jamrack/src/looper/Project.cpp
  jamrack/src/looper/Looper.cpp
  jamrack/src/ui/BandPanel.cpp
  jamrack/src/ui/GuitarStrip.cpp
  jamrack/src/ui/PianoRoll.cpp
  jamrack/src/ui/LooperPanel.cpp
  jamrack/src/ui/PcKeyboard.cpp
  jamrack/src/ui/AppContent.cpp
  jamrack/src/ui/ArrangeView.cpp)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # the computer keyboard by physical position on X11 / XWayland (XQueryKeymap, XKB captions)
  list(APPEND JAMRACK_LOOPER_SOURCES jamrack/src/ui/PcKeyboardX11.cpp)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(JAMRACK_X11_KEYS REQUIRED IMPORTED_TARGET x11 xkbcommon)
  # GCC's link-time optimisation on every core (JUCE's plain -flto runs the 100 LTO jobs one by one)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_libraries(juce_recommended_lto_flags INTERFACE $<$<CONFIG:Release>:-flto=auto>)
  endif()
endif()
if(APPLE)
  # the computer keyboard by physical position on macOS (CGEventSourceKeyState, UCKeyTranslate)
  list(APPEND JAMRACK_LOOPER_SOURCES jamrack/src/ui/PcKeyboardMac.cpp)
  set(JAMRACK_MAC_KEYS "-framework Carbon" "-framework ApplicationServices")
endif()

set(JAMRACK_FONT_LICENCES
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/unbounded/OFL.txt|OFL-Unbounded.txt"
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/barlowcondensed/OFL.txt|OFL-BarlowCondensed.txt"
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/splinesansmono/OFL.txt|OFL-SplineSansMono.txt")

# Sources, definitions and libraries shared by the JamRack targets.
function(jamrack_configure target)
  target_sources(${target} PRIVATE ${JAMRACK_SOURCES})
  target_compile_definitions(${target} PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_DISPLAY_SPLASH_SCREEN=0
    JAMRACK_APP_NAME="${JAMRACK_APP_NAME}"
    JAMRACK_SOUNDFONT_DIR="${JAMRACK_SOUNDFONT_DIR}")
  add_dependencies(${target} jamrack_git_hash)
  target_include_directories(${target} PRIVATE
    "${JAMRACK_GEN_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/jamrack/src")
  target_link_libraries(${target} PRIVATE
    midpluck_dsp
    midpluck_ui_assets
    jamrack_sfz_banks
    jamrack_fluidsynth
    juce::juce_audio_utils
    juce::juce_dsp
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags
    juce::juce_recommended_warning_flags)
endfunction()

# The font licences (SIL OFL 1.1, condition 2) into a VST3 bundle, before the copy step.
function(jamrack_bundle_licences format_target)
  get_target_property(bundle ${format_target} JUCE_PLUGIN_ARTEFACT_FILE)
  set(cmds COMMAND "${CMAKE_COMMAND}" -E make_directory "${bundle}/Contents/Resources")
  foreach(pair ${JAMRACK_FONT_LICENCES})
    string(REPLACE "|" ";" parts "${pair}")
    list(GET parts 0 src)
    list(GET parts 1 name)
    list(APPEND cmds COMMAND "${CMAKE_COMMAND}" -E copy "${src}" "${bundle}/Contents/Resources/${name}")
  endforeach()
  add_custom_command(TARGET ${format_target} POST_BUILD ${cmds} COMMENT "JamRack: font licences into the bundle" VERBATIM)
endfunction()

# Public releases (JAMRACK_FLUIDSYNTH_SHARED): FluidSynth goes into the bundle as a separate library
# (gm/FluidLibrary.h says where), before JUCE's helper loads the plugin to write moduleinfo.json.
if(JAMRACK_FLUIDSYNTH_SHARED)
  set(JAMRACK_AUTO_MANIFEST FALSE)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # its own soname: a host that already uses the system's libfluidsynth.so.3 keeps it to itself
    set_target_properties(libfluidsynth PROPERTIES OUTPUT_NAME "fluidsynth-jamrack")
  endif()
else()
  set(JAMRACK_AUTO_MANIFEST TRUE)
endif()
function(jamrack_bundle_fluidsynth target)
  if(NOT JAMRACK_FLUIDSYNTH_SHARED)
    return()
  endif()
  get_target_property(bundle ${target}_VST3 JUCE_PLUGIN_ARTEFACT_FILE)
  if(WIN32)
    set(folder "$<TARGET_FILE_DIR:${target}_VST3>")
    set(name "$<TARGET_FILE_NAME:libfluidsynth>")
    target_compile_definitions(${target} PRIVATE JAMRACK_FLUIDSYNTH_DELAYLOAD=1)
    target_link_libraries(${target} PRIVATE delayimp)
    target_link_options(${target}_VST3 PRIVATE "/DELAYLOAD:libfluidsynth-3.dll")
  elseif(APPLE)
    set(folder "${bundle}/Contents/Frameworks")
    set(name "$<TARGET_SONAME_FILE_NAME:libfluidsynth>")
    set_target_properties(${target}_VST3 PROPERTIES BUILD_WITH_INSTALL_RPATH TRUE INSTALL_RPATH "@loader_path/../Frameworks")
  else()
    set(folder "$<TARGET_FILE_DIR:${target}_VST3>")
    set(name "$<TARGET_SONAME_FILE_NAME:libfluidsynth>")
    set_target_properties(${target}_VST3 PROPERTIES BUILD_WITH_INSTALL_RPATH TRUE INSTALL_RPATH "$ORIGIN")
  endif()
  add_custom_command(TARGET ${target}_VST3 POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${folder}"
    COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:libfluidsynth>" "${folder}/${name}"
    COMMENT "JamRack: FluidSynth into the bundle" VERBATIM)
  juce_enable_vst3_manifest_step(${target})
endfunction()

# JamRack FX: an AUDIO EFFECT (Live accepts it on the guitar's audio track and takes
# its MIDI with "MIDI From", as for MidPluck). Until 0.2.0 this target also built the
# app (its Standalone format); since the app's 0.3.0 the app is jamrack_app below, so
# that the VST3 contains no looper code.
juce_add_plugin(jamrack_fx
  PRODUCT_NAME "${JAMRACK_FX_NAME}"
  COMPANY_NAME "OpenMindLab"
  PLUGIN_MANUFACTURER_CODE Omlb
  PLUGIN_CODE ${JAMRACK_FX_CODE}
  VERSION ${JAMRACK_VERSION}
  FORMATS VST3
  IS_SYNTH FALSE
  NEEDS_MIDI_INPUT FALSE
  NEEDS_MIDI_OUTPUT TRUE
  IS_MIDI_EFFECT FALSE
  EDITOR_WANTS_KEYBOARD_FOCUS FALSE
  MICROPHONE_PERMISSION_ENABLED TRUE
  VST3_CATEGORIES "Fx" "Generator"
  VST3_AUTO_MANIFEST ${JAMRACK_AUTO_MANIFEST}
  COPY_PLUGIN_AFTER_BUILD FALSE
  VST3_COPY_DIR "${JAMRACK_VST3_DIR}")
jamrack_configure(jamrack_fx)
jamrack_bundle_licences(jamrack_fx_VST3)
jamrack_bundle_fluidsynth(jamrack_fx)

# The app "JamRack.exe" (0.3.0): the FX processor (same codes) in a standalone wrapper,
# with the looper, the metronome, MIDI LEARN and the WAV recorder (JAMRACK_WITH_LOOPER=1).
# ASIO on (the SDK headers bundled with JUCE 8, nothing downloaded), WASAPI (shared /
# exclusive / low latency) and DirectSound stay on by default; our own app class
# (StandaloneApp.cpp: input not muted, channels one by one, MIDI output port).
juce_add_plugin(jamrack_app
  PRODUCT_NAME "${JAMRACK_APP_NAME}"
  COMPANY_NAME "OpenMindLab"
  PLUGIN_MANUFACTURER_CODE Omlb
  PLUGIN_CODE ${JAMRACK_FX_CODE}
  VERSION ${JAMRACK_APP_VERSION}
  BUNDLE_ID com.openmindlab.jamrack
  FORMATS Standalone
  ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/jamrack/resources/jamrack-icon.png"
  IS_SYNTH FALSE
  NEEDS_MIDI_INPUT FALSE
  NEEDS_MIDI_OUTPUT TRUE
  IS_MIDI_EFFECT FALSE
  EDITOR_WANTS_KEYBOARD_FOCUS FALSE
  MICROPHONE_PERMISSION_ENABLED TRUE)
jamrack_configure(jamrack_app)
target_sources(jamrack_app PRIVATE jamrack/src/StandaloneApp.cpp ${JAMRACK_LOOPER_SOURCES})
target_compile_definitions(jamrack_app PUBLIC JAMRACK_WITH_LOOPER=1 JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP=1)
# A program distributed with ASIO needs a licence agreement signed by Steinberg before it is
# published (JUCE's asio/LICENSE.txt): OFF for the public releases until the owner has one.
option(JAMRACK_ASIO "ASIO in the Windows app (own use; not for a public release)" OFF)
if(WIN32 AND JAMRACK_ASIO)
  target_compile_definitions(jamrack_app PUBLIC JUCE_ASIO=1)   # Linux: JUCE offers ALSA and JACK instead
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # Linux (jamrack/src/linux, jamrack/README-linux.md): JACK next to ALSA (JUCE loads libjack at
  # run time: PipeWire's on Ubuntu Studio), the virtual MIDI port, the real-time audio thread,
  # the computer keyboard through X11 / XKB
  target_compile_definitions(jamrack_app PUBLIC JUCE_JACK=1 JUCE_JACK_CLIENT_NAME="${JAMRACK_APP_NAME}")
  target_sources(jamrack_app PRIVATE jamrack/src/linux/LinuxAudio.cpp)
  target_link_libraries(jamrack_app PRIVATE PkgConfig::JAMRACK_X11_KEYS)
endif()
if(APPLE)
  # macOS (jamrack/README-mac.md): CoreAudio and CoreMIDI through JUCE, the virtual MIDI port
  # (StandaloneApp.cpp), the computer keyboard through Carbon's layout services
  target_link_libraries(jamrack_app PRIVATE ${JAMRACK_MAC_KEYS})
endif()
set_target_properties(jamrack_app_Standalone PROPERTIES OUTPUT_NAME "${JAMRACK_APP_NAME}")
if(JAMRACK_FLUIDSYNTH_SHARED)
  # the program finds the FluidSynth library shipped with it
  if(APPLE)
    set_target_properties(jamrack_app_Standalone PROPERTIES BUILD_WITH_INSTALL_RPATH TRUE INSTALL_RPATH "@executable_path/../Frameworks")
  elseif(UNIX)
    set_target_properties(jamrack_app_Standalone PROPERTIES BUILD_WITH_INSTALL_RPATH TRUE INSTALL_RPATH "$ORIGIN/lib")
  endif()
endif()

# JamRack Inst: an INSTRUMENT with a main audio input (REAPER feeds it the track's
# guitar) and a MIDI input (Live refuses a VST3 instrument without one, 8 October;
# incoming notes are played and forwarded).
juce_add_plugin(jamrack_inst
  PRODUCT_NAME "${JAMRACK_INST_NAME}"
  COMPANY_NAME "OpenMindLab"
  PLUGIN_MANUFACTURER_CODE Omlb
  PLUGIN_CODE ${JAMRACK_INST_CODE}
  VERSION ${JAMRACK_VERSION}
  FORMATS VST3
  IS_SYNTH TRUE
  NEEDS_MIDI_INPUT TRUE
  NEEDS_MIDI_OUTPUT TRUE
  IS_MIDI_EFFECT FALSE
  EDITOR_WANTS_KEYBOARD_FOCUS FALSE
  VST3_CATEGORIES "Instrument" "Synth"
  VST3_AUTO_MANIFEST ${JAMRACK_AUTO_MANIFEST}
  COPY_PLUGIN_AFTER_BUILD FALSE
  VST3_COPY_DIR "${JAMRACK_VST3_DIR}")
jamrack_configure(jamrack_inst)
jamrack_bundle_licences(jamrack_inst_VST3)
jamrack_bundle_fluidsynth(jamrack_inst)

if(JAMRACK_APP_COPY_AFTER_BUILD)
  # the app into JAMRACK_APP_DIR (a single self-contained exe: static runtime), with the
  # font licences next to it
  set(app_cmds
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${JAMRACK_APP_DIR}/licences")
  if(APPLE)
    # the whole bundle JamRack.app
    list(APPEND app_cmds COMMAND "${CMAKE_COMMAND}" -E copy_directory
         "$<TARGET_BUNDLE_DIR:jamrack_app_Standalone>" "${JAMRACK_APP_DIR}/${JAMRACK_APP_NAME}.app")
  else()
    list(APPEND app_cmds COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:jamrack_app_Standalone>" "${JAMRACK_APP_DIR}/")
  endif()
  foreach(pair ${JAMRACK_FONT_LICENCES})
    string(REPLACE "|" ";" parts "${pair}")
    list(GET parts 0 src)
    list(GET parts 1 name)
    list(APPEND app_cmds COMMAND "${CMAKE_COMMAND}" -E copy "${src}" "${JAMRACK_APP_DIR}/licences/${name}")
  endforeach()
  add_custom_command(TARGET jamrack_app_Standalone POST_BUILD ${app_cmds} COMMENT "JamRack: the app and its font licences into ${JAMRACK_APP_DIR}" VERBATIM)
  juce_enable_copy_plugin_step(jamrack_fx)
  juce_enable_copy_plugin_step(jamrack_inst)
endif()

# jamrack_check: the JamRack processor and editor compiled into a console tool
# (instrument flavour, so that it can be fed MIDI too), no DAW needed:
#   jamrack_check rt --wav take.wav [--mode mono|poly] [--block 128] [--rate 48000] [--rack SPEC] [--notes 16]
#       counts heap allocations inside processBlock (operator new, and FluidSynth's
#       malloc through its counting hook) and times every block (mean, p99, max)
#   jamrack_check render / state / memory / snapshot   (see the tool's header)
# jamrack_tests: the rack's tests, one ctest per group.
function(jamrack_console target product source)
  juce_add_console_app(${target} PRODUCT_NAME "${product}")
  target_sources(${target} PRIVATE ${source} ${JAMRACK_SOURCES})
  target_compile_definitions(${target} PRIVATE
    JucePlugin_Name="${JAMRACK_INST_NAME}"
    JucePlugin_VersionString="${JAMRACK_VERSION}"
    JucePlugin_IsSynth=1
    JucePlugin_WantsMidiInput=1
    JAMRACK_APP_NAME="${JAMRACK_APP_NAME}"
    JAMRACK_SOUNDFONT_DIR="${JAMRACK_SOUNDFONT_DIR}"
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0)
  add_dependencies(${target} jamrack_git_hash)
  target_include_directories(${target} PRIVATE
    "${JAMRACK_GEN_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/jamrack/src")
  target_link_libraries(${target} PRIVATE
    midpluck_dsp
    midpluck_ui_assets
    jamrack_sfz_banks
    jamrack_fluidsynth
    juce::juce_audio_utils
    juce::juce_dsp
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)
endfunction()

jamrack_console(jamrack_check "jamrack_check" jamrack/tools/jamrack_check.cpp)
jamrack_console(jamrack_tests "jamrack_tests" jamrack/tests/jamrack_tests.cpp)
foreach(group sfz routing repeat gm state even limiter layout calibrate)
  add_test(NAME jamrack_${group} COMMAND jamrack_tests ${group})
endforeach()

# The app's processor (FX flavour + the looper) in console tools: the scripted looper
# session and the app's tests.
function(jamrack_app_console target product source)
  juce_add_console_app(${target} PRODUCT_NAME "${product}")
  target_sources(${target} PRIVATE ${source} ${JAMRACK_SOURCES} ${JAMRACK_LOOPER_SOURCES})
  target_compile_definitions(${target} PRIVATE
    JucePlugin_Name="${JAMRACK_APP_NAME}"
    JucePlugin_VersionString="${JAMRACK_APP_VERSION}"
    JucePlugin_IsSynth=0
    JucePlugin_WantsMidiInput=1
    JAMRACK_WITH_LOOPER=1
    JAMRACK_APP_NAME="${JAMRACK_APP_NAME}"
    JAMRACK_SOUNDFONT_DIR="${JAMRACK_SOUNDFONT_DIR}"
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0)
  add_dependencies(${target} jamrack_git_hash)
  target_include_directories(${target} PRIVATE
    "${JAMRACK_GEN_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/jamrack/src")
  target_link_libraries(${target} PRIVATE
    midpluck_dsp
    midpluck_ui_assets
    jamrack_sfz_banks
    jamrack_fluidsynth
    juce::juce_audio_utils
    juce::juce_dsp
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)
endfunction()

jamrack_app_console(jamrack_app_check "jamrack_app_check" jamrack/tools/jamrack_check.cpp)
if(JAMRACK_FLUIDSYNTH_SHARED)
  # the counters themselves: a separate FluidSynth is built without them, so the tools then count
  # JamRack's own allocations only
  target_sources(jamrack_check PRIVATE jamrack/src/gm/fluid_alloc_hook.c)
  target_sources(jamrack_app_check PRIVATE jamrack/src/gm/fluid_alloc_hook.c)
endif()
jamrack_app_console(jamrack_looper_tests "jamrack_looper_tests" jamrack/tests/jamrack_looper_tests.cpp)
if(APPLE)
  foreach(t jamrack_app_check jamrack_looper_tests)
    target_link_libraries(${t} PRIVATE ${JAMRACK_MAC_KEYS})
  endforeach()
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  foreach(t jamrack_app_check jamrack_looper_tests)
    target_link_libraries(${t} PRIVATE PkgConfig::JAMRACK_X11_KEYS)
  endforeach()
  # the computer keyboard on an X server made for the test (Xvfb, US layout): the physical key
  # state of the 37 positions and of the modifiers through XTest, and PcKeyboard::update on it.
  # The layouts themselves (AZERTY, QWERTZ) cannot be tried there: this Xvfb (21.1) ignores every
  # keymap change (setxkbmap, xkbcomp); on a desktop, JAMRACK_TEST_LAYOUT=AZERTY|QWERTZ|QWERTY
  # jamrack_looper_tests pckeys checks the layout it reads (README-linux.md)
  target_sources(jamrack_looper_tests PRIVATE jamrack/tests/xtest_keys_linux.cpp jamrack/src/linux/LinuxAudio.cpp)
  # the virtual MIDI port: the processor's MIDI reaches "JamRack MIDI Out", read by another client
  add_test(NAME jamrack_looper_midiport COMMAND jamrack_looper_tests midiport)
  find_program(JAMRACK_XVFB_RUN xvfb-run)
  if(JAMRACK_XVFB_RUN)
    add_test(NAME jamrack_looper_pckeys_x11
      COMMAND "${JAMRACK_XVFB_RUN}" -a sh -c "JAMRACK_TEST_XTEST=1 JAMRACK_TEST_LAYOUT=QWERTY \"$<TARGET_FILE:jamrack_looper_tests>\" pckeys")
  endif()
  # jamrack_app_check live: the app's processor on the real sound card (JACK or ALSA)
  target_compile_definitions(jamrack_app_check PRIVATE JUCE_JACK=1 JUCE_JACK_CLIENT_NAME="JamRack check")
  target_sources(jamrack_app_check PRIVATE jamrack/src/linux/LinuxAudio.cpp)
endif()
foreach(group metronome midilearn recorder app pckeys limiter appui bars midi locate metmodes arrange recat band notes roll project)
  add_test(NAME jamrack_looper_${group} COMMAND jamrack_looper_tests ${group})
endforeach()

# The C++ looper core against the web's test cases (test/looper-core.test.mjs), JUCE-free.
add_executable(jamrack_looper_core_test jamrack/tests/looper_core_tests.cpp jamrack/src/looper/LooperCore.cpp)
target_include_directories(jamrack_looper_core_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/jamrack/src")
add_test(NAME jamrack_looper_core COMMAND jamrack_looper_core_test)

# Windows, separate FluidSynth: the DLL beside each console tool, else every test opens an error
# window on the screen and fails.
if(WIN32 AND JAMRACK_FLUIDSYNTH_SHARED)
  foreach(tool jamrack_tests jamrack_looper_tests jamrack_check jamrack_app_check)
    add_custom_command(TARGET ${tool} POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "$<TARGET_FILE:libfluidsynth>" "$<TARGET_FILE_DIR:${tool}>" VERBATIM)
  endforeach()
endif()
