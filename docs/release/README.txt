HPSAMPLER 0.2.0 - sampler / chopper with stems, VST3 instrument, Windows x64 (HamloProd)

The full guide with pictures: GUIDE.html in this folder (RU / EN).

What it does
  4 sources (SRC 1-4): drop an audio file on a SRC button. Tempo and key are found on their own;
  TAP or SRC BPM corrects the tempo, SRC KEY the key. The first tonal source is the project anchor.
  Chopping: FIND SPOTS (Hybrid / Attack / Tonal / Phrase), BEAT SLICER, EQUAL REGIONS, THRESHOLD CHOP,
  GRID CHOP. Candidates change nothing until -> PADS or ACCEPT. Enter = selection to the next free pad.
  128 pads: 4 banks (A-D) x 32. Gate / One shot / Toggle, Retrigger / Layer, 8 cut groups, loop, reverse,
  speed, pitch, envelope, gain, pan, filters (PAD EDIT). Right-click a bank to edit all its pads at once.
  SYNC: STRETCH (tempo and key independent, default), REPITCH (speed = pitch), OFF (as recorded).
  STEMS: DRUMS / BASS / VOX / INST rebalance of a source (HTDemucs v4, runs in its own process on the CPU,
  about 0.6 s per second of audio on 8 cores). The split never starts by itself.
  MAIN: a pattern of pad notes (1-16 bars), FL-style tools (P B N D T C E Z Y), REC, CAPTURE, REC Q.

MIDI
  Bank = MIDI channel: bank A = channel 1 ... bank D = channel 4 (5-16 wrap around).
  Pad 01 = note 60 (C3 in Ableton / Cubase, C4 in Reaper, C5 in FL Studio) ... pad 32 = note 91.

Into the DAW
  The WAV / MIDI handles on every pad: drag the chop as WAV (as it sounds) or as MIDI (the notes of the
  audible stems). Alt + drag of a pad = MIDI. MAIN: DRAG WAV / DRAG MIDI. Files stay in
  Documents\HamloProd\HPSAMPLER\Drag (the DAW project refers to them).

HPDG: CONNECT HPDG links HPSAMPLER and HPDG (tempo, key, events, bass line one way; the drum guide back).

Files: stems are cached in Documents\HamloProd\HPSAMPLER\Stems. Projects keep the paths of the source
files, not the audio: do not move the source files.

Uninstall: Settings -> Apps -> HPSAMPLER, or Start menu -> HamloProd -> Uninstall HPSAMPLER.

https://hamloprod.org
