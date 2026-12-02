// HandsFreeSnapshot -- renders the console to PNG files WITHOUT a window.
//
// Why this exists
// ===============
// Reviewing a GUI change used to mean launching the app and capturing the
// screen, which is unreliable for reasons that have nothing to do with the
// app: another window drifts in front of the capture, the desktop's DPI
// scaling rescales what comes back, and a resize is not finished rendering by
// the time the capture fires.
//
// juce::Component::createComponentSnapshot() renders a component tree into an
// Image directly. No window, no desktop peer, no compositor -- so the output
// is exactly what the paint code drew, at whatever size is asked for, and it
// is identical every run. That makes it usable in review, in a doc, and (if
// it is ever wanted) as the input to an image-diff test.
//
// What it renders
// ===============
//   console-idle.png   the state the app opens in -- no signal, no notches
//   console-live.png   a real published spectrum with three notches placed at
//                      staggered ages, so the sodium-to-ice ramp that the whole
//                      design is built around is actually visible -- two of
//                      them on lane 0 (L) and one on lane 1 (R), so the LANE
//                      column, the dashed R stem and the L/R picker all render
//                      with something real behind them, plus a RING RISK chip
//                      STAGED to Critical (see the note where it is set)
//   console-soundcheck-running.png
//                      lane M mid-measurement: the DO cell locked, the strip
//                      showing which output channel is being swept and how
//                      long is left, and the big DUNG that stops it
//   console-soundcheck-results.png
//                      the same run finished -- the margin curve and its
//                      marked bins over the analyser, the low-confidence band
//                      above 6 kHz dimmed, and the results strip carrying a
//                      hot-spot count plus the three sentences that are NOT a
//                      hot-spot count (saturated / could not measure / bad
//                      routing)
//   console-preset-music.png
//                      console-live's frame with the notch defaults set to
//                      presets/Music.json's OFF-LIST pair (Q 25, depth -10 dB),
//                      so the DEPTH and Q cells render the fba2626 behaviour:
//                      a value that sits on no combo rung is shown as text
//                      rather than leaving the combo blank
//
// The live shot uses the REAL path: audio is written into BOTH of slot 0's tap
// rings and the controller's runOnce() publishes genuine two-lane snapshots,
// exactly as tests/test_spectrumview.cpp does. Nothing here hand-writes a
// lookalike struct, so a snapshot that looks right is evidence the real
// pipeline is. Slot 1 is put in LINK so the routing table shows both states of
// the per-slot ring-risk control side by side.
//
// Usage:
//   HandsFreeSnapshot <out-dir> [width] [height] [--fast]
//
// --fast skips the real-time waits that age the notches. The ramp needs wall
// time to be visible (a notch cools over ~22 s), so the default run is slow on
// purpose; --fast is for checking layout, where age does not matter.

#include <juce_gui_basics/juce_gui_basics.h>

#include "app/CandidateClassifier.h"
#include "app/EmbeddedClassifier.h"
#include "app/MainComponent.h"
#include "app/SoundcheckController.h"
#include "dsp/Detector.h"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace
{
constexpr double kSampleRate = 48000.0;

// A plausible programme rather than a test tone: a pink-ish floor with a few
// musical partials on it. A single sine produces one spike and a flat line,
// which tells a reviewer nothing about how the trace actually reads.
std::vector<float> makeHop (int hopIndex, int lane)
{
    std::vector<float> hop ((std::size_t) Detector::kHopSize);

    static const double partials[] = { 82.0, 164.0, 247.0, 392.0, 660.0,
                                       1240.0, 1920.0, 2600.0, 5200.0 };
    static const double gains[]    = { 0.28, 0.22, 0.30, 0.18, 0.12,
                                       0.16, 0.20, 0.08, 0.04 };

    juce::Random random ((juce::int64) (hopIndex + 1) * 7919 + (juce::int64) lane * 104729);

    for (std::size_t i = 0; i < hop.size(); ++i)
    {
        const double t = (double) (hopIndex * Detector::kHopSize + (int) i) / kSampleRate;

        double sample = 0.0;
        for (int p = 0; p < (int) std::size (partials); ++p)
        {
            // Lane 1 carries the same programme with a darker tilt -- more low
            // end, less top. Without it the L and R traces are identical and
            // the analyser's new L/R picker would redraw the same curve, which
            // proves nothing about which lane is being plotted.
            const double gain = gains[p] * (lane == 1 ? (p < 5 ? 1.25 : 0.55) : 1.0);
            sample += gain * std::sin (2.0 * juce::MathConstants<double>::pi
                                       * partials[p] * t);
        }

        sample += 0.05 * (random.nextDouble() * 2.0 - 1.0);   // broadband floor

        // Scaled to land the trace in the MIDDLE of the -90..0 dB window. At
        // unity the partials clamp along the top edge, which is honest
        // behaviour but makes a poor picture of how the plot reads.
        // Lands the trace across roughly -25..-70 dB, where real programme
        // material sits. At the previous 0.012 it ran along the top of the
        // window and the area fill covered most of the plot, which said more
        // about the test signal than about the design.
        hop[i] = (float) (sample * 0.0016);
    }

    return hop;
}

// Both lanes of the slot, written by the same loop: the controller drains one
// block from EACH tap per runOnce(), so feeding only lane 0 would publish a
// two-lane snapshot whose R half is silence.
void pump (LockFreeRingBuffer<float>& tapLane0, LockFreeRingBuffer<float>& tapLane1,
           NotchController& controller, int blocks, int& hopCounter)
{
    for (int block = 0; block < blocks; ++block)
    {
        const auto hopL = makeHop (hopCounter, 0);
        const auto hopR = makeHop (hopCounter, 1);
        ++hopCounter;
        tapLane0.write (hopL.data(), hopL.size());
        tapLane1.write (hopR.data(), hopR.size());
        controller.runOnce();
    }
}

bool writePng (const juce::Image& image, const juce::File& file)
{
    if (file.existsAsFile() && ! file.deleteFile())
        return false;

    juce::FileOutputStream stream (file);
    if (! stream.openedOk())
        return false;

    juce::PNGImageFormat png;
    return png.writeImageToStream (image, stream);
}

// The COPILOT panel alone at 2x: the full-console picture is too small to judge a diacritic or a clipped button.
bool shootCopilotZoom (MainComponent& app, const juce::File& file)
{
    const auto image = app.getCopilotPanelForTest().createComponentSnapshot (app.getCopilotPanelForTest().getLocalBounds(), true, 2.0f);
    if (! writePng (image, file))
        return false;
    std::cout << "wrote " << file.getFullPathName() << " (" << image.getWidth() << " x " << image.getHeight() << ")" << std::endl;
    return true;
}

bool shoot (MainComponent& app, const juce::File& file)
{
    // The whole tree, rendered into an Image. `true` = include child
    // components; without it only MainComponent's own paint() would land.
    const auto image = app.createComponentSnapshot (app.getLocalBounds(), true);

    if (! writePng (image, file))
    {
        std::cerr << "could not write " << file.getFullPathName() << std::endl;
        return false;
    }

    std::cout << "wrote " << file.getFullPathName()
              << " (" << image.getWidth() << " x " << image.getHeight() << ")"
              << std::endl;
    return true;
}
} // namespace

