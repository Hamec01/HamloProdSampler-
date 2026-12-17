#include "app/PluginProcessor.h"

#include "app/PluginEditor.h"
#include "core/Serialization.h"
#include "render/PatternMidi.h"
#include "hpbridge/BridgeValidator.h"
#include "hpbridge/FileSnapshotTransport.h"
#include "hpbridge/HamloLinkReader.h"

namespace hps
{
HPSamplerProcessor::HPSamplerProcessor()
    : juce::AudioProcessor(BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true))
{
    project.onChanged = [this] { onProjectChanged(); };

    loader.onResult = [this](int slot, std::shared_ptr<const SourceData> data, bool analysed)
    {
        if (project.state().sources[(size_t) slot].id != data->id) return; // replaced meanwhile
        if (stems.sourceIdOf(slot).isNotEmpty() && stems.sourceIdOf(slot) != data->id) stems.forget(slot);
        loaderData[(size_t) slot] = data;
        refreshOriginal(slot);
        stemMixApplied[(size_t) slot] = 0;
        project.setSourceData(originalData[(size_t) slot]);
        if (analysed && stems.state(slot) == StemSeparator::State::None && !project.state().sources[(size_t) slot].stemMixIsUnity()
            && stemsCached(slot))
            loadCachedStems(slot); // the project was saved with a stem mix: bring it back
        updateStemMix(slot);
        loading[(size_t) slot] = !analysed;
        if (!analysed) { setStatus("SRC " + juce::String(slot + 1) + ": waveform ready, analysing tempo / key..."); return; }

        const auto& a = data->analysis;
        auto& st = project.state();
        juce::String msg = "SRC " + juce::String(slot + 1) + ": " + a.summary;
        // First tonal source becomes the musical anchor when the project has none yet (explicit,
        // visible, and changeable on the BPM / KEY displays).
        if (st.settings.anchorSrc < 0 && !restoredSlot[(size_t) slot])
        {
            const bool hostTempo = st.settings.followHostTempo && engine.hostBpm.load() > 20.0;
            const double bpm = effectiveSourceBpm(st.sources[(size_t) slot], data.get());
            const auto key = effectiveSourceKey(st.sources[(size_t) slot], data.get());
            if ((bpm > 20.0 && !hostTempo) || (key.known() && !st.settings.key.known()))
            {
                mutateNoUndo([&](ProjectState& s)
                {
                    s.settings.anchorSrc = slot;
                    if (bpm > 20.0 && !hostTempo) s.settings.bpm = std::round(bpm * 10.0) / 10.0;
                    if (key.known() && !s.settings.key.known()) s.settings.key = key;
                });
                msg << "  ->  project anchor: " << (bpm > 20.0 && !hostTempo ? juce::String(bpm, 1) + " BPM " : juce::String())
                    << (key.known() ? key.label() : juce::String()) << " (change on BPM / KEY)";
            }
        }
        setStatus(msg);
    };
    loader.onError = [this](int slot, juce::String error)
    {
        loading[(size_t) slot] = false;
        // a file that cannot be decoded never leaves a half-loaded slot behind
        if (project.sourceDataForSlot(slot) == nullptr && (int) project.padsUsingSource(slot).size() == 0)
            project.mutate([slot](ProjectState& s) { const auto c = s.sources[(size_t) slot].colour; s.sources[(size_t) slot] = SourceSlot {}; s.sources[(size_t) slot].colour = c; });
        setStatus("SRC " + juce::String(slot + 1) + ": " + error);
        listeners.call([](Listener& l) { l.projectChanged(); });
    };
    renderer.onRendered = [this](int pad, std::unique_ptr<PadSound> s)
    {
        if (pad >= kNumPads) // a whole source at the project tempo
        {
            const size_t slot = (size_t) (pad - kNumPads);
            const auto d = project.sourceDataForSlot((int) slot);
            if (s == nullptr || d == nullptr || s->renderKey != fitSubmitted[slot]) return; // outdated
            auto p = std::make_unique<PreviewSource>();
            p->sampleRate = s->sampleRate;
            p->ratio = (double) s->audio.getNumSamples() / (double) d->numFrames;
            if (s->master != nullptr) p->audio = s->master; // shared with the pads
            else p->audio = std::make_shared<juce::AudioBuffer<float>>(std::move(s->audio));
            engine.publishPreviewSource((int) slot, std::move(p));
            fitPublished[slot] = fitSubmitted[slot];
            listeners.call([](Listener& l) { l.projectChanged(); });
            return;
        }
        contextDirty = true; // MAIN sounds different now
        lastProjectChangeMs = juce::Time::getMillisecondCounter();
        soundSeconds[(size_t) pad] = s ? s->audio.getNumSamples() / s->sampleRate : 0.0;
        engine.publishPadSound(pad, std::move(s));
        listeners.call([](Listener& l) { l.statusChanged(); });
    };
    stems.onChanged = [this](int slot) { stemsChanged(slot); };
    session = std::make_unique<hpbridge::BridgeSession>(hpbridge::PeerType::Sampler, "HPSAMPLER");
    session->onStateChanged = [this]
    {
        bridgeStatus = "HP Bridge: " + session->getStatusText();
        if (session->getState() == hpbridge::BridgeConnectionState::Connected) contextDirty = true; // send on connect
        listeners.call([](Listener& l) { l.statusChanged(); });
    };
    session->onIncoming = [this](const juce::String& schema, const juce::String& json, std::int64_t revision)
    {
        if (schema != hpbridge::kDrumGuideSchemaV1) return false;
        hpbridge::DrumGuideSnapshot g;
        const auto r = hpbridge::BridgeValidator::fromJson(json, g);
        if (!r.ok) { setStatus("HPDG guide rejected: " + r.error); return false; }
        if (!followGuide) return true; // acknowledged, but the frozen guide stays
        linkedSlot = juce::File();
        guide = BridgeAdapter::fromDrumGuide(g, "HPDG live");
        bridgeStatus = "HP Bridge: " + session->getStatusText() + "  |  guide rev " + juce::String(revision);
        listeners.call([](Listener& l) { l.projectChanged(); });
        return true;
    };
    bridgeStatus = "HP Bridge: " + session->getStatusText();
    syncEngine();
    startTimerHz(30);
}

HPSamplerProcessor::~HPSamplerProcessor()
{
    stopTimer();
    *alive = false;
    contextPool.removeAllJobs(true, 20000);
    stemMixPool.removeAllJobs(true, 20000);
    session.reset(); // closes the slot: a connected HPDG shows Disconnected
}

bool HPSamplerProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    return out == juce::AudioChannelSet::stereo() || out == juce::AudioChannelSet::mono();
}

void HPSamplerProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    engine.prepare(sampleRate, samplesPerBlock);
    if (std::abs(sampleRate - engineRate) > 0.5)
    {
        engineRate = sampleRate;
        juce::MessageManager::callAsync([this] { submittedKeys.fill(0); syncEngine(); });
    }
}

void HPSamplerProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    HostTransport host;
    if (auto* ph = getPlayHead())
    {
        if (const auto pos = ph->getPosition())
        {
            host.valid = true;
            host.playing = pos->getIsPlaying();
            host.ppq = pos->getPpqPosition().orFallback(0.0);
            host.bpm = pos->getBpm().orFallback(0.0);
            host.recording = pos->getIsRecording();
            if (!pos->getPpqPosition().hasValue()) host.playing = false;
        }
    }
    host.offline = isNonRealtime();
    engine.process(buffer, midi, host);
    midi.clear();
}

juce::AudioProcessorEditor* HPSamplerProcessor::createEditor() { return new HPSamplerEditor(*this); }

// --------------------------------------------------------------------------------------------

void HPSamplerProcessor::setStatus(const juce::String& s)
{
    status = s;
    listeners.call([](Listener& l) { l.statusChanged(); });
}

void HPSamplerProcessor::mutateNoUndo(const std::function<void(ProjectState&)>& fn) { project.mutate(fn); }

void HPSamplerProcessor::onProjectChanged()
{
    ++contextGeneration;
    contextDirty = true;
    lastProjectChangeMs = juce::Time::getMillisecondCounter();
    for (int i = 0; i < kNumSources; ++i) updateStemMix(i); // undo / redo of a stem level lands here too
    syncEngine();
    listeners.call([](Listener& l) { l.projectChanged(); });
}

std::unique_ptr<EngineSnapshot> HPSamplerProcessor::buildSnapshot() const
{
    const auto& st = project.state();
    auto s = std::make_unique<EngineSnapshot>();
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto& p = st.pads[(size_t) i];
        auto& e = s->pads[(size_t) i];
        e.assigned = p.assigned;
        if (!p.assigned) continue;
        e.mode = effectivePlayMode(p, st.settings);
        e.repeat = p.s.repeat;
        e.choke = p.s.chokeGroup;
        e.loop = p.s.loop;
        e.src = p.src;
        const float g = (float) dbToGain(p.s.gainDb);
        e.gainL = g * juce::jmin(1.0f, 1.0f - p.s.pan);
        e.gainR = g * juce::jmin(1.0f, 1.0f + p.s.pan);
        e.attackS = p.s.attackMs * 0.001f;
        e.decayS = p.s.decayMs * 0.001f;
        e.sustain = juce::jlimit(0.0f, 1.0f, p.s.sustain);
        e.releaseS = juce::jmax(0.001f, p.s.releaseMs * 0.001f);
        e.hpHz = p.s.hpHz;
        e.lpHz = p.s.lpHz;
    }
    for (int i = 0; i < kNumSources; ++i)
    {
        const auto& src = st.sources[(size_t) i];
        auto& m = s->sources[(size_t) i];
        const float g = (float) dbToGain(src.gainDb);
        m.gainL = g * juce::jmin(1.0f, 1.0f - src.pan);
        m.gainR = g * juce::jmin(1.0f, 1.0f + src.pan);
        m.hpHz = src.lowCutHz;
        m.lpHz = src.highCutHz;
        if (const auto g = gridForSource(i); g.valid()) { m.beatFrames = g.framesPerBeat(); m.beatOrigin = g.originFrame(); }
    }
    s->mono = st.settings.mono;
    s->loopTicks = (int64_t) st.settings.patternBars * kTicksPerBar;
    for (const auto& ev : st.events)
        if (!ev.muted && ev.tick < s->loopTicks && st.pads[(size_t) ev.pad].assigned)
            s->events.push_back({ ev.pad, ev.tick, ev.length, ev.velocity, ev.rawTick });
    std::sort(s->events.begin(), s->events.end(), [](const auto& a, const auto& b) { return a.tick < b.tick; });
    s->bpm = st.settings.bpm;
    s->swing = st.settings.swing;
    s->metronome = st.settings.metronome;
    s->metroSound = st.settings.metroSound;
    s->metroGain = (float) dbToGain(st.settings.metroDb);
    s->masterGain = (float) dbToGain(st.settings.masterDb);
    s->mainNeedsWindow = st.settings.mainNeedsWindow && wrapperType != wrapperType_Standalone;
    s->hostPlays = st.settings.hostPlays;
    s->hostCapture = st.settings.hostCapture;
    s->hostHidesRecording = hostIsFL;
    return s;
}

