#include "Layout.h"

#include <algorithm>
#include <cmath>

namespace jamrack::layout
{
    Arrangement arrangeColumns (int columns, int viewW, int viewH, int heightA, int heightB, const ArrangeParams& p)
    {
        Arrangement r;
        r.columns = columns >= 2 && heightB > 0 ? 2 : 1;
        r.designWidth = r.columns * p.designWidth + (r.columns - 1) * p.gap;
        r.designHeight = r.columns == 1 ? std::max (0, heightA) + std::max (0, heightB) : std::max (heightA, heightB);
        const float sW = (float) std::max (1, viewW) / (float) r.designWidth;
        const float sH = (float) std::max (1, viewH) / (float) std::max (1, r.designHeight);
        // as large as the view allows, its width and its height (everything in view); never
        // under the readable minimum (the view scrolls instead)
        r.scale = juce::jlimit (p.minScale, p.maxScale, std::min (sW, sH));
        r.scale = std::floor (r.scale * 1000.0f) / 1000.0f;
        r.width = (int) std::ceil ((float) r.designWidth * r.scale);
        r.height = (int) std::ceil ((float) r.designHeight * r.scale);
        r.visible = std::min (1.0f, (float) std::max (0, viewH) / (float) std::max (1, r.height));
        return r;
    }

    Arrangement arrange (int viewW, int viewH, int heightA, int heightB, const ArrangeParams& p)
    {
        const auto one = arrangeColumns (1, viewW, viewH, heightA, heightB, p);
        if (heightB <= 0)
            return one;
        const auto two = arrangeColumns (2, viewW, viewH, heightA, heightB, p);
        if ((float) viewW < (float) two.designWidth * p.minScale)
            return one;                                  // two columns would scroll sideways
        if (two.visible > one.visible + 0.001f)
            return two;
        if (one.visible > two.visible + 0.001f)
            return one;
        return two.scale >= p.twoColumnsRatio * one.scale ? two : one;
    }

    //==============================================================================
    namespace
    {
        long long area (juce::Rectangle<int> r) noexcept
        {
            return r.isEmpty() ? 0 : (long long) r.getWidth() * (long long) r.getHeight();
        }
    }

    juce::Rectangle<int> innerPixels (juce::Rectangle<float> r)
    {
        const int x0 = (int) std::ceil (r.getX() - 0.001f), y0 = (int) std::ceil (r.getY() - 0.001f);
        const int x1 = (int) std::floor (r.getRight() + 0.001f), y1 = (int) std::floor (r.getBottom() + 0.001f);
        return { x0, y0, std::max (0, x1 - x0), std::max (0, y1 - y0) };
    }

    juce::BorderSize<int> typicalFrame()
    {
        // Windows 10 / 11 at 100 %: a 31-pixel title bar (with its top border) and the
        // invisible 8-pixel resize borders
        return { 31, 8, 8, 8 };
    }

    WindowPlacement placeWindow (const WindowRequest& rq)
    {
        WindowPlacement wp;
        wp.maximised = rq.savedMaximised;
        wp.minimum = rq.minimum;
        if (rq.displays.empty())
        {
            const auto size = rq.saved.has_value() && ! rq.saved->isEmpty() ? rq.saved->getBottomRight() - rq.saved->getPosition()
                                                                           : rq.preferred;
            wp.bounds = { rq.frame.getLeft(), rq.frame.getTop(), std::max (rq.minimum.x, size.x), std::max (rq.minimum.y, size.y) };
            return wp;
        }

        int mainIndex = 0;
        for (int i = 0; i < (int) rq.displays.size(); ++i)
            if (rq.displays[(size_t) i].isMain)
            {
                mainIndex = i;
                break;
            }

        const auto& f = rq.frame;
        const bool haveSaved = rq.saved.has_value() && rq.saved->getWidth() > 0 && rq.saved->getHeight() > 0;
        int d = mainIndex;
        bool keepPosition = false;
        if (haveSaved)
        {
            // the display that shows most of the title bar, else most of the window
            const auto outer = f.addedTo (*rq.saved);
            const auto titleBar = outer.withHeight (std::max (f.getTop(), 8));
            for (const auto& part : { titleBar, outer })
            {
                long long best = 0;
                for (int i = 0; i < (int) rq.displays.size(); ++i)
                {
                    const long long a = area (rq.displays[(size_t) i].userArea.getIntersection (part));
                    if (a > best)
                    {
                        best = a;
                        d = i;
                    }
                }
                if (best > 0)
                {
                    keepPosition = true;
                    break;
                }
            }
            if (! keepPosition)
                d = mainIndex;        // on no display at all: centred on the main one
        }

        const auto ua = rq.displays[(size_t) d].userArea;
        const int availW = std::max (1, ua.getWidth() - f.getLeftAndRight());
        const int availH = std::max (1, ua.getHeight() - f.getTopAndBottom());
        wp.minimum = { std::min (rq.minimum.x, availW), std::min (rq.minimum.y, availH) };
        const int wantW = haveSaved ? rq.saved->getWidth() : rq.preferred.x;
        const int wantH = haveSaved ? rq.saved->getHeight() : rq.preferred.y;
        const int w = juce::jlimit (wp.minimum.x, availW, wantW);
        const int h = juce::jlimit (wp.minimum.y, availH, wantH);
        int x = keepPosition ? rq.saved->getX() : ua.getX() + f.getLeft() + (availW - w) / 2;
        int y = keepPosition ? rq.saved->getY() : ua.getY() + f.getTop() + (availH - h) / 2;
        // the whole window, frame included, inside the user area
        x = juce::jlimit (ua.getX() + f.getLeft(), ua.getRight() - f.getRight() - w, x);
        y = juce::jlimit (ua.getY() + f.getTop(), ua.getBottom() - f.getBottom() - h, y);
        wp.bounds = { x, y, w, h };
        wp.display = d;
        if (haveSaved)
        {
            wp.moved = wp.bounds.getPosition() != rq.saved->getPosition();
            wp.resized = w != rq.saved->getWidth() || h != rq.saved->getHeight();
        }
        return wp;
    }

    float minScaleFor (float displayScale) noexcept
    {
        const float ds = std::isfinite (displayScale) && displayScale > 0.0f ? displayScale : 1.0f;
        return std::floor (juce::jlimit (0.6f, 0.9f, 0.9f / ds) * 1000.0f + 0.5f) / 1000.0f;
    }

    float chromeScale (int windowWidth) noexcept
    {
        return std::floor (juce::jlimit (1.0f, 2.0f, (float) windowWidth / 1700.0f) * 100.0f) / 100.0f;
    }

    juce::String firstThatFits (const juce::Font& font, float width, const juce::StringArray& variants)
    {
        for (const auto& v : variants)
            if (juce::GlyphArrangement::getStringWidth (font, v) <= width)
                return v;
        return variants.isEmpty() ? juce::String() : variants[variants.size() - 1];
    }
}
