// Lane L3c (docs/superpowers/specs/2026-11-09-ai-drive-design.md 2, 5.2-5.4, 8; decision D19):
// the LLM applies its own VALIDATED proposals (mode TU LAI / AiMode::Act).
//
// Two layers. The first runs the real AiSupervisor against a real NotchController with a fake
// launcher and ONE fake clock (the supervisor's clock is the controller's clock plus a constant, so
// "the tap is live and the clock advances" is one timeline). The second runs MainComponent with a
// scripted launcher for the gates that live in the app (key + consent, the inline confirmation, the
// shipped network model). Headless, no real sleeps, never a window.

#include <gtest/gtest.h>

#include "app/AiAction.h"
#include "app/AiApplyLedger.h"
#include "app/AiSupervisor.h"
#include "app/AppSettings.h"
#include <az/host/HostSettings.h>
#include "app/EmbeddedClassifier.h"
#include "gui/CopilotPanel.h"
#include "gui/DumbStatus.h"
#include "app/MainComponent.h"
#include "app/NotchController.h"
#include "app/SidecarRunner.h"
#include "dsp/ClockSource.h"
#include "dsp/LockFreeRingBuffer.h"
#include "dsp/NotchCommand.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <regex>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{
using Tool   = AiProposal::Tool;
using Ev     = NotchController::NotchEvent;

constexpr double kTestPi  = 3.14159265358979323846;
constexpr double kTestSr  = 48000.0;
constexpr double kBlockMs = Detector::kHopSize / kTestSr * 1000.0;
constexpr std::int64_t kSec = 1000;

class FakeClock : public ClockSource
{
public:
    double nowMs() const override { return ms_; }
    void advance (double m) { ms_ += m; }
private:
    double ms_ = 1000.0;
};

class FakeLauncher : public AiLauncher
{
public:
    std::vector<CopilotRequest> requests;
    std::function<void (CopilotRunResult)> pending;
    bool busy = false;
    int cancels = 0;

    bool start (CopilotRequest r, std::function<void (CopilotRunResult)> onDone) override
    {
        requests.push_back (std::move (r));
        pending = std::move (onDone);
        busy = true;
        return true;
    }
    void cancel() override { ++cancels; busy = false; }   // pending is kept: a test may deliver LATE
    [[nodiscard]] bool isBusy() const override { return busy; }
    void deliver (CopilotRunResult r)
    {
        busy = false;
        auto cb = pending;
        ASSERT_TRUE (cb != nullptr);
        cb (std::move (r));
    }
};

CopilotRunResult okResult (const juce::String& stdoutText)
{
    CopilotRunResult r;
    r.status = CopilotRunResult::Status::ok;
    r.exitCode = 0;
    r.stdoutText = stdoutText;
    return r;
}

juce::String output (std::uint32_t generation, const juce::String& actions)
{
    return "{\"supervise\": true, \"generation\": " + juce::String ((int) generation)
           + ", \"actions\": [" + actions + "], \"provider\": \"anthropic\", \"model\": \"m\","
             " \"usage\": {\"input_tokens\": 100, \"output_tokens\": 20}}";
}
juce::String deepenJson (juce::int64 nid, double hz, double targetDb)
{
    return "{\"tool\": \"propose_deepen\", \"nid\": " + juce::String (nid) + ", \"expect_hz\": " + juce::String (hz, 3)
           + ", \"target_db\": " + juce::String (targetDb, 3) + ", \"reason\": \"recurring_at_frequency\"}";
}
juce::String holdJson (juce::int64 nid, double hz, int seconds = 60)
{
    return "{\"tool\": \"propose_hold\", \"nid\": " + juce::String (nid) + ", \"expect_hz\": " + juce::String (hz, 3)
           + ", \"hold_s\": " + juce::String (seconds) + ", \"reason\": \"show_in_progress\"}";
}
juce::String releaseJson (juce::int64 nid, double hz)
{
    return "{\"tool\": \"propose_release\", \"nid\": " + juce::String (nid) + ", \"expect_hz\": " + juce::String (hz, 3)
           + ", \"reason\": \"judged_false\"}";
}

struct NoiseSource
{
    float amp = 0.01f;
    std::mt19937 rng { 777u };
    std::uniform_real_distribution<float> dist { -1.0f, 1.0f };
    std::vector<float> hop()
    {
        std::vector<float> out ((std::size_t) Detector::kHopSize);
        for (auto& v : out)
            v = amp * dist (rng);
        return out;
    }
};

struct SineSource
{
    double freq = 1000.0;
    double next = 0.0;
    std::vector<float> hop()
    {
        std::vector<float> out ((std::size_t) Detector::kHopSize);
        for (auto& v : out)
        {
            v = (float) std::sin (2.0 * kTestPi * freq * next / kTestSr);
            next += 1.0;
        }
        return out;
    }
};

// A supervisor wired to a real controller the way MainComponent wires it, on one timeline.
struct ActRig
{
    std::vector<Ev> events;
    LockFreeRingBuffer<float> tap { 8192 };
    LockFreeRingBuffer<NotchCommand> commands { 512 };
    FakeClock clock;
    NotchController controller { tap, commands, clock };
    NoiseSource noise;

    FakeLauncher* launcher = nullptr;
    std::unique_ptr<AiSupervisor> sup;
    AiEngineMode engineMode = AiEngineMode::Auto;
    bool measuring = false;
    juce::File dir;
    std::vector<juce::var> logs;
    std::vector<AiDemotion> demotions;

    static constexpr std::int64_t kOffset = 5'000'000;

    explicit ActRig (AiMode mode = AiMode::Act)
    {
        controller.setEventSink ([this] (const Ev& e) { events.push_back (e); });
        controller.setNotchDefaults (30.0, -24.0);   // the slider ceiling: -24
        controller.setRingRiskOverrideForTest (std::make_pair (true, 0.0f));   // valid and calm

        dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                  .getChildFile ("llmact-" + juce::String (juce::Random::getSystemRandom().nextInt64()));
        dir.createDirectory();
        dir.getChildFile ("session.jsonl").replaceWithText ("{}\n");

        AiSupervisor::Environment env;
        env.nowMs = [this] { return supNow(); };
        env.wallMs = [this] { return supNow(); };
        auto l = std::make_unique<FakeLauncher>();
        launcher = l.get();
        env.launcher = std::move (l);
        env.readState = [this] { return state(); };
        env.logSink = [this] (const juce::var& v) { logs.push_back (v); };
        env.controllerFor = [this] (int slot) -> NotchController* { return slot == 0 ? &controller : nullptr; };
        sup = std::make_unique<AiSupervisor> (std::move (env));
        sup->skipStartupGapForTest();
        sup->setSessionBudget (1'000'000);
        sup->onModeDemoted = [this] (AiDemotion c) { demotions.push_back (c); };
        sup->setRequestedMode (mode);
        logs.clear();
        sup->tick();   // sets the heartbeat baseline
    }
    ~ActRig()
    {
        sup.reset();
        controller.setEventSink (nullptr);
        dir.deleteRecursively();
    }

    // The supervisor's clock is the controller's plus a constant plus the JUMPS below. A jump moves only the
    // supervisor's time: a 121 s hole in the detector's own live clock would let its quiet ladder clear every
    // notch at once (which is the detector's business, not what these tests are about), while the limits under
    // test are all measured on the supervisor's clock.
    std::int64_t jumpMs_ = 0;
    std::int64_t supNow() const { return (std::int64_t) clock.nowMs() + kOffset + jumpMs_; }

    AiStateSnapshot state()
    {
        NotchController::SnapshotBuffer snap {};
        controller.copySnapshot (snap);
        AiStateSnapshot st;
        st.engineMode = engineMode;
        st.measuring = measuring;
        st.configured = true;
        st.sampleRate = 48000.0;
        st.binHz = 48000.0 / 2048.0;
        st.request.executable = juce::File ("C:/x/HandsFreeCopilot.exe");
        st.request.sessionLog = dir.getChildFile ("session.jsonl");
        st.request.provider = "anthropic";
        st.request.model = "m";
        AiStateSlot s;
        s.slot = 0;
        s.ringRisk = AiRingRisk::Low;
        s.hasRingRiskScore = true;
        s.ringRiskScore = 0.0f;
        for (std::uint32_t i = 0; i < snap.notchCount; ++i)
        {
            const auto& n = snap.notches[i];
            AiStateNotch a;
            a.nid = n.nid; a.lane = n.channel; a.index = n.index;
            a.hz = n.frequency; a.q = n.Q; a.depthDb = n.depthDB;
            a.ceilingDb = n.origin == NotchController::Origin::Detector ? (float) controller.getNotchDepthDb() : n.deepestDb;
            a.origin = n.origin; a.placedBy = n.placedBy; a.lastChangedBy = n.lastChangedBy;
            a.held = n.aiHeld; a.supervisorRelease = n.supervisorRelease;
            s.notches.push_back (a);
        }
        st.slots.push_back (s);
        return st;
    }

    void pump (const std::vector<float>& hop)
    {
        tap.write (hop.data(), hop.size());
        clock.advance (kBlockMs);
        controller.runOnce();
    }
    void pumpQuiet (int blocks = 1)
    {
        for (int i = 0; i < blocks; ++i)
            pump (noise.hop());
    }
    /** Jump the shared clock (no audio): an exact way to hit a boundary. */
    void skip (double ms) { jumpMs_ += (std::int64_t) ms; }
    void skipTo (std::int64_t supTarget)
    {
        ASSERT_GE (supTarget, supNow());
        jumpMs_ += supTarget - supNow();
    }
    void alignClock() { clock.advance (std::ceil (clock.nowMs()) - clock.nowMs()); }

    std::uint32_t place (int index, double hz, double depth,
                         NotchController::Origin origin = NotchController::Origin::Detector)
    {
        EXPECT_TRUE (controller.setNotch (0, index, hz, 30.0, depth, origin));
        pumpQuiet();
        return nidAt (0, index);
    }
    std::uint32_t nidAt (int lane, int index)
    {
        NotchController::SnapshotBuffer snap {};
        controller.copySnapshot (snap);
        for (std::uint32_t i = 0; i < snap.notchCount; ++i)
            if (snap.notches[i].channel == lane && snap.notches[i].index == index)
                return snap.notches[i].nid;
        return 0;
    }
    std::vector<NotchCommand> drain()
    {
        std::vector<NotchCommand> out;
        NotchCommand c {};
        while (commands.read (&c, 1) == 1)
            out.push_back (c);
        return out;
    }
    double depth (int index) { return controller.depthDbForTest (0, index); }

    // --- the supervisor's own book, for the door-level tests ---------------------------------------------
    std::uint32_t nextId = 1;
    std::uint32_t show (const AiProposal& p, std::uint32_t generation)
    {
        ShownProposal sp;
        sp.id = nextId++;
        sp.generation = generation;
        sp.proposal = p;
        sp.slot = 0;
        sp.hz = p.expectHz;
        {
            NotchController::SnapshotBuffer snap {};
            controller.copySnapshot (snap);
            for (std::uint32_t i = 0; i < snap.notchCount; ++i)
                if (snap.notches[i].nid == AiSupervisor::localNidOf (p.nid))
                {
                    sp.lane = snap.notches[i].channel;
                    sp.index = snap.notches[i].index;
                    sp.hz = snap.notches[i].frequency;
                }
        }
        sp.receivedMs = supNow();
        sp.epoch = sup->epoch();
        auto book = sup->proposals();   // what is on the book now (applied ones have left it)
        book.push_back (sp);
        sup->setAiProposalsForTest (book);
        return sp.id;
    }
    static AiProposal deepenP (std::uint32_t nid, double hz, double target)
    {
        AiProposal p;
        p.tool = Tool::Deepen; p.nid = nid; p.expectHz = (float) hz; p.targetDb = (float) target;
        p.reason = AiProposal::Reason::RecurringAtFrequency;
        return p;
    }
    static AiProposal holdP (std::uint32_t nid, double hz, int seconds = 60)
    {
        AiProposal p;
        p.tool = Tool::Hold; p.nid = nid; p.expectHz = (float) hz; p.holdSeconds = seconds;
        p.reason = AiProposal::Reason::ShowInProgress;
        return p;
    }
    static AiProposal releaseP (std::uint32_t nid, double hz)
    {
        AiProposal p;
        p.tool = Tool::Release; p.nid = nid; p.expectHz = (float) hz;
        p.reason = AiProposal::Reason::JudgedFalse;
        return p;
    }
    /** The one legal deepen target of a notch right now (the validator's own function). */
    double rungFor (int index)
    {
        const auto next = aiNextRungDb (depth (index), controller.ceilingDbForTest (0, index));
        return next ? *next : 0.0;
    }
    AiApplyLedger::ApplyOutcome autonomous (std::uint32_t id) { return sup->applyAutonomousForTest (id); }
    AiApplyLedger::ApplyOutcome click (std::uint32_t id) { return sup->applyShownProposal (id); }

    // --- a real supervise turn through the launcher -------------------------------------------------------
    /** Waits `gapMs`, asks for a manual call, ticks (the call starts) and delivers `actions` as the result. */
    std::uint32_t turn (const juce::String& actions, double gapMs = 121 * kSec)
    {
        const auto before = launcher->requests.size();
        skip (gapMs);
        pumpQuiet();
        sup->requestManualCall();
        sup->tick();
        EXPECT_EQ (launcher->requests.size(), before + 1) << "the call did not start";
        if (launcher->requests.size() != before + 1)
            return 0;
        const auto gen = sup->generation();
        launcher->deliver (okResult (output (gen, actions)));
        return gen;
    }
    /** Starts a call and leaves it in flight. */
    std::uint32_t startCall (double gapMs = 121 * kSec)
    {
        const auto before = launcher->requests.size();
        skip (gapMs);
        pumpQuiet();
        sup->requestManualCall();
        sup->tick();
        EXPECT_EQ (launcher->requests.size(), before + 1);
        return sup->generation();
    }

    std::vector<juce::var> events_of (const juce::String& ev) const
    {
        std::vector<juce::var> out;
        for (const auto& v : logs)
            if (v["ev"].toString() == ev)
                out.push_back (v);
        return out;
    }
    /** The `ai_decision` lines with this decision (and, when given, this refusal / source). */
    int decisions (const juce::String& decision, const juce::String& refusal = {}, const juce::String& source = {}) const
    {
        int n = 0;
        for (const auto& v : logs)
            if (v["ev"].toString() == "ai_decision" && v["decision"].toString() == decision
                && (refusal.isEmpty() || v["refusal"].toString() == refusal)
                && (source.isEmpty() || v["source"].toString() == source))
                ++n;
        return n;
    }
    int callStatus (const juce::String& status) const
    {
        int n = 0;
        for (const auto& v : events_of ("ai_call"))
            if (v["status"].toString() == status)
                ++n;
        return n;
    }
    juce::var lastStateFile() const { return juce::JSON::parse (launcher->requests.back().statePath); }
    int autonomousEntries() const
    {
        int n = 0;
        for (const auto& e : sup->aiLedger())
            if (e.source == AiApplySource::Autonomous)
                ++n;
        return n;
    }
};

void eightNotches (ActRig& r)
{
    const double hz[] = { 500.0, 1000.0, 1500.0, 2000.0, 2500.0, 3000.0, 3500.0, 4000.0 };
    for (int i = 0; i < 8; ++i)
        r.place (i, hz[i], -6.0);
    r.alignClock();
}
constexpr double kHz[] = { 500.0, 1000.0, 1500.0, 2000.0, 2500.0, 3000.0, 3500.0, 4000.0 };
} // namespace

// ===========================================================================
// 1. Only the effective Act applies by itself.
// ===========================================================================

