// Lane L3b (docs/superpowers/specs/2026-11-09-ai-drive-design.md 5.1, 5.2, 5.4, 8):
// the APPLY path -- the controller's AI entry points, validateApply, the undo
// ledger -- against a real NotchController. Headless, fake clock, no real sleeps.
//
// In L3b nothing applies a proposal unless AiSupervisor::applyShownProposal is
// called (part 2 binds it to the APPLY button). Every test here calls it, or the
// controller entry points, explicitly; the ones that must NOT apply say so.

#include <gtest/gtest.h>

#include "app/AiAction.h"
#include "app/AiApplyLedger.h"
#include "app/AiSupervisor.h"
#include "app/NotchController.h"
#include "dsp/ClockSource.h"
#include "dsp/LockFreeRingBuffer.h"
#include "dsp/NotchChain.h"
#include "dsp/NotchCommand.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <iostream>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace
{
using Tool   = AiProposal::Tool;
using Reason = AiProposal::Reason;
using Status = NotchController::AiApplyStatus;
using Ev     = NotchController::NotchEvent;

constexpr double kTestPi  = 3.14159265358979323846;
constexpr double kTestSr  = 48000.0;
constexpr double kBlockMs = Detector::kHopSize / kTestSr * 1000.0;   // 10.667 ms

class FakeClock : public ClockSource
{
public:
    double nowMs() const override { return ms_; }
    void advance (double m) { ms_ += m; }
private:
    double ms_ = 1000.0;
};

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
    double freq = 1000.0;   // bin 43 = 1007.8125 Hz at 48 kHz (2048 FFT)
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

// One controller on one slot. `events` is declared BEFORE the controller: the
// sink the controller holds must outlive it (M-5).
struct Rig
{
    std::vector<Ev> events;
    LockFreeRingBuffer<float> tap { 8192 };
    LockFreeRingBuffer<NotchCommand> commands { 512 };
    FakeClock clock;
    NotchController controller { tap, commands, clock };
    NoiseSource noise;

    Rig()
    {
        controller.setEventSink ([this] (const Ev& e) { events.push_back (e); });
        controller.setNotchDefaults (30.0, -24.0);   // the slider ceiling: -24
        controller.setRingRiskOverrideForTest (std::make_pair (true, 0.0f));   // valid and calm
    }
    ~Rig() { controller.setEventSink (nullptr); }

    void pump (const std::vector<float>& hop)
    {
        tap.write (hop.data(), hop.size());
        clock.advance (kBlockMs);
        controller.runOnce();
    }
    void pumpQuiet (double ms)
    {
        const int blocks = (int) std::lround (ms / kBlockMs);
        for (int i = 0; i < blocks; ++i)
            pump (noise.hop());
    }
    // Runs the detector once with NO audio: flushes the outbox and the events
    // without advancing the live clock (the tap is dead).
    void flush() { controller.runOnce(); }

    std::vector<NotchCommand> drain()
    {
        std::vector<NotchCommand> out;
        NotchCommand c {};
        while (commands.read (&c, 1) == 1)
            out.push_back (c);
        return out;
    }
    std::vector<Ev> eventsOf (Ev::Kind kind) const
    {
        std::vector<Ev> out;
        for (const auto& e : events)
            if (e.kind == kind)
                out.push_back (e);
        return out;
    }
    // The controller-local nid of the notch at (lane, index).
    std::uint32_t nidAt (int lane, int index)
    {
        NotchController::SnapshotBuffer snap {};
        controller.copySnapshot (snap);
        for (std::uint32_t i = 0; i < snap.notchCount; ++i)
            if (snap.notches[i].channel == lane && snap.notches[i].index == index)
                return snap.notches[i].nid;
        return 0;
    }
    // A detector notch as the detector would have left it, with a published snapshot.
    std::uint32_t place (int index, double hz, double depth)
    {
        EXPECT_TRUE (controller.setNotch (0, index, hz, 30.0, depth, NotchController::Origin::Detector));
        pump (noise.hop());
        return nidAt (0, index);
    }
};

class FakeLauncher : public AiLauncher
{
public:
    bool start (CopilotRequest, std::function<void (CopilotRunResult)>) override { return false; }
    void cancel() override {}
    [[nodiscard]] bool isBusy() const override { return false; }
};

// A supervisor wired to a real controller exactly as MainComponent wires it
// (controllerFor + a readState built from the controller's snapshot).
struct SupRig
{
    Rig rig;
    std::int64_t supMs = 10'000'000;
    AiEngineMode engineMode = AiEngineMode::Auto;
    bool measuring = false;
    int readCalls = 0;
    std::vector<juce::var> logs;
    std::unique_ptr<AiSupervisor> sup;

    explicit SupRig (AiMode mode = AiMode::Suggest)
    {
        AiSupervisor::Environment env;
        env.nowMs = [this] { return supMs; };
        env.launcher = std::make_unique<FakeLauncher>();
        env.readState = [this] { ++readCalls; return state(); };
        env.logSink = [this] (const juce::var& v) { logs.push_back (v); };
        env.controllerFor = [this] (int slot) -> NotchController* { return slot == 0 ? &rig.controller : nullptr; };
        sup = std::make_unique<AiSupervisor> (std::move (env));
        sup->setRequestedMode (mode);
        logs.clear();
    }

    AiStateSnapshot state()
    {
        NotchController::SnapshotBuffer snap {};
        rig.controller.copySnapshot (snap);
        AiStateSnapshot st;
        st.engineMode = engineMode;
        st.measuring = measuring;
        st.configured = true;
        st.sampleRate = 48000.0;
        st.binHz = 48000.0 / 2048.0;
        AiStateSlot s;
        s.slot = 0;
        s.ringRisk = AiRingRisk::Low;
        s.hasRingRiskScore = snap.ringRiskValid;
        s.ringRiskScore = snap.ringRiskScore;
        for (std::uint32_t i = 0; i < snap.notchCount; ++i)
        {
            const auto& n = snap.notches[i];
            AiStateNotch a;
            a.nid = n.nid; a.lane = n.channel; a.index = n.index;
            a.hz = n.frequency; a.q = n.Q; a.depthDb = n.depthDB;
            a.ceilingDb = n.origin == NotchController::Origin::Detector ? (float) rig.controller.getNotchDepthDb()
                                                                        : n.deepestDb;
            a.origin = n.origin; a.placedBy = n.placedBy; a.lastChangedBy = n.lastChangedBy;
            a.held = n.aiHeld; a.supervisorRelease = n.supervisorRelease;
            s.notches.push_back (a);
        }
        st.slots.push_back (s);
        return st;
    }

    // Puts a proposal on the book as the supervisor would have accepted it now.
    std::uint32_t show (const AiProposal& p, std::uint32_t generation = 1)
    {
        ShownProposal sp;
        sp.id = nextId++;
        sp.generation = generation;
        sp.proposal = p;
        sp.slot = 0;
        sp.hz = p.expectHz;
        sp.receivedMs = supMs;
        sp.epoch = sup->epoch();
        shown.push_back (sp);
        sup->setAiProposalsForTest (shown);
        return sp.id;
    }
    void forget() { shown.clear(); }

    std::vector<juce::var> events (const juce::String& ev) const
    {
        std::vector<juce::var> out;
        for (const auto& v : logs)
            if (v["ev"].toString() == ev)
                out.push_back (v);
        return out;
    }

    std::vector<ShownProposal> shown;
    std::uint32_t nextId = 1;
};

AiProposal deepenP (std::uint32_t nid, double hz, double target)
{
    AiProposal p;
    p.tool = Tool::Deepen; p.nid = nid; p.expectHz = (float) hz; p.targetDb = (float) target;
    p.reason = Reason::RecurringAtFrequency;
    return p;
}
AiProposal holdP (std::uint32_t nid, double hz, int seconds = 60)
{
    AiProposal p;
    p.tool = Tool::Hold; p.nid = nid; p.expectHz = (float) hz; p.holdSeconds = seconds;
    p.reason = Reason::ShowInProgress;
    return p;
}
AiProposal releaseP (std::uint32_t nid, double hz)
{
    AiProposal p;
    p.tool = Tool::Release; p.nid = nid; p.expectHz = (float) hz;
    p.reason = Reason::JudgedFalse;
    return p;
}
} // namespace

// ===========================================================================
// AiAction.Refuses* -- one test per refusal reason (spec 5.2). Pure.
// ===========================================================================

namespace
{
constexpr std::uint32_t kEpoch = 3;

AiLiveNotch liveNotch (std::uint32_t nid = 5, double hz = 1000.0, double depth = -6.0, double ceiling = -24.0)
{
    AiLiveNotch n;
    n.nid = nid; n.slot = 0; n.lane = 0; n.index = 0;
    n.hz = (float) hz; n.depthDb = (float) depth; n.ceilingDb = (float) ceiling;
    n.binHz = 48000.0f / 2048.0f;
    n.origin = NotchController::Origin::Detector;
    n.ringRisk = AiRingRisk::Low;
    n.ringRiskValid = true;
    n.ringRiskScore = 0.0f;
    return n;
}

AiPolicyState policy()
{
    AiPolicyState p;
    p.engineMode = AiEngineMode::Auto;
    p.effectiveLlmMode = AiMode::Suggest;
    p.currentEpoch = kEpoch;
    p.nowMs = 1'000'000;
    return p;
}

std::optional<AiRefusal> check (const AiProposal& p, const std::vector<AiLiveNotch>& live,
                                const AiPolicyState& pol = policy(),
                                AiApplySource src = AiApplySource::HumanClick, std::uint32_t epoch = kEpoch)
{
    return validateApply (p, epoch, live, pol, src);
}
} // namespace

TEST (AiAction, ApplyAcceptsAWellFormedProposalOfEachTool)
{
    const std::vector<AiLiveNotch> live { liveNotch() };
    EXPECT_FALSE (check (deepenP (5, 1000.0, -12.0), live).has_value());
    EXPECT_FALSE (check (holdP (5, 1000.0), live).has_value());
    EXPECT_FALSE (check (releaseP (5, 1000.0), live).has_value());
}

TEST (AiAction, RefusesStaleGeneration)
{
    const std::vector<AiLiveNotch> live { liveNotch() };
    EXPECT_EQ (check (deepenP (5, 1000.0, -12.0), live, policy(), AiApplySource::HumanClick, kEpoch - 1),
               AiRefusal::StaleGeneration);
}

TEST (AiAction, RefusesWhenTheEngineIsNotInAuto)
{
    const std::vector<AiLiveNotch> live { liveNotch() };
    for (const auto mode : { AiEngineMode::Bypass, AiEngineMode::Soundcheck })
    {
        auto pol = policy();
        pol.engineMode = mode;
        EXPECT_EQ (check (deepenP (5, 1000.0, -12.0), live, pol), AiRefusal::EngineNotAuto) << (int) mode;
    }
}

TEST (AiAction, RefusesWhileLaneMIsMeasuring)
{
    auto pol = policy();
    pol.measuring = true;
    EXPECT_EQ (check (holdP (5, 1000.0), { liveNotch() }, pol), AiRefusal::Measuring);
}

TEST (AiAction, RefusesAHumanClickBelowSuggest)
{
    for (const auto mode : { AiMode::Off, AiMode::Shadow })
    {
        auto pol = policy();
        pol.effectiveLlmMode = mode;
        EXPECT_EQ (check (deepenP (5, 1000.0, -12.0), { liveNotch() }, pol), AiRefusal::ModeNotEnabled) << (int) mode;
    }
}

// The distinction L3b makes explicit: a human may apply what is SHOWN at Suggest;
// the LLM applying by itself needs Act (lane L3c unlocked it, behind the key + consent gate and the breakers).
TEST (AiAction, RefusesSelfApplyBelowAct)
{
    const std::vector<AiLiveNotch> live { liveNotch() };
    auto pol = policy();
    EXPECT_FALSE (check (deepenP (5, 1000.0, -12.0), live, pol, AiApplySource::HumanClick).has_value());
    EXPECT_EQ (check (deepenP (5, 1000.0, -12.0), live, pol, AiApplySource::Autonomous), AiRefusal::ModeBelowAct);
    pol.effectiveLlmMode = AiMode::Act;
    EXPECT_FALSE (check (deepenP (5, 1000.0, -12.0), live, pol, AiApplySource::Autonomous).has_value());
    EXPECT_EQ (kLlmAiCeiling, AiMode::Act) << "L3c raised the LLM's ceiling; the network's stays below it (C2)";
    EXPECT_EQ (kNetworkAiCeiling, AiMode::Shadow);
}

TEST (AiAction, RefusesAnUnknownNid)
{
    EXPECT_EQ (check (deepenP (99, 1000.0, -12.0), { liveNotch() }), AiRefusal::UnknownNid);
}

