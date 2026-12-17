// Tempo bench input (not shipped): runs HPSAMPLER's own source analysis (SourceAnalyzer::decode + analyse, the
// same path the plugin takes on load) on a list of files and prints what it found. The file name and its acid
// chunk are hidden from the analysis (it gets a neutral name), so only the audio decides.
//
//   HPSAMPLER_TempoDump <list.tsv> <out.tsv> [threads]
//
// list.tsv: one file per line; the path is the last tab-separated column (other columns are copied through).
// out.tsv:  <input columns> TAB bpm TAB bpmConfidence TAB originSeconds TAB bars TAB exactLoop TAB drumLikelihood TAB seconds
#include <atomic>
#include <cstdio>
#include <mutex>
#include <thread>

#include <juce_audio_utils/juce_audio_utils.h>

#include "analysis/SourceAnalysis.h"
#include "Analysis/DrumBreakTranscriber.h"
#include "Analysis/SampleHarmonyAnalyzer.h"

int main(int argc, char* argv[])
{
    juce::ScopedJuceInitialiser_GUI juce;
    if (argc < 3)
    {
        std::printf("usage: HPSAMPLER_TempoDump <list.tsv> <out.tsv> [threads]\n");
        return 2;
    }
    juce::StringArray lines;
    juce::File(juce::String::fromUTF8(argv[1])).readLines(lines);
    lines.removeEmptyStrings();
    const int threads = argc > 3 ? juce::jmax(1, atoi(argv[3])) : juce::jmax(1, (int) std::thread::hardware_concurrency() - 1);

    juce::FileOutputStream out(juce::File(juce::String::fromUTF8(argv[2])));
    if (!out.openedOk()) return 2;
    out.setPosition(0);
    out.truncate();
    std::mutex lock;
    std::atomic<int> next { 0 }, done { 0 };

    auto work = [&]
    {
        for (int i; (i = next++) < lines.size();)
        {
            const auto line = lines[i];
            const juce::File file(line.fromLastOccurrenceOf("\t", false, false));
            juce::String error, row;
            const auto t0 = juce::Time::getMillisecondCounterHiRes();
            auto data = hps::SourceAnalyzer::decode(file, "bench", error);
            if (data != nullptr && data->audio != nullptr && juce::SystemStats::getEnvironmentVariable("HPS_TEMPO_DIAG", {}).isNotEmpty())
            {
                // diagnostics: the candidates of the first and the second song window
                const auto& au = *data->audio;
                const double sr = data->sampleRate;
                const int64_t total = au.getNumSamples();
                const int64_t win = std::min<int64_t>(total, (int64_t) (64.0 * sr));
                for (const double pos : { 0.0, 0.15, 0.3, 0.45, 0.6, 0.75 })
                if (juce::SystemStats::getEnvironmentVariable("HPS_TEMPO_DIAG", {}) != "key")
                {
                    const int64_t from = std::min<int64_t>(total - win, (int64_t) (total * pos));
                    if (pos > 0.0 && from <= 0) break;
                    std::vector<float> mono((size_t) win);
                    for (int64_t k = 0; k < win; ++k) mono[(size_t) k] = 0.5f * (au.getSample(0, (int) (from + k)) + au.getSample(1, (int) (from + k)));
                    bbg::DrumBreakOptions o; o.audioCut = win < total;
                    bbg::DrumBreakTranscriber t;
                    const auto r = t.analyze(mono, sr, o);
                    const std::lock_guard<std::mutex> g(lock);
                    std::printf("window from %.1f s: bpm %.3f conf %.3f hits %d\n", from / sr, r.bpm, r.tempoConfidence, (int) r.hits.size());
                    for (const auto& c : r.tempoCandidates)
                        std::printf("  %8.3f score %.3f grid %.3f backbeat %.3f len %.3f prior %.3f swing %.2f\n", c.bpm, c.score, c.gridFit, c.backbeat, c.lengthFit, c.prior, c.swing);
                }
                for (const double secs : { 64.0, 1.0e9 })
                for (const bool ow : { false, true })
                {
                    const int64_t n = std::min<int64_t>(total, (int64_t) (secs * sr));
                    std::vector<float> mono((size_t) n);
                    for (int64_t k = 0; k < n; ++k) mono[(size_t) k] = 0.5f * (au.getSample(0, (int) k) + au.getSample(1, (int) k));
                    const double tune = bbg::SampleLineTranscriber::estimateTuningCents(mono, sr);
                    bbg::SampleHarmonyAnalyzer h;
                    const auto r = h.analyze(mono, sr, 60.0 / 85.5, 0.0, tune, -1, -1, ow);
                    const std::lock_guard<std::mutex> g(lock);
                    std::printf("key over %.0f s song %d: %s conf %.2f tuning %.1f chroma", n / sr, ow ? 1 : 0, r.keyName().toRawUTF8(), r.keyConfidence, tune);
                    for (float c : r.chroma) std::printf(" %.3f", c);
                    int open = -1; for (const auto& b : r.bass) if (b.midiNote >= 0 && b.confidence >= 0.35f) { open = b.midiNote % 12; break; }
                    std::printf(" openingBassPc %d\n", open);
                }
            }
            if (data != nullptr && data->audio != nullptr)
            {
                // neutral name, no file behind it: no label from the name or the acid chunk
                hps::SourceAnalyzer::analyse(*data, juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("hp_tempo_bench_source.wav"), {});
                const auto& a = data->analysis;
                row << line << "\t" << juce::String(a.bpm, 3) << "\t" << juce::String(a.bpmConfidence, 3) << "\t"
                    << juce::String(a.originSeconds, 4) << "\t" << a.bars << "\t" << (a.exactLoop ? 1 : 0) << "\t"
                    << juce::String(a.drumLikelihood, 3);
                if (juce::SystemStats::getEnvironmentVariable("HPS_TEMPO_KEY", {}).isNotEmpty())
                {
                    row << "\t" << (a.atonal ? juce::String("none") : a.key.label()) << "\t" << juce::String(a.keyConfidence, 2) << "\t";
                    for (const auto& o : a.otherTempos) row << juce::String(o.bpm, 2) << "@" << juce::String(o.originSeconds, 3) << " ";
                }
            }
            else
                row << line << "\t0\t0\t0\t0\t0\t0";
            row << "\t" << juce::String((juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0, 2) << "\n";
            const std::lock_guard<std::mutex> g(lock);
            out << row;
            out.flush();
            if (++done % 50 == 0) std::printf("%d / %d\n", done.load(), lines.size());
        }
    };
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t) pool.emplace_back(work);
    for (auto& t : pool) t.join();
    std::printf("done: %d files\n", lines.size());
    return 0;
}
