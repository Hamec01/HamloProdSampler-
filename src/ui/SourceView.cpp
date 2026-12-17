#include "ui/SourceView.h"
#include "ui/PadTempoMenu.h"

namespace hps
{
namespace
{
constexpr int kRulerH = 24, kPadBandH = 18, kCandBandH = 20, kOverviewH = 16;

juce::String fmtTime(double seconds)
{
    const int m = (int) (seconds / 60.0);
    return juce::String(m) + ":" + juce::String(seconds - m * 60.0, 3).paddedLeft('0', 6);
}

juce::Colour specColour(uint8_t v)
{
    const float t = v / 255.0f;
    // dark blue -> cyan -> amber -> white
    if (t < 0.35f) return juce::Colour::fromFloatRGBA(0.02f, 0.04f + t * 0.5f, 0.08f + t * 0.9f, 1.0f);
    if (t < 0.65f) { const float u = (t - 0.35f) / 0.3f; return juce::Colour::fromFloatRGBA(0.1f + u * 0.8f, 0.22f + u * 0.45f, 0.4f - u * 0.25f, 1.0f); }
    const float u = (t - 0.65f) / 0.35f;
    return juce::Colour::fromFloatRGBA(0.9f + u * 0.1f, 0.67f + u * 0.33f, 0.15f + u * 0.85f, 1.0f);
}
} // namespace

// =============================================================================================
// WaveCanvas
// =============================================================================================

WaveCanvas::WaveCanvas(SourceView& o) : owner(o)
{
    setWantsKeyboardFocus(false);
}

juce::Rectangle<int> WaveCanvas::rulerArea() const { return getLocalBounds().removeFromTop(kRulerH); }
juce::Rectangle<int> WaveCanvas::padBand() const { return getLocalBounds().withTrimmedTop(kRulerH).removeFromTop(kPadBandH); }
juce::Rectangle<int> WaveCanvas::overviewArea() const { return getLocalBounds().removeFromBottom(kOverviewH); }
juce::Rectangle<int> WaveCanvas::candBand() const { return getLocalBounds().withTrimmedBottom(kOverviewH).removeFromBottom(kCandBandH); }
juce::Rectangle<int> WaveCanvas::waveArea() const
{
    return getLocalBounds().withTrimmedTop(kRulerH + kPadBandH).withTrimmedBottom(kOverviewH + kCandBandH);
}

double WaveCanvas::frameToX(double f) const
{
    const auto& v = owner.view();
    return (f - v.viewStart) / std::max(1.0, v.viewLen) * getWidth();
}

double WaveCanvas::xToFrame(double x) const
{
    const auto& v = owner.view();
    return v.viewStart + x / std::max(1, getWidth()) * v.viewLen;
}

int64_t WaveCanvas::snapped(double frame, bool force) const
{
    const auto d = owner.data();
    if (d == nullptr) return (int64_t) frame;
    auto mode = owner.proc.ui.snap;
    if (juce::ModifierKeys::currentModifiers.isAltDown() && !force) mode = SnapMode::Off; // Alt = free
    const int64_t maxDist = (int64_t) (owner.view().viewLen / std::max(1, getWidth()) * 14.0); // ~14 px magnet
    return ChopEngine::snap(*d, (int64_t) std::llround(frame), mode, owner.grid(), owner.proc.project.state().settings.grid,
                            std::max<int64_t>(maxDist, 16));
}

void WaveCanvas::drawGrid(juce::Graphics& g, juce::Rectangle<int> area, bool ruler)
{
    const auto d = owner.data();
    if (d == nullptr) return;
    const auto gr = owner.grid();
    const auto& v = owner.view();
    const double pxPerFrame = getWidth() / std::max(1.0, v.viewLen);
    if (!ruler && !owner.proc.ui.showGrid) return;
    if (!gr.valid())
    {
        if (!ruler) return;
        // seconds ruler
        const double pxPerSec = pxPerFrame * d->sampleRate;
        double step = 0.001;
        for (double s : { 0.001, 0.005, 0.01, 0.05, 0.1, 0.5, 1.0, 5.0, 10.0, 30.0, 60.0 }) { step = s; if (s * pxPerSec >= 70) break; }
        const double t0 = std::floor(v.viewStart / d->sampleRate / step) * step;
        g.setFont(theme::mono(11.0f));
        for (double t = t0; t * d->sampleRate < v.viewStart + v.viewLen; t += step)
        {
            const float x = (float) frameToX(t * d->sampleRate);
            g.setColour(theme::textDim.withAlpha(0.5f));
            g.drawVerticalLine((int) x, (float) area.getBottom() - 6, (float) area.getBottom());
            g.setColour(theme::textDim);
            g.drawText(fmtTime(t), (int) x + 3, area.getY(), 80, area.getHeight() - 4, juce::Justification::centredLeft);
        }
        return;
    }
    const double fpb = gr.framesPerBeat();
    const double pxPerBeat = fpb * pxPerFrame;
    const int sub = gridTicks(owner.proc.project.state().settings.grid);
    const double subBeats = sub > 0 ? (double) sub / kPPQ : 1.0;
    const double first = std::floor((v.viewStart - gr.originFrame()) / fpb) - 1;
    const double last = std::ceil((v.viewStart + v.viewLen - gr.originFrame()) / fpb) + 1;
    const bool drawSub = sub > 0 && subBeats < 1.0 && pxPerBeat * subBeats >= 7.0;
    const bool drawBeats = pxPerBeat >= 5.0;
    const int barStep = pxPerBeat * 4 >= 40 ? 1 : (pxPerBeat * 16 >= 40 ? 4 : 16);
    const auto lineCol = gr.tentative ? theme::accent : juce::Colours::white;
    g.setFont(theme::mono(11.0f, true));
    for (double b = first; b <= last; b += 1.0)
    {
        const int beat = (int) b;
        const bool isBar = ((beat % 4) + 4) % 4 == 0;
        const int bar = (int) std::floor(beat / 4.0) + 1;
        const float x = (float) frameToX(gr.originFrame() + b * fpb);
        if (isBar && (((bar - 1) % barStep) + barStep) % barStep == 0)
        {
            if (ruler)
            {
                g.setColour(theme::text.withAlpha(0.8f));
                g.drawVerticalLine((int) x, (float) area.getY() + 4, (float) area.getBottom());
                g.drawText(juce::String(bar), (int) x + 3, area.getY() + 1, 40, area.getHeight() - 6, juce::Justification::centredLeft);
            }
            else
            {
                if ((((bar - 1) / barStep) % 2 + 2) % 2 == 1) // every other bar is shaded
                {
                    g.setColour(lineCol.withAlpha(0.035f));
                    g.fillRect(juce::Rectangle<float>(x, (float) area.getY(), (float) (pxPerBeat * 4 * barStep), (float) area.getHeight()));
                }
                g.setColour(lineCol.withAlpha(0.6f));
                if (gr.tentative)
                {
                    const float dash[] = { 5.0f, 4.0f };
                    g.drawDashedLine({ x, (float) area.getY(), x, (float) area.getBottom() }, dash, 2, 1.0f);
                }
                else g.drawVerticalLine((int) x, (float) area.getY(), (float) area.getBottom());
            }
        }
        else if (drawBeats && !isBar)
        {
            g.setColour(lineCol.withAlpha(ruler ? 0.5f : 0.30f));
            g.drawVerticalLine((int) x, ruler ? (float) area.getBottom() - 8 : (float) area.getY(), (float) area.getBottom());
        }
        if (drawSub)
            for (double s = subBeats; s < 0.999; s += subBeats)
            {
                const float sx = (float) frameToX(gr.originFrame() + (b + s) * fpb);
                g.setColour(lineCol.withAlpha(ruler ? 0.25f : 0.11f));
                g.drawVerticalLine((int) sx, ruler ? (float) area.getBottom() - 4 : (float) area.getY(), (float) area.getBottom());
            }
    }
    if (ruler)
    {
        // beat-1 flag (drag to fix the grid)
        const float ox = (float) frameToX(gr.originFrame());
        juce::Path flag;
        flag.addTriangle(ox, (float) area.getBottom(), ox, (float) area.getY() + 2, ox + 10, (float) area.getY() + 7);
        g.setColour(theme::accent);
        g.fillPath(flag);
    }
}

void WaveCanvas::drawWave(juce::Graphics& g, juce::Rectangle<int> area, const SourceData& d)
{
    const auto& v = owner.view();
    const double fpp = v.viewLen / std::max(1, getWidth());
    const float mid = (float) area.getCentreY(), half = area.getHeight() * 0.47f;
    g.setColour(theme::wave.withAlpha(0.9f));
    if (fpp >= d.peaks.framesPerPeak)
    {
        const auto& P = d.peaks;
        const int64_t count = (int64_t) P.mins.size();
        for (int x = 0; x < getWidth(); ++x)
        {
            const int64_t i0 = (int64_t) ((v.viewStart + x * fpp) / P.framesPerPeak);
            const int64_t i1 = (int64_t) ((v.viewStart + (x + 1) * fpp) / P.framesPerPeak);
            if (i1 < 0 || i0 >= count) continue;
            float mn = 1, mx = -1;
            for (int64_t i = std::max<int64_t>(0, i0); i <= std::min(count - 1, i1); ++i) { mn = std::min(mn, P.mins[(size_t) i]); mx = std::max(mx, P.maxs[(size_t) i]); }
            if (mn > mx) continue;
            g.drawVerticalLine(x, mid - mx * half, mid - mn * half + 1.0f);
        }
    }
    else
    {
        const auto& a = *d.audio;
        const int n = a.getNumSamples();
        if (fpp > 1.0)
        {
            for (int x = 0; x < getWidth(); ++x)
            {
                const int64_t s0 = (int64_t) (v.viewStart + x * fpp), s1 = (int64_t) (v.viewStart + (x + 1) * fpp);
                float mn = 1, mx = -1;
                for (int64_t s = std::max<int64_t>(0, s0); s <= std::min<int64_t>(n - 1, s1); ++s)
                {
                    const float m = 0.5f * (a.getSample(0, (int) s) + a.getSample(1, (int) s));
                    mn = std::min(mn, m); mx = std::max(mx, m);
                }
                if (mn <= mx) g.drawVerticalLine(x, mid - mx * half, mid - mn * half + 1.0f);
            }
        }
        else
        {
            juce::Path p;
            bool started = false;
            const int64_t s0 = std::max<int64_t>(0, (int64_t) v.viewStart - 1), s1 = std::min<int64_t>(n - 1, (int64_t) (v.viewStart + v.viewLen) + 1);
            for (int64_t s = s0; s <= s1; ++s)
            {
                const float m = 0.5f * (a.getSample(0, (int) s) + a.getSample(1, (int) s));
                const float x = (float) frameToX((double) s), y = mid - m * half;
                if (!started) { p.startNewSubPath(x, y); started = true; } else p.lineTo(x, y);
                if (1.0 / fpp > 6.0) g.fillEllipse(x - 2, y - 2, 4, 4);
            }
            g.strokePath(p, juce::PathStrokeType(1.3f));
        }
    }
    g.setColour(juce::Colours::white.withAlpha(0.08f));
    g.drawHorizontalLine((int) mid, (float) area.getX(), (float) area.getRight());
}

void WaveCanvas::drawSpectrogram(juce::Graphics& g, juce::Rectangle<int> area, const SourceData& d)
{
    const auto& a = d.analysis;
    if (!a.ready || a.specCols <= 0) { g.setColour(theme::textDim); g.drawText("spectrogram after analysis...", area, juce::Justification::centred); return; }
    if (specFor != &d)
    {
        specImage = juce::Image(juce::Image::RGB, a.specCols, a.specBins, false);
        juce::Image::BitmapData bm(specImage, juce::Image::BitmapData::writeOnly);
        for (int c = 0; c < a.specCols; ++c)
            for (int b = 0; b < a.specBins; ++b)
                bm.setPixelColour(c, a.specBins - 1 - b, specColour(a.spectrogram[(size_t) c * (size_t) a.specBins + (size_t) b]));
        specFor = &d;
    }
    const auto& v = owner.view();
    const double c0 = v.viewStart / a.specHop, c1 = (v.viewStart + v.viewLen) / a.specHop;
    g.setImageResamplingQuality(juce::Graphics::lowResamplingQuality);
    g.drawImage(specImage, area.getX(), area.getY(), area.getWidth(), area.getHeight(),
                (int) std::floor(c0), 0, juce::jmax(1, (int) std::ceil(c1 - c0)), a.specBins);
}

void WaveCanvas::paint(juce::Graphics& g)
{
    g.fillAll(theme::screen);
    const auto d = owner.data();
    auto& v = owner.view();
    const auto& st = owner.proc.project.state();
    const auto& slot = st.sources[(size_t) owner.getSlot()];
    const auto col = slot.colour;

    if (d == nullptr || d->audio == nullptr)
    {
        g.setColour(theme::textDim);
        g.setFont(theme::ui(18.0f, true));
        const bool loading = owner.proc.isSourceLoading(owner.getSlot());
        juce::String msg = loading ? "Loading..." : (slot.empty() ? "Drop an audio file here  (WAV / AIFF / FLAC / MP3)\nor press LOAD"
                                                                  : "File missing: " + slot.filePath + "\nPress LOAD to relink");
        g.drawFittedText(msg, getLocalBounds().reduced(20), juce::Justification::centred, 3);
        return;
    }
    if (v.viewLen <= 0.0) { v.viewStart = 0; v.viewLen = (double) d->numFrames; }

    auto wave = waveArea();
    // pad regions tint
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto& p = st.pads[(size_t) i];
        if (!p.assigned || p.src != owner.getSlot()) continue;
        const float x0 = (float) frameToX((double) p.start), x1 = (float) frameToX(padShownEnd(i));
        if (x1 < 0 || x0 > getWidth()) continue;
        const bool sel = owner.proc.ui.selectedPad == i;
        if (padIsToEnd(i) && !sel) continue; // a start line (drawn over the wave below), no tint up to the end
        g.setColour(col.withAlpha(sel ? 0.18f : 0.07f));
        g.fillRect(juce::Rectangle<float>(x0, (float) wave.getY(), std::max(1.0f, x1 - x0), (float) wave.getHeight()));
    }

    const int display = v.display;
    if (display == 0) drawWave(g, wave, *d);
    else if (display == 1) drawSpectrogram(g, wave, *d);
    else
    {
        auto top = wave.withHeight(wave.getHeight() / 2);
        drawSpectrogram(g, top, *d);
        drawWave(g, wave.withTrimmedTop(top.getHeight()), *d);
    }