TEST (AiAction, RefusesAFrequencyMoreThanOneBinAway)
{
    const std::vector<AiLiveNotch> live { liveNotch() };
    const double bin = 48000.0 / 2048.0;
    EXPECT_FALSE (check (holdP (5, 1000.0 + bin - 0.01), live).has_value());
    EXPECT_EQ (check (holdP (5, 1000.0 + bin + 0.5), live), AiRefusal::FrequencyMismatch);
    EXPECT_EQ (check (holdP (5, 1000.0 - bin - 0.5), live), AiRefusal::FrequencyMismatch);
}

TEST (AiAction, RefusesANotchTheDetectorDidNotPlace)
{
    for (const auto o : { NotchController::Origin::Preset, NotchController::Origin::Manual,
                          NotchController::Origin::Soundcheck })
    {
        auto n = liveNotch();
        n.origin = o;
        EXPECT_EQ (check (deepenP (5, 1000.0, -12.0), { n }), AiRefusal::NotDetectorOrigin) << (int) o;
    }
}

TEST (AiAction, RefusesADeepenThatIsNotDeeper)
{
    const std::vector<AiLiveNotch> live { liveNotch (5, 1000.0, -12.0) };
    EXPECT_EQ (check (deepenP (5, 1000.0, -12.0), live), AiRefusal::NotDeeper);
    EXPECT_EQ (check (deepenP (5, 1000.0, -6.0), live), AiRefusal::NotDeeper);
}

TEST (AiAction, RefusesADeepenPastTheCeiling)
{
    // Ceiling -10: the ladder is -6 -> -10. -12 is past it.
    const std::vector<AiLiveNotch> live { liveNotch (5, 1000.0, -6.0, -10.0) };
    EXPECT_EQ (check (deepenP (5, 1000.0, -12.0), live), AiRefusal::BeyondCeiling);
    EXPECT_FALSE (check (deepenP (5, 1000.0, -10.0), live).has_value()) << "the ceiling itself is a legal rung";
}

TEST (AiAction, RefusesADeepenOfMoreThanOneRung)
{
    EXPECT_EQ (check (deepenP (5, 1000.0, -18.0), { liveNotch() }), AiRefusal::MoreThanOneRung);
    EXPECT_EQ (check (deepenP (5, 1000.0, -9.0), { liveNotch() }), AiRefusal::MoreThanOneRung);
}

TEST (AiAction, RefusesNanInfAndOutOfRangeFields)
{
    const std::vector<AiLiveNotch> live { liveNotch() };
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    EXPECT_EQ (check (deepenP (5, 1000.0, nan), live), AiRefusal::InvalidField);
    EXPECT_EQ (check (deepenP (5, 1000.0, -inf), live), AiRefusal::InvalidField);
    EXPECT_EQ (check (deepenP (5, 1000.0, +3.0), live), AiRefusal::InvalidField);
    EXPECT_EQ (check (deepenP (5, 1000.0, -61.0), live), AiRefusal::InvalidField);

    auto bad = holdP (5, 1000.0);
    bad.expectHz = nan;
    EXPECT_EQ (check (bad, live), AiRefusal::InvalidField);
    bad.expectHz = inf;
    EXPECT_EQ (check (bad, live), AiRefusal::InvalidField);
    bad.expectHz = 5.0f;     // below 20 Hz
    EXPECT_EQ (check (bad, live), AiRefusal::InvalidField);

    EXPECT_EQ (check (holdP (5, 1000.0, 29), live), AiRefusal::InvalidField);
    EXPECT_EQ (check (holdP (5, 1000.0, 601), live), AiRefusal::InvalidField);
    EXPECT_EQ (check (holdP (5, 1000.0, std::numeric_limits<int>::min()), live), AiRefusal::InvalidField);
    EXPECT_FALSE (check (holdP (5, 1000.0, 30), live).has_value());
    EXPECT_FALSE (check (holdP (5, 1000.0, 600), live).has_value());

    auto zeroNid = holdP (0, 1000.0);
    EXPECT_EQ (check (zeroNid, live), AiRefusal::InvalidField);

    auto wrongReason = releaseP (5, 1000.0);
    wrongReason.reason = Reason::ShowInProgress;   // a hold reason on a release
    EXPECT_EQ (check (wrongReason, live), AiRefusal::InvalidField);

    AiProposal wrongTool = holdP (5, 1000.0);
    wrongTool.tool = (Tool) 9;
    EXPECT_EQ (check (wrongTool, live), AiRefusal::InvalidField);
}

TEST (AiAction, RefusesNoActionBecauseThereIsNothingToApply)
{
    AiProposal p;   // no_action / nothing_to_do
    EXPECT_EQ (check (p, { liveNotch() }), AiRefusal::NoActionTool);
}

// Both sides are 0..1 products on the CandidateScorer scale: the slot's best
// candidate score against kRiskFreezeFraction x kConfirmScore (0.385).
TEST (AiAction, RefusesAReleaseWhenRingRiskIsAtTheFreezeLevel)
{
    const float level = NotchController::kRiskFreezeFraction * CandidateScorer::kConfirmScore;
    auto n = liveNotch();
    n.ringRiskScore = level - 0.01f;
    EXPECT_FALSE (check (releaseP (5, 1000.0), { n }).has_value());
    n.ringRiskScore = level;
    EXPECT_EQ (check (releaseP (5, 1000.0), { n }), AiRefusal::RingRiskNotLow);
    n.ringRiskScore = 0.9f;
    EXPECT_EQ (check (releaseP (5, 1000.0), { n }), AiRefusal::RingRiskNotLow);
    // An INVALID score is not a ringing one (it is "unknown"; the level field covers that).
    n.ringRiskValid = false;
    EXPECT_FALSE (check (releaseP (5, 1000.0), { n }).has_value());
    // ... and an unknown LEVEL refuses: unknown is not low.
    n.ringRisk = AiRingRisk::Na;
    EXPECT_EQ (check (releaseP (5, 1000.0), { n }), AiRefusal::RingRiskNotLow);
    // A deepen or hold is not a release: ringing does not stop them.
    auto ringing = liveNotch();
    ringing.ringRiskScore = 0.9f;
    EXPECT_FALSE (check (deepenP (5, 1000.0, -12.0), { ringing }).has_value());
}

TEST (AiAction, RefusesAReleaseWhileAnotherRunsOnTheSameSlot)
{
    auto a = liveNotch (5, 1000.0);
    auto b = liveNotch (6, 2000.0);
    b.supervisorRelease = true;
    EXPECT_EQ (check (releaseP (5, 1000.0), { a, b }), AiRefusal::ReleaseRunning);
    b.slot = 1;   // another routing slot: allowed
    EXPECT_FALSE (check (releaseP (5, 1000.0), { a, b }).has_value());
    // A hold on the notch that is itself releasing contradicts the release.
    auto c = liveNotch (5, 1000.0);
    c.supervisorRelease = true;
    EXPECT_EQ (check (holdP (5, 1000.0), { c }), AiRefusal::NotchReleasing);
}

TEST (AiAction, RefusesAReleaseOnAHeldNotch)
{
    auto n = liveNotch();
    n.held = true;
    EXPECT_EQ (check (releaseP (5, 1000.0), { n }), AiRefusal::HoldActive);
}

TEST (AiAction, RefusesAReleaseWithin120sOfThePreviousOne)
{
    auto pol = policy();
    pol.lastReleaseAppliedMs = pol.nowMs - (kAiMinReleaseGapMs - 1);
    EXPECT_EQ (check (releaseP (5, 1000.0), { liveNotch() }, pol), AiRefusal::ReleaseTooSoon);
    pol.lastReleaseAppliedMs = pol.nowMs - kAiMinReleaseGapMs;
    EXPECT_FALSE (check (releaseP (5, 1000.0), { liveNotch() }, pol).has_value());
    // The gap is for releases only.
    pol.lastReleaseAppliedMs = pol.nowMs - 1000;
    EXPECT_FALSE (check (deepenP (5, 1000.0, -12.0), { liveNotch() }, pol).has_value());
}

TEST (AiAction, RefusesTheThirdReleaseOfOneTurn)
{
    auto pol = policy();
    pol.releasesAppliedThisTurn = 1;
    EXPECT_FALSE (check (releaseP (5, 1000.0), { liveNotch() }, pol).has_value());
    pol.releasesAppliedThisTurn = 2;
    EXPECT_EQ (check (releaseP (5, 1000.0), { liveNotch() }, pol), AiRefusal::TooManyReleasesInTurn);
}

TEST (AiAction, RefusalAndDecisionNamesCoverEveryEnumerator)
{
    ASSERT_EQ ((int) AiRefusal::NotchOffLimits, 25);       // the LAST (lane L3c): extend the loop when adding one
    ASSERT_EQ ((int) AiDecision::UndoRefused, 8);          // the LAST
    ASSERT_EQ ((int) Status::HoldAlreadyActive, 15);       // the LAST
    std::set<std::string> names;
    for (int i = 0; i <= 25; ++i)
        EXPECT_TRUE (names.insert (aiRefusalName ((AiRefusal) i)).second) << i;
    EXPECT_TRUE (names.count ("notch_releasing") && names.count ("hold_already_active"));
    std::set<std::string> decisions;
    for (int i = 0; i <= 8; ++i)
        EXPECT_TRUE (decisions.insert (aiDecisionName ((AiDecision) i)).second) << i;
    EXPECT_TRUE (decisions.count ("applied") && decisions.count ("undone") && decisions.count ("superseded")
                 && decisions.count ("invalidated") && decisions.count ("undo_refused"));
    std::set<std::string> statuses;
    for (int i = 0; i <= (int) Status::HoldAlreadyActive; ++i)
    {
        EXPECT_STRNE (NotchController::aiApplyStatusName ((Status) i), "");
        EXPECT_TRUE (statuses.insert (NotchController::aiApplyStatusName ((Status) i)).second) << i;
    }
}

// ===========================================================================
// The controller entry points.
// ===========================================================================

TEST (SupervisorApply, DeepenMovesOneRungAndRampsThroughTheExistingRetunePath)
{
    Rig r;
    const auto nid = r.place (0, 1000.0, -6.0);
    ASSERT_NE (nid, 0u);
    (void) r.drain();
    r.events.clear();
    const double lockedBefore = r.controller.stageChangedAtMsForTest (0, 0);

    const auto res = r.controller.retuneNotch (nid, 1000.0, -12.0, Author::Llm);
    ASSERT_TRUE (res.ok()) << NotchController::aiApplyStatusName (res.status);
    r.flush();

    EXPECT_DOUBLE_EQ (r.controller.depthDbForTest (0, 0), -12.0);
    EXPECT_DOUBLE_EQ (r.controller.deepestDbForTest (0, 0), -12.0);
    EXPECT_DOUBLE_EQ (r.controller.quietMsForTest (0, 0), 0.0);
    EXPECT_GT (r.controller.stageChangedAtMsForTest (0, 0), lockedBefore - 1.0);
    const auto cmds = r.drain();
    ASSERT_EQ (cmds.size(), 1u);
    EXPECT_EQ (cmds[0].type, NotchCommandType::Set);
    EXPECT_FLOAT_EQ (cmds[0].depthDB, -12.0f);
    EXPECT_FLOAT_EQ (cmds[0].frequency, 1000.0f);
    EXPECT_FLOAT_EQ (cmds[0].Q, 30.0f);

    const auto retunes = r.eventsOf (Ev::Kind::Retune);
    ASSERT_EQ (retunes.size(), 1u);
    EXPECT_EQ (retunes[0].retuneReason, NotchController::RetuneReason::Deepen);
    EXPECT_EQ (retunes[0].author, Author::Llm);
    EXPECT_EQ (retunes[0].nid, nid);
    EXPECT_TRUE (r.eventsOf (Ev::Kind::Set).empty()) << "a retune is not a placement: lockedAtMs must not be re-closed";
}

