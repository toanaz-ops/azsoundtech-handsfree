// Lane L3a (docs/superpowers/specs/2026-11-09-ai-drive-design.md 5.1, 5.2):
// the typed command set the supervising LLM may PROPOSE, the parser that turns
// the sidecar's stdout into those commands, and the validator that decides
// whether a proposal may be SHOWN.
//
// Pure: no GUI, no threads, no I/O, no controller state. In phase L3a nothing
// is applied -- a proposal that validates is displayed and the operator can
// only dismiss it. The parser is a TRUST BOUNDARY: the model's text is never
// kept (every field is a number or a value from a closed enum), and anything
// malformed is dropped rather than repaired.

#pragma once

#include "app/NotchController.h"

#include <juce_core/juce_core.h>

#include <cstdint>
#include <optional>
#include <vector>

// A token count the provider did not report is nullopt, never 0.
struct AiUsage
{
    std::optional<std::int64_t> inputTokens, outputTokens;
};

struct AiProposal
{
    enum class Tool : std::uint8_t { Deepen, Hold, Release, NoAction };
    // The closed set of reasons. Each tool accepts only its own subset.
    enum class Reason : std::uint8_t
    {
        RecurringAtFrequency, StillRingingAtDepth,   // deepen
        ShowInProgress,                              // hold (and RecurringAtFrequency)
        JudgedFalse, StaleNoRecurrence,              // release
        NothingToDo, InsufficientData, OutsideScope  // no_action
    };

    Tool          tool = Tool::NoAction;
    std::uint32_t nid = 0;          // 0 for NoAction
    float         expectHz = 0.0f;  // the frequency the model believes the notch is at
    float         targetDb = 0.0f;  // Deepen only
    int           holdSeconds = 0;  // Hold only
    Reason        reason = Reason::NothingToDo;
};

// Name tables. English identifiers; these are exactly the strings in the
// sidecar JSON and in the session log.
[[nodiscard]] const char* aiToolName (AiProposal::Tool tool) noexcept;      // propose_deepen|propose_hold|propose_release|no_action
[[nodiscard]] const char* aiReasonName (AiProposal::Reason reason) noexcept;

enum class AiParseError : std::uint8_t
{
    None,
    NotJson,          // does not parse, or is not one JSON object
    NotObject,
    NotSupervise,     // `supervise` missing or not exactly true
    BadGeneration,    // `generation` missing or not an integer
    Stale,            // `generation` is an integer but not the one expected
    BadActions,       // `actions` missing or not an array
    TooManyActions    // more than kMaxAiActions
};

constexpr int kMaxAiActions = 8;

struct AiParseResult
{
    AiParseError error = AiParseError::None;
    std::vector<AiProposal> proposals;   // only well-formed actions
    int droppedActions = 0;              // individually rejected actions
    AiUsage usage;                       // only meaningful when error == None

    [[nodiscard]] bool ok() const noexcept { return error == AiParseError::None; }
};

// `stdoutText` is the sidecar's whole stdout: ONE JSON object
// {"supervise":true,"generation":N,"actions":[...],"provider":..,"model":..,"usage":{..}}.
// provider and model are free text and are ignored.
[[nodiscard]] AiParseResult parseSupervisorOutput (const juce::String& stdoutText,
                                                   std::uint32_t expectedGeneration);

// What the engine is doing (read by the validator and by AiSupervisor).
enum class AiEngineMode : std::uint8_t { Auto, Soundcheck, Bypass };

// The ring-risk level of the slot a notch lives in. Declared here (not in
// AiSupervisor.h) because the validator needs it; AiSupervisor.h includes this.
// Na = the slot has no score yet (unknown), which is NOT "low".
enum class AiRingRisk : std::uint8_t { Na, Low, Rising, Critical };

// One live notch as the validator sees it: a plain copy, made by the caller
// from a SnapshotBuffer, so this file never touches controller state.
struct AiLiveNotch
{
    std::uint32_t nid = 0;
    int           slot = 0;           // lane L3b: the routing slot (a supervisor release is one per slot)
    int           lane = 0, index = 0;
    float         hz = 0.0f;
    float         depthDb = 0.0f;     // the depth RUNNING now
    float         ceilingDb = 0.0f;   // the RESOLVED ceiling (deepest this notch may go)
    NotchController::Origin origin = NotchController::Origin::Detector;
    float         binHz = 0.0f;       // analysis bin width at this slot's sample rate
    // The slot's ring risk. Default Na on purpose: a caller that forgets to fill
    // it gets a release REFUSED, never a release shown beside a ringing slot.
    AiRingRisk    ringRisk = AiRingRisk::Na;
    // Lane L3b. The slot's raw ring-risk score: a 0..1 PRODUCT on CandidateScorer's
    // scale (same unit as kConfirmScore), NOT peakiness. A release is refused when
    // `ringRiskValid && ringRiskScore >= kRiskFreezeFraction * kConfirmScore`, in
    // addition to the held `ringRisk` level above (belt and braces: the level is a
    // 750 ms-held view of this number).
    bool          ringRiskValid = false;
    float         ringRiskScore = 0.0f;
    bool          held = false;               // an AI hold is running on this notch
    bool          supervisorRelease = false;  // a supervisor release is climbing on this notch
};