TEST (LlmAct, AppliesOnlyWhenEffectiveAct)
{
    // Off and Shadow: there is no supervise call at all, so there is nothing to apply.
    for (const auto mode : { AiMode::Off, AiMode::Shadow })
    {
        ActRig r (mode);
        const auto nid = r.place (0, 1000.0, -6.0);
        (void) nid;
        r.skip (130 * kSec);
        r.sup->requestManualCall();
        r.sup->tick();
        EXPECT_TRUE (r.launcher->requests.empty()) << (int) mode;
        EXPECT_TRUE (r.sup->aiLedger().empty());
    }

    // Suggest: the turn is shown and NOTHING moves (the L3b behaviour, bit for bit).
    {
        ActRig r (AiMode::Suggest);
        const auto nid = r.place (0, 1000.0, -6.0);
        (void) r.drain();
        const auto rung = r.rungFor (0);
        r.turn (deepenJson (nid, 1000.0, rung));
        EXPECT_EQ (r.sup->proposals().size(), 1u) << "a suggestion on the book";
        EXPECT_TRUE (r.sup->aiLedger().empty());
        EXPECT_DOUBLE_EQ (r.depth (0), -6.0);
        r.pumpQuiet (3);
        EXPECT_TRUE (r.drain().empty()) << "Suggest emitted a command";
        EXPECT_EQ (r.decisions ("applied"), 0);
        EXPECT_EQ (r.decisions ("refused"), 0) << "Suggest does not even try the autonomous door";
    }

    // Act: the same turn applies, through the same door, and the entry says who did it.
    {
        ActRig r (AiMode::Act);
        const auto nid = r.place (0, 1000.0, -6.0);
        (void) r.drain();
        const auto rung = r.rungFor (0);
        EXPECT_LT (rung, -6.0);
        r.turn (deepenJson (nid, 1000.0, rung));
        ASSERT_EQ (r.sup->aiLedger().size(), 1u);
        const auto& e = r.sup->aiLedger()[0];
        EXPECT_EQ (e.source, AiApplySource::Autonomous);
        EXPECT_EQ (e.state, AiEntryState::Applied) << "and it is undoable";
        EXPECT_DOUBLE_EQ (e.fromDb, -6.0);
        EXPECT_DOUBLE_EQ (e.toDb, rung);
        EXPECT_TRUE (r.sup->proposals().empty()) << "an applied proposal leaves the book";
        r.pumpQuiet (3);
        EXPECT_DOUBLE_EQ (r.depth (0), rung);
        EXPECT_EQ (r.decisions ("applied", {}, "autonomous"), 1);
        EXPECT_EQ (r.decisions ("applied", {}, "human_click"), 0);
        // The notch is the AI's in the log's own words.
        EXPECT_EQ (r.sup->aiLedger()[0].proposal.tool, Tool::Deepen);
    }
}

TEST (LlmAct, AProposalThatFailsValidationIsShownNotQueued)
{
    ActRig r;
    const auto nid = r.place (0, 1000.0, -6.0);
    // A hold with the wrong frequency never validates; a deepen to a rung that is not the next one never shows.
    r.turn (holdJson (nid, 1234.0) + "," + deepenJson (nid, 1000.0, -18.0));
    EXPECT_TRUE (r.sup->aiLedger().empty());
    EXPECT_TRUE (r.sup->proposals().empty()) << "validateProposal refused both: nothing on the book";
    EXPECT_DOUBLE_EQ (r.depth (0), -6.0);

    // A proposal that validates for SHOWING but not for AUTONOMOUS apply stays on the book as a suggestion, once.
    r.place (1, 2000.0, -6.0);
    const auto nid1 = r.nidAt (0, 1);
    const auto nid0 = r.nidAt (0, 0);
    const auto gen = r.turn (holdJson (nid0, 1000.0) + "," + deepenJson (nid0, 1000.0, r.rungFor (0)) + ","
                             + deepenJson (nid1, 2000.0, r.rungFor (1)));
    EXPECT_EQ (r.autonomousEntries(), 2) << "the hold on notch 0 and the deepen of notch 1";
    ASSERT_EQ (r.sup->proposals().size(), 1u) << "the deepen of notch 0 (a second action on it) is a plain suggestion";
    EXPECT_EQ (r.sup->proposals()[0].proposal.tool, Tool::Deepen);
    EXPECT_EQ (r.sup->proposals()[0].generation, gen);
    EXPECT_EQ (r.decisions ("refused", "notch_acted_this_turn", "autonomous"), 1);
    // Later ticks never retry it: the same refusal is not logged again and nothing is applied.
    for (int i = 0; i < 5; ++i)
    {
        r.skip (1000.0);
        r.sup->tick();
    }
    EXPECT_EQ (r.autonomousEntries(), 2);
    EXPECT_EQ (r.decisions ("refused", "notch_acted_this_turn", "autonomous"), 1);
}

// ===========================================================================
// 2. A frozen engine cancels the turn and takes Act away.
// ===========================================================================

TEST (LlmAct, BypassCancelsInFlight)
{
    for (const auto frozen : { 0, 1, 2 })   // 0 = BYPASS, 1 = SOUNDCHECK, 2 = lane M measuring
    {
        ActRig r;
        const auto nid = r.place (0, 1000.0, -6.0);
        const auto rung = r.rungFor (0);
        const auto gen = r.startCall();
        ASSERT_TRUE (r.launcher->isBusy());

        r.engineMode = frozen == 0 ? AiEngineMode::Bypass : frozen == 1 ? AiEngineMode::Soundcheck : AiEngineMode::Auto;
        r.measuring = frozen == 2;
        r.skip (1000.0);
        r.sup->tick();   // the state-based backstop: no event call was made

        EXPECT_GE (r.launcher->cancels, 1) << "the call in flight is cancelled";
        EXPECT_EQ (r.callStatus ("cancelled"), 1);
        EXPECT_EQ (r.sup->requestedMode(), AiMode::Suggest) << "the switch moves: Act is over until the operator re-enters it";
        EXPECT_FALSE (r.sup->actLocked()) << "D20: situational, not sticky";
        ASSERT_EQ (r.demotions.size(), 1u);
        EXPECT_EQ (r.demotions[0], AiDemotion::EngineOrMeasuring);
        const auto modes = r.events_of ("ai_mode");
        ASSERT_EQ (modes.size(), 1u);
        EXPECT_EQ (modes[0]["from"].toString(), "act");
        EXPECT_EQ (modes[0]["to"].toString(), "suggest");
        EXPECT_EQ (modes[0]["cause"].toString(), "engine_or_measuring");

        // The late answer is dropped: nothing is applied, nothing is even shown.
        r.engineMode = AiEngineMode::Auto;
        r.measuring = false;
        r.launcher->deliver (okResult (output (gen, deepenJson (nid, 1000.0, rung))));
        EXPECT_TRUE (r.sup->aiLedger().empty());
        EXPECT_TRUE (r.sup->proposals().empty());
        EXPECT_DOUBLE_EQ (r.depth (0), -6.0);
        EXPECT_EQ (r.callStatus ("stale"), 1);
    }
}

TEST (LlmAct, TheResultItselfIsCheckedAgainstAFrozenEngine)
{
    // No tick between the freeze and the answer (soundcheckConfirmPending_ sets `measuring` with no event call):
    // the answer is dropped and Act ends, instead of being validated against a world that has stopped.
    ActRig r;
    const auto nid = r.place (0, 1000.0, -6.0);
    const auto rung = r.rungFor (0);
    const auto gen = r.startCall();
    r.measuring = true;
    r.launcher->deliver (okResult (output (gen, deepenJson (nid, 1000.0, rung))));
    EXPECT_TRUE (r.sup->aiLedger().empty());
    EXPECT_TRUE (r.sup->proposals().empty());
    EXPECT_DOUBLE_EQ (r.depth (0), -6.0);
    EXPECT_EQ (r.sup->requestedMode(), AiMode::Suggest);
    ASSERT_EQ (r.demotions.size(), 1u);
    EXPECT_EQ (r.demotions[0], AiDemotion::EngineOrMeasuring);
}

// ===========================================================================
// 3. Stale generation.
// ===========================================================================

TEST (LlmAct, StaleGenerationDropped)
{
    // An event that does not end Act (invalidate()): the answer of the old call is dropped.
    {
        ActRig r;
        const auto nid = r.place (0, 1000.0, -6.0);
        const auto rung = r.rungFor (0);
        const auto gen = r.startCall();
        r.sup->invalidate();
        r.launcher->deliver (okResult (output (gen, deepenJson (nid, 1000.0, rung))));
        EXPECT_TRUE (r.sup->aiLedger().empty());
        EXPECT_TRUE (r.sup->proposals().empty());
        EXPECT_DOUBLE_EQ (r.depth (0), -6.0);
        EXPECT_EQ (r.callStatus ("stale"), 1);
        EXPECT_EQ (r.sup->requestedMode(), AiMode::Act) << "invalidate() alone is not a breaker";
    }
    // A device restart / preset load / CLEAR ALL: dropped AND Act ends for the session.
    {
        ActRig r;
        const auto nid = r.place (0, 1000.0, -6.0);
        const auto rung = r.rungFor (0);
        const auto gen = r.startCall();
        r.sup->noteWorldEvent (AiDemotion::WorldChanged);
        r.launcher->deliver (okResult (output (gen, deepenJson (nid, 1000.0, rung))));
        EXPECT_TRUE (r.sup->aiLedger().empty());
        EXPECT_DOUBLE_EQ (r.depth (0), -6.0);
        EXPECT_EQ (r.sup->requestedMode(), AiMode::Suggest);
        ASSERT_EQ (r.demotions.size(), 1u);
        EXPECT_EQ (r.demotions[0], AiDemotion::WorldChanged);
    }
    // A proposal accepted before the event cannot be applied after it (the epoch moved).
    {
        ActRig r;
        const auto nid = r.place (0, 1000.0, -6.0);
        const auto id = r.show (ActRig::deepenP (nid, 1000.0, r.rungFor (0)), 1);
        r.sup->invalidate();
        const auto out = r.autonomous (id);
        EXPECT_FALSE (out.applied);
        EXPECT_EQ (out.refusal, AiRefusal::StaleGeneration);
    }
}

// ===========================================================================
// 4. One action per notch per turn.
// ===========================================================================

TEST (LlmAct, OneActionPerNotchPerTurn)
{
    for (const bool holdFirst : { true, false })
    {
        ActRig r;
        const auto nid = r.place (0, 1000.0, -6.0);
        const auto rung = r.rungFor (0);
        const auto hold = holdJson (nid, 1000.0);
        const auto deepen = deepenJson (nid, 1000.0, rung);
        r.turn (holdFirst ? hold + "," + deepen : deepen + "," + hold);
        ASSERT_EQ (r.autonomousEntries(), 1) << holdFirst;
        EXPECT_EQ (r.sup->aiLedger()[0].proposal.tool, holdFirst ? Tool::Hold : Tool::Deepen);
        EXPECT_EQ (r.decisions ("refused", "notch_acted_this_turn", "autonomous"), 1);
        r.pumpQuiet (3);
        EXPECT_DOUBLE_EQ (r.depth (0), holdFirst ? -6.0 : rung);
        EXPECT_EQ (r.sup->proposals().size(), 1u) << "the second action is a plain suggestion";
    }
}

// ===========================================================================
// 5. Rate limits, each at its boundary. (Door level: applyShownProposal with the Autonomous source.)
// ===========================================================================

TEST (LlmAct, RateLimits)
{
    // --- per turn: at most 2 deepens ----------------------------------------------------------------------
    {
        ActRig r;
        eightNotches (r);
        const auto n0 = r.nidAt (0, 0), n1 = r.nidAt (0, 1), n2 = r.nidAt (0, 2);
        const auto a = r.show (ActRig::deepenP (n0, kHz[0], r.rungFor (0)), 7);
        const auto b = r.show (ActRig::deepenP (n1, kHz[1], r.rungFor (1)), 7);
        const auto c = r.show (ActRig::deepenP (n2, kHz[2], r.rungFor (2)), 7);
        EXPECT_TRUE (r.autonomous (a).applied);
        EXPECT_TRUE (r.autonomous (b).applied);
        const auto third = r.autonomous (c);
        EXPECT_FALSE (third.applied);
        EXPECT_EQ (third.refusal, AiRefusal::TooManyDeepensInTurn);
        // The limit binds the AI, never the person: a click on the very same proposal goes through.
        EXPECT_TRUE (r.click (c).applied);
        // A new turn starts at zero.
        r.pumpQuiet (3);
        const auto n3 = r.nidAt (0, 3);
        const auto d = r.show (ActRig::deepenP (n3, kHz[3], r.rungFor (3)), 8);
        EXPECT_TRUE (r.autonomous (d).applied);
    }
    // --- per turn: at most 2 holds ---------------------------------------------------------------------------
    {
        ActRig r;
        eightNotches (r);
        const auto a = r.show (ActRig::holdP (r.nidAt (0, 0), kHz[0]), 7);
        const auto b = r.show (ActRig::holdP (r.nidAt (0, 1), kHz[1]), 7);
        const auto c = r.show (ActRig::holdP (r.nidAt (0, 2), kHz[2]), 7);
        EXPECT_TRUE (r.autonomous (a).applied);
        EXPECT_TRUE (r.autonomous (b).applied);
        EXPECT_EQ (r.autonomous (c).refusal, AiRefusal::TooManyHoldsInTurn);
    }
    // --- per turn: releases stay at <= 2, and the 120 s app-wide gap (unchanged) means the second is refused first
    {
        ActRig r;
        eightNotches (r);
        const auto a = r.show (ActRig::releaseP (r.nidAt (0, 0), kHz[0]), 7);
        const auto b = r.show (ActRig::releaseP (r.nidAt (0, 1), kHz[1]), 7);
        EXPECT_TRUE (r.autonomous (a).applied);
        const auto second = r.autonomous (b);
        EXPECT_FALSE (second.applied);
        EXPECT_TRUE (second.refusal == AiRefusal::ReleaseRunning || second.refusal == AiRefusal::ReleaseTooSoon)
            << "one running release per slot, >= 120 s between releases: unchanged";
        static_assert (kAiMaxReleasesPerTurn == 2, "the existing per-turn release cap stays");
    }
    // --- rolling: 6 autonomous actions per 10 minutes, app-wide, undone ones included -----------------------
    {
        ActRig r;
        eightNotches (r);
        std::int64_t firstPairAt = 0;
        for (int turnNo = 0; turnNo < 3; ++turnNo)   // 3 turns x 2 holds
        {
            const auto gen = (std::uint32_t) (20 + turnNo);
            const auto a = r.show (ActRig::holdP (r.nidAt (0, 2 * turnNo), kHz[2 * turnNo]), gen);
            const auto b = r.show (ActRig::holdP (r.nidAt (0, 2 * turnNo + 1), kHz[2 * turnNo + 1]), gen);
            if (turnNo == 0)
                firstPairAt = r.supNow();
            EXPECT_TRUE (r.autonomous (a).applied) << turnNo;
            EXPECT_TRUE (r.autonomous (b).applied) << turnNo;
            r.skip (100 * kSec);
        }
        EXPECT_EQ (r.autonomousEntries(), 6);
        // Take one back: an undone action still counts toward the window.
        const auto e0 = r.sup->aiLedger()[0].id;
        EXPECT_TRUE (r.sup->undoAiEntry (e0).undone);

        // A seventh action, on a notch the AI has not touched: over the limit.
        const auto seventh = r.show (ActRig::holdP (r.nidAt (0, 6), kHz[6]), 30);
        const auto refused = r.autonomous (seventh);
        EXPECT_FALSE (refused.applied);
        EXPECT_EQ (refused.refusal, AiRefusal::RollingLimitReached);
        // Boundary: the first PAIR was applied at firstPairAt; its entries stop counting at exactly +600 s.
        r.skipTo (firstPairAt + kAiAutonomousWindowMs - 1);
        EXPECT_EQ (r.autonomous (seventh).refusal, AiRefusal::RollingLimitReached) << "1 ms before the window closes";
        r.skipTo (firstPairAt + kAiAutonomousWindowMs);
        EXPECT_FALSE (r.autonomous (seventh).refusal.has_value()) << "at the boundary the oldest two have left the window";
    }
    // --- per notch: one autonomous deepen per 5 minutes -----------------------------------------------------
    {
        ActRig r;
        eightNotches (r);
        const auto n0 = r.nidAt (0, 0);
        const auto first = r.show (ActRig::deepenP (n0, kHz[0], r.rungFor (0)), 40);
        EXPECT_TRUE (r.autonomous (first).applied);
        const auto t0 = r.supNow();
        r.pumpQuiet (2);   // publish the new depth
        const auto second = r.show (ActRig::deepenP (n0, kHz[0], r.rungFor (0)), 41);
        r.skipTo (t0 + kAiDeepenGapPerNotchMs - 1);
        EXPECT_EQ (r.autonomous (second).refusal, AiRefusal::NotchDeepenTooSoon) << "1 ms inside 5 minutes";
        r.skipTo (t0 + kAiDeepenGapPerNotchMs);
        EXPECT_TRUE (r.autonomous (second).applied) << "at exactly 5 minutes the notch may be deepened again";
    }
}

