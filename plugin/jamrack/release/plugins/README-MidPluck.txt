MidPluck 0.3.0 (test version, free of charge) - VST3(R), 64-bit

Turns a guitar into MIDI notes, with pitch bend, to play the synths of your music software.
MidPluck makes no sound of its own: the guitar's audio passes through unchanged.

INSTALL
  Close your music software, copy MidPluck.vst3 whole, then rescan the plugins.
  Windows  C:\Program Files\Common Files\VST3
  macOS    ~/Library/Audio/Plug-Ins/VST3   (Finder: Go > Go to Folder...)
           Intel and Apple Silicon. The plugin is not notarised by Apple. If macOS blocks it, open
           Terminal and paste:
             xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/MidPluck.vst3
  Linux    ~/.vst3   (glibc 2.35 or later: Ubuntu 22.04, Debian 12...)

ABLETON LIVE (two tracks)
  1. Audio track, guitar input, Monitor = In: put MidPluck on it.
  2. MIDI track with an instrument: "MIDI From" = the guitar track, then MidPluck in the menu
     below; Monitor = In. Set the instrument's pitch bend range to the same value as
     MidPluck's BEND RANGE (2 by default).
REAPER: one track is enough, MidPluck first, then the instrument.

MONO (one note at a time, with bend) is the surest. POLY (chords) is in beta.

FRANCAIS
  Fermez votre logiciel de musique, copiez MidPluck.vst3 en entier dans le dossier indique
  plus haut pour votre systeme, puis relancez l'analyse des plugins. Dans Live : MidPluck
  sur la piste audio de la guitare, et sur une piste MIDI, "MIDI From" = cette piste.
  Version de test, gratuite. Fichiers non signes.

Third-party components: THIRD-PARTY-NOTICES.txt. Licence: LICENSE.txt.
VST is a registered trademark of Steinberg Media Technologies GmbH.
