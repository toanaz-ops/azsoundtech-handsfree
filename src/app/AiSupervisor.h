// Lane L3a (docs/superpowers/specs/2026-11-09-ai-drive-design.md 5.3, 7, 8):
// the headless supervisor engine.
//
// It decides WHEN to ask the LLM sidecar to look at the notch set, writes the
// state file the sidecar reads, runs the sidecar through a SECOND
// SidecarRunner, validates what comes back and keeps the accepted proposals in
// a book the GUI can show and the operator can dismiss.
//
// PHASE L3a CHANGES THE AUDIO BY EXACTLY 0 dB. Nothing here calls into
// NotchController to set, retune, hold or clear a notch -- this file does not
// even hold a controller. The only inputs are plain-struct snapshots the
// owner hands in through AiSupervisor::Environment. A proposal is a record to
// be displayed; it is never applied.
//
// THREAD: message thread only (tick(), notePlacement(), every setter and the
// result callback, which SidecarRunner posts to the message thread).
//
// Nothing in this file touches a key: credentials are read by the sidecar from
// the DPAPI store (the argv carries --credentials-only).

#pragma once

#include "app/AiAction.h"
#include "app/AiApplyLedger.h"
#include "app/AiMode.h"
#include "app/NotchController.h"
#include "app/SidecarRunner.h"

#include <juce_core/juce_core.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

//==============================================================================
// Ceilings per actor (spec section 2). ONE place; raise them here and nowhere
// else. L3c raised the LLM's ceiling to Act: it may apply its own VALIDATED proposals
// (validateApply with AiApplySource::Autonomous), only while the operator asked for Act
// and no circuit breaker has demoted it. The network may only run in the shadow (phase C2
// raises it, behind the assist gate).
constexpr AiMode kLlmAiCeiling     = AiMode::Act;
// The network's ceiling with NO assist-authority model loaded (the shipped state).
// With one, MainComponent calls setNetworkCeiling (networkAiCeiling (true)).
constexpr AiMode kNetworkAiCeiling = AiMode::Shadow;

//==============================================================================
// Log event shapers (schema 4). Pure. MainComponent's static wrappers of the
// same names delegate here, so the supervisor does not depend on MainComponent.
[[nodiscard]] juce::var aiModeEventToVar (AiMode requested, AiMode effectiveLlm, AiMode effectiveNetwork);
/** Lane L3c: Act was taken back to Suggest. An `ai_mode` line with `from` / `to` / `cause`. */
[[nodiscard]] juce::var aiModeDemotionEventToVar (AiDemotion cause, AiMode effectiveNetwork);
[[nodiscard]] juce::var aiCallEventToVar (const juce::String& trigger, std::uint32_t generation,
                                          double ms, const juce::String& status, const AiUsage* usage);
[[nodiscard]] juce::var aiProposalEventToVar (std::uint32_t generation, const AiProposal& proposal);
[[nodiscard]] juce::var aiDecisionEventToVar (std::uint32_t generation, std::uint32_t nid,
                                              AiProposal::Tool tool, AiDecision decision,
                                              std::optional<AiRefusal> refusal,
                                              const char* reason = nullptr);

//==============================================================================
// What the supervisor reads of the world, as plain data.
// AiEngineMode and AiRingRisk live in AiAction.h (the validator reads them).

struct AiStateNotch
{
    std::uint32_t nid = 0;             // the controller-LOCAL id (ModelNotch::nid)
    int           lane = 0, index = 0;
    float         hz = 0.0f, q = 0.0f, depthDb = 0.0f, ceilingDb = 0.0f;
    NotchController::Origin origin = NotchController::Origin::Detector;
    Author        placedBy = Author::Detector, lastChangedBy = Author::Detector;
    bool          held = false, supervisorRelease = false;   // lane L3b: an AI hold / supervisor release is running
    double        seenS = 0.0;   // seconds since the supervisor FIRST OBSERVED this notch (not the notch's true age)
};