void HPSamplerProcessor::syncEngine()
{
    engine.publishSnapshot(buildSnapshot());
    for (int i = 0; i < kNumSources; ++i)
    {
        const auto d = project.sourceDataForSlot(i);
        const void* ptr = d ? d->audio.get() : nullptr;
        auto fit = ui.hearFitted && d ? PadRenderer::makeFitJob(project, i, engineRate) : PadRenderJob {};
        if (fit.audio != nullptr && std::abs(fit.timeRatio - 1.0) < 1e-4 && std::abs(fit.speed - 1.0) < 1e-4 && std::abs(fit.transpose) < 1e-3f)
            fit.audio = nullptr; // nothing to fit
        const uint64_t fitKey = fit.audio ? fit.key() : 0;
        const bool backToOriginal = fitKey == 0 && fitPublished[(size_t) i] != 0;
        if (fitKey == 0) fitSubmitted[(size_t) i] = fitPublished[(size_t) i] = 0;
        else if (fitKey != fitSubmitted[(size_t) i])
        {
            fitSubmitted[(size_t) i] = fitKey;
            renderer.submit(std::move(fit));
        }
        if (ptr != publishedPreview[(size_t) i] || backToOriginal)
        {
            publishedPreview[(size_t) i] = ptr;
            fitPublished[(size_t) i] = 0;
            auto p = std::make_unique<PreviewSource>();
            if (d) { p->audio = d->audio; p->sampleRate = d->sampleRate; }
            engine.publishPreviewSource(i, std::move(p));
        }
    }
    for (int i = 0; i < kNumPads; ++i)
    {
        auto job = PadRenderer::makeJob(project, i, engineRate);
        const uint64_t key = job.audio ? job.key() : 0;
        if (key != submittedKeys[(size_t) i])
        {
            submittedKeys[(size_t) i] = key;
            renderer.submit(std::move(job));
        }
    }
}

void HPSamplerProcessor::timerCallback()
{
    handleRecordedHits();
    if (markPadIndex >= 0 && engine.previewFrame.load() < 0.0) { markSlot = markPadIndex = -1; markCount = 0; } // the pass is over
    engine.collectGarbage();
    const bool daw = engine.hostDriven.load();
    if (dawWasPlaying && !daw) // the DAW stopped: the pass is over
    {
        if (recordArmed) setRecordArmed(false);
        else if (dawGesture) project.endGesture();
        dawGesture = false;
        if (dawRecorded > 0)
            setStatus(juce::String(dawRecorded) + " note(s) recorded from the DAW into MAIN. The same notes in the DAW's piano roll will not sound twice.");
        else if (const int n = captureCount(); n > 0)
            setStatus(juce::String(n) + " note(s) played with the DAW are not in MAIN - CAPTURE writes them there");
        dawRecorded = 0;
        for (auto& t : take) t.open = false;
    }
    if (daw != dawWasPlaying) { dawWasPlaying = daw; listeners.call([](Listener& l) { l.statusChanged(); }); }

    const auto& st = project.state();
    const double hb = engine.hostBpm.load();
    if (st.settings.followHostTempo && hb > 20.0 && std::abs(hb - st.settings.bpm) > 0.005)
        mutateNoUndo([hb](ProjectState& s) { s.settings.bpm = hb; });

    if (session != nullptr)
    {
        session->setBpm((float) st.settings.bpm);
        // debounce: send the MAIN context 400 ms after the last edit, only while connected (no regeneration in HPDG)
        if (autoSyncContext && contextDirty && session->getState() == hpbridge::BridgeConnectionState::Connected
            && juce::Time::getMillisecondCounter() - lastProjectChangeMs > 400)
            sendContextNow();
        if ((guidePoll % 30) == 0) updateBridgeName();
    }

    if (linkedSlot != juce::File() && ++guidePoll >= 30)
    {
        guidePoll = 0;
        hpbridge::DrumGuideSnapshot g;
        const auto r = hpbridge::HamloLinkReader::readDrumGuideFromSlot(linkedSlot, g);
        if (r.ok)
        {
            if (g.revision != guide.revision || !guide.present)
            {
                guide = BridgeAdapter::fromDrumGuide(g, "HPDG live (read-only)");
                bridgeStatus = "HPDG guide linked (read-only) rev " + juce::String(g.revision);
                listeners.call([](Listener& l) { l.projectChanged(); });
            }
        }
        else if (bridgeStatus.startsWith("HPDG guide linked"))
        {
            bridgeStatus = "HPDG guide stale: " + r.error;
            listeners.call([](Listener& l) { l.statusChanged(); });
        }
    }
}

// --------------------------------------------------------------------------------------------
// sources

SourceGrid HPSamplerProcessor::gridForSource(int slot) const
{
    SourceGrid g;
    const auto d = project.sourceDataForSlot(slot);
    if (d == nullptr) return g;
    const auto& s = project.state().sources[(size_t) slot];
    g.bpm = effectiveSourceBpm(s, d.get());
    if (g.bpm <= 20.0 && d->analysis.ready) // a guess is better than no grid: shown as such, never used to stretch
    {
        g.tentative = true;
        g.bpm = d->analysis.bpm > 20.0 ? d->analysis.bpm : project.state().settings.bpm;
    }
    g.origin = effectiveSourceOrigin(s, d.get());
    g.sampleRate = d->sampleRate;
    return g;
}

void HPSamplerProcessor::loadSource(int slot, const juce::File& file)
{
    if (slot < 0 || slot >= kNumSources) return;
    const auto id = newId();
    project.edit("Load SRC " + juce::String(slot + 1), [&](ProjectState& s)
    {
        auto& src = s.sources[(size_t) slot];
        const auto colour = src.colour;
        src = SourceSlot {};
        src.id = id;
        src.name = file.getFileNameWithoutExtension();
        src.filePath = file.getFullPathName();
        src.colour = colour.isTransparent() ? sourceColour(slot) : colour;
        if (s.settings.anchorSrc == slot) s.settings.anchorSrc = -1;
    });
    ui.src[(size_t) slot] = UiState::SrcView {};
    stems.forget(slot);
    loaderData[(size_t) slot] = originalData[(size_t) slot] = nullptr;
    stemMixApplied[(size_t) slot] = 0;
    loading[(size_t) slot] = true;
    restoredSlot[(size_t) slot] = false;
    setStatus("SRC " + juce::String(slot + 1) + ": loading " + file.getFileName() + "...");
    loader.load(slot, file, id);
}

bool HPSamplerProcessor::canCopySource(int from, int to) const
{
    if (from < 0 || from >= kNumSources || to < 0 || to >= kNumSources || from == to) return false;
    const auto& src = project.state().sources[(size_t) from];
    const auto raw = loaderData[(size_t) from];
    const auto heard = project.sourceDataForSlot(from);
    const auto stemState = stems.state(from);
    return !src.empty() && raw != nullptr && raw->id == src.id && raw->audio != nullptr
        && heard != nullptr && heard->audio != nullptr
        && !loading[(size_t) from] && !loading[(size_t) to] && project.state().sources[(size_t) to].empty()
        && stemState != StemSeparator::State::Separating && stemState != StemSeparator::State::Loading;
}

bool HPSamplerProcessor::copySource(int from, int to)
{
    // Recheck at selection time: a menu may stay open while a file is dropped / loaded into its target.
    if (!canCopySource(from, to)) return false;
    auto src = project.state().sources[(size_t) from];
    src.id = newId(); // Project's audio store is keyed by ID: sharing it would couple the two stem mixes.
    src.colour = project.state().sources[(size_t) to].colour;
    auto raw = std::make_shared<SourceData>(*loaderData[(size_t) from]);
    raw->id = src.id;
    auto heard = std::make_shared<SourceData>(*project.sourceDataForSlot(from));
    heard->id = src.id;

    stems.forget(to);
    loaderData[(size_t) to] = originalData[(size_t) to] = std::move(raw);
    stemMixApplied[(size_t) to] = 0;
    restoredSlot[(size_t) to] = true; // copying never changes the project anchor / tempo / key
    ui.src[(size_t) to] = ui.src[(size_t) from];
    stems.copyReady(from, to, src.id);
    refreshOriginal(to);
    project.setSourceData(std::move(heard));
    project.edit("Copy SRC " + juce::String(from + 1) + " to SRC " + juce::String(to + 1), [to, src](ProjectState& s)
    {
        s.sources[(size_t) to] = src;
    });
    if (stems.state(to) != StemSeparator::State::Ready && stemsCached(to)) loadCachedStems(to);
    setStatus("SRC " + juce::String(from + 1) + " copied to SRC " + juce::String(to + 1)
              + ". Stem levels and mutes are independent; ready stems are reused.");
    return true;
}

void HPSamplerProcessor::clearSource(int slot)
{
    stems.forget(slot);
    loaderData[(size_t) slot] = originalData[(size_t) slot] = nullptr; // before the edit: its change handler looks at them
    stemMixApplied[(size_t) slot] = 0;
    project.edit("Clear SRC " + juce::String(slot + 1), [&](ProjectState& s)
    {
        for (int i = 0; i < kNumPads; ++i)
            if (s.pads[(size_t) i].assigned && s.pads[(size_t) i].src == slot) s.pads[(size_t) i] = Pad {};
        s.events.erase(std::remove_if(s.events.begin(), s.events.end(), [&](const PatternEvent& e) { return !s.pads[(size_t) e.pad].assigned; }), s.events.end());
        s.slices.erase(std::remove_if(s.slices.begin(), s.slices.end(), [&](const Slice& x) { return x.src == slot; }), s.slices.end());
        const auto colour = s.sources[(size_t) slot].colour;
        s.sources[(size_t) slot] = SourceSlot {};
        s.sources[(size_t) slot].colour = colour;
        if (s.settings.anchorSrc == slot) s.settings.anchorSrc = -1;
    });
    ui.src[(size_t) slot] = UiState::SrcView {};
    stems.forget(slot);
    loaderData[(size_t) slot] = originalData[(size_t) slot] = nullptr;
    stemMixApplied[(size_t) slot] = 0;
}

void HPSamplerProcessor::refreshOriginal(int slot)
{
    const auto raw = loaderData[(size_t) slot];
    auto& orig = originalData[(size_t) slot];
    if (raw == nullptr) { orig = nullptr; return; }
    const auto set = stems.stems(slot);
    const auto notes = set != nullptr && set->sourceId == raw->id ? set->notes : nullptr;
    if (notes == nullptr) { orig = raw; return; }
    if (orig != nullptr && orig != raw && orig->id == raw->id && orig->notes == notes) return;
    auto d = std::make_shared<SourceData>(*raw);
    d->notes = notes;
    orig = std::move(d);
}

// --------------------------------------------------------------------------------------------
// stems

bool HPSamplerProcessor::stemsCached(int slot) const
{
    const auto d = originalData[(size_t) slot];
    if (d == nullptr) return false;
    return StemSeparator::hasCache(StemSeparator::cacheDirFor(project.state().sources[(size_t) slot], *d));
}

