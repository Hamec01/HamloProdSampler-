// Renders the screens of the HPSAMPLER tutorial (docs / site) to PNG: the real editor in prepared states.
// Usage: HPSAMPLER_TutorialShot <outDir> <src1>[@bpm] [src2[@bpm]]   (sources with cached stems show STEMS and MIDI;
// @bpm = the tempo the user set with SRC BPM / TAP)
#include <juce_audio_utils/juce_audio_utils.h>
#include "app/PluginProcessor.h"
#include "app/PluginEditor.h"

using namespace hps;

namespace
{
constexpr int kW = 1560, kH = 900;

void shot(juce::Component& c, const juce::File& f)
{
    auto img = c.createComponentSnapshot(c.getLocalBounds(), true, 1.0f);
    f.deleteFile();
    juce::FileOutputStream os(f);
    juce::PNGImageFormat().writeImageToStream(img, os);
    std::printf("%s\n", f.getFileName().toRawUTF8());
}
} // namespace

class TutorialShotApp : public juce::JUCEApplicationBase, private juce::Timer
{
public:
    const juce::String getApplicationName() override { return "HPSAMPLER_TutorialShot"; }
    const juce::String getApplicationVersion() override { return "1"; }
    bool moreThanOneInstanceAllowed() override { return true; }
    void anotherInstanceStarted(const juce::String&) override {}
    void suspended() override {}
    void resumed() override {}
    void systemRequestedQuit() override { quit(); }
    void unhandledException(const std::exception*, const juce::String&, int) override {}
    void shutdown() override { ed.reset(); proc.reset(); }

    void initialise(const juce::String&) override
    {
        args = juce::StringArray::fromTokens(getCommandLineParameters(), true);
        args.trim();
        for (auto& a : args) a = a.unquoted();
        if (args.size() < 2) { quit(); return; }
        out = juce::File(args[0]);
        out.createDirectory();
        proc.reset(dynamic_cast<HPSamplerProcessor*>(createPluginFilter()));
        proc->prepareToPlay(48000.0, 512);
        numSources = juce::jmin(2, args.size() - 1);
        for (int i = 0; i < numSources; ++i)
        {
            auto a = args[i + 1];
            if (a.containsChar('@')) { userBpm[(size_t) i] = a.fromLastOccurrenceOf("@", false, false).getDoubleValue(); a = a.upToLastOccurrenceOf("@", false, false); }
            proc->loadSource(i, juce::File(a));
        }
        buildScenes();
        startTimer(100);
    }

private:
    struct Scene { juce::String file; std::function<void()> prepare; };
    std::vector<Scene> scenes;
    size_t sceneIndex = 0;

    bool padsRendering() const
    {
        for (int i = 0; i < kNumPads; ++i) if (proc->isPadRendering(i)) return true;
        return false;
    }

    void timerCallback() override
    {
        ++ticks;
        if (stage == 0) // sources decoded + analysed
        {
            bool busy = false;
            for (int i = 0; i < numSources; ++i) busy = busy || proc->isSourceLoading(i);
            if (busy && ticks < 1200) return;
            for (int i = 0; i < numSources; ++i) if (proc->stemsCached(i)) proc->loadCachedStems(i);
            stage = 1; ticks = 0; return;
        }
        if (stage == 1) // stems + their notes
        {
            bool waiting = false;
            for (int i = 0; i < numSources; ++i) waiting = waiting || (proc->stemsCached(i) && !proc->stemMidiAvailable(i));
            if (waiting && ticks < 400) return;
            for (int i = 0; i < numSources; ++i)
            {
                auto d = proc->project.sourceDataForSlot(i);
                std::printf("src %d: stems %d, MIDI %d, bpm %.1f conf %.2f\n", i + 1, (int) proc->stemsCached(i), (int) proc->stemMidiAvailable(i),
                            d ? d->analysis.bpm : 0.0, d ? (double) d->analysis.bpmConfidence : 0.0);
            }
            setup();
            stage = 2; ticks = 0; return;
        }
        if (stage == 2) // pads rendered
        {
            if (padsRendering() && ticks < 600) return;
            stage = 3; ticks = 0; sceneIndex = 0; startScene(); return;
        }
        if (stage == 3 && ticks > 4)
        {
            if (padsRendering() && ticks < 300) return;
            shot(*ed, out.getChildFile(scenes[sceneIndex].file));
            if (++sceneIndex >= scenes.size()) { stopTimer(); quit(); return; }
            startScene();
        }
    }

