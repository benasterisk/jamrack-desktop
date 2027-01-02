# FluidSynth for JamRack's General MIDI engine (plugin/jamrack/src/gm): the
# synthesis API only, built static from the official source release, without
# GLib (osal = cpp11, FluidSynth >= 2.5), without libinstpatch / libsndfile and
# without any audio or MIDI driver. Defines the target `jamrack_fluidsynth`
# (link it, it brings the include folders).
#
# Source: FluidSynth v2.5.7, github.com/FluidSynth/fluidsynth, the release tag's
# source archive (2 116 769 bytes, SHA-256 below). The archive is taken from
# JAMRACK_FLUIDSYNTH_ARCHIVE when that file exists (D:/jamrack-assets on the
# owner's machine: no download at all), from GitHub otherwise; the hash is
# checked either way, so every build compiles the same bytes.
#
# Build-level adjustments, and one source fix:
#   1. PATCH_COMMAND (patch_fluidsynth.cmake) drops FluidSynth's test/ and doc/
#      folders from its build (their unit tests would otherwise join our ctest
#      run, and doc/ looks for Doxygen), and FIXES a FluidSynth 2.5.7 bug of the
#      non-GLib build with MSVC: FLUID_DECLARE_VLA's alloca lacks parentheses
#      around its length, the mixer's pointer array is under-allocated on the
#      stack and the first fluid_synth_process with audio-groups > 2 overruns it
#      (found here: 4 or 8 groups crash, 1 or 2 work by luck);
#   2. GCEM_INCLUDE_DIR points to jamrack/third_party/gcem-shim: the release
#      archive lacks the gcem git submodule and FluidSynth's FindGCEM.cmake would
#      DOWNLOAD it; our header supplies the five constexpr functions it uses;
#   3. its C files are compiled with a forced include (fluid_alloc_hook.h) that
#      routes malloc / realloc / calloc / strdup through counting wrappers
#      (src/gm/fluid_alloc_hook.c): jamrack_check counts the heap allocations
#      FluidSynth makes on the audio thread (it must make none).

set(JAMRACK_FLUIDSYNTH_VERSION 2.5.7)
set(JAMRACK_FLUIDSYNTH_SHA256 ce27840221ab00dd59bf27e85ecbba480c6c2a7c9fbec4243658f68f59c07f4a)
set(JAMRACK_FLUIDSYNTH_ARCHIVE "D:/jamrack-assets/fluidsynth/fluidsynth-2.5.7.tar.gz"
    CACHE FILEPATH "Local copy of the FluidSynth source archive (used when it exists, else GitHub)")

# Public releases (jamrack/release): FluidSynth is LGPL 2.1, so it ships as a separate library the
# user can replace, without our allocation counters (they only serve jamrack_check).
option(JAMRACK_FLUIDSYNTH_SHARED "FluidSynth as a separate shared library (public releases)" OFF)

function(jamrack_add_fluidsynth)
  # one URL only: ExternalProject strips "file://" from every entry of a list
  if(EXISTS "${JAMRACK_FLUIDSYNTH_ARCHIVE}")
    set(url "${JAMRACK_FLUIDSYNTH_ARCHIVE}")
  else()
    set(url "https://github.com/FluidSynth/fluidsynth/archive/refs/tags/v${JAMRACK_FLUIDSYNTH_VERSION}.tar.gz")
  endif()

  # FluidSynth's options (cache entries, so that its own option() calls keep them)
  foreach(opt alsa aufile dbus ipv6 jack ladspa libinstpatch libsndfile midishare network oss
              dsound wasapi waveout winmidi sdl3 pulseaudio pipewire readline openmp native-dls
              systemd coreaudio coremidi framework portaudio opensles oboe coverage profiling ubsan
              fpe-check trap-on-fpe floats)
    set(enable-${opt} OFF CACHE BOOL "FluidSynth option (set by JamRack)" FORCE)
  endforeach()
  set(enable-threads ON CACHE BOOL "FluidSynth option (set by JamRack)" FORCE)
  set(enable-unicode ON CACHE BOOL "FluidSynth option (set by JamRack)" FORCE)
  set(osal "cpp11" CACHE STRING "FluidSynth OS abstraction (set by JamRack: no GLib)" FORCE)
  set(GCEM_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/jamrack/third_party/gcem-shim" CACHE PATH
      "gcem replacement for FluidSynth's table generators (JamRack)" FORCE)
  set(BUILD_SHARED_LIBS ${JAMRACK_FLUIDSYNTH_SHARED})
  # FluidSynth asks for CMake 3.13: let it follow our static MSVC runtime (CMP0091)
  set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)

  include(FetchContent)
  FetchContent_Declare(fluidsynth
    URL "${url}"
    URL_HASH SHA256=${JAMRACK_FLUIDSYNTH_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    PATCH_COMMAND "${CMAKE_COMMAND}" -DJAMRACK_PATCH_LEVEL=2 -P "${CMAKE_CURRENT_SOURCE_DIR}/jamrack/cmake/patch_fluidsynth.cmake"
    EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(fluidsynth)

  if(NOT JAMRACK_FLUIDSYNTH_SHARED)
  set(hook_h "${CMAKE_CURRENT_SOURCE_DIR}/jamrack/src/gm/fluid_alloc_hook.h")
  target_sources(libfluidsynth-OBJ PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/jamrack/src/gm/fluid_alloc_hook.c")
  # the forced include on the C files only (per source: the Visual Studio generators do not
  # apply $<COMPILE_LANGUAGE:C> to target-wide options of a mixed C / C++ target)
  get_target_property(fluid_sources libfluidsynth-OBJ SOURCES)
  set(fluid_c_sources)
  foreach(src ${fluid_sources})
    if(src MATCHES "[.]c$")
      if(NOT IS_ABSOLUTE "${src}")
        set(src "${fluidsynth_SOURCE_DIR}/src/${src}")
      endif()
      list(APPEND fluid_c_sources "${src}")
    endif()
  endforeach()
  list(LENGTH fluid_c_sources n_c)
  message(STATUS "JamRack: allocation hook forced into ${n_c} FluidSynth C files")
  if(MSVC)
    set_source_files_properties(${fluid_c_sources} TARGET_DIRECTORY libfluidsynth-OBJ
      PROPERTIES COMPILE_OPTIONS "/FI${hook_h}")
    target_compile_options(libfluidsynth-OBJ PRIVATE /wd4244 /wd4267 /wd4996 /wd4005)
  else()
    set_source_files_properties(${fluid_c_sources} TARGET_DIRECTORY libfluidsynth-OBJ
      PROPERTIES COMPILE_OPTIONS "-include;${hook_h}")
  endif()
  endif()

  if(JAMRACK_FLUIDSYNTH_SHARED AND NOT MSVC)
    # __FILE__ in its asserts: no folder of the build machine in a published library
    target_compile_options(libfluidsynth-OBJ PRIVATE "-ffile-prefix-map=${fluidsynth_SOURCE_DIR}=fluidsynth")
  endif()

  add_library(jamrack_fluidsynth INTERFACE)
  target_link_libraries(jamrack_fluidsynth INTERFACE libfluidsynth)
  target_include_directories(jamrack_fluidsynth INTERFACE
    "${fluidsynth_SOURCE_DIR}/include" "${fluidsynth_BINARY_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/jamrack/src/gm")
endfunction()

jamrack_add_fluidsynth()