double HPSamplerProcessor::stemEstimateSeconds(int slot) const
{
    const auto d = originalData[(size_t) slot];
    if (d == nullptr || d->sampleRate <= 0) return 0.0;
    const double seconds = (double) d->numFrames / d->sampleRate;
    const int cores = juce::jmax(1, juce::SystemStats::getNumPhysicalCpus() - 1);
    // measured: ~0.6 s per second of audio on 7 cores (HTDemucs, ONNX Runtime, CPU), plus loading the model
    return 5.0 + seconds * 0.6 * 7.0 / (double) cores * (std::abs(d->sampleRate - 44100.0) > 1.0 ? 1.15 : 1.0);
}

void HPSamplerProcessor::startStems(int slot)
{
    const auto d = originalData[(size_t) slot];
    if (d == nullptr) return;
    stems.separate(slot, d, StemSeparator::cacheDirFor(project.state().sources[(size_t) slot], *d));
    setStatus("SRC " + juce::String(slot + 1) + ": splitting into stems (HPStems, background)...");
}

void HPSamplerProcessor::loadCachedStems(int slot)
{
    const auto d = originalData[(size_t) slot];
    if (d == nullptr) return;
    stems.load(slot, d, StemSeparator::cacheDirFor(project.state().sources[(size_t) slot], *d));
}

void HPSamplerProcessor::cancelStems(int slot)
{
    stems.cancel(slot);
    setStatus("SRC " + juce::String(slot + 1) + ": stem split cancelled");
}

void HPSamplerProcessor::deleteStems(int slot)
{
    const auto d = originalData[(size_t) slot];
    stems.forget(slot);
    if (d != nullptr) StemSeparator::cacheDirFor(project.state().sources[(size_t) slot], *d).deleteRecursively();
    refreshOriginal(slot);
    updateStemMix(slot);
    setStatus("SRC " + juce::String(slot + 1) + ": stems deleted, the original is heard");
    listeners.call([](Listener& l) { l.projectChanged(); });
}

uint64_t HPSamplerProcessor::stemMixKey(int slot) const
{
    const auto set = stems.stems(slot);
    const auto orig = originalData[(size_t) slot];
    const auto& src = project.state().sources[(size_t) slot];
    if (set == nullptr || orig == nullptr || set->sourceId != orig->id || src.id != orig->id || src.stemMixIsUnity()) return 0;
    uint64_t h = 1469598103934665603ull;
    auto mix = [&h](uint64_t v) { h ^= v; h *= 1099511628211ull; };
    mix((uint64_t) reinterpret_cast<uintptr_t>(set.get()));
    mix((uint64_t) reinterpret_cast<uintptr_t>(orig.get()));
    for (int k = 0; k < kNumStems; ++k)
    {
        mix((uint64_t) juce::roundToInt(src.stemDb[(size_t) k] * 100.0f) + 100000u);
        mix(src.stemMute[(size_t) k] ? 7u : 3u);
    }
    return h == 0 ? 1 : h;
}

void HPSamplerProcessor::updateStemMix(int slot)
{
    const auto orig = originalData[(size_t) slot];
    if (orig == nullptr) return;
    // the slot was cleared / holds another file (also the moment CLEAR runs): never put the old audio back - that
    // was a change that called this again, for ever (stack overflow on CLEAR of a source)
    if (project.state().sources[(size_t) slot].id != orig->id) return;
    const uint64_t want = stemMixKey(slot);
    if (want == 0 && !stemMixBusy[(size_t) slot])
    {
        stemMixApplied[(size_t) slot] = 0;
        if (project.sourceDataForSlot(slot) != orig) project.setSourceData(orig); // also: the same audio, now with notes
        return;
    }
    if (want == stemMixApplied[(size_t) slot] || stemMixBusy[(size_t) slot]) return; // a running mix re-checks when done
    stemMixBusy[(size_t) slot] = true;
    stemMixPool.addJob([this, flag = alive, slot, want, orig, set = stems.stems(slot), src = project.state().sources[(size_t) slot]]()
    {
        if (!*flag) return;
        auto d = std::make_shared<SourceData>(*orig);
        auto buf = mixStems(*set, src, orig->numFrames);
        d->peaks = SourceAnalyzer::computePeaks(*buf, orig->peaks.framesPerPeak);
        d->audio = std::move(buf);
        std::shared_ptr<const SourceData> ready = std::move(d);
        juce::MessageManager::callAsync([this, flag, slot, want, orig, ready]
        {
            if (!*flag) return;
            stemMixBusy[(size_t) slot] = false;
            if (originalData[(size_t) slot] == orig && stemMixKey(slot) == want)
            {
                stemMixApplied[(size_t) slot] = want;
                project.setSourceData(ready);
            }
            else updateStemMix(slot); // the levels moved on meanwhile
        });
    });
}

void HPSamplerProcessor::stemsChanged(int slot)
{
    using S = StemSeparator::State;
    const auto st = stems.state(slot);
    if (st == S::Ready)
    {
        refreshOriginal(slot); // the notes travel with the source data from now on
        if (!stemMixBusy[(size_t) slot] && stemMixApplied[(size_t) slot] == 0 && project.state().sources[(size_t) slot].stemMixIsUnity())
            setStatus("SRC " + juce::String(slot + 1) + ": stems ready - DRUMS / BASS / VOX / INST. Drag a cell up / down = level, click = mute, double-click = 0 dB.");
        updateStemMix(slot);
    }
    else if (st == S::Failed) setStatus("SRC " + juce::String(slot + 1) + ": stems failed - " + stems.error(slot));
}

// --------------------------------------------------------------------------------------------
// pads

void HPSamplerProcessor::assignToPad(int pad, int slot, int64_t start, int64_t end, const juce::String& name)
{
    if (pad < 0 || pad >= kNumPads || end <= start) return;
    if (project.state().pads[(size_t) pad].locked) { setStatus(padLabel(pad) + " is locked - unlock it to change its sample"); return; }
    project.edit("Assign " + padLabel(pad), [&](ProjectState& s)
    {
        Slice sl { newId(), slot, start, end, {} };
        s.slices.push_back(sl);
        auto& p = s.pads[(size_t) pad];
        const bool keepSettings = p.assigned;
        const auto settings = p.s;
        p = Pad {};
        p.assigned = true;
        p.sliceId = sl.id;
        p.src = slot;
        p.start = start;
        p.end = end;
        p.name = name.isNotEmpty() ? name : s.sources[(size_t) slot].name.substring(0, 10);
        if (keepSettings) { p.s = settings; p.s.fitBeats = 0.0; } // re-assigning keeps the pad's character; FIT belonged to the old piece
        else p.s.chokeGroup = throughCutGroup(s, slot, end);
    });
    ui.selectedPad = pad;
    setStatus(padLabel(pad) + " <- SRC " + juce::String(slot + 1) + " ("
              + juce::String((double) (end - start) / juce::jmax(1.0, project.sourceDataForSlot(slot) ? project.sourceDataForSlot(slot)->sampleRate : 44100.0), 2) + " s)");
}

int HPSamplerProcessor::assignToNextEmptyPad(int slot, int64_t start, int64_t end)
{
    int pad = project.firstEmptyPad(ui.bank * kPadsPerBank);
    if (pad < 0) pad = project.firstEmptyPad(0);
    if (pad < 0) { setStatus("All " + juce::String(kNumPads) + " pads are used - drop onto a pad to replace it"); return -1; }
    assignToPad(pad, slot, start, end);
    ui.bank = pad / kPadsPerBank;
    return pad;
}

int HPSamplerProcessor::markNextEmptyPad(int slot, double frame)
{
    int pad = project.firstEmptyPad(ui.bank * kPadsPerBank);
    if (pad < 0) pad = project.firstEmptyPad(0);
    if (pad < 0) { setStatus("All " + juce::String(kNumPads) + " pads are used - clear some to cut more"); return -1; }
    markPad(pad, slot, frame);
    ui.bank = pad / kPadsPerBank;
    return pad;
}

int HPSamplerProcessor::mapCandidatesToEmptyPads(int slot, const std::vector<ChopCandidate>& c, int fromPad, bool replace)
{
    int count = 0;
    project.edit("Map chops to pads", [&](ProjectState& s)
    {
        int next = fromPad;
        for (const auto& cand : c)
        {
            while (next < kNumPads && (s.pads[(size_t) next].locked || (!replace && s.pads[(size_t) next].assigned))) ++next;
            if (next >= kNumPads) break;
            Slice sl { newId(), slot, cand.start, cand.end, cand.origin };
            s.slices.push_back(sl);
            auto& p = s.pads[(size_t) next];
            p = Pad {};
            p.s.chokeGroup = throughCutGroup(s, slot, cand.end);
            p.assigned = true;
            p.sliceId = sl.id;
            p.src = slot;
            p.start = cand.start;
            p.end = cand.end;
            p.name = cand.origin + " " + juce::String(count + 1);
            ++count;
            ++next;
        }
    });
    return count;
}

int HPSamplerProcessor::autoMapCandidates(int slot, const std::vector<ChopCandidate>& c, int bank, int& skippedLocked)
{
    int count = 0;
    skippedLocked = 0;
    if (bank < 0 || bank >= kNumBanks) return 0;
    const int first = bank * kPadsPerBank, last = first + kPadsPerBank;
    project.edit("Auto chops to pads", [&](ProjectState& s)
    {
        int next = first;
        for (const auto& cand : c)
        {
            while (next < last && s.pads[(size_t) next].locked) { ++next; ++skippedLocked; }
            if (next >= last) break;
            Slice sl { newId(), slot, cand.start, cand.end, cand.origin };
            s.slices.push_back(sl);
            auto& p = s.pads[(size_t) next];
            const bool keepSettings = p.assigned && p.src == slot; // a new round keeps what was set on the pad
            const auto settings = p.s;
            p = Pad {};
            if (keepSettings) { p.s = settings; p.s.fitBeats = 0.0; }
            else p.s.chokeGroup = throughCutGroup(s, slot, cand.end);
            p.assigned = true;
            p.sliceId = sl.id;
            p.src = slot;
            p.start = cand.start;
            p.end = cand.end;
            p.name = cand.origin + " " + juce::String(count + 1);
            ++count;
            ++next;
        }
        // the previous round had more chops: its leftovers go, other sources' pads stay
        for (int i = next; i < last; ++i)
        {
            auto& p = s.pads[(size_t) i];
            if (p.locked) { ++skippedLocked; continue; }
            if (!p.assigned || p.src != slot) continue;
            p = Pad {};
            s.events.erase(std::remove_if(s.events.begin(), s.events.end(), [i](const PatternEvent& e) { return e.pad == i; }), s.events.end());
        }
    });
    return count;
}

void HPSamplerProcessor::toggleLock(int pad)
{
    if (pad < 0 || pad >= kNumPads) return;
    const bool on = !project.state().pads[(size_t) pad].locked;
    project.edit((on ? "Lock " : "Unlock ") + padLabel(pad), [&](ProjectState& s) { s.pads[(size_t) pad].locked = on; });
    setStatus(padLabel(pad) + (on ? " locked: FIND / -> PADS will not change it" : " unlocked"));
}