    void startScene()
    {
        ed.reset();
        auto& ui = proc->ui;
        // a calm default every scene starts from
        ui.view = 0; ui.mainTab = 0; ui.bank = 0; ui.editBank = -1; ui.editingPad = -1;
        ui.padMode = UiState::PadMode::Perform; ui.inspectorOpen = false; ui.padRows = false;
        scenes[sceneIndex].prepare();
        ed.reset(proc->createEditor());
        ed->setSize(kW, kH);
        ticks = 0;
    }

    int64_t beatFrames(int slot) const
    {
        auto d = proc->project.sourceDataForSlot(slot);
        const double user = proc->project.state().sources[(size_t) slot].bpmOverride;
        const double bpm = user > 0 ? user : d != nullptr && d->analysis.bpm > 0 ? d->analysis.bpm : 90.0;
        return (int64_t) ((d != nullptr ? d->sampleRate : 44100.0) * 60.0 / juce::jlimit(60.0, 200.0, bpm));
    }

    std::vector<ChopCandidate> chops(int slot, double fromBeat, double toBeat, int count)
    {
        auto d = proc->project.sourceDataForSlot(slot);
        if (d == nullptr) return {};
        const auto beat = beatFrames(slot);
        SpotParams p;
        p.maxSpots = count;
        return ChopEngine::findSpots(*d, (int64_t) (beat * fromBeat), juce::jmin(d->numFrames, (int64_t) (beat * toBeat)), p,
                                     proc->gridForSource(slot));
    }

    void setup()
    {
        proc->project.edit("SRC BPM", [this](ProjectState& s)
        {
            for (int i = 0; i < numSources; ++i) if (userBpm[(size_t) i] > 0) s.sources[(size_t) i].bpmOverride = userBpm[(size_t) i];
        });
        proc->useSourceAsAnchor(0);
        // bank A: 16 chops of SRC 1, bank B: 12 of SRC 2
        auto a = chops(0, 32, 96, 16);
        proc->mapCandidatesToEmptyPads(0, a, 0);
        proc->ui.src[0].candidates = a;
        if (numSources > 1)
        {
            auto b = chops(1, 16, 64, 12);
            proc->mapCandidatesToEmptyPads(1, b, kPadsPerBank);
            proc->ui.src[1].candidates = b;
        }
        for (int i = 0; i < numSources; ++i) // zoom to the chopped part
        {
            const auto& c = proc->ui.src[(size_t) i].candidates;
            if (c.empty()) continue;
            int64_t from = c.front().start, to = c.front().end;
            for (const auto& x : c) { from = juce::jmin(from, x.start); to = juce::jmax(to, x.end); }
            proc->ui.src[(size_t) i].viewStart = juce::jmax(0.0, (double) from - (double) (to - from) * 0.08);
            proc->ui.src[(size_t) i].viewLen = (double) (to - from) * 1.16;
        }
        if (!a.empty()) { proc->ui.src[0].selStart = a[2].start; proc->ui.src[0].selEnd = a[2].end; proc->ui.src[0].selectedCandidate = 2; }

        proc->project.edit("tutorial", [this](ProjectState& s)
        {
            s.pads[0].s.chokeGroup = 1; s.pads[1].s.chokeGroup = 1; s.pads[2].s.chokeGroup = 1; s.pads[3].s.chokeGroup = 1;
            s.pads[4].s.playMode = (int) PlayMode::Gate;
            s.pads[5].s.loop = true;
            s.pads[6].s.reverse = true;
            s.pads[7].s.pitch = 12.0f;
            s.pads[1].s.gainDb = -3.0f; s.pads[2].s.pan = -0.4f;
            s.settings.patternBars = 4;
            // a boom-bap-ish pattern over 4 bars: A chops on the beats, B answers on the off-beats
            const int a[] = { 0, 1, 2, 3, 0, 4, 2, 5 };
            for (int bar = 0; bar < 4; ++bar)
                for (int i = 0; i < 8; ++i)
                {
                    const int64_t t = (int64_t) bar * kTicksPerBar + (int64_t) i * kPPQ / 2;
                    if (i % 2 == 1 && (i + bar) % 3 == 0) continue;
                    s.events.push_back({ newId(), a[i] + (bar == 3 && i > 5 ? 8 : 0), t, -1, kPPQ / 2, i % 2 == 0 ? 0.95f : 0.7f });
                }
            if (numSources > 1)
                for (int bar = 0; bar < 4; ++bar)
                {
                    s.events.push_back({ newId(), kPadsPerBank + bar % 4, (int64_t) bar * kTicksPerBar + kPPQ * 3 / 4, -1, kPPQ, 0.8f });
                    s.events.push_back({ newId(), kPadsPerBank + 4 + bar % 3, (int64_t) bar * kTicksPerBar + kPPQ * 5 / 2, -1, kPPQ / 2, 0.75f });
                }
        });
        proc->ui.selectedPad = 2;
    }