    drawGrid(g, wave, false); // over the wave: it has to be seen

    // onset ticks (small, at the bottom of the wave area)
    g.setColour(theme::accent.withAlpha(0.45f));
    for (size_t i = 0; i < d->analysis.onsets.size(); ++i)
    {
        const float x = (float) frameToX((double) d->analysis.onsets[i]);
        if (x < 0 || x > getWidth()) continue;
        const float h = 3.0f + 7.0f * d->analysis.onsetStrength[i];
        g.drawVerticalLine((int) x, (float) wave.getBottom() - h, (float) wave.getBottom());
    }

    // pads that play to the end: one line at the start, in the source colour (the new START marker is white)
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto& p = st.pads[(size_t) i];
        if (!p.assigned || p.src != owner.getSlot() || !padIsToEnd(i) || owner.editingPad() == i) continue;
        const float x = (float) frameToX((double) p.start);
        if (x < -2 || x > getWidth() + 2) continue;
        const bool sel = owner.proc.ui.selectedPad == i;
        const float top = (float) wave.getY(), bot = (float) wave.getBottom();
        g.setColour(sel ? col.brighter(0.6f) : col);
        g.fillRect(juce::Rectangle<float>(x - (sel ? 1.5f : 1.0f), top, sel ? 3.0f : 2.0f, bot - top));
        juce::Path h;
        h.addTriangle(x, top, x + 8, top + 5, x, top + 10);
        g.fillPath(h);
    }

    // selection
    if (startOnlySelection())
    {
        // LEN: TO END click: only the start point is marked (the pad plays from here to the end of the file)
        const float x0 = (float) frameToX((double) v.selStart);
        const float top = (float) wave.getY(), bot = (float) wave.getBottom();
        g.setColour(juce::Colours::white);
        g.fillRect(juce::Rectangle<float>(x0 - 1, top, 2.0f, bot - top));
        juce::Path h;
        h.addTriangle(x0, top, x0 + 11, top + 6, x0, top + 12);
        h.addTriangle(x0, bot, x0 + 11, bot - 6, x0, bot - 12);
        g.fillPath(h);
        g.setFont(theme::ui(11.0f, true));
        g.setColour(juce::Colours::white.withAlpha(0.7f));
        const int ep = owner.editingPad();
        g.drawText(ep >= 0 ? padLabel(ep) + " -> to the end   drag the line to move the start" : juce::String("START -> to the end   Enter = next free pad"),
                   juce::Rectangle<float>(x0 + 14, top + 1, 340.0f, 14.0f).toNearestInt(),
                   juce::Justification::centredLeft);
    }
    else if (v.selStart >= 0 && v.selEnd > v.selStart)
    {
        const float x0 = (float) frameToX((double) v.selStart), x1 = (float) frameToX((double) v.selEnd);
        g.setColour(juce::Colours::white.withAlpha(0.13f));
        g.fillRect(juce::Rectangle<float>(x0, (float) wave.getY(), std::max(1.0f, x1 - x0), (float) wave.getHeight()));
        const bool padEdit = owner.editingPad() >= 0;
        if (padEdit)
        {
            g.setColour(col.withAlpha(0.9f));
            g.drawRect(juce::Rectangle<float>(x0, (float) wave.getY(), std::max(1.0f, x1 - x0), (float) wave.getHeight()), 2.0f);
        }
        g.setColour(juce::Colours::white);
        g.fillRect(juce::Rectangle<float>(x0 - 1, (float) wave.getY(), 2.0f, (float) wave.getHeight()));
        g.fillRect(juce::Rectangle<float>(x1 - 1, (float) wave.getY(), 2.0f, (float) wave.getHeight()));
        juce::Path h;
        h.addTriangle(x0, (float) wave.getY(), x0 + 9, (float) wave.getY(), x0, (float) wave.getY() + 9);
        h.addTriangle(x1, (float) wave.getY(), x1 - 9, (float) wave.getY(), x1, (float) wave.getY() + 9);
        h.addTriangle(x0, (float) wave.getBottom(), x0 + 9, (float) wave.getBottom(), x0, (float) wave.getBottom() - 9);
        h.addTriangle(x1, (float) wave.getBottom(), x1 - 9, (float) wave.getBottom(), x1, (float) wave.getBottom() - 9);
        g.fillPath(h);
        if (const double fb = padEdit ? st.pads[(size_t) owner.editingPad()].s.fitBeats : 0.0; fb > 0.0 && x1 - x0 > 24.0f)
        {
            // where the bars (short pieces: beats) of the project fall inside the fitted piece
            const bool bars = fb >= 7.999;
            const double parts = bars ? fb / 4.0 : fb;
            g.setFont(theme::mono(11.0f, true));
            const float px = (float) ((x1 - x0) / parts);
            for (int k = 0; (double) k < parts - 1.0e-6 && px >= 6.0f; ++k)
            {
                const float x = x0 + px * (float) k;
                if (x < -40.0f || x > (float) getWidth()) continue;
                g.setColour(juce::Colours::white.withAlpha(0.85f));
                if (k > 0) g.fillRect(juce::Rectangle<float>(x - 0.5f, (float) wave.getY(), 1.5f, (float) wave.getHeight()));
                if (px < 22.0f) continue;
                const auto tag = juce::Rectangle<float>(x + 3, (float) wave.getBottom() - 28, 18, 15);
                g.setColour(theme::screen.withAlpha(0.8f));
                g.fillRoundedRectangle(tag, 2.0f);
                g.setColour(juce::Colours::white);
                g.drawText(juce::String(k + 1), tag.toNearestInt(), juce::Justification::centred);
            }
        }
        if (x1 - x0 > 120 && !padEdit)
        {
            g.setFont(theme::ui(11.0f, true));
            g.setColour(juce::Colours::white.withAlpha(0.55f));
            g.drawText("drag onto a pad  /  Enter = next free pad", juce::Rectangle<float>(x0, (float) wave.getY() + 2, x1 - x0, 14.0f).toNearestInt(),
                       juce::Justification::centred);
        }
    }

    // ruler
    auto ruler = rulerArea();
    g.setColour(theme::bodyLight);
    g.fillRect(ruler);
    drawGrid(g, ruler, true);

    // pad band
    auto pb = padBand();
    g.setColour(theme::body);
    g.fillRect(pb);
    g.setFont(theme::mono(11.0f, true));
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto& p = st.pads[(size_t) i];
        if (!p.assigned || p.src != owner.getSlot()) continue;
        const float x0 = (float) frameToX((double) p.start), x1 = (float) frameToX(padShownEnd(i));
        if (x1 < 0 || x0 > getWidth()) continue;
        const bool sel = owner.proc.ui.selectedPad == i;
        auto r = juce::Rectangle<float>(x0, (float) pb.getY() + 2, std::max(3.0f, x1 - x0 - (padIsToEnd(i) ? 1.0f : 0.0f)), (float) pb.getHeight() - 3);
        g.setColour(col.withAlpha(sel ? 0.95f : 0.6f));
        g.fillRoundedRectangle(r, 2.0f);
        g.setColour(theme::screen);
        if (r.getWidth() > 24) g.drawText(padLabel(i) + (padIsToEnd(i) && r.getWidth() > 40 ? " >" : ""), r.toNearestInt().reduced(3, 0), juce::Justification::centredLeft);
    }

    // candidate band
    auto cb = candBand();
    g.setColour(theme::body);
    g.fillRect(cb);
    g.setFont(theme::mono(10.0f, true));
    for (int i = 0; i < (int) v.candidates.size(); ++i)
    {
        const auto& c = v.candidates[(size_t) i];
        const float x0 = (float) frameToX((double) c.start), x1 = (float) frameToX((double) c.end);
        if (x1 < 0 || x0 > getWidth()) continue;
        const bool sel = v.selectedCandidate == i;
        float xEnd = x1; // chops that overlap (TO END) are drawn up to the next one, with an arrow
        for (const auto& o : v.candidates) if (o.start > c.start) xEnd = std::min(xEnd, (float) frameToX((double) o.start));
        const bool through = xEnd < x1 - 1.0f || c.end >= d->numFrames;
        auto r = juce::Rectangle<float>(x0, (float) cb.getY() + 2, std::max(3.0f, xEnd - x0 - 1), (float) cb.getHeight() - 4);
        g.setColour(theme::accent.withAlpha(sel ? 0.55f : 0.08f + 0.22f * c.score));
        g.fillRect(r);
        g.setColour(theme::accent.withAlpha(0.9f));
        const float dashes[] = { 3.0f, 2.0f };
        juce::Path outline; outline.addRectangle(r);
        juce::Path dashed; juce::PathStrokeType(1.0f).createDashedStroke(dashed, outline, dashes, 2);
        g.fillPath(dashed);
        g.setColour(theme::text);
        if (r.getWidth() > 16) g.drawText(juce::String(i + 1) + (through && r.getWidth() > 34 ? " >" : ""), r.toNearestInt(), juce::Justification::centred);
        // faint cut line on the waveform
        g.setColour(theme::accent.withAlpha(0.35f));
        g.drawVerticalLine((int) x0, (float) wave.getY(), (float) wave.getBottom());
    }

    // what the grid is, and how the sample is fitted to the project
    if (owner.proc.ui.showGrid && d->analysis.ready && owner.editingPad() < 0)
    {
        const auto gr = owner.grid();
        juce::String tag;
        if (gr.tentative)
        {
            tag << "GRID ~" << juce::String(gr.bpm, 1) << " BPM  -  a guess, not used for tempo fit: TAP or SRC BPM";
            if (!d->analysis.otherTempos.empty()) tag << " (also heard " << juce::String(d->analysis.otherTempos.front().bpm, 1) << ")";
        }
        else if (gr.valid())
        {
            const double proj = st.settings.bpm;
            tag << "GRID " << juce::String(gr.bpm, 1) << " BPM";
            if (st.settings.sync == SyncMode::Off) tag << "  |  SYNC OFF: pads keep this tempo";
            else tag << "  ->  pads play at " << juce::String(proj, 1) << " BPM  (x" << juce::String(proj / gr.bpm, 2) << ")";
        }
        if (tag.isNotEmpty())
        {
            g.setFont(theme::ui(11.0f, true));
            const int w = juce::jmin(wave.getWidth() - 8, (int) tag.length() * 6 + 24);
            const auto box = juce::Rectangle<int>(wave.getRight() - w - 4, wave.getBottom() - 34, w, 18);
            g.setColour(theme::screen.withAlpha(0.85f));
            g.fillRoundedRectangle(box.toFloat(), 3.0f);
            g.setColour(gr.tentative ? theme::accent : theme::ok);
            g.drawFittedText(tag, box.reduced(6, 0), juce::Justification::centred, 1, 0.8f);
        }
    }

    // audition playhead
    if (owner.proc.engine.previewSlot.load() == owner.getSlot())
    {
        const double f = owner.proc.engine.previewFrame.load();
        if (f >= 0)
        {
            const float x = (float) frameToX(f);
            g.setColour(theme::ok);
            g.fillRect(juce::Rectangle<float>(x - 1, (float) ruler.getY(), 2.0f, (float) (candBand().getBottom() - ruler.getY())));
        }
    }
    if (owner.markFrame >= 0)
    {
        g.setColour(theme::rec);
        const float x = (float) frameToX((double) owner.markFrame);
        g.drawVerticalLine((int) x, (float) wave.getY(), (float) wave.getBottom());
    }

    // overview
    auto ov = overviewArea();
    g.setColour(theme::bodyLight);
    g.fillRect(ov);
    const auto& P = d->peaks;
    if (!P.maxs.empty())
    {
        g.setColour(theme::wave.withAlpha(0.4f));
        for (int x = 0; x < ov.getWidth(); ++x)
        {
            const size_t i = (size_t) ((double) x / ov.getWidth() * P.maxs.size());
            const float m = std::max(std::abs(P.mins[std::min(i, P.mins.size() - 1)]), P.maxs[std::min(i, P.maxs.size() - 1)]);
            g.drawVerticalLine(ov.getX() + x, ov.getCentreY() - m * ov.getHeight() * 0.45f, ov.getCentreY() + m * ov.getHeight() * 0.45f);
        }
    }
    const float vx0 = (float) (v.viewStart / d->numFrames * ov.getWidth()), vx1 = (float) ((v.viewStart + v.viewLen) / d->numFrames * ov.getWidth());
    g.setColour(juce::Colours::white.withAlpha(0.15f));
    g.fillRect(juce::Rectangle<float>(vx0, (float) ov.getY(), std::max(4.0f, vx1 - vx0), (float) ov.getHeight()));
    g.setColour(col);
    g.drawRect(juce::Rectangle<float>(vx0, (float) ov.getY(), std::max(4.0f, vx1 - vx0), (float) ov.getHeight()), 1.0f);
}

int WaveCanvas::candidateAt(juce::Point<int> p, int& edge) const
{
    if (!candBand().contains(p)) return -1;
    const auto& v = owner.view();
    for (int i = (int) v.candidates.size() - 1; i >= 0; --i)
    {
        const auto& c = v.candidates[(size_t) i];
        const double x0 = frameToX((double) c.start), x1 = frameToX((double) c.end);
        if (p.x >= x0 - 4 && p.x <= x1 + 4)
        {
            edge = std::abs(p.x - x0) <= 5 ? -1 : (std::abs(p.x - x1) <= 5 ? 1 : 0);
            return i;
        }
    }
    return -1;
}

int WaveCanvas::padRegionAt(juce::Point<int> p) const
{
    if (!padBand().contains(p)) return -1;
    const auto& st = owner.proc.project.state();
    int best = -1; // overlapping regions: the one that starts last (it is drawn on top)
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto& pad = st.pads[(size_t) i];
        if (!pad.assigned || pad.src != owner.getSlot()) continue;
        if (p.x >= frameToX((double) pad.start) - 2 && p.x <= frameToX(padShownEnd(i))
            && (best < 0 || pad.start >= st.pads[(size_t) best].start)) best = i;
    }
    return best;
}

bool WaveCanvas::padIsToEnd(int pad) const
{
    const auto d = owner.data();
    if (d == nullptr || pad < 0 || pad >= kNumPads) return false;
    const auto& p = owner.proc.project.state().pads[(size_t) pad];
    return p.assigned && p.src == owner.getSlot() && p.end >= d->numFrames - 1;
}

double WaveCanvas::padShownEnd(int pad) const
{
    return padIsToEnd(pad) ? (double) owner.proc.padPieceEnd(pad) : (double) owner.proc.project.state().pads[(size_t) pad].end;
}

