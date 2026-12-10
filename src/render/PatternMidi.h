#pragma once

#include "stems/Stems.h"

namespace hps
{
// Musical notes in the arranged MAIN, projected from the existing stem transcription.
// One track per audible stem; no inference, pad-trigger pitches or audio rendering.
bool patternMelodyToMidi(const Project& project, StemMidi& out, juce::String& error);
}