int HPSamplerProcessor::throughCutGroup(const ProjectState& s, int slot, int64_t end) const
{
    const auto d = project.sourceDataForSlot(slot);
    if (d == nullptr || !ui.cutThrough || ui.chopLength != LengthMode::ToEnd || end < d->numFrames) return 0;
    std::array<bool, kMaxChokeGroups + 1> used {};
    for (const auto& p : s.pads)
    {
        if (!p.assigned || p.s.chokeGroup <= 0) continue;
        if (p.src == slot && p.end >= d->numFrames) return p.s.chokeGroup; // join the pads of this source
        used[(size_t) juce::jlimit(0, kMaxChokeGroups, p.s.chokeGroup)] = true;
    }
    for (int g = 1; g <= kMaxChokeGroups; ++g) if (!used[(size_t) g]) return g;
    return kMaxChokeGroups;
}

std::vector<int> HPSamplerProcessor::editTargets() const
{
    std::vector<int> t;
    const auto& pads = project.state().pads;
    if (ui.editBank < 0 && !ui.padSel.empty())
    {
        for (int i : ui.padSel) if (i >= 0 && i < kNumPads && pads[(size_t) i].assigned) t.push_back(i);
        std::sort(t.begin(), t.end());
    }
    else if (ui.editBank < 0) { if (pads[(size_t) ui.selectedPad].assigned) t.push_back(ui.selectedPad); }
    else
        for (int i = ui.editBank * kPadsPerBank; i < (ui.editBank + 1) * kPadsPerBank; ++i)
            if (pads[(size_t) i].assigned) t.push_back(i);
    return t;
}

int HPSamplerProcessor::editRefPad() const
{
    if (ui.editBank < 0 && ui.padSel.empty()) return ui.selectedPad;
    const auto t = editTargets();
    if (t.empty()) return ui.editBank >= 0 ? ui.editBank * kPadsPerBank : ui.selectedPad;
    return std::find(t.begin(), t.end(), ui.selectedPad) != t.end() ? ui.selectedPad : t.front();
}

juce::String HPSamplerProcessor::editScopeName() const
{
    if (ui.editBank < 0 && ui.padSel.size() >= 2) return juce::String((int) editTargets().size()) + " PADS";
    return ui.editBank < 0 ? padLabel(editRefPad()) : "BANK " + juce::String::charToString(juce::juce_wchar('A' + ui.editBank));
}

void HPSamplerProcessor::togglePadPick(int pad)
{
    if (pad < 0 || pad >= kNumPads) return;
    auto& sel = ui.padSel;
    const auto& pads = project.state().pads;
    sel.erase(std::remove_if(sel.begin(), sel.end(), [&](int i) { return i < 0 || i >= kNumPads || !pads[(size_t) i].assigned; }), sel.end());
    ui.editBank = -1; // the pick and a bank edit are two ways of the same thing: the last one wins
    if (const auto it = std::find(sel.begin(), sel.end(), pad); it != sel.end())
    {
        sel.erase(it);
        if (!sel.empty() && ui.selectedPad == pad) ui.selectedPad = sel.back();
    }
    else if (pads[(size_t) pad].assigned) { sel.push_back(pad); ui.selectedPad = pad; }
    else { setStatus(padLabel(pad) + " is empty: Shift+click picks pads that hold a sample"); return; }
    if (sel.empty()) setStatus("No pads picked");
    else if (sel.size() == 1) setStatus(padLabel(sel.front()) + " picked: Shift+click more pads, then right-click one of them to change them all. Esc = deselect");
    else setStatus(juce::String((int) sel.size()) + " pads picked: right-click one of them (FIT, play mode, cut group ...) - "
                   "the pad strip and PAD EDIT change them all too. Esc = deselect");
    listenersChanged();
}

void HPSamplerProcessor::clearPadPick()
{
    if (ui.padSel.empty()) return;
    ui.padSel.clear();
    setStatus("Pads deselected");
    listenersChanged();
}

int HPSamplerProcessor::clearPads(const std::vector<int>& list)
{
    std::vector<int> todo;
    for (int i : list)
        if (i >= 0 && i < kNumPads && project.state().pads[(size_t) i].assigned && !project.state().pads[(size_t) i].locked) todo.push_back(i);
    if (todo.empty()) { setStatus("Nothing to clear (locked pads stay)"); return 0; }
    auto hit = [&todo](int pad) { return std::find(todo.begin(), todo.end(), pad) != todo.end(); };
    project.edit("Clear " + juce::String((int) todo.size()) + " pads", [&](ProjectState& s)
    {
        for (int i : todo) s.pads[(size_t) i] = Pad {};
        s.events.erase(std::remove_if(s.events.begin(), s.events.end(), [&](const PatternEvent& e) { return hit(e.pad); }), s.events.end());
    });
    setStatus(juce::String((int) todo.size()) + " pads cleared.  Ctrl+Z = undo");
    return (int) todo.size();
}

void HPSamplerProcessor::setPadsLocked(const std::vector<int>& list, bool locked)
{
    if (list.empty()) return;
    project.edit((locked ? "Lock " : "Unlock ") + juce::String((int) list.size()) + " pads", [&](ProjectState& s)
    {
        for (int i : list) if (i >= 0 && i < kNumPads) s.pads[(size_t) i].locked = locked;
    });
    setStatus(juce::String((int) list.size()) + (locked ? " pads locked: FIND / -> PADS will not change them" : " pads unlocked"));
}

void HPSamplerProcessor::editPads(const juce::String& label, const std::function<void(PadSettings&, int)>& fn)
{
    const auto t = editTargets();
    if (t.empty()) return;
    project.edit(label + " " + editScopeName(), [&](ProjectState& s) { for (int i : t) fn(s.pads[(size_t) i].s, i); });
}

std::vector<int> HPSamplerProcessor::cutScopePads(CutScope scope) const
{
    std::vector<int> t;
    const auto& pads = project.state().pads;
    const int src = pads[(size_t) ui.selectedPad].src;
    for (int i = 0; i < kNumPads; ++i)
        if (pads[(size_t) i].assigned
            && (scope == CutScope::All || (scope == CutScope::Bank ? i / kPadsPerBank == ui.bank : pads[(size_t) i].src == src)))
            t.push_back(i);
    return t;
}

int HPSamplerProcessor::setCutGroup(CutScope scope, int group, bool toggle)
{
    const auto t = cutScopePads(scope);
    if (t.empty()) return 0;
    const auto& pads = project.state().pads;
    if (toggle && std::all_of(t.begin(), t.end(), [&](int i) { return pads[(size_t) i].s.chokeGroup == group; })) group = 0;
    project.edit("Cut group", [&](ProjectState& s) { for (int i : t) s.pads[(size_t) i].s.chokeGroup = group; });
    setStatus(juce::String((int) t.size()) + (group > 0 ? " pads are in cut group " + juce::String(group) + ": they stop each other" : juce::String(" pads do not cut each other"))
              + ".  Ctrl+Z = undo");
    return group;
}

bool HPSamplerProcessor::padPlaysToEnd(int pad) const
{
    const auto& p = project.state().pads[(size_t) pad];
    const auto d = p.assigned ? project.sourceDataForSlot(p.src) : nullptr;
    return d != nullptr && p.end >= d->numFrames;
}

void HPSamplerProcessor::togglePadToEnd(int pad)
{
    const auto& p = project.state().pads[(size_t) pad];
    const auto d = p.assigned ? project.sourceDataForSlot(p.src) : nullptr;
    if (d == nullptr) return;
    int64_t end = d->numFrames;
    if (p.end >= d->numFrames) // back to the length it was chopped with
    {
        for (const auto& sl : project.state().slices) if (sl.id == p.sliceId) end = sl.end;
        if (end <= p.start || end >= d->numFrames) { setStatus(padLabel(pad) + " already plays to the end (drag its right edge to shorten it)"); return; }
    }
    project.edit(padLabel(pad) + " length", [&](ProjectState& s)
    {
        s.pads[(size_t) pad].end = end;
        s.pads[(size_t) pad].s.fitBeats = 0.0; // the rest of the file squeezed into a few bars is never wanted
    });
    setStatus(padLabel(pad) + (end >= d->numFrames ? " plays to the end of the sample" : " is back to its chopped length"));
}

double HPSamplerProcessor::pieceBeats(int slot, int64_t start, int64_t end, int pad) const
{
    const auto d = project.sourceDataForSlot(slot);
    if (d == nullptr || end <= start) return 0.0;
    const auto& st = project.state();
    const double seconds = (double) (end - start) / d->sampleRate;
    const double src = effectiveSourceBpm(st.sources[(size_t) slot], d.get()), proj = st.settings.bpm > 20.0 ? st.settings.bpm : 120.0;
    const auto sync = pad >= 0 ? effectiveSync(st.pads[(size_t) pad], st.settings) : st.settings.sync;
    const double speed = pad >= 0 && st.pads[(size_t) pad].s.fitBeats <= 0.0 ? juce::jlimit(0.125, 8.0, (double) st.pads[(size_t) pad].s.speed) : 1.0;
    return seconds * (sync != SyncMode::Off && src > 20.0 ? src : proj) / 60.0 / speed;
}

void HPSamplerProcessor::setPadsFit(const std::vector<int>& pads, double beats)
{
    beats = juce::jlimit(0.0, kMaxFitBeats, beats);
    std::vector<int> todo;
    std::array<double, kNumPads> oldTicks {};
    const double bpm = project.state().settings.bpm > 20.0 ? project.state().settings.bpm : 120.0;
    for (int i : pads)
        if (i >= 0 && i < kNumPads && project.state().pads[(size_t) i].assigned)
        {
            todo.push_back(i);
            oldTicks[(size_t) i] = padSyncInfo(i).outputSeconds * bpm / 60.0 * kPPQ;
        }
    if (todo.empty()) return;
    const juce::String who = todo.size() == 1 ? padLabel(todo.front()) : juce::String((int) todo.size()) + " pads";
    const int64_t ticks = std::max<int64_t>(1, std::llround(beats * kPPQ));
    if (beats > 0.0 && todo.size() == 1) ui.newNoteTicks = ticks; // the next note drawn in MAIN is as long as the piece
    project.edit((beats > 0.0 ? "Fit " : "Fit off ") + who, [&](ProjectState& s)
    {
        for (int i : todo)
        {
            auto& ps = s.pads[(size_t) i].s;
            ps.fitBeats = beats;
            if (beats > 0.0) ps.speed = 1.0f;
        }
        if (beats <= 0.0) return;
        for (auto& e : s.events)
            if (std::find(todo.begin(), todo.end(), e.pad) != todo.end()
                && (e.length > ticks || (double) e.length >= 0.9 * oldTicks[(size_t) e.pad]))
                e.length = ticks;
    });
    if (beats <= 0.0) { setStatus(who + ": FIT off, plays at its own length again"); return; }
    juce::String msg = who + " fitted to " + beatsLabel(beats);
    if (todo.size() == 1)
    {
        const auto info = padSyncInfo(todo.front());
        msg << "  (time x" << juce::String(info.timeRatio, 3) << ")";
        if (std::abs(info.outputSeconds * bpm / 60.0 - beats) > 0.01) msg << "  - too far: 8 times shorter or longer is the limit";
        else if (info.extreme) msg << "  - a big stretch, artifacts are likely";
        else msg << ": drag its edges, the length in MAIN stays";
    }
    setStatus(msg);
}