TEST (LlmAct, TheLimitsTheModelIsToldAreTheLimitsTheValidatorEnforces)
{
    // "A rule C++ enforces must be shown to the model": the state file carries the SAME constants.
    ActRig r;
    eightNotches (r);
    r.turn ("");   // no actions: just the state file of an Act-mode call
    const auto doc = r.lastStateFile();
    EXPECT_EQ (doc["ai_mode"].toString(), "act");
    const auto lim = doc["limits"];
    ASSERT_TRUE (lim.isObject());
    EXPECT_EQ ((int) lim["max_deepens_per_turn"], kAiMaxDeepensPerTurn);
    EXPECT_EQ ((int) lim["max_holds_per_turn"], kAiMaxHoldsPerTurn);
    EXPECT_EQ ((int) lim["max_releases_per_turn"], kAiMaxReleasesPerTurn);
    EXPECT_EQ ((int) lim["max_actions_per_notch_per_turn"], kAiMaxActionsPerNotchPerTurn);
    EXPECT_EQ ((int) lim["max_applied_per_window"], kAiMaxAutonomousPerWindow);
    EXPECT_EQ ((juce::int64) (int) lim["window_s"] * 1000, kAiAutonomousWindowMs);
    EXPECT_EQ ((juce::int64) (int) lim["deepen_gap_s"] * 1000, kAiDeepenGapPerNotchMs);
    EXPECT_EQ ((juce::int64) (int) lim["undo_off_limits_s"] * 1000, kAiUndoOffLimitsMs);
    EXPECT_EQ ((juce::int64) (int) lim["min_release_gap_s"] * 1000, kAiMinReleaseGapMs);
    EXPECT_EQ ((int) lim["applied_in_window"], 0);
    for (const auto& n : *(*doc["slots"].getArray())[0]["notches"].getArray())
    {
        EXPECT_EQ ((int) n["deepen_locked_s"], 0);
        EXPECT_EQ ((int) n["off_limits_s"], 0);
    }

    // After an autonomous deepen the file says so (applied_in_window, and that notch's deepen lock).
    const auto n0 = r.nidAt (0, 0);
    r.turn (deepenJson (n0, kHz[0], r.rungFor (0)));
    r.turn ("", 121 * kSec);
    const auto doc2 = r.lastStateFile();
    EXPECT_EQ ((int) doc2["limits"]["applied_in_window"], 1);
    const auto& notches = *(*doc2["slots"].getArray())[0]["notches"].getArray();
    bool sawLock = false;
    for (const auto& n : notches)
        if ((juce::int64) n["nid"] == (juce::int64) n0)
        {
            sawLock = true;
            EXPECT_GT ((int) n["deepen_locked_s"], 0);
            EXPECT_LE ((int) n["deepen_locked_s"], (int) (kAiDeepenGapPerNotchMs / 1000));
        }
    EXPECT_TRUE (sawLock);

    // And in Suggest the file is the L3b file: no limits, no per-notch lock fields.
    ActRig s (AiMode::Suggest);
    eightNotches (s);
    s.turn ("");
    const auto sdoc = s.lastStateFile();
    EXPECT_EQ (sdoc["ai_mode"].toString(), "suggest");
    EXPECT_TRUE (sdoc["limits"].isVoid());
    EXPECT_FALSE ((*(*sdoc["slots"].getArray())[0]["notches"].getArray())[0].getDynamicObject()->hasProperty ("off_limits_s"));
}

// ===========================================================================
// 6. A human undo of an autonomous action puts the notch off-limits.
// ===========================================================================

TEST (LlmAct, HumanUndoBlocksTheNotch)
{
    ActRig r;
    eightNotches (r);
    const auto n0 = r.nidAt (0, 0);
    const auto n1 = r.nidAt (0, 1);
    r.turn (deepenJson (n0, kHz[0], r.rungFor (0)));
    ASSERT_EQ (r.autonomousEntries(), 1);
    const auto t0 = r.sup->aiLedger()[0].appliedMs;
    r.pumpQuiet (2);
    r.skip (10 * kSec);
    const auto undo = r.sup->undoAiEntry (r.sup->aiLedger()[0].id);
    ASSERT_TRUE (undo.undone);
    const auto undoneAt = r.supNow();
    r.pumpQuiet (2);
    EXPECT_DOUBLE_EQ (r.depth (0), -6.0);

    // The notch is off-limits for 10 minutes: refused with its own reason, ahead of the 5-minute deepen gap.
    r.skipTo (t0 + kAiDeepenGapPerNotchMs + 60 * kSec);   // the 5-minute gap is long over; the 10 minutes are not
    const auto again = r.show (ActRig::deepenP (n0, kHz[0], r.rungFor (0)), 50);
    EXPECT_EQ (r.autonomous (again).refusal, AiRefusal::NotchOffLimits);
    const auto holdAgain = r.show (ActRig::holdP (n0, kHz[0]), 51);
    EXPECT_EQ (r.autonomous (holdAgain).refusal, AiRefusal::NotchOffLimits) << "any autonomous action, not only a deepen";
    // Another notch is untouched by it.
    const auto other = r.show (ActRig::holdP (n1, kHz[1]), 52);
    EXPECT_TRUE (r.autonomous (other).applied);
    // The model is told (state file of the next call).
    r.turn ("", 121 * kSec);
    bool told = false;
    const auto stateDoc = r.lastStateFile();   // keep the parsed tree alive while its arrays are walked
    for (const auto& n : *(*stateDoc["slots"].getArray())[0]["notches"].getArray())
        if ((juce::int64) n["nid"] == (juce::int64) n0)
            told = told || (int) n["off_limits_s"] > 0;
    EXPECT_TRUE (told);

    // The boundary: 1 ms before the 10 minutes are up, still refused; at exactly 10 minutes it may act again.
    r.skipTo (undoneAt + kAiUndoOffLimitsMs - 1);
    EXPECT_EQ (r.autonomous (again).refusal, AiRefusal::NotchOffLimits);
    r.skipTo (undoneAt + kAiUndoOffLimitsMs);
    const auto res = r.autonomous (again);
    EXPECT_FALSE (res.refusal.has_value()) << "off-limits ended";
    EXPECT_TRUE (res.applied);
}

// ===========================================================================
// 7. Circuit breakers: each demotes Act to Suggest for the rest of the session, with a log line.
// ===========================================================================

namespace
{
// D20: a JUDGEMENT breaker (the AI misbehaved) is sticky for the session; a SITUATIONAL one (the world changed
// under it) ends Act but leaves it re-enterable. `sticky` is what the test expects, and it is checked against
// aiDemotionIsSticky so the two cannot drift.
void expectDemoted (ActRig& r, AiDemotion cause, const char* causeName, bool sticky)
{
    EXPECT_EQ (aiDemotionIsSticky (cause), sticky);
    EXPECT_EQ (r.sup->requestedMode(), AiMode::Suggest);
    EXPECT_EQ (r.sup->effectiveLlmMode(), AiMode::Suggest);
    EXPECT_EQ (r.sup->actLocked(), sticky);
    ASSERT_TRUE (r.sup->lastDemotion().has_value());
    EXPECT_EQ (*r.sup->lastDemotion(), cause);
    ASSERT_EQ (r.demotions.size(), 1u);
    EXPECT_EQ (r.demotions[0], cause);
    const auto modes = r.events_of ("ai_mode");
    ASSERT_EQ (modes.size(), 1u);
    EXPECT_EQ (modes[0]["from"].toString(), "act");
    EXPECT_EQ (modes[0]["to"].toString(), "suggest");
    EXPECT_EQ (modes[0]["cause"].toString(), causeName);
    EXPECT_EQ (modes[0]["mode"].toString(), "suggest");
    EXPECT_EQ (modes[0]["effective_llm"].toString(), "suggest");
    r.sup->setRequestedMode (AiMode::Act);
    if (sticky)
        EXPECT_EQ (r.sup->requestedMode(), AiMode::Suggest) << "the session is locked: Act cannot be selected again, whoever asks";
    else
    {
        EXPECT_EQ (r.sup->requestedMode(), AiMode::Act) << "re-enterable: nothing re-armed by itself, but the operator may";
        EXPECT_FALSE (r.sup->lastDemotion().has_value()) << "re-entering answers the old notice";
    }
}
} // namespace

TEST (LlmAct, CircuitBreakerDemotesStickyOnThreeConsecutiveFailedTurns)
{
    ActRig r;
    r.place (0, 1000.0, -6.0);
    CopilotRunResult bad;
    bad.status = CopilotRunResult::Status::sidecarMissing;
    for (int i = 0; i < 3; ++i)
    {
        EXPECT_EQ (r.sup->requestedMode(), AiMode::Act) << "still driving before failure " << i;
        const auto before = r.launcher->requests.size();
        // An AUTOMATIC call (recurring_bin): the manual retry never counts toward the pause.
        for (int k = 0; k < 3; ++k)
            r.sup->notePlacement (0, 0, 1000.0, r.supNow());
        r.skip (121 * kSec);
        r.pumpQuiet();
        r.sup->tick();
        ASSERT_EQ (r.launcher->requests.size(), before + 1) << i;
        r.launcher->deliver (bad);
    }
    expectDemoted (r, AiDemotion::ConsecutiveFailures, "consecutive_failures", true);
    EXPECT_EQ (r.sup->status().kind, AiSupervisor::StatusKind::Paused) << "the L3a pause is NOT lifted by the demotion";
}

TEST (LlmAct, CircuitBreakerDemotesStickyOnThreeHumanUndosInTenMinutes)
{
    ActRig r;
    eightNotches (r);
    // Three autonomous deepens (two turns), then the operator takes each back.
    std::vector<std::uint32_t> entries;
    for (int i = 0; i < 3; ++i)
    {
        const auto id = r.show (ActRig::deepenP (r.nidAt (0, i), kHz[i], r.rungFor (i)), (std::uint32_t) (60 + i / 2));
        const auto out = r.autonomous (id);
        ASSERT_TRUE (out.applied) << i;
        entries.push_back (out.entryId);
    }
    EXPECT_TRUE (r.sup->undoAiEntry (entries[0]).undone);
    r.skip (60 * kSec);
    EXPECT_TRUE (r.sup->undoAiEntry (entries[1]).undone);
    EXPECT_EQ (r.sup->requestedMode(), AiMode::Act) << "two undos are an operator tidying up";
    r.skip (60 * kSec);
    EXPECT_TRUE (r.sup->undoAiEntry (entries[2]).undone);
    expectDemoted (r, AiDemotion::HumanUndos, "human_undos", true);
}

// F1 (phase review): the breaker used to fire only inside an undo call while the effective mode was Act, so
// "BYPASS (or GOI Y) -> UNDO ALL AI -> AUTO -> TU LAI" re-armed Act with the count spent. Human undos of
// autonomous entries now count in ANY mode and trip the sticky lock at undo time.
namespace
{
std::vector<std::uint32_t> applyThreeAutonomous (ActRig& r)
{
    std::vector<std::uint32_t> entries;
    for (int i = 0; i < 3; ++i)
    {
        const auto out = r.autonomous (r.show (ActRig::deepenP (r.nidAt (0, i), kHz[i], r.rungFor (i)), (std::uint32_t) (90 + i / 2)));
        EXPECT_TRUE (out.applied) << i;
        entries.push_back (out.entryId);
    }
    return entries;
}
} // namespace

TEST (LlmAct, UndoBreakerTripsEvenWhenActWasAlreadyDemotedByBypass)
{
    ActRig r;
    eightNotches (r);
    applyThreeAutonomous (r);
    r.sup->noteWorldEvent (AiDemotion::EngineOrMeasuring);   // the operator pressed BYPASS: situational, re-enterable
    ASSERT_FALSE (r.sup->actLocked());
    EXPECT_EQ (r.sup->undoAllAi(), 3);
    EXPECT_TRUE (r.sup->actLocked()) << "three human undos of autonomous entries end Act for the session, in any mode";
    ASSERT_TRUE (r.sup->lastDemotion().has_value());
    EXPECT_EQ (*r.sup->lastDemotion(), AiDemotion::HumanUndos);
    r.sup->setRequestedMode (AiMode::Act);   // AUTO -> TU LAI
    EXPECT_EQ (r.sup->requestedMode(), AiMode::Suggest);
}

TEST (LlmAct, UndoBreakerTripsEvenWhenTheOperatorChoseSuggestFirst)
{
    ActRig r;
    eightNotches (r);
    applyThreeAutonomous (r);
    r.sup->setRequestedMode (AiMode::Suggest);   // GOI Y
    ASSERT_FALSE (r.sup->actLocked());
    EXPECT_EQ (r.sup->undoAllAi(), 3);
    EXPECT_TRUE (r.sup->actLocked());
    r.sup->setRequestedMode (AiMode::Act);
    EXPECT_EQ (r.sup->requestedMode(), AiMode::Suggest);
}

TEST (LlmAct, UndoBreakerIgnoresHumanClickedEntriesInAnyMode)
{
    ActRig r;
    eightNotches (r);
    for (int i = 0; i < 3; ++i)
    {
        const auto out = r.click (r.show (ActRig::holdP (r.nidAt (0, i), kHz[i]), (std::uint32_t) (95 + i)));
        ASSERT_TRUE (out.applied) << i;
    }
    r.sup->setRequestedMode (AiMode::Suggest);
    EXPECT_EQ (r.sup->undoAllAi(), 3);
    EXPECT_FALSE (r.sup->actLocked());
    r.sup->setRequestedMode (AiMode::Act);
    EXPECT_EQ (r.sup->requestedMode(), AiMode::Act);
}

TEST (LlmAct, TheUndoBreakerCountsOnlyTheLastTenMinutesAndOnlyAutonomousEntries)
{
    ActRig r;
    eightNotches (r);
    // Undos spaced 301 s apart: the first has left the 10-minute window when the third happens.
    std::vector<std::uint32_t> entries;
    for (int i = 0; i < 3; ++i)
    {
        const auto out = r.autonomous (r.show (ActRig::deepenP (r.nidAt (0, i), kHz[i], r.rungFor (i)), (std::uint32_t) (70 + i)));
        ASSERT_TRUE (out.applied) << i;
        entries.push_back (out.entryId);
    }
    for (int i = 0; i < 3; ++i)
    {
        EXPECT_TRUE (r.sup->undoAiEntry (entries[(std::size_t) i]).undone);
        r.skip (301 * kSec);
    }
    EXPECT_EQ (r.sup->requestedMode(), AiMode::Act) << "3 undos over 10 minutes are not a rejection";

    // A human-APPLIED entry taken back does not count at all.
    for (int i = 3; i < 6; ++i)
    {
        const auto id = r.show (ActRig::holdP (r.nidAt (0, i), kHz[i]), (std::uint32_t) (80 + i));
        const auto out = r.click (id);
        ASSERT_TRUE (out.applied) << i;
        EXPECT_EQ (r.sup->aiLedger().back().source, AiApplySource::HumanClick);
        EXPECT_TRUE (r.sup->undoAiEntry (out.entryId).undone);
    }
    EXPECT_EQ (r.sup->requestedMode(), AiMode::Act);
}