struct AiStateSlot
{
    int        slot = 0;
    AiRingRisk ringRisk = AiRingRisk::Na;
    bool       hasRingRiskScore = false;
    float      ringRiskScore = 0.0f;
    std::vector<AiStateNotch> notches;   // ACTIVE notches only
};

struct AiStateSnapshot
{
    AiEngineMode engineMode = AiEngineMode::Auto;
    bool   measuring = false;       // an active-soundcheck measurement is running
    bool   configured = false;      // consent on + usable key state + a session log -- the ask flow's predicate
    double sampleRate = 48000.0;
    double binHz = 0.0;
    std::vector<AiStateSlot> slots;
    // exe, session log, provider, model, base URL as the ask flow fills them.
    // The supervisor sets `supervise`, `statePath` and `timeoutMs` itself.
    CopilotRequest request;
};

//==============================================================================
// Launcher seam: tests use a fake; production adapts a SidecarRunner.
class AiLauncher
{
public:
    virtual ~AiLauncher() = default;
    /** False = refused (a cancelled run is still unwinding). onDone runs on the message thread. */
    virtual bool start (CopilotRequest request, std::function<void (CopilotRunResult)> onDone) = 0;
    virtual void cancel() = 0;
    [[nodiscard]] virtual bool isBusy() const = 0;
};

/** A SidecarRunner of its own -- never the one the ask box uses. The runner
    (and its worker thread) is created on the first start(), so a component
    that never supervises owns no thread. */
class SidecarAiLauncher : public AiLauncher
{
public:
    explicit SidecarAiLauncher (std::unique_ptr<CopilotBackend> backend = std::make_unique<ChildProcessBackend>(),
                                SidecarRunner::Poster poster = {})
        : backend_ (std::move (backend)), poster_ (std::move (poster)) {}

    bool start (CopilotRequest request, std::function<void (CopilotRunResult)> onDone) override
    {
        if (runner_ == nullptr)
            runner_ = std::make_unique<SidecarRunner> (std::move (backend_), std::move (poster_));
        return runner_->request (std::move (request), std::move (onDone));
    }
    void cancel() override { if (runner_ != nullptr) runner_->cancel(); }
    [[nodiscard]] bool isBusy() const override { return runner_ != nullptr && runner_->isBusy(); }

private:
    std::unique_ptr<CopilotBackend> backend_;
    SidecarRunner::Poster poster_;
    std::unique_ptr<SidecarRunner> runner_;
};

//==============================================================================
// Lane L3c: what the model is TOLD about the limits it is held to (the C++ ones are the only ones that
// bound the audio). Keyed by GLOBAL nid; absent = 0.
struct AiAutonomyView
{
    int appliedInWindow = 0;
    std::map<std::uint32_t, int> deepenLockedS;   // seconds until an autonomous deepen of the notch is allowed
    std::map<std::uint32_t, int> offLimitsS;      // seconds the notch stays off-limits after a human undo
    std::map<std::uint32_t, int> holdsUsed;       // D20: autonomous holds of the notch in the last hour
};

//==============================================================================
enum class AiTrigger : std::uint8_t { RecurringBin, AtCeiling, Heartbeat, Manual };
[[nodiscard]] const char* aiTriggerName (AiTrigger trigger) noexcept;

// A proposal that passed validateProposal and is on display. `proposal.nid` is
// the GLOBAL nid (see globalNid()).
struct ShownProposal
{
    std::uint32_t id = 0;            // unique per supervisor, never reused
    std::uint32_t generation = 0;    // the call that produced it
    AiProposal    proposal;
    int           slot = 0, lane = 0, index = 0;
    float         hz = 0.0f;         // the live notch's frequency when accepted
    std::int64_t  receivedMs = 0;
    // Lane L3b: the supervisor's WORLD epoch when it was accepted (device restart,
    // preset load, CLEAR ALL, engine mode, AI mode -- see AiSupervisor::epoch()).
    // validateApply refuses a proposal whose epoch is no longer the current one.
    // NOT `generation`: that also moves on every call the supervisor starts.
    std::uint32_t epoch = 0;
};