void HPSamplerProcessor::attackPiece(int slot, int64_t& start, int64_t& end) const
{
    const auto d = project.sourceDataForSlot(slot);
    if (d == nullptr) return;
    const auto grid = gridForSource(slot);
    const auto window = (int64_t) (0.04 * d->sampleRate);
    const int64_t s = ChopEngine::snap(*d, start, SnapMode::Transient, grid, GridDiv::Sixteenth, window);
    const int64_t e = end >= d->numFrames ? end : ChopEngine::snap(*d, end, SnapMode::Transient, grid, GridDiv::Sixteenth, window);
    if (e - s > (int64_t) (0.05 * d->sampleRate)) { start = s; end = e; }
}

int64_t HPSamplerProcessor::padPieceEnd(int pad) const
{
    if (pad < 0 || pad >= kNumPads) return 0;
    const auto& st = project.state();
    const auto& p = st.pads[(size_t) pad];
    const auto d = p.assigned ? project.sourceDataForSlot(p.src) : nullptr;
    if (d == nullptr || p.end < d->numFrames - 1) return p.end;
    int64_t e = p.end;
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto& o = st.pads[(size_t) i];
        if (i != pad && o.assigned && o.src == p.src && o.start > p.start) e = std::min(e, o.start);
    }
    return e;
}

std::vector<HPSamplerProcessor::TempoChoice> HPSamplerProcessor::padTempoChoices(int pad) const
{
    std::vector<TempoChoice> out;
    if (pad < 0 || pad >= kNumPads || !project.state().pads[(size_t) pad].assigned) return out;
    const auto& p = project.state().pads[(size_t) pad];
    const auto d = project.sourceDataForSlot(p.src);
    if (d == nullptr) return out;
    int64_t s = p.start, e = padPieceEnd(pad);
    attackPiece(p.src, s, e);
    const double seconds = (double) (e - s) / d->sampleRate;
    for (const double b : kFitBeats)
        if (const double bpm = tempoOfPiece(seconds, b); bpm >= 50.0 && bpm <= 220.0) out.push_back({ b, bpm });
    return out;
}

bool HPSamplerProcessor::setSourceTempoFromPad(int pad, double beats)
{
    if (pad < 0 || pad >= kNumPads || !project.state().pads[(size_t) pad].assigned) return false;
    const auto& p = project.state().pads[(size_t) pad];
    return setSourceTempoFromPiece(p.src, p.start, padPieceEnd(pad), beats);
}

bool HPSamplerProcessor::setBeatOneAtPad(int pad)
{
    if (pad < 0 || pad >= kNumPads || !project.state().pads[(size_t) pad].assigned) return false;
    const auto& p = project.state().pads[(size_t) pad];
    const auto d = project.sourceDataForSlot(p.src);
    if (d == nullptr) return false;
    int64_t s = p.start, e = padPieceEnd(pad);
    attackPiece(p.src, s, e);
    const int slot = p.src;
    project.edit("Beat 1", [&](ProjectState& st) { st.sources[(size_t) slot].originOverride = (double) s / d->sampleRate; });
    setStatus("SRC " + juce::String(slot + 1) + ": beat 1 is the attack of " + padLabel(pad) + " (" + juce::String((double) s / d->sampleRate, 3) + " s)");
    return true;
}

int HPSamplerProcessor::trimPadSilence(const std::vector<int>& list)
{
    struct Cut { int pad; int64_t start; };
    std::vector<Cut> cuts;
    double removed = 0.0;
    int silentOnly = 0, withSound = 0, onlyPad = -1;
    for (int i : list) if (i >= 0 && i < kNumPads && project.state().pads[(size_t) i].assigned) { ++withSound; onlyPad = i; }
    for (int i : list)
    {
        if (i < 0 || i >= kNumPads) continue;
        const auto& p = project.state().pads[(size_t) i];
        const auto d = p.assigned ? project.sourceDataForSlot(p.src) : nullptr;
        if (d == nullptr || d->audio == nullptr) continue;
        const auto& a = *d->audio;
        const double sr = d->sampleRate;
        const int64_t end = std::min<int64_t>({ p.end, d->numFrames, (int64_t) a.getNumSamples() });
        if (end - p.start < (int64_t) (0.02 * sr)) continue;
        // the loudness of the hit: its first seconds (a pad that plays to the end may run for minutes)
        const int64_t look = std::min<int64_t>(end, p.start + (int64_t) (8.0 * sr));
        float peak = 0.0f;
        for (int c = 0; c < a.getNumChannels(); ++c)
            peak = std::max(peak, a.getMagnitude(c, (int) p.start, (int) (look - p.start)));
        // silence: 36 dB under the hit, and never above -60 dBFS (hiss and room noise go too)
        const float thr = std::max(peak * 0.0158f, 0.001f);
        int64_t f = p.start;
        for (bool loud = false; f < end && !loud; )
        {
            for (int c = 0; c < a.getNumChannels() && !loud; ++c) loud = std::abs(a.getSample(c, (int) f)) >= thr;
            if (!loud) ++f;
        }
        if (f >= end) { ++silentOnly; continue; }
        f = std::max(p.start, f - (int64_t) (0.002 * sr)); // keep the very start of the attack
        if (f - p.start < (int64_t) (0.003 * sr) || end - f < (int64_t) (0.01 * sr)) continue;
        cuts.push_back({ i, f });
        removed += (double) (f - p.start) / sr;
    }
    const juce::String who = withSound == 1 ? padLabel(onlyPad) : juce::String(withSound) + " pads";
    if (cuts.empty())
    {
        setStatus(silentOnly > 0 ? who + ": nothing but silence in it" : who + ": no silence at the start");
        return 0;
    }
    project.edit("Cut silence " + who, [&](ProjectState& s) { for (const auto& c : cuts) s.pads[(size_t) c.pad].start = c.start; });
    setStatus(cuts.size() == 1 ? padLabel(cuts.front().pad) + ": " + juce::String(removed, 3) + " s of silence cut at the start.  Ctrl+Z = undo"
                               : juce::String((int) cuts.size()) + " pads start at their first sound now (" + juce::String(removed, 2)
                                     + " s of silence cut).  Ctrl+Z = undo");
    return (int) cuts.size();
}

bool HPSamplerProcessor::setSourceTempoFromPiece(int slot, int64_t start, int64_t end, double beats)
{
    const auto d = project.sourceDataForSlot(slot);
    if (d == nullptr || end <= start || beats <= 0.0) return false;
    const int64_t askedStart = start, askedEnd = end;
    attackPiece(slot, start, end);
    const double bpm = tempoOfPiece((double) (end - start) / d->sampleRate, beats);
    if (bpm < 20.0 || bpm > 400.0)
    {
        setStatus("This piece as " + beatsLabel(beats) + " would be " + juce::String(bpm, 1) + " BPM - choose another length");
        return false;
    }
    int moved = 0;
    project.edit("Source BPM", [&](ProjectState& s)
    {
        s.sources[(size_t) slot].bpmOverride = bpm;
        s.sources[(size_t) slot].originOverride = (double) start / d->sampleRate;
        // the pads that make this piece go onto the same attacks: piece, grid and pads agree
        for (auto& p : s.pads)
        {
            if (!p.assigned || p.src != slot || p.locked) continue;
            const bool toEnd = p.end >= d->numFrames - 1;
            if (p.start == askedStart && start != askedStart && start < (toEnd ? d->numFrames : p.end) - 64) { p.start = start; ++moved; }
            if (!toEnd && p.end == askedEnd && end != askedEnd && end > p.start + 64) { p.end = end; ++moved; }
            if (p.start == askedEnd && end != askedEnd && end < (toEnd ? d->numFrames : p.end) - 64) { p.start = end; ++moved; }
        }
    });
    const auto& st = project.state();
    juce::String msg = "SRC " + juce::String(slot + 1) + " = " + juce::String(bpm, 2) + " BPM (this piece is " + beatsLabel(beats)
                       + (moved > 0 ? ", its edges on the attacks)" : ")");
    if (st.settings.sync == SyncMode::Off) msg << ".  SYNC is OFF: pads keep that tempo";
    else msg << ": every pad of it now plays at " << juce::String(st.settings.bpm, 1) << " BPM";
    setStatus(msg);
    return true;
}

void HPSamplerProcessor::clearPad(int pad)
{
    if (project.state().pads[(size_t) pad].locked) { setStatus(padLabel(pad) + " is locked - unlock it first"); return; }
    project.edit("Clear " + padLabel(pad), [&](ProjectState& s)
    {
        s.pads[(size_t) pad] = Pad {};
        s.events.erase(std::remove_if(s.events.begin(), s.events.end(), [pad](const PatternEvent& e) { return e.pad == pad; }), s.events.end());
    });
}

int HPSamplerProcessor::clearBank(int bank)
{
    if (bank < 0 || bank >= kNumBanks) return 0;
    int n = 0;
    const int first = bank * kPadsPerBank;
    for (int i = first; i < first + kPadsPerBank; ++i) n += project.state().pads[(size_t) i].assigned && !project.state().pads[(size_t) i].locked ? 1 : 0;
    if (n == 0) return 0;
    project.edit("Clear bank " + juce::String::charToString(juce::juce_wchar('A' + bank)), [&](ProjectState& s)
    {
        for (int i = first; i < first + kPadsPerBank; ++i) if (!s.pads[(size_t) i].locked) s.pads[(size_t) i] = Pad {};
        s.events.erase(std::remove_if(s.events.begin(), s.events.end(),
                                      [&](const PatternEvent& e) { return e.pad >= first && e.pad < first + kPadsPerBank && !s.pads[(size_t) e.pad].locked; }), s.events.end());
    });
    return n;
}

void HPSamplerProcessor::pastePad(int pad)
{
    if (!hasClipboard || !clipboard.assigned) return;
    if (project.state().pads[(size_t) pad].locked) { setStatus(padLabel(pad) + " is locked - unlock it to paste"); return; }
    project.edit("Paste " + padLabel(pad), [&](ProjectState& s) { s.pads[(size_t) pad] = clipboard; s.pads[(size_t) pad].locked = false; });
}

void HPSamplerProcessor::triggerPad(int pad, float velocity, int pointer)
{
    renderer.setFocus(pad);
    engine.padDown(pad, velocity, pointer);
    if (ui.selectedPad != pad)
    {
        ui.selectedPad = pad;
        listeners.call([](Listener& l) { l.statusChanged(); });
    }
}

void HPSamplerProcessor::releasePad(int pad, int pointer) { engine.padUp(pad, pointer); }

PadSyncInfo HPSamplerProcessor::padSyncInfo(int pad) const
{
    PadSyncInfo info;
    PadRenderer::makeJob(project, pad, engineRate, &info);
    return info;
}

