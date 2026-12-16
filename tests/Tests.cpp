// HPSAMPLER automated tests: engine behaviour (pads, overlap, MIDI), sync rendering, chop engine,
// analysis on synthetic material, persistence, bridge snapshot validation.
#include <map>
#include <iostream>

#include <juce_audio_formats/juce_audio_formats.h>

#include "analysis/ChopEngine.h"
#include "analysis/SourceAnalysis.h"
#include "audio/Engine.h"
#include "bridge/BridgeAdapter.h"
#include "core/Serialization.h"
#include "hpbridge/BridgeSession.h"
#include "hpbridge/BridgeValidator.h"
#include "render/PadRenderer.h"
#include "render/PatternMidi.h"
#include "stems/Stems.h"

using namespace hps;

static int failures = 0, checks = 0;
#define CHECK(cond, msg) do { ++checks; if (!(cond)) { ++failures; std::cout << "FAIL: " << msg << "  (" #cond ")\n"; } } while (0)

namespace
{
constexpr double kSr = 48000.0;

std::unique_ptr<PadSound> constSound(int frames, float value = 0.5f)
{
    auto s = std::make_unique<PadSound>();
    s->audio.setSize(2, frames);
    for (int c = 0; c < 2; ++c) juce::FloatVectorOperations::fill(s->audio.getWritePointer(c), value, frames);
    s->sampleRate = kSr;
    return s;
}

EngineSnapshot baseSnapshot()
{
    EngineSnapshot s;
    for (int i = 0; i < 4; ++i)
    {
        auto& p = s.pads[(size_t) i];
        p.assigned = true;
        p.mode = PlayMode::OneShot;
        p.src = i < 2 ? 0 : 1;
        p.attackS = 0.0f;
        p.releaseS = 0.005f;
    }
    return s;
}

struct Rig
{
    Engine e;
    juce::AudioBuffer<float> buf { 2, 256 };
    juce::MidiBuffer midi;
    HostTransport host;
    explicit Rig(const EngineSnapshot& s, int soundFrames = 48000)
    {
        e.prepare(kSr, 256);
        e.publishSnapshot(std::make_unique<EngineSnapshot>(s));
        for (int i = 0; i < 4; ++i) e.publishPadSound(i, constSound(soundFrames));
    }
    void block(int n = 256) { buf.setSize(2, n, false, false, true); e.process(buf, midi, host); midi.clear(); }
    int voices(int pad) const { return e.padVoices[(size_t) pad].load(); }
};

void testRapidRetrigger()
{
    auto s = baseSnapshot();
    s.pads[0].repeat = RepeatMode::Layer;
    Rig r(s);
    for (int i = 0; i < 4; ++i) r.e.padDown(0, 1.0f);
    r.block();
    CHECK(r.e.padHits[0].load() == 4, "4 GUI clicks in one block = 4 triggers");
    CHECK(r.voices(0) == 4, "Layer keeps 4 voices");

    Rig m(baseSnapshot());
    m.midi.addEvent(juce::MidiMessage::noteOn(1, kBaseMidiNote, (juce::uint8) 100), 10);
    m.midi.addEvent(juce::MidiMessage::noteOn(1, kBaseMidiNote, (juce::uint8) 100), 20);
    m.block();
    CHECK(m.e.padHits[0].load() == 2, "two MIDI NoteOn in one block both trigger");
    for (int i = 0; i < 4; ++i) m.block();
    CHECK(m.voices(0) == 1, "Retrigger (default) leaves one voice after fade");
}

void testGateOneShot()
{
    auto s = baseSnapshot();
    s.pads[0].mode = PlayMode::Gate;
    Rig r(s);
    r.e.padDown(0, 1.0f); r.block();
    r.e.padDown(1, 1.0f); r.block();
    r.e.padUp(0); r.e.padUp(1);
    for (int i = 0; i < 6; ++i) r.block();
    CHECK(r.voices(0) == 0, "Gate: NoteOff releases");
    CHECK(r.voices(1) == 1, "OneShot: NoteOff does not stop");

    auto t = baseSnapshot();
    t.pads[0].mode = PlayMode::Toggle;
    Rig q(t);
    q.e.padDown(0, 1.0f); q.block(); q.e.padUp(0); q.block();
    CHECK(q.voices(0) == 1, "Toggle: first press starts, release ignored");
    q.e.padDown(0, 1.0f); q.block(); for (int i = 0; i < 6; ++i) q.block();
    CHECK(q.voices(0) == 0, "Toggle: second press stops");
}

void testMidiTokens()
{
    auto s = baseSnapshot();
    s.pads[0].mode = PlayMode::Gate;
    s.pads[0].repeat = RepeatMode::Layer;
    Rig r(s);
    r.midi.addEvent(juce::MidiMessage::noteOn(1, kBaseMidiNote, (juce::uint8) 100), 0);
    r.block();
    r.e.padDown(0, 1.0f); r.block();
    r.e.padUp(0);
    for (int i = 0; i < 6; ++i) r.block();
    CHECK(r.voices(0) == 1, "mouse NoteOff does not release the MIDI-held voice");
    r.midi.addEvent(juce::MidiMessage::noteOn(1, kBaseMidiNote, (juce::uint8) 0), 0); // vel 0 = NoteOff
    for (int i = 0; i < 6; ++i) r.block();
    CHECK(r.voices(0) == 0, "NoteOn velocity 0 acts as NoteOff");
}

void testChokeAndMono()
{
    // the user's case: pad 1 must stop when pad 2 starts -> same choke group
    auto s = baseSnapshot();
    s.pads[0].choke = 1;
    s.pads[1].choke = 1;
    Rig r(s);
    r.e.padDown(0, 1.0f); r.block();
    r.e.padDown(2, 1.0f); r.block();
    r.e.padDown(1, 1.0f);
    for (int i = 0; i < 4; ++i) r.block();
    CHECK(r.voices(0) == 0, "choke: pad 2 cuts pad 1 of the same group");
    CHECK(r.voices(1) == 1, "choke: pad 2 plays");
    CHECK(r.voices(2) == 1, "choke: pad 3 (no group) is untouched");

    auto m = baseSnapshot();
    m.mono = MonoMode::PerSource;
    Rig q(m);
    q.e.padDown(0, 1.0f); q.e.padDown(2, 1.0f); q.block();
    q.e.padDown(1, 1.0f); for (int i = 0; i < 4; ++i) q.block();
    CHECK(q.voices(0) == 0 && q.voices(1) == 1, "mono per source cuts same-source pad");
    CHECK(q.voices(2) == 1, "mono per source keeps other source");

    auto g = baseSnapshot();
    g.mono = MonoMode::All;
    Rig a(g);
    a.e.padDown(0, 1.0f); a.e.padDown(2, 1.0f); a.block();
    a.e.padDown(3, 1.0f); for (int i = 0; i < 4; ++i) a.block();
    CHECK(a.voices(0) + a.voices(2) == 0 && a.voices(3) == 1, "global mono cuts everything");

    Rig def(baseSnapshot());
    def.e.padDown(0, 1.0f); def.e.padDown(1, 1.0f); def.e.padDown(2, 1.0f);
    for (int i = 0; i < 4; ++i) def.block();
    CHECK(def.voices(0) + def.voices(1) + def.voices(2) == 3, "default: pads never cut each other");
}

void testSequencerAndRecord()
{
    auto s = baseSnapshot();
    s.bpm = 120.0;
    s.loopTicks = kTicksPerBar;
    s.events = { { 0, 0, 240, 1.0f }, { 1, kPPQ, 240, 1.0f } };
    Rig r(s);
    r.e.setInternalPlaying(true, true);
    // one bar at 120 BPM = 2 s = 96000 samples
    for (int i = 0; i < 96000 / 256 + 2; ++i) r.block();
    CHECK(r.e.padHits[0].load() >= 1 && r.e.padHits[1].load() >= 1, "pattern triggers both events in one loop");

    r.e.setRecording(true);
    r.block();
    r.e.padDown(2, 1.0f); r.block();
    r.e.padDown(2, 1.0f); r.block();
    int ons = 0;
    RecordedHit h;
    while (r.e.popRecordedHit(h)) if (h.type == RecordedHit::On && h.pad == 2) ++ons;
    CHECK(ons == 2, "two quick live hits while recording = two recorded events");
    // sequencer playback is never recorded again
    for (int i = 0; i < 96000 / 256 + 2; ++i) r.block();
    int seqRec = 0;
    while (r.e.popRecordedHit(h)) if (h.pad == 0 || h.pad == 1) ++seqRec;
    CHECK(seqRec == 0, "sequencer playback is not re-recorded (no feedback)");
}

// Every pattern note sounds exactly once per loop whatever the block size: the engine looks events up by tick,
// swing moves off-beat 1/16 notes later (up to the next block), notes sit on the loop edges.
void testPatternLookupAllBlockSizes()
{
    for (const float swing : { 0.0f, 1.0f })
        for (const int n : { 16, 33, 64, 512 })
        {
            auto s = baseSnapshot();
            s.bpm = 120.0;
            s.loopTicks = kTicksPerBar;
            s.swing = swing;
            s.events.clear();
            for (int64_t t = 0; t < kTicksPerBar; t += kPPQ / 4) s.events.push_back({ (int) ((t / (kPPQ / 4)) % 4), t, 60, 1.0f });
            s.events.push_back({ 3, kTicksPerBar - 1, 60, 1.0f });
            std::sort(s.events.begin(), s.events.end(), [](const auto& a, const auto& b) { return a.tick < b.tick; });
            Rig r(s, 64);
            r.e.setInternalPlaying(true, true);
            const int loops = 3, frames = loops * 96000; // a bar at 120 BPM = 96000 samples
            for (int done = 0; done < frames; done += n) r.block(std::min(n, frames - done));
            uint32_t hits = 0;
            for (int p = 0; p < 4; ++p) hits += r.e.padHits[(size_t) p].load();
            CHECK(hits == (uint32_t) (loops * s.events.size()),
                  "pattern notes once per loop, block " << n << " swing " << swing << ": " << hits << " of " << loops * s.events.size());
        }
}

std::unique_ptr<PreviewSource> previewSound()
{
    auto p = std::make_unique<PreviewSource>();
    auto a = std::make_shared<juce::AudioBuffer<float>>(2, 480000);
    for (int c = 0; c < 2; ++c) juce::FloatVectorOperations::fill(a->getWritePointer(c), 0.3f, 480000);
    p->audio = a;
    p->sampleRate = kSr;
    return p;
}

// Moving the edges of a playing audition does not start it over; the ruler seeks inside it.
void testAuditionEdgesKeepPosition()
{
    Rig r(baseSnapshot());
    r.e.publishPreviewSource(0, previewSound());
    r.e.previewRange(0, 0, 96000, true);
    for (int i = 0; i < 100; ++i) r.block(); // 25600 frames in
    const double before = r.e.previewFrame.load();
    r.e.previewUpdate(0, 1000, 80000, true); r.block();
    CHECK(r.e.previewFrame.load() > before, "new edges around the playhead: it goes on (" << before << " -> " << r.e.previewFrame.load() << ")");
    r.e.previewUpdate(0, 50000, 80000, true); r.block();
    CHECK(r.e.previewFrame.load() >= 50000.0 && r.e.previewFrame.load() < 50000.0 + 512, "playhead outside the new edges: from the new start");
    r.e.previewSeek(0, 70000); r.block();
    CHECK(r.e.previewFrame.load() >= 70000.0 && r.e.previewFrame.load() < 70000.0 + 512, "seek jumps inside the loop");
    r.e.previewSeek(0, 10); r.block();
    CHECK(r.e.previewFrame.load() >= 50000.0 && r.e.previewFrame.load() < 50000.0 + 512, "seek outside the loop stays inside it");
}

// one thing at a time: pad / audition / MAIN / DAW
void testTransportPriority()
{
    auto s = baseSnapshot();
    s.loopTicks = kTicksPerBar;
    s.events = { { 0, 0, 240, 1.0f } };
    Rig r(s, 480000);
    r.e.publishPreviewSource(0, previewSound());
    auto run = [&](int n = 8) { for (int i = 0; i < n; ++i) r.block(); };
    auto preview = [&] { return r.e.previewFrame.load() >= 0.0; };

    r.e.previewRange(0, 0, 400000, true); run();
    CHECK(preview(), "audition plays");
    r.e.padDown(1, 1.0f); run();
    CHECK(!preview() && r.voices(1) == 1 && r.e.liveVoices.load() == 1, "a pad ends the audition");
    r.e.previewRange(0, 0, 400000, true); run();
    CHECK(preview() && r.voices(1) == 0, "an audition ends the pad");
    r.e.padDown(1, 1.0f); run();
    r.e.stopAll(); run();
    CHECK(!preview() && r.voices(1) == 0 && r.e.liveVoices.load() == 0 && r.buf.getMagnitude(0, 256) < 1.0e-4f, "stop = silence");
    r.e.padDown(1, 1.0f); r.e.stopAll(); run();
    CHECK(r.voices(1) == 0, "pad + stop in one block = silence");
    r.e.padDown(1, 1.0f); run();
    r.e.previewRange(0, 0, 400000, true); r.e.setInternalPlaying(true, true); run();
    CHECK(!preview() && r.voices(1) == 0 && r.voices(0) == 1, "MAIN ends pad and audition");
    r.e.previewRange(0, 0, 400000, true); run();
    CHECK(preview() && !r.e.transportPlaying.load() && r.voices(0) == 0, "an audition ends MAIN");

    // the DAW takes over; MAIN cannot start next to it and does not come back after it
    r.e.setInternalPlaying(true, true); run();
    r.host.valid = true; r.host.playing = true; r.host.bpm = 120.0; r.host.ppq = 1.0;
    auto daw = [&](int n = 8) { for (int i = 0; i < n; ++i) { r.block(); r.host.ppq += 256 / kSr * 2.0; } };
    daw();
    CHECK(r.e.hostDriven.load() && !preview(), "the DAW leads");
    r.e.setInternalPlaying(true, true); daw();
    r.midi.addEvent(juce::MidiMessage::noteOn(1, kBaseMidiNote + 2, (juce::uint8) 100), 0); daw();
    r.e.stopAll(); daw();
    CHECK(r.voices(2) == 1, "Space never cuts what the DAW plays");
    r.host.playing = false; run();
    CHECK(!r.e.transportPlaying.load() && r.voices(0) + r.voices(2) == 0, "DAW stop = everything it played stops, MAIN does not start by itself");
}

void testDawNotes()
{
    auto s = baseSnapshot();
    s.loopTicks = kTicksPerBar;
    s.events = { { 0, kPPQ, 240, 1.0f, kPPQ - 100 } }; // recorded 100 ticks early, quantized to beat 2
    auto play = [&](HostPlays hp, bool midi, bool dawRec, int& hitsRec, int& hitsAll)
    {
        s.hostPlays = hp;
        Rig r(s);
        r.host.valid = true; r.host.playing = true; r.host.bpm = 120.0; r.host.recording = dawRec;
        hitsRec = hitsAll = 0;
        for (int i = 0; i < 375; ++i) // 2 s = one bar
        {
            r.host.ppq = i * 256 / kSr * 2.0;
            const double next = (i + 1) * 256 / kSr * 2.0, at = (kPPQ - 100) / (double) kPPQ;
            if (midi && r.host.ppq <= at && at < next) r.midi.addEvent(juce::MidiMessage::noteOn(1, kBaseMidiNote, (juce::uint8) 100), 0);
            r.block();
        }
        RecordedHit h;
        while (r.e.popRecordedHit(h)) { ++hitsAll; if (h.rec) ++hitsRec; }
        return (int) r.e.padHits[0].load();
    };
    int rec = 0, all = 0;
    CHECK(play(HostPlays::Both, true, false, rec, all) == 1, "the same note in MAIN and in the DAW sounds once");
    CHECK(all == 1 && rec == 0, "not recording: the note is only remembered for CAPTURE");
    CHECK(play(HostPlays::Main, true, false, rec, all) == 1, "MAIN only");
    CHECK(play(HostPlays::DawNotes, true, false, rec, all) == 1, "DAW notes only");
    CHECK(play(HostPlays::DawNotes, false, false, rec, all) == 0, "DAW notes only: MAIN is silent");
    play(HostPlays::Both, true, true, rec, all);
    CHECK(rec == 1, "DAW record: the note is recorded");
    // FL Studio never reports recording: "when the DAW records" records while it plays
    s.hostHidesRecording = true;
    play(HostPlays::Both, true, false, rec, all);
    CHECK(rec == 1, "FL: a note played while FL plays is recorded");
    s.hostCapture = HostCapture::Off;
    play(HostPlays::Both, true, false, rec, all);
    CHECK(rec == 0, "FL with capture Off: only remembered");
}

void testWindowClosed()
{
    auto s = baseSnapshot();
    s.loopTicks = kTicksPerBar;
    s.mainNeedsWindow = true;
    s.events = { { 0, 0, 240, 1.0f }, { 0, kPPQ, 240, 1.0f }, { 0, kPPQ * 2, 240, 1.0f }, { 0, kPPQ * 3, 240, 1.0f } };
    Rig r(s, 480000);
    r.host.valid = true; r.host.playing = true; r.host.bpm = 120.0;
    auto beat = [&](bool note = false) // 94 blocks = one beat
    {
        if (note) r.midi.addEvent(juce::MidiMessage::noteOn(1, kBaseMidiNote, (juce::uint8) 100), 0);
        for (int i = 0; i < 94; ++i) { r.block(); r.host.ppq += 256 / kSr * 2.0; }
    };
    auto hits = [&] { return (int) r.e.padHits[0].load(); };
    beat(); beat();
    CHECK(hits() == 0 && r.voices(0) == 0, "window closed: DAW Play does not start MAIN");
    beat(true);
    CHECK(hits() == 1 && r.voices(0) == 1, "window closed: a DAW note plays the pad, also where MAIN has the same note");
    r.host.playing = false; for (int i = 0; i < 20; ++i) r.block();
    CHECK(r.voices(0) == 0, "DAW stop = silence");
    r.e.windowOpen = true; r.host.playing = true; r.host.ppq = 0.0;
    beat(); beat();
    CHECK(hits() >= 3, "window open: MAIN follows the DAW");
    r.e.windowOpen = false; const int h0 = hits();
    beat(); beat();
    CHECK(hits() > h0, "window covered / closed while MAIN plays: it goes on until the DAW stops");
    r.host.playing = false; for (int i = 0; i < 20; ++i) r.block();
    CHECK(r.voices(0) == 0, "DAW stop / pause silences MAIN");
    const int h = hits();
    r.host.playing = true; r.host.ppq = 0.0;
    beat(); beat();
    CHECK(hits() == h, "next DAW Play with the window covered: MAIN stays silent");
    r.host.playing = false; for (int i = 0; i < 20; ++i) r.block();
    r.e.setInternalPlaying(true, true); for (int i = 0; i < 8; ++i) r.block();
    CHECK(hits() == h + 1, "the plug-in's own PLAY is not affected");
}

void testAuditionMetroAndMarks()
{
    auto s = baseSnapshot();
    s.pads[5].assigned = false;
    s.metronome = true;
    s.sources[0].beatFrames = 24000.0; s.sources[0].beatOrigin = 0.0;
    for (auto sound : { MetroSound::Click, MetroSound::HiHat, MetroSound::Rim, MetroSound::Cowbell })
    {
        s.metroSound = sound;
        Rig r(s, 480000);
        auto p = std::make_unique<PreviewSource>();
        auto a = std::make_shared<juce::AudioBuffer<float>>(2, 480000); a->clear();
        p->audio = a; p->sampleRate = kSr;
        r.e.publishPreviewSource(0, std::move(p));
        r.e.previewRange(0, 1000, 480000, false);
        int clicks = 0; bool loud = false; float peak = 0.0f;
        for (int i = 0; i < 400; ++i) // 102400 frames: beats at 24000, 48000, 72000, 96000
        {
            r.block();
            const float m = r.buf.getMagnitude(0, 256);
            peak = std::max(peak, m);
            if (m > 0.05f && !loud) { ++clicks; loud = true; }
            if (m < 0.01f) loud = false;
        }
        CHECK(clicks == 4 && peak > 0.2f && peak < 1.0f, "metronome during an audition, sound " + juce::String((int) sound) + ": " + juce::String(clicks) + " clicks, peak " + juce::String(peak, 2));
        r.e.padDown(5, 1.0f); r.block();
        RecordedHit h; bool mark = false;
        while (r.e.popRecordedHit(h)) if (h.type == RecordedHit::Mark) { mark = h.pad == 5 && h.slot == 0 && std::abs(h.frame - 103400.0) < 300.0; }
        CHECK(mark && r.e.previewFrame.load() >= 0.0, "an empty pad marks the playhead, the sample plays on");
    }
}

void testCountIn()
{
    auto s = baseSnapshot();
    s.loopTicks = kTicksPerBar;
    s.bpm = 120.0;
    s.events = { { 0, 0, 240, 1.0f }, { 0, kTicksPerBar - 480, 240, 1.0f } };
    Rig r(s);
    r.e.setRecording(true);
    r.e.playWithCountIn();
    int seen = 0, clicks = 0, last = 0;
    for (int i = 0; i < 374; ++i) // 2 s minus one block: 1-2-3-4
    {
        if (i == 100) r.e.padDown(1, 1.0f);
        if (i == 368) r.e.padDown(2, 1.0f);
        r.block();
        const int b = r.e.countInBeat.load();
        if (b != last) { ++seen; CHECK(b == last + 1, "count-in beats in order"); last = b; }
        if (r.buf.getMagnitude(0, 256) > 0.2f && i < 90 && i % 94 == 0) ++clicks;
    }
    CHECK(seen == 4 && last == 4, "count-in 1-2-3-4");
    CHECK(clicks > 0, "count-in clicks without METRO");
    CHECK(r.e.padHits[0].load() == 0, "MAIN is silent during the count-in");
    for (int i = 0; i < 4; ++i) r.block();
    CHECK(r.e.countInBeat.load() == 0 && r.e.padHits[0].load() == 1, "MAIN starts on the one");
    int ons = 0; int64_t tick = -1;
    RecordedHit h;
    while (r.e.popRecordedHit(h)) if (h.type == RecordedHit::On) { ++ons; tick = h.tick; }
    CHECK(ons == 1 && tick == 0, "count-in hits are not recorded, one just before the 'one' lands on it");
}

// REC lit + PLAY from MAIN's marker (maintainer 2026-11-26): one bar of count-in, then MAIN from the marker;
// nothing of MAIN sounds during the count-in, a hit just before the marker lands on it
void testCountInFromMarker()
{
    auto s = baseSnapshot();
    s.loopTicks = kTicksPerBar * 2;
    s.bpm = 120.0;
    s.events = { { 0, 0, 240, 1.0f }, { 1, kTicksPerBar, 240, 1.0f } };
    Rig r(s);
    r.e.setRecording(true);
    r.e.playWithCountIn(kTicksPerBar);
    int seen = 0, last = 0;
    for (int i = 0; i < 374; ++i)
    {
        if (i == 368) r.e.padDown(2, 1.0f);
        r.block();
        const int b = r.e.countInBeat.load();
        if (b != last) { ++seen; last = b; }
    }
    CHECK(seen == 4, "count-in 1-2-3-4 before the marker");
    CHECK(r.e.padHits[0].load() == 0 && r.e.padHits[1].load() == 0, "MAIN is silent during a count-in before the marker");
    for (int i = 0; i < 6; ++i) r.block();
    CHECK(r.e.padHits[1].load() == 1 && r.e.padHits[0].load() == 0, "MAIN starts at the marker (bar 2), not at bar 1");
    int ons = 0; int64_t tick = -1;
    RecordedHit h;
    while (r.e.popRecordedHit(h)) if (h.type == RecordedHit::On && h.rec) { ++ons; tick = h.tick; }
    CHECK(ons == 1 && tick == kTicksPerBar, "a hit just before the marker is recorded on it");
    // PLAY without a count-in starts at the marker too
    Rig q(s);
    q.e.playFrom(kTicksPerBar);
    for (int i = 0; i < 6; ++i) q.block();
    CHECK(q.e.padHits[1].load() == 1 && q.e.padHits[0].load() == 0, "PLAY from the marker");
}

// the DAW's Play writes into MAIN only with REC lit; older projects (written while FL played) load that way
void testDawRecordsOnlyWithRec()
{
    ProjectState fresh;
    CHECK(fresh.settings.hostCapture == HostCapture::Off, "new projects: the DAW's Play records only with REC");
    auto json = juce::JSON::parse(Serialization::toJson(fresh));
    if (auto* so = json["settings"].getDynamicObject())
    {
        so->removeProperty("hostCapture2");
        so->setProperty("hostCapture", (int) HostCapture::WhenRecording);
    }
    ProjectState old;
    juce::String err;
    CHECK(Serialization::fromJson(juce::JSON::toString(json), old, err) && old.settings.hostCapture == HostCapture::Off,
          "an older project stops writing while FL plays");
    ProjectState chosen = fresh;
    chosen.settings.hostCapture = HostCapture::Always;
    ProjectState back;
    CHECK(Serialization::fromJson(Serialization::toJson(chosen), back, err) && back.settings.hostCapture == HostCapture::Always,
          "a capture mode chosen after the change is kept");
}

// a hit that was quantized forward must not sound a second time in the same pass
void testNoDoubleAfterRecord()
{
    auto s = baseSnapshot();
    s.loopTicks = kTicksPerBar;
    s.bpm = 120.0;
    Rig r(s);
    r.e.setRecording(true);
    r.e.setInternalPlaying(true, true);
    for (int i = 0; i < 20; ++i) r.block();
    r.e.padDown(0, 1.0f); r.block();
    RecordedHit h;
    CHECK(r.e.popRecordedHit(h) && h.rec, "hit recorded");
    s.events = { { 0, h.tick + 150, 240, 1.0f, h.tick } };
    r.e.publishSnapshot(std::make_unique<EngineSnapshot>(s));
    for (int i = 0; i < 60; ++i) r.block();
    CHECK(r.e.padHits[0].load() == 1, "quantized note is not doubled in the pass it was played");
    for (int i = 0; i < 375; ++i) r.block();
    CHECK(r.e.padHits[0].load() == 2, "... and plays in the next pass");
}

std::shared_ptr<juce::AudioBuffer<float>> sine(double hz, double seconds, double sr)
{
    auto b = std::make_shared<juce::AudioBuffer<float>>(2, (int) (seconds * sr));
    for (int i = 0; i < b->getNumSamples(); ++i)
    {
        const float x = 0.5f * (float) std::sin(juce::MathConstants<double>::twoPi * hz * i / sr);
        b->setSample(0, i, x); b->setSample(1, i, x);
    }
    return b;
}

double estimateHz(const juce::AudioBuffer<float>& b, double sr)
{
    int crossings = 0;
    const float* d = b.getReadPointer(0);
    const int s = b.getNumSamples() / 4, e = b.getNumSamples() * 3 / 4;
    for (int i = s + 1; i < e; ++i) if (d[i - 1] < 0.0f && d[i] >= 0.0f) ++crossings;
    return crossings / ((e - s) / sr);
}

void testRendererSync()
{
    PadRenderJob j;
    j.audio = sine(440.0, 2.0, 44100.0);
    j.sourceRate = 44100.0;
    j.targetRate = 48000.0;
    j.start = 0; j.end = 88200;
    j.fadeInMs = 0; j.fadeOutMs = 0;

    j.sync = SyncMode::Stretch; j.timeRatio = 90.0 / 120.0; j.transpose = 0.0f; // 90 BPM source -> 120 BPM project
    auto a = PadRenderer::render(j);
    CHECK(a != nullptr && std::abs(a->audio.getNumSamples() - 2.0 * 0.75 * 48000.0) < 50, "stretch: duration follows tempo");
    CHECK(std::abs(estimateHz(a->audio, 48000.0) - 440.0) < 8.0, "stretch: pitch unchanged");

    j.timeRatio = 1.0; j.transpose = 3.0f;
    auto b = PadRenderer::render(j);
    CHECK(std::abs(b->audio.getNumSamples() - 96000) < 50, "pitch shift keeps duration");
    CHECK(std::abs(estimateHz(b->audio, 48000.0) - 440.0 * std::pow(2.0, 3.0 / 12.0)) < 10.0, "pitch shift +3 st");

    j.sync = SyncMode::Repitch; j.speed = 2.0;
    auto c = PadRenderer::render(j);
    CHECK(std::abs(c->audio.getNumSamples() - 48000) < 50, "repitch x2: half duration");
    CHECK(std::abs(estimateHz(c->audio, 48000.0) - 880.0) < 10.0, "repitch x2: octave up");
    {
        // long sounds: one segmented render shared by several pads
        const int n = 44100 * 50;
        auto buf = std::make_shared<juce::AudioBuffer<float>>(2, n);
        for (int i = 0; i < n; ++i) for (int ch = 0; ch < 2; ++ch) buf->setSample(ch, i, 0.5f * (float) std::sin(2.0 * juce::MathConstants<double>::pi * 300.0 * i / 44100.0));
        std::map<int, std::unique_ptr<PadSound>> got;
        PadRenderer r;
        r.onRendered = [&](int pad, std::unique_ptr<PadSound> s) { got[pad] = std::move(s); };
        PadRenderJob j; j.audio = buf; j.sourceRate = 44100.0; j.targetRate = 48000.0; j.end = n; j.sync = SyncMode::Off;
        j.pad = 0; r.submit(j);
        j.pad = 1; j.start = 44100 * 5; r.submit(j);
        j.pad = 2; j.end = 44100 * 40; j.reverse = true; r.submit(j);
        r.finish(60000);
        CHECK(!r.isBusy() && got.size() == 3 && got[0]->master == got[1]->master, "long pads share one render");
        double err = 0.0;
        for (int i = 2000; i < 48000 * 49; i += 7) err = std::max(err, std::abs(0.5 * std::sin(2.0 * juce::MathConstants<double>::pi * 300.0 * i / 48000.0) - (double) got[0]->audio.getSample(0, i)));
        CHECK(err < 0.003, "segmented render has no seams (as recorded), error " + juce::String(err, 5));
        CHECK(std::abs(got[1]->audio.getNumSamples() - 48000 * 45) < 3 && got[1]->audio.getSample(0, 1000) == got[0]->audio.getSample(0, 48000 * 5 + 1000), "a pad starts at its place");
        CHECK(std::abs(got[2]->audio.getNumSamples() - 48000 * 35) < 3 && std::abs(got[2]->audio.getSample(0, 5000) - got[0]->audio.getSample(0, 48000 * 40 - 1 - 5000)) < 0.02f, "reversed long pad");
        j = {}; j.audio = buf; j.sourceRate = 44100.0; j.targetRate = 48000.0; j.end = n; j.sync = SyncMode::Stretch; j.timeRatio = 1.2;
        for (float st : { 1.0f, 2.0f, 3.0f }) { j.transpose = st; j.pad = 0; r.submit(j); } // fast changes: only the last one counts
        r.finish(60000);
        const auto& a = got[0]->audio;
        float lo = 1.0f;
        for (int w = 48000; w + 9600 < a.getNumSamples() - 48000; w += 2400) lo = std::min(lo, a.getRMSLevel(0, w, 4800));
        CHECK(std::abs(estimateHz(a, 48000.0) - 300.0 * std::pow(2.0, 3.0 / 12.0)) < 12.0 && std::abs(a.getNumSamples() - 48000 * 60) < 3, "stretched long pad: pitch and length");
        CHECK(lo > 0.2f, "no hole at the seams, lowest RMS " + juce::String(lo, 3));
    }
    {
        auto buf = std::make_shared<juce::AudioBuffer<float>>(2, 44100);
        for (int i = 0; i < 44100; ++i) for (int ch = 0; ch < 2; ++ch) buf->setSample(ch, i, (float) std::sin(2.0 * juce::MathConstants<double>::pi * 5000.0 * i / 44100.0));
        PadRenderJob rj; rj.audio = buf; rj.sourceRate = 44100.0; rj.targetRate = 48000.0; rj.start = 0; rj.end = 44100; rj.sync = SyncMode::Off;
        const auto rs = PadRenderer::render(rj);
        double err = 0.0;
        for (int i = 1000; i < 46000; ++i) err = std::max(err, std::abs((double) rs->audio.getSample(0, i) - std::sin(2.0 * juce::MathConstants<double>::pi * 5000.0 * i / 48000.0)));
        CHECK(err < 0.002, "44.1 -> 48 kHz: exact and without delay, error " + juce::String(err, 5));
    }

    j.sync = SyncMode::Stretch; j.end = 600; j.timeRatio = 1.25; j.transpose = 2.0f; // very short slice
    auto d = PadRenderer::render(j);
    CHECK(d != nullptr && d->audio.getNumSamples() > 0, "short slice still renders");
}

void testPadSpeed()
{
    Project pr;
    auto d = std::make_shared<SourceData>();
    d->id = "s"; d->sampleRate = 48000.0; d->numFrames = 96000;
    d->audio = sine(440.0, 2.0, 48000.0);
    pr.edit("x", [](ProjectState& s)
    {
        s.sources[0].id = "s";
        s.pads[0].assigned = true; s.pads[0].src = 0; s.pads[0].start = 0; s.pads[0].end = 96000;
        s.pads[0].s.speed = 2.0f; s.pads[0].s.fadeInMs = 0; s.pads[0].s.fadeOutMs = 0;
    });
    pr.setSourceData(d);
    PadSyncInfo info;
    auto job = PadRenderer::makeJob(pr, 0, 48000.0, &info);
    auto snd = PadRenderer::render(job);
    CHECK(snd && std::abs(snd->audio.getNumSamples() - 48000) < 50, "speed x2 (STRETCH): half the length");
    CHECK(std::abs(estimateHz(snd->audio, 48000.0) - 440.0) < 8.0, "speed x2 (STRETCH): pitch kept");
    pr.edit("x", [](ProjectState& s) { s.pads[0].s.sync = (int) SyncMode::Repitch; });
    snd = PadRenderer::render(PadRenderer::makeJob(pr, 0, 48000.0));
    CHECK(snd && std::abs(estimateHz(snd->audio, 48000.0) - 880.0) < 10.0, "speed x2 (REPITCH): octave up");
    pr.edit("x", [](ProjectState& s) { s.pads[0].s.sync = (int) SyncMode::Off; s.pads[0].s.speed = 0.5f; });
    snd = PadRenderer::render(PadRenderer::makeJob(pr, 0, 48000.0));
    CHECK(snd && std::abs(snd->audio.getNumSamples() - 192000) < 80, "speed x0.5 (OFF): double length");
    ProjectState back; juce::String err;
    Serialization::fromJson(Serialization::toJson(pr.state()), back, err);
    CHECK(std::abs(back.pads[0].s.speed - 0.5f) < 1e-4f, "speed is saved");
}

void testPadFit()
{
    // the reported case: 12.173 s of a source without a reliable tempo, project at 86 BPM -> exactly 4 bars
    const double sr = 48000.0;
    const int64_t a = 24000, z = a + (int64_t) std::llround(12.173 * sr);
    Project pr;
    auto d = std::make_shared<SourceData>();
    d->id = "s"; d->sampleRate = sr; d->numFrames = (int64_t) (14.0 * sr);
    d->audio = sine(440.0, 14.0, sr);
    pr.edit("x", [&](ProjectState& s)
    {
        s.settings.bpm = 86.0;
        s.sources[0].id = "s";
        auto& p = s.pads[0];
        p.assigned = true; p.src = 0; p.start = a; p.end = z;
        p.s.fitBeats = 16.0; p.s.speed = 3.0f;
    });
    pr.setSourceData(d);
    auto frames = [&](PadSyncInfo* info = nullptr) { const auto s = PadRenderer::render(PadRenderer::makeJob(pr, 0, 44100.0, info)); return s ? s->audio.getNumSamples() : 0; };
    auto hz = [&] { const auto s = PadRenderer::render(PadRenderer::makeJob(pr, 0, 44100.0)); return s ? estimateHz(s->audio, 44100.0) : 0.0; };
    auto want = [](double beats, double bpm) { return beats * 60.0 / bpm * 44100.0; };
    PadSyncInfo info;
    CHECK(std::abs(frames(&info) - want(16, 86)) <= 3, "fit: 12.173 s lasts exactly 4 bars at 86 BPM, source tempo unknown");
    CHECK(info.fitBeats == 16.0 && std::abs(info.outputSeconds * 86.0 / 60.0 - 16.0) < 1e-6 && info.userSpeed == 1.0, "fit: info");
    CHECK(std::abs(hz() - 440.0) < 8.0, "fit (STRETCH): pitch kept");
    pr.edit("x", [](ProjectState& s) { s.settings.bpm = 100.0; s.pads[0].start += 20000; s.sources[0].bpmOverride = 77.0; });
    CHECK(std::abs(frames() - want(16, 100)) <= 3, "fit: the length stays after the tempo, the edges and SRC BPM change");
    pr.edit("x", [](ProjectState& s) { s.pads[0].s.sync = (int) SyncMode::Off; });
    CHECK(std::abs(frames() - want(16, 100)) <= 3, "fit works with SYNC OFF");
    pr.edit("x", [](ProjectState& s) { s.pads[0].s.sync = (int) SyncMode::Repitch; });
    const double ratio = PadRenderer::makeJob(pr, 0, 44100.0).speed;
    CHECK(std::abs(frames() - want(16, 100)) <= 3 && std::abs(hz() - 440.0 * ratio) < 8.0, "fit (REPITCH): the pitch moves with the length");
    pr.edit("x", [](ProjectState& s) { s.pads[0].s.pitch = 5.0f; });
    CHECK(std::abs(frames(&info) - want(16, 100)) <= 3 && std::abs(hz() - 440.0 * ratio * std::pow(2.0, 5.0 / 12.0)) < 12.0, "fit (REPITCH) + PITCH: the length stays");
    CHECK(info.sync == SyncMode::Repitch, "fit: the mode shown is the pad's");
    pr.edit("x", [](ProjectState& s) { s.pads[0].s.sync = -1; s.pads[0].s.pitch = 0; s.pads[0].s.fitBeats = 64.0; });
    CHECK(!PadRenderer::makeJob(pr, 0, 44100.0).shareable(), "fit: a long fitted pad is not cut from a render of the whole source");
    ProjectState back; juce::String err;
    Serialization::fromJson(Serialization::toJson(pr.state()), back, err);
    CHECK(back.pads[0].s.fitBeats == 64.0 && back.pads[1].s.fitBeats == 0.0, "fit is saved");
    CHECK(nearestFitBeats(17.45) == 16.0 && nearestFitBeats(3.1) == 4.0 && nearestFitBeats(0.0) == 4.0, "nearest musical length");
    CHECK(beatsLabel(16) == "4 BARS" && beatsLabel(4) == "1 BAR" && beatsLabel(1) == "1 BEAT" && beatsLabel(0.5) == "1/2 BEAT" && beatsLabel(6) == "6 BEATS", "length labels");
}

void testLiveBridge()
{
    using namespace hpbridge;
    const auto now0 = juce::Time::currentTimeMillis();
    auto sampler = std::make_unique<BridgeSession>(PeerType::Sampler, "test sampler");
    auto hpdg = std::make_unique<BridgeSession>(PeerType::Hpdg, "test hpdg");
    auto tickAll = [&](juce::int64 t) { for (int i = 0; i < 3; ++i) { sampler->tick(t); hpdg->tick(t); } };

    bool seen = false;
    for (const auto& p : sampler->discover()) seen = seen || p.id == hpdg->getInstanceId();
    CHECK(seen, "HPSAMPLER discovers the running HPDG");

    // Connect started on the HPDG side ("Connect to HPSAMPLER")
    hpdg->connectTo(sampler->getInstanceId());
    tickAll(now0);
    CHECK(hpdg->getState() == BridgeConnectionState::Connected && sampler->getState() == BridgeConnectionState::Connected,
          "Connect from HPDG -> both sides Connected (one handshake)");

    // both directions on the same connection
    juce::String gotOnHpdg, gotOnSampler;
    hpdg->onIncoming = [&](const juce::String& schema, const juce::String& json, std::int64_t) { gotOnHpdg = schema + json; return true; };
    sampler->onIncoming = [&](const juce::String& schema, const juce::String& json, std::int64_t) { gotOnSampler = schema + json; return true; };
    const auto rev = sampler->publish(kSamplerContextSchemaV1, "{\"a\":1}");
    hpdg->publish(kDrumGuideSchemaV1, "{\"g\":2}");
    tickAll(now0 + 100);
    CHECK(gotOnHpdg == juce::String(kSamplerContextSchemaV1) + "{\"a\":1}", "sampler context reaches HPDG");
    CHECK(gotOnSampler == juce::String(kDrumGuideSchemaV1) + "{\"g\":2}", "drum guide reaches HPSAMPLER");
    CHECK(sampler->getPartnerAckRevision() == rev, "HPDG acknowledges the context revision");

    // a second sampler cannot steal the HPDG
    auto other = std::make_unique<BridgeSession>(PeerType::Sampler, "other sampler");
    other->connectTo(hpdg->getInstanceId());
    for (int i = 0; i < 3; ++i) { other->tick(now0 + 200); hpdg->tick(now0 + 200); sampler->tick(now0 + 200); }
    CHECK(other->getState() == BridgeConnectionState::Disconnected, "busy HPDG refuses a second sampler");
    CHECK(hpdg->getState() == BridgeConnectionState::Connected && sampler->getState() == BridgeConnectionState::Connected,
          "existing pair untouched");

    // silent partner -> Stale (not Connected)
    hpdg->tick(now0 + 200 + kBridgeAliveMs + 1000);
    CHECK(hpdg->getState() == BridgeConnectionState::Stale, "no heartbeat -> Stale");

    // disconnect from one side shows on the other
    sampler->tick(juce::Time::currentTimeMillis());
    hpdg->tick(juce::Time::currentTimeMillis());
    sampler->disconnect();
    hpdg->tick(juce::Time::currentTimeMillis());
    CHECK(hpdg->getState() == BridgeConnectionState::Disconnected, "partner Disconnect -> Disconnected");

    // connect from HPSAMPLER, then the HPDG instance closes
    sampler->connectTo(hpdg->getInstanceId());
    tickAll(juce::Time::currentTimeMillis());
    CHECK(sampler->getState() == BridgeConnectionState::Connected, "Connect from HPSAMPLER works too");
    const auto file = bridgeSlotFile(PeerType::Hpdg, hpdg->getInstanceId());
    hpdg.reset();
    CHECK(!file.existsAsFile(), "closed instance removes its slot");
    sampler->tick(juce::Time::currentTimeMillis() + 6000); // housekeeping drops the old reader first
    CHECK(sampler->getState() == BridgeConnectionState::Disconnected, "missing closed partner disconnects on the next poll");
    sampler->tick(juce::Time::currentTimeMillis() + kBridgeGiveUpMs + 1000);
    CHECK(sampler->getState() != BridgeConnectionState::Connected, "closed partner is never shown Connected");
}

void testBridgeMappedCleanup()
{
    using namespace hpbridge;
    auto owner = std::make_unique<BridgeSession>(PeerType::Hpdg, "mapped cleanup owner");
    owner->publish(kDrumGuideSchemaV1, "{\"cleanup\":true}");
    const auto file = bridgeSlotFile(PeerType::Hpdg, owner->getInstanceId());
    auto reader = BridgeSlot::openForReading(file);
    CHECK(reader != nullptr, "cleanup: another reader maps the owner's slot");
    if (!reader) return;
    BridgeSession observer(PeerType::Sampler, "cleanup observer");
    BridgeSession otherObserver(PeerType::Sampler, "second cleanup observer");
    observer.discover(); otherObserver.discover(); // discovery caches mappings too, even without connecting
    owner.reset();
    CHECK(!file.existsAsFile(), "cleanup: owner slot disappears while several readers still hold it mapped");
    SlotHeader header {};
    juce::String json;
    CHECK(reader->readPayload(header, json) && header.heartbeatMs == 0 && header.pairTarget == 0 && json == "{\"cleanup\":true}",
          "cleanup: existing readers can safely read the closed marker and last payload after unlink");
    auto live = std::make_unique<BridgeSession>(PeerType::Hpdg, "still alive");
    const auto liveFile = bridgeSlotFile(PeerType::Hpdg, live->getInstanceId());
    bool seesLive = false, seesClosed = false;
    for (const auto& peer : observer.discover())
    { seesLive = seesLive || peer.id == live->getInstanceId(); seesClosed = seesClosed || peer.id == header.instanceId; }
    CHECK(seesLive && !seesClosed && liveFile.existsAsFile(), "cleanup: discovery keeps the live peer and excludes the closed one");
    reader.reset();
    observer.tick(juce::Time::currentTimeMillis() + 6000);
    otherObserver.tick(juce::Time::currentTimeMillis() + 6000);
    CHECK(!file.existsAsFile() && liveFile.existsAsFile(), "cleanup: housekeeping releases closed readers without removing a live slot");
}

int bridgeReaderProcess(int argc, char** argv)
{
    if (argc != 6) return 2;
    const juce::File slot(argv[2]), ready(argv[3]), closed(argv[4]), release(argv[5]);
    auto reader = hpbridge::BridgeSlot::openForReading(slot);
    if (!reader || !ready.replaceWithText("ready")) return 3;
    const auto until = juce::Time::getMillisecondCounter() + 10000u;
    bool observedClose = false;
    while (juce::Time::getMillisecondCounter() < until)
    {
        hpbridge::SlotHeader header {};
        juce::String json;
        if (!observedClose && reader->readPayload(header, json) && header.heartbeatMs == 0)
        {
            if (json != "{\"crossProcess\":true}" || !closed.replaceWithText("closed")) return 4;
            observedClose = true;
        }
        if (release.existsAsFile()) return observedClose ? 0 : 5;
        juce::Thread::sleep(5);
    }
    return 6;
}

void testBridgeCrossProcessCleanup()
{
    using namespace hpbridge;
    auto owner = std::make_unique<BridgeSession>(PeerType::Hpdg, "cross-process cleanup");
    owner->publish(kDrumGuideSchemaV1, "{\"crossProcess\":true}");
    const auto file = bridgeSlotFile(PeerType::Hpdg, owner->getInstanceId());
    juce::TemporaryFile ready(".ready"), closed(".closed"), release(".release");
    juce::ChildProcess child;
    const bool started = child.start({ juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName(),
        "--bridge-reader-test", file.getFullPathName(), ready.getFile().getFullPathName(), closed.getFile().getFullPathName(), release.getFile().getFullPathName() });
    CHECK(started, "cleanup across processes: reader helper started");
    if (!started) return;
    const auto waitFile = [&](const juce::File& marker)
    {
        const auto until = juce::Time::getMillisecondCounter() + 5000u;
        while (!marker.existsAsFile() && child.isRunning() && juce::Time::getMillisecondCounter() < until) juce::Thread::sleep(5);
        return marker.existsAsFile();
    };
    const bool mapped = waitFile(ready.getFile());
    CHECK(mapped, "cleanup across processes: separate process holds the mapping");
    owner.reset();
    CHECK(mapped && !file.existsAsFile(), "cleanup across processes: closing owner unlinks its slot while the other process keeps reading");
    CHECK(waitFile(closed.getFile()) && closed.getFile().loadFileAsString() == "closed", "cleanup across processes: reader observes closed marker and preserved payload");
    release.getFile().replaceWithText("release");
    const bool finished = child.waitForProcessToFinish(2000);
    CHECK(finished && child.getExitCode() == 0, "cleanup across processes: reader exits cleanly");
    if (!finished) { child.kill(); child.waitForProcessToFinish(1000); }
    file.deleteFile(); // clean this unique fixture even when running against the old broken implementation
}

void testSharedBridgeFilesInSync()
{
    // HP Bridge files are shared with HPDG (like HamloLinkProtocol): both copies must stay identical.
    const juce::File mine = juce::File(__FILE__).getParentDirectory().getParentDirectory().getChildFile("HPBridgeCore");
    const auto hpdg = mine.getParentDirectory().getParentDirectory().getChildFile("HPDG/Source/Services/HPBridge");
    if (!hpdg.isDirectory()) { std::cout << "  (HPDG checkout not found - shared-file check skipped)\n"; return; }
    for (auto [a, b] : { std::pair { "include/hpbridge/BridgeTypes.h", "hpbridge/BridgeTypes.h" },
                         std::pair { "include/hpbridge/BridgeValidator.h", "hpbridge/BridgeValidator.h" },
                         std::pair { "include/hpbridge/BridgeSession.h", "hpbridge/BridgeSession.h" },
                         std::pair { "src/BridgeValidator.cpp", "BridgeValidator.cpp" },
                         std::pair { "src/BridgeSession.cpp", "BridgeSession.cpp" } })
        CHECK(mine.getChildFile(a).loadFileAsString() == hpdg.getChildFile(b).loadFileAsString(),
              (juce::String("shared bridge file in sync with HPDG: ") + b).toStdString());
}

void testKeyTranspose()
{
    CHECK(keyTransposeSemitones({ 0, 1 }, { 9, 0 }) == 0, "C major -> A minor = 0 (relative)");
    CHECK(keyTransposeSemitones({ 2, 0 }, { 9, 0 }) == -5, "D minor -> A minor = -5");
    CHECK(keyTransposeSemitones({ 9, 0 }, { 2, 0 }) == 5, "A minor -> D minor = +5");
    CHECK(keyTransposeSemitones({ -1, 0 }, { 2, 0 }) == 0, "unknown key never transposes");
}

std::shared_ptr<SourceData> clickTrack(double bpm, double seconds, double sr)
{
    auto d = std::make_shared<SourceData>();
    d->id = "t"; d->sampleRate = sr;
    auto b = std::make_shared<juce::AudioBuffer<float>>(2, (int) (seconds * sr));
    b->clear();
    const double beat = 60.0 / bpm * sr;
    juce::Random rnd(1);
    for (int k = 0; k * beat < b->getNumSamples(); ++k)
    {
        const int s = (int) (k * beat);
        const float amp = (k % 4 == 0) ? 0.9f : ((k % 2) ? 0.7f : 0.5f);
        for (int i = 0; i < 4000 && s + i < b->getNumSamples(); ++i)
        {
            const float env = std::exp(-(float) i / 600.0f);
            const float x = amp * env * ((k % 2) ? (rnd.nextFloat() * 2 - 1) : (float) std::sin(i * 0.02));
            b->setSample(0, s + i, x); b->setSample(1, s + i, x);
        }
    }
    d->numFrames = b->getNumSamples();
    d->peaks = SourceAnalyzer::computePeaks(*b, 64);
    d->audio = b;
    return d;
}

void testAnalysisAndChop()
{
    auto d = clickTrack(100.0, 12.0, 44100.0);
    SourceAnalyzer::analyse(*d, juce::File(), nullptr);
    CHECK(d->analysis.ready, "analysis completes");
    std::cout << "  click track 100 BPM -> " << d->analysis.summary << " origin " << d->analysis.originSeconds << "\n";
    CHECK(std::abs(d->analysis.bpm - 100.0) < 1.5 || std::abs(d->analysis.bpm - 200.0) < 3.0 || std::abs(d->analysis.bpm - 50.0) < 1.0,
          "tempo of a 100 BPM click track (or octave)");
    CHECK(d->analysis.onsets.size() >= 15, "onsets found on clicks");
    CHECK(d->analysis.atonal, "drum clicks have no key (no false transposition)");

    SourceGrid g { 100.0, 0.0, 44100.0 };
    SpotParams p; p.focus = SpotFocus::Attack; p.maxSpots = 8;
    const auto spots = ChopEngine::findSpots(*d, 0, d->numFrames, p, g);
    CHECK(!spots.empty() && (int) spots.size() <= 8, "find spots returns <= max candidates");
    bool nearOnset = true;
    for (const auto& c : spots) if (std::fmod((double) c.start + 200.0, 26460.0) > 600.0) nearOnset = false;
    CHECK(nearOnset, "attack spots start at the clicks");

    const auto sl = ChopEngine::beatSlicer(*d, 0, 8, 1.0, g);
    CHECK(sl.size() == 8 && std::abs((double) (sl[1].start - sl[0].start) - 26460.0) < 2.0, "beat slicer: 1 beat each");
    {
        const auto s15 = ChopEngine::beatSlicer(*d, 0, 3, 1.5, g);
        CHECK(s15.size() == 3 && std::abs((double) (s15[1].start - s15[0].start) - 39690.0) < 2.0, "beat slicer: 1.5 beats each");
        const auto s15b = ChopEngine::beatSlicer(*d, 26460, 2, 1.5, g); // from beat 2: starts on beat 2, not on 1.5
        CHECK(!s15b.empty() && std::abs((double) s15b[0].start - 26460.0) < 2.0, "beat slicer: 1.5 beats starts on the beat");
        const auto s2b = ChopEngine::beatSlicer(*d, 4 * 26460 + 100, 1, 8.0, g); // from bar 2: starts on bar 2
        CHECK(!s2b.empty() && std::abs((double) s2b[0].start - 4 * 26460.0) < 2.0
              && std::abs((double) (s2b[0].end - s2b[0].start) - 8 * 26460.0) < 2.0, "beat slicer: 2 bars starts on the bar");
    }
    const auto rg = ChopEngine::equalRegions(1000, 9000, 4);
    CHECK(rg.size() == 4 && rg[0].start == 1000 && rg[3].end == 9000, "equal regions cover the selection");
    {
        Engine e; e.prepare(48000.0, 512);
        auto snap = std::make_unique<EngineSnapshot>();
        snap->pads[0].assigned = true;
        e.publishSnapshot(std::move(snap));
        auto snd = std::make_unique<PadSound>();
        snd->audio.setSize(2, 1000);
        for (int c = 0; c < 2; ++c) juce::FloatVectorOperations::fill(snd->audio.getWritePointer(c), 0.5f, 1000);
        snd->fadeIn = 400; snd->fadeOut = 200;
        e.publishPadSound(0, std::move(snd));
        e.padDown(0, 1.0f, 0);
        juce::AudioBuffer<float> b1(2, 512), b2(2, 512); juce::MidiBuffer mb; HostTransport h;
        b1.clear(); b2.clear();
        e.process(b1, mb, h); e.process(b2, mb, h);
        const float mid = b1.getSample(0, 450);
        CHECK(mid > 0.1f && std::abs(b1.getSample(0, 200) / mid - 0.5f) < 0.02f && std::abs(b2.getSample(0, 900 - 512) / mid - 0.5f) < 0.02f,
              "shared render: the voice fades in and out");
    }
    double beats = 0;
    const auto eg = ChopEngine::equalRegionsOnGrid(26460 * 4 - 700, 26460 * 12 + 900, 4, d->numFrames, g, &beats);
    bool onBeat = !eg.empty();
    for (const auto& c : eg) onBeat = onBeat && c.start % 26460 == 0;
    CHECK(onBeat && std::abs(beats - 2.0) < 1e-9, "equal regions on grid: musical length, starts on beats");
    std::vector<ChopCandidate> lc { { 100, 200, 1.0f, "a" }, { 500, 900, 1.0f, "b" } };
    ChopEngine::applyLength(lc, LengthMode::ToEnd, 5000);
    CHECK(lc[0].end == 5000 && lc[1].end == 5000, "length: to the end");
    ChopEngine::applyLength(lc, LengthMode::ToNext, 5000);
    CHECK(lc[0].end == 500 && lc[1].end == 900, "length: to the next chop");
    lc[0].manualEnd = true; lc[0].foundEnd = 150;
    ChopEngine::applyLength(lc, LengthMode::ToEnd, 5000);
    CHECK(lc[0].end == 150, "a dragged end is kept");
    ChopEngine::applyLength(lc, LengthMode::Found, 5000);
    CHECK(lc[1].end == 900, "length: found length comes back");
    CHECK(std::abs(60.0 / ChopEngine::tapPeriod({ 0.0, 0.76, 1.49, 2.26, 3.75, 4.50 }) - 80.0) < 1.0, "tap tempo: jitter and a missed beat");
    CHECK(ChopEngine::tapPeriod({ 0.0, 0.5 }) == 0.0, "tap tempo needs more taps");
    const auto snapped = ChopEngine::snap(*d, 26460 + 500, SnapMode::Grid, g, GridDiv::Quarter, 5000);
    CHECK(std::abs((double) snapped - 26460.0) < 2.0, "grid snap to beat");
}

void testContextFeatures()
{
    Project p;
    auto source = std::make_shared<SourceData>();
    source->id = "context-source"; source->sampleRate = 48000; source->numFrames = 96000;
    auto audio = std::make_shared<juce::AudioBuffer<float>>(2, 96000); audio->clear(); source->audio = audio;
    auto& a = source->analysis;
    a.ready = true; a.featureHop = a.specHop = 4800; a.keyConfidence = 1;
    a.absoluteRms.assign(21, 0.5f); a.onsetCurve.assign(21, 0.8f);
    a.bandRms.assign(21, { 0.4f, 0.2f, 0.1f }); a.chroma.resize(21);
    for (auto& row : a.chroma) row[0] = 1;
    a.bass.push_back({ 0, 2, 36, 0.9f });
    p.setSourceData(source);
    p.mutate([](ProjectState& st)
    {
        st.sources[0].id = "context-source";
        st.settings.patternBars = 1; st.settings.sync = SyncMode::Off;
        auto& pad = st.pads[0]; pad.assigned = true; pad.end = 96000;
        pad.s.pitch = 2; pad.s.fadeInMs = pad.s.fadeOutMs = 0;
        st.events.push_back({ "note", 0, 0, -1, 240, 1, false });
    });
    const auto start = juce::Time::getMillisecondCounterHiRes();
    auto c = BridgeAdapter::buildSamplerContext(p, 1, "test");
    std::cout << "context projection 1 bar: " << juce::Time::getMillisecondCounterHiRes() - start << " ms\n";
    CHECK(c.featureVersion == 1 && c.features.size() == 16 && !c.audioReference, "metadata context has a full grid and no audio path");
    CHECK(c.features[4].energy > 0.8f && c.features[4].chroma[2] > 0.99f, "context follows pitch and energy");
    CHECK(c.features[4].bassMidi == 38 && c.features[4].bassConfidence > 0.5f, "measured bass follows pad transpose");
    hpbridge::SamplerContextSnapshot parsed;
    CHECK(hpbridge::BridgeValidator::fromJson(hpbridge::BridgeValidator::toJson(c), parsed).ok
        && parsed.features[4].bassMidi == 38, "numeric context round trips");
    auto malformed = c; malformed.features[0].confidence = std::numeric_limits<float>::quiet_NaN();
    CHECK(!hpbridge::BridgeValidator::validate(malformed).ok, "non-finite features rejected");
    malformed = c; malformed.features.pop_back();
    CHECK(!hpbridge::BridgeValidator::validate(malformed).ok, "incomplete grid rejected");
    c.featureVersion = 0; c.features.clear();
    CHECK(hpbridge::BridgeValidator::fromJson(hpbridge::BridgeValidator::toJson(c), parsed).ok
        && parsed.featureVersion == 0, "legacy metadata accepted");
    for (size_t i = 10; i < a.chroma.size(); ++i) { a.chroma[i] = {}; a.chroma[i][7] = 1; }
    p.mutate([](ProjectState& st) { st.pads[0].s.reverse = true; st.pads[0].s.pitch = 0; });
    c = BridgeAdapter::buildSamplerContext(p, 2, "test");
    CHECK(c.features[0].chroma[7] > 0.99f && c.features[12].chroma[0] > 0.99f, "reverse maps the source feature timeline");
    p.mutate([](ProjectState& st) { st.pads[0].s.reverse = false; st.pads[0].s.speed = 2; });
    c = BridgeAdapter::buildSamplerContext(p, 2, "test");
    CHECK(c.features[6].chroma[7] > 0.99f && c.features[12].energy == 0, "speed maps features and audible duration");
    p.mutate([](ProjectState& st) { st.pads[0].s.speed = 1; });
    p.mutate([](ProjectState& st) { st.pads[0].s.playMode = (int) PlayMode::Gate; st.pads[0].s.releaseMs = 1; });
    c = BridgeAdapter::buildSamplerContext(p, 2, "test");
    CHECK(c.features[8].energy == 0 && c.features[8].bassMidi == -1, "gate release removes later energy and bass");
    p.mutate([](ProjectState& st) { st.events.clear(); });
    c = BridgeAdapter::buildSamplerContext(p, 3, "test");
    CHECK(std::all_of(c.features.begin(), c.features.end(), [](const auto& f) { return f.energy == 0 && f.bassMidi == -1; }),
        "empty MAIN clears the numeric grid");
    c.patternBars = 64; c.features.resize(1024);
    CHECK(hpbridge::BridgeValidator::toJson(c).getNumBytesAsUTF8() < hpbridge::kSlotPayloadBytes, "64-bar feature grid fits bridge slot");
    p.mutate([](ProjectState& st)
    {
        st.settings.patternBars = 16; st.settings.bpm = 90;
        st.pads[0].s.playMode = (int) PlayMode::OneShot;
        for (int i = 0; i < 256; ++i) st.events.push_back({ newId(), 0, i * (kPPQ / 4), -1, 240, 0.8f, false });
    });
    const auto busyStart = juce::Time::getMillisecondCounterHiRes();
    c = BridgeAdapter::buildSamplerContext(p, 4, "test");
    std::cout << "context projection 16 bars / 256 notes: " << juce::Time::getMillisecondCounterHiRes() - busyStart
        << " ms, " << hpbridge::BridgeValidator::toJson(c).getNumBytesAsUTF8() << " bytes\n";
    CHECK(c.features.size() == 256 && hpbridge::BridgeValidator::validate(c).ok, "busy arrangement context validates");
}

void testPersistenceAndBridge()
{
    Project pr;
    pr.edit("setup", [](ProjectState& s)
    {
        s.sources[0].id = "src-a"; s.sources[0].name = "Piano"; s.sources[0].filePath = "C:/x/piano.wav"; s.sources[0].bpmOverride = 92.0;
        s.pads[5].assigned = true; s.pads[5].src = 0; s.pads[5].start = 100; s.pads[5].end = 5000;
        s.pads[5].s.chokeGroup = 3; s.pads[5].s.playMode = (int) PlayMode::Gate; s.pads[5].s.pitch = -2.0f;
        s.events.push_back({ "e1", 5, 480, 470, 240, 0.8f });
        s.settings.bpm = 88.0; s.settings.key = { 2, 0 }; s.settings.mono = MonoMode::PerSource;
    });
    const auto json = Serialization::toJson(pr.state());
    ProjectState back;
    juce::String err;
    CHECK(Serialization::fromJson(json, back, err), "project JSON parses");
    CHECK(back.pads[5].assigned && back.pads[5].s.chokeGroup == 3 && back.pads[5].s.playMode == (int) PlayMode::Gate, "pad settings restore");
    CHECK(back.events.size() == 1 && back.events[0].rawTick == 470, "recorded raw timing restores");
    CHECK(back.settings.key.root == 2 && back.settings.mono == MonoMode::PerSource && back.sources[0].bpmOverride == 92.0, "settings restore");

    // lane low / high cut: saved, and an old one-knob filter becomes the matching cut
    {
        ProjectState cut = pr.state();
        cut.sources[0].lowCutHz = 150.0f; cut.sources[0].highCutHz = 6000.0f;
        ProjectState b2;
        CHECK(Serialization::fromJson(Serialization::toJson(cut), b2, err)
              && std::abs(b2.sources[0].lowCutHz - 150.0f) < 0.01f && std::abs(b2.sources[0].highCutHz - 6000.0f) < 0.01f, "lane cuts restore");
        auto old = juce::JSON::parse(Serialization::toJson(pr.state()));
        if (auto* srcs = old["sources"].getArray())
            if (auto* o = (*srcs)[0].getDynamicObject())
            {
                o->removeProperty("lowCutHz"); o->removeProperty("highCutHz");
                o->setProperty("filter", -0.5f); // the old knob half way to low-pass
            }
        ProjectState b3;
        float hp = 0, lp = 0;
        filterKnobToHz(-0.5f, hp, lp);
        CHECK(Serialization::fromJson(juce::JSON::toString(old), b3, err) && std::abs(b3.sources[0].highCutHz - lp) < 1.0f
              && b3.sources[0].lowCutHz <= 20.5f, "old FILTER knob becomes the high cut");
    }

    pr.undo();
    CHECK(!pr.state().pads[5].assigned, "undo reverts the edit");
    pr.redo();
    CHECK(pr.state().pads[5].assigned, "redo re-applies");

    const auto ctx = BridgeAdapter::buildSamplerContext(pr, 3, "inst-1");
    CHECK(hpbridge::BridgeValidator::validate(ctx).ok, "sampler context validates");
    hpbridge::SamplerContextSnapshot parsed;
    CHECK(hpbridge::BridgeValidator::fromJson(hpbridge::BridgeValidator::toJson(ctx), parsed).ok, "sampler context JSON roundtrip");

    const auto midi = Serialization::patternToMidi(pr.state());
    CHECK(midi.getNumTracks() == 1, "MIDI export has a track");
}
} // namespace