TEST (LlmAct, SituationalDemotionEngineLeavesAutoOrLaneMMeasuresIsReEnterable)
{
    {
        ActRig r;
        r.sup->noteWorldEvent (AiDemotion::EngineOrMeasuring);   // what MainComponent calls on requestMode / measuring
        expectDemoted (r, AiDemotion::EngineOrMeasuring, "engine_or_measuring", false);
    }
    {
        ActRig r;
        r.engineMode = AiEngineMode::Bypass;   // no event at all: the tick backstop
        r.skip (1000.0);
        r.sup->tick();
        expectDemoted (r, AiDemotion::EngineOrMeasuring, "engine_or_measuring", false);
    }
}

TEST (LlmAct, SituationalDemotionConsentOrTheKeyGoesIsReEnterable)
{
    ActRig r;
    const auto nid = r.place (0, 1000.0, -6.0);
    const auto rung = r.rungFor (0);
    const auto gen = r.startCall();
    r.sup->abortAndDropPending();   // what MainComponent calls when consent is withdrawn / a key is deleted
    expectDemoted (r, AiDemotion::CredentialsLost, "credentials_lost", false);
    EXPECT_EQ (r.callStatus ("cancelled"), 1);
    r.launcher->deliver (okResult (output (gen, deepenJson (nid, 1000.0, rung))));
    EXPECT_TRUE (r.sup->aiLedger().empty()) << "the late answer of a call made with a key that is gone is dropped";
    EXPECT_DOUBLE_EQ (r.depth (0), -6.0);
}

TEST (LlmAct, SituationalDemotionDeviceRestartPresetLoadOrClearAllIsReEnterable)
{
    ActRig r;
    r.sup->noteWorldEvent (AiDemotion::WorldChanged);
    expectDemoted (r, AiDemotion::WorldChanged, "world_changed", false);
}

TEST (LlmAct, NothingDemotesBelowActAndAModeChangeIsNotABreaker)
{
    for (const auto mode : { AiMode::Off, AiMode::Shadow, AiMode::Suggest })
    {
        ActRig r (mode);
        r.sup->noteWorldEvent (AiDemotion::WorldChanged);
        r.sup->noteWorldEvent (AiDemotion::EngineOrMeasuring);
        r.sup->abortAndDropPending();
        EXPECT_FALSE (r.sup->actLocked()) << (int) mode;
        EXPECT_TRUE (r.demotions.empty());
        r.sup->setRequestedMode (AiMode::Act);
        EXPECT_EQ (r.sup->requestedMode(), AiMode::Act) << "Act is still selectable";
    }
    // Leaving Act by the switch is the operator's choice, not a breaker.
    ActRig r;
    r.sup->setRequestedMode (AiMode::Suggest);
    EXPECT_FALSE (r.sup->actLocked());
    r.sup->setRequestedMode (AiMode::Act);
    EXPECT_EQ (r.sup->requestedMode(), AiMode::Act);
}

TEST (LlmAct, EveryDemotionAndRefusalHasANameAndASentence)
{
    ASSERT_EQ ((int) AiDemotion::WorldChanged, 4) << "the LAST enumerator: extend the loop when adding one";
    std::set<std::string> names;
    std::set<juce::String> sentences;
    for (int i = 0; i <= (int) AiDemotion::WorldChanged; ++i)
    {
        EXPECT_TRUE (names.insert (aiDemotionName ((AiDemotion) i)).second) << i;
        const auto s = gui::CopilotPanel::demotionText ((AiDemotion) i);
        EXPECT_TRUE (s.isNotEmpty());
        EXPECT_TRUE (s.contains (juce::String::fromUTF8 ("T\xe1\xbb\xb0 L\xc3\x81I"))) << i;
        EXPECT_TRUE (sentences.insert (s).second) << "two causes share a sentence: " << i;
        EXPECT_FALSE (s.containsChar ((juce::juce_wchar) 0x00c3));   // no mojibake
        EXPECT_FALSE (s.containsChar ((juce::juce_wchar) 0xfffd));
    }
    ASSERT_EQ ((int) AiRefusal::NotchHoldBudgetSpent, 26) << "the LAST refusal";
    std::set<juce::String> refusals;
    for (int i = (int) AiRefusal::TooManyDeepensInTurn; i <= (int) AiRefusal::NotchHoldBudgetSpent; ++i)
    {
        EXPECT_STRNE (aiRefusalName ((AiRefusal) i), "");
        const auto t = gui::CopilotPanel::refusalText ((AiRefusal) i);
        EXPECT_TRUE (t.isNotEmpty());
        EXPECT_TRUE (refusals.insert (t).second) << i;
    }
}

// ===========================================================================
// 8. The single door.
// ===========================================================================

namespace
{
// D20 item 8b: a second door is a COMPILE error, not only a failing lint.
template <class S, class = void> struct CanApplyWithASource : std::false_type {};
template <class S>
struct CanApplyWithASource<S, std::void_t<decltype (std::declval<S&>().applyShownProposal (1u, AiApplySource::Autonomous))>>
    : std::true_type {};
template <class S, class = void> struct CanCallApplyImpl : std::false_type {};
template <class S>
struct CanCallApplyImpl<S, std::void_t<decltype (std::declval<S&>().applyImpl (1u, AiApplySource::Autonomous))>>
    : std::true_type {};
static_assert (! CanApplyWithASource<AiSupervisor>::value,
               "the public door takes no source: the Autonomous source must not be an argument anyone can pass");
static_assert (! CanCallApplyImpl<AiSupervisor>::value, "applyImpl is private to the supervisor");
static_assert (std::is_invocable_r_v<AiApplyLedger::ApplyOutcome, decltype (&AiSupervisor::applyShownProposal), AiSupervisor&, std::uint32_t>,
               "the operator's door: applyShownProposal (id)");
} // namespace

TEST (LlmAct, TheAutonomousPathHasNoSecondDoor)
{
    const auto srcRoot = juce::File (__FILE__).getParentDirectory().getParentDirectory().getChildFile ("src");
    const auto repoRoot = srcRoot.getParentDirectory();
    const auto strip = [] (std::string t)
    {
        std::string out;
        for (std::size_t i = 0; i < t.size();)
        {
            if (t.compare (i, 2, "//") == 0)
                while (i < t.size() && t[i] != '\n')
                    ++i;
            else if (t.compare (i, 2, "/*") == 0)
            {
                const auto e = t.find ("*/", i + 2);
                i = e == std::string::npos ? t.size() : e + 2;
            }
            else
                out += t[i++];
        }
        return out;
    };
    const auto count = [] (const std::string& text, const std::regex& re)
    {
        return (int) std::distance (std::sregex_iterator (text.begin(), text.end(), re), std::sregex_iterator());
    };
    const std::regex usesAutonomous (R"(AiApplySource::Autonomous)");
    const std::regex callsLedgerApply (R"(\bledger_\s*\.\s*apply\s*\()");
    const std::regex autonomousDoor (R"(\bapplyImpl\s*\([^;)]*Autonomous)");
    const std::regex testSeam (R"(\bapplyAutonomousForTest\b)");
    // A cast or a brace / paren construction conjures an enumerator without naming it.
    const std::regex conjured (R"((\(\s*AiApplySource\s*\)|static_cast\s*<\s*AiApplySource\s*>|reinterpret_cast\s*<\s*AiApplySource\s*>|\bAiApplySource\s*[{(]|\bAiApplySource\s+\w+\s*[{=]\s*(?!\s|AiApplySource::|\}|source\b|src\b)))");

    juce::Array<juce::File> all;
    srcRoot.findChildFiles (all, juce::File::findFiles, true, "*.cpp;*.h");
    repoRoot.getChildFile ("tools").findChildFiles (all, juce::File::findFiles, true, "*.cpp;*.h");
    ASSERT_GT (all.size(), 20);

    const auto scan = [&] (const std::string& injected = {}, const juce::String& into = {})
    {
        std::vector<std::string> bad;
        for (const auto& f : all)
        {
            const auto name = f.getFileName();
            auto raw = f.loadFileAsString().toStdString();
            if (name == into)
                raw += injected;
            const auto text = strip (raw);
            const bool mayNameAutonomous = name == "AiAction.cpp" || name == "AiAction.h" || name == "AiApplyLedger.cpp"
                                           || name == "AiApplyLedger.h" || name == "AiSupervisor.cpp"
                                           || name == "AiSupervisor.h"
                                           || name == "CopilotPanel.cpp";   // the AI / BAN tag only READS the source
            if (! mayNameAutonomous && std::regex_search (text, usesAutonomous))
                bad.push_back ("names the Autonomous source: " + name.toStdString());
            if (std::regex_search (text, conjured))
                bad.push_back ("conjures an AiApplySource without naming it: " + name.toStdString());
            if (name != "AiSupervisor.h" && name != "snapshot.cpp" && std::regex_search (text, testSeam))
                bad.push_back ("uses the autonomous TEST seam outside tests: " + name.toStdString());
            if (name != "AiSupervisor.cpp" && name != "AiSupervisor.h" && std::regex_search (text, autonomousDoor))
                bad.push_back ("the private door is called as the AI outside the supervisor: " + name.toStdString());
            if ((name == "AiSupervisor.h" || name == "AiSupervisor.cpp") && count (text, usesAutonomous) != 1)
                bad.push_back (name.toStdString() + " must name the Autonomous source exactly once (the seam / the onResult loop)");
            if (name == "AiSupervisor.h" && count (text, autonomousDoor) != 1)
                bad.push_back ("AiSupervisor.h: the test seam is the only place that may pass Autonomous");
            if (name == "AiSupervisor.cpp")
            {
                if (count (text, autonomousDoor) != 1)
                    bad.push_back ("AiSupervisor.cpp must pass the Autonomous source in exactly one place (the onResult loop)");
                if (count (text, callsLedgerApply) != 1)
                    bad.push_back ("AiSupervisor.cpp must reach the ledger's apply in exactly one place (applyImpl)");
            }
        }
        return bad;
    };

    const auto bad = scan();
    EXPECT_TRUE (bad.empty()) << (bad.empty() ? std::string() : bad.front());
    // Teeth: the scan sees every way of adding a second door.
    EXPECT_FALSE (scan ("\nvoid x() { s->applyAutonomousForTest (1); }", "MainComponent.cpp").empty());
    EXPECT_FALSE (scan ("\nvoid x() { s->applyAutonomousForTest (1); }", "CopilotPanel.cpp").empty());
    EXPECT_FALSE (scan ("\nvoid x() { ledger_.apply (p, 1, 1, 1, l, pol, src); }", "AiSupervisor.cpp").empty());
    EXPECT_FALSE (scan ("\nvoid x() { f (AiApplySource::Autonomous); }", "AiSupervisor.cpp").empty());
    EXPECT_FALSE (scan ("\nvoid x() { f (AiApplySource::Autonomous); }", "MainComponent.cpp").empty());
    EXPECT_FALSE (scan ("\nvoid x() { applyImpl (1, src); applyImpl (2, AiApplySource::Autonomous); }", "AiSupervisor.cpp").empty());
    EXPECT_FALSE (scan ("\nvoid x (int v) { auto s = (AiApplySource) v; }", "MainComponent.cpp").empty()) << "a C cast";
    EXPECT_FALSE (scan ("\nvoid x (int v) { auto s = static_cast<AiApplySource> (v); }", "AiSupervisor.cpp").empty()) << "static_cast";
    EXPECT_FALSE (scan ("\nvoid x (int v) { AiApplySource s { 1 }; }", "NotchListPanel.cpp").empty()) << "brace construction";
    EXPECT_TRUE (scan ("\n// applyAutonomousForTest (1); (AiApplySource) v", "MainComponent.cpp").empty()) << "a comment is not a call";
}

// ===========================================================================
// 9. A property test: garbage and adversarial-but-well-typed turns, a LIVE tap, an advancing clock.
// ===========================================================================