double HPSamplerProcessor::padSoundSeconds(int pad) const { return soundSeconds[(size_t) pad]; }

// --------------------------------------------------------------------------------------------
// transport / recording

void HPSamplerProcessor::togglePlay()
{
    if (engine.hostDriven.load()) { setStatus("The DAW is playing and leads MAIN - start / stop it in the DAW"); return; }
    if (engine.transportPlaying.load()) stop();
    else playMain();
}

void HPSamplerProcessor::playMain(int64_t fromTick)
{
    if (engine.hostDriven.load()) { setStatus("The DAW is playing and leads MAIN - start / stop it in the DAW"); return; }
    const int64_t loop = std::max<int64_t>(1, (int64_t) project.state().settings.patternBars * kTicksPerBar);
    const int64_t from = juce::jlimit<int64_t>(0, loop - 1, fromTick >= 0 ? fromTick : ui.mainCursorTick);
    // REC lit: PLAY starts the pass (1-2-3-4 counts a bar in first); REC off: it only plays
    if (recordArmed && project.state().settings.countIn) engine.playWithCountIn(from);
    else engine.playFrom(from);
}

void HPSamplerProcessor::stop()
{
    engine.stopAll();
    if (recordArmed) setRecordArmed(false);
}

bool HPSamplerProcessor::stopEverything()
{
    const bool main = engine.transportPlaying.load() && !engine.hostDriven.load();
    const bool any = main || engine.previewFrame.load() >= 0.0 || engine.liveVoices.load() > 0;
    if (any)
    {
        engine.stopAll();
        if (main && recordArmed) setRecordArmed(false);
    }
    return any;
}

HPSamplerProcessor::NowPlaying HPSamplerProcessor::nowPlaying() const
{
    NowPlaying n;
    using Who = NowPlaying::Who;
    const bool daw = engine.hostDriven.load(), main = engine.transportPlaying.load() && !daw;
    const bool src = engine.previewFrame.load() >= 0.0, pad = engine.liveVoices.load() > 0;
    const double t = engine.playheadTick.load();
    const juce::String pos = juce::String((int) (t / kTicksPerBar) + 1) + "." + juce::String((int) std::fmod(t / kPPQ, 4.0) + 1);
    const juce::String hand = src ? "SRC " + juce::String(engine.previewSlot.load() + 1)
                            : pad && engine.livePad.load() >= 0 ? padLabel(engine.livePad.load()) : juce::String();
    if (daw)
    {
        n.who = Who::Daw;
        n.title = (engine.hostRecording.load() || recordArmed ? "DAW REC " : "DAW ") + pos;
        const auto hp = project.state().settings.hostPlays;
        n.detail = hand.isNotEmpty() ? "+ " + hand : hp == HostPlays::Main ? "MAIN only" : hp == HostPlays::DawNotes ? "DAW notes only" : "MAIN + DAW notes";
    }
    else if (main && engine.countInBeat.load() > 0) { n.who = Who::Main; n.title = "COUNT " + juce::String(engine.countInBeat.load()); n.detail = "recording starts after 4"; }
    else if (main) { n.who = Who::Main; n.title = "MAIN " + pos; n.detail = hand.isNotEmpty() ? "+ " + hand : juce::String("plug-in only"); }
    else if (src) { n.who = Who::Source; n.title = hand; n.detail = "source audition"; }
    else if (pad) { n.who = Who::Pad; n.title = "PAD " + hand; n.detail = "plug-in only"; }
    else { n.title = "STOP"; n.detail = "Space = play"; }
    return n;
}

void HPSamplerProcessor::setRecordArmed(bool armed)
{
    if (armed == recordArmed) return;
    recordArmed = armed;
    engine.setRecording(armed);
    if (armed)
    {
        project.beginGesture("Record pass");
        pendingRec.clear();
        dawGesture = false;
        // REC only arms: PLAY (or the DAW's Play) starts the pass; while MAIN already plays it records from now
        setStatus(engine.transportPlaying.load() ? juce::String("REC: play pads / MIDI - hits are written to the 4 source lanes (overdub)")
                                                 : juce::String("REC armed: press PLAY") + (project.state().settings.countIn ? " (1-2-3-4 counts in)" : "")
                                                       + " - pads / MIDI are written to the 4 source lanes");
    }
    else
    {
        handleRecordedHits();
        project.endGesture();
        pendingRec.clear();
        setStatus("Recording stopped");
    }
}

PatternEvent HPSamplerProcessor::eventFromHit(int pad, int64_t rawTick, float velocity) const
{
    const auto& st = project.state();
    const int64_t loop = (int64_t) st.settings.patternBars * kTicksPerBar;
    PatternEvent e;
    e.id = newId();
    e.pad = pad;
    e.rawTick = rawTick;
    e.tick = rawTick;
    const int g = gridTicks(st.settings.recGrid);
    if (g > 0 && st.settings.recQuantize > 0.0f)
    {
        const double q = std::round((double) rawTick / g) * g;
        const int64_t t = (int64_t) std::llround(rawTick + (q - rawTick) * st.settings.recQuantize);
        e.tick = ((t % loop) + loop) % loop;
    }
    e.velocity = velocity;
    e.length = effectivePlayMode(st.pads[(size_t) pad], st.settings) == PlayMode::Gate ? kPPQ / 8 : kPPQ / 4;
    return e;
}

bool HPSamplerProcessor::hasSameHit(int pad, int64_t tick) const
{
    const auto& st = project.state();
    const int64_t loop = (int64_t) st.settings.patternBars * kTicksPerBar;
    for (const auto& e : st.events)
    {
        if (e.pad != pad) continue;
        for (const int64_t t : { e.tick, e.rawTick })
        {
            if (t < 0) continue;
            const int64_t d = std::abs(t - tick);
            if (std::min(d, loop - d) <= kSameHitTicks) return true;
        }
    }
    return false;
}

void HPSamplerProcessor::markPad(int pad, int slot, double frame)
{
    const auto d = project.sourceDataForSlot(slot);
    if (d == nullptr || pad < 0 || pad >= kNumPads || project.state().pads[(size_t) pad].assigned) return;
    // a finger is never exact: the nearest hit (or grid line, as SNAP says) is meant
    const int64_t start = juce::jlimit<int64_t>(0, d->numFrames - 64, ChopEngine::snap(*d, (int64_t) frame, ui.snap, gridForSource(slot),
                                                project.state().settings.grid, (int64_t) (0.06 * d->sampleRate)));
    const bool through = ui.chopLength == LengthMode::ToEnd;
    ++markCount;
    project.edit("Slice " + padLabel(pad), [&](ProjectState& s)
    {
        if (!through && markSlot == slot && markPadIndex >= 0) // the cut before this one ends here
        {
            auto& prev = s.pads[(size_t) markPadIndex];
            if (prev.assigned && prev.src == slot && prev.end == d->numFrames && start > prev.start + (int64_t) (0.03 * d->sampleRate))
            {
                prev.end = start;
                for (auto& sl : s.slices) if (sl.id == prev.sliceId) sl.end = start;
            }
        }
        Slice sl { newId(), slot, start, d->numFrames, "Live" };
        s.slices.push_back(sl);
        auto& p = s.pads[(size_t) pad];
        p = Pad {};
        p.s.chokeGroup = throughCutGroup(s, slot, d->numFrames);
        p.assigned = true;
        p.sliceId = sl.id;
        p.src = slot;
        p.start = start;
        p.end = d->numFrames;
        p.name = "Cut " + juce::String(markCount);
    });
    markSlot = slot;
    markPadIndex = pad;
    ui.selectedPad = pad;
    ui.editingPad = -1;
    setStatus(padLabel(pad) + " cut at " + juce::String((double) start / d->sampleRate, 2) + " s"
              + (through ? ", plays to the end" : ", ends at the next cut") + ".  Ctrl+Z = undo");
}

void HPSamplerProcessor::handleRecordedHits()
{
    RecordedHit h;
    const int64_t loop = (int64_t) project.state().settings.patternBars * kTicksPerBar;
    while (engine.popRecordedHit(h))
    {
        if (h.type == RecordedHit::Mark) { markPad(h.pad, h.slot, h.frame); continue; }
        // a pass longer than the pattern started under another length
        h.tick %= loop;
        const bool midi = (h.token & Engine::kMidiToken) != 0;
        if (h.type == RecordedHit::On)
        {
            if (h.pass != takePass) { take.clear(); takePass = h.pass; } // a new pass replaces the old take
            bool known = false;
            for (const auto& t : take)
            {
                const int64_t d = std::abs(t.tick - h.tick);
                known = known || (t.pad == h.pad && std::min(d, loop - d) <= kSameHitTicks);
            }
            if (!known && take.size() < 4096) take.push_back({ h.pad, h.tick, 0, h.velocity, h.token, true });

            const bool armed = recordArmed && h.rec;
            const bool fromDaw = h.rec && !recordArmed && h.host;
            if (!armed && !fromDaw) continue;
            if (h.host && midi && hasSameHit(h.pad, h.tick)) continue; // the DAW repeats a note MAIN already has
            if (fromDaw && !dawGesture) { project.beginGesture("Record from DAW"); dawGesture = true; pendingRec.clear(); }
            const auto e = eventFromHit(h.pad, h.tick, h.velocity);
            project.edit("Record", [&](ProjectState& s) { s.events.push_back(e); });
            pendingRec.push_back({ h.token, h.pad, e.id, h.tick });
            if (fromDaw) ++dawRecorded;
        }
        else
        {
            for (auto& t : take)
                if (t.open && t.token == h.token && t.pad == h.pad) { t.length = ((h.tick - t.tick) % loop + loop) % loop; t.open = false; }
            for (auto it = pendingRec.begin(); it != pendingRec.end(); ++it)
            {
                if (it->token != h.token || it->pad != h.pad) continue;
                const int64_t len = juce::jmax<int64_t>(30, ((h.tick - it->onTick) % loop + loop) % loop);
                const auto id = it->eventId;
                const auto& p = project.state().pads[(size_t) h.pad];
                if (effectivePlayMode(p, project.state().settings) == PlayMode::Gate)
                    project.edit("Record", [&](ProjectState& s)
                    {
                        for (auto& e : s.events) if (e.id == id) e.length = len;
                    });
                pendingRec.erase(it);
                break;
            }
        }
    }
}

int HPSamplerProcessor::captureCount() const
{
    const int64_t loop = (int64_t) project.state().settings.patternBars * kTicksPerBar;
    int n = 0;
    for (const auto& t : take)
        if (project.state().pads[(size_t) t.pad].assigned && !hasSameHit(t.pad, t.tick % loop)) ++n;
    return n;
}

