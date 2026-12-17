#pragma once

#include "app/PluginProcessor.h"
#include "ui/StemStrip.h"
#include "ui/Theme.h"

namespace hps
{
class SourceView;

// The big waveform screen of one source: ruler + beat grid, pad regions, selection with handles,
// chop candidates, overview. Frame-accurate whatever the zoom.
class WaveCanvas : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit WaveCanvas(SourceView& owner);
    void paint(juce::Graphics&) override;
    void mouseDown(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override;
    void mouseMove(const juce::MouseEvent&) override;
    void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void mouseDoubleClick(const juce::MouseEvent&) override {} // never used

    double frameToX(double f) const;
    double xToFrame(double x) const;

private:
    enum class Drag { None, NewSel, SelStart, SelEnd, MoveSel, ToPad, Origin, CandStart, CandEnd, Overview, Seek };
    juce::Rectangle<int> rulerArea() const;
    juce::Rectangle<int> padBand() const;
    juce::Rectangle<int> waveArea() const;
    juce::Rectangle<int> candBand() const;
    juce::Rectangle<int> overviewArea() const;
    void drawGrid(juce::Graphics&, juce::Rectangle<int> area, bool ruler);
    void drawWave(juce::Graphics&, juce::Rectangle<int> area, const SourceData& d);
    void drawSpectrogram(juce::Graphics&, juce::Rectangle<int> area, const SourceData& d);
    int64_t snapped(double frame, bool force = false) const;
    int candidateAt(juce::Point<int> p, int& edge) const; // edge: -1 start, 1 end, 0 body
    int padRegionAt(juce::Point<int> p) const;
    // a pad that plays to the end of the file is shown as a start line, not as a region over the rest of the file
    bool padIsToEnd(int pad) const;
    double padShownEnd(int pad) const; // to-end pads: up to the next pad's start on this source, else its end
    int toEndLineAt(juce::Point<int> p) const; // a to-end pad whose start line is under the mouse (wave area)
    bool startOnlySelection() const; // LEN: TO END click: only a start marker, the region runs to the end
    void showContextMenu(const juce::MouseEvent&);

    SourceView& owner;
    Drag drag = Drag::None;
    int64_t anchorFrame = 0, dragOffset = 0;
    int dragCandidate = -1;
    bool moved = false;
    juce::Image specImage;
    const void* specFor = nullptr;
};

class SourceView : public juce::Component, public juce::FileDragAndDropTarget, private juce::Timer
{
public:
    explicit SourceView(HPSamplerProcessor& p);
    ~SourceView() override;

    void setSlot(int slot);
    int  getSlot() const noexcept { return slot; }
    void refresh(); // project changed

    void paint(juce::Graphics&) override;
    void resized() override;
    bool keyPressed(const juce::KeyPress&) override;
    void playFromKeyboard();
    bool isInterestedInFileDrag(const juce::StringArray&) override { return true; }
    void filesDropped(const juce::StringArray& files, int, int) override;

    // used by the canvas
    HPSamplerProcessor& proc;
    UiState::SrcView& view() { return proc.ui.src[(size_t) slot]; }
    std::shared_ptr<const SourceData> data() const { return proc.project.sourceDataForSlot(slot); }
    SourceGrid grid() const { return proc.gridForSource(slot); }
    void auditionSelection(bool keepPosition = false); // keepPosition: a playing audition goes on (edges moved)
    // after an edit of the selection: AUTO ALL plays all of it, AUTO EDGE 2 s at the moved edge (0 start, 1 end, -1 any),
    // AUTO OFF nothing; a playing audition goes on with the new edges
    void auditionAfterEdit(int edge);
    void refreshAutoButton();
    bool auditioningHere() const;
    void auditionFrom(int64_t frame);
    void stopAudition();
    void padHere(); // C / PAD HERE: while this source plays, the next empty pad starts at the playhead
    void quickAssign();
    void zoomToSelection();
    void setSelection(int64_t s, int64_t e, bool audition);
    void clampView();
    void selectionChanged();
    int64_t markFrame = -1; // quick-chop mark while auditioning
    // Pad edit: the selection IS the pad's range while editingPad >= 0 (see UiState)
    int  editingPad() const;
    void candidatesEdited();      // an edge was dragged: re-apply LENGTH
    void commitPadEdit();
    // FIT: the piece (the edited pad, the pad that holds exactly the selection, else the selection on the next free pad)
    // lasts a musical length; its menu also takes the tempo of the whole sample from the piece
    int  fitPad() const;
    double suggestedFit() const;
    void applyFit(double beats);  // 0 = off
    void endPadEdit();

private:
    void timerCallback() override;
    void updateHeader();
    void showBpmMenu();
    void showFitMenu();
    void updateFitButton();
    void askBars(const juce::String& title, const juce::String& text, std::function<void(double beats)> done);
    void showKeyMenu();
    void runChopTool(bool again = false); // again: FIND clicked (FIND SPOTS brings other spots each time)
    void chopParamChanged();      // live: the candidates follow the tool's settings
    juce::String chopHint() const;
    void mapToPads(int fromPad, bool replace);
    void autoMapToPads(const juce::String& note = {}); // AUTO PADS on: the candidates replace the unlocked pads of the bank
    void setLengthMode(LengthMode m);
    void tap();
    void finishTap(bool apply);
    double tappedBpm() const;
    bool tapArmed = false;
    std::vector<double> tapTimes, tapFrames; // seconds / source frames of the audition (-1 = silent)
    juce::uint32 tapLastMs = 0;
    int lastRunTool = 0;
    juce::TextButton tapBtn { "TAP" }, gridBtn { "GRID" }, hearBtn, toEndBtn { "TO END" }, padHereBtn { "PAD HERE  [C]" };
    juce::ComboBox lengthBox;
    juce::TextButton cutBtn { "CUT" }, mapMenuBtn { "v" };
    void nudge(bool end, int64_t frames);
    void openFile();