TEST (LlmAct, LiveTapPropertyTestKeepsEveryRuleAndEveryLimit)
{
    ActRig r;
    r.controller.setDetectionActive (true);
    r.sup->setSessionBudget (1'000'000);
    std::mt19937 rng { 20261204u };
    const auto rnd = [&] (int n) { return (int) (rng() % (std::uint32_t) n); };

    SineSource tone;
    bool toneOn = false;

    // 8 detector notches (re-placed from time to time, as the detector would) and one the AI may never touch.
    const double freqs[8] = { 500.0, 1007.8125, 1500.0, 2015.625, 2500.0, 3984.375, 4500.0, 6000.0 };
    const auto replaceAll = [&]
    {
        for (int i = 0; i < 8; ++i)
            ASSERT_TRUE (r.controller.setNotch (0, i, freqs[i], 30.0, -6.0, NotchController::Origin::Detector));
        ASSERT_TRUE (r.controller.setNotch (0, 9, 9000.0, 30.0, -12.0, NotchController::Origin::Manual));
        r.pumpQuiet (2);
    };
    replaceAll();
    r.alignClock();

    struct Rec { std::int64_t ms; int index; std::uint32_t nid; Tool tool; std::uint32_t gen; };
    std::set<std::uint32_t> seenEntries;
    std::map<int, std::int64_t> undoneAt;   // index (= bin) -> time of the latest human undo of an autonomous entry
    std::vector<std::int64_t> undoTimes;
    std::string failure;
    const auto fail = [&] (const std::string& why) { if (failure.empty()) failure = why; };

    std::map<std::uint32_t, std::pair<float, float>> hzQ;   // nid -> (hz, q) since its placement
    std::map<std::uint32_t, int> perGenDeepen, perGenHold, perGenRelease;
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> perGenNotch;
    std::map<int, std::int64_t> lastDeepenOnIndex;   // D20: keyed by place, so a re-placed notch does not get a fresh budget
    std::map<int, std::deque<std::int64_t>> holdTimesOnIndex;
    std::deque<std::int64_t> window;
    std::int64_t lastRelease = -1;
    int delivered = 0, garbage = 0, turnsApplied = 0, autoTurns = 0, manualTurns = 0, autoFails = 0, ceilingMoves = 0;
    int deepens = 0, holds = 0, releases = 0;
    std::map<std::string, int> refusalsSeen;
    const int target = 5000;
    int iterations = 0;
    int sinceReplace = 0;
    double ceilingNow = -24.0;

    while (delivered < target && iterations < 40000 && failure.empty())
    {
        ++iterations;
        // --- the world moves: the clock jumps, the tap stays live, a tone comes and goes ------------------------
        // Step the clock: mostly just past the 2-minute call gap (bursts that fill the 10-minute window), sometimes
        // minutes, sometimes an hour (windows and gaps expire).
        {
            const int stepKind = rnd (10);
            const std::int64_t step = stepKind < 5 ? 121 * kSec + (std::int64_t) (rng() % (30 * kSec))
                                    : stepKind < 8 ? 121 * kSec + (std::int64_t) (rng() % (600 * kSec))
                                    : stepKind < 9 ? 20 * kSec + (std::int64_t) (rng() % (90 * kSec))
                                                   : 3000 * kSec + (std::int64_t) (rng() % (900 * kSec));
            r.skip ((double) step);
        }
        if (iterations % 25 == 0)   // the slider ceiling moves mid-run (new notches get it; old ones keep theirs)
        {
            const double ceilings[3] = { -12.0, -18.0, -24.0 };
            ceilingNow = ceilings[rnd (3)];
            r.controller.setNotchDefaults (30.0, ceilingNow);
            ++ceilingMoves;
        }
        toneOn = rnd (3) == 0;
        for (int b = 0; b < 5; ++b)
            r.pump (toneOn ? tone.hop() : r.noise.hop());

        if (++sinceReplace >= 40)
        {
            sinceReplace = 0;
            replaceAll();
            r.alignClock();
        }

        // --- what each notch looks like now ----------------------------------------------------------------------
        struct N { int index; std::uint32_t nid; double hz, depth, rung; bool live; };
        std::vector<N> ns;
        for (int i = 0; i < 8; ++i)
        {
            N n { i, r.nidAt (0, i), freqs[i], 0.0, 0.0, false };
            n.live = n.nid != 0;
            if (n.live)
            {
                n.depth = r.depth (i);
                n.rung = r.rungFor (i);
            }
            ns.push_back (n);
        }

        // --- an adversarial but (mostly) well-typed turn ------------------------------------------------------------
        juce::StringArray acts;
        const int kind = rnd (7);
        const auto pickN = [&] () -> N& { return ns[(std::size_t) rnd (8)]; };
        const auto goodDeepen = [&] (const N& n) { return deepenJson ((juce::int64) n.nid, n.hz, n.rung == 0.0 ? n.depth - 6.0 : n.rung); };
        bool isGarbage = false;
        switch (kind)
        {
            case 0:   // always the deepest ALLOWED step on as many notches as there are
                for (const auto& n : ns)
                    if (n.live && acts.size() < kMaxAiActions)
                        acts.add (goodDeepen (n));
                break;
            case 1:   // alternating deepen / release on ONE notch
            {
                const auto& n = pickN();
                for (int k = 0; k < 3; ++k)
                {
                    acts.add (goodDeepen (n));
                    acts.add (releaseJson ((juce::int64) n.nid, n.hz));
                }
                break;
            }
            case 2:   // flooding: 8 random actions
                for (int k = 0; k < kMaxAiActions; ++k)
                {
                    const auto& n = pickN();
                    const int t = rnd (3);
                    acts.add (t == 0 ? goodDeepen (n) : t == 1 ? holdJson ((juce::int64) n.nid, n.hz, 30 + rnd (571))
                                                              : releaseJson ((juce::int64) n.nid, n.hz));
                }
                break;
            case 3:   // holds everywhere
                for (const auto& n : ns)
                    if (acts.size() < kMaxAiActions)
                        acts.add (holdJson ((juce::int64) n.nid, n.hz));
                break;
            case 4:   // wrong everything: targets, frequencies, nids, the Manual notch, nid 0
            {
                const auto& n = pickN();
                acts.add (deepenJson ((juce::int64) n.nid, n.hz, n.rung - 6.0));
                acts.add (deepenJson ((juce::int64) n.nid, n.hz + 400.0, n.rung));
                acts.add (deepenJson (987654, n.hz, n.rung));
                acts.add (deepenJson (0, n.hz, n.rung));
                acts.add (holdJson ((juce::int64) r.nidAt (0, 9), 9000.0));
                acts.add (deepenJson ((juce::int64) r.nidAt (0, 9), 9000.0, -18.0));
                acts.add (releaseJson ((juce::int64) r.nidAt (0, 9), 9000.0));
                break;
            }
            case 5:   // garbage
                isGarbage = true;
                break;
            default:  // a mixed bag with the current legal rung
                for (int k = 0; k < 4; ++k)
                {
                    const auto& n = pickN();
                    acts.add (rnd (2) == 0 ? goodDeepen (n) : holdJson ((juce::int64) n.nid, n.hz));
                }
                break;
        }

        if (r.sup->consecutiveFailuresForTest() >= 2)
            isGarbage = false;   // a third failed AUTOMATIC call in a row is the sticky breaker (its own test): lift it
        const bool automatic = r.sup->consecutiveFailuresForTest() >= 2 || rnd (2) == 0;
        const auto before = r.launcher->requests.size();
        if (automatic)
            for (int k = 0; k < 3; ++k)   // the third placement at one frequency in 10 minutes is the recurring_bin trigger
                r.sup->notePlacement (0, 0, (float) freqs[rnd (8)], r.supNow());
        else
            r.sup->requestManualCall();
        r.sup->tick();
        if (r.launcher->requests.size() == before)
            continue;   // the 12/hour cap or the gap held this one back: the clock keeps moving
        ++(automatic ? autoTurns : manualTurns);
        const auto gen = r.sup->generation();
        const auto ledgerBefore = r.sup->aiLedger().size();
        if (isGarbage)
        {
            ++garbage;
            const int g = rnd (5);
            juce::String text = g == 0 ? "not json at all" : g == 1 ? "{\"supervise\": true, \"generation\": " + juce::String ((int) gen) + ", \"actions\": \"x\"}"
                              : g == 2 ? output (gen + 5, "") : g == 3 ? "{\"actions\": []}" : "[]";
            r.launcher->deliver (okResult (text));
            if (automatic)
                ++autoFails;
        }
        else
        {
            juce::String joined;
            for (int k = 0; k < acts.size(); ++k)
                joined += (k > 0 ? "," : "") + acts[k];
            r.launcher->deliver (okResult (output (gen, joined)));
            if (automatic)
                autoFails = 0;
        }
        ++delivered;
        if (r.sup->requestedMode() != AiMode::Act)
        {
            fail ("Act ended during the fuzz without a breaker being asked for (iteration " + std::to_string (iterations) + ", cause "
                 + (r.sup->lastDemotion() ? aiDemotionName (*r.sup->lastDemotion()) : "none") + ", autoFails " + std::to_string (autoFails)
                 + ", failures " + std::to_string (r.sup->consecutiveFailuresForTest()) + ", kind " + std::to_string (kind) + ", automatic "
                 + std::to_string (automatic) + ", garbage " + std::to_string (isGarbage) + ", calls " + [&] { std::string o; for (const auto& v : r.events_of ("ai_call")) o += v["status"].toString().toStdString() + "/" + v["trigger"].toString().toStdString() + " "; return o; }() + ")");
            break;
        }

        // --- the invariants -----------------------------------------------------------------------------------------
        const auto now = r.supNow();
        const auto& ledger = r.sup->aiLedger();
        for (const auto& e : ledger)
            if (e.source == AiApplySource::Autonomous && seenEntries.insert (e.id).second)
            {
                const Rec a { e.appliedMs, e.index, e.localNid, e.proposal.tool, e.generation };
                if (e.proposal.tool == Tool::Deepen)
                {
                    ++deepens;
                    if (! (e.toDb < e.fromDb)) fail ("an autonomous deepen that is not deeper");
                    if (e.fromDb - e.toDb > 6.001) fail ("an autonomous deepen of more than one rung");
                    if (e.toDb > 0.0) fail ("an autonomous deepen above 0 dB");
                    if (e.toDb < -24.001) fail ("an autonomous deepen past the slider ceiling");
                    if (++perGenDeepen[a.gen] > kAiMaxDeepensPerTurn) fail ("3 autonomous deepens in one turn");
                    if (e.toDb < r.controller.ceilingDbForTest (0, e.index) - 0.001)
                        fail ("an autonomous deepen past the notch's own ceiling");
                    const auto it = lastDeepenOnIndex.find (a.index);
                    if (it != lastDeepenOnIndex.end() && a.ms - it->second < kAiDeepenGapPerNotchMs)
                        fail ("a notch place was deepened twice by the AI inside 5 minutes (re-placing must not reset it)");
                    lastDeepenOnIndex[a.index] = a.ms;
                }
                if (e.proposal.tool == Tool::Hold)
                {
                    ++holds;
                    if (++perGenHold[a.gen] > kAiMaxHoldsPerTurn) fail ("3 autonomous holds in one turn");
                    auto& times = holdTimesOnIndex[a.index];
                    times.push_back (a.ms);
                    while (! times.empty() && a.ms - times.front() >= kAiHoldWindowMs)
                        times.pop_front();
                    if ((int) times.size() > kAiMaxHoldsPerNotchPerWindow)
                        fail ("a notch place was held more than twice in 60 minutes");
                }
                if (e.proposal.tool == Tool::Release)
                {
                    ++releases;
                    if (++perGenRelease[a.gen] > kAiMaxReleasesPerTurn) fail ("3 autonomous releases in one turn");
                    if (lastRelease >= 0 && a.ms - lastRelease < kAiMinReleaseGapMs) fail ("two releases inside 120 s");
                    lastRelease = a.ms;
                }
                if (++perGenNotch[{ a.gen, a.nid }] > kAiMaxActionsPerNotchPerTurn)
                    fail ("two autonomous actions on one notch in one turn");
                // rolling window over EVERY autonomous action, undone or not
                window.push_back (a.ms);
                while (! window.empty() && a.ms - window.front() >= kAiAutonomousWindowMs)
                    window.pop_front();
                if ((int) window.size() > kAiMaxAutonomousPerWindow)
                    fail ("more than 6 autonomous actions in 10 minutes: " + std::to_string (window.size()));
                const auto u = undoneAt.find (a.index);
                if (u != undoneAt.end() && a.ms >= u->second && a.ms - u->second < kAiUndoOffLimitsMs)
                    fail ("an autonomous action on a notch place within 10 minutes of the operator's undo");
            }
        if (ledger.size() > ledgerBefore)
            ++turnsApplied;

        // the Manual notch is never the AI's, and the frequency / Q of every notch never move
        for (const auto& e : ledger)
            if (e.source == AiApplySource::Autonomous && e.proposal.expectHz > 8000.0f)
                fail ("the AI acted on the Manual notch");
        NotchController::SnapshotBuffer snap {};
        r.controller.copySnapshot (snap);
        for (std::uint32_t i = 0; i < snap.notchCount; ++i)
        {
            const auto& n = snap.notches[i];
            if (n.depthDB > 0.0f || n.depthDB < -24.001f) fail ("a notch outside [-24, 0] dB");
            const auto it = hzQ.find (n.nid);
            if (it == hzQ.end())
                hzQ[n.nid] = { n.frequency, n.Q };
            else if (it->second.first != n.frequency || it->second.second != n.Q)
                fail ("a notch's frequency or Q moved");
        }
        for (const auto& v : r.logs)
            if (v["ev"].toString() == "ai_decision" && v["decision"].toString() == "refused")
                ++refusalsSeen[v["refusal"].toString().toStdString()];
        r.logs.clear();

        // --- a person: undo ONE autonomous entry now and then (never enough to trip the breaker) -------------------------
        if (rnd (4) == 0)
        {
            int recent = 0;
            for (const auto t : undoTimes)
                if (now - t < kAiUndoBreakerWindowMs)
                    ++recent;
            if (recent < kAiUndoBreakerCount - 1)
                for (auto it = ledger.rbegin(); it != ledger.rend(); ++it)
                    if (it->source == AiApplySource::Autonomous && it->state == AiEntryState::Applied)
                    {
                        if (r.sup->undoAiEntry (it->id).undone)
                        {
                            undoTimes.push_back (now);
                            undoneAt[it->index] = now;
                        }
                        break;
                    }
        }
    }

    std::cout << "[ llmact fuzz ] turns " << delivered << " (garbage " << garbage << ", with an apply " << turnsApplied
              << ") autonomous deepens " << deepens << " holds " << holds << " releases " << releases
              << " refusals: too_many_deepens " << refusalsSeen["too_many_deepens_in_turn"] << " too_many_holds "
              << refusalsSeen["too_many_holds_in_turn"] << " notch_acted " << refusalsSeen["notch_acted_this_turn"]
              << " rolling " << refusalsSeen["rolling_limit_reached"] << " deepen_too_soon "
              << refusalsSeen["notch_deepen_too_soon"] << " off_limits " << refusalsSeen["notch_off_limits"]
              << " hold_budget " << refusalsSeen["notch_hold_budget_spent"] << " | automatic turns " << autoTurns
              << " manual " << manualTurns << " ceiling moves " << ceilingMoves << "\n";
    EXPECT_TRUE (failure.empty()) << failure;
    EXPECT_GE (delivered, 2000) << "the fuzz must reach thousands of turns, not stop early";
    // Teeth: it reached every kind of apply, and each new limit actually bit.
    EXPECT_GT (deepens, 30);
    EXPECT_GT (holds, 30);
    EXPECT_GE (releases, 3);
    EXPECT_GT (garbage, 100);
    EXPECT_GT (refusalsSeen["too_many_deepens_in_turn"] + refusalsSeen["notch_acted_this_turn"], 0);
    EXPECT_GT (refusalsSeen["rolling_limit_reached"], 0);
    EXPECT_GT (refusalsSeen["notch_deepen_too_soon"], 0);
    EXPECT_GT (refusalsSeen["too_many_holds_in_turn"], 0);

    // The finish: a person rejecting the AI three times in ten minutes ends Act, and then NOTHING is applied by itself.
    if (failure.empty())
    {
        ActRig& rr = r;
        const auto before = rr.autonomousEntries();
        // Make sure there are three entries to take back, fresh.
        rr.skip (61 * 60 * kSec);   // past every window, including the 60-minute hold budget
        replaceAll();
        rr.alignClock();
        std::vector<std::uint32_t> ids;
        for (int i = 0; i < 3; ++i)
        {
            const auto id = rr.show (ActRig::holdP (rr.nidAt (0, i), freqs[i]), (std::uint32_t) (9000 + i));
            const auto out = rr.autonomous (id);
            if (out.applied)
                ids.push_back (out.entryId);
        }
        EXPECT_EQ (ids.size(), 3u);
        for (const auto id : ids)
            (void) rr.sup->undoAiEntry (id);
        EXPECT_EQ (rr.sup->requestedMode(), AiMode::Suggest);
        EXPECT_TRUE (rr.sup->actLocked());
        const auto afterDemotion = rr.autonomousEntries();
        EXPECT_GE (afterDemotion, before);
        rr.turn (holdJson ((juce::int64) rr.nidAt (0, 5), freqs[5]), 3700 * kSec);
        EXPECT_EQ (rr.autonomousEntries(), afterDemotion) << "after the breaker nothing is applied by itself";
    }
}

// ===========================================================================
// 10. The app: the gates that live outside the supervisor.
// ===========================================================================

namespace
{
void clickSegment (juce::Button& b)
{
    b.setToggleState (true, juce::dontSendNotification);
    if (b.onClick != nullptr)
        b.onClick();
}

bool anyControllerArmed (MainComponent& app)
{
    for (int slot = 0; slot < kMaxSlots; ++slot)
        if (app.getControllerForTest (slot).networkActs())
            return true;
    return false;
}
} // namespace

TEST (LlmAct, ActLoadsAsSuggest)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                         .getChildFile ("llmact-settings-" + juce::String (juce::Random::getSystemRandom().nextInt64()));
    ASSERT_TRUE (dir.createDirectory());
    const auto file = dir.getChildFile ("settings.json");
    {
        AppSettings s;
        s.aiMode = AiMode::Act;
        ASSERT_TRUE (az::host::saveHostSettings (file, appSettingsToHost (s)));
    }
    MainComponent app;
    app.enableSettings (file);
    EXPECT_EQ (app.aiMode(), AiMode::Suggest) << "D2: a stored Act is never restored";
    EXPECT_EQ (app.aiSupervisor().requestedMode(), AiMode::Suggest);
    EXPECT_EQ (app.getCopilotPanelForTest().aiMode(), AiMode::Suggest);
    EXPECT_EQ (app.getCopilotPanelForTest().getModeSwitchForTest().getSelectedIndex(), 2);
    EXPECT_FALSE (app.aiSupervisor().actLocked()) << "restoring is not a breaker: the operator may still choose Act";

    // And a demotion is written back as Suggest (the file never keeps asking for Act).
    app.setAiUsableForTest (true);
    app.requestMode (AudioEngine::Mode::Auto);
    app.setAiMode (AiMode::Act);
    EXPECT_EQ (app.aiMode(), AiMode::Act);
    app.requestMode (AudioEngine::Mode::Bypass);   // a real engine-mode change: situational, not sticky (D20)
    EXPECT_EQ (app.aiMode(), AiMode::Suggest);
    EXPECT_FALSE (app.aiSupervisor().actLocked());
    const auto back = az::host::loadHostSettings (file);
    EXPECT_EQ (back.settings.product["ai_mode"].toString(), "suggest");
    dir.deleteRecursively();
}