int WaveCanvas::toEndLineAt(juce::Point<int> p) const
{
    if (!waveArea().contains(p)) return -1;
    int best = -1;
    double bestDist = 6.0;
    for (int i = 0; i < kNumPads; ++i)
    {
        if (!padIsToEnd(i) || owner.editingPad() == i) continue;
        const double dist = std::abs(p.x - frameToX((double) owner.proc.project.state().pads[(size_t) i].start));
        if (dist <= bestDist) { bestDist = dist; best = i; }
    }
    return best;
}

bool WaveCanvas::startOnlySelection() const
{
    const auto d = owner.data();
    const auto& v = owner.view();
    if (d == nullptr || v.selStart < 0 || v.selEnd < d->numFrames || v.selStart >= d->numFrames - 1) return false;
    if (owner.editingPad() >= 0) return padIsToEnd(owner.editingPad()); // a to-end pad is edited by its start line
    return owner.proc.ui.chopLength == LengthMode::ToEnd && v.selectedCandidate < 0;
}

void WaveCanvas::mouseMove(const juce::MouseEvent& e)
{
    const auto& v = owner.view();
    auto cursor = juce::MouseCursor::NormalCursor;
    int edge = 0;
    if (candidateAt(e.getPosition(), edge) >= 0 && edge != 0) cursor = juce::MouseCursor::LeftRightResizeCursor;
    else if (toEndLineAt(e.getPosition()) >= 0) cursor = juce::MouseCursor::LeftRightResizeCursor;
    else if (waveArea().contains(e.getPosition()) && startOnlySelection())
        cursor = std::abs(e.x - frameToX((double) v.selStart)) <= 6 ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::IBeamCursor;
    else if (waveArea().contains(e.getPosition()) && v.selStart >= 0)
    {
        const double x0 = frameToX((double) v.selStart), x1 = frameToX((double) v.selEnd);
        if (std::abs(e.x - x0) <= 6 || std::abs(e.x - x1) <= 6) cursor = juce::MouseCursor::LeftRightResizeCursor;
        else if (e.x > x0 && e.x < x1) cursor = juce::MouseCursor::DraggingHandCursor;
        else cursor = juce::MouseCursor::IBeamCursor;
    }
    else if (waveArea().contains(e.getPosition())) cursor = juce::MouseCursor::IBeamCursor;
    else if (rulerArea().contains(e.getPosition()) && owner.grid().valid()
             && std::abs(e.x - frameToX(owner.grid().originFrame())) < 10) cursor = juce::MouseCursor::LeftRightResizeCursor;
    setMouseCursor(cursor);
}

void WaveCanvas::mouseDown(const juce::MouseEvent& e)
{
    owner.grabKeyboardFocus();
    const auto d = owner.data();
    if (d == nullptr) return;
    auto& v = owner.view();
    moved = false;
    drag = Drag::None;
    if (e.mods.isPopupMenu()) { showContextMenu(e); return; }

    const auto p = e.getPosition();
    if (overviewArea().contains(p))
    {
        drag = Drag::Overview;
        v.viewStart = (double) p.x / getWidth() * d->numFrames - v.viewLen * 0.5;
        owner.clampView();
        repaint();
        return;
    }
    if (rulerArea().contains(p))
    {
        const auto gr = owner.grid();
        if (gr.valid() && std::abs(p.x - frameToX(gr.originFrame())) < 10) { drag = Drag::Origin; return; }
        // a playing selection: the ruler rewinds inside it (drag = scrub); else play from here
        const int64_t fr = (int64_t) xToFrame(p.x);
        if (owner.auditioningHere() && v.selStart >= 0 && fr >= v.selStart && fr < v.selEnd)
        {
            drag = Drag::Seek;
            owner.proc.engine.previewSeek(owner.getSlot(), fr);
            return;
        }
        owner.auditionFrom(snapped(xToFrame(p.x)));
        return;
    }
    if (const int pad = padRegionAt(p); pad >= 0)
    {
        const auto& pr = owner.proc.project.state().pads[(size_t) pad];
        owner.proc.ui.selectedPad = pad;
        owner.proc.ui.editingPad = pad; // clicking a pad region edits that pad's range
        owner.setSelection(pr.start, pr.end, true);
        owner.refresh();
        return;
    }
    int edge = 0;
    if (const int c = candidateAt(p, edge); c >= 0)
    {
        if (owner.editingPad() >= 0) owner.endPadEdit();
        v.selectedCandidate = c;
        dragCandidate = c;
        if (edge == -1) drag = Drag::CandStart;
        else if (edge == 1) drag = Drag::CandEnd;
        else owner.setSelection(v.candidates[(size_t) c].start, v.candidates[(size_t) c].end, true);
        repaint();
        return;
    }
    if (candBand().contains(p)) return;

    // the start line of a pad that plays to the end: grab it to move the start (a click selects and plays the pad)
    if (const int lp = toEndLineAt(p); lp >= 0 && !(startOnlySelection() && std::abs(p.x - frameToX((double) v.selStart)) <= 3))
    {
        const auto& pr = owner.proc.project.state().pads[(size_t) lp];
        owner.proc.ui.selectedPad = lp;
        owner.proc.ui.editingPad = lp;
        owner.setSelection(pr.start, pr.end, true);
        owner.refresh();
        drag = Drag::SelStart;
        return;
    }

    const double f = xToFrame(p.x);
    if (startOnlySelection())
    {
        if (std::abs(p.x - frameToX((double) v.selStart)) <= 6) { drag = Drag::SelStart; return; }
        // anywhere else: a click sets a new start, a drag makes a normal region
    }
    else if (v.selStart >= 0 && v.selEnd > v.selStart)
    {
        const double x0 = frameToX((double) v.selStart), x1 = frameToX((double) v.selEnd);
        if (std::abs(p.x - x0) <= 6) { drag = Drag::SelStart; return; }
        if (std::abs(p.x - x1) <= 6) { drag = Drag::SelEnd; return; }
        if (p.x > x0 && p.x < x1)
        {
            drag = e.mods.isShiftDown() ? Drag::MoveSel : Drag::ToPad;
            dragOffset = (int64_t) f - v.selStart;
            anchorFrame = snapped(f);
            return;
        }
    }
    drag = Drag::NewSel;
    anchorFrame = snapped(f);
}

void WaveCanvas::mouseDrag(const juce::MouseEvent& e)
{
    const auto d = owner.data();
    if (d == nullptr) return;
    auto& v = owner.view();
    if (e.getDistanceFromDragStart() > 3) moved = true;
    const double f = juce::jlimit(0.0, (double) d->numFrames, xToFrame(e.x));
    switch (drag)
    {
        case Drag::Overview:
            v.viewStart = (double) e.x / getWidth() * d->numFrames - v.viewLen * 0.5;
            owner.clampView();
            break;
        case Drag::Origin:
        {
            // free drag; snaps to a transient when close (Alt = free)
            int64_t fr = (int64_t) f;
            if (!e.mods.isAltDown())
            {
                const int64_t on = ChopEngine::nearestOnset(*d, fr, (int64_t) (v.viewLen / getWidth() * 10.0));
                if (on >= 0) fr = on;
            }
            const double origin = (double) fr / d->sampleRate;
            owner.proc.project.mutate([&](ProjectState& s) { s.sources[(size_t) owner.getSlot()].originOverride = origin; });
            break;
        }
        case Drag::NewSel:
            if (!moved) return;
            {
                const int64_t b = snapped(f);
                v.selStart = std::min(anchorFrame, b);
                v.selEnd = std::max(anchorFrame, b);
                v.selectedCandidate = -1;
            }
            break;
        case Drag::SelStart: v.selStart = juce::jlimit<int64_t>(0, v.selEnd - 1, snapped(f)); break;
        case Drag::SelEnd:   v.selEnd = juce::jlimit<int64_t>(v.selStart + 1, d->numFrames, snapped(f)); break;
        case Drag::MoveSel:
        {
            const int64_t len = v.selEnd - v.selStart;
            const int64_t s = juce::jlimit<int64_t>(0, d->numFrames - len, snapped(f - (double) dragOffset));
            v.selStart = s; v.selEnd = s + len;
            break;
        }
        case Drag::ToPad:
            if (moved)
            {
                if (auto* c = juce::DragAndDropContainer::findParentDragContainerFor(this))
                {
                    const juce::String desc = "sel:" + juce::String(owner.getSlot()) + ":" + juce::String(v.selStart) + ":" + juce::String(v.selEnd);
                    juce::Image img(juce::Image::ARGB, 90, 26, true);
                    {
                        juce::Graphics ig(img);
                        ig.setColour(owner.proc.project.state().sources[(size_t) owner.getSlot()].colour.withAlpha(0.85f));
                        ig.fillRoundedRectangle(0, 0, 90, 26, 5);
                        ig.setColour(theme::screen);
                        ig.setFont(theme::ui(12.0f, true));
                        ig.drawText("-> PAD", 0, 0, 90, 26, juce::Justification::centred);
                    }
                    c->startDragging(desc, this, juce::ScaledImage(img), true);
                }
                drag = Drag::None;
            }
            return;
        case Drag::CandStart:
        case Drag::CandEnd:
            if (dragCandidate >= 0 && dragCandidate < (int) v.candidates.size())
            {
                auto& c = v.candidates[(size_t) dragCandidate];
                if (drag == Drag::CandStart) c.start = juce::jlimit<int64_t>(0, c.end - 1, snapped(f));
                else { c.end = juce::jlimit<int64_t>(c.start + 1, d->numFrames, snapped(f)); c.foundEnd = c.end; c.manualEnd = true; }
                v.selStart = c.start; v.selEnd = c.end;
            }
            break;
        case Drag::Seek:
            owner.proc.engine.previewSeek(owner.getSlot(), (int64_t) f);
            return;
        case Drag::None: return;
    }
    // moving the edges of a playing audition: it follows at once and does not start over
    if ((drag == Drag::SelStart || drag == Drag::SelEnd || drag == Drag::MoveSel || drag == Drag::CandStart || drag == Drag::CandEnd)
        && owner.auditioningHere())
        owner.auditionSelection(true);
    owner.selectionChanged();
    repaint();
}

void WaveCanvas::mouseUp(const juce::MouseEvent& e)
{
    const auto d = owner.data();
    if (d == nullptr) return;
    auto& v = owner.view();
    const auto was = drag;
    drag = Drag::None;
    switch (was)
    {
        case Drag::NewSel:
            if (!moved) // click = play from here
            {
                v.selStart = v.selEnd = -1;
                v.selectedCandidate = -1;
                if (owner.editingPad() >= 0) { owner.proc.ui.editingPad = -1; owner.refresh(); v.selStart = v.selEnd = -1; }
                if (owner.proc.ui.chopLength == LengthMode::ToEnd && anchorFrame < d->numFrames - 1)
                {
                    owner.setSelection(anchorFrame, d->numFrames, true); // from here to the end: Enter puts it on a pad
                    break;
                }
                owner.selectionChanged();
                owner.auditionFrom(snapped(xToFrame(e.x)));
            }
            else
            {
                if (owner.editingPad() >= 0) { owner.proc.ui.editingPad = -1; owner.refresh(); } // a new region leaves pad edit
                owner.auditionAfterEdit(-1);
            }
            break;
        case Drag::SelStart: case Drag::SelEnd: case Drag::MoveSel:
            owner.commitPadEdit();
            owner.auditionAfterEdit(was == Drag::SelStart ? 0 : was == Drag::SelEnd ? 1 : -1);
            break;
        case Drag::CandStart: case Drag::CandEnd:
            owner.candidatesEdited();
            owner.auditionAfterEdit(was == Drag::CandStart ? 0 : 1);
            break;
        case Drag::ToPad:
            if (!moved && owner.proc.ui.chopLength == LengthMode::ToEnd && owner.editingPad() < 0 && v.selEnd >= d->numFrames
                && anchorFrame < d->numFrames - 1)
            {
                v.selectedCandidate = -1;
                owner.setSelection(anchorFrame, d->numFrames, true);
            }
            else if (!moved) owner.auditionSelection(); // click inside the selection = listen to it
            break;
        default: break;
    }
    repaint();
}

void WaveCanvas::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    const auto d = owner.data();
    if (d == nullptr) return;
    auto& v = owner.view();
    const float dy = w.deltaY != 0.0f ? w.deltaY : 0.0f;
    if (e.mods.isShiftDown() || std::abs(w.deltaX) > std::abs(w.deltaY))
    {
        const float delta = std::abs(w.deltaX) > 0 ? w.deltaX : dy;
        v.viewStart -= delta * v.viewLen * 0.25;
    }
    else
    {
        const double anchor = xToFrame(e.x);
        const double factor = std::pow(0.8, dy * 4.0);
        const double minLen = std::max(32.0, getWidth() * 0.05);
        v.viewLen = juce::jlimit(minLen, (double) d->numFrames, v.viewLen * factor);
        v.viewStart = anchor - (double) e.x / getWidth() * v.viewLen;
    }
    owner.clampView();
    repaint();
}

void WaveCanvas::showContextMenu(const juce::MouseEvent& e)
{
    const auto d = owner.data();
    auto& v = owner.view();
    juce::PopupMenu m;
    int edge = 0;
    const int cand = candidateAt(e.getPosition(), edge);
    const bool hasSel = v.selStart >= 0 && v.selEnd > v.selStart;
    m.addItem(1, "Assign selection to next free pad  (Enter)", hasSel);
    juce::PopupMenu padsMenu;
    const auto& st = owner.proc.project.state();
    for (int i = 0; i < kPadsPerBank; ++i)
    {
        const int pad = owner.proc.ui.bank * kPadsPerBank + i;
        padsMenu.addItem(100 + pad, padLabel(pad) + (st.pads[(size_t) pad].assigned ? "  (replace " + st.pads[(size_t) pad].name + ")" : juce::String()), hasSel);
    }
    m.addSubMenu("Assign selection to pad", padsMenu, hasSel);
    m.addSeparator();
    m.addItem(2, "Zoom to selection  (Z)", hasSel);
    m.addItem(3, "Zoom out (whole file)");
    m.addItem(4, "Set beat 1 (bar start) here");
    if (cand >= 0) { m.addSeparator(); m.addItem(5, "Remove candidate " + juce::String(cand + 1)); }
    const double f = xToFrame(e.x);
    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [this, f, cand, d](int r)
    {
        auto& vv = owner.view();
        if (r == 1) owner.quickAssign();
        else if (r >= 100) owner.proc.assignToPad(r - 100, owner.getSlot(), vv.selStart, vv.selEnd);
        else if (r == 2) owner.zoomToSelection();
        else if (r == 3 && d) { vv.viewStart = 0; vv.viewLen = (double) d->numFrames; }
        else if (r == 4 && d)
        {
            const int64_t on = ChopEngine::nearestOnset(*d, (int64_t) f, (int64_t) (vv.viewLen / getWidth() * 10.0));
            const double origin = (double) (on >= 0 ? on : (int64_t) f) / d->sampleRate;
            owner.proc.project.edit("Set beat 1", [&](ProjectState& s) { s.sources[(size_t) owner.getSlot()].originOverride = origin; });
        }
        else if (r == 5 && cand < (int) vv.candidates.size())
        {
            vv.candidates.erase(vv.candidates.begin() + cand);
            vv.selectedCandidate = -1;
        }
        owner.refresh();
    });
}