void HPSamplerProcessor::captureTake()
{
    handleRecordedHits();
    const int64_t loop = (int64_t) project.state().settings.patternBars * kTicksPerBar;
    std::vector<PatternEvent> add;
    for (const auto& t : take)
    {
        if (!project.state().pads[(size_t) t.pad].assigned || hasSameHit(t.pad, t.tick % loop)) continue;
        auto e = eventFromHit(t.pad, t.tick % loop, t.velocity);
        if (t.length > 0 && effectivePlayMode(project.state().pads[(size_t) t.pad], project.state().settings) == PlayMode::Gate)
            e.length = juce::jmax<int64_t>(30, t.length);
        add.push_back(e);
    }
    if (add.empty()) { setStatus("Nothing to capture: play pads while the DAW (or MAIN) runs, then press CAPTURE"); return; }
    project.edit("Capture", [&](ProjectState& s) { s.events.insert(s.events.end(), add.begin(), add.end()); });
    ui.selectedEvents.clear();
    for (const auto& e : add) ui.selectedEvents.push_back(e.id);
    setStatus(juce::String((int) add.size()) + " note(s) captured into MAIN (REC Q applied, Undo removes them)");
    listeners.call([](Listener& l) { l.projectChanged(); });
}

void HPSamplerProcessor::requantizeRecorded()
{
    const auto& st = project.state();
    const int g = gridTicks(st.settings.recGrid);
    const int64_t loop = (int64_t) st.settings.patternBars * kTicksPerBar;
    project.edit("Quantize", [&](ProjectState& s)
    {
        for (auto& e : s.events)
        {
            const int64_t raw = e.rawTick >= 0 ? e.rawTick : e.tick;
            if (g <= 0 || s.settings.recQuantize <= 0.0f) { e.tick = raw; continue; }
            const double q = std::round((double) raw / g) * g;
            e.tick = ((int64_t) std::llround(raw + (q - raw) * s.settings.recQuantize) % loop + loop) % loop;
            if (e.rawTick < 0) e.rawTick = raw;
        }
    });
}

void HPSamplerProcessor::useSourceAsAnchor(int slot)
{
    const auto d = project.sourceDataForSlot(slot);
    if (d == nullptr) return;
    const auto& s = project.state().sources[(size_t) slot];
    const double bpm = effectiveSourceBpm(s, d.get());
    const auto key = effectiveSourceKey(s, d.get());
    project.edit("Use SRC " + juce::String(slot + 1) + " as anchor", [&](ProjectState& st)
    {
        st.settings.anchorSrc = slot;
        if (bpm > 20.0)
        {
            st.settings.bpm = std::round(bpm * 10.0) / 10.0;
            if (engine.hostBpm.load() > 20.0 && std::abs(engine.hostBpm.load() - bpm) > 0.05)
                st.settings.followHostTempo = false; // the anchor wins; the conflict is shown on BPM
        }
        if (key.known()) st.settings.key = key;
    });
    juce::String msg = "Project anchor: SRC " + juce::String(slot + 1) + " ";
    msg << (bpm > 20.0 ? juce::String(bpm, 1) + " BPM" : juce::String("(no reliable BPM)")) << ", "
        << (key.known() ? key.label() : juce::String("no key"));
    if (engine.hostBpm.load() > 20.0 && bpm > 20.0 && std::abs(engine.hostBpm.load() - bpm) > 0.05)
        msg << "  |  DAW is at " << juce::String(engine.hostBpm.load(), 1) << " BPM - set the DAW tempo to match";
    setStatus(msg);
}

// --------------------------------------------------------------------------------------------
// export / result

bool HPSamplerProcessor::exportWav(const juce::File& f, juce::String& error, double tailSeconds, int onlySource)
{
    renderer.finish(30000);
    std::array<const PadSound*, kNumPads> sounds {};
    for (int i = 0; i < kNumPads; ++i) sounds[(size_t) i] = engine.padSound(i);
    juce::AudioBuffer<float> out;
    auto snap = buildSnapshot();
    snap->metronome = false; // never in a file
    if (onlySource >= 0) // one MAIN lane: the notes of that source's pads (its mix stays: volume, pan, filters)
    {
        const auto& st = project.state();
        auto& ev = snap->events;
        ev.erase(std::remove_if(ev.begin(), ev.end(), [&](const EngineEvent& e)
        {
            return e.pad < 0 || e.pad >= kNumPads || st.pads[(size_t) e.pad].src != onlySource;
        }), ev.end());
        if (ev.empty()) { error = "SRC " + juce::String(onlySource + 1) + " has no notes in MAIN"; return false; }
    }
    Engine::renderOffline(*snap, sounds, engineRate, out, tailSeconds);
    f.deleteFile();
    std::unique_ptr<juce::FileOutputStream> stream(f.createOutputStream());
    if (stream == nullptr) { error = "Cannot write " + f.getFullPathName(); return false; }
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(stream.get(), engineRate, 2, 24, {}, 0));
    if (w == nullptr) { error = "WAV writer failed"; return false; }
    stream.release();
    w->writeFromAudioSampleBuffer(out, 0, out.getNumSamples());
    return true;
}

bool HPSamplerProcessor::exportMelodyMidi(const juce::File& f, juce::String& error)
{
    StemMidi midi;
    if (!patternMelodyToMidi(project, midi, error)) return false;
    f.deleteFile();
    juce::FileOutputStream stream(f);
    if (!stream.openedOk() || !midi.file.writeTo(stream)) { error = "Cannot write " + f.getFullPathName(); return false; }
    return true;
}

juce::File HPSamplerProcessor::writeMelodyMidiDragFile(juce::String& error)
{
    const auto dir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("HamloProd/HPSAMPLER/Drag");
    if (!dir.createDirectory()) { error = "Cannot create " + dir.getFullPathName(); return {}; }
    const auto& st = project.state();
    juce::String name = "HPSAMPLER MAIN Melody " + juce::String(st.settings.bpm, 1) + " BPM";
    if (st.settings.key.known()) name << " " << st.settings.key.shifted(st.settings.pitch).label();
    name << " " << juce::Time::getCurrentTime().formatted("%y%m%d-%H%M%S");
    const auto file = dir.getNonexistentChildFile(juce::File::createLegalFileName(name), ".mid", false);
    return exportMelodyMidi(file, error) ? file : juce::File();
}

bool HPSamplerProcessor::exportMidi(const juce::File& f, juce::String& error)
{
    auto midi = Serialization::patternToMidi(project.state());
    f.deleteFile();
    juce::FileOutputStream os(f);
    if (!os.openedOk()) { error = "Cannot write " + f.getFullPathName(); return false; }
    midi.writeTo(os);
    return true;
}

juce::File HPSamplerProcessor::writeDragFile(bool midi, juce::String& error, int onlySource)
{
    const auto& st = project.state();
    if (st.events.empty()) { error = "MAIN is empty: nothing to drag"; return {}; }
    const auto dir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("HamloProd/HPSAMPLER/Drag");
    if (!dir.createDirectory()) { error = "Cannot create " + dir.getFullPathName(); return {}; }
    juce::String name = (onlySource >= 0 ? "HPSAMPLER SRC " + juce::String(onlySource + 1) + " " : juce::String("HPSAMPLER ")) + juce::String(st.settings.bpm, std::abs(st.settings.bpm - std::round(st.settings.bpm)) < 0.05 ? 0 : 1) + " BPM";
    if (st.settings.key.known()) name << " " << st.settings.key.shifted(st.settings.pitch).label(); // the key heard (with PITCH)
    name << " " << juce::Time::getCurrentTime().formatted("%y%m%d-%H%M%S");
    const auto f = dir.getNonexistentChildFile(juce::File::createLegalFileName(name), midi ? ".mid" : ".wav", false);
    const bool ok = midi ? exportMidi(f, error) : exportWav(f, error, 0.0, onlySource); // exactly the loop: it repeats cleanly in the playlist
    return ok ? f : juce::File();
}

bool HPSamplerProcessor::stemMidiAvailable(int slot) const
{
    if (slot < 0 || slot >= kNumSources) return false;
    const auto d = originalData[(size_t) slot];
    if (d == nullptr || d->notes == nullptr) return false;
    const auto& s = project.state().sources[(size_t) slot];
    return (stemAudible(s, kStemBass) && !d->notes->bassLine.empty()) || (stemAudible(s, kStemVox) && !d->notes->vox.empty())
        || (stemAudible(s, kStemInst) && !d->notes->inst.empty());
}

juce::File HPSamplerProcessor::writeStemMidiDragFile(int slot, bool originalKey, juce::String& error)
{
    if (slot < 0 || slot >= kNumSources) { error = "No source"; return {}; }
    const auto d = originalData[(size_t) slot];
    if (d == nullptr || d->notes == nullptr) { error = "No stem notes yet: split the source into stems first"; return {}; }
    const auto& st = project.state();
    const auto& s = st.sources[(size_t) slot];
    // an unsure tempo (the "?" suggestion) still beats none; no tempo at all: 120 BPM from the start, so every
    // note keeps its time in seconds
    double bpm = effectiveSourceBpm(s, d.get());
    const bool sure = bpm > 20.0;
    if (!sure) bpm = d->analysis.bpm > 20.0 ? d->analysis.bpm : 120.0;
    const double origin = sure || d->analysis.bpm > 20.0 ? effectiveSourceOrigin(s, d.get()) : 0.0;
    const auto srcKey = effectiveSourceKey(s, d.get());
    const int shift = originalKey ? 0 : keyTransposeSemitones(srcKey, st.settings.key) + juce::jlimit(-24, 24, st.settings.pitch); // + master PITCH
    StemMidi midi;
    if (!sure) error = "SRC BPM is not sure: check the MIDI's grid (fix the BPM for an exact one)"; // a warning, the file is written
    const double fileBpm = st.settings.bpm > 20.0 ? st.settings.bpm : bpm; // the project tempo, like MAIN
    if (!stemNotesToMidi(s, *d->notes, bpm, origin, shift, midi, fileBpm))
    {
        error = "No notes to drag: BASS, VOX and INST are off or have no notes (DRUMS has none)";
        return {};
    }
    const auto dir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("HamloProd/HPSAMPLER/Drag");
    if (!dir.createDirectory()) { error = "Cannot create " + dir.getFullPathName(); return {}; }
    const auto key = originalKey ? srcKey : !st.settings.key.known() ? srcKey.shifted(st.settings.pitch) : st.settings.key.shifted(st.settings.pitch);
    juce::String name = "HPSAMPLER SRC " + juce::String(slot + 1) + " " + midi.stems.joinIntoString(" ");
    name << " " << juce::String(fileBpm, std::abs(fileBpm - std::round(fileBpm)) < 0.05 ? 0 : 1) << " BPM";
    if (key.known()) name << " " << key.label();
    name << " " << juce::Time::getCurrentTime().formatted("%y%m%d-%H%M%S");
    const auto f = dir.getNonexistentChildFile(juce::File::createLegalFileName(name), ".mid", false);
    juce::FileOutputStream os(f);
    if (!os.openedOk() || !midi.file.writeTo(os)) { error = "Cannot write " + f.getFullPathName(); return {}; }
    return f;
}

bool HPSamplerProcessor::padMidiAvailable(int pad) const
{
    if (pad < 0 || pad >= kNumPads || !project.state().pads[(size_t) pad].assigned) return false;
    return stemMidiAvailable(project.state().pads[(size_t) pad].src);
}