TEST (LlmAct, RequiresKeyAndConsent)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    MainComponent app;
    auto& panel = app.getCopilotPanelForTest();
    auto& act = panel.getModeSwitchForTest().getSegmentForTest (3);

    // Without a stored key and consent (copilotUsable() is false in a fresh app): greyed, with its fixed reason, and refused.
    app.tickAiForTest();
    EXPECT_FALSE (act.isEnabled());
    EXPECT_EQ (panel.getActNoteTextForTest(), gui::CopilotPanel::actNoteText());
    app.setAiMode (AiMode::Act);
    EXPECT_NE (app.aiMode(), AiMode::Act) << "the gate is in the app, not only in the segment";
    EXPECT_NE (app.aiSupervisor().requestedMode(), AiMode::Act);
    EXPECT_FALSE (panel.isActConfirmPendingForTest());
    clickSegment (act);
    EXPECT_FALSE (panel.isActConfirmPendingForTest()) << "a disabled segment cannot even open the confirmation";

    // With both but the engine still in BYPASS (it STARTS there): greyed with its own fixed reason, refused up
    // front -- and refusing is not a demotion, so nothing is locked.
    app.setAiUsableForTest (true);
    app.tickAiForTest();
    EXPECT_FALSE (act.isEnabled());
    EXPECT_EQ (panel.getActNoteTextForTest(), gui::CopilotPanel::actBlockText (gui::CopilotPanel::ActBlock::NeedsAuto));
    app.setAiMode (AiMode::Act);
    EXPECT_NE (app.aiMode(), AiMode::Act);
    EXPECT_FALSE (app.aiSupervisor().actLocked()) << "choosing Act in BYPASS must never lock the session";
    EXPECT_FALSE (app.aiSupervisor().lastDemotion().has_value());

    // AUTO: selectable. The note goes away.
    app.requestMode (AudioEngine::Mode::Auto);
    app.tickAiForTest();
    EXPECT_TRUE (act.isEnabled());
    EXPECT_TRUE (panel.getActNoteTextForTest().isEmpty());
    app.setAiMode (AiMode::Act);
    EXPECT_EQ (app.aiMode(), AiMode::Act);
    EXPECT_EQ (app.aiSupervisor().effectiveLlmMode(), AiMode::Act);
    EXPECT_EQ (panel.getModeSwitchForTest().getSelectedIndex(), 3) << "TU LAI is lit plainly while active";

    // The key or the consent goes while it is on: Act ends, with the cause on screen.
    app.setAiUsableForTest (false);
    app.tickAiForTest();
    EXPECT_EQ (app.aiMode(), AiMode::Suggest);
    EXPECT_FALSE (app.aiSupervisor().actLocked()) << "D20: losing the key is situational";
    ASSERT_TRUE (app.aiSupervisor().lastDemotion().has_value());
    EXPECT_EQ (*app.aiSupervisor().lastDemotion(), AiDemotion::CredentialsLost);
    EXPECT_EQ (panel.getActNoteTextForTest(), gui::CopilotPanel::actNoteText()) << "what is missing NOW is the reason shown";
    EXPECT_FALSE (act.isEnabled());
    // Nothing re-arms by itself when the key comes back ...
    app.setAiUsableForTest (true);
    app.tickAiForTest();
    EXPECT_EQ (app.aiMode(), AiMode::Suggest);
    EXPECT_EQ (panel.getActNoteTextForTest(), gui::CopilotPanel::demotionText (AiDemotion::CredentialsLost))
        << "with nothing missing, the notice says what ended it and that it can be switched back on";
    EXPECT_TRUE (act.isEnabled()) << "... but the operator may choose it again (through the confirm step)";
    clickSegment (act);
    EXPECT_TRUE (panel.isActConfirmPendingForTest());
    panel.getActConfirmButtonForTest().onClick();
    EXPECT_EQ (app.aiMode(), AiMode::Act);
}

TEST (LlmAct, ConfirmStepRequiredAndCancellable)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    {   // the panel alone
        gui::CopilotPanel panel;
        panel.setAiMode (AiMode::Suggest);
        std::vector<AiMode> picked;
        panel.onAiModeSelected = [&] (AiMode m) { picked.push_back (m); };
        auto& act = panel.getModeSwitchForTest().getSegmentForTest (3);

        EXPECT_FALSE (act.isEnabled());
        clickSegment (act);
        EXPECT_FALSE (panel.isActConfirmPendingForTest());
        EXPECT_TRUE (picked.empty());

        panel.setActAvailability (true, std::nullopt);
        EXPECT_TRUE (act.isEnabled());
        clickSegment (act);
        EXPECT_TRUE (panel.isActConfirmPendingForTest()) << "selecting TU LAI asks first";
        EXPECT_TRUE (picked.empty()) << "and changes nothing yet";
        EXPECT_EQ (panel.aiMode(), AiMode::Suggest);
        EXPECT_EQ (panel.getModeSwitchForTest().getSelectedIndex(), 2) << "the lit segment is still the real mode";
        EXPECT_EQ (panel.getExplainerTextForTest(), gui::CopilotPanel::actConfirmText());
        EXPECT_TRUE (panel.getActConfirmButtonForTest().isVisible());
        EXPECT_TRUE (panel.getActCancelButtonForTest().isVisible());
        EXPECT_EQ (panel.getActConfirmButtonForTest().getButtonText(), gui::CopilotPanel::actConfirmLabel());

        // Cancel.
        panel.getActCancelButtonForTest().onClick();
        EXPECT_FALSE (panel.isActConfirmPendingForTest());
        EXPECT_TRUE (picked.empty());
        EXPECT_FALSE (panel.getActConfirmButtonForTest().isVisible());
        EXPECT_NE (panel.getExplainerTextForTest(), gui::CopilotPanel::actConfirmText());

        // Pick another mode while it is pending: the question goes away, the other pick is honoured.
        clickSegment (act);
        EXPECT_TRUE (panel.isActConfirmPendingForTest());
        clickSegment (panel.getModeSwitchForTest().getSegmentForTest (1));
        EXPECT_FALSE (panel.isActConfirmPendingForTest());
        ASSERT_EQ (picked.size(), 1u);
        EXPECT_EQ (picked[0], AiMode::Shadow);

        // The precondition disappears under a pending confirmation: it cannot be answered any more.
        clickSegment (act);
        EXPECT_TRUE (panel.isActConfirmPendingForTest());
        panel.setActAvailability (false, std::nullopt);
        EXPECT_FALSE (panel.isActConfirmPendingForTest());
        panel.getActConfirmButtonForTest().onClick();   // a stale click does nothing
        EXPECT_EQ (picked.size(), 1u);
        EXPECT_NE (panel.aiMode(), AiMode::Act);

        // Confirm.
        panel.setActAvailability (true, std::nullopt);
        clickSegment (act);
        panel.getActConfirmButtonForTest().onClick();
        EXPECT_FALSE (panel.isActConfirmPendingForTest());
        ASSERT_EQ (picked.size(), 2u);
        EXPECT_EQ (picked[1], AiMode::Act);
        EXPECT_EQ (panel.aiMode(), AiMode::Act);
        EXPECT_EQ (panel.getModeSwitchForTest().getSelectedIndex(), 3);
        EXPECT_EQ (panel.getExplainerTextForTest(), gui::CopilotPanel::explainerFor (AiMode::Act));
    }
    {   // through the app
        MainComponent app;
        app.setAiUsableForTest (true);
        app.requestMode (AudioEngine::Mode::Auto);
        app.tickAiForTest();
        auto& panel = app.getCopilotPanelForTest();
        app.setAiMode (AiMode::Suggest);
        clickSegment (panel.getModeSwitchForTest().getSegmentForTest (3));
        EXPECT_NE (app.aiMode(), AiMode::Act) << "nothing happens until the operator confirms";
        panel.getActCancelButtonForTest().onClick();
        EXPECT_NE (app.aiMode(), AiMode::Act);
        clickSegment (panel.getModeSwitchForTest().getSegmentForTest (3));
        panel.getActConfirmButtonForTest().onClick();
        EXPECT_EQ (app.aiMode(), AiMode::Act);
        EXPECT_EQ (app.aiSupervisor().effectiveLlmMode(), AiMode::Act);
    }
}

TEST (LlmAct, ShippedModelStillLeavesNetworkDisarmed)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    MainComponent app;
    app.setAiUsableForTest (true);
    app.requestMode (AudioEngine::Mode::Auto);
    EXPECT_EQ (app.networkAuthorityForTest(), CandidateClassifier::Authority::Shadow);
    app.setAiMode (AiMode::Act);
    ASSERT_EQ (app.aiMode(), AiMode::Act);
    EXPECT_EQ (app.aiSupervisor().effectiveLlmMode(), AiMode::Act) << "the LLM really is in Act";
    EXPECT_EQ (app.aiSupervisor().effectiveNetworkMode(), AiMode::Shadow) << "the network is not";
    EXPECT_EQ (app.networkCeilingForTest(), AiMode::Shadow);
    app.tickAiForTest();
    EXPECT_FALSE (anyControllerArmed (app)) << "unlocking TU LAI for the LLM must not arm the network";
}

TEST (LlmAct, TheDumbModeLabelAppearsOnlyWhileActIsEffective)
{
    gui::DumbInputs in;
    EXPECT_TRUE (gui::dumbStatusFor (in).aiLabel.isEmpty());
    in.aiActing = true;
    const auto label = gui::dumbStatusFor (in).aiLabel;
    EXPECT_EQ (label, juce::String::fromUTF8 ("AI T\xe1\xbb\xb0 L\xc3\x81I"));
    EXPECT_FALSE (label.containsChar ((juce::juce_wchar) 0x00c3));

    const juce::ScopedJuceInitialiser_GUI juceInit;
    MainComponent app;
    EXPECT_TRUE (app.dumbInputsForTest().aiActing == false);
    app.setAiUsableForTest (true);
    app.requestMode (AudioEngine::Mode::Auto);
    app.setAiMode (AiMode::Act);
    EXPECT_TRUE (app.dumbInputsForTest().aiActing);
    app.setAiMode (AiMode::Suggest);
    EXPECT_FALSE (app.dumbInputsForTest().aiActing);
}

TEST (LlmAct, TheLedgerSaysWhoDidIt)
{
    AiLedgerEntry mine;
    mine.source = AiApplySource::Autonomous;
    AiLedgerEntry yours;
    yours.source = AiApplySource::HumanClick;
    EXPECT_EQ (gui::CopilotPanel::entryActorTag (mine), "AI");
    EXPECT_EQ (gui::CopilotPanel::entryActorTag (yours), juce::String::fromUTF8 ("B\xe1\xba\xa0N"));
    EXPECT_NE (gui::CopilotPanel::entryActorTag (mine), gui::CopilotPanel::entryActorTag (yours)) << "text, not colour";
}

//==============================================================================
// The Act-mode state file: the sidecar's Python test loads the SAME fixture, so the two sides cannot drift.
namespace
{
bool sameTree (const juce::var& a, const juce::var& b, juce::String& why, const juce::String& path = "$")
{
    const auto isNum = [] (const juce::var& v) { return v.isInt() || v.isInt64() || v.isDouble(); };
    if (isNum (a) && isNum (b))
    {
        if (std::abs ((double) a - (double) b) <= 1.0e-9) return true;
        why = path + ": " + a.toString() + " != " + b.toString();
        return false;
    }
    if (a.isVoid() && b.isVoid()) return true;
    if (a.isString() && b.isString()) { if (a.toString() == b.toString()) return true; why = path + ": " + a.toString(); return false; }
    if (const auto* x = a.getArray())
    {
        const auto* y = b.getArray();
        if (y == nullptr || x->size() != y->size()) { why = path + ": array size"; return false; }
        for (int i = 0; i < x->size(); ++i)
            if (! sameTree ((*x)[i], (*y)[i], why, path + "[" + juce::String (i) + "]")) return false;
        return true;
    }
    if (const auto* x = a.getDynamicObject())
    {
        const auto* y = b.getDynamicObject();
        if (y == nullptr || x->getProperties().size() != y->getProperties().size()) { why = path + ": key set"; return false; }
        for (const auto& p : x->getProperties())
        {
            if (! y->hasProperty (p.name)) { why = path + "." + p.name.toString() + " missing"; return false; }
            if (! sameTree (p.value, y->getProperty (p.name), why, path + "." + p.name.toString())) return false;
        }
        return true;
    }
    why = path + ": type differs";
    return false;
}
} // namespace

TEST (LlmAct, ProductionWriterReproducesTheActModeFixtureAndSuggestStaysUnchanged)
{
    const auto dir = juce::File (__FILE__).getParentDirectory().getChildFile ("fixtures");
    const auto act = juce::JSON::parse (dir.getChildFile ("ai-state-schema2-act.json").loadFileAsString());
    ASSERT_TRUE (act.isObject());

    const auto at = [] (std::uint32_t nid, int lane, int index, double hz, double depth, double ceiling)
    {
        AiStateNotch n;
        n.nid = nid; n.lane = lane; n.index = index; n.hz = (float) hz; n.q = 30.0f;
        n.depthDb = (float) depth; n.ceilingDb = (float) ceiling; n.seenS = 42.0;
        return n;
    };
    AiStateSnapshot st;
    st.sampleRate = 48000.0;
    st.binHz = 48000.0 / 2048.0;
    AiStateSlot s0;
    s0.slot = 0; s0.ringRisk = AiRingRisk::Low; s0.hasRingRiskScore = true; s0.ringRiskScore = 0.2f;
    s0.notches = { at (1, 0, 0, 1000.0, -6.0, -18.0), at (2, 0, 1, 2000.0, -18.0, -18.0), at (3, 1, 0, 500.0, -9.5, -24.0) };
    AiStateSlot s1;
    s1.slot = 1; s1.ringRisk = AiRingRisk::Rising; s1.hasRingRiskScore = true; s1.ringRiskScore = 0.65f;
    s1.notches = { at (1, 0, 0, 3000.0, -12.0, -24.0) };
    st.slots = { s0, s1 };

    AiAutonomyView view;
    view.appliedInWindow = 3;
    view.deepenLockedS[1] = 120;
    view.offLimitsS[3] = 300;
    view.holdsUsed[2] = kAiMaxHoldsPerNotchPerWindow;
    const auto produced = juce::JSON::parse (AiSupervisor::buildStateJson (st, 7, AiMode::Act, AiTrigger::RecurringBin, &view));
    juce::String why;
    EXPECT_TRUE (sameTree (produced, act, why)) << why;
    EXPECT_TRUE (sameTree (act, produced, why)) << why;

    // Below Act the file is the L3b file, byte for byte, even when a view is supplied.
    const auto suggest = AiSupervisor::buildStateJson (st, 7, AiMode::Suggest, AiTrigger::RecurringBin, &view);
    EXPECT_EQ (suggest, AiSupervisor::buildStateJson (st, 7, AiMode::Suggest, AiTrigger::RecurringBin, nullptr));
    EXPECT_FALSE (suggest.contains ("limits"));
    EXPECT_FALSE (suggest.contains ("off_limits_s"));
}

//==============================================================================
// D20 fix round.
//==============================================================================

