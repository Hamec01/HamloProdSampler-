#include "core/Serialization.h"

#include <juce_audio_basics/juce_audio_basics.h>

namespace hps
{
namespace
{
using Obj = juce::DynamicObject;

juce::var padSettingsToVar(const PadSettings& s)
{
    auto* o = new Obj();
    o->setProperty("playMode", s.playMode);
    o->setProperty("repeat", (int) s.repeat);
    o->setProperty("choke", s.chokeGroup);
    o->setProperty("loop", s.loop);
    o->setProperty("reverse", s.reverse);
    o->setProperty("sync", s.sync);
    o->setProperty("followKey", s.followKey);
    o->setProperty("speed", s.speed);
    o->setProperty("fitBeats", s.fitBeats);
    o->setProperty("pitch", s.pitch);
    o->setProperty("fine", s.fine);
    o->setProperty("gainDb", s.gainDb);
    o->setProperty("pan", s.pan);
    o->setProperty("attackMs", s.attackMs);
    o->setProperty("decayMs", s.decayMs);
    o->setProperty("sustain", s.sustain);
    o->setProperty("releaseMs", s.releaseMs);
    o->setProperty("fadeInMs", s.fadeInMs);
    o->setProperty("fadeOutMs", s.fadeOutMs);
    o->setProperty("hpHz", s.hpHz);
    o->setProperty("lpHz", s.lpHz);
    return juce::var(o);
}

template <class T> T get(const juce::var& v, const char* name, T def)
{
    const auto& p = v[name];
    if (p.isVoid()) return def;
    if constexpr (std::is_same_v<T, bool>) return (bool) p;
    else if constexpr (std::is_same_v<T, int>) return (int) p;
    else if constexpr (std::is_same_v<T, float>) return (float) (double) p;
    else if constexpr (std::is_same_v<T, double>) return (double) p;
    else if constexpr (std::is_same_v<T, int64_t>) return (int64_t) (juce::int64) p;
    else return T(p.toString());
}

PadSettings padSettingsFromVar(const juce::var& v)
{
    PadSettings s;
    s.playMode = juce::jlimit(-1, 2, get(v, "playMode", s.playMode));
    s.repeat = (RepeatMode) juce::jlimit(0, 1, get(v, "repeat", (int) s.repeat));
    s.chokeGroup = juce::jlimit(0, kMaxChokeGroups, get(v, "choke", s.chokeGroup));
    s.loop = get(v, "loop", s.loop);
    s.reverse = get(v, "reverse", s.reverse);
    s.sync = juce::jlimit(-1, 2, get(v, "sync", s.sync));
    s.followKey = get(v, "followKey", s.followKey);
    s.speed = juce::jlimit(0.125f, 8.0f, get(v, "speed", s.speed));
    s.fitBeats = juce::jlimit(0.0, kMaxFitBeats, get(v, "fitBeats", s.fitBeats));
    s.pitch = get(v, "pitch", s.pitch);
    s.fine = get(v, "fine", s.fine);
    s.gainDb = get(v, "gainDb", s.gainDb);
    s.pan = get(v, "pan", s.pan);
    s.attackMs = get(v, "attackMs", s.attackMs);
    s.decayMs = get(v, "decayMs", s.decayMs);
    s.sustain = get(v, "sustain", s.sustain);
    s.releaseMs = get(v, "releaseMs", s.releaseMs);
    s.fadeInMs = get(v, "fadeInMs", s.fadeInMs);
    s.fadeOutMs = get(v, "fadeOutMs", s.fadeOutMs);
    s.hpHz = get(v, "hpHz", s.hpHz);
    s.lpHz = get(v, "lpHz", s.lpHz);
    return s;
}
} // namespace

juce::String Serialization::toJson(const ProjectState& s)
{
    auto* root = new Obj();
    root->setProperty("schema", kSchema);
    root->setProperty("padsPerBank", kPadsPerBank);

    juce::Array<juce::var> sources;
    for (const auto& src : s.sources)
    {
        auto* o = new Obj();
        o->setProperty("id", src.id);
        o->setProperty("name", src.name);
        o->setProperty("path", src.filePath);
        o->setProperty("colour", src.colour.toString());
        o->setProperty("bpmOverride", src.bpmOverride);
        o->setProperty("originOverride", src.originOverride);
        o->setProperty("keyOverrideRoot", src.keyOverrideRoot);
        o->setProperty("keyOverrideMode", src.keyOverrideMode);
        o->setProperty("gainDb", src.gainDb);
        o->setProperty("pan", src.pan);
        o->setProperty("lowCutHz", src.lowCutHz);
        o->setProperty("highCutHz", src.highCutHz);
        juce::Array<juce::var> stemDb, stemMute;
        for (int k = 0; k < kNumStems; ++k) { stemDb.add(src.stemDb[(size_t) k]); stemMute.add(src.stemMute[(size_t) k]); }
        o->setProperty("stemDb", stemDb);
        o->setProperty("stemMute", stemMute);
        o->setProperty("stemsOn", src.stemsOn);
        sources.add(juce::var(o));
    }
    root->setProperty("sources", sources);

    juce::Array<juce::var> slices;
    for (const auto& sl : s.slices)
    {
        auto* o = new Obj();
        o->setProperty("id", sl.id);
        o->setProperty("src", sl.src);
        o->setProperty("start", (juce::int64) sl.start);
        o->setProperty("end", (juce::int64) sl.end);
        o->setProperty("name", sl.name);
        slices.add(juce::var(o));
    }
    root->setProperty("slices", slices);

    juce::Array<juce::var> pads;
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto& p = s.pads[(size_t) i];
        if (!p.assigned) continue;
        auto* o = new Obj();
        o->setProperty("index", i);
        o->setProperty("sliceId", p.sliceId);
        o->setProperty("src", p.src);
        o->setProperty("start", (juce::int64) p.start);
        o->setProperty("end", (juce::int64) p.end);
        o->setProperty("name", p.name);
        o->setProperty("settings", padSettingsToVar(p.s));
        if (p.locked) o->setProperty("locked", true);
        pads.add(juce::var(o));
    }
    root->setProperty("pads", pads);