    int slot = 0;
    int lastTool = 0;
    std::array<bool, kNumSources> wasLoading {};
    WaveCanvas canvas { *this };

    // header
    juce::TextButton loadBtn { "LOAD" }, clearBtn { "CLEAR" }, anchorBtn { "USE AS PROJECT ANCHOR" };
    juce::TextButton bpmBtn, keyBtn, halfBtn { "/2" }, doubleBtn { "x2" };
    juce::TextButton waveBtn { "WAVE" }, splitBtn { "SPLIT" }; // WAVE <-> SPEC: one button
    int lastSingleDisplay = 0;  // what WAVE/SPEC returns to from SPLIT
    // SRC MIDI: the notes of the audible stems at the project tempo. Drag = into the DAW (a click only says so),
    // right-click = key + save to a folder.
    struct MidiDragButton : juce::TextButton
    {
        using juce::TextButton::TextButton;
        std::function<juce::File()> makeFile;
        std::function<void()> onMenu;
        bool dragged = false;
        void mouseDown(const juce::MouseEvent& e) override
        {
            dragged = false;
            if (e.mods.isPopupMenu()) { if (onMenu) onMenu(); dragged = true; return; }
            juce::TextButton::mouseDown(e);
        }
        void mouseDrag(const juce::MouseEvent& e) override;
        void mouseUp(const juce::MouseEvent& e) override
        {
            if (dragged) { setState(juce::Button::buttonNormal); return; } // a drag / menu is not a click
            juce::TextButton::mouseUp(e);
        }
    };
    MidiDragButton midiBtn { "MIDI" };
    bool midiOriginalKey = false; // right-click: the source's own key instead of the project key
    void showMidiMenu();
    void saveStemMidi();
    juce::Label title, info;
    StemStrip stemStrip { proc };

    // chop toolbar
    juce::ComboBox toolBox, focusBox;
    juce::Slider amount;
    juce::Label amountLabel;
    juce::TextButton runBtn { "FIND" }, autoMapBtn { "AUTO PADS" }, mapBtn { "-> PADS" }, acceptBtn { "ACCEPT" }, clearCandBtn { "CLEAR" };
    juce::Label candInfo;

    // selection bar
    juce::Label selInfo;
    juce::TextButton sMinus { "<" }, sPlus { ">" }, eMinus { "<" }, ePlus { ">" };
    juce::ComboBox snapBox;
    juce::TextButton zoomSelBtn { "ZOOM SEL" }, zoomAllBtn { "ALL" }, loopBtn { "LOOP" }, autoBtn { "AUTO PLAY" };
    juce::TextButton fitBtn { "FIT" }, fitMenuBtn { "v" };
    juce::TextButton doneEditBtn { "DONE" }, playPadBtn { "PLAY PAD" };
    juce::TextButton silenceBtn { "CUT SILENCE" }, padTempoBtn { "TEMPO FROM PAD  v" };
    // the piece the selection stands for: a pad that plays to the end of the file ends where the next pad starts
    int64_t pieceEnd() const;
    juce::Label editBanner;
    juce::TextButton assignBtn { "-> NEXT PAD  [Enter]" }, assignModeBtn { "ASSIGN TO..." };
    std::unique_ptr<juce::FileChooser> chooser;
};
} // namespace hps
