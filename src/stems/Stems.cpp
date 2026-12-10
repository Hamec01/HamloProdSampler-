#include "stems/Stems.h"

namespace hps
{
juce::String stemLabel(int stem)
{
    static const char* n[kNumStems] = { "DRUMS", "BASS", "VOX", "INST" };
    return stem >= 0 && stem < kNumStems ? n[stem] : "";
}

juce::String stemFileName(int stem)
{
    static const char* n[kNumStems] = { "drums", "bass", "vocals", "other" };
    return stem >= 0 && stem < kNumStems ? n[stem] : "";
}

std::shared_ptr<juce::AudioBuffer<float>> mixStems(const StemSet& set, const SourceSlot& slot, int64_t frames)
{
    auto out = std::make_shared<juce::AudioBuffer<float>>(2, (int) frames);
    out->clear();
    for (int k = 0; k < kNumStems; ++k)
    {
        const auto& b = set.stems[(size_t) k];
        if (b == nullptr || slot.stemMute[(size_t) k] || slot.stemDb[(size_t) k] <= kStemMinDb) continue;
        const float g = (float) dbToGain(slot.stemDb[(size_t) k]);
        const int n = (int) juce::jmin<int64_t>(frames, b->getNumSamples());
        for (int c = 0; c < 2; ++c)
            juce::FloatVectorOperations::addWithMultiply(out->getWritePointer(c), b->getReadPointer(juce::jmin(c, b->getNumChannels() - 1)), g, n);
    }
    return out;
}

// --------------------------------------------------------------------------------------------

bool bassStemAudible(const SourceSlot& slot)
{
    return stemAudible(slot, kStemBass);
}

bool stemAudible(const SourceSlot& slot, int stem)
{
    return !(slot.stemsOn && (slot.stemMute[(size_t) stem] || slot.stemDb[(size_t) stem] <= kStemMinDb));
}

bool stemNotesToMidi(const SourceSlot& slot, const SourceNotes& notes, double bpm, double originSeconds, int transpose, StemMidi& out,
                     double fileBpm)
{
    out = {};
    if (bpm <= 20.0) return false;
    struct Part { int stem; const std::vector<SourceNote>* list; int channel; };
    std::vector<Part> parts;
    for (const Part p : { Part { kStemBass, &notes.bassLine, 1 }, Part { kStemVox, &notes.vox, 2 }, Part { kStemInst, &notes.inst, 3 } })
        if (stemAudible(slot, p.stem) && !p.list->empty()) parts.push_back(p);
    if (parts.empty()) return false;

    const double beatSec = 60.0 / bpm, barSec = 4.0 * beatSec;
    double first = originSeconds;
    for (const auto& p : parts) for (const auto& n : *p.list) first = std::min(first, n.start);
    // notes before beat 1 (a pickup) start one or more whole bars earlier: the bar grid stays on beat 1
    const double zero = originSeconds - std::ceil((originSeconds - first) / barSec - 1.0e-9) * barSec;
    const auto ticks = [&](double sec) { return (sec - zero) / beatSec * kPPQ; };

    juce::MidiMessageSequence tempo;
    // positions are in beats of the source; the file plays them at the project tempo, as MAIN stretches the pads
    tempo.addEvent(juce::MidiMessage::tempoMetaEvent((int) std::llround(60000000.0 / (fileBpm > 20.0 ? fileBpm : bpm))), 0);
    tempo.addEvent(juce::MidiMessage::timeSignatureMetaEvent(4, 4), 0);
    out.file.setTicksPerQuarterNote(kPPQ);
    for (const auto& p : parts)
    {
        juce::MidiMessageSequence seq;
        if (parts.size() == 1) seq.addSequence(tempo, 0);
        seq.addEvent(juce::MidiMessage::textMetaEvent(3, stemLabel(p.stem)), 0); // track name
        for (const auto& n : *p.list)
        {
            const int midi = n.midi + transpose;
            if (midi < 0 || midi > 127 || n.end <= n.start) continue;
            const double on = ticks(n.start), off = std::max(on + 1.0, ticks(n.end));
            const auto vel = (juce::uint8) juce::jlimit(1, 127, juce::roundToInt(40.0f + 87.0f * juce::jlimit(0.0f, 1.0f, n.amp)));
            seq.addEvent(juce::MidiMessage::noteOn(p.channel, midi, vel), std::round(on));
            seq.addEvent(juce::MidiMessage::noteOff(p.channel, midi), std::round(off));
            ++out.notes;
        }
        seq.updateMatchedPairs();
        if (parts.size() > 1 && out.file.getNumTracks() == 0) out.file.addTrack(tempo); // type 1: tempo track first
        out.file.addTrack(seq);
        out.stems.add(stemLabel(p.stem));
    }
    return out.notes > 0;
}

bool stemNotesInChunkToMidi(const SourceSlot& slot, const SourceNotes& notes, double startSec, double endSec, double timeRatio,
                            bool reverse, int transpose, double fileBpm, StemMidi& out)
{
    out = {};
    if (endSec <= startSec || timeRatio <= 0.0) return false;
    const double bpm = fileBpm > 20.0 ? fileBpm : 120.0;
    const double ticksPerSec = bpm / 60.0 * kPPQ;
    constexpr double kMinCut = 0.03; // a note clipped to less than this at a chunk edge is a tail, not a note
    struct Part { int stem; const std::vector<SourceNote>* list; int channel; };
    std::vector<Part> parts;
    for (const Part p : { Part { kStemBass, &notes.bassLine, 1 }, Part { kStemVox, &notes.vox, 2 }, Part { kStemInst, &notes.inst, 3 } })
        if (stemAudible(slot, p.stem) && !p.list->empty()) parts.push_back(p);
    if (parts.empty()) return false;

    juce::MidiMessageSequence tempo;
    tempo.addEvent(juce::MidiMessage::tempoMetaEvent((int) std::llround(60000000.0 / bpm)), 0);
    tempo.addEvent(juce::MidiMessage::timeSignatureMetaEvent(4, 4), 0);
    out.file.setTicksPerQuarterNote(kPPQ);
    std::vector<std::pair<int, juce::MidiMessageSequence>> tracks;
    for (const auto& p : parts)
    {
        juce::MidiMessageSequence seq;
        int count = 0;
        for (const auto& n : *p.list)
        {
            const double a = std::max(n.start, startSec), b = std::min(n.end, endSec);
            if (b - a < kMinCut) continue;
            const int midi = n.midi + transpose;
            if (midi < 0 || midi > 127) continue;
            // position inside the pad as it sounds: reversed chunks play from their end
            const double s0 = reverse ? endSec - b : a - startSec, s1 = reverse ? endSec - a : b - startSec;
            const double on = s0 * timeRatio * ticksPerSec, off = std::max(on + 1.0, s1 * timeRatio * ticksPerSec);
            const auto vel = (juce::uint8) juce::jlimit(1, 127, juce::roundToInt(40.0f + 87.0f * juce::jlimit(0.0f, 1.0f, n.amp)));
            seq.addEvent(juce::MidiMessage::noteOn(p.channel, midi, vel), std::round(on));
            seq.addEvent(juce::MidiMessage::noteOff(p.channel, midi), std::round(off));
            ++count;
        }
        if (count == 0) continue;
        seq.updateMatchedPairs();
        out.notes += count;
        out.stems.add(stemLabel(p.stem));
        tracks.emplace_back(p.stem, std::move(seq));
    }
    if (out.notes == 0) return false;
    for (auto& [stem, seq] : tracks)
    {
        if (tracks.size() == 1) seq.addSequence(tempo, 0);
        seq.addEvent(juce::MidiMessage::textMetaEvent(3, stemLabel(stem)), 0); // track name
        seq.sort();
        if (tracks.size() > 1 && out.file.getNumTracks() == 0) out.file.addTrack(tempo); // type 1: tempo track first
        out.file.addTrack(seq);
    }
    return true;
}

std::vector<SourceNote> bassLineOf(std::vector<SourceNote> notes)
{
    constexpr int kHighest = 55; // G3: above it the BASS stem holds bleed / harmonics, not the line
    notes.erase(std::remove_if(notes.begin(), notes.end(), [](const SourceNote& n)
        { return n.midi > kHighest || n.amp < 0.2f || n.end - n.start < 0.06; }), notes.end());
    // octave / twelfth ghosts of a louder note sounding at the same time
    std::vector<bool> ghost(notes.size(), false);
    for (size_t i = 0; i < notes.size(); ++i)
        for (size_t j = 0; j < notes.size(); ++j)
        {
            const auto& n = notes[i];
            const auto& o = notes[j];
            const int d = n.midi - o.midi;
            if (i == j || (d != 12 && d != 19 && d != 24) || o.amp < 0.6f * n.amp) continue;
            const double overlap = std::min(n.end, o.end) - std::max(n.start, o.start);
            if (overlap > 0.5 * (n.end - n.start)) { ghost[i] = true; break; }
        }
    std::vector<SourceNote> kept;
    for (size_t i = 0; i < notes.size(); ++i) if (!ghost[i]) kept.push_back(notes[i]);
    std::sort(kept.begin(), kept.end(), [](const SourceNote& a, const SourceNote& b) { return a.start < b.start; });
    std::vector<SourceNote> line;
    for (const auto& n : kept)
    {
        if (!line.empty() && line.back().end > n.start)
        {
            if (n.start - line.back().start < 0.03) // same attack: keep the lower / louder one
            {
                if (n.midi < line.back().midi || (n.midi == line.back().midi && n.amp > line.back().amp)) line.back() = n;
                continue;
            }
            line.back().end = n.start;
            if (line.back().end - line.back().start < 0.04) line.pop_back();
        }
        line.push_back(n);
    }
    return line;
}

std::shared_ptr<SourceNotes> readStemNotes(const juce::File& f)
{
    if (!f.existsAsFile()) return nullptr;
    const auto v = juce::JSON::parse(f);
    if (v["format"].toString() != "hp.notes.v1") return nullptr;
    auto out = std::make_shared<SourceNotes>();
    auto read = [&](const char* name, std::vector<SourceNote>& dst)
    {
        if (auto* arr = v["stems"][name].getArray())
            for (const auto& n : *arr)
                if (auto* a = n.getArray(); a != nullptr && a->size() >= 4)
                    dst.push_back({ (double) a->getReference(0), (double) a->getReference(1), (int) a->getReference(2),
                                    (float) (double) a->getReference(3) });
        std::sort(dst.begin(), dst.end(), [](const SourceNote& a, const SourceNote& b) { return a.start < b.start; });
    };
    read("bass", out->bass);
    read("vocals", out->vox);
    read("other", out->inst);
    out->bassLine = bassLineOf(out->bass);
    return out;
}

juce::File StemSeparator::installHint()
{
    return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("HamloProd/HPSAMPLER/HPStems");
}

juce::File StemSeparator::helperExe()
{
    juce::Array<juce::File> dirs;
    const auto env = juce::SystemStats::getEnvironmentVariable("HPSTEMS_DIR", {});
    if (env.isNotEmpty()) dirs.add(juce::File(env));
    // the plug-in's own module (the .vst3 dll / standalone exe), not the host
    const auto self = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    dirs.add(self.getSiblingFile("HPStems"));
    dirs.add(self.getParentDirectory().getParentDirectory().getChildFile("Resources/HPStems")); // VST3 bundle
    dirs.add(self.getParentDirectory());
    dirs.add(installHint());
    for (const auto& d : dirs)
    {
        const auto exe = d.getChildFile("HPStems.exe");
        if (exe.existsAsFile() && d.getChildFile("htdemucs.onnx").existsAsFile()) return exe;
    }
    return {};
}

juce::File StemSeparator::cacheDirFor(const SourceSlot& slot, const SourceData& data)
{
    const juce::File f(slot.filePath);
    juce::String key = slot.filePath.isNotEmpty() ? slot.filePath : data.id;
    if (f.existsAsFile()) key << "|" << f.getSize() << "|" << f.getLastModificationTime().toMilliseconds();
    key << "|" << data.numFrames << "|" << juce::String(data.sampleRate, 1) << "|htdemucs";
    const auto name = juce::File::createLegalFileName(slot.name.isNotEmpty() ? slot.name : "source").substring(0, 24).trim();
    return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
        .getChildFile("HamloProd/HPSAMPLER/Stems")
        .getChildFile(name + "_" + juce::String::toHexString(key.hashCode64()));
}

bool StemSeparator::hasCache(const juce::File& dir)
{
    if (!dir.getChildFile("stems.json").existsAsFile()) return false;
    for (int k = 0; k < kNumStems; ++k)
        if (!dir.getChildFile(stemFileName(k) + ".wav").existsAsFile()) return false;
    return true;
}

// --------------------------------------------------------------------------------------------

struct StemSeparator::Job : juce::Thread
{
    Job(std::shared_ptr<const SourceData> d, juce::File dir_, bool split_)
        : juce::Thread("HPSAMPLER stems"), data(std::move(d)), dir(std::move(dir_)), split(split_) {}