    juce::Array<juce::var> events;
    for (const auto& e : s.events)
    {
        auto* o = new Obj();
        o->setProperty("id", e.id);
        o->setProperty("pad", e.pad);
        o->setProperty("tick", (juce::int64) e.tick);
        o->setProperty("rawTick", (juce::int64) e.rawTick);
        o->setProperty("length", (juce::int64) e.length);
        o->setProperty("velocity", e.velocity);
        if (e.muted) o->setProperty("muted", true);
        events.add(juce::var(o));
    }
    root->setProperty("events", events);

    const auto& st = s.settings;
    auto* so = new Obj();
    so->setProperty("bpm", st.bpm);
    so->setProperty("keyRoot", st.key.root);
    so->setProperty("keyMode", st.key.mode);
    so->setProperty("pitch", st.pitch);
    so->setProperty("anchorSrc", st.anchorSrc);
    so->setProperty("followHostTempo", st.followHostTempo);
    so->setProperty("grid", (int) st.grid);
    so->setProperty("snap", st.snap);
    so->setProperty("sync", (int) st.sync);
    so->setProperty("defaultMode", (int) st.defaultMode);
    so->setProperty("mono", (int) st.mono);
    so->setProperty("patternBars", st.patternBars);
    so->setProperty("swing", st.swing);
    so->setProperty("recQuantize", st.recQuantize);
    so->setProperty("recGrid", (int) st.recGrid);
    so->setProperty("metronome", st.metronome);
    so->setProperty("metroSound", (int) st.metroSound);
    so->setProperty("metroDb", st.metroDb);
    so->setProperty("masterDb", st.masterDb);
    so->setProperty("countIn", st.countIn);
    so->setProperty("mainNeedsWindow", st.mainNeedsWindow);
    so->setProperty("hostPlays", (int) st.hostPlays);
    so->setProperty("hostCapture2", (int) st.hostCapture);
    root->setProperty("settings", juce::var(so));

    return juce::JSON::toString(juce::var(root), false);
}