    void buildScenes()
    {
        auto& ui = proc->ui;
        scenes.push_back({ "01_src_hero.png", [] {} });
        scenes.push_back({ "02_src_split.png", [&ui] { ui.src[0].display = 2; } });
        scenes.push_back({ "03_src_spectrum.png", [&ui] { ui.src[0].display = 1; } });
        scenes.push_back({ "04_stems_mix.png", [this, &ui]
        {
            ui.src[0].display = 0;
            proc->project.edit("stems", [](ProjectState& s)
            {
                s.sources[0].stemMute[2] = true;   // VOX off
                s.sources[0].stemDb[0] = -12.0f;   // DRUMS down
                s.sources[0].stemDb[1] = 4.0f;     // BASS up
            });
        } });
        scenes.push_back({ "05_main_lanes.png", [this, &ui]
        {
            proc->project.edit("stems back", [](ProjectState& s) { s.sources[0].stemMute = {}; s.sources[0].stemDb = {}; });
            ui.view = -1;
        } });
        scenes.push_back({ "06_main_padrows.png", [&ui] { ui.view = -1; ui.padRows = true; } });
        scenes.push_back({ "07_pad_edit.png", [&ui] { ui.view = 0; ui.inspectorOpen = true; ui.selectedPad = 2; ui.editingPad = 2; } });
        scenes.push_back({ "08_bank_edit.png", [&ui] { ui.view = -1; ui.inspectorOpen = true; ui.editBank = 0; } });
        scenes.push_back({ "09_cut_pick.png", [&ui] { ui.view = 0; ui.padMode = UiState::PadMode::Cut; ui.cutPaint = 1; } });
        scenes.push_back({ "10_bank_b.png", [&ui] { ui.view = 1; ui.bank = 1; ui.selectedPad = kPadsPerBank + 1; } });
        scenes.push_back({ "11_result.png", [this, &ui] { ui.view = -1; ui.mainTab = 1; proc->renderResult(); } });
        scenes.push_back({ "12_empty.png", [this, &ui]
        {
            // a fresh instance: nothing loaded (shown last, the project is not needed after it)
            for (int i = 0; i < kNumSources; ++i) proc->clearSource(i);
            ui.view = -1;
        } });
    }

    juce::StringArray args;
    juce::File out;
    std::unique_ptr<HPSamplerProcessor> proc;
    std::unique_ptr<juce::AudioProcessorEditor> ed;
    int numSources = 1, stage = 0, ticks = 0;
    std::array<double, 2> userBpm {};
};

START_JUCE_APPLICATION(TutorialShotApp)
