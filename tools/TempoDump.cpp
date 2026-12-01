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
            if (data != nullptr && data->audio != nullptr)
            {
                // neutral name, no file behind it: no label from the name or the acid chunk
                hps::SourceAnalyzer::analyse(*data, juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("hp_tempo_bench_source.wav"), {});
                const auto& a = data->analysis;
                row << line << "\t" << juce::String(a.bpm, 3) << "\t" << juce::String(a.bpmConfidence, 3) << "\t"
                    << juce::String(a.originSeconds, 4) << "\t" << a.bars << "\t" << (a.exactLoop ? 1 : 0) << "\t"
                    << juce::String(a.drumLikelihood, 3);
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