bool Serialization::fromJson(const juce::String& json, ProjectState& out, juce::String& error)
{
    const auto v = juce::JSON::parse(json);
    if (!v.isObject()) { error = "Project state is not valid JSON"; return false; }
    if (v["schema"].toString() != kSchema) { error = "Unknown project schema: " + v["schema"].toString(); return false; }

    ProjectState s;
    // a project saved with 16-pad banks keeps its bank and pad number (old B05 -> B05), not its flat index
    const int savedPerBank = juce::jlimit(1, 256, get(v, "padsPerBank", kLegacyPadsPerBank));
    const auto padIndex = [savedPerBank](int saved)
    {
        if (saved < 0) return -1;
        const int bank = saved / savedPerBank, pad = saved % savedPerBank;
        return bank < kNumBanks && pad < kPadsPerBank ? bank * kPadsPerBank + pad : -1;
    };
    if (auto* arr = v["sources"].getArray())
        for (int i = 0; i < juce::jmin(kNumSources, arr->size()); ++i)
        {
            const auto& o = arr->getReference(i);
            auto& src = s.sources[(size_t) i];
            src.id = o["id"].toString();
            src.name = o["name"].toString();
            src.filePath = o["path"].toString();
            src.colour = o["colour"].toString().isNotEmpty() ? juce::Colour::fromString(o["colour"].toString()) : sourceColour(i);
            src.bpmOverride = get(o, "bpmOverride", 0.0);
            src.originOverride = get(o, "originOverride", -1.0);
            src.keyOverrideRoot = juce::jlimit(-2, 11, get(o, "keyOverrideRoot", -2));
            src.keyOverrideMode = juce::jlimit(0, 1, get(o, "keyOverrideMode", 0));
            src.gainDb = juce::jlimit(-60.0f, 12.0f, get(o, "gainDb", 0.0f));
            src.pan = juce::jlimit(-1.0f, 1.0f, get(o, "pan", 0.0f));
            // projects before the two cut knobs had one bipolar filter knob: it becomes the matching cut
            float hp = 20.0f, lp = 20000.0f;
            filterKnobToHz(juce::jlimit(-1.0f, 1.0f, get(o, "filter", 0.0f)), hp, lp);
            src.lowCutHz = juce::jlimit(20.0f, 2000.0f, get(o, "lowCutHz", hp));
            src.highCutHz = juce::jlimit(500.0f, 20000.0f, get(o, "highCutHz", lp));
            if (auto* a = o["stemDb"].getArray())
                for (int k = 0; k < juce::jmin(kNumStems, a->size()); ++k)
                    src.stemDb[(size_t) k] = juce::jlimit(kStemMinDb, kStemMaxDb, (float) (double) a->getReference(k));
            if (auto* a = o["stemMute"].getArray())
                for (int k = 0; k < juce::jmin(kNumStems, a->size()); ++k) src.stemMute[(size_t) k] = (bool) a->getReference(k);
            src.stemsOn = get(o, "stemsOn", true);
        }
    if (auto* arr = v["slices"].getArray())
        for (const auto& o : *arr)
        {
            Slice sl;
            sl.id = o["id"].toString();
            sl.src = juce::jlimit(0, kNumSources - 1, get(o, "src", 0));
            sl.start = get(o, "start", (int64_t) 0);
            sl.end = get(o, "end", (int64_t) 0);
            sl.name = o["name"].toString();
            if (sl.end > sl.start) s.slices.push_back(sl);
        }
    if (auto* arr = v["pads"].getArray())
        for (const auto& o : *arr)
        {
            const int i = padIndex(get(o, "index", -1));
            if (i < 0 || i >= kNumPads) continue;
            auto& p = s.pads[(size_t) i];
            p.assigned = true;
            p.sliceId = o["sliceId"].toString();
            p.src = juce::jlimit(0, kNumSources - 1, get(o, "src", 0));
            p.start = get(o, "start", (int64_t) 0);
            p.end = get(o, "end", (int64_t) 0);
            p.name = o["name"].toString();
            p.s = padSettingsFromVar(o["settings"]);
            p.locked = get(o, "locked", false);
            if (p.end <= p.start) p.assigned = false;
        }
    if (auto* arr = v["events"].getArray())
        for (const auto& o : *arr)
        {
            PatternEvent e;
            e.id = o["id"].toString();
            e.pad = padIndex(get(o, "pad", 0));
            if (e.pad < 0 || e.pad >= kNumPads) continue;
            e.tick = juce::jmax<int64_t>(0, get(o, "tick", (int64_t) 0));
            e.rawTick = get(o, "rawTick", (int64_t) -1);
            e.length = juce::jmax<int64_t>(1, get(o, "length", (int64_t) (kPPQ / 4)));
            e.velocity = juce::jlimit(0.0f, 1.0f, get(o, "velocity", 0.9f));
            e.muted = get(o, "muted", false);
            if (e.id.isEmpty()) e.id = newId();
            s.events.push_back(e);
        }
    const auto so = v["settings"];
    auto& st = s.settings;
    st.bpm = juce::jlimit(20.0, 400.0, get(so, "bpm", st.bpm));
    st.key.root = juce::jlimit(-1, 11, get(so, "keyRoot", -1));
    st.key.mode = juce::jlimit(0, 1, get(so, "keyMode", 0));
    st.pitch = juce::jlimit(-24, 24, get(so, "pitch", 0));
    st.anchorSrc = juce::jlimit(-1, kNumSources - 1, get(so, "anchorSrc", -1));
    st.followHostTempo = get(so, "followHostTempo", st.followHostTempo);
    st.grid = (GridDiv) juce::jlimit(0, (int) GridDiv::Off, get(so, "grid", (int) st.grid));
    st.snap = get(so, "snap", st.snap);
    st.sync = (SyncMode) juce::jlimit(0, 2, get(so, "sync", (int) st.sync));
    st.defaultMode = (PlayMode) juce::jlimit(0, 2, get(so, "defaultMode", (int) st.defaultMode));
    st.mono = (MonoMode) juce::jlimit(0, 2, get(so, "mono", (int) st.mono));
    st.patternBars = juce::jlimit(1, 16, get(so, "patternBars", st.patternBars));
    st.swing = juce::jlimit(0.0f, 1.0f, get(so, "swing", st.swing));
    st.recQuantize = juce::jlimit(0.0f, 1.0f, get(so, "recQuantize", st.recQuantize));
    st.recGrid = (GridDiv) juce::jlimit(0, (int) GridDiv::Off, get(so, "recGrid", (int) st.recGrid));
    st.metronome = get(so, "metronome", st.metronome);
    st.metroSound = (MetroSound) juce::jlimit(0, 3, get(so, "metroSound", (int) st.metroSound));
    st.metroDb = juce::jlimit(-24.0f, 12.0f, get(so, "metroDb", st.metroDb));
    st.masterDb = juce::jlimit(-60.0f, 12.0f, get(so, "masterDb", st.masterDb));
    st.countIn = get(so, "countIn", st.countIn);
    st.mainNeedsWindow = get(so, "mainNeedsWindow", st.mainNeedsWindow);
    st.hostPlays = (HostPlays) juce::jlimit(0, 2, get(so, "hostPlays", (int) st.hostPlays));
    // "hostCapture" (before 2026-11-26) defaulted to writing while the DAW plays: such saves start with REC only
    st.hostCapture = (HostCapture) juce::jlimit(0, 2, get(so, "hostCapture2", (int) HostCapture::Off));
    out = s;
    return true;
}