// SRC MIDI: only the stems you hear, bar grid on the source's beat 1, project-key transpose.
void testStemMidi()
{
    SourceNotes n;
    n.bassLine = { { 0.5, 0.9, 40, 1.0f }, { 1.0, 1.4, 43, 0.5f } }; // 120 BPM: beat 1 and beat 2
    n.vox = { { 0.75, 1.25, 64, 0.8f } };
    SourceSlot s;
    auto notesOf = [](const juce::MidiFile& f, int track)
    {
        std::vector<std::pair<int, int>> out; // tick, note
        const auto* t = f.getTrack(track);
        for (int i = 0; t != nullptr && i < t->getNumEvents(); ++i)
            if (t->getEventPointer(i)->message.isNoteOn()) out.push_back({ (int) t->getEventPointer(i)->message.getTimeStamp(), t->getEventPointer(i)->message.getNoteNumber() });
        return out;
    };
    StemMidi m;
    CHECK(stemNotesToMidi(s, n, 120.0, 0.5, 0, m) && m.file.getNumTracks() == 3 && m.stems.joinIntoString(" ") == "BASS VOX",
          "stem MIDI: all heard -> tempo track + BASS + VOX (INST has no notes)");
    const auto bass = notesOf(m.file, 1);
    CHECK(bass.size() == 2 && bass[0] == std::make_pair(0, 40) && bass[1] == std::make_pair(kPPQ, 43), "stem MIDI: beat 1 = tick 0, in beats of the source");
    CHECK(notesOf(m.file, 2).size() == 1 && notesOf(m.file, 2)[0].first == kPPQ / 2, "stem MIDI: VOX on its own track");

    s.stemMute[kStemVox] = true;
    s.stemDb[kStemInst] = kStemMinDb;
    CHECK(stemNotesToMidi(s, n, 120.0, 0.5, 2, m) && m.file.getNumTracks() == 1 && m.stems.joinIntoString(" ") == "BASS",
          "stem MIDI: VOX muted -> only BASS, one track");
    CHECK(notesOf(m.file, 0).size() == 2 && notesOf(m.file, 0)[0].second == 42, "stem MIDI: project key transpose (+2)");
    double tempo = 0;
    for (int i = 0; i < m.file.getTrack(0)->getNumEvents(); ++i)
        if (m.file.getTrack(0)->getEventPointer(i)->message.isTempoMetaEvent()) tempo = 60.0 / m.file.getTrack(0)->getEventPointer(i)->message.getTempoSecondsPerQuarterNote();
    CHECK(std::abs(tempo - 120.0) < 0.01, "stem MIDI: one track carries the tempo");
    CHECK(stemNotesToMidi(s, n, 120.0, 0.5, 0, m, 90.0) && notesOf(m.file, 0)[1].first == kPPQ, "stem MIDI: project tempo keeps the beats");
    for (int i = 0; i < m.file.getTrack(0)->getNumEvents(); ++i)
        if (m.file.getTrack(0)->getEventPointer(i)->message.isTempoMetaEvent()) tempo = 60.0 / m.file.getTrack(0)->getEventPointer(i)->message.getTempoSecondsPerQuarterNote();
    CHECK(std::abs(tempo - 90.0) < 0.01, "stem MIDI: the file plays at the project tempo");

    s.stemDb[kStemBass] = -12.0f; // quieter but heard
    CHECK(stemNotesToMidi(s, n, 120.0, 0.5, 0, m) && m.stems.joinIntoString(" ") == "BASS", "stem MIDI: a quieter stem still counts");
    s.stemMute[kStemBass] = true;
    CHECK(!stemNotesToMidi(s, n, 120.0, 0.5, 0, m), "stem MIDI: only DRUMS heard -> nothing");
    s.stemsOn = false; // A/B: the original plays
    CHECK(stemNotesToMidi(s, n, 120.0, 0.5, 0, m) && m.stems.size() == 2, "stem MIDI: A/B off = every stem is heard");
    CHECK(!stemNotesToMidi(s, n, 0.0, 0.5, 0, m), "stem MIDI: no tempo -> nothing");

    SourceNotes pickup; // a note before beat 1 moves the start one bar earlier
    pickup.bassLine = { { 0.25, 0.4, 40, 1.0f }, { 0.5, 0.9, 41, 1.0f } };
    SourceSlot all;
    CHECK(stemNotesToMidi(all, pickup, 120.0, 0.5, 0, m) && notesOf(m.file, 0).size() == 2 && notesOf(m.file, 0)[1].first == 4 * kPPQ
          && notesOf(m.file, 0)[0].first == 4 * kPPQ - kPPQ / 2, "stem MIDI: pickup -> one bar earlier, beat 1 stays on a bar");
}