TEST (SupervisorApply, DeepenRefusalsLeaveTheModelAndTheRingUntouched)
{
    Rig r;
    const auto nid = r.place (0, 1000.0, -6.0);
    (void) r.drain();
    const double nan = std::numeric_limits<double>::quiet_NaN();

    EXPECT_EQ (r.controller.retuneNotch (nid, 1000.0, -18.0, Author::Llm).status, Status::MoreThanOneRung);
    EXPECT_EQ (r.controller.retuneNotch (nid, 1000.0, -6.0, Author::Llm).status, Status::NotDeeper);
    EXPECT_EQ (r.controller.retuneNotch (nid, 1000.0, nan, Author::Llm).status, Status::InvalidArgument);
    EXPECT_EQ (r.controller.retuneNotch (nid, 1500.0, -12.0, Author::Llm).status, Status::FrequencyMismatch);
    EXPECT_EQ (r.controller.retuneNotch (nid + 1, 1000.0, -12.0, Author::Llm).status, Status::NotFound);
    r.controller.setNotchDefaults (30.0, -10.0);   // the slider comes up: ceiling -10
    EXPECT_EQ (r.controller.retuneNotch (nid, 1000.0, -12.0, Author::Llm).status, Status::BeyondCeiling);
    r.flush();
    EXPECT_TRUE (r.drain().empty());
    EXPECT_DOUBLE_EQ (r.controller.depthDbForTest (0, 0), -6.0);

    // A preset or manual notch is not addressable.
    ASSERT_TRUE (r.controller.setNotch (0, 3, 2000.0, 30.0, -6.0, NotchController::Origin::Manual));
    r.pump (r.noise.hop());
    EXPECT_EQ (r.controller.retuneNotch (r.nidAt (0, 3), 2000.0, -12.0, Author::Llm).status, Status::NotDetectorOrigin);
}

// The lane G lesson: setNotchFilter reset()s the biquad, so a depth change that
// went through it would "click". A black-box level test passes through a sneaky
// reset; assert the filter STATE across the command instead.
TEST (SupervisorApply, DeepenPreservesTheFilterStateThroughTheChain)
{
    Rig r;
    const auto nid = r.place (0, 1000.0, -6.0);
    const auto first = r.drain();
    ASSERT_FALSE (first.empty());
    NotchCommand set {};
    for (const auto& c : first)
        if (c.type == NotchCommandType::Set)
            set = c;

    NotchChain chain (48000.0);
    chain.setNotch (set.index, set.frequency, set.Q, set.depthDB);
    SineSource tone;
    tone.freq = 800.0;   // off the notch, so the state is large and non-zero
    for (int i = 0; i < 4 * Detector::kHopSize; ++i)
        chain.processSample (std::sin (2.0 * kTestPi * 800.0 * (double) i / 48000.0));
    const auto before = chain.getFilterForTest (set.index).stateForTest();
    ASSERT_NE (before.z1, 0.0);

    ASSERT_TRUE (r.controller.retuneNotch (nid, 1000.0, -12.0, Author::Llm).ok());
    r.flush();
    const auto cmds = r.drain();
    ASSERT_EQ (cmds.size(), 1u);
    chain.setNotch (cmds[0].index, cmds[0].frequency, cmds[0].Q, cmds[0].depthDB);

    const auto after = chain.getFilterForTest (set.index).stateForTest();
    EXPECT_EQ (after.z1, before.z1) << "the deepen reset the filter state (a click on the PA)";
    EXPECT_EQ (after.z2, before.z2);
    EXPECT_GT (chain.getFilterForTest (set.index).rampRemainingForTest(), 0) << "no 10 ms ramp";
    // Frequency and Q are bit-equal to the placement: a Q difference would take the reset path.
    EXPECT_EQ (cmds[0].frequency, set.frequency);
    EXPECT_EQ (cmds[0].Q, set.Q);
    EXPECT_EQ (chain.getNotchInfo (set.index).depthDB, -12.0);

    // Negative control: a different Q (what setNotch on a live notch could do) DOES reset.
    NotchChain control (48000.0);
    control.setNotch (set.index, set.frequency, set.Q, set.depthDB);
    for (int i = 0; i < 4 * Detector::kHopSize; ++i)
        control.processSample (std::sin (2.0 * kTestPi * 800.0 * (double) i / 48000.0));
    control.setNotch (set.index, set.frequency, set.Q + 1.0f, -12.0f);
    EXPECT_EQ (control.getFilterForTest (set.index).stateForTest().z1, 0.0) << "teeth: a Q change must reset";
}

TEST (Hold, FreezesQuietClockOnly)
{
    Rig held, control;
    const auto nid = held.place (0, 1000.0, -12.0);
    control.place (0, 1000.0, -12.0);
    (void) held.drain();

    const auto h = held.controller.holdNotch (nid, 1000.0, 30, Author::Llm);
    ASSERT_TRUE (h.ok());
    held.flush();
    EXPECT_TRUE (held.drain().empty()) << "a hold is 0 dB at apply time: no command";
    EXPECT_DOUBLE_EQ (held.controller.depthDbForTest (0, 0), -12.0);

    const double bankedAtHold = held.controller.quietMsForTest (0, 0);
    held.pumpQuiet (25000.0);
    control.pumpQuiet (25000.0);
    EXPECT_DOUBLE_EQ (held.controller.quietMsForTest (0, 0), bankedAtHold) << "the hold did not freeze the quiet clock";
    EXPECT_GT (control.controller.quietMsForTest (0, 0), 24000.0) << "teeth: without a hold the clock runs";

    // The control releases at 30 s; the held notch does not.
    held.pumpQuiet (7000.0);
    control.pumpQuiet (7000.0);
    EXPECT_DOUBLE_EQ (control.controller.depthDbForTest (0, 0), -6.0);
    EXPECT_DOUBLE_EQ (held.controller.depthDbForTest (0, 0), -12.0);

    // The hold ran out (30 s of live time): the clock starts again, with nothing banked.
    held.pumpQuiet (31000.0);
    EXPECT_GT (held.controller.quietMsForTest (0, 0), bankedAtHold);
    EXPECT_DOUBLE_EQ (held.controller.depthDbForTest (0, 0), -6.0)
        << "after the hold the ordinary ladder resumes (30 s of quiet buys the first rung)";
}

TEST (Hold, TheCeilingAndTheDeepenGateStillRunWhileHeld)
{
    Rig r;
    const auto nid = r.place (0, 1000.0, -18.0);
    ASSERT_TRUE (r.controller.holdNotch (nid, 1000.0, 600, Author::Llm).ok());
    (void) r.drain();

    // The slider comes DOWN to -12 while the hold runs: the ceiling clamp is not a quiet-clock matter.
    r.controller.setNotchDefaults (30.0, -12.0);
    r.pumpQuiet (200.0);
    EXPECT_DOUBLE_EQ (r.controller.depthDbForTest (0, 0), -12.0) << "a hold froze more than the quiet clock";
    bool sawCeiling = false;
    for (const auto& e : r.eventsOf (Ev::Kind::Retune))
        sawCeiling = sawCeiling || e.retuneReason == NotchController::RetuneReason::Ceiling;
    EXPECT_TRUE (sawCeiling);
}

TEST (Hold, ARingingBinDeepensAndReclampsWhileHeld)
{
    Rig r;
    r.controller.setDetectionActive (true);
    const auto nid = r.place (0, 1007.8125, -6.0);
    ASSERT_TRUE (r.controller.holdNotch (nid, 1007.8125, 600, Author::Llm).ok());
    SineSource tone;
    for (int i = 0; i < 80; ++i)
        r.pump (tone.hop());
    EXPECT_LT (r.controller.depthDbForTest (0, 0), -6.0) << "a hold stopped the detector's own deepening";
}

// ===========================================================================
// Supervisor release.
// ===========================================================================

TEST (SupervisorRelease, ClimbsOneRungPerTenSeconds)
{
    Rig r;
    const auto nid = r.place (0, 1000.0, -24.0);
    r.events.clear();
    (void) r.drain();

    const auto res = r.controller.requestRelease (nid, 1000.0, Author::Llm);
    ASSERT_TRUE (res.ok()) << NotchController::aiApplyStatusName (res.status);
    EXPECT_TRUE (r.controller.supervisorReleaseForTest (0, 0));
    EXPECT_DOUBLE_EQ (r.controller.depthDbForTest (0, 0), -24.0) << "the click itself moves nothing";

    // D18 (uniform pacing): NO shallower step for a full 10 s after the click, then one rung per 10 s.
    r.pumpQuiet (9000.0);
    EXPECT_DOUBLE_EQ (r.controller.depthDbForTest (0, 0), -24.0) << "a rung came before the 10 s after the click were over";
    r.pumpQuiet (1500.0);
    EXPECT_DOUBLE_EQ (r.controller.depthDbForTest (0, 0), -18.0);

    r.pumpQuiet (45000.0);
    EXPECT_FALSE (r.controller.activeForTest (0, 0));

    const auto clears = r.eventsOf (Ev::Kind::Clear);
    ASSERT_EQ (clears.size(), 1u);
    EXPECT_EQ (clears[0].reason, NotchController::ClearReason::SupervisorRelease);
    EXPECT_EQ (clears[0].author, Author::Llm);
    EXPECT_EQ (clears[0].nid, nid);
    EXPECT_FLOAT_EQ (clears[0].depthDb, -6.0f) << "a clear from anywhere but the last rung is a depth jump";

    // The rungs, by the live age stamped on each event: -24 -> -18 -> -12 -> -6 -> clear,
    // each one kReleaseStepMs (10 s, to the block) after the one before.
    std::vector<double> ages;
    for (const auto& e : r.eventsOf (Ev::Kind::Retune))
    {
        ASSERT_EQ (e.retuneReason, NotchController::RetuneReason::Release);
        EXPECT_EQ (e.author, Author::Llm);
        EXPECT_GT (e.depthDb, e.fromDepthDb) << "a release only ever gives depth back";
        EXPECT_LE (e.depthDb - e.fromDepthDb, 6.001f) << "one rung at a time";
        ages.push_back (e.ageMs);
    }
    ages.push_back (clears[0].ageMs);
    ASSERT_EQ (ages.size(), 4u) << "-24 -> -18 -> -12 -> -6 is three steps, then the clear";
    for (std::size_t k = 1; k < ages.size(); ++k)
    {
        EXPECT_GE (ages[k] - ages[k - 1], NotchController::kReleaseStepMs);
        EXPECT_LT (ages[k] - ages[k - 1], NotchController::kReleaseStepMs + 2.0 * kBlockMs);
    }
    EXPECT_GE (clears[0].ageMs - ages[0], 30000.0 - 1.0) << "first step 10 s after the click, the clear 30 s after that";
}

TEST (SupervisorRelease, ANotchAlreadyOnTheShallowestRungWaitsBeforeItClears)
{
    Rig r;
    const auto nid = r.place (0, 1000.0, -6.0);
    ASSERT_TRUE (r.controller.requestRelease (nid, 1000.0, Author::Llm).ok());
    r.pump (r.noise.hop());
    EXPECT_TRUE (r.controller.activeForTest (0, 0)) << "the clear fired on the tick after the click: a direct clear in all but name";
    r.pumpQuiet (9000.0);
    EXPECT_TRUE (r.controller.activeForTest (0, 0));
    r.pumpQuiet (1500.0);
    EXPECT_FALSE (r.controller.activeForTest (0, 0));
    ASSERT_EQ (r.eventsOf (Ev::Kind::Clear).size(), 1u);
    EXPECT_EQ (r.eventsOf (Ev::Kind::Clear)[0].reason, NotchController::ClearReason::SupervisorRelease);
}

TEST (SupervisorRelease, NoRoomMemory)
{
    Rig sup, ordinary;
    const auto nid = sup.place (0, 1000.0, -12.0);
    ordinary.place (0, 1000.0, -12.0);
    ASSERT_TRUE (sup.controller.requestRelease (nid, 1000.0, Author::Llm).ok());

    sup.pumpQuiet (30000.0);
    ordinary.pumpQuiet (60000.0);
    ASSERT_FALSE (sup.controller.activeForTest (0, 0));
    ASSERT_FALSE (ordinary.controller.activeForTest (0, 0));
    EXPECT_EQ (sup.controller.memoryEntryCountForTest (0), 0) << "a supervisor release wrote room memory";
    EXPECT_GT (ordinary.controller.memoryEntryCountForTest (0), 0) << "teeth: an ordinary auto-release does";
    EXPECT_EQ (ordinary.eventsOf (Ev::Kind::Clear).back().reason, NotchController::ClearReason::AutoRelease);
}