// =============================================================================================
// SourceView
// =============================================================================================

SourceView::SourceView(HPSamplerProcessor& p) : proc(p)
{
    setWantsKeyboardFocus(true);
    addAndMakeVisible(canvas);
    addAndMakeVisible(stemStrip);
    for (auto* b : std::initializer_list<juce::TextButton*> { &loadBtn, &clearBtn, &anchorBtn, &bpmBtn, &keyBtn, &halfBtn, &doubleBtn, &waveBtn, &splitBtn, &midiBtn,
                     &runBtn, &autoMapBtn, &mapBtn, &acceptBtn, &clearCandBtn, &sMinus, &sPlus, &eMinus, &ePlus, &zoomSelBtn, &zoomAllBtn,
                     &loopBtn, &autoBtn, &assignBtn, &assignModeBtn, &tapBtn, &gridBtn, &hearBtn, &cutBtn, &mapMenuBtn, &padHereBtn })
    {
        addAndMakeVisible(*b);
        b->setWantsKeyboardFocus(false);
    }
    for (auto* l : { &title, &info, &candInfo, &selInfo, &amountLabel }) addAndMakeVisible(*l);
    title.setFont(theme::ui(15.0f, true));
    info.setFont(theme::ui(12.0f));
    info.setColour(juce::Label::textColourId, theme::textDim);
    selInfo.setFont(theme::mono(12.0f));
    candInfo.setFont(theme::ui(12.0f));
    candInfo.setColour(juce::Label::textColourId, theme::textDim);
    amountLabel.setFont(theme::ui(11.0f));
    amountLabel.setColour(juce::Label::textColourId, theme::textDim);
    amountLabel.setJustificationType(juce::Justification::centredRight);

    loadBtn.onClick = [this] { openFile(); };
    clearBtn.onClick = [this]
    {
        const auto pads = proc.project.padsUsingSource(slot);
        if (pads.empty()) { proc.clearSource(slot); return; }
        juce::AlertWindow::showOkCancelBox(juce::MessageBoxIconType::WarningIcon, "Clear SRC " + juce::String(slot + 1),
            juce::String((int) pads.size()) + " pad(s) use this source. Clearing removes them and their pattern events (Undo restores).",
            "Clear", "Cancel", this, juce::ModalCallbackFunction::create([this](int r) { if (r == 1) proc.clearSource(slot); }));
    };
    anchorBtn.setTooltip("Take this source's BPM and key as the project target. Other sources will follow it (SYNC).");
    anchorBtn.onClick = [this] { proc.useSourceAsAnchor(slot); };
    bpmBtn.setTooltip("Source tempo (detected / your value). Click to correct it.");
    bpmBtn.onClick = [this] { showBpmMenu(); };
    keyBtn.setTooltip("Source key (detected / your value). Click to correct it.");
    keyBtn.onClick = [this] { showKeyMenu(); };
    halfBtn.setTooltip("Source tempo is half of what was detected");
    doubleBtn.setTooltip("Source tempo is double of what was detected");
    halfBtn.onClick = [this]
    {
        const double b = effectiveSourceBpm(proc.project.state().sources[(size_t) slot], data().get());
        if (b > 20.0) proc.project.edit("Source BPM /2", [&](ProjectState& s) { s.sources[(size_t) slot].bpmOverride = b / 2.0; });
    };
    doubleBtn.onClick = [this]
    {
        const double b = effectiveSourceBpm(proc.project.state().sources[(size_t) slot], data().get());
        if (b > 20.0) proc.project.edit("Source BPM x2", [&](ProjectState& s) { s.sources[(size_t) slot].bpmOverride = b * 2.0; });
    };
    auto setDisplay = [this](int d) { view().display = d; updateHeader(); canvas.repaint(); };
    waveBtn.setTooltip("Waveform / spectrum: click to switch");
    waveBtn.onClick = [this, setDisplay]
    {
        const int d = view().display == 2 ? lastSingleDisplay : 1 - view().display;
        lastSingleDisplay = d;
        setDisplay(d);
    };
    splitBtn.onClick = [setDisplay] { setDisplay(2); };
    midiBtn.makeFile = [this]
    {
        juce::String err;
        const auto f = proc.writeStemMidiDragFile(slot, midiOriginalKey, err);
        proc.setStatus(f == juce::File() ? err : "Drop it into the DAW: " + f.getFileName() + (err.isEmpty() ? juce::String() : "  |  " + err));
        return f;
    };
    midiBtn.onClick = [this] { proc.setStatus("MIDI: drag it into the DAW. Right-click = key / save to a folder"); };
    midiBtn.onMenu = [this] { showMidiMenu(); };
    midiBtn.setEnabled(false); // until the source has stem notes (updateHeader / timer)

    toolBox.addItem("FIND SPOTS", 1);
    toolBox.addItem("BEAT SLICER", 2);
    toolBox.addItem("EQUAL REGIONS", 3);
    toolBox.addItem("THRESHOLD CHOP", 4);
    toolBox.addItem("GRID CHOP", 5);
    toolBox.setSelectedId(1, juce::dontSendNotification);
    addAndMakeVisible(toolBox);
    addAndMakeVisible(focusBox);
    addAndMakeVisible(amount);
    amount.setSliderStyle(juce::Slider::LinearHorizontal);
    wheelAfterClick(amount);
    amount.setTextBoxStyle(juce::Slider::TextBoxRight, false, 40, 20);
    toolBox.onChange = [this] { updateHeader(); chopParamChanged(); };
    focusBox.onChange = [this] { chopParamChanged(); };
    amount.onValueChange = [this] { chopParamChanged(); };
    addAndMakeVisible(lengthBox);
    lengthBox.addItem("LEN: FOUND", 1);
    lengthBox.addItem("LEN: TO NEXT", 2);
    lengthBox.addItem("LEN: TO END", 3);
    lengthBox.setTooltip("How long each chop sounds: the length that was found, up to the next chop, or on to the end of the sample. "
                         "With TO END a click on the wave also means 'from here to the end'.");
    lengthBox.onChange = [this] { setLengthMode((LengthMode) (lengthBox.getSelectedId() - 1)); };
    cutBtn.setClickingTogglesState(true);
    cutBtn.setTooltip("Pads that play to the end cut each other (they get one CUT GROUP)");
    cutBtn.onClick = [this] { proc.ui.cutThrough = cutBtn.getToggleState(); };
    mapMenuBtn.setTooltip("Where the chops go: free pads or replacing pads");
    mapMenuBtn.onClick = [this]
    {
        juce::PopupMenu m;
        const int bank = proc.ui.bank * kPadsPerBank, sel = proc.ui.selectedPad;
        const bool any = !view().candidates.empty();
        m.addItem(1, "Free pads from " + padLabel(bank), any);
        m.addItem(2, "From " + padLabel(bank) + ", replacing what is there", any);
        if (sel != bank) m.addItem(3, "From " + padLabel(sel) + " (selected pad), replacing", any);
        m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&mapMenuBtn), [this, bank, sel](int r)
        {
            if (r == 1) mapToPads(bank, false);
            else if (r == 2) mapToPads(bank, true);
            else if (r == 3) mapToPads(sel, true);
        });
    };
    tapBtn.setTriggeredOnMouseDown(true);
    tapBtn.setTooltip("Tap the beat of this sample: click here or press T on every beat (4 taps or more). Stop tapping and the tempo is set. Esc cancels.");
    tapBtn.onClick = [this] { grabKeyboardFocus(); tap(); };
    padHereBtn.setTriggeredOnMouseDown(true); // the moment of the click counts, not of the release
    padHereBtn.setWantsKeyboardFocus(false);
    padHereBtn.setTooltip("While the sample plays (with or without the metronome): click here or press C - the next empty pad starts here. "
                          "The cut before it ends here (LEN: TO END = it plays on). SNAP applies. Edit the pad later as usual. Ctrl+Z = undo");
    padHereBtn.onClick = [this] { padHere(); };
    gridBtn.setClickingTogglesState(true);
    gridBtn.setTooltip("Show the tempo grid on the wave");
    gridBtn.onClick = [this] { proc.ui.showGrid = gridBtn.getToggleState(); canvas.repaint(); };
    hearBtn.setClickingTogglesState(true);
    hearBtn.setTooltip("Listen to the sample the way pads will play it: at the project tempo and key");
    hearBtn.onClick = [this] { proc.ui.hearFitted = hearBtn.getToggleState(); proc.updateFit(); refresh(); };
    runBtn.onClick = [this] { runChopTool(true); };
    autoMapBtn.setClickingTogglesState(true);
    autoMapBtn.setTooltip("AUTO PADS: every FIND puts the chops straight on the pads of this bank. "
                          "FIND again replaces them with the next spots. A LOCKED pad (lock icon on the pad) is never changed.");
    autoMapBtn.onClick = [this]
    {
        proc.ui.autoMapPads = autoMapBtn.getToggleState();
        if (proc.ui.autoMapPads && !view().candidates.empty()) autoMapToPads();
        else proc.setStatus(proc.ui.autoMapPads ? "AUTO PADS on: FIND puts the chops on the pads" : "AUTO PADS off: -> PADS puts them on pads");
        updateHeader();
    };
    mapBtn.setTooltip("Put all chops on the free pads of this bank and on (one click, Undo-able). Occupied pads are never overwritten.");
    mapBtn.onClick = [this]
    {
        mapToPads(proc.ui.bank * kPadsPerBank, false);
    };
    acceptBtn.setTooltip("Keep the candidates as slices of this source (markers) without using pads");
    acceptBtn.onClick = [this]
    {
        auto& v = view();
        if (v.candidates.empty()) return;
        proc.project.edit("Accept slices", [&](ProjectState& s)
        {
            for (const auto& c : v.candidates) s.slices.push_back({ newId(), slot, c.start, c.end, c.origin });
        });
        proc.setStatus(juce::String((int) v.candidates.size()) + " slice(s) accepted");
    };
    clearCandBtn.onClick = [this]
    {
        auto& v = view();
        if (v.selectedCandidate >= 0) v.selStart = v.selEnd = -1; // it was the candidate, not a hand-made selection
        v.candidates.clear();
        v.selectedCandidate = -1;
        v.rangeFrom = v.rangeTo = -1;
        refresh();
    };

    sMinus.setTooltip("Start earlier (1 ms; Shift 10 ms; Alt 1 frame)");
    sPlus.setTooltip("Start later");
    eMinus.setTooltip("End earlier");
    ePlus.setTooltip("End later");
    auto step = []
    {
        const auto m = juce::ModifierKeys::currentModifiers;
        return m.isAltDown() ? -1 : (m.isShiftDown() ? 10 : 1);
    };
    sMinus.onClick = [this, step] { nudge(false, -step()); };
    sPlus.onClick = [this, step] { nudge(false, step()); };
    eMinus.onClick = [this, step] { nudge(true, -step()); };
    ePlus.onClick = [this, step] { nudge(true, step()); };
    snapBox.addItem("SNAP: TRANSIENT", 1);
    snapBox.addItem("SNAP: GRID", 2);
    snapBox.addItem("SNAP: ZERO-X", 3);
    snapBox.addItem("SNAP: OFF", 4);
    snapBox.setTooltip("Magnet for selection edges. Hold Alt while dragging to move freely.");
    addAndMakeVisible(snapBox);
    snapBox.onChange = [this]
    {
        const int id = snapBox.getSelectedId();
        proc.ui.snap = id == 1 ? SnapMode::Transient : id == 2 ? SnapMode::Grid : id == 3 ? SnapMode::ZeroCross : SnapMode::Off;
    };
    zoomSelBtn.onClick = [this] { zoomToSelection(); };
    zoomAllBtn.onClick = [this] { if (auto d = data()) { view().viewStart = 0; view().viewLen = (double) d->numFrames; canvas.repaint(); } };
    loopBtn.setClickingTogglesState(true);
    loopBtn.setTooltip("Loop the selection while listening");
    loopBtn.onClick = [this] { proc.ui.loopAudition = loopBtn.getToggleState(); if (proc.engine.previewFrame.load() >= 0) auditionSelection(); };
    autoBtn.setTooltip("What plays after you change the selection (click to switch):\n"
                       "AUTO ALL - the whole selection\n"
                       "AUTO EDGE - 2 s at the edge you moved (long selections: no need to hear all of it again)\n"
                       "AUTO OFF - nothing (Space / click inside the selection plays it)");
    autoBtn.onClick = [this]
    {
        using A = UiState::AutoPlay;
        proc.ui.autoPlay = proc.ui.autoPlay == A::Whole ? A::Edge : proc.ui.autoPlay == A::Edge ? A::Off : A::Whole;
        refreshAutoButton();
    };
    assignBtn.setTooltip("Put the selection on the next free pad of the current bank");
    assignBtn.onClick = [this] { quickAssign(); };
    assignModeBtn.setTooltip("Then click the pad that should get the selection (no sound)");
    assignModeBtn.onClick = [this]
    {
        auto& v = view();
        if (v.selStart < 0 || v.selEnd <= v.selStart) { proc.setStatus("Select a region first"); return; }
        proc.ui.padMode = UiState::PadMode::Assign;
        proc.setStatus("ASSIGN: click a pad to put the selection on it (Esc = cancel)");
    };
    fitBtn.onClick = [this]
    {
        const int pad = fitPad();
        applyFit(pad >= 0 && proc.project.state().pads[(size_t) pad].s.fitBeats > 0.0 ? 0.0 : suggestedFit());
    };
    fitMenuBtn.setTooltip("FIT: choose the length of this piece, or take the tempo of the whole sample from it");
    fitMenuBtn.onClick = [this] { showFitMenu(); };
    for (auto* b : { &fitBtn, &fitMenuBtn }) { b->setWantsKeyboardFocus(false); addAndMakeVisible(*b); }
    toEndBtn.setTooltip("This pad plays on to the end of the sample (again: back to its chopped length)");
    toEndBtn.onClick = [this] { if (const int pad = editingPad(); pad >= 0) { proc.togglePadToEnd(pad); refresh(); } };
    silenceBtn.setTooltip("The pad starts at its first sound: the silence before it is cut (Ctrl+Z = undo)");
    silenceBtn.onClick = [this] { if (const int pad = editingPad(); pad >= 0) { proc.trimPadSilence({ pad }); refresh(); } };
    padTempoBtn.setTooltip("Say how long this pad is (1 beat, 1 bar ...): the tempo of the whole sample follows, beat 1 on the pad's attack, "
                           "and the grid runs through the hits");
    padTempoBtn.onClick = [this]
    {
        const int pad = editingPad();
        if (pad < 0) return;
        juce::PopupMenu m;
        padtempo::addItems(m, proc, pad, 100);
        m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&padTempoBtn),
                        [safe = juce::Component::SafePointer<SourceView>(this), pad](int r)
                        { if (safe != nullptr && padtempo::apply(safe->proc, pad, r, 100)) safe->refresh(); });
    };
    for (auto* b : { &doneEditBtn, &playPadBtn, &toEndBtn, &silenceBtn, &padTempoBtn }) { b->setWantsKeyboardFocus(false); addChildComponent(*b); }
    addChildComponent(editBanner);
    editBanner.setFont(theme::ui(13.0f, true));
    editBanner.setColour(juce::Label::backgroundColourId, theme::screen.withAlpha(0.85f));
    doneEditBtn.onClick = [this] { endPadEdit(); };
    playPadBtn.setTooltip("Play the pad as it sounds (speed, stretch, pitch, envelope)");
    playPadBtn.onClick = [this]
    {
        const int pad = editingPad();
        if (pad < 0) return;
        proc.triggerPad(pad, 0.9f, Engine::kAuditionPointer | 6);
        juce::Component::SafePointer<SourceView> safe(this);
        juce::Timer::callAfterDelay(500, [safe, pad] { if (safe) safe->proc.releasePad(pad, Engine::kAuditionPointer | 6); });
    };
    startTimerHz(30);
}

