// Real processor + SRC context menu, with a small deterministic stem cache (no HPStems inference).
#include <iostream>
#include "app/PluginEditor.h"

using namespace hps;
namespace
{
int checks = 0, failures = 0;
void check(bool ok, const char* message)
{
    ++checks;
    if (!ok) { ++failures; std::cout << "FAIL: " << message << std::endl; }
}
void pump(int ms = 30) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); }
bool waitFor(const std::function<bool()>& ready)
{
    for (int i = 0; i < 2000 && !ready(); ++i) pump();
    return ready();
}
bool writeWav(const juce::File& file, const juce::AudioBuffer<float>& audio)
{
    auto stream = file.createOutputStream();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(stream ? wav.createWriterFor(stream.get(), 44100, 2, 32, {}, 0) : nullptr);
    if (!writer) return false;
    stream.release();
    return writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
}
bool matches(const HPSamplerProcessor& proc, int slot, const juce::AudioBuffer<float>& expected, float gain = 1.0f)
{
    const auto data = proc.project.sourceDataForSlot(slot);
    if (!data || !data->audio || data->audio->getNumSamples() != expected.getNumSamples()) return false;
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < expected.getNumSamples(); i += 17)
            if (std::abs(data->audio->getSample(c, i) - gain * expected.getSample(c, i)) > 1e-6f) return false;
    return true;
}
void snapshot(juce::Component& component, const juce::File& file)
{
    juce::FileOutputStream stream(file);
    juce::PNGImageFormat().writeImageToStream(component.createComponentSnapshot(component.getLocalBounds()), stream);
}
struct Fixture
{
    juce::File out = juce::File::getCurrentWorkingDirectory().getChildFile("source-copy-check").getChildFile(newId());
    juce::File cache;
    ~Fixture()
    {
        // Only this fixture's six generated cache files; never touch a user's stem cache.
        if (cache == juce::File()) return;
        for (int k = 0; k < kNumStems; ++k) cache.getChildFile(stemFileName(k) + ".wav").deleteFile();
        cache.getChildFile("stems.json").deleteFile();
        cache.getChildFile("notes.json").deleteFile();
        cache.deleteFile();
    }
};
}