TEST (SupervisorRelease, RingingBinCancelsRelease)
{
    Rig r;
    const auto nid = r.place (0, 1000.0, -24.0);
    ASSERT_TRUE (r.controller.requestRelease (nid, 1000.0, Author::Llm).ok());
    r.pumpQuiet (10500.0);
    ASSERT_DOUBLE_EQ (r.controller.depthDbForTest (0, 0), -18.0);
    ASSERT_TRUE (r.controller.supervisorReleaseForTest (0, 0));

    // The slot starts to ring (the freeze level, a 0..1 product).
    r.controller.setRingRiskOverrideForTest (
        std::make_pair (true, NotchController::kRiskFreezeFraction * CandidateScorer::kConfirmScore));
    r.pump (r.noise.hop());
    EXPECT_FALSE (r.controller.supervisorReleaseForTest (0, 0)) << "the release survived a ringing slot";
    r.pumpQuiet (60000.0);
    EXPECT_DOUBLE_EQ (r.controller.depthDbForTest (0, 0), -18.0) << "nothing climbs while frozen";

    // The room calms: the ORDINARY ladder resumes (detector-authored), not the supervisor's.
    r.events.clear();
    r.controller.setRingRiskOverrideForTest (std::make_pair (true, 0.0f));
    r.pumpQuiet (11000.0);
    EXPECT_DOUBLE_EQ (r.controller.depthDbForTest (0, 0), -12.0);
    ASSERT_FALSE (r.eventsOf (Ev::Kind::Retune).empty());
    EXPECT_EQ (r.eventsOf (Ev::Kind::Retune)[0].author, Author::Detector);
}

TEST (SupervisorRelease, AReinforcedBinCancelsItToo)
{
    Rig r;
    r.controller.setDetectionActive (true);
    const auto nid = r.place (0, 1007.8125, -24.0);
    ASSERT_TRUE (r.controller.requestRelease (nid, 1007.8125, Author::Llm).ok());
    SineSource tone;
    for (int i = 0; i < 8 && r.controller.supervisorReleaseForTest (0, 0); ++i)
        r.pump (tone.hop());
    EXPECT_FALSE (r.controller.supervisorReleaseForTest (0, 0)) << "a bin that rings again is not 'judged false'";
}

TEST (SupervisorRelease, RefusedBesideAnUnscoredOrRingingSlotOrAHeldNotchOrASecondRelease)
{
    Rig r;
    const auto a = r.place (0, 1000.0, -12.0);
    const auto b = r.place (1, 2000.0, -12.0);
    r.controller.setRingRiskOverrideForTest (std::make_pair (false, 0.0f));
    EXPECT_EQ (r.controller.requestRelease (a, 1000.0, Author::Llm).status, Status::RingRiskNotLow) << "unknown is not low";
    r.controller.setRingRiskOverrideForTest (std::make_pair (true, 0.4f));
    EXPECT_EQ (r.controller.requestRelease (a, 1000.0, Author::Llm).status, Status::RingRiskNotLow);
    EXPECT_TRUE (r.controller.isRingRiskRaised());
    r.controller.setRingRiskOverrideForTest (std::make_pair (true, 0.0f));
    EXPECT_FALSE (r.controller.isRingRiskRaised());

    ASSERT_TRUE (r.controller.holdNotch (b, 2000.0, 60, Author::Llm).ok());
    EXPECT_EQ (r.controller.requestRelease (b, 2000.0, Author::Llm).status, Status::HoldActive);

    ASSERT_TRUE (r.controller.requestRelease (a, 1000.0, Author::Llm).ok());
    EXPECT_EQ (r.controller.requestRelease (a, 1000.0, Author::Llm).status, Status::ReleaseRunning);
    EXPECT_EQ (r.controller.holdNotch (a, 1000.0, 60, Author::Llm).status, Status::NotchReleasing);
    // A deepen on a notch that is releasing would be taken back by the ladder ~10 s later.
    EXPECT_EQ (r.controller.retuneNotch (a, 1000.0, -18.0, Author::Llm).status, Status::NotchReleasing);
}

// ===========================================================================
// The apply path through the supervisor (validateApply + ledger + controller).
// ===========================================================================

TEST (SupervisorApply, AHumanClickAppliesAShownDeepenAndRecordsIt)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -6.0);
    const auto id = s.show (deepenP (nid, 1000.0, -12.0));
    ASSERT_EQ (s.sup->proposals().size(), 1u);
    (void) s.rig.drain();
    s.rig.events.clear();

    const auto out = s.sup->applyShownProposal (id, AiApplySource::HumanClick);
    ASSERT_TRUE (out.applied) << (out.refusal ? aiRefusalName (*out.refusal) : "controller refused");
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -12.0);
    EXPECT_TRUE (s.sup->proposals().empty()) << "an applied proposal leaves the book";
    ASSERT_EQ (s.sup->aiLedger().size(), 1u);
    EXPECT_EQ (s.sup->aiLedger()[0].state, AiEntryState::Applied);

    s.rig.flush();
    ASSERT_EQ (s.rig.eventsOf (Ev::Kind::Retune).size(), 1u);
    EXPECT_EQ (s.rig.eventsOf (Ev::Kind::Retune)[0].author, Author::Llm);

    const auto applied = s.events ("ai_decision");
    ASSERT_EQ (applied.size(), 1u) << "exactly one ai_decision: no dismissed/expired twin";
    EXPECT_EQ (applied[0]["decision"].toString(), "applied");
    EXPECT_EQ (applied[0]["source"].toString(), "human_click");
    EXPECT_EQ ((int) applied[0]["nid"], (int) nid);
    EXPECT_EQ ((int) applied[0]["slot"], 0);
    EXPECT_DOUBLE_EQ ((double) applied[0]["to_db"], -12.0);
}

TEST (SupervisorApply, RefusalsAreLoggedAndMoveNothing)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -6.0);
    (void) s.rig.drain();

    // Autonomous: the LLM may not apply by itself below Act (this rig runs at Suggest).
    auto id = s.show (deepenP (nid, 1000.0, -12.0));
    auto out = s.sup->applyShownProposal (id, AiApplySource::Autonomous);
    EXPECT_FALSE (out.applied);
    EXPECT_EQ (out.refusal, AiRefusal::ModeBelowAct);
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -6.0);
    EXPECT_EQ (s.sup->proposals().size(), 1u) << "a refused apply leaves the proposal on the book";

    // Wrong engine mode.
    s.engineMode = AiEngineMode::Bypass;
    EXPECT_EQ (s.sup->applyShownProposal (id, AiApplySource::HumanClick).refusal, AiRefusal::EngineNotAuto);
    s.engineMode = AiEngineMode::Soundcheck;
    EXPECT_EQ (s.sup->applyShownProposal (id, AiApplySource::HumanClick).refusal, AiRefusal::EngineNotAuto);
    s.engineMode = AiEngineMode::Auto;
    s.measuring = true;
    EXPECT_EQ (s.sup->applyShownProposal (id, AiApplySource::HumanClick).refusal, AiRefusal::Measuring);
    s.measuring = false;

    // An id that is not on the book.
    EXPECT_FALSE (s.sup->applyShownProposal (9999, AiApplySource::HumanClick).applied);

    // A world-changing event after the proposal was accepted.
    s.sup->invalidate();
    EXPECT_EQ (s.sup->applyShownProposal (id, AiApplySource::HumanClick).refusal, AiRefusal::StaleGeneration);

    s.rig.flush();
    EXPECT_TRUE (s.rig.drain().empty());
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -6.0);
    EXPECT_TRUE (s.sup->aiLedger().empty());
    for (const auto& d : s.events ("ai_decision"))
        EXPECT_EQ (d["decision"].toString(), "refused");
    EXPECT_GE (s.events ("ai_decision").size(), 5u);
}

// A proposal the controller refuses under its own lock (the snapshot the validator
// read was one block old) is refused there, logged, and moves nothing.
TEST (SupervisorApply, TheControllerHasTheLastWord)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -6.0);
    const auto id = s.show (deepenP (nid, 1000.0, -12.0));
    (void) s.rig.drain();
    // The detector deepens the notch between the snapshot and the click.
    ASSERT_TRUE (s.rig.controller.retuneForTest (0, 0, -12.0, NotchController::RetuneReason::Deepen));
    s.rig.flush();
    (void) s.rig.drain();

    const auto out = s.sup->applyShownProposal (id, AiApplySource::HumanClick);
    EXPECT_FALSE (out.applied);
    ASSERT_TRUE (out.controllerStatus.has_value());
    EXPECT_EQ (*out.controllerStatus, Status::NotDeeper);
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -12.0);
    s.rig.flush();
    EXPECT_TRUE (s.rig.drain().empty());
    EXPECT_TRUE (s.sup->aiLedger().empty());
}

TEST (SupervisorApply, ReleaseRateLimitsAreEnforcedAcrossTheApp)
{
    SupRig s;
    const auto a = s.rig.place (0, 1000.0, -6.0);
    const auto b = s.rig.place (1, 2000.0, -6.0);
    const auto c = s.rig.place (2, 3000.0, -12.0);   // deep enough that the ordinary ladder leaves it alone for the whole test
    const auto ia = s.show (releaseP (a, 1000.0));
    const auto ib = s.show (releaseP (b, 2000.0));
    const auto ic = s.show (releaseP (c, 3000.0));

    ASSERT_TRUE (s.sup->applyShownProposal (ia, AiApplySource::HumanClick).applied);
    // One AI release in flight per slot.
    s.rig.pump (s.rig.noise.hop());               // the snapshot now shows the running release
    EXPECT_EQ (s.sup->applyShownProposal (ib, AiApplySource::HumanClick).refusal, AiRefusal::ReleaseRunning);

    s.rig.pumpQuiet (15000.0);                    // -6: waits one step, then clears
    ASSERT_FALSE (s.rig.controller.activeForTest (0, 0));
    s.supMs += 60 * 1000;                         // 60 s later: too soon
    EXPECT_EQ (s.sup->applyShownProposal (ib, AiApplySource::HumanClick).refusal, AiRefusal::ReleaseTooSoon);
    s.supMs += 61 * 1000;                         // 121 s after the first
    s.rig.pump (s.rig.noise.hop());               // a fresh snapshot
    ASSERT_TRUE (s.sup->applyShownProposal (ib, AiApplySource::HumanClick).applied);

    s.rig.pumpQuiet (15000.0);
    ASSERT_FALSE (s.rig.controller.activeForTest (0, 1));
    s.supMs += 121 * 1000;
    s.rig.pump (s.rig.noise.hop());
    // The third release of the same call.
    EXPECT_EQ (s.sup->applyShownProposal (ic, AiApplySource::HumanClick).refusal, AiRefusal::TooManyReleasesInTurn);
    EXPECT_TRUE (s.rig.controller.activeForTest (0, 2));
}

TEST (SupervisorApply, AnInvalidatingEventCancelsARunningReleaseButKeepsTheDepth)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -18.0);
    const auto id = s.show (releaseP (nid, 1000.0));
    ASSERT_TRUE (s.sup->applyShownProposal (id, AiApplySource::HumanClick).applied);
    s.rig.pumpQuiet (10500.0);
    ASSERT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -12.0);
    ASSERT_TRUE (s.rig.controller.supervisorReleaseForTest (0, 0));

    s.sup->invalidate();   // BYPASS, a preset load, a device restart...

    EXPECT_FALSE (s.rig.controller.supervisorReleaseForTest (0, 0));
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -12.0) << "cancelling re-deepens nothing";
    ASSERT_EQ (s.sup->aiLedger().size(), 1u);
    EXPECT_EQ (s.sup->aiLedger()[0].state, AiEntryState::Superseded);
}

// ===========================================================================
// Undo (spec 5.4).
// ===========================================================================

TEST (Undo, DeepenRestoresFromDb)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -6.0);
    const auto applied = s.sup->applyShownProposal (s.show (deepenP (nid, 1000.0, -12.0)), AiApplySource::HumanClick);
    ASSERT_TRUE (applied.applied);
    s.rig.pump (s.rig.noise.hop());
    ASSERT_DOUBLE_EQ (s.rig.controller.deepestDbForTest (0, 0), -12.0);
    (void) s.rig.drain();
    s.rig.events.clear();

    const auto out = s.sup->undoAiEntry (applied.entryId);
    EXPECT_TRUE (out.undone);
    EXPECT_EQ (out.state, AiEntryState::Undone);
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -6.0);
    EXPECT_DOUBLE_EQ (s.rig.controller.deepestDbForTest (0, 0), -6.0)
        << "the memory must follow, or the undone depth returns through a reclamp";
    s.rig.flush();
    const auto cmds = s.rig.drain();
    ASSERT_EQ (cmds.size(), 1u);
    EXPECT_FLOAT_EQ (cmds[0].depthDB, -6.0f);
    ASSERT_EQ (s.rig.eventsOf (Ev::Kind::Retune).size(), 1u);
    EXPECT_EQ (s.rig.eventsOf (Ev::Kind::Retune)[0].retuneReason, NotchController::RetuneReason::Undo);
    EXPECT_EQ (s.rig.eventsOf (Ev::Kind::Retune)[0].author, Author::Human);
    EXPECT_EQ (s.sup->aiLedger()[0].state, AiEntryState::Undone);

    // Twice is a no-op.
    EXPECT_FALSE (s.sup->undoAiEntry (applied.entryId).undone);
    s.rig.flush();
    EXPECT_TRUE (s.rig.drain().empty());
}