int SourceView::editingPad() const
{
    const int pad = proc.ui.editingPad;
    if (pad < 0 || pad >= kNumPads) return -1;
    const auto& p = proc.project.state().pads[(size_t) pad];
    return (p.assigned && p.src == slot) ? pad : -1;
}

void SourceView::commitPadEdit()
{
    const int pad = editingPad();
    if (pad < 0) return;
    const auto& v = view();
    const auto& p = proc.project.state().pads[(size_t) pad];
    if (v.selStart < 0 || v.selEnd <= v.selStart || (v.selStart == p.start && v.selEnd == p.end)) return;
    const int64_t s = v.selStart, e = v.selEnd;
    proc.project.edit("Trim " + padLabel(pad), [&](ProjectState& st) { st.pads[(size_t) pad].start = s; st.pads[(size_t) pad].end = e; });
    proc.setStatus(padLabel(pad) + " trimmed: " + juce::String((double) (e - s) / (data() ? data()->sampleRate : 44100.0), 3) + " s");
}

void SourceView::endPadEdit()
{
    if (proc.ui.editingPad < 0) return;
    proc.ui.editingPad = -1;
    refresh();
}

SourceView::~SourceView() { stopTimer(); }

void SourceView::setSlot(int s)
{
    if (tapArmed) finishTap(false);
    slot = juce::jlimit(0, kNumSources - 1, s);
    markFrame = -1;
    stemStrip.setSlot(slot);
    refresh();
}

void SourceView::refresh()
{
    stemStrip.refresh();
    if (const int pad = editingPad(); pad >= 0)
    {
        const auto& p = proc.project.state().pads[(size_t) pad];
        view().selStart = p.start;
        view().selEnd = p.end;
    }
    else if (proc.ui.editingPad >= 0 && proc.ui.editingPad < kNumPads
             && !proc.project.state().pads[(size_t) proc.ui.editingPad].assigned)
        proc.ui.editingPad = -1;
    const bool editing = editingPad() >= 0;
    doneEditBtn.setVisible(editing);
    playPadBtn.setVisible(editing);
    toEndBtn.setVisible(editing);
    silenceBtn.setVisible(editing);
    padTempoBtn.setVisible(editing);
    if (editing) toEndBtn.setToggleState(proc.padPlaysToEnd(editingPad()), juce::dontSendNotification);
    editBanner.setVisible(editing);
    if (editing)
    {
        const int pad = editingPad();
        editBanner.setText("  EDITING " + padLabel(pad) + "  " + proc.project.state().pads[(size_t) pad].name
                           + (proc.project.state().pads[(size_t) pad].s.fitBeats > 0.0
                                  ? "  =  " + beatsLabel(proc.project.state().pads[(size_t) pad].s.fitBeats) + "  -  drag the white edges, the length stays"
                                  : juce::String("  -  drag the white edges, the pad follows (Undo-able)")), juce::dontSendNotification);
        editBanner.setColour(juce::Label::textColourId, proc.project.state().sources[(size_t) slot].colour);
    }
    clampView();
    updateHeader();
    canvas.repaint();
}

void SourceView::clampView()
{
    const auto d = data();
    if (d == nullptr) return;
    auto& v = view();
    const double n = (double) d->numFrames;
    if (v.viewLen <= 0.0 || v.viewLen > n) v.viewLen = n;
    v.viewStart = juce::jlimit(0.0, std::max(0.0, n - v.viewLen), v.viewStart);
}

void SourceView::updateHeader()
{
    const auto& st = proc.project.state();
    const auto& s = st.sources[(size_t) slot];
    const auto d = data();
    title.setText("SRC " + juce::String(slot + 1) + "  " + (s.empty() ? juce::String("(empty)") : s.name), juce::dontSendNotification);
    title.setColour(juce::Label::textColourId, s.colour);

    const double bpm = effectiveSourceBpm(s, d.get());
    juce::String bt = "SRC BPM  ";
    if (d == nullptr || !d->analysis.ready) bt << (proc.isSourceLoading(slot) ? "..." : "--");
    else if (bpm > 20.0) bt << juce::String(bpm, 1) << (s.bpmOverride > 20.0 ? "  (yours)" : "  " + juce::String(juce::roundToInt(d->analysis.bpmConfidence * 100)) + "%");
    else if (d->analysis.bpm > 20.0) bt << "?  (~" << juce::String(d->analysis.bpm, 1) << ")";
    else bt << "free";
    bpmBtn.setButtonText(bt);
    const auto key = effectiveSourceKey(s, d.get());
    juce::String kt = "SRC KEY  ";
    if (d == nullptr || !d->analysis.ready) kt << (proc.isSourceLoading(slot) ? "..." : "--");
    else if (key.known()) kt << key.label() << (s.keyOverrideRoot >= 0 ? "  (yours)" : "  " + juce::String(juce::roundToInt(d->analysis.keyConfidence * 100)) + "%");
    else kt << "none";
    keyBtn.setButtonText(kt);

    juce::String inf;
    if (d != nullptr)
    {
        inf << juce::String((double) d->numFrames / d->sampleRate, 2) << " s  " << juce::String(d->sampleRate / 1000.0, 1) << " kHz";
        if (st.settings.anchorSrc == slot) inf << "   |  PROJECT ANCHOR";
        else if (bpm > 20.0)
        {
            const auto sync = st.settings.sync;
            if (sync == SyncMode::Stretch) inf << "   |  pads stretch " << juce::String(bpm, 1) << " -> " << juce::String(st.settings.bpm, 1) << " BPM";
            if (sync == SyncMode::Stretch && st.settings.bpm > 20.0)
                inf << " (" << juce::String((double) d->numFrames / d->sampleRate * bpm / st.settings.bpm, 1) << " s)";
            else if (sync == SyncMode::Repitch) inf << "   |  pads repitch to " << juce::String(st.settings.bpm, 1) << " BPM";
            if (key.known() && st.settings.key.known() && sync == SyncMode::Stretch)
            {
                const int k = keyTransposeSemitones(key, st.settings.key);
                inf << ", key " << (k > 0 ? "+" : "") << juce::String(k) << " st";
            }
        }
        else if (d->analysis.ready) inf << "   |  no reliable BPM: TAP it, or select a few bars and open FIT (v)";
        if (d->analysis.labelInfo.isNotEmpty()) inf << "   |  " << d->analysis.labelInfo;
    }
    info.setText(inf, juce::dontSendNotification);
    anchorBtn.setToggleState(st.settings.anchorSrc == slot, juce::dontSendNotification);
    if (view().display != 2) lastSingleDisplay = view().display;
    waveBtn.setButtonText(lastSingleDisplay == 1 ? "SPEC" : "WAVE");
    waveBtn.setToggleState(view().display != 2, juce::dontSendNotification);
    splitBtn.setToggleState(view().display == 2, juce::dontSendNotification);
    {
        const bool midiOk = proc.stemMidiAvailable(slot);
        midiBtn.setEnabled(midiOk);
        const auto& src = st.sources[(size_t) slot];
        const int k = keyTransposeSemitones(effectiveSourceKey(src, d.get()), st.settings.key);
        juce::String tip = midiOk ? "Drag into the DAW: the notes of the stems you hear (BASS line, VOX, INST; DRUMS has no notes). "
                                    "At the project tempo. Right-click = key / save to a folder.\n"
                                  : "MIDI of the stems: split this source into stems first (BASS / VOX / INST notes).\n";
        tip << (midiOriginalKey || k == 0 ? juce::String("Key: the source's own") : "Key: the project's (" + juce::String(k > 0 ? "+" : "") + juce::String(k) + " st, like MAIN)");
        midiBtn.setTooltip(tip);
    }
    const bool have = d != nullptr;
    for (auto* b : { &clearBtn, &anchorBtn, &bpmBtn, &keyBtn, &halfBtn, &doubleBtn, &runBtn, &autoMapBtn, &mapBtn, &acceptBtn, &clearCandBtn,
                     &sMinus, &sPlus, &eMinus, &ePlus, &zoomSelBtn, &zoomAllBtn, &assignBtn, &assignModeBtn,
                     &tapBtn, &hearBtn, &cutBtn, &mapMenuBtn, &padHereBtn })
        b->setEnabled(have || b == &clearBtn ? !s.empty() : false);

    // chop tool parameters
    const int tool = toolBox.getSelectedId();
    const bool newTool = tool != lastTool;
    focusBox.setVisible(tool != 4);
    if (newTool) focusBox.clear(juce::dontSendNotification); // the choice is kept until the tool changes
    if (!newTool) {}
    else if (tool == 1)
    {
        focusBox.addItem("HYBRID", 1); focusBox.addItem("ATTACK", 2); focusBox.addItem("TONAL", 3); focusBox.addItem("PHRASE", 4);
        focusBox.setSelectedId(1, juce::dontSendNotification);
        amount.setRange(2, 32, 1);
        amountLabel.setText("max", juce::dontSendNotification);
        runBtn.setButtonText("FIND");
    }
    else if (tool == 2 || tool == 5)
    {
        if (tool == 2) { focusBox.addItem("1/4 beat", 1); focusBox.addItem("1/2 beat", 2); focusBox.addItem("1 beat", 3); focusBox.addItem("1.5 beats", 6); focusBox.addItem("2 beats", 4); focusBox.addItem("1 bar", 5); focusBox.addItem("2 bars", 7); focusBox.addItem("4 bars", 8); focusBox.setSelectedId(3, juce::dontSendNotification); }
        else { focusBox.addItem("1 bar", 1); focusBox.addItem("1/2", 2); focusBox.addItem("1/4", 3); focusBox.addItem("1/8", 4); focusBox.addItem("1/16", 5); focusBox.setSelectedId(3, juce::dontSendNotification); }
        amount.setRange(1, 32, 1);
        amountLabel.setText(tool == 2 ? "slices" : "", juce::dontSendNotification);
        amount.setVisible(tool == 2);
        runBtn.setButtonText("SLICE");
    }
    else
    {
        if (tool == 3) { focusBox.addItem("ON GRID", 1); focusBox.addItem("BY TIME", 2); focusBox.setSelectedId(1, juce::dontSendNotification); }
        amount.setRange(tool == 3 ? 2 : 0, tool == 3 ? 32 : 100, 1);
        amountLabel.setText(tool == 3 ? "parts" : "sens", juce::dontSendNotification);
        runBtn.setButtonText("CHOP");
    }
    if (tool != lastTool) // sensible default per tool
    {
        lastTool = tool;
        amount.setValue(tool == 1 ? 12 : tool == 2 ? 8 : tool == 3 ? 8 : 50, juce::dontSendNotification);
    }
    if (tool != 5) amount.setVisible(true);
    if (tool == 5) amount.setVisible(false);

    const auto& v = view();
    candInfo.setText(v.candidates.empty() ? chopHint() : juce::String((int) v.candidates.size()) + " chops: click = hear, drag edges, right-click = drop",
                     juce::dontSendNotification);
    candInfo.setTooltip(chopHint());
    toolBox.setTooltip(chopHint());
    runBtn.setTooltip(chopHint());
    lengthBox.setSelectedId((int) proc.ui.chopLength + 1, juce::dontSendNotification);
    cutBtn.setVisible(proc.ui.chopLength == LengthMode::ToEnd);
    cutBtn.setToggleState(proc.ui.cutThrough, juce::dontSendNotification);
    gridBtn.setToggleState(proc.ui.showGrid, juce::dontSendNotification);
    const bool canFit = bpm > 20.0 && st.settings.sync != SyncMode::Off;
    hearBtn.setButtonText(!proc.ui.hearFitted ? "HEAR: ORIGINAL"
                          : !canFit ? (st.settings.sync == SyncMode::Off ? juce::String("SYNC IS OFF") : juce::String("SET SRC BPM TO FIT"))
                          : "HEAR: " + juce::String(st.settings.bpm, 1) + " BPM");
    hearBtn.setToggleState(proc.ui.hearFitted, juce::dontSendNotification);
    if (!tapArmed) tapBtn.setButtonText("TAP");
    tapBtn.setToggleState(tapArmed, juce::dontSendNotification);
    autoMapBtn.setToggleState(proc.ui.autoMapPads, juce::dontSendNotification);
    mapBtn.setButtonText("-> PADS (" + juce::String((int) v.candidates.size()) + ")");
    selectionChanged();
    snapBox.setSelectedId(proc.ui.snap == SnapMode::Transient ? 1 : proc.ui.snap == SnapMode::Grid ? 2 : proc.ui.snap == SnapMode::ZeroCross ? 3 : 4,
                          juce::dontSendNotification);
    loopBtn.setToggleState(proc.ui.loopAudition, juce::dontSendNotification);
    refreshAutoButton();
    resized();
}