juce::MidiFile Serialization::patternToMidi(const ProjectState& s)
{
    juce::MidiMessageSequence seq;
    seq.addEvent(juce::MidiMessage::tempoMetaEvent((int) std::llround(60000000.0 / s.settings.bpm)), 0);
    seq.addEvent(juce::MidiMessage::timeSignatureMetaEvent(4, 4), 0);
    for (const auto& e : s.events)
    {
        if (e.pad < 0 || e.pad >= kNumPads) continue;
        const int note = padMidiNote(e.pad), ch = padMidiChannel(e.pad); // the bank = the MIDI channel
        if (e.muted || e.tick >= (int64_t) s.settings.patternBars * kTicksPerBar) continue;
        const auto& p = s.pads[(size_t) e.pad];
        const bool gate = p.assigned && effectivePlayMode(p, s.settings) == PlayMode::Gate;
        const int64_t len = gate ? e.length : std::min<int64_t>(e.length, kPPQ / 8); // OneShot: trigger only
        seq.addEvent(juce::MidiMessage::noteOn(ch, note, (juce::uint8) juce::jlimit(1, 127, juce::roundToInt(e.velocity * 127.0f))), (double) e.tick);
        seq.addEvent(juce::MidiMessage::noteOff(ch, note), (double) (e.tick + std::max<int64_t>(1, len)));
    }
    seq.updateMatchedPairs();
    juce::MidiFile f;
    f.setTicksPerQuarterNote(kPPQ);
    f.addTrack(seq);
    return f;
}
} // namespace hps
