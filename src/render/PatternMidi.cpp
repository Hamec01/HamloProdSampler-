#include "render/PatternMidi.h"
#include "render/PadRenderer.h"

namespace hps
{
bool patternMelodyToMidi(const Project& project, StemMidi& out, juce::String& error)
{
    out = {};
    error.clear();
    const auto& st = project.state();
    const double bpm = st.settings.bpm > 20.0 ? st.settings.bpm : 120.0;
    const double ticksPerSecond = bpm * kPPQ / 60.0;
    const double endTick = (double) st.settings.patternBars * kTicksPerBar;
    struct Note { int stem, pitch; double on, off; float velocity; };
    struct PadInfo { double ticks = 0; bool missingNotes = false; std::vector<Note> notes; };
    std::array<PadInfo, kNumPads> pads;
    std::array<bool, kNumPads> used {};
    for (const auto& e : st.events)
        if (!e.muted && e.pad >= 0 && e.pad < kNumPads && e.tick >= 0 && e.tick < endTick) used[(size_t) e.pad] = true;
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto& p = st.pads[(size_t) i];
        if (!used[(size_t) i] || !p.assigned || p.src < 0 || p.src >= kNumSources) continue;
        const auto data = project.sourceDataForSlot(p.src);
        if (data == nullptr || data->audio == nullptr) continue;
        const auto& src = st.sources[(size_t) p.src];
        PadSyncInfo sync;
        const auto job = PadRenderer::makeJob(project, i, 48000, &sync);
        auto& info = pads[(size_t) i];
        info.ticks = sync.outputSeconds * ticksPerSecond;
        if (info.ticks <= 0.0) continue;
        const float gain = (float) dbToGain(p.s.gainDb + src.gainDb + st.settings.masterDb);
        if (gain <= 0.001f) continue; // still participates in cuts / toggles below
        const bool pitched = stemAudible(src, kStemBass) || stemAudible(src, kStemVox) || stemAudible(src, kStemInst);
        info.missingNotes = pitched && data->notes == nullptr;
        if (!data->notes) continue;
        const double start = job.start / job.sourceRate, end = job.end / job.sourceRate;
        const int transpose = juce::roundToInt(sync.totalTranspose);
        const auto add = [&](int stem, const std::vector<SourceNote>& notes)
        {
            if (!stemAudible(src, stem)) return;
            const float stemGain = src.stemsOn ? (float) dbToGain(src.stemDb[(size_t) stem]) : 1.0f;
            for (const auto& n : notes)
            {
                const double a = std::max(start, n.start), b = std::min(end, n.end);
                const int pitch = n.midi + transpose;
                if (b - a < 0.03 || pitch < 0 || pitch > 127) continue;
                const double on = (job.reverse ? end - b : a - start) * sync.timeRatio * ticksPerSecond;
                const double off = (job.reverse ? end - a : b - start) * sync.timeRatio * ticksPerSecond;
                const float velocity = gain * stemGain * (40.0f + 87.0f * juce::jlimit(0.0f, 1.0f, n.amp)) / 127.0f;
                info.notes.push_back({ stem, pitch, on, off, velocity });
            }
        };
        add(kStemBass, data->notes->bassLine);
        add(kStemVox, data->notes->vox);
        add(kStemInst, data->notes->inst);
    }

    struct Trigger { const PatternEvent* event; double tick; };
    std::vector<Trigger> triggers;
    for (const auto& e : st.events)
    {
        if (e.muted || e.pad < 0 || e.pad >= kNumPads || !st.pads[(size_t) e.pad].assigned || e.tick < 0 || e.tick >= endTick) continue;
        if (pads[(size_t) e.pad].ticks <= 0.0)
        { error = "SRC " + juce::String(st.pads[(size_t) e.pad].src + 1) + ": source audio is missing"; return false; }
        double tick = (double) e.tick;
        if (st.settings.swing > 0 && std::abs(e.tick % (kPPQ / 2) - kPPQ / 4) <= 8) tick += st.settings.swing * (kPPQ / 6.0);
        if (tick < endTick) triggers.push_back({ &e, tick });
    }
    std::stable_sort(triggers.begin(), triggers.end(), [](const Trigger& a, const Trigger& b) { return a.tick < b.tick; });
    if (triggers.empty()) { error = "MAIN has no unmuted pad events to export"; return false; }
    struct Voice { const PatternEvent* event; double start, end; bool loop; };
    std::vector<Voice> voices;
    std::vector<size_t> active;
    for (const auto& trigger : triggers)
    {
        const auto& e = *trigger.event;
        const auto& p = st.pads[(size_t) e.pad];
        const auto mode = effectivePlayMode(p, st.settings);
        const auto expire = [&]
        {
            active.erase(std::remove_if(active.begin(), active.end(), [&](size_t i) { return voices[i].end <= trigger.tick; }), active.end());
        };
        expire();
        bool toggleOff = false;
        if (mode == PlayMode::Toggle)
            for (const auto i : active)
                if (voices[i].event->pad == e.pad) { voices[i].end = trigger.tick; toggleOff = true; }
        if (toggleOff) continue;
        for (const auto i : active)
        {
            auto& v = voices[i];
            const auto& other = st.pads[(size_t) v.event->pad];
            if (st.settings.mono == MonoMode::All || (st.settings.mono == MonoMode::PerSource && p.src == other.src)
                || (p.s.chokeGroup > 0 && p.s.chokeGroup == other.s.chokeGroup && e.pad != v.event->pad)
                || (e.pad == v.event->pad && p.s.repeat == RepeatMode::Retrigger)) v.end = trigger.tick;
        }
        expire();
        int layers = 0;
        for (const auto i : active) if (voices[i].event->pad == e.pad) ++layers;
        if (layers >= 8)
            for (const auto i : active) if (voices[i].event->pad == e.pad) { voices[i].end = trigger.tick; break; }
        expire();
        if (active.size() >= Engine::kMaxVoices) { voices[active.front()].end = trigger.tick; active.erase(active.begin()); }
        const bool loop = p.s.loop && mode != PlayMode::OneShot;
        double end = loop ? endTick : std::min(endTick, trigger.tick + pads[(size_t) e.pad].ticks);
        if (mode == PlayMode::Gate) end = std::min(end, trigger.tick + (double) std::max<int64_t>(1, e.length));
        active.push_back(voices.size());
        voices.push_back({ &e, trigger.tick, end, loop });
    }