// The deepen target the validator accepts for a notch, and the one the state
// file advertises as `next_rung_db`: ONE function, two callers. It is
// NotchController::nextDeeperRungDb (the controller's own ladder), accepted only
// when it is strictly deeper than the running depth (by more than 0.001 dB) and
// not past the resolved ceiling (0.001 dB slack). nullopt = there is no legal
// deeper step (at or past the ceiling, or a non-finite input).
[[nodiscard]] std::optional<double> aiNextRungDb (double depthDb, double ceilingDb);

enum class AiRefusal : std::uint8_t
{
    UnknownNid, FrequencyMismatch, NotDetectorOrigin,
    NotDeeper, BeyondCeiling, MoreThanOneRung,
    RingRiskNotLow,  // release only: the slot's ring risk is not at its lowest level
    // --- lane L3b: refusals of an APPLY (validateApply); validateProposal, the
    // show path, never returns these.
    InvalidField,        // NaN / inf / out of range / wrong tool-reason pair / nid 0
    StaleGeneration,     // the proposal predates the last world-changing event
    EngineNotAuto,       // BYPASS or SOUNDCHECK
    Measuring,           // lane M is measuring
    ModeNotEnabled,      // a human click while the effective LLM mode is below Suggest
    ModeBelowAct,        // a self-apply (Autonomous) while the effective LLM mode is below Act
    NoActionTool,        // no_action addresses nothing: there is nothing to apply
    ReleaseRunning,      // a supervisor release is already running on that slot (or notch, for a hold)
    HoldActive,          // release on a notch with an AI hold
    ReleaseTooSoon,      // the previous release was applied < 120 s ago (app-wide)
    TooManyReleasesInTurn, // the third release from one call
    // Fix round 2 (D18): the notch's own supervisor release is climbing (a deepen or a hold now would be
    // undone by the ladder), or it already has an AI hold (a second would replace the first).
    NotchReleasing,
    HoldAlreadyActive,
    // --- lane L3c: refusals that only an AUTONOMOUS apply can get (validateApply with
    // AiApplySource::Autonomous). A human click is never subject to them.
    TooManyDeepensInTurn,     // the third autonomous deepen from one call
    TooManyHoldsInTurn,       // the third autonomous hold from one call
    NotchActedThisTurn,       // a second autonomous action on the same notch in one call
    RollingLimitReached,      // 6 autonomous actions already applied in the last 10 minutes
    NotchDeepenTooSoon,       // an autonomous deepen of this notch less than 5 minutes ago
    NotchOffLimits,           // the operator took an autonomous action on this notch back < 10 minutes ago
    NotchHoldBudgetSpent      // D20: 2 autonomous holds of this notch already applied in the last 60 minutes
};
[[nodiscard]] const char* aiRefusalName (AiRefusal refusal) noexcept;

// What became of a proposal that was shown (ai_decision log line).
// Lane L3b appends Applied / Undone: a human click applied the proposal / took it back.
// Fix round 2 (D18) appends Superseded (a ledger entry stopped being undoable: the notch moved on, the release
// finished or was cancelled by a ringing bin, a hold ran out), Invalidated (a world-changing event cancelled a
// running supervisor release) and UndoRefused (an undo that did not happen).
enum class AiDecision : std::uint8_t { Dismissed, Expired, Refused, Stale, Applied, Undone,
                                       Superseded, Invalidated, UndoRefused };
[[nodiscard]] const char* aiDecisionName (AiDecision decision) noexcept;

// nullopt = may be shown. In L3a "accepted" only means "worth displaying".
[[nodiscard]] std::optional<AiRefusal> validateProposal (const AiProposal& proposal,
                                                         const std::vector<AiLiveNotch>& liveNotches);

// ---------------------------------------------------------------------------
// Lane L3b (spec 5.2): may this proposal be APPLIED now? Pure.

// Who is applying. HumanClick: an operator pressed APPLY on a shown proposal.
// Autonomous: the supervisor applying by itself (lane L3c). The caller of this
// header decides which one it is; Autonomous is refused below Act (ModeBelowAct)
// and is held to the autonomous limits further down (lane L3c, D19).
enum class AiApplySource : std::uint8_t { HumanClick, Autonomous };

constexpr std::int64_t kAiMinReleaseGapMs   = 120 * 1000;   // between two applied releases, app-wide
constexpr int          kAiMaxReleasesPerTurn = 2;           // the third release from one call is refused
// NOTE (L3c): two releases in ONE turn are unreachable in practice -- the second is refused by the
// app-wide kAiMinReleaseGapMs a few milliseconds after the first. The per-turn count stays as a belt.