class AiSupervisor
{
public:
    struct Environment
    {
        std::function<std::int64_t()> nowMs;                         // monotonic ms
        std::unique_ptr<AiLauncher> launcher;
        std::function<AiStateSnapshot()> readState;
        std::function<void (const juce::var&)> logSink;              // may be empty
        std::function<bool()> isAskRunning;                          // may be empty = false
        // Spend limits that survive a restart (decision D6). Wall-clock epoch
        // milliseconds; all three may be empty (= nothing persisted, and then
        // nowMs is used as the wall clock). The supervisor never sees the settings object.
        std::function<std::int64_t()> wallMs;
        std::function<std::vector<std::int64_t>()> loadCallStarts;   // read at construction and by reloadPersistedState()
        std::function<void (const std::vector<std::int64_t>&)> saveCallStarts;   // newest kMaxPersistedCallStarts
        // Lane L3b: the controller of a routing slot (null = unknown). Empty = the
        // apply path is unavailable and every apply is refused. The ONLY door through
        // which a proposal can reach a notch.
        AiControllerLookup controllerFor;
    };

    // Limits (decision D6). Public so tests and the GUI read the same numbers.
    static constexpr std::int64_t kMinGapMs            = 120 * 1000;
    static constexpr int          kMaxCallsPerHour     = 12;
    static constexpr int          kDefaultSessionBudget = 40;
    static constexpr std::int64_t kHeartbeatMs         = 10 * 60 * 1000;
    static constexpr std::int64_t kAtCeilingMs         = 30 * 1000;
    static constexpr std::int64_t kRecurringWindowMs   = 10 * 60 * 1000;
    static constexpr int          kRecurringCount      = 3;
    static constexpr std::int64_t kProposalLifetimeMs  = 10 * 60 * 1000;
    static constexpr std::int64_t kTickIntervalMs      = 500;   // tick() does real work at most this often
    static constexpr int          kWatchdogMs          = 105000;
    // The sidecar's own deadline (SidecarRunner.h) must fire first, with room for
    // process start-up and teardown: the watchdog is only the last resort.
    static_assert (kWatchdogMs >= kSuperviseDeadlineS * 1000 + 10000, "watchdog must outlast the sidecar deadline");
    static constexpr int          kMaxPersistedCallStarts = 12;
    static constexpr std::int64_t kFutureToleranceMs   = 60 * 1000;   // a persisted start further ahead than this is dropped
    static constexpr int          kPauseAfterFailures  = kAiFailureBreakerCount;
    static constexpr int          kMaxSlots            = 16;
    static constexpr int          kMaxNotchesPerSlot   = 32;
    static constexpr const char*  kStateFileName       = "supervisor-state.json";

    explicit AiSupervisor (Environment env);
    ~AiSupervisor();

    AiSupervisor (const AiSupervisor&) = delete;
    AiSupervisor& operator= (const AiSupervisor&) = delete;

    // --- mode ---------------------------------------------------------------
    // Logs `ai_mode` and bumps the generation on every CHANGE.
    void   setRequestedMode (AiMode mode);
    [[nodiscard]] AiMode requestedMode() const noexcept { return requested_; }
    [[nodiscard]] AiMode effectiveLlmMode() const noexcept { return effectiveAiMode (requested_, kLlmAiCeiling); }
    [[nodiscard]] AiMode effectiveNetworkMode() const noexcept { return effectiveAiMode (requested_, networkCeiling_); }
    // Lane C2: reporting only (the `ai_mode` log line says what the network may do).
    // Raised to Act only by a model with assist authority; never read by a decision here.
    void setNetworkCeiling (AiMode ceiling) noexcept { networkCeiling_ = ceiling; }
    [[nodiscard]] AiMode networkCeiling() const noexcept { return networkCeiling_; }

    void setSessionBudget (int calls) noexcept { sessionBudget_ = calls; }
    [[nodiscard]] int sessionBudget() const noexcept { return sessionBudget_; }

