# Tempo bench: HPSAMPLER classical vs Beat This! (2026-12-01)

**Question.** Does Beat This! (CPJKU, ISMIR 2024, code and weights MIT) find a source's tempo and beat 1 better
than HPSAMPLER's classical analysis (HPDG's DrumBreakTranscriber, the same code as HPDG)? Take it only if the
numbers say so.

## Method

* Corpus: HPDG's `docs/audit/reference/tempo_corpus.tsv`, the files present on this PC: 1407 = 327 drum loops,
  84 classic breaks, 380 tonal loops (tempo in the file name) and 616 songs (tempo from the ID3 TBPM tag, written by
  DJ / tagger software and not checked by ear).
* Classical: `HPSAMPLER_TempoDump` runs HPSAMPLER's own `SourceAnalyzer::decode + analyse` (the plug-in's load path)
  with the file name and acid chunk hidden: only the audio decides.
* Beat This!: the official Python package, `final0` (78 MB) and `small0` (8 MB), no DBN, the same first 64 s.
  Tempo = a least-squares line through the beats (the median beat interval alone is 2-4 % off: 50 fps frames).
* ok = within 2 % of the truth. Beat 1 (trimmed loops, beat 1 = file start; files with the right tempo):
  ok = within 30 ms of a bar start.
* ONNX: both networks export (spectrogram chunk in, beat / downbeat logits out); max |diff| vs PyTorch ~3e-6,
  every frame's beat decision identical.

## Results (tempo ok, %)

| set | n | classical | Beat This! final0 | small0 |
|---|---|---|---|---|
| drum loops | 327 | **96.3** | 85.3 | 77.7 |
| breaks | 84 | **96.4** | 81.0 | 75.0 |
| tonal loops | 380 | **59.2** | 30.5 | 23.4 |
| songs | 616 | 57.1 | 57.0 | **58.8** |
| all | 1407 | **69.2** | 57.9 | 54.6 |
| beat 1 ok (trimmed loops) | | **95.7** (540) | 82.8 (395) | 71.4 (339) |

Combinations (final0):

| set | classical | classical, Beat This! when unsure (conf < 0.35) | classical tempo, octave from Beat This! |
|---|---|---|---|
| drum loops | 96.3 | 96.3 | 90.2 |
| tonal loops | 59.2 | 59.5 | 55.3 |
| songs | 57.1 | **62.7** | 59.3 |

## Verdict

* As a replacement: **no**. It is worse on every loop set, and beat 1 is worse too (82.8 vs 95.7 %). It was trained
  on whole songs; a 2-bar loop is not what it knows, and its 20 ms frames limit beat 1.
* As a fallback when the classical tempo is unsure: +5.6 points on songs only (on unverified tags), nothing on loops,
  for a 41-83 MB model and a few CPU seconds per song. Not taken for now.
* The classical errors on songs are mostly an octave (x2: 16 %); up to the octave the classical tempo is right on
  77.9 % of songs. That, not a new network, is the next thing to improve, and the /2 / x2 buttons already fix it by hand.

Scripts (scratch, not in git): `list_corpus.py`, `bt_bench.py`, `refit.py`, `report.py`, `export_bt.py`.