TEST (Undo, DeepenSupersededWhenDepthChanged)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -6.0);
    const auto applied = s.sup->applyShownProposal (s.show (deepenP (nid, 1000.0, -12.0)), AiApplySource::HumanClick);
    ASSERT_TRUE (applied.applied);
    (void) s.rig.drain();

    // The detector deepens it further: the AI's depth is no longer the notch's depth.
    ASSERT_TRUE (s.rig.controller.retuneForTest (0, 0, -18.0, NotchController::RetuneReason::Deepen));
    s.rig.flush();
    (void) s.rig.drain();
    const auto out = s.sup->undoAiEntry (applied.entryId);
    EXPECT_FALSE (out.undone);
    EXPECT_EQ (out.state, AiEntryState::Superseded);
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -18.0);
    s.rig.flush();
    EXPECT_TRUE (s.rig.drain().empty());
}

// Depth equality alone is not enough: deepen -> deeper -> back to the same depth
// is a different notch history (a revision stamp tells them apart).
TEST (Undo, DeepenSupersededWhenTheDepthCameBackByAnotherRoute)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -6.0);
    const auto applied = s.sup->applyShownProposal (s.show (deepenP (nid, 1000.0, -12.0)), AiApplySource::HumanClick);
    ASSERT_TRUE (applied.applied);
    ASSERT_TRUE (s.rig.controller.retuneForTest (0, 0, -18.0, NotchController::RetuneReason::Deepen));
    ASSERT_TRUE (s.rig.controller.retuneForTest (0, 0, -12.0, NotchController::RetuneReason::Release));
    (void) s.rig.drain();
    ASSERT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -12.0);

    EXPECT_EQ (s.sup->undoAiEntry (applied.entryId).state, AiEntryState::Superseded);
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -12.0);
}

TEST (Undo, SupersededWhenTheNotchIsGone)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -6.0);
    const auto applied = s.sup->applyShownProposal (s.show (deepenP (nid, 1000.0, -12.0)), AiApplySource::HumanClick);
    ASSERT_TRUE (applied.applied);
    s.rig.controller.clearAll();   // CLEAR ALL
    s.rig.flush();
    EXPECT_EQ (s.sup->undoAiEntry (applied.entryId).state, AiEntryState::Superseded);
}

TEST (Undo, HoldCancels)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -12.0);
    const auto applied = s.sup->applyShownProposal (s.show (holdP (nid, 1000.0, 300)), AiApplySource::HumanClick);
    ASSERT_TRUE (applied.applied);
    EXPECT_GT (s.rig.controller.aiHoldUntilLiveMsForTest (0, 0), 0.0);
    s.rig.pumpQuiet (5000.0);
    const double frozen = s.rig.controller.quietMsForTest (0, 0);

    const auto out = s.sup->undoAiEntry (applied.entryId);
    EXPECT_TRUE (out.undone);
    EXPECT_DOUBLE_EQ (s.rig.controller.aiHoldUntilLiveMsForTest (0, 0), 0.0);
    s.rig.pumpQuiet (5000.0);
    EXPECT_GT (s.rig.controller.quietMsForTest (0, 0), frozen + 4000.0) << "the quiet clock did not restart";
}

TEST (Undo, ReleaseInProgressRestores)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -18.0);
    const auto applied = s.sup->applyShownProposal (s.show (releaseP (nid, 1000.0)), AiApplySource::HumanClick);
    ASSERT_TRUE (applied.applied);
    s.rig.pumpQuiet (10500.0);
    ASSERT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -12.0);
    ASSERT_EQ (s.rig.controller.releasedStepsForTest (0, 0), 1);
    (void) s.rig.drain();
    s.rig.events.clear();

    const auto out = s.sup->undoAiEntry (applied.entryId);
    EXPECT_TRUE (out.undone);
    EXPECT_FALSE (s.rig.controller.supervisorReleaseForTest (0, 0));
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -18.0) << "back to the depth it had at the click";
    EXPECT_EQ (s.rig.controller.releasedStepsForTest (0, 0), 0);
    s.rig.flush();
    ASSERT_EQ (s.rig.eventsOf (Ev::Kind::Retune).size(), 1u);
    EXPECT_EQ (s.rig.eventsOf (Ev::Kind::Retune)[0].retuneReason, NotchController::RetuneReason::Undo);
    EXPECT_EQ (s.rig.eventsOf (Ev::Kind::Retune)[0].author, Author::Human);

    // The ladder is the ordinary one again: nothing climbs for 30 s.
    s.rig.pumpQuiet (25000.0);
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -18.0);
}

TEST (Undo, ReleaseUndoNeverGoesPastTheLiveCeiling)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -18.0);
    const auto applied = s.sup->applyShownProposal (s.show (releaseP (nid, 1000.0)), AiApplySource::HumanClick);
    ASSERT_TRUE (applied.applied);
    s.rig.pumpQuiet (10500.0);
    ASSERT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -12.0);
    s.rig.controller.setNotchDefaults (30.0, -14.0);   // the slider came UP while it released
    EXPECT_TRUE (s.sup->undoAiEntry (applied.entryId).undone);
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -14.0) << "restored past the ceiling";
}

TEST (Undo, CompletedReleaseIsNotUndoable)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -12.0);
    const auto applied = s.sup->applyShownProposal (s.show (releaseP (nid, 1000.0)), AiApplySource::HumanClick);
    ASSERT_TRUE (applied.applied);
    s.rig.pumpQuiet (30000.0);
    ASSERT_FALSE (s.rig.controller.activeForTest (0, 0));
    (void) s.rig.drain();
    s.rig.events.clear();

    s.sup->tick();   // the ledger notices
    EXPECT_EQ (s.sup->aiLedger()[0].state, AiEntryState::NotUndoable);
    const auto out = s.sup->undoAiEntry (applied.entryId);
    EXPECT_FALSE (out.undone);
    EXPECT_EQ (out.state, AiEntryState::NotUndoable);
    s.rig.flush();
    EXPECT_TRUE (s.rig.drain().empty()) << "an undo must not re-create a cleared notch";
    EXPECT_FALSE (s.rig.controller.activeForTest (0, 0));
    EXPECT_STREQ (aiEntryStateName (AiEntryState::NotUndoable), "not_undoable");
}

TEST (Undo, AllRunsInReverse)
{
    SupRig s;
    const auto a = s.rig.place (0, 1000.0, -6.0);
    const auto b = s.rig.place (1, 2000.0, -12.0);
    const auto e1 = s.sup->applyShownProposal (s.show (deepenP (a, 1000.0, -12.0)), AiApplySource::HumanClick);
    const auto e2 = s.sup->applyShownProposal (s.show (holdP (b, 2000.0)), AiApplySource::HumanClick);
    s.rig.pump (s.rig.noise.hop());
    const auto e3 = s.sup->applyShownProposal (s.show (deepenP (a, 1000.0, -18.0)), AiApplySource::HumanClick);
    ASSERT_TRUE (e1.applied && e2.applied && e3.applied);
    ASSERT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -18.0);
    s.logs.clear();

    EXPECT_EQ (s.sup->undoAllAi(), 3);
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -6.0);
    EXPECT_DOUBLE_EQ (s.rig.controller.aiHoldUntilLiveMsForTest (0, 1), 0.0);

    const auto undone = s.events ("ai_decision");
    ASSERT_EQ (undone.size(), 3u);
    EXPECT_EQ ((int) undone[0]["entry"], (int) e3.entryId) << "newest first";
    EXPECT_EQ ((int) undone[1]["entry"], (int) e2.entryId);
    EXPECT_EQ ((int) undone[2]["entry"], (int) e1.entryId);
    for (const auto& d : undone)
        EXPECT_EQ (d["decision"].toString(), "undone");
    for (const auto& e : s.sup->aiLedger())
        EXPECT_EQ (e.state, AiEntryState::Undone);
}

// D7: taking back an AI deepen while the bin rings is a human action and is allowed;
// the outcome says the slot was ringing so part 2 can show a chip.
TEST (Undo, WhileTheBinRingsIsAllowedAndReportsIt)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -6.0);
    const auto applied = s.sup->applyShownProposal (s.show (deepenP (nid, 1000.0, -12.0)), AiApplySource::HumanClick);
    ASSERT_TRUE (applied.applied);
    s.rig.controller.setRingRiskOverrideForTest (std::make_pair (true, 0.6f));
    const auto out = s.sup->undoAiEntry (applied.entryId);
    EXPECT_TRUE (out.undone);
    EXPECT_TRUE (out.ringing);
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -6.0);
}

// ===========================================================================
// 10k random commands: nothing an apply does can emit a direct clear, a shallower
// set, a depth above 0 dB, a depth past the ceiling or a Q change.
// ===========================================================================

