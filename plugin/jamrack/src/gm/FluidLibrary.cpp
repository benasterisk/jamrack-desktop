#include "FluidLibrary.h"

#if JAMRACK_FLUIDSYNTH_DELAYLOAD && defined (_WIN32)

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <delayimp.h>

#include <cstring>
#include <string>

namespace
{
    constexpr const wchar_t* libraryName = L"libfluidsynth-3.dll";
    constexpr const char* libraryNameA = "libfluidsynth-3.dll";

    /** The library next to THIS binary (the plugin), whatever program hosts it. Never another
     *  libfluidsynth-3.dll the host or another plugin may have loaded. */
    HMODULE loadBesidePlugin() noexcept
    {
        static const HMODULE library = []() -> HMODULE
        {
            HMODULE self = nullptr;
            if (! GetModuleHandleExW (GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                      reinterpret_cast<LPCWSTR> (&loadBesidePlugin), &self))
                return nullptr;
            std::wstring path (32768, L'\0');
            const DWORD n = GetModuleFileNameW (self, path.data(), (DWORD) path.size());
            if (n == 0 || n >= path.size())
                return nullptr;
            path.resize (n);
            const auto slash = path.find_last_of (L"\\/");
            if (slash == std::wstring::npos)
                return nullptr;
            path.replace (slash + 1, std::wstring::npos, libraryName);
            return LoadLibraryExW (path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        }();
        return library;
    }

    FARPROC WINAPI delayHook (unsigned event, PDelayLoadInfo info)
    {
        if (event == dliNotePreLoadLibrary && info != nullptr && _stricmp (info->szDll, libraryNameA) == 0)
            return reinterpret_cast<FARPROC> (loadBesidePlugin());
        return nullptr;
    }
}

extern "C" const PfnDliHook __pfnDliNotifyHook2 = delayHook;

namespace jamrack::gm
{
    bool fluidLibraryAvailable() noexcept { return loadBesidePlugin() != nullptr; }
}

#else

namespace jamrack::gm
{
    bool fluidLibraryAvailable() noexcept { return true; }   // linked: the binary would not run without it
}

#endif
