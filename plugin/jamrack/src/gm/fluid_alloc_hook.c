/* JamRack: the counting allocation wrappers FluidSynth's C files call (see
   fluid_alloc_hook.h, force-included into them). Counting is per thread: only a
   thread that called jamrack_fluid_watch_this_thread (1) is counted (jamrack_check
   watches its processBlock thread), so the builder thread loading a SoundFont at
   the same time is not mistaken for the audio thread. */
#define JAMRACK_FLUID_ALLOC_HOOK_IMPL 1
#include "fluid_alloc_hook.h"
#undef malloc
#undef realloc
#undef calloc
#undef strdup

#if defined(_MSC_VER)
 #include <intrin.h>
 static __declspec(thread) int watching = 0;
 static volatile long counted = 0;
 #define JAMRACK_COUNT() _InterlockedIncrement (&counted)
#else
 static __thread int watching = 0;
 static volatile long counted = 0;
 #define JAMRACK_COUNT() __atomic_fetch_add (&counted, 1, __ATOMIC_RELAXED)
#endif

void jamrack_fluid_watch_this_thread (int on) { watching = on; }
long jamrack_fluid_alloc_count (void) { return counted; }

void* jamrack_fluid_malloc (size_t n)
{
    if (watching) JAMRACK_COUNT();
    return malloc (n);
}

void* jamrack_fluid_realloc (void* p, size_t n)
{
    if (watching) JAMRACK_COUNT();
    return realloc (p, n);
}

void* jamrack_fluid_calloc (size_t n, size_t size)
{
    if (watching) JAMRACK_COUNT();
    return calloc (n, size);
}

char* jamrack_fluid_strdup (const char* s)
{
    size_t len;
    char* d;
    if (watching) JAMRACK_COUNT();
    if (s == NULL) return NULL;
    len = strlen (s) + 1;
    d = (char*) malloc (len);
    if (d != NULL) memcpy (d, s, len);
    return d;
}