int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    Fixture fixture;
    fixture.out.createDirectory();
    const auto file = fixture.out.getChildFile("copy-test-120bpm-Cmin.wav");
    std::array<juce::AudioBuffer<float>, kNumStems> audio;
    juce::AudioBuffer<float> song(2, 44100);
    song.clear();
    for (int k = 0; k < kNumStems; ++k)
    {
        audio[(size_t) k].setSize(2, 44100);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < 44100; ++i)
                audio[(size_t) k].setSample(c, i, 0.1f * std::sin((float) (juce::MathConstants<double>::twoPi * (110 << k) * i / 44100.0)));
        for (int c = 0; c < 2; ++c) song.addFrom(c, 0, audio[(size_t) k], c, 0, 44100);
    }
    if (!writeWav(file, song)) { std::cout << "Cannot write fixture WAV" << std::endl; return 2; }
    std::cout << "Loading fixture song" << std::endl;

    HPSamplerProcessor proc;
    proc.prepareToPlay(44100, 256);
    check(!proc.copySource(0, 1) && !proc.canCopySource(-1, 4), "empty / invalid sources cannot be copied");
    proc.loadSource(0, file);
    check(!proc.canCopySource(0, 1), "analysis in progress disables copying");
    if (!waitFor([&] { return !proc.isSourceLoading(0) && proc.project.sourceDataForSlot(0) != nullptr; }))
    { std::cout << "Source load timed out: " << proc.status << std::endl; return 2; }
    std::cout << "Copying song without stems" << std::endl;
    const auto original = proc.project.sourceDataForSlot(0);
    proc.project.edit("Source overrides", [](ProjectState& s)
    {
        auto& src = s.sources[0];
        src.bpmOverride = 123; src.originOverride = 0.125; src.keyOverrideRoot = 5; src.keyOverrideMode = 1;
        src.gainDb = -2; src.pan = 0.3f; src.lowCutHz = 80; src.highCutHz = 12000;
    });
    proc.ui.src[0].selStart = 100; proc.ui.src[0].selEnd = 1000;
    proc.assignToPad(0, 0, 0, 44100);
    const auto settings = proc.project.state().settings;
    check(proc.copySource(0, 3), "a song without stems can be copied");
    check(proc.project.sourceDataForSlot(3)->audio == original->audio, "decoded audio is reused without another decode");
    check(proc.project.sourceDataForSlot(3)->analysis.ready, "finished source analysis is copied");
    proc.project.undo();
    check(proc.project.state().sources[3].empty(), "copy is one undo step");
    proc.project.redo();
    check(!proc.project.state().sources[3].empty(), "redo restores the copy");
    proc.clearSource(3);

    fixture.cache = StemSeparator::cacheDirFor(proc.project.state().sources[0], *original);
    if (fixture.cache.exists()) { fixture.cache = {}; std::cout << "Cache already exists" << std::endl; return 2; }
    fixture.cache.createDirectory();
    for (int k = 0; k < kNumStems; ++k) if (!writeWav(fixture.cache.getChildFile(stemFileName(k) + ".wav"), audio[(size_t) k])) return 2;
    fixture.cache.getChildFile("stems.json").replaceWithText("{}");
    fixture.cache.getChildFile("notes.json").replaceWithText(R"({"format":"hp.notes.v1","stems":{"bass":[[0,0.5,40,0.8]],"vocals":[[0.1,0.6,64,0.9]],"other":[]}})");
    proc.loadCachedStems(0);
    std::cout << "Loading fixture stems" << std::endl;
    check(!proc.canCopySource(0, 1), "an active stem load disables copying");
    if (!waitFor([&] { return proc.stems.state(0) == StemSeparator::State::Ready; }))
    { std::cout << "Stems timed out: " << proc.stems.error(0) << std::endl; return 2; }
    proc.project.edit("Bass only", [](ProjectState& s) { s.sources[0].stemMute.fill(true); s.sources[0].stemMute[kStemBass] = false; });
    check(waitFor([&] { return matches(proc, 0, audio[kStemBass]); }), "SRC 1 plays only bass before copying");

    proc.ui.view = 0;
    std::unique_ptr<juce::AudioProcessorEditor> editor(proc.createEditor());
    editor->setSize(1440, 880);
    NavButton* sourceButton = nullptr;
    for (auto* child : editor->getChildren())
        if (auto* nav = dynamic_cast<NavButton*>(child); nav && nav->getTooltip().startsWith("Show source 1 ")) sourceButton = nav;
    auto openMenu = [&]() -> juce::Component*
    {
        if (!sourceButton) return nullptr;
        auto source = juce::Desktop::getInstance().getMainMouseSource();
        const juce::Point<float> pos(10, 10);
        const auto now = juce::Time::getCurrentTime();
        sourceButton->mouseDown(juce::MouseEvent(source, pos, juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier),
            1.0f, 0, 0, 0, 0, sourceButton, sourceButton, now, pos, now, 1, false));
        return juce::Component::getCurrentlyModalComponent();
    };
    juce::Component::SafePointer<juce::Component> menu = openMenu();
    std::cout << "Checking SRC menu and independent mixes" << std::endl;
    check(menu != nullptr && proc.ui.view == 0, "right-click opens the SRC menu without navigating away");
    if (!menu) return 2;
    menu->exitModalState(2); // the real async callback: Copy to -> SRC 2
    pump();
    check(!proc.project.state().sources[1].empty(), "SRC context menu copies to the selected destination");
    if (proc.project.state().sources[1].empty()) return 2;
    const auto src = proc.project.state().sources[0], copy = proc.project.state().sources[1];
    check(copy.id != src.id && copy.filePath == src.filePath && copy.name == src.name, "same song with a new source ID");
    check(copy.colour == sourceColour(1) && copy.colour != src.colour, "destination keeps its colour");
    check(copy.bpmOverride == 123 && copy.originOverride == 0.125 && copy.keyOverrideRoot == 5 && copy.keyOverrideMode == 1,
          "tempo, key and beat-1 overrides are copied");
    check(copy.gainDb == -2 && copy.pan == 0.3f && copy.lowCutHz == 80 && copy.highCutHz == 12000, "lane controls are copied");
    check(proc.ui.src[1].selStart == 100 && proc.ui.src[1].selEnd == 1000, "selection is copied into an independent view");
    check(proc.project.padsUsingSource(1).empty() && proc.project.padsUsingSource(0).size() == 1, "pads are not duplicated");
    check(proc.project.state().settings.anchorSrc == settings.anchorSrc && proc.project.state().settings.bpm == settings.bpm,
          "copying keeps the project anchor and tempo");
    check(proc.stems.state(1) == StemSeparator::State::Ready, "copied stems are ready immediately");
    const auto firstSet = proc.stems.stems(0), secondSet = proc.stems.stems(1);
    if (!firstSet || !secondSet) return 2;
    for (int k = 0; k < kNumStems; ++k) check(firstSet->stems[(size_t) k] == secondSet->stems[(size_t) k], "ready stem audio is shared");
    check(firstSet->notes == secondSet->notes && secondSet->sourceId == copy.id, "transcribed notes are reused with the copy's ID");
    check(waitFor([&] { return matches(proc, 1, audio[kStemBass]); }), "copy initially plays the same bass mix");
    proc.project.edit("Voice only in copy", [](ProjectState& s)
    {
        s.sources[1].stemMute.fill(true); s.sources[1].stemMute[kStemVox] = false; s.sources[1].stemDb[kStemVox] = -3;
    });
    const float voxGain = (float) dbToGain(-3);
    check(waitFor([&] { return matches(proc, 1, audio[kStemVox], voxGain); }), "SRC 2 plays only voice at its own level");
    check(matches(proc, 0, audio[kStemBass]) && proc.project.state().sources[0].stemMute[kStemVox], "SRC 1 still plays bass");
    const auto revision = proc.project.revision();
    check(!proc.copySource(0, 1) && !proc.copySource(0, 0) && !proc.copySource(4, 2) && proc.project.revision() == revision,
          "occupied, same and invalid targets cannot be overwritten");
    check(proc.copySource(1, 2), "a copy can be copied to another empty SRC");
    proc.project.undo();
    check(proc.project.state().sources[2].empty() && matches(proc, 1, audio[kStemVox], voxGain), "undo copy leaves its source untouched");
    proc.project.redo();
    check(waitFor([&] { return matches(proc, 2, audio[kStemVox], voxGain); }), "redo restores the independent stem mix");

    menu = openMenu();
    if (!menu) return 2;
    menu->keyPressed(juce::KeyPress(juce::KeyPress::downKey));
    menu->keyPressed(juce::KeyPress(juce::KeyPress::rightKey));
    if (menu == nullptr) return 2;
    snapshot(*menu.getComponent(), fixture.out.getChildFile("copy_menu.png"));
    snapshot(*editor, fixture.out.getChildFile("bass_src1.png"));
    int menuIndex = 0;
    auto& desktop = juce::Desktop::getInstance();
    for (int i = 0; i < desktop.getNumComponents(); ++i)
        if (auto* window = desktop.getComponent(i); window && window->isVisible())
            snapshot(*window, fixture.out.getChildFile("menu_" + juce::String(menuIndex++) + ".png"));
    proc.loadSource(3, file); // target was empty when the menu opened, now it is occupied / loading
    const auto loadingId = proc.project.state().sources[3].id;
    menu->exitModalState(4);
    pump();
    check(proc.project.state().sources[3].id == loadingId, "async menu rechecks a destination occupied after opening");
    check(waitFor([&] { return !proc.isSourceLoading(3); }), "newly occupied source finishes loading");

    juce::MemoryBlock state;
    proc.getStateInformation(state);
    HPSamplerProcessor restored;
    restored.prepareToPlay(44100, 256);
    restored.setStateInformation(state.getData(), (int) state.getSize());
    check(waitFor([&]
    {
        return restored.stems.state(0) == StemSeparator::State::Ready && restored.stems.state(1) == StemSeparator::State::Ready
            && restored.stems.state(2) == StemSeparator::State::Ready && matches(restored, 0, audio[kStemBass])
            && matches(restored, 1, audio[kStemVox], voxGain) && matches(restored, 2, audio[kStemVox], voxGain);
    }), "DAW state restores bass and voice independently from the existing cache");
    proc.clearSource(0);
    check(matches(proc, 1, audio[kStemVox], voxGain) && proc.stems.state(1) == StemSeparator::State::Ready,
          "clearing the original keeps the copy and its ready stems");
    check(proc.copySource(1, 0), "a freed source slot can be reused");
    check(waitFor([&] { return matches(proc, 0, audio[kStemVox], voxGain); }), "reused slot plays the copied mix");
    proc.loadSource(1, file);
    check(waitFor([&] { return !proc.isSourceLoading(1); }) && matches(proc, 2, audio[kStemVox], voxGain),
          "replacing one song keeps other copies independent");

    // The exported MAIN melody must contain the voice's recognised pitch, not this pad's MIDI address.
    proc.assignToPad(0, 2, 0, 44100);
    proc.project.edit("Melody export", [](ProjectState& st)
    {
        st.settings.sync = SyncMode::Off; st.settings.pitch = 0;
        st.events = { { newId(), 0, 0, -1, 240, 1 } };
    });
    juce::String midiError;
    const auto melodyFile = proc.writeMelodyMidiDragFile(midiError);
    juce::MidiFile melody;
    { juce::FileInputStream stream(melodyFile); check(stream.openedOk() && melody.readFrom(stream), "MAIN melody drag produces a valid MIDI file"); }
    int melodyNotes = 0;
    bool actualPitch = true;
    for (int t = 0; t < melody.getNumTracks(); ++t)
        for (const auto* e : *melody.getTrack(t))
            if (e->message.isNoteOn()) { ++melodyNotes; actualPitch = actualPitch && e->message.getNoteNumber() == 64; }
    check(melodyNotes == 1 && actualPitch, "MAIN melody exports the recognised VOX note, not pad 01's trigger pitch");
    check(proc.exportMelodyMidi(fixture.out.getChildFile("main_melody.mid"), midiError), "MAIN melody Save and Drag use the same export");
    melodyFile.deleteFile();
    const auto padFile = proc.writeDragFile(true, midiError);
    juce::MidiFile padMidi;
    { juce::FileInputStream stream(padFile); check(stream.openedOk() && padMidi.readFrom(stream), "pad-trigger MIDI remains available"); }
    bool foundPadPitch = false;
    for (int t = 0; t < padMidi.getNumTracks(); ++t)
        for (const auto* e : *padMidi.getTrack(t))
            foundPadPitch = foundPadPitch || (e->message.isNoteOn() && e->message.getNoteNumber() == padMidiNote(0));
    check(foundPadPitch, "PAD MIDI preserves the original pad mapping");
    padFile.deleteFile();

    for (auto* child : editor->getChildren())
        if (auto* nav = dynamic_cast<NavButton*>(child); nav && nav->getTooltip().startsWith("MAIN:")) nav->onClick();
    juce::TextButton* midiButton = nullptr;
    for (auto* child : editor->getChildren())
        if (auto* pattern = dynamic_cast<PatternView*>(child))
            for (auto* control : pattern->getChildren())
                if (auto* button = dynamic_cast<juce::TextButton*>(control); button && button->getButtonText() == "MELODY MIDI") midiButton = button;
    check(midiButton != nullptr && proc.ui.mainMidiMelody, "MAIN defaults to an explicitly labelled MELODY MIDI button");
    const auto openMidiMenu = [&]() -> juce::Component*
    {
        if (!midiButton) return nullptr;
        const auto now = juce::Time::getCurrentTime();
        const juce::Point<float> pos(10, 10);
        static_cast<juce::Component*>(midiButton)->mouseDown(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), pos,
            juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier), 1.0f, 0, 0, 0, 0, midiButton, midiButton, now, pos, now, 1, false));
        return juce::Component::getCurrentlyModalComponent();
    };
    menu = openMidiMenu();
    check(menu != nullptr, "right-click MIDI opens its export-mode menu");
    if (menu != nullptr)
    {
        snapshot(*menu.getComponent(), fixture.out.getChildFile("midi_menu.png"));
        menu->exitModalState(2); pump();
        check(!proc.ui.mainMidiMelody && midiButton->getButtonText() == "PAD MIDI", "MIDI menu selects the pad-trigger mode");
        menu = openMidiMenu();
        if (menu != nullptr) { menu->exitModalState(1); pump(); }
        check(proc.ui.mainMidiMelody && midiButton->getButtonText() == "MELODY MIDI", "MIDI menu switches back to the melody mode");
    }
    snapshot(*editor, fixture.out.getChildFile("main_melody.png"));
    editor.reset();
    std::cout << checks - failures << "/" << checks << " source copy checks passed; screenshots: " << fixture.out.getFullPathName() << std::endl;
    return failures ? 1 : 0;
}