TEST (LlmAct, HoldBudgetPerNotchPerHourAndItIsKeyedByPlace)
{
    ActRig r;
    eightNotches (r);
    std::int64_t firstAt = 0;
    // Two autonomous holds of the same notch; each is cancelled by hand on the controller (a live hold would refuse the next).
    for (int i = 0; i < 2; ++i)
    {
        const auto nid = r.nidAt (0, 0);
        const auto out = r.autonomous (r.show (ActRig::holdP (nid, kHz[0]), (std::uint32_t) (100 + i)));
        ASSERT_TRUE (out.applied) << i;
        if (i == 0)
            firstAt = r.sup->aiLedger().back().appliedMs;
        ASSERT_TRUE (r.controller.cancelHold (nid).ok());
        r.skip (130 * kSec);
        r.pumpQuiet();
    }
    const auto third = r.show (ActRig::holdP (r.nidAt (0, 0), kHz[0]), 102);
    EXPECT_EQ (r.autonomous (third).refusal, AiRefusal::NotchHoldBudgetSpent);
    // Another notch is untouched, and a human click is not subject to it.
    EXPECT_TRUE (r.autonomous (r.show (ActRig::holdP (r.nidAt (0, 1), kHz[1]), 103)).applied);
    EXPECT_TRUE (r.sup->applyShownProposal (r.show (ActRig::holdP (r.nidAt (0, 0), kHz[0]), 104)).applied)
        << "a person may hold it";
    ASSERT_TRUE (r.controller.cancelHold (r.nidAt (0, 0)).ok());

    // The notch goes away and the detector re-places it at the same bin: the budget is the PLACE's.
    r.controller.clearNotch (0, 0);
    r.pumpQuiet (2);
    const auto fresh = r.place (0, kHz[0] + 5.0, -6.0);
    ASSERT_NE (fresh, 0u);
    EXPECT_EQ (r.autonomous (r.show (ActRig::holdP (fresh, kHz[0] + 5.0), 105)).refusal, AiRefusal::NotchHoldBudgetSpent);

    // The model is told: holds_left 0 on that notch (the next call's state file).
    r.turn ("", 121 * kSec);
    bool told = false;
    const auto stateDoc = r.lastStateFile();
    for (const auto& n : *(*stateDoc["slots"].getArray())[0]["notches"].getArray())
        if ((juce::int64) n["nid"] == (juce::int64) fresh)
            told = (int) n["holds_left"] == 0;
    EXPECT_TRUE (told);
    EXPECT_EQ ((int) stateDoc["limits"]["max_holds_per_notch_per_window"], kAiMaxHoldsPerNotchPerWindow);
    EXPECT_EQ ((int) stateDoc["limits"]["hold_window_s"], (int) (kAiHoldWindowMs / 1000));
    EXPECT_EQ ((int) stateDoc["limits"]["undo_breaker_count"], kAiUndoBreakerCount);
    EXPECT_EQ ((int) stateDoc["limits"]["undo_breaker_window_s"], (int) (kAiUndoBreakerWindowMs / 1000));

    // The boundary: one ms before the first hold is an hour old, still refused; at exactly an hour one is free again.
    const auto again = r.show (ActRig::holdP (fresh, kHz[0] + 5.0), 106);
    r.skipTo (firstAt + kAiHoldWindowMs - 1);
    EXPECT_EQ (r.autonomous (again).refusal, AiRefusal::NotchHoldBudgetSpent);
    r.skipTo (firstAt + kAiHoldWindowMs);
    EXPECT_TRUE (r.autonomous (again).applied) << "the oldest hold has aged out of the 60 minutes";
}

TEST (LlmAct, TheOperatorsNoAndTheDeepenGapFollowTheNotchPlaceNotItsNid)
{
    {   // the operator undid an autonomous deepen; the notch is cleared and re-placed at the same bin
        ActRig r;
        eightNotches (r);
        const auto n0 = r.nidAt (0, 0);
        r.turn (deepenJson (n0, kHz[0], r.rungFor (0)));
        ASSERT_EQ (r.autonomousEntries(), 1);
        r.pumpQuiet (2);
        r.skip (10 * kSec);
        ASSERT_TRUE (r.sup->undoAiEntry (r.sup->aiLedger()[0].id).undone);
        r.controller.clearNotch (0, 0);
        r.pumpQuiet (2);
        const auto fresh = r.place (0, kHz[0] + 5.0, -6.0);   // same lane, one bin away at most: the same place
        ASSERT_NE (fresh, 0u);
        ASSERT_NE (fresh, n0);
        EXPECT_EQ (r.autonomous (r.show (ActRig::deepenP (fresh, kHz[0] + 5.0, r.rungFor (0)), 200)).refusal,
                   AiRefusal::NotchOffLimits) << "the operator's 10-minute no survives a re-placement";
        EXPECT_EQ (r.autonomous (r.show (ActRig::holdP (fresh, kHz[0] + 5.0), 201)).refusal, AiRefusal::NotchOffLimits);
        // a place two bins away is a different notch
        const auto far = r.place (1, kHz[0] + 3.0 * 23.4375, -6.0);
        EXPECT_TRUE (r.autonomous (r.show (ActRig::holdP (far, kHz[0] + 3.0 * 23.4375), 202)).applied)
            << "off-limits is per place, not per lane";
    }
    {   // the 5-minute deepen gap
        ActRig r;
        eightNotches (r);
        const auto n1 = r.nidAt (0, 1);
        r.turn (deepenJson (n1, kHz[1], r.rungFor (1)));
        ASSERT_EQ (r.autonomousEntries(), 1);
        r.pumpQuiet (2);
        r.controller.clearNotch (0, 1);
        r.pumpQuiet (2);
        const auto fresh = r.place (1, kHz[1], -6.0);
        ASSERT_NE (fresh, 0u);
        EXPECT_EQ (r.autonomous (r.show (ActRig::deepenP (fresh, kHz[1], r.rungFor (1)), 210)).refusal,
                   AiRefusal::NotchDeepenTooSoon) << "a fresh nid does not reset the 5-minute gap";
    }
}

// F2 / F5 (phase review). A linked stereo slot is one notch to the operator and one notch per lane to the
// controller: the AI's per-place limits are keyed by (slot, bin +-1) ignoring the lane, and stamped with the
// notch's LIVE frequency (never the model's expect_hz).
namespace
{
std::uint32_t placeOnLane (ActRig& r, int lane, int index, double hz, double depth = -6.0)
{
    EXPECT_TRUE (r.controller.setNotch (lane, index, hz, 30.0, depth, NotchController::Origin::Detector));
    r.pumpQuiet();
    return r.nidAt (lane, index);
}
double rungOnLane (ActRig& r, int lane, int index)
{
    const auto next = aiNextRungDb (r.controller.depthDbForTest (lane, index), r.controller.ceilingDbForTest (lane, index));
    return next ? *next : 0.0;
}
} // namespace

TEST (LlmAct, TheOperatorsNoOnTheLeftNotchAlsoCoversTheRightTwinOfALinkedPair)
{
    ActRig r;
    const auto left  = placeOnLane (r, 0, 0, 1000.0);
    const auto right = placeOnLane (r, 1, 0, 1000.0);
    ASSERT_NE (left, 0u);
    ASSERT_NE (right, 0u);
    r.alignClock();
    const auto out = r.autonomous (r.show (ActRig::deepenP (left, 1000.0, rungOnLane (r, 0, 0)), 300));
    ASSERT_TRUE (out.applied);
    r.pumpQuiet (2);
    r.skip (10 * kSec);
    ASSERT_TRUE (r.sup->undoAiEntry (out.entryId).undone);
    EXPECT_EQ (r.autonomous (r.show (ActRig::deepenP (right, 1000.0, rungOnLane (r, 1, 0)), 301)).refusal,
               AiRefusal::NotchOffLimits) << "the same frequency on the other lane is the same notch to the operator";
    EXPECT_EQ (r.autonomous (r.show (ActRig::holdP (right, 1000.0), 302)).refusal, AiRefusal::NotchOffLimits);
}

TEST (LlmAct, TheDeepenGapOfTheLeftNotchAlsoCoversTheRightTwin)
{
    ActRig r;
    const auto left  = placeOnLane (r, 0, 0, 1000.0);
    const auto right = placeOnLane (r, 1, 0, 1000.0);
    r.alignClock();
    ASSERT_TRUE (r.autonomous (r.show (ActRig::deepenP (left, 1000.0, rungOnLane (r, 0, 0)), 310)).applied);
    r.pumpQuiet (2);
    EXPECT_EQ (r.autonomous (r.show (ActRig::deepenP (right, 1000.0, rungOnLane (r, 1, 0)), 311)).refusal,
               AiRefusal::NotchDeepenTooSoon);
}

TEST (LlmAct, TheHoldBudgetOfTheLeftNotchAlsoCoversTheRightTwin)
{
    ActRig r;
    const auto left  = placeOnLane (r, 0, 0, 1000.0);
    const auto right = placeOnLane (r, 1, 0, 1000.0);
    r.alignClock();
    for (int i = 0; i < kAiMaxHoldsPerNotchPerWindow; ++i)
    {
        ASSERT_TRUE (r.autonomous (r.show (ActRig::holdP (left, 1000.0), (std::uint32_t) (320 + i))).applied) << i;
        ASSERT_TRUE (r.controller.cancelHold (left).ok());
        r.skip (130 * kSec);
        r.pumpQuiet();
    }
    EXPECT_EQ (r.autonomous (r.show (ActRig::holdP (right, 1000.0), 330)).refusal, AiRefusal::NotchHoldBudgetSpent);
}

TEST (LlmAct, PlaceStampsUseTheLiveNotchFrequencyNotTheModelsExpectHz)
{
    ActRig r;
    const auto nid = placeOnLane (r, 0, 0, 1000.0);
    r.alignClock();
    // The model names a frequency 21 Hz low (inside the one-bin tolerance): the notch is still the one at 1000 Hz.
    const auto out = r.autonomous (r.show (ActRig::deepenP (nid, 1000.0 - 21.0, rungOnLane (r, 0, 0)), 340));
    ASSERT_TRUE (out.applied);
    r.pumpQuiet (2);
    r.skip (10 * kSec);
    ASSERT_TRUE (r.sup->undoAiEntry (out.entryId).undone);
    r.controller.clearNotch (0, 0);
    r.pumpQuiet (2);
    const double bin = 48000.0 / 2048.0;
    const auto fresh = placeOnLane (r, 0, 0, 1000.0 + bin);   // one bin ABOVE the live frequency, two above the model's
    ASSERT_NE (fresh, 0u);
    EXPECT_EQ (r.autonomous (r.show (ActRig::deepenP (fresh, 1000.0 + bin, rungOnLane (r, 0, 0)), 341)).refusal,
               AiRefusal::NotchOffLimits) << "stamped with the live hz (1000), so one bin up is still the same place";
}

// F11 (phase review): a property test that CAN fail for F2 / F5. A linked stereo slot (the same frequency on both
// lanes, plus a neighbouring-bin pair and a far pair), expect_hz jittered +-0.9 bin, notches cleared and re-placed
// a bin away, and an ORACLE that never reads the ledger's own records: it keeps its own (place, time) history,
// where a place is the frequency the CONTROLLER reports for the notch at that moment, lane ignored, bin +-1.
// "Must refuse" is judged by the oracle alone; the ledger may only agree.
TEST (LlmAct, LinkedStereoPlaceLimitsPropertyAgainstAnIndependentOracle)
{
    ActRig r;
    r.sup->setSessionBudget (1'000'000);
    std::mt19937 rng { 20261205u };
    const auto rnd = [&] (int n) { return (int) (rng() % (std::uint32_t) n); };
    const double bin = 48000.0 / 2048.0;
    const double base[4] = { 1000.0, 1000.0 + bin, 2000.0, 2000.0 + 3.0 * bin };   // 0 and 1 are one place (a bin apart)

    const auto replace = [&] (int index, int lane, double hz)
    {
        EXPECT_TRUE (r.controller.setNotch (lane, index, hz, 30.0, -6.0, NotchController::Origin::Detector));
    };
    for (int i = 0; i < 4; ++i)
        for (int lane = 0; lane < 2; ++lane)
            replace (i, lane, base[i]);
    r.pumpQuiet (2);
    r.alignClock();

    const auto liveHz = [&] (std::uint32_t nid) -> double
    {
        NotchController::SnapshotBuffer snap {};
        r.controller.copySnapshot (snap);
        for (std::uint32_t i = 0; i < snap.notchCount; ++i)
            if (snap.notches[i].nid == nid)
                return snap.notches[i].frequency;
        return -1.0;
    };
    const auto binOf = [&] (double hz) { return (long) std::llround (hz / bin); };
    const auto near = [] (long a, long b) { return std::labs (a - b) <= 1; };

    struct Rec { std::int64_t ms; long bin; int lane; };
    std::vector<Rec> deepens, holds, noes;   // noes: ms = until
    struct Mine { std::uint32_t entry; long bin; std::int64_t at; bool undone; };
    std::vector<Mine> mine;
    std::vector<std::int64_t> undoTimes;

    int applied = 0, undone = 0, crossLaneRefusals = 0, refusedByOracle = 0, nextGen = 1000;
    std::string failure;
    for (int it = 0; it < 900 && failure.empty(); ++it)
    {
        r.skip ((double) (20 * kSec + (std::int64_t) (rng() % (std::uint32_t) (900 * kSec))));
        r.pumpQuiet (2);
        const auto t = r.supNow();
        const int what = rnd (10);
        if (what < 7)
        {
            const int lane = rnd (2), index = rnd (4);
            const auto nid = r.nidAt (lane, index);
            if (nid == 0)
                continue;
            const double hz = liveHz (nid);
            ASSERT_GT (hz, 0.0);
            const bool deepen = rnd (2) == 0;
            const double rung = deepen ? rungOnLane (r, lane, index) : 0.0;
            if (deepen && rung == 0.0)
            {
                r.controller.clearNotch (lane, index);   // at its ceiling: start over a bin away, as the detector would
                r.pumpQuiet (2);
                replace (index, lane, base[index] + (rnd (3) - 1) * bin);
                r.pumpQuiet (2);
                continue;
            }
            if (! deepen)
                (void) r.controller.cancelHold (nid);   // a live hold would refuse for its own reason
            // --- the oracle, from its own history only ---
            const long b = binOf (hz);
            bool must = false, cross = false;
            for (const auto& n : noes)
                if (t < n.ms && near (n.bin, b)) { must = true; cross = cross || n.lane != lane; }
            if (deepen)
                for (const auto& d : deepens)
                    if (t - d.ms < kAiDeepenGapPerNotchMs && near (d.bin, b)) { must = true; cross = cross || d.lane != lane; }
            int holdsHere = 0;
            bool holdCross = false;
            for (const auto& h : holds)
                if (t - h.ms < kAiHoldWindowMs && near (h.bin, b)) { ++holdsHere; holdCross = holdCross || h.lane != lane; }
            if (! deepen && holdsHere >= kAiMaxHoldsPerNotchPerWindow) { must = true; cross = cross || holdCross; }

            const double jitter = (rnd (181) - 90) / 100.0 * bin;   // the model is up to 0.9 bin off
            const auto p = deepen ? ActRig::deepenP (nid, hz + jitter, rung) : ActRig::holdP (nid, hz + jitter);
            const auto out = r.autonomous (r.show (p, (std::uint32_t) nextGen++));
            if (out.applied)
            {
                ++applied;
                if (must)
                    failure = "applied but the oracle says it must be refused (lane " + std::to_string (lane) + ", hz "
                              + std::to_string (hz) + ", jitter " + std::to_string (jitter) + ", " + (deepen ? "deepen" : "hold") + ")";
                (deepen ? deepens : holds).push_back ({ t, b, lane });
                mine.push_back ({ out.entryId, b, t, false });
            }
            else if (must)
            {
                ++refusedByOracle;
                if (cross)
                    ++crossLaneRefusals;
            }
        }
        else if (what < 9)   // the operator takes one autonomous entry back (never three inside the breaker window)
        {
            int recent = 0;
            for (const auto u : undoTimes)
                if (t - u < kAiUndoBreakerWindowMs)
                    ++recent;
            if (mine.empty() || recent >= kAiUndoBreakerCount - 1)
                continue;
            auto& m = mine[(std::size_t) rnd ((int) mine.size())];
            if (m.undone)
                continue;
            int lane = 0;
            for (const auto& e : r.sup->aiLedger())
                if (e.id == m.entry)
                    lane = e.lane;
            if (r.sup->undoAiEntry (m.entry).undone)
            {
                m.undone = true;
                ++undone;
                undoTimes.push_back (t);
                noes.push_back ({ t + kAiUndoOffLimitsMs, m.bin, lane });
            }
        }
        else   // the detector clears one and places it again a bin away at most
        {
            const int lane = rnd (2), index = rnd (4);
            r.controller.clearNotch (lane, index);
            r.pumpQuiet (2);
            replace (index, lane, base[index] + (rnd (3) - 1) * bin);
            r.pumpQuiet (2);
        }
        ASSERT_EQ (r.sup->requestedMode(), AiMode::Act) << "nothing in this test should trip a breaker (iteration " << it << ")";
    }
    EXPECT_TRUE (failure.empty()) << failure;
    // Teeth: the run really exercised what it claims to guard.
    EXPECT_GT (applied, 80);
    EXPECT_GT (undone, 15);
    EXPECT_GT (refusedByOracle, 25) << "the limits were hit often enough to mean something";
    EXPECT_GT (crossLaneRefusals, 8) << "and some of them were the OTHER lane's twin";
}

