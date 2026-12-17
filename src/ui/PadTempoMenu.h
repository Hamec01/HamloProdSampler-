#pragma once

#include "app/PluginProcessor.h"

namespace hps
{
// "SRC tempo from this pad": the pad (as the wave shows it, edges on its attacks) is 1 beat / 1 bar ... -> SRC BPM,
// and "beat 1 here". Used by the pad's right-click menu and by TEMPO FROM PAD on the wave. Ids: firstId .. firstId + 20.
namespace padtempo
{
inline void addItems(juce::PopupMenu& m, const HPSamplerProcessor& proc, int pad, int firstId)
{
    const auto choices = proc.padTempoChoices(pad);
    const auto& st = proc.project.state();
    const auto& src = st.sources[(size_t) st.pads[(size_t) pad].src];
    const auto d = proc.project.sourceDataForSlot(st.pads[(size_t) pad].src);
    const double now = d != nullptr ? effectiveSourceBpm(src, d.get()) : 0.0;
    m.addSectionHeader("This pad is ...  ->  tempo of SRC " + juce::String(st.pads[(size_t) pad].src + 1)
                       + (now > 20.0 ? " (now " + juce::String(now, 2) + ")" : juce::String(" (now unknown)")));
    for (const auto& c : choices)
        for (int i = 0; i < (int) std::size(kFitBeats); ++i)
            if (std::abs(kFitBeats[i] - c.beats) < 1.0e-9)
                m.addItem(firstId + i, beatsLabel(c.beats) + "   ->   " + juce::String(c.bpm, 2) + " BPM", true, std::abs(now - c.bpm) < 0.01);
    if (choices.empty()) m.addItem(firstId + 19, "(no musical tempo fits this length)", false);
    m.addItem(firstId + 20, "Beat 1 here, on its attack (tempo stays)");
}

// true when the id was one of these items
inline bool apply(HPSamplerProcessor& proc, int pad, int id, int firstId)
{
    if (id == firstId + 20) { proc.setBeatOneAtPad(pad); return true; }
    if (id >= firstId && id < firstId + (int) std::size(kFitBeats)) { proc.setSourceTempoFromPad(pad, kFitBeats[id - firstId]); return true; }
    return false;
}
} // namespace padtempo
} // namespace hps