void SourceView::selectionChanged()
{
    const auto d = data();
    const auto& v = view();
    updateFitButton();
    if (d == nullptr || v.selStart < 0 || v.selEnd <= v.selStart)
    {
        selInfo.setText(d ? "Drag on the wave to select. Click = play from there. Wheel = zoom." : "", juce::dontSendNotification);
        return;
    }
    const double sr = d->sampleRate;
    juce::String t = "IN " + fmtTime(v.selStart / sr) + "  OUT " + fmtTime(v.selEnd / sr) + "  LEN " + juce::String((v.selEnd - v.selStart) / sr, 3) + " s";
    const auto g = grid();
    if (g.valid() && !g.tentative) t << "  =  " << juce::String((v.selEnd - v.selStart) / g.framesPerBeat(), 2) << " beats";
    selInfo.setText(t, juce::dontSendNotification);
}

void SourceView::MidiDragButton::mouseDrag(const juce::MouseEvent& e)
{
    if (dragged || !isEnabled()) return;
    if (e.getDistanceFromDragStart() < 6) { juce::TextButton::mouseDrag(e); return; }
    dragged = true;
    setState(juce::Button::buttonNormal);
    const auto f = makeFile ? makeFile() : juce::File();
    if (f.existsAsFile())
        juce::DragAndDropContainer::performExternalDragDropOfFiles({ f.getFullPathName() }, false, this);
}

void SourceView::showMidiMenu()
{
    const auto& st = proc.project.state();
    const auto d = data();
    const auto srcKey = effectiveSourceKey(st.sources[(size_t) slot], d.get());
    const int k = keyTransposeSemitones(srcKey, st.settings.key);
    juce::PopupMenu m;
    m.addSectionHeader("MIDI of the stems you hear");
    m.addItem(1, "Project key" + (st.settings.key.known() ? "  " + st.settings.key.label() + "  (" + (k > 0 ? "+" : "") + juce::String(k) + " st, like MAIN)" : juce::String()),
              true, !midiOriginalKey);
    m.addItem(2, "Original key" + (srcKey.known() ? "  " + srcKey.label() : juce::String()), true, midiOriginalKey);
    m.addSeparator();
    m.addItem(3, "Save MIDI to a folder...", proc.stemMidiAvailable(slot));
    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&midiBtn), [this](int r)
    {
        if (r == 1 || r == 2) { midiOriginalKey = r == 2; updateHeader(); }
        else if (r == 3) saveStemMidi();
    });
}

void SourceView::saveStemMidi()
{
    juce::String err;
    const auto tmp = proc.writeStemMidiDragFile(slot, midiOriginalKey, err);
    if (tmp == juce::File()) { proc.setStatus(err); return; }
    chooser = std::make_unique<juce::FileChooser>("Save the stems' MIDI",
                                                  juce::File::getSpecialLocation(juce::File::userMusicDirectory).getChildFile(tmp.getFileName()), "*.mid");
    chooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting, [this, tmp](const juce::FileChooser& fc)
    {
        auto f = fc.getResult();
        if (f == juce::File()) return;
        if (!f.hasFileExtension("mid")) f = f.withFileExtension("mid");
        proc.setStatus(tmp.copyFileTo(f) ? "Saved " + f.getFullPathName() : "Cannot write " + f.getFullPathName());
    });
}

void SourceView::paint(juce::Graphics& g)
{
    g.fillAll(theme::body);
    const auto col = proc.project.state().sources[(size_t) slot].colour;
    g.setColour(col);
    g.fillRect(0, 0, 4, 32);
}

void SourceView::resized()
{
    auto r = getLocalBounds().reduced(6, 4);
    auto top = r.removeFromTop(30);
    title.setBounds(top.removeFromLeft(juce::jlimit(70, 220, top.getWidth() - 945)).withTrimmedLeft(4));
    bpmBtn.setBounds(top.removeFromLeft(170).reduced(2));
    halfBtn.setBounds(top.removeFromLeft(30).reduced(2));
    doubleBtn.setBounds(top.removeFromLeft(30).reduced(2));
    tapBtn.setBounds(top.removeFromLeft(tapArmed ? 104 : 54).reduced(2));
    keyBtn.setBounds(top.removeFromLeft(150).reduced(2));
    anchorBtn.setBounds(top.removeFromLeft(190).reduced(2));
    clearBtn.setBounds(top.removeFromRight(62).reduced(2));
    loadBtn.setBounds(top.removeFromRight(62).reduced(2));
    top.removeFromRight(8);
    splitBtn.setBounds(top.removeFromRight(54).reduced(2));
    waveBtn.setBounds(top.removeFromRight(54).reduced(2));
    midiBtn.setBounds(top.removeFromRight(50).reduced(2));
    // stems: the free space between ANCHOR and WAVE (power + 4 cells), centred
    top.reduce(6, 0);
    stemStrip.setBounds(top.withSizeKeepingCentre(juce::jmin(top.getWidth(), 22 + 3 + 4 * 46 + 3 * 4), top.getHeight()));
    stemStrip.setVisible(top.getWidth() >= 120);
    auto infoRow = r.removeFromTop(22);
    hearBtn.setBounds(infoRow.removeFromRight(160).reduced(2, 1));
    gridBtn.setBounds(infoRow.removeFromRight(58).reduced(2, 1));
    padHereBtn.setBounds(infoRow.removeFromRight(110).reduced(2, 1));
    info.setBounds(infoRow.withTrimmedLeft(4));

    auto sel = r.removeFromBottom(30);
    auto chop = r.removeFromBottom(30);
    r.removeFromBottom(2);
    canvas.setBounds(r);
    {
        auto b = r.withTrimmedTop(24 + 18).removeFromTop(26).reduced(4, 1);
        doneEditBtn.setBounds(b.removeFromRight(70));
        playPadBtn.setBounds(b.removeFromRight(90).withTrimmedRight(4));
        toEndBtn.setBounds(b.removeFromRight(80).withTrimmedRight(4));
        padTempoBtn.setBounds(b.removeFromRight(150).withTrimmedRight(4));
        silenceBtn.setBounds(b.removeFromRight(110).withTrimmedRight(4));
        editBanner.setBounds(b.removeFromLeft(juce::jmin(560, b.getWidth())));
    }

    toolBox.setBounds(chop.removeFromLeft(150).reduced(2));
    if (focusBox.isVisible()) focusBox.setBounds(chop.removeFromLeft(100).reduced(2));
    if (amount.isVisible())
    {
        amountLabel.setBounds(chop.removeFromLeft(42));
        amount.setBounds(chop.removeFromLeft(150).reduced(2));
    }
    runBtn.setBounds(chop.removeFromLeft(64).reduced(2));
    autoMapBtn.setBounds(chop.removeFromLeft(84).reduced(2));
    clearCandBtn.setBounds(chop.removeFromRight(60).reduced(2));
    acceptBtn.setBounds(chop.removeFromRight(70).reduced(2));
    mapMenuBtn.setBounds(chop.removeFromRight(24).reduced(1, 2));
    mapBtn.setBounds(chop.removeFromRight(100).reduced(2));
    if (cutBtn.isVisible()) cutBtn.setBounds(chop.removeFromRight(46).reduced(2));
    lengthBox.setBounds(chop.removeFromRight(124).reduced(2));
    candInfo.setBounds(chop.reduced(6, 0));

    sMinus.setBounds(sel.removeFromLeft(24).reduced(1));
    sPlus.setBounds(sel.removeFromLeft(24).reduced(1));
    // what is right of it needs 48 (end) + 144 (FIT) + 406 (snap .. AUTO) + 270 (assign)
    selInfo.setBounds(sel.removeFromLeft(juce::jlimit(250, 400, sel.getWidth() - 868)).reduced(4, 0));
    eMinus.setBounds(sel.removeFromLeft(24).reduced(1));
    ePlus.setBounds(sel.removeFromLeft(24).reduced(1));
    sel.removeFromLeft(6);
    fitBtn.setBounds(sel.removeFromLeft(114).reduced(2));
    fitMenuBtn.setBounds(sel.removeFromLeft(24).reduced(1, 2));
    sel.removeFromLeft(6);
    assignModeBtn.setBounds(sel.removeFromRight(100).reduced(2));
    assignBtn.setBounds(sel.removeFromRight(170).reduced(2));
    snapBox.setBounds(sel.removeFromLeft(140).reduced(2));
    zoomSelBtn.setBounds(sel.removeFromLeft(76).reduced(2));
    zoomAllBtn.setBounds(sel.removeFromLeft(40).reduced(2));
    loopBtn.setBounds(sel.removeFromLeft(52).reduced(2));
    autoBtn.setBounds(sel.removeFromLeft(92).reduced(2));
}

void SourceView::timerCallback()
{
    if (proc.engine.previewSlot.load() == slot && (proc.engine.previewFrame.load() >= 0 || markFrame >= 0)) canvas.repaint();
    if (tapArmed)
    {
        const auto idle = juce::Time::getMillisecondCounter() - tapLastMs;
        if (tapTimes.size() >= 4 ? idle > 2000 : idle > 6000) finishTap(tapTimes.size() >= 4);
    }
    if (wasLoading[(size_t) slot] != proc.isSourceLoading(slot)) { wasLoading[(size_t) slot] = proc.isSourceLoading(slot); refresh(); }
    if (midiBtn.isEnabled() != proc.stemMidiAvailable(slot)) updateHeader(); // stem notes arrive / leave
}

bool SourceView::auditioningHere() const
{
    return proc.engine.previewFrame.load() >= 0.0 && proc.engine.previewSlot.load() == slot;
}

void SourceView::auditionSelection(bool keepPosition)
{
    const auto& v = view();
    if (v.selStart < 0 || v.selEnd <= v.selStart) return;
    if (keepPosition && auditioningHere()) proc.engine.previewUpdate(slot, v.selStart, v.selEnd, proc.ui.loopAudition);
    else proc.engine.previewRange(slot, v.selStart, v.selEnd, proc.ui.loopAudition);
}

void SourceView::refreshAutoButton()
{
    using A = UiState::AutoPlay;
    proc.ui.autoAudition = proc.ui.autoPlay != A::Off; // the older switch some paths still read
    autoBtn.setButtonText(proc.ui.autoPlay == A::Whole ? "AUTO ALL" : proc.ui.autoPlay == A::Edge ? "AUTO EDGE" : "AUTO OFF");
    autoBtn.setToggleState(proc.ui.autoPlay != A::Off, juce::dontSendNotification);
}

void SourceView::auditionAfterEdit(int edge)
{
    const auto& v = view();
    const auto d = data();
    if (d == nullptr || v.selStart < 0 || v.selEnd <= v.selStart) return;
    if (auditioningHere()) { auditionSelection(true); return; } // it plays: it goes on with the new edges
    using A = UiState::AutoPlay;
    if (proc.ui.autoPlay == A::Off) return;
    const int64_t around = (int64_t) (2.0 * d->sampleRate);
    if (proc.ui.autoPlay == A::Whole || v.selEnd - v.selStart <= 2 * around) { auditionSelection(); return; }
    if (edge == 0) proc.engine.previewRange(slot, v.selStart, v.selStart + around, false);
    else proc.engine.previewRange(slot, v.selEnd - around, v.selEnd, false); // the end (also a new / moved region)
}

void SourceView::auditionFrom(int64_t frame)
{
    const auto d = data();
    if (d == nullptr) return;
    markFrame = -1;
    proc.engine.previewRange(slot, frame, d->numFrames, false);
}

void SourceView::stopAudition()
{
    proc.engine.stopPreview();
    markFrame = -1;
}

void SourceView::quickAssign()
{
    const auto& v = view();
    if (v.selStart < 0 || v.selEnd <= v.selStart) { proc.setStatus("Select a region first (drag on the waveform)"); return; }
    proc.assignToNextEmptyPad(slot, v.selStart, v.selEnd);
}

void SourceView::padHere()
{
    if (data() == nullptr) return;
    if (!auditioningHere()) { proc.setStatus("C sets a pad start while the sample plays: press Space or click the wave to play it"); return; }
    proc.markNextEmptyPad(slot, proc.engine.previewFrame.load());
}

void SourceView::zoomToSelection()
{
    auto& v = view();
    if (v.selStart < 0 || v.selEnd <= v.selStart) return;
    const double len = (double) (v.selEnd - v.selStart);
    v.viewLen = len * 1.25;
    v.viewStart = (double) v.selStart - len * 0.125;
    clampView();
    canvas.repaint();
}

void SourceView::setSelection(int64_t s, int64_t e, bool audition)
{
    auto& v = view();
    v.selStart = s;
    v.selEnd = e;
    selectionChanged();
    canvas.repaint();
    if (audition) auditionSelection();
}

void SourceView::nudge(bool end, int64_t ms)
{
    const auto d = data();
    auto& v = view();
    if (d == nullptr || v.selStart < 0) return;
    const int64_t frames = juce::ModifierKeys::currentModifiers.isAltDown() ? (ms < 0 ? -1 : 1) : (int64_t) std::llround(ms * 0.001 * d->sampleRate);
    if (end) v.selEnd = juce::jlimit<int64_t>(v.selStart + 1, d->numFrames, v.selEnd + frames);
    else v.selStart = juce::jlimit<int64_t>(0, v.selEnd - 1, v.selStart + frames);
    if (v.selectedCandidate >= 0 && v.selectedCandidate < (int) v.candidates.size())
    {
        v.candidates[(size_t) v.selectedCandidate].start = v.selStart;
        auto& c = v.candidates[(size_t) v.selectedCandidate];
        c.end = v.selEnd;
        if (end) { c.foundEnd = v.selEnd; c.manualEnd = true; }
    }
    selectionChanged();
    commitPadEdit();
    canvas.repaint();
    // a looping audition goes on with the new edges; else listen around the edge that moved
    if (auditioningHere() && proc.ui.loopAudition) { auditionSelection(true); return; }
    if (end) proc.engine.previewRange(slot, std::max<int64_t>(v.selStart, v.selEnd - (int64_t) (0.4 * d->sampleRate)), v.selEnd, false);
    else proc.engine.previewRange(slot, v.selStart, std::min<int64_t>(v.selEnd, v.selStart + (int64_t) (0.4 * d->sampleRate)), false);
}

