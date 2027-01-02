JamRack plugins 0.4.0 (test version, free of charge) - VST3(R), 64-bit

JamRack FX    audio effect. Put it on your guitar's audio track: it hears the guitar, plays
              the JamRack rack by itself and also sends the notes as MIDI to other tracks.
JamRack Inst  instrument. Play the same rack from MIDI (keyboard, pads, clips). In hosts that
              feed audio to an instrument (REAPER), the guitar works here too.
The looper, the BAND section and the projects are in the desktop application only.

INSTALL
  Close your music software, copy the two .vst3 folders whole, then rescan the plugins.
  Windows  C:\Program Files\Common Files\VST3
  macOS    ~/Library/Audio/Plug-Ins/VST3   (Finder: Go > Go to Folder...)
           Intel and Apple Silicon. The plugins are not notarised by Apple. If macOS blocks them, open
           Terminal and paste:
             xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/JamRack*.vst3
  Linux    ~/.vst3   (glibc 2.35 or later: Ubuntu 22.04, Debian 12...)

ABLETON LIVE
  Audio track with the guitar: JamRack FX. MIDI track with any instrument: "MIDI From" = the
  guitar track, then JamRack FX in the menu below; Monitor = In.
  Live lets an audio effect play its own sound: JamRack FX needs no second track for that.

SOUNDS
  128 instruments (GeneralUser GS) are inside each plugin. For a richer second bank, put
  MuseScore_General.sf2 (release page of the application) in a folder and choose it with
  the "Folder..." button at the bottom of the window.

First steps: MODE on MONO (one note at a time) is the surest; POLY (chords) is in beta.
A safety limiter is on by default. Start with your speakers low.

FRANCAIS
  Fermez votre logiciel de musique, copiez les deux dossiers .vst3 en entier dans le dossier
  indique plus haut pour votre systeme, puis relancez l'analyse des plugins. JamRack FX : un
  effet a poser sur la piste audio de la guitare. JamRack Inst : un instrument a jouer en MIDI.
  Version de test, gratuite. Fichiers non signes.

Third-party components: THIRD-PARTY-NOTICES.txt. Licence: LICENSE.txt.
VST is a registered trademark of Steinberg Media Technologies GmbH.