    // --- feeding ------------------------------------------------------------
    /** A DETECTOR placement just happened. Counted per (slot, lane, bin). */
    void notePlacement (int slot, int lane, double hz, std::int64_t nowMs);

    /** Drive from the GUI timer. Cheap: real work at most every kTickIntervalMs. */
    void tick();

    /** Ask for a call as soon as the blocking conditions allow (trigger "manual"). */
    void requestManualCall();

    /** Consent withdrawn / key deleted: cancel the call in flight (logged as
        `cancelled`) and drop every pending trigger, so nothing starts later from one. */
    void abortAndDropPending();

    /** Device restart, preset load, CLEAR ALL, engine-mode change: cancel the
        call in flight and make its result stale. */
    void invalidate();

    /** Lane L3c: a world-changing event WITH its cause (device restart, preset load, CLEAR ALL, engine mode,
        lane M measuring). Does what invalidate() does and, while the effective LLM mode is Act, also demotes it to
        Suggest (a visible, logged circuit breaker). D20: these situational demotions are re-enterable by the
        operator; only the judgement breakers (3 failed turns, 3 human undos) lock Act for the session. MainComponent calls this at those
        sites; invalidate() alone (mode changes, consent withdrawal, tests) never demotes. */
    void noteWorldEvent (AiDemotion cause);

    /** Lane L3c: true once a JUDGEMENT breaker (3 failed turns / 3 human undos of autonomous entries, in ANY mode)
        took Act away: it cannot be selected again until the app restarts. */
    [[nodiscard]] bool actLocked() const noexcept { return actLocked_; }
    [[nodiscard]] std::optional<AiDemotion> lastDemotion() const noexcept { return lastDemotion_; }
    /** Called (message thread) AFTER the mode was set to Suggest and the `ai_mode` line was written. */
    std::function<void (AiDemotion)> onModeDemoted;

    /** invalidate() for good; later tick() calls do nothing. Idempotent. */
    void shutdown();

    // --- observability ------------------------------------------------------
    enum class StatusKind : std::uint8_t { Idle, Disabled, NotConfigured, Pending, LastFailed, BudgetExhausted, Paused };
    struct Status { StatusKind kind = StatusKind::Idle; int seconds = 0; };

    [[nodiscard]] Status status() const;
    [[nodiscard]] juce::String statusText() const;   // ONE fixed Vietnamese line per status
    [[nodiscard]] const std::vector<ShownProposal>& proposals() const noexcept { return proposals_; }
    [[nodiscard]] int callsThisSession() const noexcept { return callsThisSession_; }
    [[nodiscard]] std::uint32_t generation() const noexcept { return generation_; }

    void dismiss (std::uint32_t id);
    void dismissAll();

    // --- lane L3b: apply and undo (message thread) ---------------------------
    // The ONLY way a proposal changes a notch. Part 2's APPLY button calls
    // applyShownProposal (id) (a human click); the self-apply source (lane L3c: onResult
    // applies with Autonomous, in Act only) is refused below Act and held to the
    // autonomous limits of validateApply.
    //
    // Re-reads the live state NOW (not the last tick's), runs validateApply, then the
    // controller's own re-validation under its lock. On success the proposal leaves
    // the book (its fate is the ai_decision "applied" line) and a ledger entry is
    // created.
    // D20: the PUBLIC door is the operator's. The Autonomous source is not an argument any more: the only
    // production caller is the auto-apply loop in onResult (a private method), so a second production door
    // does not compile. `applyAutonomousForTest` is the named test seam (the structural test keeps it out of src/).
    AiApplyLedger::ApplyOutcome applyShownProposal (std::uint32_t proposalId);
    AiApplyLedger::ApplyOutcome applyAutonomousForTest (std::uint32_t proposalId) { return applyImpl (proposalId, AiApplySource::Autonomous); }
    AiApplyLedger::UndoOutcome undoAiEntry (std::uint32_t entryId);
    /** Why an undo would be refused right now (lane M measuring, engine in SOUNDCHECK), else None. Fresh read. */
    [[nodiscard]] AiApplyLedger::Block undoBlock() const;

