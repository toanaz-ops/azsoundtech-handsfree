// Lane L3b (docs/superpowers/specs/2026-11-09-ai-drive-design.md 5.4, 7):
// the apply path and the undo ledger. Message thread only, no GUI.
//
// A SHOWN proposal that validates (validateApply) is handed to the controller
// through its explicit entry points (retuneNotch / holdNotch / requestRelease);
// the ledger records what it did together with the inverse, and exposes undo()
// and undoAll() (reverse order). Nothing here runs unless apply() is called, and
// apply() is called from a human click (AiApplySource::HumanClick) and, since lane
// L3c, by AiSupervisor::onResult with AiApplySource::Autonomous while the effective
// LLM mode is Act. Both go through the same door and the same validator.
//
// The ledger never reads the controller's published snapshot to decide what
// happened: the snapshot is only refreshed when an audio block arrives, so right
// after an apply it still shows the old state. The controller's own return values
// and AiNotchProbe (read under its model lock) are the source of truth.

#pragma once

#include "app/AiAction.h"
#include "app/NotchController.h"

#include <juce_core/juce_core.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <vector>

// The controller of a routing slot, or null. A named alias so that AiSupervisor.h (which the L3a
// structural guard keeps free of the controller's mutating API and of raw controller pointers) can
// carry the lookup without spelling the pointer type.
using AiControllerLookup = std::function<NotchController* (int slot)>;

enum class AiEntryState : std::uint8_t
{
    Applied,       // in effect and undoable
    Undone,        // taken back by the operator
    Superseded,    // "da bi thay": the notch is no longer in the state the AI left it in
    NotUndoable    // a completed release (the notch is gone) or a hold that ran out
};
[[nodiscard]] const char* aiEntryStateName (AiEntryState state) noexcept;   // applied|undone|superseded|not_undoable

struct AiLedgerEntry
{
    std::uint32_t id = 0;               // unique per ledger, never reused
    std::uint32_t proposalId = 0;       // the ShownProposal it came from
    std::uint32_t generation = 0;       // the supervisor call that produced it (a "turn")
    AiProposal    proposal;             // `nid` is the GLOBAL id (slot << 24 | local)
    int           slot = 0, lane = 0, index = 0;
    std::uint32_t localNid = 0;
    AiApplySource source = AiApplySource::HumanClick;
    AiEntryState  state = AiEntryState::Applied;
    std::int64_t  appliedMs = 0;

    // The inverse. Deepen: depth before / after, deepestDb before, the notch's
    // depth revision after (an undo acts only against it). Release: the depth at
    // the click and the release count before it. Hold: nothing (the hold is cancelled).
    double        fromDb = 0.0, toDb = 0.0, priorDeepestDb = 0.0;
    int           priorReleasedSteps = 0;
    std::uint32_t revision = 0;
    float         placeHz = 0.0f;       // the notch's LIVE frequency at apply time (what the place limits are stamped with)
};

class AiApplyLedger
{
public:
    struct Environment
    {
        // The controller of a routing slot, or null. Required.
        AiControllerLookup controllerFor;
        std::function<std::int64_t()> nowMs;                    // monotonic ms (same clock as AiPolicyState)
        std::function<void (const juce::var&)> logSink;         // may be empty
    };

    struct ApplyOutcome
    {
        bool applied = false;
        std::optional<AiRefusal> refusal;                              // the validator said no
        std::optional<NotchController::AiApplyStatus> controllerStatus; // the controller said no (under its lock)
        std::uint32_t entryId = 0;                                     // when applied
    };

    // Why an undo did not even try (the entry stays Applied): a newer applied deepen of the same notch has to be
    // taken back first; lane M is measuring / the engine is in SOUNDCHECK (changing notches would corrupt the run).
    enum class Block : std::uint8_t { None, NewerFirst, Measuring, EngineSoundcheck };

    struct UndoOutcome
    {
        bool undone = false;
        AiEntryState state = AiEntryState::Applied;   // the entry's state after the call
        bool ringing = false;                         // D7: the slot's ring risk was raised at the undo (part 2 shows a chip)
        Block blocked = Block::None;
    };

    explicit AiApplyLedger (Environment env);

    /** Validate (validateApply), then drive the controller. `proposal.nid` is the GLOBAL id. */
    ApplyOutcome apply (const AiProposal& proposal, std::uint32_t proposalId, std::uint32_t generation,
                        std::uint32_t proposalEpoch, const std::vector<AiLiveNotch>& liveNotches,
                        const AiPolicyState& policy, AiApplySource source);

    UndoOutcome undo (std::uint32_t entryId);
    /** Logs an `undo_refused` and returns the outcome of an undo that was not attempted because of `why`. */
    UndoOutcome refuseUndo (std::uint32_t entryId, Block why);
    /** Every Applied entry, newest first. Returns how many were undone. */
    int undoAll();

