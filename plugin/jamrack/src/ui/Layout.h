// JamRack 0.3.1 (plugins) / 0.3.2 (app): the geometry of the windows, as pure functions
// (no component, no screen: unit-tested in jamrack_tests, group "layout").
//
// 1. arrange(): the rack and looper views are panels drawn at 960 logical pixels wide
//    (MidPluck's grid). They are scaled to the space the window gives them, in ONE column
//    (everything stacked) or TWO columns (first group | second group) side by side:
//      RACK    group A = GUITAR, PLAY, OUTPUT;            group B = the modules, + ANALOG / GM / SFZ
//      LOOPER  group A = PLAY, LOOPER, the six tracks;    group B = the track's instrument, FOOTSWITCHES
//    App 0.5.1 (1 November 2026): the panels fit the view, its width AND its height, so that
//    everything shows without scrolling (0.3.2 never went under 100 % to fit the height: on
//    a laptop the rack stayed at 100 % whatever the window's size, and scrolled). Never over
//    200 %, never under the readable minimum (minScaleFor: 90 % on a 100 % display, the same
//    physical pixels on a display Windows enlarges, 72 % at 125 %), under which the view
//    scrolls (sideways only when even the minimum is too wide). Between one and two
//    columns, the one that shows more of the panels without scrolling wins; when both show
//    everything, two columns unless their scale is clearly smaller (under 90 % of one's).
// 2. placeWindow(): where the app's window opens. Given the displays' user areas (the
//    taskbar excluded), the native frame (title bar and borders) and the bounds saved last
//    time, the window fits inside one display, title bar included: never larger than the
//    user area, never with its title bar off-screen; a saved position on a display that
//    is gone (monitor unplugged, resolution changed) comes back onto a visible display.
#pragma once

#include <juce_graphics/juce_graphics.h>

#include <optional>
#include <vector>

namespace jamrack::layout
{
    //==============================================================================
    struct ArrangeParams
    {
        int designWidth = 960;            // one panel's width at 100 %
        int gap = 12;                     // between two columns, at 100 %
        float minScale = 0.9f;            // readable text (minScaleFor): under it the view scrolls
        float maxScale = 2.0f;
        float twoColumnsRatio = 0.9f;     // both show everything: two columns unless their scale is under this x the single column's
    };

    struct Arrangement
    {
        int columns = 1;
        float scale = 1.0f;
        int designWidth = 960, designHeight = 0;   // the arranged panels at 100 %
        int width = 0, height = 0;                 // scaled: logical pixels
        float visible = 1.0f;                      // the share of the height shown without scrolling
    };

    /** The arrangement of the views in viewW x viewH logical pixels (the vertical scroll
     *  bar's width already taken off). heightA / heightB: the two groups at 100 %. */
    Arrangement arrange (int viewW, int viewH, int heightA, int heightB, const ArrangeParams& = {});

    /** One given column count (1 or 2), for the tests and the tools. */
    Arrangement arrangeColumns (int columns, int viewW, int viewH, int heightA, int heightB, const ArrangeParams& = {});

    /** The smallest scale of the panels on a display of this scale factor (1.25 = Windows at
     *  125 %): 90 % of the design on a 100 % display, the same physical pixels (90 % / factor)
     *  on an enlarged one, 60 % at the least. */
    float minScaleFor (float displayScale) noexcept;

    //==============================================================================
    struct Display
    {
        juce::Rectangle<int> userArea;    // logical pixels, the taskbar excluded
        bool isMain = false;
    };

    struct WindowRequest
    {
        std::vector<Display> displays;
        std::optional<juce::Rectangle<int>> saved;   // the client area saved last time (restored, not maximised)
        bool savedMaximised = false;
        juce::Point<int> preferred { 1280, 900 };    // the client size of a first launch
        juce::Point<int> minimum { 540, 480 };       // the resize limit (smaller screens get less)
        juce::BorderSize<int> frame;                 // the native title bar and borders around the client area
    };

    struct WindowPlacement
    {
        juce::Rectangle<int> bounds;     // the client area, logical pixels
        juce::Point<int> minimum;        // the resize limit for this display
        bool maximised = false;
        int display = -1;                // index in WindowRequest::displays
        bool moved = false;              // the saved position had to change
        bool resized = false;            // the saved size had to change
    };

    WindowPlacement placeWindow (const WindowRequest&);

    /** The largest whole-pixel rectangle inside r (a display's user bounds). */
    juce::Rectangle<int> innerPixels (juce::Rectangle<float> r);

    /** The frame of a native Windows title bar at 100 % when the window has none yet. */
    juce::BorderSize<int> typicalFrame();

    /** The scale of the window's bars (tabs, settings, PC KEYS) and of the keyboard's height:
     *  100 % up to 1700 pixels wide, then with the width (1920: 113 %, 2560: 150 %), 200 % at most. */
    float chromeScale (int windowWidth) noexcept;

    /** The first text that fits `width` in `font` (the last one if none does). */
    juce::String firstThatFits (const juce::Font& font, float width, const juce::StringArray& variants);
}
