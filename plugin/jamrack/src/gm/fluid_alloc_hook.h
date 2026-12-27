/* JamRack: forced include of FluidSynth's C files (plugin/jamrack/cmake/fluidsynth.cmake).
   Routes FluidSynth's heap allocations through counting wrappers (fluid_alloc_hook.c)
   so that jamrack_check can prove the audio thread allocates nothing. The standard
   headers come first, then the function-like macros: declarations stay intact,
   only calls are redirected. */
#ifndef JAMRACK_FLUID_ALLOC_HOOK_H
#define JAMRACK_FLUID_ALLOC_HOOK_H

#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

void* jamrack_fluid_malloc (size_t n);
void* jamrack_fluid_realloc (void* p, size_t n);
void* jamrack_fluid_calloc (size_t n, size_t size);
char* jamrack_fluid_strdup (const char* s);

/** Count the allocations made from now on by the CALLING thread (1) or stop (0). */
void jamrack_fluid_watch_this_thread (int on);
/** Allocations counted so far (all watched threads). */
long jamrack_fluid_alloc_count (void);

#ifdef __cplusplus
}
#endif

#ifndef JAMRACK_FLUID_ALLOC_HOOK_IMPL
 #define malloc(n) jamrack_fluid_malloc (n)
 #define realloc(p, n) jamrack_fluid_realloc (p, n)
 #define calloc(n, s) jamrack_fluid_calloc (n, s)
 #define strdup(s) jamrack_fluid_strdup (s)
#endif

#endif