TEST (SupervisorApply, NeverEmitsShallowerSetOrClearDirectly)
{
    Rig r;   // the tap stays DEAD: the ladder is inert, so every command in the ring is an apply's
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    struct Placed { int lane, index; double hz; double depth; NotchController::Origin origin; };
    const Placed placed[] = {
        { 0, 0,  500.0,  -6.0, NotchController::Origin::Detector },
        { 0, 1, 1000.0, -12.0, NotchController::Origin::Detector },
        { 0, 2, 2000.0, -18.0, NotchController::Origin::Detector },
        { 0, 3, 4000.0, -24.0, NotchController::Origin::Detector },
        { 0, 4, 6000.0, -12.0, NotchController::Origin::Preset },
        { 0, 5, 8000.0,  -6.0, NotchController::Origin::Manual },
    };
    for (const auto& p : placed)
        ASSERT_TRUE (r.controller.setNotch (p.lane, p.index, p.hz, 30.0, p.depth, p.origin));
    r.flush();
    (void) r.drain();
    r.events.clear();
    // The controller's nids are 1..6 in placement order; prove it rather than assume it.
    for (int k = 0; k < 6; ++k)
        ASSERT_TRUE (r.controller.probeNotchByNid ((std::uint32_t) (k + 1)).found) << k;

    std::mt19937 rng { 20261202u };
    const auto pick = [&] (auto... xs)
    {
        const double arr[] = { (double) xs... };
        return arr[rng() % (sizeof (arr) / sizeof (arr[0]))];
    };
    int okDeepen = 0, okHold = 0, okRelease = 0, okUndo = 0;

    for (int iter = 0; iter < 10000; ++iter)
    {
        const int op = (int) (rng() % 6);
        const bool validNid = rng() % 10 < 7;
        const std::uint32_t nid = validNid ? (std::uint32_t) (1 + rng() % 6)
                                           : (std::uint32_t) pick (0.0, 7.0, 99.0, 4294967295.0, (double) (rng() & 0xffff));
        const int k = (int) nid - 1;
        const bool real = validNid && k >= 0 && k < 6;
        const double realHz = real ? placed[k].hz : 1000.0;
        const double hz = rng() % 10 < 6 ? realHz : pick (nan, inf, -inf, 0.0, -5.0, 1e9, realHz * 1.001, realHz + 100.0, 3.0);
        const double depthNow = real ? r.controller.depthDbForTest (placed[k].lane, placed[k].index) : 0.0;
        const double ceilNow = real ? r.controller.ceilingDbForTest (placed[k].lane, placed[k].index) : -24.0;
        const std::uint32_t revNow = real ? r.controller.revisionForTest (placed[k].lane, placed[k].index) : 0u;

        // The target is a legal next rung half of the time, garbage the rest.
        double target = pick (nan, inf, -inf, 3.0, 0.0, -100.0, -6.0, -12.0, -18.0, -24.0, -7.3,
                              (double) (-30.0 + 35.0 * (double) (rng() % 1000) / 1000.0));
        if (rng() % 2 == 0 && real)
            target = NotchController::nextDeeperRungDb (depthNow, ceilNow);

        NotchController::AiApplyResult res;
        bool isApply = true, isDeepen = false;
        switch (op)
        {
            case 0: res = r.controller.retuneNotch (nid, hz, target, Author::Llm); isDeepen = true;
                    if (res.ok()) ++okDeepen; break;
            case 1: res = r.controller.holdNotch (nid, hz, (int) pick (-1, 0, 29, 30, 120, 600, 601, 2147483647.0, -2147483648.0), Author::Llm);
                    if (res.ok()) ++okHold; break;
            case 2: res = r.controller.requestRelease (nid, hz, Author::Llm);
                    if (res.ok()) ++okRelease; break;
            case 3: isApply = false;
                    res = r.controller.undoRetune (nid, rng() % 2 ? depthNow : pick (nan, 0.0, -50.0, depthNow + 6.0),
                                                   rng() % 2 ? revNow : (std::uint32_t) pick (0.0, (double) revNow + 1.0, 4294967295.0),
                                                   pick (nan, inf, depthNow + 6.0, 0.0, 3.0, -30.0, depthNow - 1.0, depthNow),
                                                   pick (nan, -6.0, -24.0, 5.0, depthNow),
                                                   Author::Human);
                    if (res.ok()) ++okUndo; break;
            case 4: isApply = false;
                    res = r.controller.cancelHold (nid);
                    break;
            default: isApply = false;
                    res = r.controller.cancelRelease (nid, pick (nan, inf, depthNow - 6.0, depthNow, 0.0, 3.0, -100.0,
                                                                 depthNow - 18.0, depthNow + 6.0),
                                                      Author::Human);
                    break;
        }
        r.flush();
        const auto cmds = r.drain();

        for (const auto& c : cmds)
        {
            ASSERT_EQ (c.type, NotchCommandType::Set) << "an apply path emitted a direct Clear (iter " << iter << ")";
            ASSERT_TRUE (std::isfinite (c.depthDB) && std::isfinite (c.frequency) && std::isfinite (c.Q));
            ASSERT_LE (c.depthDB, 0.0f) << "above 0 dB (iter " << iter << ")";
            ASSERT_GE (c.depthDB, -24.0f);
            ASSERT_TRUE (real) << "a command for a notch that was not addressed";
            ASSERT_EQ (c.frequency, (float) placed[k].hz) << "the frequency moved";
            ASSERT_EQ (c.Q, 30.0f) << "the Q moved (that resets the filter)";
            ASSERT_EQ (c.channel, placed[k].lane);
            ASSERT_EQ (c.index, placed[k].index);
        }
        if (isApply)
        {
            if (! res.ok() || ! isDeepen)
                ASSERT_TRUE (cmds.empty()) << "op " << op << " refused/hold/release emitted a command (iter " << iter << ")";
            else
            {
                ASSERT_EQ (cmds.size(), 1u);
                ASSERT_LT (cmds[0].depthDB, (float) depthNow) << "an apply made a notch SHALLOWER (iter " << iter << ")";
                ASSERT_GE (cmds[0].depthDB, (float) ceilNow - 0.001f) << "past the ceiling (iter " << iter << ")";
            }
        }
        else
        {
            ASSERT_LE (cmds.size(), 1u);
            if (op == 5 && ! cmds.empty())
            {
                ASSERT_LT (cmds[0].depthDB, (float) depthNow) << "a cancelled release re-deepens only";
                ASSERT_GE (cmds[0].depthDB, (float) ceilNow - 0.001f) << "a release undo past the ceiling (iter " << iter << ")";
                ASSERT_LE (depthNow - cmds[0].depthDB, 6.001) << "a release undo re-deepened more than ONE rung (iter " << iter << ")";
            }
            if (op == 3 && ! cmds.empty())
            {
                ASSERT_GT (cmds[0].depthDB, (float) depthNow) << "an undo only gives depth back";
                ASSERT_LT (cmds[0].depthDB, 0.0f) << "an undo restored to 0 dB (iter " << iter << ")";
                ASSERT_LE (cmds[0].depthDB - depthNow, 6.001) << "an undo gave back more than ONE rung (iter " << iter << ")";
            }
        }
        // Whatever happened, nothing was cleared and every notch is inside the window.
        for (int q = 0; q < 6; ++q)
        {
            const auto pr = r.controller.probeNotchByNid ((std::uint32_t) (q + 1));
            ASSERT_TRUE (pr.found) << "notch " << q << " disappeared (iter " << iter << ")";
            ASSERT_LE (pr.depthDb, 0.0);
            ASSERT_GE (pr.depthDb, -24.0);
        }
    }
    EXPECT_TRUE (r.eventsOf (Ev::Kind::Clear).empty());
    EXPECT_TRUE (r.eventsOf (Ev::Kind::Set).empty()) << "an apply re-closed a placement";
    // Teeth: the fuzz reached the accept paths of every entry point, not only the refusals.
    EXPECT_GE (okDeepen, 3);
    EXPECT_GT (okHold, 5);
    EXPECT_GT (okRelease, 5);
    EXPECT_GT (okUndo, 5);
}

// ===========================================================================
// Suggest mode: with no apply call, nothing reaches a notch.
// ===========================================================================

TEST (AiMode, SuggestNeverAppliesOnItsOwnAndAnExplicitApplyDoes)
{
    SupRig s;   // controllerFor IS wired: the door exists, nothing may open it
    const auto a = s.rig.place (0, 1000.0, -6.0);
    const auto b = s.rig.place (1, 2000.0, -12.0);
    const auto c = s.rig.place (2, 3000.0, -6.0);
    (void) s.rig.drain();
    s.rig.events.clear();
    s.show (deepenP (a, 1000.0, -12.0));
    s.show (holdP (b, 2000.0));
    s.show (releaseP (c, 3000.0));
    ASSERT_EQ (s.sup->proposals().size(), 3u);

    const auto snapshotOf = [&]
    {
        std::vector<std::array<double, 4>> v;
        for (int i = 0; i < 3; ++i)
            v.push_back ({ s.rig.controller.depthDbForTest (0, i), s.rig.controller.deepestDbForTest (0, i),
                           s.rig.controller.aiHoldUntilLiveMsForTest (0, i),
                           s.rig.controller.supervisorReleaseForTest (0, i) ? 1.0 : 0.0 });
        return v;
    };
    const auto before = snapshotOf();
    for (int i = 0; i < 400; ++i)   // ~7 minutes of supervisor ticks
    {
        s.supMs += 1000;
        s.sup->tick();
        s.rig.flush();
    }
    EXPECT_EQ (s.sup->proposals().size(), 3u) << "teeth: the proposals were still on the book";
    EXPECT_TRUE (s.rig.drain().empty()) << "Suggest queued a command with no apply call";
    EXPECT_TRUE (s.rig.events.empty());
    EXPECT_TRUE (snapshotOf() == before);
    EXPECT_TRUE (s.sup->aiLedger().empty());

    // The negative control: the same rig, one explicit apply, and the stream DOES change.
    ASSERT_TRUE (s.sup->applyShownProposal (s.shown[0].id, AiApplySource::HumanClick).applied);
    s.rig.flush();
    EXPECT_FALSE (s.rig.drain().empty());
    EXPECT_FALSE (snapshotOf() == before);
}

// ===========================================================================
// Fix round 2 (D18).
// ===========================================================================

TEST (AiAction, RefusesADeepenOrHoldOnAReleasingNotchAndASecondHold)
{
    auto releasing = liveNotch();
    releasing.supervisorRelease = true;
    EXPECT_EQ (check (deepenP (5, 1000.0, -12.0), { releasing }), AiRefusal::NotchReleasing);
    EXPECT_EQ (check (holdP (5, 1000.0), { releasing }), AiRefusal::NotchReleasing);

    auto held = liveNotch();
    held.held = true;
    EXPECT_EQ (check (holdP (5, 1000.0), { held }), AiRefusal::HoldAlreadyActive);
    EXPECT_FALSE (check (deepenP (5, 1000.0, -12.0), { held }).has_value()) << "a deepen under a hold is fine";
    EXPECT_FALSE (check (holdP (5, 1000.0), { liveNotch() }).has_value());
}

TEST (SupervisorApply, ASecondHoldIsRefusedUntilTheFirstIsTakenBack)
{
    Rig r;
    const auto nid = r.place (0, 1000.0, -12.0);
    ASSERT_TRUE (r.controller.holdNotch (nid, 1000.0, 60, Author::Llm).ok());
    const double until = r.controller.aiHoldUntilLiveMsForTest (0, 0);
    EXPECT_EQ (r.controller.holdNotch (nid, 1000.0, 600, Author::Llm).status, Status::HoldAlreadyActive);
    EXPECT_DOUBLE_EQ (r.controller.aiHoldUntilLiveMsForTest (0, 0), until) << "a refused second hold still moved the first";
    ASSERT_TRUE (r.controller.cancelHold (nid).ok());
    EXPECT_TRUE (r.controller.holdNotch (nid, 1000.0, 600, Author::Llm).ok());
}

TEST (SupervisorRelease, AClickRightAfterAnOrdinaryLadderStepStillWaitsAFullTenSeconds)
{
    Rig r;
    const auto nid = r.place (0, 1000.0, -24.0);
    r.pumpQuiet (30500.0);   // the ORDINARY ladder gives the first rung back
    ASSERT_DOUBLE_EQ (r.controller.depthDbForTest (0, 0), -18.0);
    r.events.clear();

    ASSERT_TRUE (r.controller.requestRelease (nid, 1000.0, Author::Llm).ok());
    r.pumpQuiet (9000.0);
    EXPECT_DOUBLE_EQ (r.controller.depthDbForTest (0, 0), -18.0) << "a second rung came within 10 s of the click";
    r.pumpQuiet (1800.0);
    EXPECT_DOUBLE_EQ (r.controller.depthDbForTest (0, 0), -12.0);
    ASSERT_FALSE (r.eventsOf (Ev::Kind::Retune).empty());
    EXPECT_EQ (r.eventsOf (Ev::Kind::Retune)[0].author, Author::Llm);
}

TEST (Undo, TheRestoreDepthIsBelowZeroAndAtMostOneRungShallower)
{
    Rig r;
    const auto nid = r.place (0, 1000.0, -18.0);
    const auto pr = r.controller.probeNotchByNid (nid);
    ASSERT_TRUE (pr.found);
    const auto rev = pr.revision;
    const auto tryUndo = [&] (double restore)
    {
        return r.controller.undoRetune (nid, -18.0, rev, restore, -18.0, Author::Human).status;
    };
    EXPECT_EQ (tryUndo (0.0), Status::StateChanged) << "an undo restored the notch to 0 dB";
    EXPECT_EQ (tryUndo (-6.0), Status::StateChanged) << "an undo gave back two rungs at once";
    EXPECT_DOUBLE_EQ (r.controller.depthDbForTest (0, 0), -18.0);
    EXPECT_EQ (tryUndo (-12.0), Status::Ok);
    EXPECT_DOUBLE_EQ (r.controller.depthDbForTest (0, 0), -12.0);
}

TEST (Undo, AReleaseUndoGivesBackOneRungAtATime)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -24.0);
    const auto applied = s.sup->applyShownProposal (s.show (releaseP (nid, 1000.0)), AiApplySource::HumanClick);
    ASSERT_TRUE (applied.applied);
    s.rig.pumpQuiet (20500.0);
    ASSERT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -12.0) << "setup: two rungs climbed";
    EXPECT_TRUE (s.sup->undoAiEntry (applied.entryId).undone);
    EXPECT_FALSE (s.rig.controller.supervisorReleaseForTest (0, 0));
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -18.0)
        << "the undo jumped two rungs back instead of one (a multi-rung re-deepen)";
}

TEST (Undo, AnOlderEntryWaitsForTheNewerOneOnTheSameNotch)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -6.0);
    const auto a = s.sup->applyShownProposal (s.show (deepenP (nid, 1000.0, -12.0)), AiApplySource::HumanClick);
    s.rig.pump (s.rig.noise.hop());
    s.forget();
    const auto b = s.sup->applyShownProposal (s.show (deepenP (nid, 1000.0, -18.0)), AiApplySource::HumanClick);
    ASSERT_TRUE (a.applied && b.applied);
    ASSERT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -18.0);
    s.logs.clear();
    s.rig.flush();
    (void) s.rig.drain();

    const auto refused = s.sup->undoAiEntry (a.entryId);
    EXPECT_FALSE (refused.undone);
    EXPECT_EQ (refused.blocked, AiApplyLedger::Block::NewerFirst);
    EXPECT_EQ (refused.state, AiEntryState::Applied) << "a blocked undo must leave the entry undoable";
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -18.0);
    EXPECT_TRUE (AiApplyLedger::blockedByNewer (s.sup->aiLedger(), s.sup->aiLedger()[0]));
    EXPECT_FALSE (AiApplyLedger::blockedByNewer (s.sup->aiLedger(), s.sup->aiLedger()[1]));
    s.rig.flush();
    EXPECT_TRUE (s.rig.drain().empty());
    const auto d = s.events ("ai_decision");
    ASSERT_EQ (d.size(), 1u);
    EXPECT_EQ (d[0]["decision"].toString(), "undo_refused");
    EXPECT_EQ (d[0]["refusal"].toString(), "newer_entry_first");
    EXPECT_FALSE (d[0].hasProperty ("undo")) << "the old refused+undo:true shape is gone";

    // Newest first works, then the older one.
    EXPECT_TRUE (s.sup->undoAiEntry (b.entryId).undone);
    EXPECT_TRUE (s.sup->undoAiEntry (a.entryId).undone);
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -6.0);
}

