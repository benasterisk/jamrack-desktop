# Run by FetchContent in FluidSynth's source folder (plugin/jamrack/cmake/fluidsynth.cmake).
# Idempotent.
#  1. drops FluidSynth's test/ and doc/ subfolders from the build (their unit tests would
#     join JamRack's ctest run; doc/ wants Doxygen);
#  2. fixes a FluidSynth 2.5.7 bug of its non-GLib build on compilers without variable-length
#     arrays (MSVC): FLUID_DECLARE_VLA expands to alloca(_len * sizeof(_type)) without
#     parentheses, so with _len = "buf_count * 2 + fx_buf_count * 2" the mixer's array of
#     buffer pointers is under-allocated on the stack (a stack overrun as soon as
#     synth.audio-groups > 2: JamRack uses 8). The fix adds the parentheses.
file(READ "CMakeLists.txt" text)
string(REPLACE "add_subdirectory ( test )\n" "# add_subdirectory ( test )  # JamRack: not built\n" text "${text}")
string(REPLACE "add_subdirectory ( doc )\n" "# add_subdirectory ( doc )  # JamRack: not built\n" text "${text}")
file(WRITE "CMakeLists.txt" "${text}")

file(READ "src/utils/fluidsynth_priv.h" priv)
string(REPLACE "(_type *)alloca(_len * sizeof(_type))" "(_type *)alloca((_len) * sizeof(_type))  /* JamRack: parentheses */"
       priv "${priv}")
file(WRITE "src/utils/fluidsynth_priv.h" "${priv}")