void SourceView::runChopTool(bool again)
{
    const auto d = data();
    if (d == nullptr) return;
    auto& v = view();
    // a clicked candidate (or a live parameter change) keeps the range of the last run; a hand-made selection is a new range
    const bool ownSel = v.selStart >= 0 && v.selEnd > v.selStart && v.selectedCandidate < 0;
    if (v.selectedCandidate < 0) { v.rangeFrom = ownSel ? v.selStart : -1; v.rangeTo = ownSel ? v.selEnd : -1; }
    else v.selStart = v.selEnd = -1;
    const bool hasSel = v.rangeFrom >= 0 && v.rangeTo > v.rangeFrom;
    const int64_t from = hasSel ? v.rangeFrom : 0, to = hasSel ? v.rangeTo : d->numFrames;
    const int prevTool = lastRunTool;
    lastRunTool = toolBox.getSelectedId();
    juce::String note;
    const auto g = grid();
    const int tool = toolBox.getSelectedId();
    std::vector<ChopCandidate> c;
    if (tool == 1)
    {
        if (!d->analysis.ready) { proc.setStatus("Analysis is still running..."); return; }
        SpotParams p;
        const int f = focusBox.getSelectedId();
        p.focus = f == 2 ? SpotFocus::Attack : f == 3 ? SpotFocus::Tonal : f == 4 ? SpotFocus::Phrase : SpotFocus::Hybrid;
        p.maxSpots = (int) amount.getValue();
        // the same range + focus + count clicked again: the next round avoids what was offered before
        const juce::String key = juce::String(from) + ":" + juce::String(to) + ":" + juce::String(f) + ":" + juce::String(p.maxSpots);
        if (key != v.spotKey) { v.spotKey = key; v.spotRound = 0; v.spotShown.clear(); }
        else if (again && !v.candidates.empty() && prevTool == 1)
        {
            for (const auto& x : v.candidates) v.spotShown.push_back(x.start);
            ++v.spotRound;
        }
        p.round = v.spotRound;
        p.avoid = v.spotShown;
        p.sensitivity = std::min(0.95f, 0.5f + 0.08f * (float) v.spotRound); // later rounds look at weaker moments too
        c = ChopEngine::findSpots(*d, from, to, p, g);
        // everything was offered already: start a new cycle (shuffled again)
        int fresh = 0;
        const int64_t near = (int64_t) (0.08 * d->sampleRate);
        for (const auto& x : c)
            fresh += std::none_of(v.spotShown.begin(), v.spotShown.end(), [&](int64_t a) { return std::abs(x.start - a) <= near; }) ? 1 : 0;
        if (v.spotRound > 0 && fresh < std::max(1, (int) c.size() / 3))
        {
            v.spotShown.clear();
            p.avoid.clear();
            c = ChopEngine::findSpots(*d, from, to, p, g);
            note = "all spots offered - new mix";
        }
        else if (v.spotRound > 0) note = "round " + juce::String(v.spotRound + 1) + ", " + juce::String(fresh) + " new";
        if (c.empty()) proc.setStatus("No confident spots found - try another focus or select by hand");
    }
    else if (tool == 2)
    {
        if (!g.valid()) { proc.setStatus("The analysis is still running..."); return; }
        // ids 1..5 are the original lengths (kept so a saved choice still means the same), 6..8 were added later
        static const double beats[] = { 0.25, 0.5, 1.0, 2.0, 4.0, 1.5, 8.0, 16.0 };
        c = ChopEngine::beatSlicer(*d, hasSel ? from : (int64_t) std::max(0.0, g.originFrame()), (int) amount.getValue(), beats[juce::jlimit(0, 7, focusBox.getSelectedId() - 1)], g);
    }
    else if (tool == 3 && focusBox.getSelectedId() == 1 && g.valid())
    {
        double beats = 0.0;
        c = ChopEngine::equalRegionsOnGrid(from, to, (int) amount.getValue(), d->numFrames, g, &beats);
        note = beats >= 4.0 ? juce::String((int) (beats / 4.0)) + " bar(s) each" : juce::String(beats, 2) + " beat(s) each";
    }
    else if (tool == 3) c = ChopEngine::equalRegions(from, to, (int) amount.getValue());
    else if (tool == 4)
    {
        if (!d->analysis.ready) { proc.setStatus("Analysis is still running..."); return; }
        c = ChopEngine::threshold(*d, from, to, (float) amount.getValue() / 100.0f, 0.06);
    }
    else
    {
        if (!g.valid()) { proc.setStatus("The analysis is still running..."); return; }
        static const GridDiv divs[] = { GridDiv::Bar, GridDiv::Half, GridDiv::Quarter, GridDiv::Eighth, GridDiv::Sixteenth };
        c = ChopEngine::gridChop(*d, from, to, g, divs[juce::jlimit(0, 4, focusBox.getSelectedId() - 1)]);
    }
    if (c.size() > (size_t) kNumPads)
    {
        note = "first 64 of " + juce::String((int) c.size()) + " (select a shorter part or a bigger step)";
        c.resize((size_t) kNumPads);
    }
    for (auto& x : c) x.foundEnd = x.end;
    ChopEngine::applyLength(c, proc.ui.chopLength, d->numFrames);
    v.candidates = std::move(c);
    v.selectedCandidate = -1;
    if (!v.candidates.empty() && proc.ui.autoMapPads) autoMapToPads(note);
    else if (!v.candidates.empty()) proc.setStatus(juce::String((int) v.candidates.size()) + " chops" + (note.isNotEmpty() ? ", " + note : juce::String()) + ". -> PADS puts them on pads.");
    refresh();
}

void SourceView::autoMapToPads(const juce::String& note)
{
    auto& v = view();
    if (v.candidates.empty()) return;
    const int bank = proc.ui.bank;
    int locked = 0;
    const int done = proc.autoMapCandidates(slot, v.candidates, bank, locked);
    const int first = bank * kPadsPerBank;
    juce::String msg = juce::String(done) + " chops on pads " + padLabel(first) + " - " + padLabel(first + kPadsPerBank - 1);
    if (locked > 0) msg << ", " << juce::String(locked) << " locked kept";
    if (done < (int) v.candidates.size()) msg << " (" << juce::String((int) v.candidates.size() - done) << " did not fit)";
    if (note.isNotEmpty()) msg << ", " << note;
    proc.setStatus(msg + ".  FIND = next spots, Ctrl+Z = undo");
    proc.listenersChanged();
}

void SourceView::chopParamChanged()
{
    auto& v = view();
    if (lastRunTool != 0 && lastRunTool == toolBox.getSelectedId() && !v.candidates.empty()) runChopTool();
    else updateHeader();
}

juce::String SourceView::chopHint() const
{
    const juce::String n((int) amount.getValue());
    switch (toolBox.getSelectedId())
    {
        case 1: return "Finds up to " + n + " good moments in the selection or the whole file";
        case 2: return "Takes " + n + " pieces of " + focusBox.getText() + " in a row, from the selection start (or beat 1)";
        case 3: return focusBox.getSelectedId() == 1 ? "Cuts the range into " + n + " equal pieces that lie on the BPM grid" : "Cuts the range into " + n + " equal pieces by time";
        case 4: return "Cuts at every hit louder than the threshold";
        case 5: return "Cuts the whole range at every " + focusBox.getText() + " line of the BPM grid";
        default: return {};
    }
}

void SourceView::mapToPads(int from, bool replace)
{
    auto& v = view();
    if (v.candidates.empty()) return;
    const int n = (int) v.candidates.size();
    const auto before = proc.project.state().pads;
    if (!replace && proc.project.firstEmptyPad(from) < 0) { proc.setStatus("No free pad from " + padLabel(from) + " on: the v next to -> PADS can replace pads"); return; }
    const int done = proc.mapCandidatesToEmptyPads(slot, v.candidates, from, replace);
    int first = -1, last = -1;
    for (int i = from; i < kNumPads; ++i)
        if (proc.project.state().pads[(size_t) i].sliceId != before[(size_t) i].sliceId) { if (first < 0) first = i; last = i; }
    juce::String msg = juce::String(done) + " chops on pads";
    if (first >= 0) { msg << " " << padLabel(first) << " - " << padLabel(last); proc.ui.selectedPad = first; proc.ui.bank = first / kPadsPerBank; }
    if (done < n) msg << " (" << juce::String(n - done) << " did not fit)";
    proc.setStatus(msg + ".  Ctrl+Z = undo");
    v.candidates.clear();
    v.selectedCandidate = -1;
    v.selStart = v.selEnd = -1;
    proc.listenersChanged();
}

void SourceView::setLengthMode(LengthMode m)
{
    auto& v = view();
    proc.ui.chopLength = m;
    for (auto& sv : proc.ui.src)
        if (auto sd = proc.project.sourceDataForSlot((int) (&sv - proc.ui.src.data()))) ChopEngine::applyLength(sv.candidates, m, sd->numFrames);
    if (v.selectedCandidate >= 0 && v.selectedCandidate < (int) v.candidates.size())
        setSelection(v.candidates[(size_t) v.selectedCandidate].start, v.candidates[(size_t) v.selectedCandidate].end, proc.ui.autoAudition);
    refresh();
}

void SourceView::candidatesEdited()
{
    const auto d = data();
    auto& v = view();
    if (d == nullptr) return;
    ChopEngine::applyLength(v.candidates, proc.ui.chopLength, d->numFrames);
    if (v.selectedCandidate >= 0 && v.selectedCandidate < (int) v.candidates.size())
    {
        v.selStart = v.candidates[(size_t) v.selectedCandidate].start;
        v.selEnd = v.candidates[(size_t) v.selectedCandidate].end;
        selectionChanged();
    }
}

double SourceView::tappedBpm() const
{
    const auto d = data();
    if (d == nullptr || tapTimes.size() < 3) return 0.0;
    // positions in the sample are exact whatever tempo is being heard; real time is the fallback for tapping in silence
    bool onSample = true;
    for (size_t i = 0; i < tapFrames.size(); ++i) onSample = onSample && tapFrames[i] >= 0.0 && (i == 0 || tapFrames[i] > tapFrames[i - 1]);
    const double p = onSample ? ChopEngine::tapPeriod(tapFrames) / d->sampleRate : ChopEngine::tapPeriod(tapTimes);
    if (p <= 0.0) return 0.0;
    double bpm = 60.0 / p;
    // a hand is +-1 %: when the analysis says nearly the same, its number is the exact one
    for (double k : { 0.25, 0.5, 1.0, 2.0, 4.0 })
        if (d->analysis.bpm > 20.0 && std::abs(d->analysis.bpm * k / bpm - 1.0) < 0.02) return d->analysis.bpm * k;
    return bpm;
}

void SourceView::tap()
{
    const auto d = data();
    if (d == nullptr) return;
    const bool playing = proc.engine.previewFrame.load() >= 0 && proc.engine.previewSlot.load() == slot;
    tapLastMs = juce::Time::getMillisecondCounter();
    if (!tapArmed)
    {
        tapArmed = true;
        tapTimes.clear();
        tapFrames.clear();
        proc.setStatus("TAP: press T (or click TAP) on every beat, 4 times or more. Esc = cancel");
        if (!playing)
        {
            const auto& v = view();
            auditionFrom(v.selStart >= 0 ? v.selStart : (int64_t) std::max(0.0, v.viewStart));
            updateHeader();
            tapBtn.setButtonText("TAP  [T]");
            return; // the first press starts the sample, the next ones are the beats
        }
    }
    tapTimes.push_back(juce::Time::getMillisecondCounterHiRes() * 0.001);
    tapFrames.push_back(playing ? proc.engine.previewFrame.load() : -1.0);
    if (tapTimes.size() > 64) { tapTimes.erase(tapTimes.begin()); tapFrames.erase(tapFrames.begin()); }
    const double bpm = tappedBpm();
    updateHeader();
    tapBtn.setButtonText(bpm > 0.0 ? juce::String(bpm, 1) + "  x" + juce::String((int) tapTimes.size()) : "TAP  x" + juce::String((int) tapTimes.size()));
}

void SourceView::finishTap(bool apply)
{
    const double bpm = tappedBpm();
    const double firstFrame = tapFrames.empty() ? -1.0 : tapFrames.front();
    tapArmed = false;
    tapTimes.clear();
    tapFrames.clear();
    const auto d = data();
    if (apply && d != nullptr && bpm >= 20.0 && bpm <= 400.0)
    {
        proc.project.edit("Tap tempo", [&](ProjectState& s)
        {
            auto& src = s.sources[(size_t) slot];
            src.bpmOverride = bpm;
            if (firstFrame >= 0.0) // the first tap is a beat: put the grid there, on the hit it was aimed at
            {
                const int64_t on = ChopEngine::nearestOnset(*d, (int64_t) firstFrame, (int64_t) (0.09 * d->sampleRate));
                src.originOverride = (on >= 0 ? (double) on : firstFrame) / d->sampleRate;
            }
        });
        proc.setStatus("SRC " + juce::String(slot + 1) + " tempo tapped: " + juce::String(bpm, 1) + " BPM, the first tap is beat 1 (drag the flag to move it, Ctrl+Z = undo)");
    }
    else proc.setStatus(apply ? "Tap tempo: no steady beat" : "Tap tempo cancelled");
    refresh();
}

int64_t SourceView::pieceEnd() const
{
    const int pad = fitPad();
    return pad >= 0 ? proc.padPieceEnd(pad) : proc.ui.src[(size_t) slot].selEnd;
}

int SourceView::fitPad() const
{
    if (const int pad = editingPad(); pad >= 0) return pad;
    const auto& v = proc.ui.src[(size_t) slot];
    if (v.selStart < 0 || v.selEnd <= v.selStart) return -1;
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto& p = proc.project.state().pads[(size_t) i];
        if (p.assigned && p.src == slot && p.start == v.selStart && p.end == v.selEnd) return i;
    }
    return -1;
}

double SourceView::suggestedFit() const
{
    const auto& v = proc.ui.src[(size_t) slot];
    return nearestFitBeats(proc.pieceBeats(slot, v.selStart, v.selEnd, fitPad()));
}

void SourceView::updateFitButton()
{
    const auto& v = view();
    const bool have = data() != nullptr && v.selStart >= 0 && v.selEnd > v.selStart;
    fitBtn.setEnabled(have);
    fitMenuBtn.setEnabled(have);
    const int pad = have ? fitPad() : -1;
    const double on = pad >= 0 ? proc.project.state().pads[(size_t) pad].s.fitBeats : 0.0;
    fitBtn.setToggleState(on > 0.0, juce::dontSendNotification);
    fitBtn.setButtonText(!have ? juce::String("FIT") : on > 0.0 ? "= " + beatsLabel(on) : "FIT " + beatsLabel(suggestedFit()));
    fitBtn.setTooltip(on > 0.0 ? padLabel(pad) + " always lasts " + beatsLabel(on) + " at the project tempo: drag its edges, the length stays. Click = off."
                               : "Stretch this piece so that it lasts exactly a whole number of bars at the project tempo (SRC BPM is not needed). "
                                 "Only this pad changes; a new selection goes on the next free pad. v = another length, or the tempo of the whole sample.");
}

