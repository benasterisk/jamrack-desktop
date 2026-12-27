// jamrack_looper_tests pckeys (Linux): presses and releases keys on the X server through XTest,
// by PC scan code (X keycode = scan + 8), for the check of ui/PcKeyboardX11.cpp. Only ever used
// on an X server made for the test (xvfb-run, JAMRACK_TEST_XTEST=1): on a real desktop the keys
// would reach the window that has the focus. libXtst is opened at run time (no -dev package).
#if defined (__linux__)

#include <X11/Xlib.h>
#include <dlfcn.h>

namespace jamrack::tests
{
    /** Presses (down) or releases the key at this PC scan code; false without X server or XTest. */
    bool fakeKey (int scan, bool down)
    {
        using FakeKey = int (*) (Display*, unsigned int, int, unsigned long);
        static Display* display = XOpenDisplay (nullptr);
        static FakeKey fake = []
        {
            void* lib = dlopen ("libXtst.so.6", RTLD_LAZY | RTLD_LOCAL);
            return lib != nullptr ? reinterpret_cast<FakeKey> (dlsym (lib, "XTestFakeKeyEvent")) : nullptr;
        }();
        if (display == nullptr || fake == nullptr)
            return false;
        fake (display, (unsigned int) (scan + 8), down ? True : False, 0);
        XSync (display, False);
        return true;
    }
}

#endif