int main (int argc, char** argv)
{
    if (argc < 2)
    {
        std::cerr << "usage: HandsFreeSnapshot <out-dir> [width] [height] [--fast]"
                  << std::endl;
        return 2;
    }

    bool fast = false;
    for (int i = 1; i < argc; ++i)
        if (juce::String (argv[i]) == "--fast")
            fast = true;

    const juce::File outDir = juce::File::getCurrentWorkingDirectory()
                                  .getChildFile (juce::String (argv[1]));
    const auto created = outDir.createDirectory();
    if (created.failed())
    {
        std::cerr << created.getErrorMessage() << std::endl;
        return 1;
    }

    const int width  = argc > 2 && juce::String (argv[2]).containsOnly ("0123456789")
                           ? juce::String (argv[2]).getIntValue()
                           : MainComponent::kDefaultWidth;
    const int height = argc > 3 && juce::String (argv[3]).containsOnly ("0123456789")
                           ? juce::String (argv[3]).getIntValue()
                           : MainComponent::kDefaultHeight;

    // Brings up the MessageManager. No device is opened: startAudio() is a
    // deliberate separate call, which is exactly what lets the whole
    // application object be built on a machine with no interface attached.
    const juce::ScopedJuceInitialiser_GUI juceInit;

    MainComponent app;

    // No device is open, so the routing table would render with every channel
    // combo empty -- and an empty table cannot show whether a real channel
    // name survives its column. Inject the names a typical interface reports.
    const auto channels = []
    {
        juce::StringArray names;
        for (int i = 1; i <= 8; ++i)
            names.add ("Analogue " + juce::String (i));
        return names;
    }();

    auto& slots = app.getSlotPanelForTest();
    slots.inputChannelNamesProvider  = [channels] { return channels; };
    slots.outputChannelNamesProvider = [channels] { return channels; };
    slots.refresh();

    app.setSize (width, height);
    app.resized();   // headless: no peer, so drive the layout pass directly

    if (! shoot (app, outDir.getChildFile ("console-idle.png")))
        return 1;

    //--------------------------------------------------------------------
    // The live shot.
    auto* controller = app.getNotchControllerForTest (0);
    if (controller == nullptr)
    {
        std::cerr << "slot 0 has no controller" << std::endl;
        return 1;
    }

    auto& tapL = app.getAudioEngine().getTapBuffer (0, 0);
    auto& tapR = app.getAudioEngine().getTapBuffer (0, 1);
    controller->setSampleRate (kSampleRate);

    // Slot 0 stays INDEP (the default), slot 1 is made STEREO and switched to
    // LINK, so the routing table renders both states of the per-slot control
    // rather than a column of one repeated word. Slot 1 opens MONO, and the
    // LINK/INDEP control is deliberately hidden on a mono row -- a policy
    // about "the other channel" means nothing there.
    //
    // The config goes straight to the engine rather than through
    // changeSlotConfig(): that path runs the device restart cycle, which stops
    // and starts every controller's detector thread, and this tool drives
    // runOnce() by hand from the main thread. Engine slot config is plain
    // relaxed atomics and needs no restart (AudioEngine::setSlotConfig).
    {
        SlotConfig stereoSlot;
        stereoSlot.enabled = true;
        stereoSlot.width   = 2;
        app.getAudioEngine().setSlotConfig (1, stereoSlot);
    }
    app.setSlotLinked (1, true);
    slots.refresh();
    app.resized();

    int hop = 0;
    pump (tapL, tapR, *controller, 8, hop);

    // Three notches, placed at staggered wall-clock times so the ramp is
    // visible in ONE frame: the first has cooled to ice, the second is
    // mid-way, the third has just fired and is still sodium.
    // Lane 1 takes the middle placement: with INDEP the two lanes hold
    // DIFFERENT frequencies, which is the whole point of the mode and the only
    // way the LANE column, the dashed stem and the R flag tag can be checked.
    struct Placement { int lane; int index; double hz; double q; double depthDb; int waitMs; };
    const Placement placements[] = {
        { 0, 0,  247.0, 30.0, -18.0, fast ? 0 : 12000 },   // lane G: the rung the oldest howl earned
        { 1, 1, 1240.0, 30.0, -12.0, fast ? 0 :  9000 },   // steep-rise placement, one rung down
        { 0, 2, 1920.0, 30.0,  -6.0, fast ? 0 :  1500 },   // just placed: the ladder's first rung
    };

    for (const auto& placement : placements)
    {
        controller->setNotch (placement.lane, placement.index, placement.hz,
                              placement.q, placement.depthDb,
                              NotchController::Origin::Manual);
        pump (tapL, tapR, *controller, 2, hop);

        // The ledgers record a notch's first sighting on the refresh that
        // first SEES it, so each placement has to be observed before the wait
        // that ages it begins.
        app.getSpectrumViewForTest().refreshFromSnapshot();
        app.getNotchListPanelForTest().refreshFromSnapshot();

        if (placement.waitMs > 0)
        {
            std::cout << "ageing notch at " << placement.hz << " Hz for "
                      << placement.waitMs << " ms" << std::endl;
            juce::Thread::sleep (placement.waitMs);
        }
    }

    pump (tapL, tapR, *controller, 4, hop);
    app.getSpectrumViewForTest().refreshFromSnapshot();
    app.getNotchListPanelForTest().refreshFromSnapshot();

    // Lane D: one row unjudged, one GOOD, one FALSE -- the FALSE row is
    // still in this (stale) snapshot because nothing is pumped after the
    // click, which is exactly the frame an operator sees for the ~250 ms
    // before the panel's next refresh drops it. Rows are found by their
    // displayed frequency text rather than by index: placement order in the
    // loop above is an implementation detail, not a promise about row order.
    {
        auto& list = app.getNotchListPanelForTest();
        int goodRow = -1, falseRow = -1;
        for (int i = 0; i < list.rowCountForTest(); ++i)
        {
            const auto freq = list.rowForTest (i).freq;
            if (freq == "247 Hz")
                goodRow = i;
            else if (freq == "1.9 kHz")
                falseRow = i;
        }
        if (goodRow < 0 || falseRow < 0)
        {
            std::cerr << "snapshot: could not find 247 Hz / 1.9 kHz rows to "
                          "click verdicts on (goodRow=" << goodRow
                       << " falseRow=" << falseRow << ")" << std::endl;
            return 1;
        }
        // M-11: both accessors return nullptr for a row without buttons (an
        // identity that left tracking, or a row index past the table). A
        // snapshot that cannot stage the verdict state is a snapshot nobody
        // should send to the owner -- say so and stop, do not dereference.
        auto* goodButton  = list.goodButtonForTest (goodRow);
        auto* falseButton = list.falseButtonForTest (falseRow);
        if (goodButton == nullptr || falseButton == nullptr)
        {
            std::cerr << "no verdict buttons for rows " << goodRow << "/" << falseRow
                      << " -- console-live.png would not show the VERDICT column"
                      << std::endl;
            return 1;
        }
        goodButton->onClick();     // 247 Hz  -> GOOD
        falseButton->onClick();    // 1.9 kHz -> FALSE, clears the notch
    }

    // RING RISK, STAGED -- the one thing in this file that is not the real
    // path, and it is marked as such on stdout so no reviewer mistakes it for
    // a measurement.
    //
    // The chip is now wired (task R3): it reads riskForScore() off the
    // monitored slot's snapshot every timer tick. But this tool's programme
    // material is a musical composite fed with detection DISARMED, so the
    // detector scores nothing and the honest reading here is N/A -- which is
    // exactly what console-idle.png already shows. Lighting it for real would
    // mean arming detection and feeding a howl with real gaps between blocks
    // (CandidateScorer's rise axis needs ~200 ms of scorer history -- see
    // tests/test_gui_wiring.cpp), and the auto-placed notch that follows would
    // wreck the three staged ages this shot exists to show.
    //
    // So the DISPLAYED field is set directly, through the accessor R2 added
    // for exactly this kind of "put the component in a known on-screen state"
    // job. What the picture proves is what the chip LOOKS like when it is lit
    // -- legibility, colour, whether CRITICAL fits its box. That the chip
    // reaches Critical from a real detector is proven by a test, not here
    // (MainComponent.RingRiskGoesCriticalWhenTheMonitoredSlotsDetectorConfirms).
    app.getSpectrumViewForTest().ringRiskForTest()
        = gui::SpectrumView::RingRisk::Critical;
    std::cout << "console-live: RING RISK chip STAGED to Critical "
                 "(not measured -- see the comment in tools/snapshot.cpp)"
              << std::endl;

    if (! shoot (app, outDir.getChildFile ("console-live.png")))
        return 1;

    // LANE L3a: the AI drive's two new pictures. Staged through the seams
    // (setNotchAuthoredForTest on the controller, setAiProposalsForTest on the
    // supervisor); no model is asked, no sidecar launched, no settings file
    // written (a headless MainComponent has none). Both shots are taken on
    // console-live's frame and every staged thing is removed afterwards, so the
    // shots that follow are exactly what they were.
    {
        const auto localNidAt = [&] (int lane, int index) -> std::uint32_t
        {
            auto snap = std::make_unique<NotchController::SnapshotBuffer>();
            controller->copySnapshot (*snap);
            for (std::uint32_t i = 0; i < snap->notchCount; ++i)
                if (snap->notches[i].channel == lane && snap->notches[i].index == index)
                    return snap->notches[i].nid;
            return 0;
        };
        const auto settle = [&]
        {
            pump (tapL, tapR, *controller, 2, hop);
            app.getSpectrumViewForTest().refreshFromSnapshot();
            app.getNotchListPanelForTest().refreshFromSnapshot();
            app.resized();
        };

        // --- console-ai-marks: the authorship column, flag letters and pips.
        // Placed by the detector (D), a human (H, the three above), the network
        // (N) and the LLM (A). A notch the LLM CHANGED later (D>A) cannot be
        // staged here: no seam sets lastChangedBy on a live notch.
        controller->setNotchAuthoredForTest (0, 3, 2800.0, 30.0, -12.0, Author::Llm);
        controller->setNotchAuthoredForTest (1, 4, 5200.0, 30.0,  -9.0, Author::Network);
        // D>A: placed by the detector, last changed by the LLM.
        controller->setNotchAuthoredForTest (0, 5,  780.0, 30.0, -15.0, Author::Detector, Author::Llm);
        settle();
        std::cout << "console-ai-marks: notches STAGED as Llm (A) / Network (N) / Detector>Llm (D>A); "
                     "the three above are human" << std::endl;
        if (! shoot (app, outDir.getChildFile ("console-ai-marks.png")))
            return 1;

        controller->clearNotch (0, 3);
        controller->clearNotch (1, 4);
        controller->clearNotch (0, 5);
        settle();

        // --- console-ai-suggest: mode GOI Y, proposals (deepen, hold) with their
        // ghosts on the chart and their rows in the panel. NO release: the RING
        // RISK chip above is staged to Critical, and the validator refuses a
        // release beside a slot that is not at its lowest ring risk.
        app.setAiMode (AiMode::Suggest);
        // Lane L3b: ÁP DỤNG is live only in AUTO (BYPASS / SOUNDCHECK refuse it, and the row would say so).
        // Restored below, so the shots that follow are what they were.
        const auto engineModeBefore = app.getAudioEngine().getMode();
        app.requestMode (AudioEngine::Mode::Auto);

        // The proposals are about DETECTOR-origin notches (the manual ones above
        // are not the model's to touch) and are ones the validator would accept:
        // the deepen goes to the controller's own next rung under the live
        // ceiling, the hold addresses a live detector notch. Every staged proposal
        // is run through validateProposal against the live notches AND the slot's
        // ring risk as the chip shows it (Critical), so this picture cannot show
        // something the app itself would refuse.
        controller->setNotchAuthoredForTest (0, 6, 3150.0, 30.0,  -9.0, Author::Detector);
        controller->setNotchAuthoredForTest (0, 7,  780.0, 30.0, -12.0, Author::Detector);
        controller->setNotchAuthoredForTest (1, 8, 5200.0, 30.0, -12.0, Author::Detector);
        settle();

        const auto makeProposal = [&] (std::uint32_t id, int lane, int index, double hz,
                                       AiProposal::Tool tool, AiProposal::Reason reason,
                                       float targetDb, int holdSeconds)
        {
            ShownProposal sp;
            sp.id = id;
            sp.generation = 1;
            sp.epoch = app.aiSupervisor().epoch();   // accepted in the CURRENT world: ÁP DỤNG is live, as after a real call
            sp.slot = 0; sp.lane = lane; sp.index = index;
            sp.hz = (float) hz;
            sp.proposal.tool = tool;
            sp.proposal.nid = AiSupervisor::globalNid (0, localNidAt (lane, index));
            sp.proposal.expectHz = (float) hz;
            sp.proposal.targetDb = targetDb;
            sp.proposal.holdSeconds = holdSeconds;
            sp.proposal.reason = reason;
            return sp;
        };
        const auto ceilingDb = controller->getNotchDepthDb();
        const auto liveNotches = [&]
        {
            auto snap = std::make_unique<NotchController::SnapshotBuffer>();
            controller->copySnapshot (*snap);
            std::vector<AiLiveNotch> live;
            for (std::uint32_t i = 0; i < snap->notchCount; ++i)
            {
                const auto& n = snap->notches[i];
                AiLiveNotch l;
                l.nid = AiSupervisor::globalNid (0, n.nid);
                l.lane = n.channel; l.index = n.index; l.hz = n.frequency; l.depthDb = n.depthDB;
                l.ceilingDb = n.origin == NotchController::Origin::Detector ? (float) ceilingDb : n.deepestDb;
                l.origin = n.origin;
                l.binHz = (float) (snap->sampleRate / 2048.0);
                l.ringRisk = AiRingRisk::Critical;   // what the staged chip on console-live shows
                live.push_back (l);
            }
            return live;
        }();
        // Staged proposals are accepted only if the app's own validator accepts them.
        const auto stage = [&] (std::vector<ShownProposal>& into, const ShownProposal& sp) -> bool
        {
            if (const auto refusal = validateProposal (sp.proposal, liveNotches))
            {
                std::cerr << "snapshot: staged AI proposal REFUSED by validateProposal: "
                          << aiToolName (sp.proposal.tool) << " -> " << aiRefusalName (*refusal) << std::endl;
                return false;
            }
            into.push_back (sp);
            return true;
        };
        std::vector<ShownProposal> proposals;
        const auto nextRung = (float) NotchController::nextDeeperRungDb (-9.0, ceilingDb);
        if (! stage (proposals, makeProposal (1, 0, 6, 3150.0, AiProposal::Tool::Deepen,
                                              AiProposal::Reason::RecurringAtFrequency, nextRung, 0))
            || ! stage (proposals, makeProposal (3, 1, 8, 5200.0, AiProposal::Tool::Hold,
                                                 AiProposal::Reason::ShowInProgress, 0.0f, 120)))
            return 1;

        // The release that used to sit here is refused beside a Critical slot:
        // prove it, so a regression of the guard fails this tool, not a reviewer's eye.
        {
            std::vector<ShownProposal> none;
            if (stage (none, makeProposal (2, 0, 7, 780.0, AiProposal::Tool::Release,
                                           AiProposal::Reason::JudgedFalse, 0.0f, 0)))
            {
                std::cerr << "snapshot: a release was ACCEPTED beside a Critical ring-risk slot" << std::endl;
                return 1;
            }
        }
        app.aiSupervisor().setAiProposalsForTest (std::move (proposals));
        app.resized();
        std::cout << "console-ai-suggest: mode GOI Y, two proposals (deepen, hold) STAGED; the release candidate "
                     "was refused by the validator (slot ring risk Critical). No model was asked." << std::endl;
        if (! shoot (app, outDir.getChildFile ("console-ai-suggest.png")))
            return 1;

        // Back to console-live's frame for everything below.
        app.aiSupervisor().setAiProposalsForTest ({});
        app.setAiMode (AiMode::Shadow);
        app.requestMode (engineModeBefore);
        controller->clearNotch (0, 6);
        controller->clearNotch (0, 7);
        controller->clearNotch (1, 8);
        settle();
    }

    // LANE L2a: the copilot panel, STAGED through its public state API (the
    // real sidecar is never launched from this tool). console-live.png above
    // shows it idle; these two show the outcomes. The text is what
    // `python tools/copilot/copilot.py tests/fixtures/session-sample.jsonl --json`
    // prints for the sample session, plus one deliberately long advice so the
    // wrapping and the row measuring are on the picture.
    {
        auto& copilot = app.getCopilotPanelForTest();
        const auto u = [] (const char* bytes) { return juce::String::fromUTF8 (bytes); };

        std::vector<CopilotFinding> shown;
        shown.push_back ({ "ceiling", "alert",
            u ("1008 Hz ch\xe1\xba\xa1m tr\xe1\xba\xa7n -18 dB (slot 01 l\xc3\xa0n R)"),
            u ("Notch \xc4\x91\xc3\xa3 s\xc3\xa2u t\xe1\xbb\x9bi m\xe1\xbb\xa9" "c t\xe1\xbb\x91i \xc4\x91" "a cho ph\xc3\xa9p: \xc4\x91\xe1\xbb\x99 l\xe1\xbb\xa3i v\xc3\xb2ng \xe1\xbb\x9f t\xe1\xba\xa7n s\xe1\xbb\x91 n\xc3\xa0y cao. H\xe1\xba\xa1 gain monitor ho\xe1\xba\xb7" "c k\xc3\xaanh \xc4\x91\xc3\xb3 v\xc3\xa0i dB; \xc4\x91\xe1\xbb\xabng t\xc4\x83ng tr\xe1\xba\xa7n.") });
        shown.push_back ({ "false_rate", "warn",
            u ("1/3 notch b\xe1\xbb\x8b \xc4\x91\xc3\xa1nh d\xe1\xba\xa5u oan"),
            u ("Ch\xe1\xbb\x91ng h\xc3\xba \xc4\x91" "ang c\xe1\xba\xaft nh\xe1\xba\xa7m nh\xe1\xba\xa1" "c kh\xc3\xa1 nhi\xe1\xbb\x81u: th\xe1\xbb\xad preset Safe ho\xe1\xba\xb7" "c Music, v\xc3\xa0 g\xe1\xbb\xadi log n\xc3\xa0y cho nh\xc3\xb3m ph\xc3\xa1t tri\xe1\xbb\x83n.") });
        shown.push_back ({ "recurrence", "info",
            u ("1008 Hz h\xc3\xba l\xe1\xba\xa1i 2 l\xe1\xba\xa7n"),
            u ("C\xc3\xb9ng m\xe1\xbb\x99t t\xe1\xba\xa7n s\xe1\xbb\x91 b\xe1\xbb\x8b \xc4\x91\xe1\xba\xb7t notch nhi\xe1\xbb\x81u l\xe1\xba\xa7n ngh\xc4\xa9" "a l\xc3\xa0 nguy\xc3\xaan nh\xc3\xa2n v\xe1\xba\xabn c\xc3\xb2n: ki\xe1\xbb\x83m tra h\xc6\xb0\xe1\xbb\x9bng mic so v\xe1\xbb\x9bi loa monitor, ho\xe1\xba\xb7" "c gi\xe1\xba\xa3m d\xe1\xba\xa3i n\xc3\xa0y tr\xc3\xaan EQ monitor. N\xe1\xba\xbfu ph\xc3\xb2ng lu\xc3\xb4n h\xc3\xba \xe1\xbb\x9f \xc4\x91\xc3\xa2y, l\xc6\xb0u n\xc3\xb3 v\xc3\xa0o preset.") });

        copilot.setFindings (std::move (shown));
        app.resized();
        std::cout << "console-copilot-findings: panel STAGED with the sample-session findings "
                     "(the sidecar is not launched from this tool)" << std::endl;
        if (! shoot (app, outDir.getChildFile ("console-copilot-findings.png")))
            return 1;

        copilot.setFindings ({});
        std::cout << "console-copilot-clean: panel STAGED to the clean state" << std::endl;
        if (! shoot (app, outDir.getChildFile ("console-copilot-clean.png")))
            return 1;

        copilot.setState (gui::CopilotPanel::State::running);
        std::cout << "console-copilot-running: panel STAGED to running (ellipsis glyph check)" << std::endl;
        if (! shoot (app, outDir.getChildFile ("console-copilot-running.png")))
            return 1;

        // LANE L2b: the "ask the AI" outcomes and the setup overlay, all STAGED.
        // No sidecar is started, no key store or settings file is touched (the
        // key store is pointed at a directory that does not exist, and the
        // overlay is shown through a seam that skips reading it). The answer
        // below is made up for the picture; it is not a model's output.
        CopilotAnswer shownAnswer;
        shownAnswer.kind = CopilotAnswer::Kind::answer;
        shownAnswer.text = u ("Trong bu\xe1\xbb\x95i n\xc3\xa0y app \xc4\x91\xc3\xa3 \xc4\x91\xe1\xba\xb7t 5 notch, hai trong s\xe1\xbb\x91 \xc4\x91\xc3\xb3 c\xc3\xb9ng n\xe1\xba\xb1m \xe1\xbb\x9f 1008 Hz tr\xc3\xaan k\xc3\xaanh 01 l\xc3\xa0n R. C\xc3\xb9ng m\xe1\xbb\x99t t\xe1\xba\xa7n s\xe1\xbb\x91 b\xe1\xbb\x8b \xc4\x91\xe1\xba\xb7t notch nhi\xe1\xbb\x81u l\xe1\xba\xa7n ngh\xc4\xa9" "a l\xc3\xa0 nguy\xc3\xaan nh\xc3\xa2n v\xe1\xba\xabn c\xc3\xb2n, ch\xc6\xb0" "a ph\xe1\xba\xa3i do ch\xe1\xbb\x89nh sai. Notch \xc4\x91\xe1\xba\xa7u ti\xc3\xaan \xc4\x91\xc3\xa3 s\xc3\xa2u t\xe1\xbb\x9bi m\xe1\xbb\xa9" "c t\xe1\xbb\x91i \xc4\x91" "a cho ph\xc3\xa9p (-18 dB) n\xc3\xaan app kh\xc3\xb4ng th\xe1\xbb\x83 \xc4\x91\xc3\xa0o s\xc3\xa2u th\xc3\xaam. H\xc3\xa3y ki\xe1\xbb\x83m tra h\xc6\xb0\xe1\xbb\x9bng mic so v\xe1\xbb\x9bi loa monitor, ho\xe1\xba\xb7" "c xoay loa v\xc3\xa0i \xc4\x91\xe1\xbb\x99 r\xe1\xbb\x93i nghe l\xe1\xba\xa1i \xe1\xbb\x9f \xc3\xa2m l\xc6\xb0\xe1\xbb\xa3ng th\xe1\xba\xa5p. M\xe1\xbb\x99t notch b\xe1\xbb\x8b ch\xe1\xba\xa5m FALSE \xe1\xbb\x9f 3150 Hz c\xc3\xb3 th\xe1\xbb\x83 l\xc3\xa0 ti\xe1\xba\xbfng nh\xe1\xba\xa1" "c th\xe1\xba\xadt, n\xc3\xaan ch\xc6\xb0" "a c\xe1\xba\xa7n x\xe1\xbb\xad l\xc3\xbd.");
        shownAnswer.provider = "anthropic";
        shownAnswer.model = "claude-opus-5-5";
        shownAnswer.inputTokens = 2140;
        shownAnswer.outputTokens = 318;
        copilot.setAnswer (shownAnswer);
        app.resized();
        std::cout << "console-copilot-answer: panel STAGED with a made-up answer (no model was asked)" << std::endl;
        if (! shoot (app, outDir.getChildFile ("console-copilot-answer.png")))
            return 1;

        copilot.setState (gui::CopilotPanel::State::blocked);
        std::cout << "console-copilot-blocked: panel STAGED to the blocked state" << std::endl;
        if (! shoot (app, outDir.getChildFile ("console-copilot-blocked.png")))
            return 1;

        app.setCopilotCredentialDirectoryForTest (
            juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("handsfree-snapshot-no-credentials"));
        gui::CopilotSetupValues staged;
        staged.provider = "anthropic";
        staged.model = "claude-opus-5-5";
        staged.consent = true;
        auto& setup = app.getCopilotSetupPanelForTest();
        setup.setValues (staged);
        setup.setKeyStatus (true);   // staged: the key field itself stays EMPTY
        app.showCopilotSetupForTest();
        std::cout << "console-copilot-setup: overlay STAGED (key saved, consent ticked, key field empty)" << std::endl;
        if (! shoot (app, outDir.getChildFile ("console-copilot-setup.png")))
            return 1;
        app.getCopilotSetupPanelForTest().onClose();

        copilot.setState (gui::CopilotPanel::State::idle);
    }

    //--------------------------------------------------------------------
    // LANE M (Task 9): the two soundcheck states.
    //
    // Both are STAGED, and said so on stdout. Task 9 builds the components and
    // the overlay API; nothing in it connects them to a live
    // SoundcheckController (that is Task 10), and a real run would need a
    // device, an output channel and 72 s of sweep into a PA. What these two
    // pictures prove is what the console LOOKS like in each state --
    // legibility, whether the Vietnamese renders, whether AP DUNG fits its
    // button, whether the markers bury the trace. That the panel is DRIVEN
    // correctly is proven by tests, not here.
    //
    // The numbers are a plausible OutputResult rather than round figures: a
    // margin curve built from a constant would be a straight line and would
    // say nothing about how the overlay reads against a real trace.
    {
        auto& panel = app.getSoundcheckPanelForTest();

        // RUNNING. Channel 2 of 4, 47.2 s left -- lane M's OWN countdown
        // (getRemainingMsInRun), never the passive 15 s window, which is
        // frozen while the taps are suspended.
        panel.setProgress (1, 4, 47200.0);
        panel.setMode (gui::SoundcheckPanel::Mode::Running);

        // F10: while a run is in flight every control that could change the
        // chain underneath it is out of reach, and so is DO itself.
        app.getModeRailForTest().setModeControlsEnabled (false);
        app.getModeRailForTest().setMeasureEnabled (false);
        app.resized();

        std::cout << "console-soundcheck-running: panel STAGED to Running "
                     "(no device, no sweep -- see the comment in tools/snapshot.cpp)"
                  << std::endl;

        if (! shoot (app, outDir.getChildFile ("console-soundcheck-running.png")))
            return 1;

        //----------------------------------------------------------------
        // RESULTS. A synthetic OutputResult pushed into the overlay and the
        // strip: two outputs' worth of findings, a handful of marked bins, one
        // saturated candidate and one channel that could not be measured.
        SoundcheckController::OutputResult result;
        result.slot = 0; result.lane = 0; result.outChannel = 0; result.inChannel = 0;
        result.measured = true;

        // A margin that dips towards zero around the partials the live shot's
        // programme material actually carries, so the curve peaks where the
        // trace does and a reviewer can see whether the two are separable.
        //
        // SNAPPED TO BIN CENTRES. Round 1 put the dips at the partials' exact
        // frequencies with a sigma of ~0.028 octaves -- about 5 Hz wide at
        // 247 Hz, against a 23.4 Hz bin. The dip fell BETWEEN two bins and was
        // never sampled, so the 247 Hz tick sat on the axis with no peak above
        // it and the picture showed a marker pointing at nothing.
        const auto snapToBin = [] (double hz)
        {
            const double bin = std::lround (hz * (double) Detector::kFftSize / kSampleRate);
            return bin * kSampleRate / (double) Detector::kFftSize;
        };

        const double hotHz[] = { snapToBin (247.0),  snapToBin (660.0),
                                 snapToBin (1240.0), snapToBin (1920.0),
                                 snapToBin (3400.0) };

        for (int k = 0; k < (int) result.marginDb.size(); ++k)
        {
            const double hz = (double) k * kSampleRate / (double) Detector::kFftSize;

            // Baseline headroom, falling with frequency the way a real room's
            // does, plus a notch of margin at each hot spot.
            double margin = 19.0 - 4.0 * std::log10 (juce::jmax (20.0, hz) / 100.0);
            for (const double f : hotHz)
            {
                const double octaves = std::log2 (juce::jmax (1.0, hz) / f);
                // sigma ~0.1 octaves, not ~0.028: a peak has to be wider than
                // the bin spacing to be VISIBLE as a peak once it is sampled
                // at 23.4 Hz, and at 247 Hz the round-1 figure was five times
                // narrower than one bin.
                margin -= 17.0 * std::exp (-(octaves * octaves) / 0.02);
            }

            result.marginDb[(std::size_t) k] = (float) margin;

            // LoopGainEstimator only trusts the swept band; everything else is
            // drawn as a gap rather than as a line nobody should believe.
            result.trusted[(std::size_t) k] =
                hz >= SoundcheckController::kSweepLowHz
                && hz <= SoundcheckController::kTrustedHighHz;
        }

        // The marked bins: the peak of each dip, which is what
        // SoundcheckCandidates would have picked.
        int marked = 0;
        for (const double f : hotHz)
        {
            const int bin = (int) std::lround (f * (double) Detector::kFftSize / kSampleRate);
            if (bin > 0 && bin < (int) result.marked.size())
            {
                result.marked[(std::size_t) bin] = true;
                ++marked;
            }
        }
        result.markedCount    = marked;
        result.candidateCount = marked;
        result.saturatedBins  = 1;      // one still over after the deepest rung

        app.getSpectrumViewForTest().setSoundcheckOverlay (
            result.marginDb.data(), result.marked.data(), result.trusted.data(),
            (int) result.marginDb.size(), kSampleRate);

        panel.setResultsSummary (/*hotSpots*/ result.candidateCount,
                                 /*saturated*/ result.saturatedBins,
                                 /*unmeasured*/ 1,
                                 /*routingInvalid*/ 1);
        panel.setMode (gui::SoundcheckPanel::Mode::Results);

        // The mode switches come back the moment the run ends; DO does NOT,
        // because a second measurement on top of an unanswered proposal set
        // would throw the proposals away.
        app.getModeRailForTest().setModeControlsEnabled (true);
        app.resized();

        std::cout << "console-soundcheck-results: " << marked
                  << " marked bins STAGED into the overlay, strip showing "
                     "hot spots + saturated + unmeasured + misrouted"
                  << std::endl;

        if (! shoot (app, outDir.getChildFile ("console-soundcheck-results.png")))
            return 1;

        // Back to a resting console, so the shot that follows is console-live's
        // frame and not this one with a strip across it.
        panel.setMode (gui::SoundcheckPanel::Mode::Hidden);
        app.getSpectrumViewForTest().clearSoundcheckOverlay();
        app.getModeRailForTest().setMeasureEnabled (true);
        app.resized();
    }

    //--------------------------------------------------------------------
    // LANE U: Dumb mode. dumb-setup is REAL -- no device is open, so the
    // console honestly reads "Cần cài đặt". The rest are STAGED through
    // DumbView::setInputs, said so on stdout: what they prove is legibility
    // (does a Vietnamese headline fit, does ÁP DỤNG fit its switch), not that
    // the inputs are computed correctly -- the status table has its own tests.
    {
        app.setUiMode (UiMode::Dumb);
        app.resized();
        if (! shoot (app, outDir.getChildFile ("dumb-setup.png")))
            return 1;

        auto& dumb = app.getDumbViewForTest();
        gui::DumbInputs in;
        in.configured = true; in.autoMode = true; in.measureAllowed = true;

        const auto stage = [&] (const char* name, const gui::DumbInputs& inputs,
                                const juce::String& message = {})
        {
            dumb.setInputs (inputs, message);
            std::cout << name << ": Dumb inputs STAGED (see tools/snapshot.cpp)" << std::endl;
            return shoot (app, outDir.getChildFile (name));
        };

        in.risk = gui::DumbInputs::Risk::Low;
        if (! stage ("dumb-safe.png", in)) return 1;

        in.notchCount = 3;
        if (! stage ("dumb-blocking.png", in)) return 1;

        in.risk = gui::DumbInputs::Risk::Critical;
        if (! stage ("dumb-howling.png", in)) return 1;

        auto measuring = in;
        measuring.phase = gui::DumbInputs::Phase::Measuring;
        measuring.measureAllowed = false;
        if (! stage ("dumb-measuring.png", measuring)) return 1;

        auto results = in;
        results.risk = gui::DumbInputs::Risk::Low;
        results.phase = gui::DumbInputs::Phase::Results;
        results.resultCount = 4;
        if (! stage ("dumb-results.png", results)) return 1;

        auto off = in;
        off.autoMode = false; off.bypassed = true; off.notchCount = 0;
        if (! stage ("dumb-off.png", off,
                     juce::String::fromUTF8 ("Sound card t\xe1\xbb\xab ch\xe1\xbb\x91i buffer \xc4\x91\xc3\xa3 l\xc6\xb0u (64).")))
            return 1;

        // The wizard's three steps. STAGED: no device is open, so the channel
        // counts (2 x 2, a typical USB interface) and the meter levels are
        // put in by hand; the driver list is whatever this machine registers.
        auto& wizard = app.getSetupWizardForTest();
        wizard.channelCountsProvider = [] { return std::pair<int, int> { 2, 2 }; };
        wizard.inputPeakProvider     = [] (int ch) { return ch == 0 ? 0.3f : 0.02f; };
        app.openSetupWizard();
        std::cout << "wizard-step*: channel counts and meter levels STAGED" << std::endl;
        if (! shoot (app, outDir.getChildFile ("wizard-step1.png")))
            return 1;

        wizard.getNextButtonForTest().onClick();
        wizard.getChoiceButtonForTest (0).onClick();   // mic on channel 1
        for (int i = 0; i < 6; ++i)
            wizard.tickForTest();                      // let the meter rise
        if (! shoot (app, outDir.getChildFile ("wizard-step2.png")))
            return 1;

        wizard.getNextButtonForTest().onClick();
        wizard.getChoiceButtonForTest (1).onClick();   // out on channel 2
        if (! shoot (app, outDir.getChildFile ("wizard-step3.png")))
            return 1;

        wizard.close();
        app.setUiMode (UiMode::Geek);
        app.resized();
    }

    //--------------------------------------------------------------------
    // The off-list-ceiling shot (final review, I-4).
    //
    // fba2626 changed what the tuning strip DISPLAYS when the values handed
    // to it do not sit on a combo's fixed rungs: before it, an off-list value
    // left the combo BLANK (idForValue returned 0), and the operator's next
    // touch on any of the five combos pushed Q 10 / -6 dB onto every Global
    // slot -- a ceiling nobody asked for, on a live rig. After it, the value
    // is shown as text and currentParams() reports it back unchanged.
    //
    // That is a change to what the console LOOKS like and nothing pictured
    // it. presets/Music.json ships exactly such a pair -- Q 25, depth -10 dB,
    // neither on a rung -- so this shot puts the console in the state loading
    // that preset produces. Everything else is console-live's frame: same
    // three staged ages, same verdicts, same chip.
    //
    // The defaults go straight to the controllers rather than through
    // loadPreset(): that path opens a file chooser and drives the device
    // restart cycle, and the ceiling is the only part of the preset this shot
    // is about. Both panels then re-read through their providers -- TuningPanel
    // via paramsProvider (which reads controller 0), SlotPanel via
    // slotTuningProvider (per row) -- so the strip and the routing table's
    // mini combos are showing the SAME reality the real load would leave.
    for (int i = 0; i < kMaxSlots; ++i)
        if (auto* c = app.getNotchControllerForTest (i))
            c->setNotchDefaults (25.0, -10.0);   // presets/Music.json

    app.getTuningPanel().refresh();
    slots.refresh();
    app.resized();

    std::cout << "console-preset-music: notch defaults set to Q 25 / -10 dB "
                 "(presets/Music.json) -- the off-list ceiling render"
              << std::endl;

    if (! shoot (app, outDir.getChildFile ("console-preset-music.png")))
        return 1;

    //--------------------------------------------------------------------
    // LANE L3b: APPLY and the undo ledger. LAST on purpose: the ledger has no "clear", so
    // everything that follows it would carry its tab.
    //
    // What is REAL here: the two entries of the ledger. Two detector-placed notches are
    // deepened through AiSupervisor::applyShownProposal (the production door, the same call the
    // ÁP DỤNG button makes) and one of them is taken back through undoAiEntry, so the ledger
    // rows, the "D>A" / "D>H" cells in the BY column, the A pip on the chart and the restored
    // depth all come out of the production path. What is STAGED: the proposals on the list
    // (setAiProposalsForTest, no model is asked) -- but the enabled one must be accepted by
    // the production validator (applyVerdicts), and the greyed one is the stale proposal a
    // BYPASS round trip leaves behind (same validator, an older epoch).
    {
        for (int i = 0; i < kMaxSlots; ++i)
            if (auto* c = app.getNotchControllerForTest (i))
                c->setNotchDefaults (30.0, -24.0);   // back from the Music preset's -10: the ladder needs headroom
        app.requestMode (AudioEngine::Mode::Auto);   // the verdict reads the engine mode; AUTO is the supervised one
        app.setAiMode (AiMode::Suggest);

        controller->setNotchAuthoredForTest (0, 6, 3150.0, 30.0,  -9.0, Author::Detector);
        controller->setNotchAuthoredForTest (0, 7,  780.0, 30.0, -12.0, Author::Detector);
        controller->setNotchAuthoredForTest (1, 8, 5200.0, 30.0, -12.0, Author::Detector);
        controller->setNotchAuthoredForTest (0, 9, 1500.0, 30.0,  -9.0, Author::Detector);

        const auto settle = [&]
        {
            pump (tapL, tapR, *controller, 2, hop);
            app.getSpectrumViewForTest().refreshFromSnapshot();
            app.getNotchListPanelForTest().refreshFromSnapshot();
            app.resized();
        };
        settle();

        const auto localNidAt = [&] (int lane, int index) -> std::uint32_t
        {
            auto snap = std::make_unique<NotchController::SnapshotBuffer>();
            controller->copySnapshot (*snap);
            for (std::uint32_t i = 0; i < snap->notchCount; ++i)
                if (snap->notches[i].channel == lane && snap->notches[i].index == index)
                    return snap->notches[i].nid;
            return 0;
        };
        // The depth a notch stands at NOW (the live detector may already have moved a notch on the programme).
        const auto depthAt = [&] (int lane, int index) -> double
        {
            auto snap = std::make_unique<NotchController::SnapshotBuffer>();
            controller->copySnapshot (*snap);
            for (std::uint32_t i = 0; i < snap->notchCount; ++i)
                if (snap->notches[i].channel == lane && snap->notches[i].index == index)
                    return snap->notches[i].depthDB;
            return 0.0;
        };
        const auto ceilingDb = controller->getNotchDepthDb();
        const auto makeProposal = [&] (std::uint32_t id, int lane, int index, double hz, double /*staged depth*/,
                                       AiProposal::Tool tool, AiProposal::Reason reason, int holdSeconds)
        {
            ShownProposal sp;
            sp.id = id;
            sp.generation = 1;
            sp.epoch = app.aiSupervisor().epoch();
            sp.slot = 0; sp.lane = lane; sp.index = index;
            sp.hz = (float) hz;
            sp.proposal.tool = tool;
            sp.proposal.nid = AiSupervisor::globalNid (0, localNidAt (lane, index));
            sp.proposal.expectHz = (float) hz;
            sp.proposal.targetDb = tool == AiProposal::Tool::Deepen
                                       ? (float) NotchController::nextDeeperRungDb (depthAt (lane, index), ceilingDb) : 0.0f;
            sp.proposal.holdSeconds = holdSeconds;
            sp.proposal.reason = reason;
            return sp;
        };
        using Tool = AiProposal::Tool;
        using Reason = AiProposal::Reason;

        // 1. two REAL applies through the production door, then one REAL undo.
        app.aiSupervisor().setAiProposalsForTest ({ makeProposal (1, 0, 6, 3150.0,  -9.0, Tool::Deepen, Reason::RecurringAtFrequency, 0),
                                                    makeProposal (2, 0, 7,  780.0, -12.0, Tool::Deepen, Reason::StillRingingAtDepth, 0) });
        const auto first = app.aiSupervisor().applyShownProposal (1);
        settle();
        const auto second = app.aiSupervisor().applyShownProposal (2);
        settle();
        if (! first.applied || ! second.applied)
        {
            std::cerr << "snapshot: the staged APPLY was refused (refusal "
                      << (first.refusal ? aiRefusalName (*first.refusal) : "-") << " / "
                      << (second.refusal ? aiRefusalName (*second.refusal) : "-") << ")" << std::endl;
            return 1;
        }
        if (! app.aiSupervisor().undoAiEntry (second.entryId).undone)
        {
            std::cerr << "snapshot: the staged UNDO was refused" << std::endl;
            return 1;
        }
        settle();

        // 2. the list: one proposal the validator accepts NOW, and the stale one it refuses.
        auto fresh = makeProposal (3, 1, 8, 5200.0, -12.0, Tool::Deepen, Reason::RecurringAtFrequency, 0);
        auto stale = makeProposal (4, 0, 9, 1500.0,  -9.0, Tool::Hold, Reason::ShowInProgress, 120);
        app.aiSupervisor().setAiProposalsForTest ({ fresh, stale });
        app.aiSupervisor().captureStateForTest();   // no timer runs here: capture the state a tick would have
        auto verdicts = app.aiSupervisor().applyVerdicts();
        if (verdicts.size() != 2 || verdicts[0].refusal || verdicts[1].refusal)
        {
            std::cerr << "snapshot: the staged proposals are not both acceptable to the production validator:";
            for (const auto& v : verdicts)
                std::cerr << " [" << v.id << " " << (v.refusal ? aiRefusalName (*v.refusal) : "ok") << "]";
            std::cerr << std::endl;
            return 1;
        }
        stale.epoch = fresh.epoch - 1;   // the proposal a BYPASS round trip left behind: same validator, older world
        app.aiSupervisor().setAiProposalsForTest ({ fresh, stale });
        verdicts = app.aiSupervisor().applyVerdicts();
        if (verdicts.size() != 2 || verdicts[0].refusal || ! verdicts[1].refusal
            || *verdicts[1].refusal != AiRefusal::StaleGeneration)
        {
            std::cerr << "snapshot: the stale proposal is not refused as stale" << std::endl;
            return 1;
        }
        app.resized();
        std::cout << "console-ai-apply: mode GOI Y; ledger = 2 REAL entries (one applied, one applied then undone) made through "
                     "applyShownProposal / undoAiEntry; the list is STAGED (one proposal the validator accepts, one stale). "
                     "No model was asked." << std::endl;
        if (! shoot (app, outDir.getChildFile ("console-ai-apply.png"))
            || ! shootCopilotZoom (app, outDir.getChildFile ("console-ai-apply-zoom.png")))
            return 1;

        // The ledger tab of the same frame (the panel is too short for both lists at once).
        auto& tabs = app.getCopilotPanelForTest().getListTabsForTest();
        tabs.getSegmentForTest (1).setToggleState (true, juce::dontSendNotification);
        tabs.getSegmentForTest (1).onClick();
        app.resized();
        if (! shoot (app, outDir.getChildFile ("console-ai-ledger.png"))
            || ! shootCopilotZoom (app, outDir.getChildFile ("console-ai-ledger-zoom.png")))
            return 1;

        // The minimum window: the COPILOT panel is hidden there (it has been since before lane L3b).
        app.setSize (MainComponent::kMinimumWidth, MainComponent::kMinimumHeight);
        app.resized();
        if (! shoot (app, outDir.getChildFile ("console-ai-apply-min.png")))
            return 1;
        app.setSize (width, height);
        app.resized();

        //----------------------------------------------------------------
        // LANE L3c: TU LAI. REAL: the confirm step (the panel's own inline control, clicked through its production
        // handlers), the mode switch to Act, and one AUTONOMOUS apply through the same single door; the ledger
        // therefore holds a BAN row (a human click above) and an AI row. STAGED: the credentials gate
        // (setAiUsableForTest: no key is stored here) and the one proposal, which the production validator accepts.
        {
            app.setAiUsableForTest (true);   // "key stored + consent", the preconditions of the TU LAI segment
            // A configured console: the usable flag above, plus a session log the supervisor can name, so the
            // status line says what it says on a real rig (TU LAI), not "not configured" under a lit TU LAI.
            const auto actLog = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getChildFile ("handsfree-snapshot-act-log.jsonl");
            actLog.replaceWithText ("{}\n");
            app.setAiLogFileForTest (actLog);
            const auto clickSeg = [] (juce::Button& b) { b.setToggleState (true, juce::dontSendNotification); b.onClick(); };
            auto& panel = app.getCopilotPanelForTest();
            clickSeg (panel.getModeSwitchForTest().getSegmentForTest (3));
            app.resized();
            if (! panel.isActConfirmPendingForTest())
            {
                std::cerr << "snapshot: selecting TU LAI did not open the inline confirm" << std::endl;
                return 1;
            }
            std::cout << "console-ai-act-confirm: the inline confirm step, one fixed sentence, XAC NHAN / HUY. Nothing applied yet."
                      << std::endl;
            if (! shoot (app, outDir.getChildFile ("console-ai-act-confirm.png"))
                || ! shootCopilotZoom (app, outDir.getChildFile ("console-ai-act-confirm-zoom.png")))
                return 1;

            // Phase review F4: the same confirm step with an assist-authority model loaded. REAL: the production
            // setNetworkCanAct wiring and the production sentence. STAGED: the model is the repository's assist FIXTURE
            // (the shipped one is shadow), swapped in through the same seam the tests use.
            {
                panel.getActCancelButtonForTest().onClick();
                const auto fixture = juce::File (HANDSFREE_SOURCE_DIR)
                                         .getChildFile ("tests/fixtures/classifier-assist-fixture-v1.json").loadFileAsString();
                app.loadNetworkModelForTest ([&fixture] (juce::String& error)
                {
                    auto c = std::make_unique<CandidateClassifier>();
                    return c->loadFromJson (fixture, error) ? std::move (c) : nullptr;
                });
                app.timerCallbackForTest();
                clickSeg (panel.getModeSwitchForTest().getSegmentForTest (3));
                app.resized();
                if (! panel.isActConfirmPendingForTest()
                    || ! panel.getExplainerTextForTest().contains (gui::CopilotPanel::actNetworkNoteText()))
                {
                    std::cerr << "snapshot: the assist-model confirm step does not carry the network sentence" << std::endl;
                    return 1;
                }
                std::cout << "console-ai-act-confirm-network: the confirm step with an ASSIST-authority model loaded: one more fixed "
                             "sentence says the network may also deepen the start of new notches (not in DA AP DUNG). Nothing applied."
                          << std::endl;
                if (! shoot (app, outDir.getChildFile ("console-ai-act-confirm-network.png"))
                    || ! shootCopilotZoom (app, outDir.getChildFile ("console-ai-act-confirm-network-zoom.png")))
                    return 1;
                panel.getActCancelButtonForTest().onClick();
                app.loadNetworkModelForTest ([] (juce::String& error) { return makeEmbeddedCandidateClassifier (error); });
                app.timerCallbackForTest();
                clickSeg (panel.getModeSwitchForTest().getSegmentForTest (3));
                app.resized();
                if (! panel.isActConfirmPendingForTest())
                {
                    std::cerr << "snapshot: re-opening the confirm step failed" << std::endl;
                    return 1;
                }
            }

            panel.getActConfirmButtonForTest().onClick();
            if (app.aiMode() != AiMode::Act)
            {
                std::cerr << "snapshot: confirming did not switch to TU LAI" << std::endl;
                return 1;
            }
            settle();

            auto autoP = makeProposal (5, 1, 8, 5200.0, -12.0, Tool::Deepen, Reason::RecurringAtFrequency, 0);
            autoP.generation = 2;
            app.aiSupervisor().setAiProposalsForTest ({ autoP });
            app.aiSupervisor().captureStateForTest();
            const auto out = app.aiSupervisor().applyAutonomousForTest (5);
            settle();
            if (! out.applied)
            {
                std::cerr << "snapshot: the staged AUTONOMOUS apply was refused ("
                          << (out.refusal ? aiRefusalName (*out.refusal) : "-") << ")" << std::endl;
                return 1;
            }
            juce::Thread::sleep (520);   // the supervisor's own tick runs at most every 500 ms
            app.tickAiForTest();         // so the status line reflects a configured, idle TU LAI
            app.resized();
            std::cout << "console-ai-act: mode TU LAI active; ledger = a BAN row (human click) and an AI row (autonomous apply, "
                         "REAL, through the single door); the D>A mark on the deepened detector notch." << std::endl;
            if (! shoot (app, outDir.getChildFile ("console-ai-act.png"))
                || ! shootCopilotZoom (app, outDir.getChildFile ("console-ai-act-zoom.png")))
                return 1;
        }
    }

    return 0;
}