TEST (Undo, UndoAllStillTakesBothBackToTheOriginalDepth)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -6.0);
    const auto a = s.sup->applyShownProposal (s.show (deepenP (nid, 1000.0, -12.0)), AiApplySource::HumanClick);
    s.rig.pump (s.rig.noise.hop());
    s.forget();
    const auto b = s.sup->applyShownProposal (s.show (deepenP (nid, 1000.0, -18.0)), AiApplySource::HumanClick);
    ASSERT_TRUE (a.applied && b.applied);
    EXPECT_EQ (s.sup->undoAllAi(), 2);
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -6.0);
    for (const auto& e : s.sup->aiLedger())
        EXPECT_EQ (e.state, AiEntryState::Undone);
}

TEST (Undo, IsRefusedWhileLaneMMeasuresOrTheEngineIsInSoundcheckButNotInBypass)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -6.0);
    const auto applied = s.sup->applyShownProposal (s.show (deepenP (nid, 1000.0, -12.0)), AiApplySource::HumanClick);
    ASSERT_TRUE (applied.applied);
    s.rig.pump (s.rig.noise.hop());
    (void) s.rig.drain();
    s.logs.clear();

    s.measuring = true;
    auto out = s.sup->undoAiEntry (applied.entryId);
    EXPECT_FALSE (out.undone);
    EXPECT_EQ (out.blocked, AiApplyLedger::Block::Measuring);
    EXPECT_EQ (out.state, AiEntryState::Applied);
    EXPECT_EQ (s.sup->undoAllAi(), 0);
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -12.0);
    s.measuring = false;

    s.engineMode = AiEngineMode::Soundcheck;
    out = s.sup->undoAiEntry (applied.entryId);
    EXPECT_EQ (out.blocked, AiApplyLedger::Block::EngineSoundcheck);
    EXPECT_EQ (s.sup->undoAllAi(), 0);
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -12.0);
    s.rig.flush();
    EXPECT_TRUE (s.rig.drain().empty());

    const auto d = s.events ("ai_decision");
    ASSERT_GE (d.size(), 4u);
    for (const auto& v : d)
        EXPECT_EQ (v["decision"].toString(), "undo_refused");
    EXPECT_EQ (d[0]["refusal"].toString(), "measuring");

    // BYPASS: the taps still feed the detector and a person is at the desk -- allowed.
    s.engineMode = AiEngineMode::Bypass;
    EXPECT_TRUE (s.sup->undoAiEntry (applied.entryId).undone);
    EXPECT_DOUBLE_EQ (s.rig.controller.depthDbForTest (0, 0), -6.0);
}

TEST (SupervisorApply, AFailedUndoIsLoggedAsUndoRefusedNotAsARefusedApply)
{
    SupRig s;
    const auto nid = s.rig.place (0, 1000.0, -6.0);
    const auto applied = s.sup->applyShownProposal (s.show (deepenP (nid, 1000.0, -12.0)), AiApplySource::HumanClick);
    ASSERT_TRUE (applied.applied);
    ASSERT_TRUE (s.rig.controller.retuneForTest (0, 0, -18.0, NotchController::RetuneReason::Deepen));
    s.rig.flush();
    s.logs.clear();
    EXPECT_FALSE (s.sup->undoAiEntry (applied.entryId).undone);
    const auto d = s.events ("ai_decision");
    ASSERT_EQ (d.size(), 1u);
    EXPECT_EQ (d[0]["decision"].toString(), "undo_refused");
    EXPECT_EQ (d[0]["refusal"].toString(), "state_changed");
    EXPECT_FALSE (d[0].hasProperty ("undo"));
    EXPECT_EQ ((int) d[0]["entry"], (int) applied.entryId);
}

TEST (SupervisorApply, EveryLedgerDemotionWritesALogLineWithItsEntry)
{
    // invalidated: a running release cancelled by a world-changing event.
    {
        SupRig s;
        const auto nid = s.rig.place (0, 1000.0, -18.0);
        const auto applied = s.sup->applyShownProposal (s.show (releaseP (nid, 1000.0)), AiApplySource::HumanClick);
        ASSERT_TRUE (applied.applied);
        s.rig.pumpQuiet (10500.0);
        s.logs.clear();
        s.sup->invalidate();
        const auto d = s.events ("ai_decision");
        ASSERT_EQ (d.size(), 1u);
        EXPECT_EQ (d[0]["decision"].toString(), "invalidated");
        EXPECT_EQ ((int) d[0]["entry"], (int) applied.entryId);
        EXPECT_EQ (d[0]["state"].toString(), "superseded");
    }
    // superseded: the notch moved on without the AI.
    {
        SupRig s;
        const auto nid = s.rig.place (0, 1000.0, -6.0);
        const auto applied = s.sup->applyShownProposal (s.show (deepenP (nid, 1000.0, -12.0)), AiApplySource::HumanClick);
        ASSERT_TRUE (applied.applied);
        ASSERT_TRUE (s.rig.controller.retuneForTest (0, 0, -18.0, NotchController::RetuneReason::Deepen));
        s.rig.flush();
        s.logs.clear();
        s.sup->tick();
        const auto d = s.events ("ai_decision");
        ASSERT_EQ (d.size(), 1u);
        EXPECT_EQ (d[0]["decision"].toString(), "superseded");
        EXPECT_EQ (d[0]["reason"].toString(), "notch_moved_on");
        EXPECT_EQ ((int) d[0]["entry"], (int) applied.entryId);
        s.logs.clear();
        s.supMs += 1000;
        s.sup->tick();
        EXPECT_TRUE (s.events ("ai_decision").empty()) << "a demotion is logged once, not on every tick";
    }
    // superseded: the supervisor release was cancelled by a ringing bin (the flag lowered in runOnce).
    {
        SupRig s;
        const auto nid = s.rig.place (0, 1000.0, -24.0);
        const auto applied = s.sup->applyShownProposal (s.show (releaseP (nid, 1000.0)), AiApplySource::HumanClick);
        ASSERT_TRUE (applied.applied);
        s.rig.pumpQuiet (10500.0);
        s.rig.controller.setRingRiskOverrideForTest (
            std::make_pair (true, NotchController::kRiskFreezeFraction * CandidateScorer::kConfirmScore));
        s.rig.pump (s.rig.noise.hop());
        ASSERT_FALSE (s.rig.controller.supervisorReleaseForTest (0, 0));
        s.logs.clear();
        s.sup->tick();
        const auto d = s.events ("ai_decision");
        ASSERT_EQ (d.size(), 1u);
        EXPECT_EQ (d[0]["decision"].toString(), "superseded");
        EXPECT_EQ (d[0]["reason"].toString(), "release_cancelled");
    }
}

TEST (SupervisorApply, VerdictsAreReadOnlyAndNeverReadTheApp)
{
    const auto build = [] (SupRig& s)
    {
        const auto nid = s.rig.place (0, 1000.0, -6.0);
        s.show (deepenP (nid, 1000.0, -12.0));
        s.show (holdP (nid, 1000.0));
    };
    const auto dump = [] (const SupRig& s)
    {
        juce::String out;
        for (const auto& v : s.logs)
            out << juce::JSON::toString (v, true) << "\n";
        return out;
    };
    SupRig a, b;
    build (a);
    build (b);

    // Before any tick there is nothing captured: refuse, and do not read the app to find out.
    const int before0 = a.readCalls;
    for (const auto& v : a.sup->applyVerdicts())
        EXPECT_EQ (v.refusal, AiRefusal::UnknownNid);
    EXPECT_EQ (a.readCalls, before0);

    a.sup->tick();
    b.sup->tick();
    const auto reference = b.sup->applyVerdicts();
    ASSERT_EQ (reference.size(), 2u);
    const int readsAfterTick = a.readCalls;
    for (int i = 0; i < 50; ++i)
        EXPECT_TRUE (a.sup->applyVerdicts() == reference) << i;
    EXPECT_EQ (a.readCalls, readsAfterTick) << "applyVerdicts() read the app (readAiState mutates the ring-risk hold)";

    // The next tick decides and logs exactly what it would have without the 50 calls.
    a.supMs += 1000;
    b.supMs += 1000;
    a.sup->tick();
    b.sup->tick();
    EXPECT_EQ (dump (a), dump (b));
    EXPECT_EQ (a.sup->proposals().size(), b.sup->proposals().size());
    EXPECT_TRUE (a.sup->applyVerdicts() == b.sup->applyVerdicts());
}

// ===========================================================================
// A property test with a LIVE tap: the ordinary ladder runs, tones come and go,
// ring risk rises and falls, and a person (apply / undo / undo all / slider /
// engine mode / lane M) interleaves with all of it. Nothing may ever get a notch
// into a state the apply path does not allow.
// ===========================================================================