// Lane L3c (D19): the limits an AUTONOMOUS apply is held to, on top of everything above. C++ constants;
// the supervise state file shows the same numbers to the model (AiSupervisor::buildStateJson).
constexpr int          kAiMaxDeepensPerTurn         = 2;                 // autonomous deepens from one call
constexpr int          kAiMaxHoldsPerTurn           = 2;                 // autonomous holds from one call
constexpr int          kAiMaxActionsPerNotchPerTurn = 1;                 // one autonomous action per notch per call
constexpr int          kAiMaxAutonomousPerWindow    = 6;                 // autonomous actions app-wide ...
constexpr std::int64_t kAiAutonomousWindowMs        = 10 * 60 * 1000;    // ... per 10 minutes (undone ones still count)
constexpr std::int64_t kAiDeepenGapPerNotchMs       = 5 * 60 * 1000;     // between two autonomous deepens of one notch
constexpr std::int64_t kAiUndoOffLimitsMs           = 10 * 60 * 1000;    // after a human undid an autonomous action on it
constexpr int          kAiMaxHoldsPerNotchPerWindow = 2;                 // D20: autonomous holds of ONE notch ...
constexpr std::int64_t kAiHoldWindowMs              = 60 * 60 * 1000;    // ... per 60 minutes (undone ones still count)
constexpr int          kAiFailureBreakerCount       = 3;                 // consecutive failed turns that demote Act
constexpr int          kAiUndoBreakerCount          = 3;                 // human undos of autonomous entries ...
constexpr std::int64_t kAiUndoBreakerWindowMs       = 10 * 60 * 1000;    // ... within this window demote Act to Suggest

// Why Act was taken back to Suggest for the rest of the session (circuit breakers). One fixed sentence each
// in CopilotPanel (exhaustive switch + an enumerator-iteration test); `aiDemotionName` is the `cause` of the
// ai_mode log line.
enum class AiDemotion : std::uint8_t
{
    ConsecutiveFailures,   // 3 failed / invalid turns in a row (the L3a pause)
    HumanUndos,            // 3 human undos of autonomous entries within 10 minutes
    EngineOrMeasuring,     // BYPASS / SOUNDCHECK entered, or lane M measuring
    CredentialsLost,       // consent withdrawn, key removed, or the provider / model / address changed (D20)
    WorldChanged           // device restart / preset load / CLEAR ALL
};
// D20: judgement breakers (the AI itself misbehaved) end Act for the rest of the session; situational ones
// (the world changed under it) end it but the operator may switch it back on once the preconditions hold again.
[[nodiscard]] constexpr bool aiDemotionIsSticky (AiDemotion cause) noexcept
{
    return cause == AiDemotion::ConsecutiveFailures || cause == AiDemotion::HumanUndos;
}
[[nodiscard]] const char* aiDemotionName (AiDemotion cause) noexcept;

struct AiPolicyState
{
    AiEngineMode  engineMode = AiEngineMode::Auto;
    bool          measuring = false;                  // lane M is measuring
    AiMode        effectiveLlmMode = AiMode::Off;     // min(requested, kLlmAiCeiling)
    std::uint32_t currentEpoch = 0;                   // the supervisor's world epoch NOW
    std::int64_t  nowMs = 0;                          // the same monotonic clock as lastReleaseAppliedMs
    std::optional<std::int64_t> lastReleaseAppliedMs; // app-wide: the latest applied release
    int           releasesAppliedThisTurn = 0;        // releases already applied from this proposal's call

    // Lane L3c. Read ONLY for AiApplySource::Autonomous; the supervisor fills them from the ledger's own
    // timestamped records (never from the controller's snapshot, which is up to one block old).
    int           autoDeepensThisTurn = 0;            // autonomous deepens already applied from this call
    int           autoHoldsThisTurn = 0;              // autonomous holds already applied from this call
    int           autoActionsOnNotchThisTurn = 0;     // autonomous actions on THIS proposal's notch from this call
    int           autoAppliedInWindow = 0;            // autonomous actions app-wide in the last kAiAutonomousWindowMs
    std::optional<std::int64_t> lastAutoDeepenOnNotchMs;   // this notch
    std::optional<std::int64_t> offLimitsUntilMs;          // this notch: a human undid an autonomous action
    int           autoHoldsOnNotchInWindow = 0;            // D20: autonomous holds of this notch in the last kAiHoldWindowMs
};

// nullopt = may be applied. `proposalEpoch` is the world epoch the proposal was
// accepted under. Runs validateProposal (the show checks) after the policy checks,
// then the apply-only checks. The controller re-validates under its lock anyway.
[[nodiscard]] std::optional<AiRefusal> validateApply (const AiProposal& proposal,
                                                      std::uint32_t proposalEpoch,
                                                      const std::vector<AiLiveNotch>& liveNotches,
                                                      const AiPolicyState& policy,
                                                      AiApplySource source);