    ~Job() override { cancel(); stopThread(10000); }

    void cancel()
    {
        signalThreadShouldExit();
        const juce::ScopedLock sl(lock);
        if (child != nullptr) child->kill();
    }

    void run() override
    {
        if (split && !runHelper()) return;
        if (threadShouldExit()) return;
        loading = true;
        if (!dir.getChildFile("notes.json").existsAsFile() && StemSeparator::helperExe() != juce::File())
        {
            // stems from before the transcription: add the notes (seconds, no new split)
            runChild({ StemSeparator::helperExe().getFullPathName(), "--notes-only", "--out", dir.getFullPathName(),
                       "--threads", juce::String(juce::jmax(1, juce::SystemStats::getNumPhysicalCpus() - 1)) });
            if (threadShouldExit()) return;
        }
        if (!loadStems()) return;
    }

    // runs the helper and follows its progress; true = it said DONE
    bool runChild(const juce::StringArray& args, juce::String* errorOut = nullptr)
    {
        {
            const juce::ScopedLock sl(lock);
            child = std::make_unique<juce::ChildProcess>();
            if (!child->start(args, juce::ChildProcess::wantStdOut))
            {
                child.reset();
                if (errorOut != nullptr) *errorOut = "cannot start HPStems.exe";
                return false;
            }
        }
        juce::String pendingText, lastError;
        bool done = false;
        char buf[1]; // JUCE's read waits until the buffer is full: one byte keeps the progress live
        for (;;)
        {
            const int n = child->readProcessOutput(buf, (int) sizeof(buf));
            if (n <= 0) { if (!child->isRunning()) break; juce::Thread::sleep(20); continue; }
            pendingText += juce::String::fromUTF8(buf, n);
            for (int nl; (nl = pendingText.indexOfChar('\n')) >= 0;)
            {
                const auto line = pendingText.substring(0, nl).trim();
                pendingText = pendingText.substring(nl + 1);
                if (line.startsWith("HPSTEMS PROGRESS ")) progress = line.fromLastOccurrenceOf(" ", false, false).getFloatValue();
                else if (line == "HPSTEMS DONE") done = true;
                else if (line.startsWith("HPSTEMS ERROR ")) lastError = line.fromFirstOccurrenceOf("ERROR ", false, false);
            }
            if (threadShouldExit()) break;
        }
        {
            const juce::ScopedLock sl(lock);
            if (threadShouldExit() && child->isRunning()) child->kill();
            child.reset();
        }
        if (errorOut != nullptr) *errorOut = lastError;
        return done && !threadShouldExit();
    }