juce::File HPSamplerProcessor::writePadMidiDragFile(int pad, juce::String& error)
{
    if (pad < 0 || pad >= kNumPads || !project.state().pads[(size_t) pad].assigned) { error = "The pad is empty"; return {}; }
    const auto& st = project.state();
    const auto& p = st.pads[(size_t) pad];
    const auto d = originalData[(size_t) p.src];
    if (d == nullptr || d->notes == nullptr) { error = "No stem notes for SRC " + juce::String(p.src + 1) + ": split it into stems first"; return {}; }
    PadSyncInfo info;
    const auto job = PadRenderer::makeJob(project, pad, 48000.0, &info);
    if (job.sourceRate <= 0.0 || job.end <= job.start) { error = "The pad has no sound yet"; return {}; }
    const double startSec = (double) job.start / job.sourceRate, endSec = (double) job.end / job.sourceRate;
    const double fileBpm = st.settings.bpm > 20.0 ? st.settings.bpm : 120.0;
    StemMidi midi;
    if (!stemNotesInChunkToMidi(st.sources[(size_t) p.src], *d->notes, startSec, endSec, info.timeRatio, job.reverse,
                                juce::roundToInt(info.totalTranspose), fileBpm, midi))
    {
        error = padLabel(pad) + ": no notes inside the pad (BASS / VOX / INST off or silent here; DRUMS has no notes)";
        return {};
    }
    const auto dir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("HamloProd/HPSAMPLER/Drag");
    if (!dir.createDirectory()) { error = "Cannot create " + dir.getFullPathName(); return {}; }
    juce::String name = padLabel(pad);
    if (p.name.isNotEmpty()) name << " " << p.name;
    name << " " << midi.stems.joinIntoString(" ");
    name << " " << juce::String(fileBpm, std::abs(fileBpm - std::round(fileBpm)) < 0.05 ? 0 : 1) << " BPM";
    if (st.settings.key.known()) name << " " << st.settings.key.shifted(st.settings.pitch).label();
    const auto f = dir.getNonexistentChildFile(juce::File::createLegalFileName(name), ".mid", false);
    juce::FileOutputStream os(f);
    if (!os.openedOk() || !midi.file.writeTo(os)) { error = "Cannot write " + f.getFullPathName(); return {}; }
    return f;
}

juce::File HPSamplerProcessor::writePadDragFile(int pad, juce::String& error)
{
    if (pad < 0 || pad >= kNumPads || !project.state().pads[(size_t) pad].assigned) { error = "The pad is empty"; return {}; }
    renderer.finish(30000); // a pad that is still being rendered at the new tempo / key
    const PadSound* snd = engine.padSound(pad);
    if (snd == nullptr || snd->audio.getNumSamples() < 2) { error = "The pad has no sound yet"; return {}; }
    const auto& st = project.state();
    const auto& p = st.pads[(size_t) pad];
    const auto dir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("HamloProd/HPSAMPLER/Drag");
    if (!dir.createDirectory()) { error = "Cannot create " + dir.getFullPathName(); return {}; }

    const int n = snd->audio.getNumSamples();
    juce::AudioBuffer<float> out(2, n);
    const auto snap = buildSnapshot();
    const auto& ep = snap->pads[(size_t) pad];
    const float* inL = snd->audio.getReadPointer(0);
    const float* inR = snd->audio.getReadPointer(snd->audio.getNumChannels() > 1 ? 1 : 0);
    float* L = out.getWritePointer(0);
    float* R = out.getWritePointer(1);
    const int fadeIn = snd->fadeIn, fadeOut = snd->fadeOut;
    for (int i = 0; i < n; ++i)
    {
        float g = 1.0f;
        if (i < fadeIn) g *= (float) i / (float) fadeIn;
        if (n - i <= fadeOut) g *= (float) (n - i - 1) / (float) fadeOut;
        L[i] = inL[i] * g * ep.gainL;
        R[i] = inR[i] * g * ep.gainR;
    }

    juce::String name = padLabel(pad);
    if (p.name.isNotEmpty()) name << " " << p.name;
    name << " " << juce::String(st.settings.bpm, std::abs(st.settings.bpm - std::round(st.settings.bpm)) < 0.05 ? 0 : 1) << " BPM";
    if (st.settings.key.known()) name << " " << st.settings.key.shifted(st.settings.pitch).label(); // the key heard (with PITCH)
    const auto f = dir.getNonexistentChildFile(juce::File::createLegalFileName(name), ".wav", false);
    std::unique_ptr<juce::FileOutputStream> stream(f.createOutputStream());
    if (stream == nullptr) { error = "Cannot write " + f.getFullPathName(); return {}; }
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(stream.get(), snd->sampleRate, 2, 24, {}, 0));
    if (w == nullptr) { error = "WAV writer failed"; return {}; }
    stream.release();
    w->writeFromAudioSampleBuffer(out, 0, n);
    return f;
}

void HPSamplerProcessor::renderResult()
{
    if (project.state().events.empty()) { resultAudio.reset(); resultRevision = project.revision(); return; }
    renderer.finish(30000);
    std::array<const PadSound*, kNumPads> sounds {};
    for (int i = 0; i < kNumPads; ++i) sounds[(size_t) i] = engine.padSound(i);
    auto out = std::make_shared<juce::AudioBuffer<float>>();
    Engine::renderOffline(*buildSnapshot(), sounds, engineRate, *out, 0.0);
    resultAudio = out;
    resultRevision = project.revision();
}

// --------------------------------------------------------------------------------------------
// bridge

bool HPSamplerProcessor::exportSamplerContext(juce::File& written, juce::String& error)
{
    hpbridge::FileSnapshotTransport t;
    const auto snap = BridgeAdapter::buildSamplerContext(project, ++contextRevision, instanceId);
    written = t.getExchangeDirectory().getChildFile("hp.sample-context.v1.json");
    const auto r = t.publishSamplerContext(snap, written);
    if (!r.ok) { error = r.error; return false; }
    bridgeStatus = "Context snapshot rev " + juce::String(contextRevision) + " exported (file mode)";
    return true;
}

bool HPSamplerProcessor::importDrumGuide(const juce::File& f, juce::String& error)
{
    hpbridge::FileSnapshotTransport t;
    hpbridge::DrumGuideSnapshot g;
    const auto r = t.loadDrumGuide(f, g);
    if (!r.ok) { error = r.error; return false; }
    linkedSlot = juce::File();
    guide = BridgeAdapter::fromDrumGuide(g, "file " + f.getFileName());
    bridgeStatus = "Drum guide imported (file) rev " + juce::String(g.revision);
    listeners.call([](Listener& l) { l.projectChanged(); });
    return true;
}

std::vector<hpbridge::BridgePeerInfo> HPSamplerProcessor::discoverHpdg()
{
    return hpbridge::HamloLinkReader::discoverLiveHpdgInstances();
}

bool HPSamplerProcessor::linkHpdgGuide(const hpbridge::BridgePeerInfo& peer, juce::String& error)
{
    hpbridge::DrumGuideSnapshot g;
    const auto r = hpbridge::HamloLinkReader::readDrumGuideFromSlot(peer.backingFile, g);
    if (!r.ok) { error = r.error; return false; }
    linkedSlot = peer.backingFile;
    guide = BridgeAdapter::fromDrumGuide(g, "HPDG live (read-only)");
    bridgeStatus = "HPDG guide linked (read-only) rev " + juce::String(g.revision);
    listeners.call([](Listener& l) { l.projectChanged(); });
    return true;
}

void HPSamplerProcessor::sendContextNow()
{
    if (session == nullptr) return;
    if (contextJobRunning) { contextDirty = true; return; } // sent again when the running one is published
    contextDirty = false;
    const auto rev = session->getPublishedRevision() + 1;
    const auto state = project.state();
    std::array<std::shared_ptr<const SourceData>, kNumSources> sources;
    for (int i = 0; i < kNumSources; ++i) sources[(size_t) i] = project.sourceDataForSlot(i);
    const auto generation = contextGeneration;
    const auto id = instanceId;
    contextJobRunning = true;
    contextPool.addJob([this, flag = alive, state, sources, generation, id, rev]()
    {
        if (!*flag) return;
        Project input;
        input.replaceState(state, true);
        for (const auto& source : sources) if (source) input.setSourceData(source);
        auto snap = BridgeAdapter::buildSamplerContext(input, rev, id);
        juce::MessageManager::callAsync([this, flag, snap = std::move(snap), generation]() mutable
        {
            if (!*flag) return;
            contextJobRunning = false;
            if (generation != contextGeneration) { contextDirty = true; return; }
            publishContext(std::move(snap));
        });
    });
}

void HPSamplerProcessor::publishContext(hpbridge::SamplerContextSnapshot snap)
{
    if (session == nullptr) return;
    const auto check = hpbridge::BridgeValidator::validate(snap);
    if (!check.ok) { setStatus("Context not sent: " + check.error); return; }
    const auto json = hpbridge::BridgeValidator::toJson(snap);
    if (json.getNumBytesAsUTF8() > hpbridge::kSlotPayloadBytes)
    { setStatus("Context exceeds the bridge payload limit"); return; }
    const auto rev = session->publish(hpbridge::kSamplerContextSchemaV1, json);
    bridgeStatus = "HP Bridge: " + session->getStatusText() + "  |  context rev " + juce::String(rev)
                   + (session->getPartnerAckRevision() > 0 ? "  (HPDG has rev " + juce::String(session->getPartnerAckRevision()) + ")" : juce::String());
    listeners.call([](Listener& l) { l.statusChanged(); });
}

void HPSamplerProcessor::updateBridgeName()
{
    // "HPSAMPLER - Piano" helps picking the right instance in HPDG when several are open
    juce::String n = "HPSAMPLER";
    for (const auto& s : project.state().sources)
        if (!s.empty()) { n << " - " << s.name.substring(0, 24); break; }
    if (n != bridgeName) { bridgeName = n; session->setDisplayName(n); }
}

void HPSamplerProcessor::unlinkGuide()
{
    linkedSlot = juce::File();
    guide = GuideOverlay {};
    bridgeStatus = {};
    listeners.call([](Listener& l) { l.projectChanged(); });
}

// --------------------------------------------------------------------------------------------
// state

void HPSamplerProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    const auto json = Serialization::toJson(project.state());
    destData.replaceAll(json.toRawUTF8(), json.getNumBytesAsUTF8());
}

void HPSamplerProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    const auto json = juce::String::fromUTF8(static_cast<const char*>(data), sizeInBytes);
    juce::MessageManager::callAsync([this, json]
    {
        ProjectState s;
        juce::String err;
        if (!Serialization::fromJson(json, s, err)) { setStatus("State not restored: " + err); return; }
        project.replaceState(s, true);
        for (int i = 0; i < kNumSources; ++i)
        {
            const auto& src = s.sources[(size_t) i];
            if (src.empty()) continue;
            const juce::File f(src.filePath);
            if (f.existsAsFile()) { loading[(size_t) i] = true; restoredSlot[(size_t) i] = true; loader.load(i, f, src.id); }
            else setStatus("SRC " + juce::String(i + 1) + " missing: " + src.filePath + " - use LOAD to relink");
        }
    });
}
} // namespace hps

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new hps::HPSamplerProcessor(); }
