// JamRack: the saved guitar profiles of the POLY bank (the calibration assistant), the
// counterpart of js/audio/guitar/poly/profiles.js. A profile is what makeProfile()
// (dsp/poly/calibrate.h) returns plus a name and a date; it lives as one JSON file per
// profile in the folder the plugins and the app share on this computer:
//   %APPDATA%\OpenMindLab\guitar-profiles\<id>.json   (~/.config/OpenMindLab/... on Linux)
// in the web page's export format ("jamrack-guitar-profile", version 1), so a profile
// exported from the page imports here and the other way round. Numbers are written with
// 17 significant digits (exact round trip). Message thread only.
#pragma once

#include "midpluck/poly/calibrate.h"

#include <juce_core/juce_core.h>
#include <juce_data_structures/juce_data_structures.h>

namespace jamrack
{
    struct GuitarProfile
    {
        juce::String id, name;
        juce::int64 created = 0;                  // ms since 1970 (Date.now())
        midpluck::poly::CalibratedProfile data;

        int measuredCount() const noexcept
        {
            int n = 0;
            for (bool m : data.measured) n += m ? 1 : 0;
            return n;
        }
    };

    class GuitarProfileStore
    {
    public:
        static constexpr const char* format = "jamrack-guitar-profile";

        /** The profiles folder (created on the first save). */
        static juce::File folder();
        /** Tests: another folder for the process (an empty File puts the real one back). */
        static void setFolderForTests (const juce::File& f);

        /** Every readable profile, newest first. */
        static juce::Array<GuitarProfile> list();

        static bool load (const juce::String& id, GuitarProfile& out);

        /** Writes the file; a profile without an id gets one. False (and `error`) when the
         *  profile is invalid (validProfile) or the file cannot be written. */
        static bool save (GuitarProfile& p, juce::String& error);

        static bool remove (const juce::String& id);

        /** The web's export text. */
        static juce::String toJson (const GuitarProfile& p);

        /** Parses an export (ours or the page's); false unless it is a valid profile. The id is
         *  the file's own if it has one, `created` the file's date or now. */
        static bool fromJson (const juce::String& text, GuitarProfile& out);

        /** "p" + base-36 time + 4 random letters (profiles.js). */
        static juce::String newId();
    };
}