    bool fail(const juce::String& e) { error = e; return false; }

    bool runHelper()
    {
        const auto exe = StemSeparator::helperExe();
        if (exe == juce::File()) return fail("stem engine not installed (" + StemSeparator::installHint().getFullPathName() + ")");
        if (!dir.createDirectory()) return fail("cannot create " + dir.getFullPathName());
        dir.getChildFile("stems.json").deleteFile();

        // the decoded source, so the stems line up with it frame for frame
        const auto input = dir.getChildFile("input.wav");
        {
            input.deleteFile();
            std::unique_ptr<juce::OutputStream> os(input.createOutputStream().release());
            juce::WavAudioFormat wav;
            std::unique_ptr<juce::AudioFormatWriter> w(os ? wav.createWriterFor(os.get(), data->sampleRate, 2, 32, {}, 0) : nullptr);
            if (w == nullptr) return fail("cannot write " + input.getFullPathName());
            os.release();
            if (!w->writeFromAudioSampleBuffer(*data->audio, 0, data->audio->getNumSamples())) return fail("disk full?");
        }
        if (threadShouldExit()) { input.deleteFile(); return false; }

        juce::StringArray args { exe.getFullPathName(), "--in", input.getFullPathName(), "--out", dir.getFullPathName(),
                                 "--threads", juce::String(juce::jmax(1, juce::SystemStats::getNumPhysicalCpus() - 1)) };
        juce::String lastError;
        const bool done = runChild(args, &lastError);
        input.deleteFile();
        if (threadShouldExit()) return false;
        if (!done || !StemSeparator::hasCache(dir)) return fail(lastError.isNotEmpty() ? lastError : juce::String("HPStems stopped without a result"));
        return true;
    }