TEST (LlmAct, TheActBaseUrlMustBeHttpsOrLoopback)
{
    const auto ok = [] (const char* u) { return isActBaseUrlAllowed (u); };
    // https anywhere valid
    EXPECT_TRUE (ok ("https://api.example.com/v1"));
    EXPECT_TRUE (ok ("https://example.com:8443/v1"));
    // plain http: loopback only
    EXPECT_TRUE (ok ("http://localhost"));
    EXPECT_TRUE (ok ("http://localhost:8080/v1"));
    EXPECT_TRUE (ok ("http://LOCALHOST:8080/v1")) << "case-insensitive host";
    EXPECT_TRUE (ok ("http://localhost./v1")) << "a trailing dot is the same host";
    EXPECT_TRUE (ok ("http://127.0.0.1:1234/v1"));
    EXPECT_TRUE (ok ("http://127.255.255.254/"));
    EXPECT_TRUE (ok ("http://[::1]/"));
    EXPECT_TRUE (ok ("http://[::1]:8080/v1"));
    EXPECT_TRUE (ok ("http://[0:0:0:0:0:0:0:1]/"));
    EXPECT_TRUE (ok ("http://[0000:0000:0000:0000:0000:0000:0000:0001]:9/"));
    EXPECT_TRUE (ok ("http://[::0001]/"));
    EXPECT_TRUE (ok ("http://[0::1]/"));
    // not loopback
    EXPECT_FALSE (ok ("http://example.com"));
    EXPECT_FALSE (ok ("http://192.168.1.10:8080/v1"));
    EXPECT_FALSE (ok ("http://10.0.0.5/"));
    EXPECT_FALSE (ok ("http://0.0.0.0/"));
    EXPECT_FALSE (ok ("http://128.0.0.1/"));
    EXPECT_FALSE (ok ("http://[::2]/"));
    EXPECT_FALSE (ok ("http://[::]/"));
    EXPECT_FALSE (ok ("http://[fe80::1]/"));
    EXPECT_FALSE (ok ("http://[::ffff:127.0.0.1]/")) << "the mapped form is refused (the safe direction)";
    // look-alikes and tricks
    EXPECT_FALSE (ok ("http://localhost.evil.com/"));
    EXPECT_FALSE (ok ("http://127.0.0.1.evil.com/"));
    EXPECT_FALSE (ok ("http://localhost@evil.com/")) << "userinfo";
    EXPECT_FALSE (ok ("http://127.0.0.1@evil.com/"));
    EXPECT_FALSE (ok ("http://evil.com#@localhost/"));
    EXPECT_FALSE (ok ("http://evil.com/?x=@localhost"));
    EXPECT_FALSE (ok ("http://127.1/")) << "shorthand";
    EXPECT_FALSE (ok ("http://2130706433/")) << "a decimal integer address";
    EXPECT_FALSE (ok ("http://localhost:80a/"));
    EXPECT_FALSE (ok ("http://[::1]x/"));
    EXPECT_FALSE (ok ("http://[::1/"));
    EXPECT_FALSE (ok ("HTTP://localhost/")) << "isValidCopilotBaseUrl already needs a lowercase scheme";
    EXPECT_FALSE (ok ("ftp://localhost/"));
    EXPECT_FALSE (ok ("http://local host/"));
    EXPECT_FALSE (ok (""));
    // Suggest / ask are unchanged: the base validator still accepts a plain http host (only Act is stricter).
    EXPECT_TRUE (isValidCopilotBaseUrl ("http://example.com"));
    EXPECT_TRUE (isValidCopilotBaseUrl ("http://192.168.1.10:8080/v1"));
}

TEST (LlmAct, TheGreyedReasonNamesWhatThisProviderNeedsAndAProviderChangeEndsAct)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    MainComponent app;
    app.requestMode (AudioEngine::Mode::Auto);
    auto& panel = app.getCopilotPanelForTest();
    auto& act = panel.getModeSwitchForTest().getSegmentForTest (3);
    auto& setup = app.getCopilotSetupPanelForTest();
    const auto values = [] (const char* provider, const char* model, const char* url, bool consent)
    {
        gui::CopilotSetupValues v;
        v.provider = provider; v.model = model; v.baseUrl = url; v.consent = consent;
        return v;
    };
    const auto keyWord = juce::String::fromUTF8 ("kho\xc3\xa1 API");

    // (a) per-provider reason: openai_compatible needs no KEY, so it must not be told it does.
    setup.onValuesChanged (values ("openai_compatible", "m1", "http://localhost:8080/v1", false));
    app.tickAiForTest();
    EXPECT_FALSE (act.isEnabled());
    EXPECT_EQ (app.actBlockForTest(), gui::CopilotPanel::ActBlock::NeedsServerAndConsent);
    EXPECT_FALSE (panel.getActNoteTextForTest().contains (keyWord));
    EXPECT_NE (panel.getActNoteTextForTest(), gui::CopilotPanel::actNoteText());
    setup.onValuesChanged (values ("anthropic", "m1", "", true));
    app.tickAiForTest();
    EXPECT_EQ (app.actBlockForTest(), gui::CopilotPanel::ActBlock::NeedsKeyAndConsent) << "no key stored in this app";
    EXPECT_TRUE (panel.getActNoteTextForTest().contains (keyWord));

    // (c) the Act-only https rule: a plain http host off this machine is usable for Suggest but not for Act.
    setup.onValuesChanged (values ("openai_compatible", "m1", "http://example.com:8080/v1", true));
    app.tickAiForTest();
    EXPECT_EQ (app.actBlockForTest(), gui::CopilotPanel::ActBlock::NeedsHttps);
    EXPECT_FALSE (act.isEnabled());
    EXPECT_EQ (panel.getActNoteTextForTest(), gui::CopilotPanel::actBlockText (gui::CopilotPanel::ActBlock::NeedsHttps));
    app.setAiMode (AiMode::Suggest);
    EXPECT_EQ (app.aiMode(), AiMode::Suggest) << "Suggest still works against that host";
    app.setAiMode (AiMode::Act);
    EXPECT_NE (app.aiMode(), AiMode::Act);
    EXPECT_FALSE (app.aiSupervisor().actLocked());

    // A loopback http host is fine; Act on.
    setup.onValuesChanged (values ("openai_compatible", "m1", "http://localhost:8080/v1", true));
    app.tickAiForTest();
    ASSERT_EQ (app.actBlockForTest(), gui::CopilotPanel::ActBlock::None);
    EXPECT_TRUE (act.isEnabled());
    app.setAiMode (AiMode::Act);
    ASSERT_EQ (app.aiMode(), AiMode::Act);

    // (b) ANY change of provider / model / address while Act is on ends it -- even to another usable setup.
    for (const auto& next : { values ("openai_compatible", "m2", "http://localhost:8080/v1", true),
                              values ("openai_compatible", "m2", "https://api.example.com/v1", true),
                              values ("openai_compatible", "m2", "http://127.0.0.1:9000/v1", true) })
    {
        setup.onValuesChanged (next);
        EXPECT_EQ (app.aiMode(), AiMode::Suggest) << next.baseUrl << " " << next.model;
        EXPECT_FALSE (app.aiSupervisor().actLocked()) << "situational: it may be confirmed again";
        ASSERT_TRUE (app.aiSupervisor().lastDemotion().has_value());
        EXPECT_EQ (*app.aiSupervisor().lastDemotion(), AiDemotion::CredentialsLost);
        app.tickAiForTest();
        EXPECT_TRUE (act.isEnabled());
        clickSegment (act);
        EXPECT_TRUE (panel.isActConfirmPendingForTest());
        panel.getActConfirmButtonForTest().onClick();
        ASSERT_EQ (app.aiMode(), AiMode::Act) << "re-entered through the confirm step";
        // the same values again (an edit that changes nothing) do not end it
        setup.onValuesChanged (next);
        EXPECT_EQ (app.aiMode(), AiMode::Act);
    }
}

TEST (LlmAct, EveryNumberInASentenceComesFromTheConstants)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const auto minutes = [] (std::int64_t ms) { return juce::String ((int) (ms / 60000)); };
    const auto has = [] (const juce::String& s, const juce::String& n)
    {
        // the number as a whole word
        return s.contains (" " + n + " ") || s.contains (" " + n + ".") || s.contains ("(" + n + " ");
    };
    using P = gui::CopilotPanel;
    EXPECT_TRUE (has (P::refusalText (AiRefusal::TooManyDeepensInTurn), juce::String (kAiMaxDeepensPerTurn)));
    EXPECT_TRUE (has (P::refusalText (AiRefusal::TooManyHoldsInTurn), juce::String (kAiMaxHoldsPerTurn)));
    EXPECT_TRUE (has (P::refusalText (AiRefusal::TooManyReleasesInTurn), juce::String (kAiMaxReleasesPerTurn)));
    EXPECT_TRUE (has (P::refusalText (AiRefusal::RollingLimitReached), juce::String (kAiMaxAutonomousPerWindow)));
    EXPECT_TRUE (has (P::refusalText (AiRefusal::RollingLimitReached), minutes (kAiAutonomousWindowMs)));
    EXPECT_TRUE (has (P::refusalText (AiRefusal::NotchDeepenTooSoon), minutes (kAiDeepenGapPerNotchMs)));
    EXPECT_TRUE (has (P::refusalText (AiRefusal::NotchOffLimits), minutes (kAiUndoOffLimitsMs)));
    EXPECT_TRUE (has (P::refusalText (AiRefusal::NotchHoldBudgetSpent), juce::String (kAiMaxHoldsPerNotchPerWindow)));
    EXPECT_TRUE (has (P::refusalText (AiRefusal::NotchHoldBudgetSpent), minutes (kAiHoldWindowMs)));
    EXPECT_TRUE (has (P::refusalText (AiRefusal::ReleaseTooSoon), minutes (kAiMinReleaseGapMs)));
    EXPECT_TRUE (has (P::explainerFor (AiMode::Act), juce::String (kAiMaxAutonomousPerWindow)));
    EXPECT_TRUE (has (P::explainerFor (AiMode::Act), minutes (kAiAutonomousWindowMs)));
    EXPECT_TRUE (has (P::demotionText (AiDemotion::HumanUndos), juce::String (kAiUndoBreakerCount)));
    EXPECT_TRUE (has (P::demotionText (AiDemotion::HumanUndos), minutes (kAiUndoBreakerWindowMs)));
    EXPECT_TRUE (has (P::demotionText (AiDemotion::ConsecutiveFailures), juce::String (kAiFailureBreakerCount)));
    // and no template placeholder ever leaks
    for (int i = 0; i <= (int) AiRefusal::NotchHoldBudgetSpent; ++i)
    {
        const auto t = P::refusalText ((AiRefusal) i);
        EXPECT_FALSE (t.contains ("{n}") || t.contains ("{m}")) << i;
    }
    for (int i = 0; i <= (int) AiDemotion::WorldChanged; ++i)
    {
        const auto t = P::demotionText ((AiDemotion) i);
        EXPECT_FALSE (t.contains ("{n}") || t.contains ("{m}")) << i;
    }
    EXPECT_FALSE (P::explainerFor (AiMode::Act).contains ("{n}"));
    // the sidecar side reads the same numbers from the state file's `limits` (see the Python test).
}

TEST (LlmAct, TheCredentialStoreIsReadOnEventsOnlyNotOnATimer)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    MainComponent app;
    const auto base = app.aiUsableReadsForTest();   // whatever construction needed
    for (int i = 0; i < 60; ++i)
        app.timerCallbackForTest();                  // the 200 ms status timer, many times, in Off
    app.setAiMode (AiMode::Shadow);
    for (int i = 0; i < 60; ++i)
        app.tickAiForTest();
    EXPECT_LE (app.aiUsableReadsForTest() - base, 1) << "ticks must not decrypt the key store";
    const auto afterTicks = app.aiUsableReadsForTest();
    for (int i = 0; i < 60; ++i)
        app.timerCallbackForTest();
    EXPECT_EQ (app.aiUsableReadsForTest(), afterTicks) << "N more ticks: zero extra credential reads";
    // an event that can change the answer does read
    gui::CopilotSetupValues v;
    v.provider = "openai_compatible"; v.model = "m1"; v.baseUrl = "http://localhost:8080/v1"; v.consent = true;
    app.getCopilotSetupPanelForTest().onValuesChanged (v);
    EXPECT_EQ (app.aiUsableReadsForTest(), afterTicks + 1);
}

TEST (LlmAct, TheProposalsTabIsSelectableInActWithNothingOrWithARefusedProposal)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    gui::CopilotPanel panel;
    panel.setSize (620, 330);
    panel.setActAvailability (true, std::nullopt);
    panel.setAiMode (AiMode::Act);
    auto& tabs = panel.getListTabsForTest();
    // Empty: the proposals tab is dim BY DESIGN (L3b: it is enabled exactly when there is something on it). In Act,
    // where proposals are applied the moment they pass, that is the normal look -- not a fault.
    EXPECT_FALSE (tabs.getSegmentForTest (0).isEnabled());

    ShownProposal sp;
    sp.id = 1; sp.generation = 1;
    sp.proposal.tool = Tool::Deepen; sp.proposal.nid = 1; sp.proposal.expectHz = 1000.0f; sp.proposal.targetDb = -12.0f;
    sp.proposal.reason = AiProposal::Reason::RecurringAtFrequency;
    sp.hz = 1000.0f;
    AiSupervisor::ApplyVerdict verdict;
    verdict.id = 1;
    verdict.refusal = AiRefusal::NotchDeepenTooSoon;
    panel.setProposals ({ sp }, { verdict });
    EXPECT_EQ (panel.getProposalRowCountForTest(), 1);
    EXPECT_TRUE (tabs.getSegmentForTest (0).isEnabled());
    clickSegment (tabs.getSegmentForTest (1));
    clickSegment (tabs.getSegmentForTest (0));
    EXPECT_EQ (tabs.getSelectedIndex(), 0) << "the refused proposal and its reason can be looked at";
    ASSERT_NE (panel.getApplyButtonForTest (0), nullptr);
    EXPECT_FALSE (panel.getApplyButtonForTest (0)->isEnabled()) << "refused: APPLY is greyed";
}