    /** Re-reads each Applied entry against its notch (AiNotchProbe) and demotes it to
        Superseded / NotUndoable when that is what it now is. Cheap; the supervisor's tick calls it. */
    void refresh();

    /** A world-changing event (device restart, preset load, CLEAR ALL, engine mode, AI mode). Cancels every
        supervisor release still climbing (flag only: nothing is re-deepened) and marks that entry Superseded.
        Holds and finished deepens stay undoable. */
    void onInvalidate();

    [[nodiscard]] const std::vector<AiLedgerEntry>& entries() const noexcept { return entries_; }
    /** True when a NEWER still-applied deepen of the same notch exists: `entry` cannot be undone before it
        (taking the older one back first would orphan the newer one). */
    [[nodiscard]] static bool blockedByNewer (const std::vector<AiLedgerEntry>& entries, const AiLedgerEntry& entry);
    [[nodiscard]] std::optional<std::int64_t> lastReleaseAppliedMs() const noexcept { return lastReleaseMs_; }
    /** Releases applied from the call with this generation (the policy's "per turn" count). */
    [[nodiscard]] int releasesAppliedForGeneration (std::uint32_t generation) const;

    // --- lane L3c: the autonomous apply's own timestamped records --------------------------------
    // Kept apart from entries_ on purpose: entries_ is trimmed at kMaxEntries and loses a state when
    // an entry is undone, while a rolling limit must keep counting an action that was taken back.
    /** Fills the autonomy fields of `policy` for a proposal addressing `globalNid` from the call `generation`. */
    void fillAutonomy (AiPolicyState& policy, std::uint32_t globalNid, std::uint32_t generation,
                       int lane, float hz) const;
    /** D20 + phase review F2: the rolling per-place limits are keyed by (slot, bin +-1), the lane ignored and not by
        nid, so a notch released and re-placed at the same bin inherits them, and the right twin of a linked pair
        inherits the left one's. The stamps carry the notch's live frequency (F5). `binHz` is the analyser's bin width (0 = unknown: 23.4375). */
    void setBinHz (double binHz) noexcept { binHz_ = binHz; }
    /** Human undos of AUTONOMOUS entries in the last `windowMs` (the circuit breaker's count). */
    [[nodiscard]] int autonomousUndosSince (std::int64_t windowMs) const;
    /** Autonomous actions applied in the last kAiAutonomousWindowMs. */
    [[nodiscard]] int autonomousAppliedInWindow() const;
    /** Milliseconds until an autonomous deepen / any autonomous action of this notch is allowed again (0 = now). */
    [[nodiscard]] std::int64_t deepenLockedMs (int slot, int lane, float hz) const;
    [[nodiscard]] std::int64_t offLimitsMs (int slot, int lane, float hz) const;
    /** Autonomous holds of this notch applied in the last kAiHoldWindowMs (undone ones count). */
    [[nodiscard]] int holdsInWindow (int slot, int lane, float hz) const;

private:
    static constexpr std::size_t kMaxEntries = 64;

    [[nodiscard]] std::int64_t now() const { return env_.nowMs ? env_.nowMs() : 0; }
    void log (const juce::var& v) const { if (env_.logSink) env_.logSink (v); }
    void logRefusal (const AiProposal& p, std::uint32_t generation, AiApplySource source,
                     const char* refusal) const;
    void logEntry (const AiLedgerEntry& e, AiDecision decision, const char* reason, const char* state = nullptr) const;
    void trim();
    AiLedgerEntry* find (std::uint32_t id);
    UndoOutcome finishUndo (AiLedgerEntry& e, NotchController::AiApplyStatus status, bool ringing);

    Environment env_;
    std::vector<AiLedgerEntry> entries_;          // oldest first
    std::uint32_t nextId_ = 1;
    std::optional<std::int64_t> lastReleaseMs_;
    std::map<std::uint32_t, int> releasesByGeneration_;

    // Lane L3c.
    struct AutoRecord { std::int64_t ms; int slot; std::uint32_t localNid; AiProposal::Tool tool; std::uint32_t generation; };
    std::deque<AutoRecord> autoApplied_;                          // pruned to the last kAiAutonomousWindowMs
    struct NotchStamp { int slot; int lane; float hz; std::int64_t ms; };   // ms: when it happened / (off-limits) until
    std::deque<NotchStamp> autoDeepens_;                          // pruned to kAiDeepenGapPerNotchMs
    std::deque<NotchStamp> autoHolds_;                            // pruned to kAiHoldWindowMs
    std::deque<NotchStamp> offLimits_;                            // ms = until
    double binHz_ = 0.0;
    [[nodiscard]] bool sameNotch (const NotchStamp& s, int slot, int lane, float hz) const;
    std::deque<std::int64_t> autoUndoMs_;                         // human undos of autonomous entries
    void pruneAutonomy (std::int64_t nowMs);
};