void testPatternMidi()
{
    Project project;
    auto data = std::make_shared<SourceData>();
    data->id = "melody"; data->sampleRate = 48000; data->numFrames = 96000;
    auto audio = std::make_shared<juce::AudioBuffer<float>>(2, 96000);
    audio->clear(); data->audio = audio;
    data->analysis.ready = true; data->analysis.bpm = 120; data->analysis.bpmConfidence = 1;
    auto notes = std::make_shared<SourceNotes>();
    notes->inst = { { 0, 0.5, 60, 1 }, { 0.5, 1, 62, 1 }, { 1, 1.5, 64, 1 }, { 1.5, 2, 65, 1 } };
    notes->bassLine = { { 0, 2, 40, 1 } };
    notes->vox = { { 0.25, 0.75, 72, 1 } };
    data->notes = notes;
    project.setSourceData(data);
    project.edit("Arrange", [](ProjectState& st)
    {
        st.settings.bpm = 120; st.settings.patternBars = 2; st.settings.sync = SyncMode::Off;
        st.sources[0].id = "melody"; st.sources[0].stemMute[kStemBass] = st.sources[0].stemMute[kStemVox] = true;
        st.sources[0].bpmOverride = 120;
        st.pads[0].assigned = st.pads[1].assigned = true;
        st.pads[0].start = 48000; st.pads[0].end = 96000;
        st.pads[1].start = 0; st.pads[1].end = 48000;
        st.events = { { "a", 0, 0, -1, 240, 1 }, { "b", 1, 1920, -1, 240, 1 } };
    });
    const auto base = project.state();
    struct MidiNote { int pitch; int64_t on, off; int velocity; };
    const auto midiNotes = [](const juce::MidiFile& file)
    {
        std::vector<MidiNote> result;
        for (int t = 0; t < file.getNumTracks(); ++t)
            for (const auto* e : *file.getTrack(t))
                if (e->message.isNoteOn() && e->noteOffObject != nullptr)
                    result.push_back({ e->message.getNoteNumber(), (int64_t) std::llround(e->message.getTimeStamp()),
                                       (int64_t) std::llround(e->noteOffObject->message.getTimeStamp()), e->message.getVelocity() });
        std::stable_sort(result.begin(), result.end(), [](const MidiNote& a, const MidiNote& b) { return a.on < b.on; });
        return result;
    };
    StemMidi midi;
    juce::String error;
    const auto render = [&] { const bool ok = patternMelodyToMidi(project, midi, error); CHECK(ok, error.toStdString()); return midiNotes(midi.file); };
    const auto reset = [&] { project.replaceState(base, true); };
    auto result = render();
    CHECK(result.size() == 4 && result[0].pitch == 64 && result[1].pitch == 65 && result[2].pitch == 60 && result[3].pitch == 62,
          "MAIN melody: actual pitches follow the rearranged chunks, not pad numbers or original source order");
    CHECK(result.size() == 4 && result[0].on == 0 && result[0].off == 960 && result[2].on == 1920 && result[3].off == 3840,
          "MAIN melody: chunk-relative timing placed at each MAIN event; OneShot ignores trigger length");
    CHECK(midi.file.getTimeFormat() == kPPQ && midi.file.getLastTimestamp() == 7680 && midi.stems.joinIntoString(" ") == "INST",
          "MAIN melody: correct PPQ, only audible stems, full pattern length including final rests");
    juce::MemoryOutputStream bytes;
    CHECK(midi.file.writeTo(bytes), "MAIN melody: MIDI serialises");
    juce::MemoryInputStream input(bytes.getData(), bytes.getDataSize(), false);
    juce::MidiFile readBack;
    CHECK(readBack.readFrom(input) && midiNotes(readBack).size() == 4 && readBack.getLastTimestamp() == 7680,
          "MAIN melody: standard MIDI round trip preserves pitches and eight-beat loop");

    project.mutate([](ProjectState& st) { st.pads[0].s.reverse = true; });
    result = render();
    CHECK(result.size() == 4 && result[0].pitch == 65 && result[1].pitch == 64, "MAIN melody: reversed pad reverses its musical notes");
    reset(); project.mutate([](ProjectState& st) { st.pads[0].s.speed = 2; st.pads[0].s.pitch = 12; st.settings.pitch = -2; });
    result = render();
    CHECK(result.size() == 4 && result[0].pitch == 74 && result[0].off == 480 && result[1].on == 480 && result[1].off == 960,
          "MAIN melody: pad speed, pad pitch and master pitch");
    reset(); project.mutate([](ProjectState& st)
    { st.settings.sync = SyncMode::Repitch; st.pads[0].s.speed = 2; });
    result = render();
    CHECK(result.size() == 4 && result[0].pitch == 76 && result[1].on == 480, "MAIN melody: repitch changes both pitch and duration");
    reset(); project.mutate([](ProjectState& st)
    {
        st.settings.sync = SyncMode::Stretch; st.settings.bpm = 60; st.settings.key = { 2, 0 };
        st.sources[0].keyOverrideRoot = 0; st.sources[0].keyOverrideMode = 0;
    });
    result = render();
    CHECK(result.size() == 4 && result[0].pitch == 66 && result[0].off == 960, "MAIN melody: stretch keeps source beats and follows the project key");
    reset(); project.mutate([](ProjectState& st) { st.events.resize(1); st.pads[0].s.playMode = (int) PlayMode::Gate; });
    result = render();
    CHECK(result.size() == 1 && result[0].pitch == 64 && result[0].off == 240, "MAIN melody: GATE clips held notes and excludes later notes");
    reset(); project.mutate([](ProjectState& st)
    { st.pads[0].s.chokeGroup = st.pads[1].s.chokeGroup = 1; st.events[1].tick = 480; });
    result = render();
    CHECK(result.size() == 3 && result[0].off == 480 && result[1].on == 480 && result[1].pitch == 60,
          "MAIN melody: another pad in the cut group ends the first chunk");
    reset(); project.mutate([](ProjectState& st)
    { st.settings.mono = MonoMode::PerSource; st.events[1].tick = 480; });
    result = render();
    CHECK(result.size() == 3 && result[0].off == 480, "MAIN melody: per-source mono clips the old pad");
    reset(); project.mutate([](ProjectState& st)
    {
        st.pads[0].s.playMode = (int) PlayMode::Toggle; st.pads[0].s.loop = true;
        st.events[1].pad = 0; st.events[1].tick = 4000;
    });
    result = render();
    CHECK(result.size() == 5 && result.back().on == 3840 && result.back().off == 4000,
          "MAIN melody: looped toggle repeats notes until its stop trigger");
    reset(); project.mutate([](ProjectState& st)
    {
        st.events.resize(1); st.events[0].length = 3000;
        st.pads[0].s.playMode = (int) PlayMode::Gate; st.pads[0].s.loop = true;
    });
    result = render();
    CHECK(result.size() == 4 && result.back().on == 2880 && result.back().off == 3000, "MAIN melody: a gated loop repeats only while held");
    reset(); project.mutate([](ProjectState& st) { st.events.resize(1); st.pads[0].s.loop = true; });
    CHECK(render().size() == 2, "MAIN melody: OneShot + loop still plays once");
    reset(); project.mutate([](ProjectState& st) { st.events[1].pad = 0; st.events[1].tick = 480; });
    result = render();
    CHECK(result.size() == 3 && result[0].off == 480 && result[1].on == 480, "MAIN melody: retrigger ends the previous voice");
    project.mutate([](ProjectState& st) { st.pads[0].s.repeat = RepeatMode::Layer; });
    result = render();
    CHECK(result.size() == 2 && result[0].on == 0 && result[0].off == 1440 && result[1].on == 960 && result[1].off == 2400,
          "MAIN melody: overlapping copies of the same pitch merge without premature MIDI note-offs");
    reset(); project.mutate([](ProjectState& st)
    { st.events.resize(1); st.events[0].tick = 240; st.events[0].velocity = 0.5f; st.settings.swing = 0.6f; });
    result = render();
    CHECK(result.size() == 2 && result[0].on == 336 && result[0].velocity == 64, "MAIN melody: swing and played velocity");
    reset(); project.mutate([](ProjectState& st) { st.events.resize(1); st.events[0].tick = 7200; });
    result = render();
    CHECK(result.size() == 1 && result[0].on == 7200 && result[0].off == 7680, "MAIN melody: no notes spill past the pattern end");
    reset(); project.mutate([](ProjectState& st) { st.sources[0].stemMute.fill(false); });
    result = render();
    CHECK(midi.stems.joinIntoString(" ") == "BASS VOX INST" && midi.file.getNumTracks() == 4,
          "MAIN melody: bass, voice and instrumental have separate named tracks plus tempo");
    reset(); project.mutate([](ProjectState& st) { st.events[0].muted = true; });
    result = render();
    CHECK(result.size() == 2 && result[0].on == 1920 && result[0].pitch == 60, "MAIN melody: muted events omitted");
    reset(); project.mutate([](ProjectState& st) { st.sources[0].stemMute.fill(true); });
    CHECK(!patternMelodyToMidi(project, midi, error) && error.isNotEmpty(), "MAIN melody: silent stems do not produce pad-trigger fallback");
    project.mutate([](ProjectState& st) { st.sources[0].stemsOn = false; });
    render();
    CHECK(midi.stems.size() == 3, "MAIN melody: A/B original restores every audible stem");
    reset();
    auto chordData = std::make_shared<SourceData>(*data);
    auto chordNotes = std::make_shared<SourceNotes>(*notes);
    chordNotes->inst.push_back({ 1, 1.5, 67, 1 }); chordData->notes = chordNotes;
    project.setSourceData(chordData);
    result = render();
    CHECK(result.size() == 5 && result[0].on == 0 && result[1].on == 0 && result[0].pitch != result[1].pitch,
          "MAIN melody: instrumental chords remain polyphonic");
    project.setSourceData(data);
    project.mutate([](ProjectState& st) { st.pads[0].s.fine = 60; });
    result = render();
    CHECK(result.size() == 4 && result[0].pitch == 65, "MAIN melody: fine pitch rounds to the nearest MIDI semitone");
    reset(); project.mutate([](ProjectState& st) { st.sources[0].gainDb = -60; });
    CHECK(!patternMelodyToMidi(project, midi, error), "MAIN melody: an inaudible source lane exports no notes");
    reset();
    auto noNotes = std::make_shared<SourceData>(*data); noNotes->notes = nullptr; project.setSourceData(noNotes);
    CHECK(!patternMelodyToMidi(project, midi, error) && error.contains("split into stems"), "MAIN melody: missing transcription gives an actionable error");
}

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    if (argc > 1 && juce::String(argv[1]) == "--bridge-reader-test") return bridgeReaderProcess(argc, argv);
    if (argc > 1 && juce::String(argv[1]) == "--bridge-only")
    {
        testLiveBridge(); testBridgeMappedCleanup(); testBridgeCrossProcessCleanup(); testSharedBridgeFilesInSync();
        std::cout << checks - failures << "/" << checks << " bridge checks passed\n";
        return failures ? 1 : 0;
    }
    if (argc > 1 && juce::String(argv[1]) == "--pattern-midi-only")
    {
        testPatternMidi();
        std::cout << checks - failures << "/" << checks << " MAIN melody MIDI checks passed\n";
        return failures ? 1 : 0;
    }
    if (argc > 1 && juce::String(argv[1]) == "--e2e-hpdg") // live check against a running HPDG (separate process)
    {
        using namespace hpbridge;
        BridgeSession s(PeerType::Sampler, "HPSAMPLER e2e test");
        std::vector<BridgePeer> peers;
        for (int i = 0; i < 50 && peers.empty(); ++i) { peers = s.discover(); juce::Thread::sleep(100); }
        if (peers.empty()) { std::cout << "no HPDG found\n"; return 2; }
        std::cout << "found " << peers.front().label() << " bpm " << peers.front().bpm << "\n";
        juce::String guideJson;
        s.onIncoming = [&](const juce::String& schema, const juce::String& json, std::int64_t rev)
        {
            DrumGuideSnapshot g;
            const auto r = BridgeValidator::fromJson(json, g);
            std::cout << "received " << schema << " rev " << rev << ": " << (r.ok ? "valid" : ("INVALID " + r.error).toStdString())
                      << ", " << g.drumEvents.size() << " drum events, " << g.transport.loopBars << " bars, " << g.transport.bpm << " BPM\n";
            guideJson = json;
            return r.ok;
        };
        // HPDG pairs by itself with the only free HPSAMPLER: wait for it instead of connecting from here
        for (int i = 0; i < 100 && s.getState() != BridgeConnectionState::Connected; ++i)
        {
            s.tick(juce::Time::currentTimeMillis());
            if (i % 10 == 0)
            {
                std::cout << "  t=" << i / 10 << "s state=" << s.getStatusText();
                for (const auto& p : s.discover()) std::cout << " | peer " << p.label() << (p.busy ? " busy" : " free") << (p.alive ? "" : " dead");
                int samplers = 0;
                for (const auto& f : bridgeDirectory().findChildFiles(juce::File::findFiles, false, "hpsampler-*.slot")) { juce::ignoreUnused(f); ++samplers; }
                std::cout << " | sampler slots " << samplers << "\n";
            }
            juce::Thread::sleep(100);
        }
        std::cout << (s.getState() == BridgeConnectionState::Connected ? "HPDG connected by itself (auto-connect)\n"
                                                                       : "HPDG did not auto-connect, connecting from the sampler\n");
        if (s.getState() != BridgeConnectionState::Connected) s.connectTo(peers.front().id);
        SamplerContextSnapshot ctx;
        {   // a real rendered loop next to the slots, as HPSAMPLER writes it
            const auto dir = bridgeDirectory().getChildFile("audio").getChildFile("e2e");
            dir.createDirectory();
            const auto wav = dir.getChildFile("HPSAMPLER main 92 BPM A min r1.wav");
            juce::AudioBuffer<float> b(2, (int) (48000 * 60.0 / 92.0 * 8));
            b.clear();
            for (int beat = 0; beat < 8; ++beat)
                for (int i = 0; i < 3000; ++i)
                {
                    const float x = 0.8f * std::exp(-i / 500.0f) * (float) std::sin(i * 0.05);
                    b.setSample(0, (int) (beat * 48000 * 60.0 / 92.0) + i, x);
                    b.setSample(1, (int) (beat * 48000 * 60.0 / 92.0) + i, x);
                }
            wav.deleteFile();
            if (auto os = std::unique_ptr<juce::FileOutputStream>(wav.createOutputStream()))
            {
                juce::WavAudioFormat fmt;
                if (auto w = std::unique_ptr<juce::AudioFormatWriter>(fmt.createWriterFor(os.get(), 48000.0, 2, 24, {}, 0)))
                {
                    os.release();
                    w->writeFromAudioSampleBuffer(b, 0, b.getNumSamples());
                }
            }
            ctx.audioReference = wav.getFullPathName();
        }
        ctx.projectId = ctx.samplerInstanceId = "e2e";
        ctx.transport.bpm = 92.0;
        ctx.key.tonicPitchClass = 9; ctx.key.mode = "minor"; ctx.key.confidence = 1.0f;
        ctx.patternBars = 2;
        ctx.patternEvents.push_back({ 0, 480, "A01", "s1", "src1", 0.9f, {} });
        std::int64_t sent = 0;
        for (int i = 0; i < 100; ++i)
        {
            s.tick(juce::Time::currentTimeMillis());
            if (s.getState() == BridgeConnectionState::Connected && sent == 0)
            {
                std::cout << "Connected to " << s.getPartner().label() << "\n";
                sent = s.publish(kSamplerContextSchemaV1, BridgeValidator::toJson(ctx));
            }
            if (sent > 0 && s.getPartnerAckRevision() == sent && guideJson.isNotEmpty()) break;
            juce::Thread::sleep(100);
        }
        std::cout << "state: " << s.getStatusText() << "; HPDG acknowledged context rev " << s.getPartnerAckRevision() << " of " << sent << "\n";
        // HPDG follows the sampler tempo by default: its published BPM should become 92 (or its Tempo-Mode octave)
        for (int i = 0; i < 40 && std::abs(s.getPartner().bpm - 92.0f) > 0.5f && std::abs(s.getPartner().bpm - 184.0f) > 0.5f; ++i)
        {
            s.tick(juce::Time::currentTimeMillis());
            juce::Thread::sleep(100);
        }
        std::cout << "HPDG tempo after the context: " << s.getPartner().bpm << " BPM\n";
        const bool ok = s.getState() == BridgeConnectionState::Connected && s.getPartnerAckRevision() == sent && guideJson.isNotEmpty();
        s.disconnect();
        return ok ? 0 : 1;
    }
    if (argc > 1) // manual check: HPSAMPLER_Tests.exe file.wav ... prints the analysis
    {
        for (int i = 1; i < argc; ++i)
        {
            const juce::File f(juce::String::fromUTF8(argv[i]));
            juce::String err;
            auto d = SourceAnalyzer::decode(f, "x", err);
            if (!d) { std::cout << f.getFileName() << ": " << err << "\n"; continue; }
            const auto t0 = juce::Time::getMillisecondCounterHiRes();
            SourceAnalyzer::analyse(*d, f, nullptr);
            std::cout << f.getFileName() << ": " << d->analysis.summary << "  origin " << d->analysis.originSeconds
                      << " s, onsets " << d->analysis.onsets.size() << ", drum " << d->analysis.drumLikelihood
                      << "  (" << (int) (juce::Time::getMillisecondCounterHiRes() - t0) << " ms)\n";
            SpotParams p;
            const auto spots = ChopEngine::findSpots(*d, 0, d->numFrames, p, { d->analysis.bpm, d->analysis.originSeconds, d->sampleRate });
            std::cout << "   find spots (hybrid): " << spots.size() << "\n";
        }
        return 0;
    }
    testRapidRetrigger();
    testGateOneShot();
    testMidiTokens();
    testChokeAndMono();
    testSequencerAndRecord();
    testPatternLookupAllBlockSizes();
    testTransportPriority();
    testAuditionEdgesKeepPosition();
    testDawNotes();
    testWindowClosed();
    testAuditionMetroAndMarks();
    testCountIn();
    testCountInFromMarker();
    testDawRecordsOnlyWithRec();
    testNoDoubleAfterRecord();
    testRendererSync();
    testKeyTranspose();
    testPadSpeed();
    testPadFit();
    testAnalysisAndChop();
    testPersistenceAndBridge();
    testContextFeatures();
    testLiveBridge();
    testBridgeMappedCleanup();
    testBridgeCrossProcessCleanup();
    testSharedBridgeFilesInSync();
    testStemMidi();
    testPatternMidi();
    std::cout << (checks - failures) << "/" << checks << " checks passed\n";
    return failures == 0 ? 0 : 1;
}