    /** Would APPLY be accepted for this shown proposal right now? nullopt = yes. Read-only: it runs the
        same validator as applyShownProposal against the live state and changes nothing. */
    struct ApplyVerdict
    {
        std::uint32_t id = 0;
        std::optional<AiRefusal> refusal;
        bool operator== (const ApplyVerdict& o) const noexcept { return id == o.id && refusal == o.refusal; }
    };
    /** One verdict per proposal on the book, in book order. Genuinely read-only: it validates against the
        state the last tick() (or the last call's result) captured and never reads the app, so calling it any
        number of times between ticks cannot move the next tick's decisions or log lines. A click
        re-validates against the live state anyway, so a verdict up to 500 ms old can only grey a button
        late, never apply wrongly. With no captured state yet every verdict is a refusal. */
    [[nodiscard]] std::vector<ApplyVerdict> applyVerdicts() const;
    /** "HOAN TAC HET AI": every applied entry, newest first. Returns how many were undone. */
    int undoAllAi();
    [[nodiscard]] const std::vector<AiLedgerEntry>& aiLedger() const noexcept { return ledger_.entries(); }
    /** The world epoch: bumped by invalidate() (device restart, preset load, CLEAR ALL, engine
        mode, AI mode, consent withdrawn). A proposal accepted under an older one cannot be applied. */
    [[nodiscard]] std::uint32_t epoch() const noexcept { return epoch_; }

    /** Fired when status() or proposals() change. */
    std::function<void()> onChanged;

    // --- helpers ------------------------------------------------------------
    // NotchController::nid is per controller, but the state file (and so the
    // model) needs ids unique across slots: global = slot << 24 | local.
    // 0 = not representable (local id above 2^24 - 1): that notch is left out.
    [[nodiscard]] static std::uint32_t globalNid (int slot, std::uint32_t localNid) noexcept;
    [[nodiscard]] static int slotOfGlobalNid (std::uint32_t nid) noexcept { return (int) (nid >> 24); }
    [[nodiscard]] static std::uint32_t localNidOf (std::uint32_t nid) noexcept { return nid & 0xFFFFFFu; }

    /** The exact state-file text for a snapshot (see the brief for the shape).
        Only finite, rounded values; at most 16 slots / 32 notches; no repeated nid. */
    [[nodiscard]] static juce::String buildStateJson (const AiStateSnapshot& state, std::uint32_t generation,
                                                      AiMode aiMode, AiTrigger trigger,
                                                      const AiAutonomyView* autonomy = nullptr);

    /** Merge the persisted call starts into the ones already held (never drops an in-process start).
        MainComponent calls it after the settings file is loaded. */
    void reloadPersistedState();

    // --- test seams -----------------------------------------------------------
    void setAiProposalsForTest (std::vector<ShownProposal> proposals);
    /** Captures the state exactly as a tick() would (the snapshot tool has no running timer): applyVerdicts() judges from it. */
    void captureStateForTest() { lastState_ = env_.readState(); haveLastState_ = true; ++stateSeq_; }
    /** The first call waits kMinGapMs from app start (a restart must not reset the gap); a test that is not about that skips it. */
    void skipStartupGapForTest() { appStartMs_ = env_.nowMs() - kMinGapMs; }

private:
    struct InFlight { std::uint32_t generation = 0; AiTrigger trigger = AiTrigger::Manual; std::int64_t startMs = 0; };
    struct PlacementKey
    {
        int slot, lane, bin;
        bool operator< (const PlacementKey& o) const
            { return slot != o.slot ? slot < o.slot : lane != o.lane ? lane < o.lane : bin < o.bin; }
    };

    [[nodiscard]] std::int64_t now() const { return env_.nowMs(); }
    void log (const juce::var& v) const { if (env_.logSink) env_.logSink (v); }
    void changed() { if (onChanged) onChanged(); }