    std::array<std::vector<Note>, kNumStems> tracks;
    size_t count = 0;
    for (const auto& v : voices)
    {
        if (v.end <= v.start || v.event->velocity <= 0.0f) continue;
        const auto& info = pads[(size_t) v.event->pad];
        if (info.missingNotes)
        {
            error = "SRC " + juce::String(st.pads[(size_t) v.event->pad].src + 1)
                  + ": split into stems first to recognise the melody. Right-click MIDI for pad triggers.";
            return false;
        }
        if (info.notes.empty()) continue;
        const double repeats = v.loop ? std::ceil((v.end - v.start) / info.ticks) : 1.0;
        if (repeats > 100000) { error = "Too many looped notes: shorten MAIN or use a longer pad"; return false; }
        for (int repeat = 0; repeat < (int) repeats; ++repeat)
            for (auto n : info.notes)
            {
                const double base = v.start + repeat * info.ticks;
                n.on = std::round(base + n.on);
                n.off = std::round(std::min(v.end, base + n.off));
                if (n.off <= n.on) continue;
                n.velocity *= v.event->velocity;
                tracks[(size_t) n.stem].push_back(n);
                if (++count > 100000) { error = "Too many melody notes: shorten MAIN"; return false; }
            }
    }
    out.file.setTicksPerQuarterNote(kPPQ);
    juce::MidiMessageSequence tempo;
    tempo.addEvent(juce::MidiMessage::tempoMetaEvent((int) std::llround(60000000.0 / bpm)), 0);
    tempo.addEvent(juce::MidiMessage::timeSignatureMetaEvent(4, 4), 0);
    std::vector<juce::MidiMessageSequence> sequences;
    for (int stem = kStemBass; stem <= kStemInst; ++stem)
    {
        auto& notes = tracks[(size_t) stem];
        if (notes.empty()) continue;
        std::stable_sort(notes.begin(), notes.end(), [](const Note& a, const Note& b)
        { return a.pitch != b.pitch ? a.pitch < b.pitch : a.on < b.on; });
        // A MIDI channel has one note-off per pitch. Union overlapping copies to avoid early note-offs.
        std::vector<Note> merged;
        for (const auto& n : notes)
        {
            if (!merged.empty() && merged.back().pitch == n.pitch && n.on < merged.back().off)
            { merged.back().off = std::max(merged.back().off, n.off); merged.back().velocity = std::max(merged.back().velocity, n.velocity); }
            else merged.push_back(n);
        }
        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::textMetaEvent(3, "MAIN " + stemLabel(stem)), 0);
        for (const auto& n : merged)
        {
            const auto vel = (juce::uint8) juce::jlimit(1, 127, juce::roundToInt(n.velocity * 127.0f));
            seq.addEvent(juce::MidiMessage::noteOn(stem, n.pitch, vel), n.on);
            seq.addEvent(juce::MidiMessage::noteOff(stem, n.pitch), n.off);
            ++out.notes;
        }
        seq.addEvent(juce::MidiMessage::endOfTrack(), endTick);
        seq.updateMatchedPairs();
        sequences.push_back(std::move(seq));
        out.stems.add(stemLabel(stem));
    }
    if (out.notes == 0) { error = "No melody notes in MAIN: BASS / VOX / INST are muted or have no recognised notes here. DRUMS has no melody."; return false; }
    if (sequences.size() > 1) { tempo.addEvent(juce::MidiMessage::endOfTrack(), endTick); out.file.addTrack(tempo); }
    else sequences.front().addSequence(tempo, 0);
    for (const auto& seq : sequences) out.file.addTrack(seq);
    return true;
}
}