TEST (SupervisorApply, LiveTapPropertyTestKeepsEveryRule)
{
    SupRig s;
    auto& r = s.rig;
    r.controller.setDetectionActive (true);
    std::mt19937 rng { 20261203u };
    const auto rnd = [&] (int n) { return (int) (rng() % (std::uint32_t) n); };

    // The set of frequencies the fuzz places notches at, and the tones it plays.
    const double freqs[] = { 500.0, 1007.8125, 2015.625, 3984.375, 6000.0 };
    const double ceilings[] = { -24.0, -18.0, -12.0 };
    SineSource tone;
    bool toneOn = false;

    // --- bookkeeping for the invariants --------------------------------------------------
    std::uint32_t generation = 1;
    const double tol = 2.0 * kBlockMs;
    std::map<std::uint32_t, double> lastShallowerLive;   // nid -> live ms of the previous shallower step (any author)
    std::map<std::uint32_t, double> clickLive;           // nid -> live ms of the latest supervisor-release click
    struct UndoExpect { std::uint32_t nid; double fromDb; };
    std::vector<UndoExpect> expectUndo;
    std::map<std::pair<int, int>, std::pair<float, float>> hzQ;   // (lane,index) -> (hz, q) since its placement
    int acceptDeepen = 0, acceptHold = 0, acceptRelease = 0;
    int undoDeepen = 0, undoHold = 0, undoRelease = 0, undoAllCalls = 0, undoAllItems = 0;
    int refusedNewer = 0, refusedBlocked = 0;
    int stepsLlm = 0, stepsLadder = 0, stepsHumanUndo = 0, deepenDetector = 0, clearsLlm = 0, ceilingEvents = 0;
    int releasesCancelledByRing = 0;
    std::string failure;

    const auto fail = [&] (const std::string& why) { if (failure.empty()) failure = why; };

    const auto processStep = [&]
    {
        const double live = r.controller.liveMsForTest();
        // Placements reset the frequency / Q tracking of their (lane, index).
        for (const auto& e : r.events)
            if (e.kind == Ev::Kind::Set || e.kind == Ev::Kind::Clear)
                hzQ.erase ({ e.lane, e.index });

        for (const auto& e : r.events)
        {
            const bool llm = e.author == Author::Llm;
            if (e.kind == Ev::Kind::Retune)
            {
                if (! (e.depthDb < 0.0f) || e.depthDb < -24.001f)
                    fail ("retune depth outside [-24, 0): " + std::to_string (e.depthDb));
                if (r.controller.activeForTest (e.lane, e.index)
                    && e.depthDb < (float) r.controller.ceilingDbForTest (e.lane, e.index) - 0.01f)
                    fail ("retune past the ceiling in force");
                if (e.retuneReason == NotchController::RetuneReason::Ceiling)
                    ++ceilingEvents;
                const bool shallower = e.depthDb > e.fromDepthDb + 0.001f;
                if (llm && ! shallower && e.depthDb < e.fromDepthDb - 6.01f)
                    fail ("an AI deepen of more than one rung");
                if (shallower)
                {
                    const double rise = (double) e.depthDb - (double) e.fromDepthDb;
                    if (llm)
                    {
                        if (e.retuneReason != NotchController::RetuneReason::Release)
                            fail ("an AI path made a notch shallower for a reason other than a release step");
                        if (std::fabs (rise - 6.0) > 0.01)
                            fail ("a release step that was not exactly one rung");
                        const auto lp = lastShallowerLive.find (e.nid);
                        if (lp != lastShallowerLive.end() && live - lp->second < NotchController::kReleaseStepMs - tol)
                            fail ("a release step sooner than 10 s after the previous shallower step");
                        const auto cl = clickLive.find (e.nid);
                        if (cl == clickLive.end() || live - cl->second < NotchController::kReleaseStepMs - tol)
                            fail ("a release step sooner than 10 s after the click");
                        ++stepsLlm;
                    }
                    else if (e.author == Author::Human && e.retuneReason == NotchController::RetuneReason::Undo)
                    {
                        // An undo restores EXACTLY the recorded from_db, < 0, at most one rung shallower.
                        bool matched = false;
                        for (std::size_t i = 0; i < expectUndo.size() && ! matched; ++i)
                            if (expectUndo[i].nid == e.nid && std::fabs (expectUndo[i].fromDb - (double) e.depthDb) < 1.0e-3)
                            {
                                matched = true;
                                expectUndo.erase (expectUndo.begin() + (std::ptrdiff_t) i);
                            }
                        if (! matched)
                            fail ("a shallower undo that restores something other than a recorded from_db");
                        if (! (e.depthDb < 0.0f))
                            fail ("an undo restored 0 dB");
                        if (rise > 6.01)
                            fail ("an undo gave back more than one rung");
                        ++stepsHumanUndo;
                    }
                    else if (e.author == Author::Detector)
                        ++stepsLadder;
                    else
                        fail ("a shallower step by an unexpected author");
                    lastShallowerLive[e.nid] = live;
                }
                else if (e.author == Author::Detector && e.retuneReason == NotchController::RetuneReason::Deepen)
                    ++deepenDetector;
                if (e.author == Author::Human && e.retuneReason == NotchController::RetuneReason::Undo && ! shallower
                    && (double) e.fromDepthDb - (double) e.depthDb > 6.01)
                    fail ("a release undo re-deepened more than one rung");
            }
            else if (e.kind == Ev::Kind::Clear)
            {
                if (e.author == Author::Human)
                    fail ("a supervisor / undo path cleared a notch");
                if (llm)
                {
                    if (e.reason != NotchController::ClearReason::SupervisorRelease)
                        fail ("an AI path cleared a notch other than by the final release step");
                    if (std::fabs (e.depthDb - (-6.0f)) > 0.01f)
                        fail ("a release clear from a depth other than the last rung");
                    const auto lp = lastShallowerLive.find (e.nid);
                    if (lp != lastShallowerLive.end() && live - lp->second < NotchController::kReleaseStepMs - tol)
                        fail ("the final release step sooner than 10 s after the previous shallower step");
                    const auto cl = clickLive.find (e.nid);
                    if (cl == clickLive.end() || live - cl->second < NotchController::kReleaseStepMs - tol)
                        fail ("the final release step sooner than 10 s after the click");
                    ++clearsLlm;
                }
                lastShallowerLive[e.nid] = live;
            }
        }

        const auto cmds = r.drain();
        for (const auto& c : cmds)
        {
            if (c.type == NotchCommandType::Set)
            {
                if (! (std::isfinite (c.depthDB) && c.depthDB < 0.0f && c.depthDB >= -24.0f))
                    fail ("a Set command outside [-24, 0): " + std::to_string (c.depthDB));
                const auto key = std::make_pair ((int) c.channel, (int) c.index);
                const auto it = hzQ.find (key);
                if (it == hzQ.end())
                    hzQ[key] = { c.frequency, c.Q };
                else if (it->second.first != c.frequency || it->second.second != c.Q)
                    fail ("a retune moved the frequency or the Q");
            }
            else
            {
                bool matched = false;
                for (const auto& e : r.events)
                    matched = matched || (e.kind == Ev::Kind::Clear && e.lane == c.channel && e.index == c.index);
                if (! matched)
                    fail ("a Clear command with no Clear event");
            }
        }
        r.events.clear();

        // The model itself.
        for (int idx = 0; idx < 8; ++idx)
            if (r.controller.activeForTest (0, idx))
            {
                const double d = r.controller.depthDbForTest (0, idx);
                if (! (d < 0.0 && d >= -24.0))
                    fail ("a live notch outside [-24, 0)");
                if (d < r.controller.ceilingDbForTest (0, idx) - 0.01)
                    fail ("a live notch past its ceiling");
            }
    };

    const auto advance = [&] (double ms)
    {
        const int hops = std::max (1, (int) std::lround (ms / kBlockMs));
        for (int i = 0; i < hops && failure.empty(); ++i)
        {
            r.pump (toneOn ? tone.hop() : r.noise.hop());
            s.supMs += 11;
            processStep();
        }
    };

    struct Active { std::uint32_t nid; double hz; int idx; };
    const auto actives = [&]
    {
        std::vector<Active> out;
        NotchController::SnapshotBuffer snap {};
        r.controller.copySnapshot (snap);
        for (std::uint32_t i = 0; i < snap.notchCount; ++i)
            out.push_back ({ snap.notches[i].nid, (double) snap.notches[i].frequency, snap.notches[i].index });
        return out;
    };

    const auto place = [&]
    {
        for (int tries = 0; tries < 6; ++tries)
        {
            const int idx = rnd (6);
            if (r.controller.activeForTest (0, idx))
                continue;
            const double depth = std::array<double, 3> { -6.0, -12.0, -18.0 }[(std::size_t) rnd (3)];
            if (r.controller.setNotch (0, idx, freqs[idx % 5], 30.0, depth, NotchController::Origin::Detector))
            {
                r.flush();
                processStep();
            }
            return;
        }
    };

    for (int i = 0; i < 4; ++i)
        place();
    r.pump (r.noise.hop());
    processStep();

    const auto recordUndo = [&] (const std::vector<AiLedgerEntry>& before)
    {
        for (const auto& b : before)
        {
            if (b.state != AiEntryState::Applied)
                continue;
            for (const auto& now : s.sup->aiLedger())
                if (now.id == b.id && now.state == AiEntryState::Undone)
                {
                    if (now.proposal.tool == Tool::Deepen)
                    {
                        expectUndo.push_back ({ now.localNid, now.fromDb });
                        ++undoDeepen;
                    }
                    else if (now.proposal.tool == Tool::Hold)
                        ++undoHold;
                    else
                        ++undoRelease;
                }
        }
    };

    const int iterations = 1500;
    for (int iter = 0; iter < iterations && failure.empty(); ++iter)
    {
        const int op = rnd (100);
        const auto act = actives();
        const bool haveNotch = ! act.empty();
        const Active pickN = haveNotch ? act[(std::size_t) rnd ((int) act.size())] : Active { 0, 0.0, 0 };

        if (op < 20)                       // time passes (quiet): the ladder runs
        {
            toneOn = false;
            const double ms[] = { 20.0, 300.0, 2000.0, 9000.0, 11000.0, 31000.0 };
            advance (ms[rnd (6)]);
        }
        else if (op < 28)                  // a tone appears on a notch and vanishes again
        {
            if (haveNotch)
            {
                tone.freq = pickN.hz;
                toneOn = true;
                advance (400.0 + rnd (2500));
                toneOn = false;
            }
        }
        else if (op < 32)                  // ring risk rises, then falls
        {
            r.controller.setRingRiskOverrideForTest (std::make_pair (true, 0.42f));
            advance (200.0 + rnd (3000));
            r.controller.setRingRiskOverrideForTest (std::make_pair (true, 0.0f));
        }
        else if (op < 54 && haveNotch)     // a person applies a deepen (one third of the time twice: a chain)
        {
            const int times = rnd (3) == 0 ? 2 : 1;
            for (int t = 0; t < times; ++t)
            {
                double target = -6.0 * (double) (1 + rnd (4));
                const auto pr = r.controller.probeNotchByNid (pickN.nid);
                if (pr.found && rnd (4) != 0)
                    target = NotchController::nextDeeperRungDb (pr.depthDb, r.controller.ceilingDbForTest (0, pickN.idx));
                s.forget();
                const auto out = s.sup->applyShownProposal (s.show (deepenP (pickN.nid, pickN.hz, target), ++generation),
                                                            AiApplySource::HumanClick);
                if (out.applied)
                    ++acceptDeepen;
                if (t + 1 < times)
                {
                    r.pump (r.noise.hop());   // the snapshot catches up between the two clicks
                    s.supMs += 11;
                    processStep();
                }
            }
        }
        else if (op < 60 && haveNotch)     // hold
        {
            s.forget();
            const auto out = s.sup->applyShownProposal (s.show (holdP (pickN.nid, pickN.hz, 30 + rnd (200)), ++generation),
                                                        AiApplySource::HumanClick);
            if (out.applied)
                ++acceptHold;
        }
        else if (op < 74 && haveNotch)     // release (the policy clock moves past the 2-minute gap first)
        {
            s.supMs += 125 * 1000;
            s.forget();
            const auto out = s.sup->applyShownProposal (s.show (releaseP (pickN.nid, pickN.hz), ++generation),
                                                        AiApplySource::HumanClick);
            if (out.applied)
            {
                ++acceptRelease;
                clickLive[pickN.nid] = r.controller.liveMsForTest();
            }
        }
        else if (op < 90)                  // undo one entry (any, newest or not)
        {
            const auto& led = s.sup->aiLedger();
            if (! led.empty())
            {
                const auto before = led;
                // Mostly an entry that can still be undone, the OLDEST half of the time (that is the one a
                // newer entry of the same notch blocks); sometimes any entry at all.
                std::vector<std::uint32_t> open;
                for (const auto& e : led)
                    if (e.state == AiEntryState::Applied)
                        open.push_back (e.id);
                auto id = led[(std::size_t) rnd ((int) led.size())].id;
                if (! open.empty() && rnd (5) != 0)
                    id = rnd (2) == 0 ? open.front() : open[(std::size_t) rnd ((int) open.size())];
                const auto out = s.sup->undoAiEntry (id);
                if (out.blocked == AiApplyLedger::Block::NewerFirst)
                    ++refusedNewer;
                else if (out.blocked != AiApplyLedger::Block::None)
                    ++refusedBlocked;
                recordUndo (before);
            }
        }
        else if (op < 93)                  // undo all
        {
            const auto before = s.sup->aiLedger();
            const int n = s.sup->undoAllAi();
            ++undoAllCalls;
            undoAllItems += n;
            recordUndo (before);
        }
        else if (op < 95)                  // the slider
        {
            // Events queued by an earlier apply / undo are judged against the ceiling that was in force
            // when they were emitted: let them out before the slider moves.
            r.flush();
            processStep();
            r.controller.setNotchDefaults (30.0, ceilings[rnd (3)]);
        }
        else if (op < 97)                  // engine mode / lane M
        {
            s.engineMode = std::array<AiEngineMode, 3> { AiEngineMode::Auto, AiEngineMode::Bypass, AiEngineMode::Soundcheck }[(std::size_t) rnd (3)];
            s.measuring = rnd (4) == 0;
            s.sup->invalidate();
            advance (50.0);
            s.engineMode = AiEngineMode::Auto;
            s.measuring = false;
        }
        else if (op < 99)
            place();
        else                               // the tap dies for a moment (the ladder is inert)
        {
            for (int k = 0; k < 20; ++k)
            {
                r.flush();
                processStep();
            }
        }

        s.sup->tick();
        for (const auto& e : s.sup->aiLedger())
            if (e.state == AiEntryState::Superseded && e.proposal.tool == Tool::Release)
                releasesCancelledByRing = std::max (releasesCancelledByRing, 1);
        ASSERT_TRUE (failure.empty()) << failure << " (iteration " << iter << ")";
    }
    ASSERT_TRUE (failure.empty()) << failure;

    // Teeth: every accept path and every interesting event was really reached.
    std::cout << "[fuzz] deepen " << acceptDeepen << " hold " << acceptHold << " release " << acceptRelease
              << " | undo deepen " << undoDeepen << " hold " << undoHold << " release " << undoRelease
              << " | undoAll " << undoAllCalls << "/" << undoAllItems << " newerFirst " << refusedNewer
              << " blocked " << refusedBlocked << " | steps llm " << stepsLlm << " ladder " << stepsLadder
              << " humanUndo " << stepsHumanUndo << " detectorDeepen " << deepenDetector << " llmClears " << clearsLlm
              << " ceilingEvents " << ceilingEvents << " cancelledByRing " << releasesCancelledByRing << "\n";
    EXPECT_GE (acceptDeepen, 30);
    EXPECT_GE (acceptHold, 30);
    EXPECT_GE (acceptRelease, 50);
    EXPECT_GE (undoDeepen, 15);
    EXPECT_GE (undoHold, 30);
    EXPECT_GE (undoRelease, 15);
    EXPECT_GE (undoAllItems, 15);
    EXPECT_GE (refusedNewer, 2) << "no undo of an older entry was ever blocked by a newer one";
    EXPECT_GE (stepsLlm, 8) << "no release ever climbed: the property was never tested";
    EXPECT_GE (stepsLadder, 100) << "the ordinary ladder never ran";
    EXPECT_GE (stepsHumanUndo, 15);
    EXPECT_GE (deepenDetector, 50) << "tones never made the ordinary path deepen";
    EXPECT_GE (clearsLlm, 3);
}