    void bumpGeneration();
    void expireProposals (const AiStateSnapshot& state, std::int64_t nowMs);
    [[nodiscard]] AiPolicyState policyFor (const AiStateSnapshot& state, const ShownProposal& proposal) const;
    void trackCeiling (const AiStateSnapshot& state, std::int64_t nowMs);
    [[nodiscard]] std::optional<AiTrigger> pickTrigger (const AiStateSnapshot& state, std::int64_t nowMs);
    void startCall (const AiStateSnapshot& state, AiTrigger trigger, std::int64_t nowMs);
    void onResult (std::uint32_t generation, const CopilotRunResult& result);
    void failCall (const InFlight& call, const char* status, const AiUsage* usage);
    [[nodiscard]] std::uint64_t signatureOf (const AiStateSnapshot& state) const;
    void removeProposal (std::size_t index, AiDecision decision, const char* reason = nullptr);
    [[nodiscard]] std::int64_t wallNow() const;
    [[nodiscard]] bool spendLimitsAllow (std::int64_t nowMs) const;
    void failBeforeStart (AiTrigger trigger, std::uint32_t gen, std::int64_t nowMs);
    void cancelWorld();                         // generation + epoch bump, cancels the call in flight (no demotion)
    AiApplyLedger::ApplyOutcome applyImpl (std::uint32_t proposalId, AiApplySource source);
    void demoteAct (AiDemotion cause);          // Act -> Suggest (for the rest of the session only when sticky)
    void checkUndoBreaker();                    // F1: counts human undos of AUTONOMOUS entries in any mode; trips the sticky lock
    [[nodiscard]] AiAutonomyView autonomyViewFor (const AiStateSnapshot& state) const;

    Environment env_;
    AiMode requested_ = AiMode::Shadow;
    AiMode networkCeiling_ = kNetworkAiCeiling;   // lane C2: raised only by an assist-authority model
    int sessionBudget_ = kDefaultSessionBudget;
    int callsThisSession_ = 0;
    std::uint32_t generation_ = 0;
    std::uint32_t epoch_ = 0;                    // lane L3b: see epoch()
    AiStateSnapshot lastState_;                  // lane L3b: what the last tick()/onResult() read; applyVerdicts() uses only this
    bool haveLastState_ = false;
    std::uint32_t stateSeq_ = 0;
    AiApplyLedger ledger_;
    std::uint32_t nextProposalId_ = 1;
    bool shutDown_ = false;
    bool configured_ = false;   // cached from the last tick, for status()
    bool lastFailed_ = false;
    double binHzHint_ = 48000.0 / 2048.0;

    bool actLocked_ = false;                     // lane L3c: a circuit breaker took Act away this session
    std::optional<AiDemotion> lastDemotion_;

    std::optional<InFlight> inFlight_;
    std::optional<InFlight> lastCancelled_;
    std::int64_t lastTickMs_ = -1;
    bool baselineSet_ = false;
    std::int64_t lastCallMs_ = 0;
    std::uint64_t lastSignature_ = 0;
    std::int64_t appStartMs_ = 0;                // monotonic, at construction: the first call waits kMinGapMs from here
    std::int64_t lastStartMs_ = -1;              // monotonic start of this process's latest call
    std::vector<std::int64_t> callStartsWall_;   // wall-clock epoch ms, ascending, newest kMaxPersistedCallStarts
    std::int64_t freezeStartMs_ = -1;            // monotonic; >= 0 while BYPASS / SOUNDCHECK / measuring froze the book
    int consecutiveFailures_ = 0;                // automatic calls ending failed/timeout in a row
public:
    [[nodiscard]] int consecutiveFailuresForTest() const noexcept { return consecutiveFailures_; }
private:

    std::map<PlacementKey, std::deque<std::int64_t>> placements_;
    bool pendingRecurring_ = false, pendingManual_ = false;
    std::map<std::uint32_t, std::int64_t> atCeilingSince_;   // global nid -> first seen at ceiling
    std::set<std::uint32_t> ceilingTriggered_;               // global nids that already triggered a call

    std::vector<ShownProposal> proposals_;
};