void SourceView::applyFit(double beats)
{
    auto& v = view();
    if (v.selStart < 0 || v.selEnd <= v.selStart) { proc.setStatus("Select a region first (drag on the waveform)"); return; }
    int pad = fitPad();
    if (pad < 0 && beats <= 0.0) return;
    proc.project.beginGesture("Fit to " + beatsLabel(beats)); // pad + fit = one undo step
    if (pad < 0) pad = proc.assignToNextEmptyPad(slot, v.selStart, v.selEnd);
    if (pad >= 0) proc.setPadsFit({ pad }, beats);
    proc.project.endGesture();
    if (pad < 0) return;
    proc.ui.selectedPad = proc.ui.editingPad = pad; // its edges can be corrected right away
    proc.listenersChanged();
}

void SourceView::askBars(const juce::String& title, const juce::String& text, std::function<void(double)> done)
{
    auto* w = new juce::AlertWindow(title, text, juce::MessageBoxIconType::NoIcon, this);
    w->addTextEditor("v", "4");
    w->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey));
    w->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    w->enterModalState(true, juce::ModalCallbackFunction::create([w, done = std::move(done), safe = juce::Component::SafePointer<SourceView>(this)](int res)
    {
        const double bars = w->getTextEditorContents("v").replaceCharacter(',', '.').getDoubleValue();
        if (res == 1 && safe != nullptr && bars > 0.0) done(juce::jlimit(0.125, kMaxFitBeats, bars * 4.0));
    }), true);
}

void SourceView::showFitMenu()
{
    const auto d = data();
    const auto v = view();
    if (d == nullptr || v.selStart < 0 || v.selEnd <= v.selStart) return;
    const int pad = fitPad();
    const double on = pad >= 0 ? proc.project.state().pads[(size_t) pad].s.fitBeats : 0.0;
    const double best = suggestedFit();
    int64_t ps = v.selStart, pe = pieceEnd();
    proc.attackPiece(slot, ps, pe);
    const double seconds = (double) (pe - ps) / d->sampleRate; // the tempo items: the piece as shown, edges on its attacks
    juce::PopupMenu m;
    m.addSectionHeader("ONLY THIS PIECE: stretch it to");
    for (int i = 0; i < (int) std::size(kFitBeats); ++i)
        m.addItem(10 + i, beatsLabel(kFitBeats[i]) + (std::abs(kFitBeats[i] - best) < 1.0e-6 ? "   (nearest)" : ""), true, std::abs(on - kFitBeats[i]) < 1.0e-6);
    m.addItem(2, "Other length...");
    m.addItem(1, "Off (its own length)", on > 0.0);
    m.addSectionHeader("WHOLE SAMPLE: take its tempo from this piece");
    int shown = 0;
    for (int i = 0; i < (int) std::size(kFitBeats); ++i)
    {
        const double bpm = HPSamplerProcessor::tempoOfPiece(seconds, kFitBeats[i]);
        if (bpm < 40.0 || bpm > 250.0) continue; // lengths that make no musical sense for this piece
        m.addItem(40 + i, "It is " + beatsLabel(kFitBeats[i]) + "  ->  SRC BPM " + juce::String(bpm, 1));
        ++shown;
    }
    m.addItem(3, shown > 0 ? "It is another length..." : "It is ... bars");
    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&fitMenuBtn), [this, v, end = pieceEnd()](int r)
    {
        if (r == 0) return;
        auto whole = [this, v, end](double beats) { proc.setSourceTempoFromPiece(slot, v.selStart, end, beats); };
        if (r == 1) applyFit(0.0);
        else if (r == 2) askBars("Fit this piece", "How many bars should it last? (0.25 = one beat)", [this](double beats) { applyFit(beats); });
        else if (r == 3) askBars("Tempo of the whole sample", "How many bars is this piece? (0.25 = one beat)", whole);
        else if (r >= 40) whole(kFitBeats[r - 40]);
        else applyFit(kFitBeats[r - 10]);
    });
}

void SourceView::showBpmMenu()
{
    const auto d = data();
    if (d == nullptr) return;
    const auto& s = proc.project.state().sources[(size_t) slot];
    juce::PopupMenu m;
    m.addItem(10, "Tap it: TAP button or T on every beat");
    m.addItem(1, "Type source BPM...");
    if (d->analysis.bpm > 20.0)
    {
        m.addItem(2, "Use detected " + juce::String(d->analysis.bpm, 2) + " (" + juce::String(juce::roundToInt(d->analysis.bpmConfidence * 100)) + "% sure)");
        m.addItem(3, "Detected x2 = " + juce::String(d->analysis.bpm * 2.0, 2));
        m.addItem(4, "Detected /2 = " + juce::String(d->analysis.bpm / 2.0, 2));
        // the other readings the analysis weighed: one click instead of a bar selected on a wrong grid
        const auto& others = d->analysis.otherTempos;
        for (size_t i = 0; i < others.size(); ++i)
        {
            const double k = others[i].bpm / d->analysis.bpm;
            juce::String how;
            if (std::abs(k / (4.0 / 3.0) - 1.0) < 0.015) how = "  = x4/3: the beat in threes (shuffle, 6/8, 12/8)";
            else if (std::abs(k / 0.75 - 1.0) < 0.015) how = "  = x3/4";
            else if (std::abs(k / 1.5 - 1.0) < 0.015) how = "  = x3/2";
            else if (std::abs(k / (2.0 / 3.0) - 1.0) < 0.015) how = "  = x2/3";
            m.addItem(20 + (int) i, "Also heard: " + juce::String(others[i].bpm, 2) + how + "  (its beat 1)");
        }
    }
    m.addItem(5, "From selection: it is 1 bar", view().selEnd > view().selStart);
    m.addItem(6, "From selection: it is 2 bars", view().selEnd > view().selStart);
    m.addItem(11, "From selection: it is 4 bars", view().selEnd > view().selStart);
    m.addItem(12, "From selection: it is 8 bars", view().selEnd > view().selStart);
    m.addItem(7, "From selection: it is 4 beats... (custom)", view().selEnd > view().selStart);
    m.addSeparator();
    m.addItem(8, "Reset to analysis", s.bpmOverride > 0 || s.originOverride >= 0);
    m.addItem(9, "Set beat 1 to the selection start (on its attack)", view().selStart >= 0);
    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&bpmBtn), [this, d](int r)
    {
        auto setBpm = [this](double b, double origin = -2.0)
        {
            proc.project.edit("Source BPM", [&](ProjectState& st)
            {
                st.sources[(size_t) slot].bpmOverride = juce::jlimit(20.0, 400.0, b);
                if (origin > -1.5) st.sources[(size_t) slot].originOverride = origin;
            });
        };
        const auto& v = view();
        const int64_t pieceStart = v.selStart, pieceStop = pieceEnd();
        int64_t beatOne = v.selStart, unusedEnd = pieceStop;
        proc.attackPiece(slot, beatOne, unusedEnd); // beat 1 on the attack, not a few ms beside it
        const double selStartSec = (double) beatOne / d->sampleRate;
        if (r == 10) { grabKeyboardFocus(); tap(); }
        else if (r == 1 || r == 7)
        {
            auto* w = new juce::AlertWindow(r == 1 ? "Source BPM" : "Selection length", r == 1 ? "Tempo of this recording:" : "How many beats is the selection?", juce::MessageBoxIconType::NoIcon, this);
            w->addTextEditor("v", r == 1 ? juce::String(effectiveSourceBpm(proc.project.state().sources[(size_t) slot], d.get()) > 0 ? effectiveSourceBpm(proc.project.state().sources[(size_t) slot], d.get()) : 120.0, 2) : "4");
            w->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey));
            w->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
            w->enterModalState(true, juce::ModalCallbackFunction::create([this, w, r, setBpm, pieceStart, pieceStop](int res)
            {
                if (res == 1)
                {
                    const double val = w->getTextEditorContents("v").replaceCharacter(',', '.').getDoubleValue();
                    if (r == 1 && val > 20.0) setBpm(val);
                    if (r == 7 && val > 0.0) proc.setSourceTempoFromPiece(slot, pieceStart, pieceStop, val);
                }
            }), true);
        }
        else if (r == 2) setBpm(d->analysis.bpm);
        else if (r == 3) setBpm(d->analysis.bpm * 2.0);
        else if (r == 4) setBpm(d->analysis.bpm / 2.0);
        else if (r >= 20 && r < 20 + (int) d->analysis.otherTempos.size())
        {
            const auto& o = d->analysis.otherTempos[(size_t) (r - 20)];
            setBpm(o.bpm, o.originSeconds); // with the beat 1 that reading found
        }
        else if (r == 5 || r == 6 || r == 11 || r == 12)
            proc.setSourceTempoFromPiece(slot, pieceStart, pieceStop, r == 5 ? 4.0 : r == 6 ? 8.0 : r == 11 ? 16.0 : 32.0);
        else if (r == 8) proc.project.edit("Reset source BPM", [&](ProjectState& st) { st.sources[(size_t) slot].bpmOverride = 0; st.sources[(size_t) slot].originOverride = -1; });
        else if (r == 9) proc.project.edit("Set beat 1", [&](ProjectState& st) { st.sources[(size_t) slot].originOverride = selStartSec; });
    });
}

void SourceView::showKeyMenu()
{
    juce::PopupMenu m, minor, major;
    for (int i = 0; i < 12; ++i)
    {
        minor.addItem(100 + i, MusicalKey { i, 0 }.label());
        major.addItem(200 + i, MusicalKey { i, 1 }.label());
    }
    m.addSubMenu("Minor", minor);
    m.addSubMenu("Major", major);
    m.addItem(2, "No key (drums / noise / speech) - never transpose");
    m.addSeparator();
    m.addItem(1, "Reset to analysis");
    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&keyBtn), [this](int r)
    {
        if (r == 0) return;
        proc.project.edit("Source key", [&](ProjectState& st)
        {
            auto& s = st.sources[(size_t) slot];
            if (r == 1) s.keyOverrideRoot = -2;
            else if (r == 2) s.keyOverrideRoot = -1;
            else { s.keyOverrideRoot = r % 100; s.keyOverrideMode = r >= 200 ? 1 : 0; }
        });
    });
}

void SourceView::openFile()
{
    chooser = std::make_unique<juce::FileChooser>("Load audio into SRC " + juce::String(slot + 1), juce::File(), "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg");
    chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [this](const juce::FileChooser& fc)
    {
        const auto f = fc.getResult();
        if (f.existsAsFile()) proc.loadSource(slot, f);
    });
}

void SourceView::filesDropped(const juce::StringArray& files, int, int)
{
    if (!files.isEmpty()) proc.loadSource(slot, juce::File(files[0]));
}

void SourceView::playFromKeyboard()
{
    const auto& v = view();
    if (v.selStart >= 0 && v.selEnd > v.selStart) auditionSelection();
    else if (data()) auditionFrom((int64_t) v.viewStart);
}

bool SourceView::keyPressed(const juce::KeyPress& k)
{
    auto& v = view();
    const auto d = data();
    // Space goes to the editor (one play / stop switch for the whole plug-in)
    if (k == juce::KeyPress::returnKey) { quickAssign(); return true; }
    if (k == juce::KeyPress::escapeKey && tapArmed) { finishTap(false); return true; }
    if (tapArmed && !k.getModifiers().isCtrlDown() && (k.getKeyCode() == 'T' || k.getKeyCode() == 't')) { tap(); return true; }
    if (k == juce::KeyPress::escapeKey && proc.ui.padMode == UiState::PadMode::Cut) return false; // the editor ends PICK
    if (k == juce::KeyPress::escapeKey && !proc.ui.padSel.empty()) { proc.clearPadPick(); return true; } // the Shift+click pick goes first
    if (k == juce::KeyPress::escapeKey) { stopAudition(); proc.ui.padMode = UiState::PadMode::Perform; endPadEdit(); return true; }
    if (!k.getModifiers().isCtrlDown() && !k.getModifiers().isAltDown() && !k.getModifiers().isCommandDown())
    {
        // C (also the same key on a Russian layout: U+0441 / U+0421)
        const auto ch = k.getTextCharacter();
        if (k.getKeyCode() == 'C' || k.getKeyCode() == 'c' || ch == 'c' || ch == 'C' || ch == (juce::juce_wchar) 0x0441 || ch == (juce::juce_wchar) 0x0421)
        { padHere(); return true; }
    }
    if (k.getTextCharacter() == 'z' || k.getTextCharacter() == 'Z') { zoomToSelection(); return true; }
    if ((k.getTextCharacter() == 'm' || k.getTextCharacter() == 'M') && d)
    {
        // quick chop while listening: each M closes a slice from the previous mark
        const double pf = proc.engine.previewFrame.load();
        if (pf < 0) { proc.setStatus("M marks slices while audio is playing (click the wave to play)"); return true; }
        const int64_t now = ChopEngine::snap(*d, (int64_t) pf, SnapMode::Transient, grid(), GridDiv::Sixteenth, (int64_t) (0.03 * d->sampleRate));
        if (markFrame >= 0 && now > markFrame + 64)
        {
            v.candidates.push_back({ markFrame, now, 1.0f, "Mark", now });
            ChopEngine::applyLength(v.candidates, proc.ui.chopLength, d->numFrames);
            proc.setStatus("Marked slice " + juce::String((int) v.candidates.size()) + "  (-> PADS to map them)");
            updateHeader();
        }
        markFrame = now;
        canvas.repaint();
        return true;
    }
    if (k == juce::KeyPress::deleteKey || k == juce::KeyPress::backspaceKey)
    {
        if (v.selectedCandidate >= 0 && v.selectedCandidate < (int) v.candidates.size())
        {
            v.candidates.erase(v.candidates.begin() + v.selectedCandidate);
            v.selectedCandidate = -1;
            refresh();
        }
        return true;
    }
    if (k.getKeyCode() == juce::KeyPress::leftKey || k.getKeyCode() == juce::KeyPress::rightKey)
    {
        const int dir = k.getKeyCode() == juce::KeyPress::leftKey ? -1 : 1;
        const int ms = k.getModifiers().isShiftDown() ? 10 : 1;
        nudge(k.getModifiers().isCtrlDown(), dir * ms);
        return true;
    }
    return false;
}
} // namespace hps