    bool loadStems()
    {
        auto set = std::make_shared<StemSet>();
        set->sourceId = data->id;
        set->sampleRate = data->sampleRate;
        juce::WavAudioFormat wav;
        for (int k = 0; k < kNumStems; ++k)
        {
            const auto f = dir.getChildFile(stemFileName(k) + ".wav");
            std::unique_ptr<juce::AudioFormatReader> r(wav.createReaderFor(f.createInputStream().release(), true));
            if (r == nullptr) return fail("cannot read " + f.getFullPathName());
            if (std::abs(r->sampleRate - data->sampleRate) > 0.5) return fail("stem cache does not match the source (sample rate)");
            auto b = std::make_shared<juce::AudioBuffer<float>>(2, (int) data->numFrames);
            b->clear();
            r->read(b.get(), 0, (int) juce::jmin<int64_t>(data->numFrames, r->lengthInSamples), 0, true, true);
            if (r->numChannels == 1) b->copyFrom(1, 0, *b, 0, 0, b->getNumSamples());
            set->stems[(size_t) k] = b;
            if (threadShouldExit()) return false;
        }
        set->notes = readStemNotes(dir.getChildFile("notes.json"));
        result = set;
        return true;
    }

    std::shared_ptr<const SourceData> data;
    juce::File dir;
    bool split;
    std::atomic<float> progress { 0.0f };
    std::atomic<bool> loading { false };
    juce::CriticalSection lock;
    std::unique_ptr<juce::ChildProcess> child;
    juce::String error;
    std::shared_ptr<const StemSet> result;
};

// --------------------------------------------------------------------------------------------

StemSeparator::StemSeparator() = default;

StemSeparator::~StemSeparator()
{
    *alive = false;
    for (auto& j : jobs) j.reset();
}

void StemSeparator::separate(int slot, std::shared_ptr<const SourceData> data, const juce::File& dir) { start(slot, std::move(data), dir, true); }
void StemSeparator::load(int slot, std::shared_ptr<const SourceData> data, const juce::File& dir) { start(slot, std::move(data), dir, false); }

void StemSeparator::start(int slot, std::shared_ptr<const SourceData> data, const juce::File& dir, bool split)
{
    if (slot < 0 || slot >= kNumSources || data == nullptr || data->audio == nullptr) return;
    jobs[(size_t) slot].reset();
    ready[(size_t) slot] = nullptr;
    errors[(size_t) slot] = {};
    ids[(size_t) slot] = data->id;
    states[(size_t) slot] = split ? State::Separating : State::Loading;
    auto job = std::make_unique<Job>(std::move(data), dir, split);
    auto* raw = job.get();
    jobs[(size_t) slot] = std::move(job);

    // a watcher on the message thread: the job reports by finishing
    struct Finish : juce::Timer
    {
        StemSeparator* owner; int slot; Job* job; std::shared_ptr<std::atomic<bool>> alive;
        void timerCallback() override
        {
            if (!*alive) { delete this; return; }
            auto& slotJob = owner->jobs[(size_t) slot];
            if (slotJob.get() != job) { delete this; return; } // replaced / cancelled
            if (job->loading && owner->states[(size_t) slot] == State::Separating)
            {
                owner->states[(size_t) slot] = State::Loading;
                if (owner->onChanged) owner->onChanged(slot);
            }
            if (job->isThreadRunning()) { if (owner->onChanged && owner->states[(size_t) slot] == State::Separating) owner->onChanged(slot); return; }
            if (job->result != nullptr) { owner->ready[(size_t) slot] = job->result; owner->states[(size_t) slot] = State::Ready; }
            else { owner->errors[(size_t) slot] = job->error.isNotEmpty() ? job->error : juce::String("cancelled");
                   owner->states[(size_t) slot] = job->error.isNotEmpty() ? State::Failed : State::None; }
            slotJob.reset();
            if (owner->onChanged) owner->onChanged(slot);
            delete this;
        }
    };
    auto* f = new Finish();
    f->owner = this; f->slot = slot; f->job = raw; f->alive = alive;
    f->startTimer(250);
    raw->startThread(juce::Thread::Priority::low);
    if (onChanged) onChanged(slot);
}

void StemSeparator::cancel(int slot)
{
    if (slot < 0 || slot >= kNumSources) return;
    if (auto& j = jobs[(size_t) slot]) { j->cancel(); j.reset(); }
    if (states[(size_t) slot] == State::Separating || states[(size_t) slot] == State::Loading)
        states[(size_t) slot] = State::None;
    if (onChanged) onChanged(slot);
}

void StemSeparator::forget(int slot)
{
    if (slot < 0 || slot >= kNumSources) return;
    if (auto& j = jobs[(size_t) slot]) { j->cancel(); j.reset(); }
    ready[(size_t) slot] = nullptr;
    states[(size_t) slot] = State::None;
    errors[(size_t) slot] = {};
    ids[(size_t) slot] = {};
}

bool StemSeparator::copyReady(int from, int to, const juce::String& sourceId)
{
    if (from < 0 || from >= kNumSources || to < 0 || to >= kNumSources || from == to || sourceId.isEmpty()) return false;
    const auto set = ready[(size_t) from];
    if (states[(size_t) from] != State::Ready || set == nullptr) return false;
    auto copy = std::make_shared<StemSet>(*set);
    copy->sourceId = sourceId;
    forget(to);
    ready[(size_t) to] = std::move(copy);
    ids[(size_t) to] = sourceId;
    states[(size_t) to] = State::Ready;
    if (onChanged) onChanged(to);
    return true;
}

StemSeparator::State StemSeparator::state(int slot) const { return states[(size_t) slot]; }
float StemSeparator::progress(int slot) const { auto& j = jobs[(size_t) slot]; return j ? j->progress.load() : 0.0f; }
juce::String StemSeparator::error(int slot) const { return errors[(size_t) slot]; }
juce::String StemSeparator::sourceIdOf(int slot) const { return ids[(size_t) slot]; }
std::shared_ptr<const StemSet> StemSeparator::stems(int slot) const { return ready[(size_t) slot]; }
} // namespace hps
