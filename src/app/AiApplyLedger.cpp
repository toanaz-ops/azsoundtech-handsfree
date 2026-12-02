#include "app/AiApplyLedger.h"

#include "app/AiSupervisor.h"   // aiDecisionEventToVar, slotOfGlobalNid / localNidOf

#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
using Tool = AiProposal::Tool;
using Status = NotchController::AiApplyStatus;

// An AI proposal a human approved is attributed to the AI (decision D16.2): the
// chart shows what the AI changed. The ai_decision line carries `source` so the
// log can tell "approved by a click" from L3c's "applied by itself".
constexpr Author kAiAuthor    = Author::Llm;
constexpr Author kUndoAuthor  = Author::Human;   // taking it back is a human action

const char* sourceName (AiApplySource s) noexcept
{
    return s == AiApplySource::HumanClick ? "human_click" : "autonomous";
}

double round3 (double v)
{
    return std::round (v * 1000.0) / 1000.0;
}
} // namespace

const char* aiEntryStateName (AiEntryState state) noexcept
{
    switch (state)
    {
        case AiEntryState::Applied:     return "applied";
        case AiEntryState::Undone:      return "undone";
        case AiEntryState::Superseded:  return "superseded";
        case AiEntryState::NotUndoable: return "not_undoable";
    }
    return "applied";
}

AiApplyLedger::AiApplyLedger (Environment env)
    : env_ (std::move (env))
{
}

void AiApplyLedger::logRefusal (const AiProposal& p, std::uint32_t generation, AiApplySource source,
                                const char* refusal) const
{
    // The shape L3a already writes: decision "refused" + `refusal`, plus `source`.
    auto v = aiDecisionEventToVar (generation, p.nid, p.tool, AiDecision::Refused, std::nullopt, nullptr);
    if (auto* o = v.getDynamicObject())
    {
        o->setProperty ("refusal", juce::String (refusal));
        o->setProperty ("source", juce::String (sourceName (source)));
    }
    log (v);
}

AiApplyLedger::ApplyOutcome AiApplyLedger::apply (const AiProposal& proposal, std::uint32_t proposalId,
                                                  std::uint32_t generation, std::uint32_t proposalEpoch,
                                                  const std::vector<AiLiveNotch>& liveNotches,
                                                  const AiPolicyState& policy, AiApplySource source)
{
    ApplyOutcome out;
    if (const auto refusal = validateApply (proposal, proposalEpoch, liveNotches, policy, source))
    {
        out.refusal = refusal;
        logRefusal (proposal, generation, source, aiRefusalName (*refusal));
        return out;
    }

    const int slot = AiSupervisor::slotOfGlobalNid (proposal.nid);
    const auto localNid = AiSupervisor::localNidOf (proposal.nid);
    NotchController* controller = env_.controllerFor ? env_.controllerFor (slot) : nullptr;
    if (controller == nullptr)
    {
        out.refusal = AiRefusal::UnknownNid;
        logRefusal (proposal, generation, source, aiRefusalName (AiRefusal::UnknownNid));
        return out;
    }

    // The controller re-validates under its own lock; a refusal there is the
    // authoritative one (the snapshot the validator read may be a block old).
    NotchController::AiApplyResult r;
    switch (proposal.tool)
    {
        case Tool::Deepen:
            r = controller->retuneNotch (localNid, (double) proposal.expectHz, (double) proposal.targetDb, kAiAuthor);
            break;
        case Tool::Hold:
            r = controller->holdNotch (localNid, (double) proposal.expectHz, proposal.holdSeconds, kAiAuthor);
            break;
        case Tool::Release:
            r = controller->requestRelease (localNid, (double) proposal.expectHz, kAiAuthor);
            break;
        case Tool::NoAction:
            r.status = Status::InvalidArgument;   // validateApply already refused it
            break;
    }
    if (! r.ok())
    {
        out.controllerStatus = r.status;
        logRefusal (proposal, generation, source, NotchController::aiApplyStatusName (r.status));
        return out;
    }

    AiLedgerEntry e;
    e.id = nextId_++;
    e.proposalId = proposalId;
    e.generation = generation;
    e.proposal = proposal;
    e.slot = slot; e.lane = r.lane; e.index = r.index; e.localNid = localNid;
    e.source = source;
    e.state = AiEntryState::Applied;
    e.appliedMs = now();
    e.fromDb = r.fromDb; e.toDb = r.toDb;
    e.priorDeepestDb = r.priorDeepestDb;
    e.priorReleasedSteps = r.priorReleasedSteps;
    e.revision = r.revision;
    // F5: the place stamps carry the notch's LIVE frequency (the controller read it under its lock), never the
    // model's expect_hz: that one may be a bin off, and a stamp a bin off is a place the operator never meant.
    const float placeHz = std::isfinite (r.hz) && r.hz > 0.0 ? (float) r.hz : proposal.expectHz;
    e.placeHz = placeHz;
    entries_.push_back (e);
    trim();

    if (source == AiApplySource::Autonomous)
    {
        pruneAutonomy (e.appliedMs);
        autoApplied_.push_back ({ e.appliedMs, slot, localNid, proposal.tool, generation });
        if (proposal.tool == Tool::Deepen)
            autoDeepens_.push_back ({ slot, e.lane, placeHz, e.appliedMs });
        if (proposal.tool == Tool::Hold)
            autoHolds_.push_back ({ slot, e.lane, placeHz, e.appliedMs });
    }

    if (proposal.tool == Tool::Release)
    {
        lastReleaseMs_ = e.appliedMs;
        ++releasesByGeneration_[generation];
        if (releasesByGeneration_.size() > 16)
            releasesByGeneration_.erase (releasesByGeneration_.begin());
    }

    auto v = aiDecisionEventToVar (generation, proposal.nid, proposal.tool, AiDecision::Applied, std::nullopt, nullptr);
    if (auto* o = v.getDynamicObject())
    {
        o->setProperty ("source", juce::String (sourceName (source)));
        o->setProperty ("entry", (juce::int64) e.id);
        o->setProperty ("hz", round3 ((double) proposal.expectHz));
        if (proposal.tool == Tool::Deepen)
        {
            o->setProperty ("from_db", round3 (e.fromDb));
            o->setProperty ("to_db", round3 (e.toDb));
        }
        if (proposal.tool == Tool::Hold)
            o->setProperty ("hold_s", proposal.holdSeconds);
    }
    log (v);

    out.applied = true;
    out.entryId = e.id;
    return out;
}

AiLedgerEntry* AiApplyLedger::find (std::uint32_t id)
{
    for (auto& e : entries_)
        if (e.id == id)
            return &e;
    return nullptr;
}

AiApplyLedger::UndoOutcome AiApplyLedger::finishUndo (AiLedgerEntry& e, Status status, bool ringing)
{
    UndoOutcome out;
    out.ringing = ringing;
    const bool isRelease = e.proposal.tool == Tool::Release;
    if (status == Status::Ok)
    {
        e.state = AiEntryState::Undone;
        out.undone = true;
        if (e.source == AiApplySource::Autonomous)
        {
            // The operator said no to something the AI did by itself: the notch is off-limits to it for a
            // while, and the undo counts toward the circuit breaker (the supervisor reads it).
            const auto t = now();
            pruneAutonomy (t);
            offLimits_.push_back ({ e.slot, e.lane, e.placeHz, t + kAiUndoOffLimitsMs });
            autoUndoMs_.push_back (t);
        }
    }
    else if (isRelease && status == Status::NotFound)
        e.state = AiEntryState::NotUndoable;   // a completed release is not undoable
    else
        e.state = AiEntryState::Superseded;    // the notch moved on (or is gone)
    out.state = e.state;

    auto v = aiDecisionEventToVar (e.generation, e.proposal.nid, e.proposal.tool,
                                   out.undone ? AiDecision::Undone : AiDecision::UndoRefused, std::nullopt, nullptr);
    if (auto* o = v.getDynamicObject())
    {
        o->setProperty ("source", juce::String ("human_click"));
        o->setProperty ("entry", (juce::int64) e.id);
        if (! out.undone)
            o->setProperty ("refusal", juce::String (NotchController::aiApplyStatusName (status)));
        o->setProperty ("state", juce::String (aiEntryStateName (e.state)));
        if (ringing)
            o->setProperty ("ringing", true);
    }
    log (v);
    return out;
}

AiApplyLedger::UndoOutcome AiApplyLedger::undo (std::uint32_t entryId)
{
    UndoOutcome none;
    auto* e = find (entryId);
    if (e == nullptr)
        return none;
    none.state = e->state;
    if (e->state != AiEntryState::Applied)
        return none;   // already undone, superseded or not undoable: nothing to do, nothing logged
    if (blockedByNewer (entries_, *e))
        return refuseUndo (entryId, Block::NewerFirst);

    NotchController* controller = env_.controllerFor ? env_.controllerFor (e->slot) : nullptr;
    if (controller == nullptr)
        return finishUndo (*e, Status::NotFound, false);

    // D7: an undo while the bin rings is still allowed (a human action, ramped
    // 10 ms, shallower only); part 2 shows a warning chip from `ringing`.
    const bool ringing = controller->isRingRiskRaised();
    NotchController::AiApplyResult r;
    switch (e->proposal.tool)
    {
        case Tool::Deepen:
            r = controller->undoRetune (e->localNid, e->toDb, e->revision, e->fromDb, e->priorDeepestDb, kUndoAuthor);
            break;
        case Tool::Hold:
            r = controller->cancelHold (e->localNid);
            break;
        case Tool::Release:
            r = controller->cancelRelease (e->localNid, e->fromDb, kUndoAuthor);
            break;
        case Tool::NoAction:
            r.status = Status::InvalidArgument;
            break;
    }
    if (r.ok() && e->proposal.tool == Tool::Deepen)
    {
        // Two deepens in a row on one notch (-6 -> -12 -> -18): taking the second back
        // stamps a new revision, so the first one's recorded revision must follow, or
        // "undo all" could never reach it. Only an entry whose result is exactly the
        // depth this undo restored is a link of the chain.
        for (auto& earlier : entries_)
            if (earlier.id != e->id && earlier.state == AiEntryState::Applied
                && earlier.proposal.tool == Tool::Deepen
                && earlier.slot == e->slot && earlier.localNid == e->localNid
                && std::fabs (earlier.toDb - e->fromDb) < 1.0e-3)
                earlier.revision = r.revision;
    }
    return finishUndo (*e, r.status, ringing);
}

bool AiApplyLedger::blockedByNewer (const std::vector<AiLedgerEntry>& entries, const AiLedgerEntry& entry)
{
    if (entry.state != AiEntryState::Applied || entry.proposal.tool != Tool::Deepen)
        return false;
    for (const auto& later : entries)
        if (later.id > entry.id && later.state == AiEntryState::Applied && later.proposal.tool == Tool::Deepen
            && later.slot == entry.slot && later.localNid == entry.localNid)
            return true;
    return false;
}

void AiApplyLedger::logEntry (const AiLedgerEntry& e, AiDecision decision, const char* reason, const char* state) const
{
    auto v = aiDecisionEventToVar (e.generation, e.proposal.nid, e.proposal.tool, decision, std::nullopt, nullptr);
    if (auto* o = v.getDynamicObject())
    {
        o->setProperty ("entry", (juce::int64) e.id);
        if (reason != nullptr)
            o->setProperty ("reason", juce::String (reason));
        if (state != nullptr)
            o->setProperty ("state", juce::String (state));
    }
    log (v);
}

AiApplyLedger::UndoOutcome AiApplyLedger::refuseUndo (std::uint32_t entryId, Block why)
{
    UndoOutcome out;
    out.blocked = why;
    auto* e = find (entryId);
    if (e == nullptr)
        return out;
    out.state = e->state;
    const char* name = why == Block::NewerFirst ? "newer_entry_first"
                     : why == Block::Measuring  ? "measuring" : "engine_soundcheck";
    auto v = aiDecisionEventToVar (e->generation, e->proposal.nid, e->proposal.tool, AiDecision::UndoRefused,
                                   std::nullopt, nullptr);
    if (auto* o = v.getDynamicObject())
    {
        o->setProperty ("source", juce::String ("human_click"));
        o->setProperty ("entry", (juce::int64) e->id);
        o->setProperty ("refusal", juce::String (name));
    }
    log (v);
    return out;
}

int AiApplyLedger::undoAll()
{
    refresh();
    int undone = 0;
    for (std::size_t i = entries_.size(); i-- > 0;)
        if (entries_[i].state == AiEntryState::Applied && undo (entries_[i].id).undone)
            ++undone;
    return undone;
}

void AiApplyLedger::refresh()
{
    for (auto& e : entries_)
    {
        if (e.state != AiEntryState::Applied)
            continue;
        NotchController* controller = env_.controllerFor ? env_.controllerFor (e.slot) : nullptr;
        if (controller == nullptr)
            continue;
        // A deepen that a LATER, still-applied deepen of the same notch builds on is
        // judged through that later one (the chain above), not on its own.
        if (e.proposal.tool == Tool::Deepen)
        {
            bool covered = false;
            for (const auto& later : entries_)
                covered = covered || (later.id > e.id && later.state == AiEntryState::Applied
                                      && later.proposal.tool == Tool::Deepen
                                      && later.slot == e.slot && later.localNid == e.localNid);
            if (covered)
                continue;
        }
        const auto probe = controller->probeNotchByNid (e.localNid);
        const auto before = e.state;
        const char* why = "notch_moved_on";
        switch (e.proposal.tool)
        {
            case Tool::Deepen:
                if (! probe.found || probe.revision != e.revision || std::fabs (probe.depthDb - e.toDb) > 1.0e-3)
                    e.state = AiEntryState::Superseded;
                break;
            case Tool::Hold:
                if (! probe.found)
                    e.state = AiEntryState::Superseded;
                else if (! probe.held)
                {
                    e.state = AiEntryState::NotUndoable;   // ran out: nothing left to take back
                    why = "hold_expired";
                }
                break;
            case Tool::Release:
                if (! probe.found)
                {
                    e.state = AiEntryState::NotUndoable;   // completed (or the notch was wiped): not undoable
                    why = "release_completed";
                }
                else if (! probe.supervisorRelease)
                {
                    e.state = AiEntryState::Superseded;    // cancelled by a ringing bin
                    why = "release_cancelled";
                }
                break;
            case Tool::NoAction:
                break;
        }
        if (e.state != before)
            logEntry (e, AiDecision::Superseded, why, aiEntryStateName (e.state));
    }
}

void AiApplyLedger::onInvalidate()
{
    for (auto& e : entries_)
    {
        if (e.state != AiEntryState::Applied || e.proposal.tool != Tool::Release)
            continue;
        NotchController* controller = env_.controllerFor ? env_.controllerFor (e.slot) : nullptr;
        if (controller == nullptr)
            continue;
        // Flag only (NaN = no restore): the notch stays where the ladder left it and
        // the ordinary ladder takes over from a restarted quiet clock.
        controller->cancelRelease (e.localNid, std::numeric_limits<double>::quiet_NaN(), kUndoAuthor);
        e.state = AiEntryState::Superseded;
        logEntry (e, AiDecision::Invalidated, "invalidate", aiEntryStateName (e.state));
    }
}

int AiApplyLedger::releasesAppliedForGeneration (std::uint32_t generation) const
{
    const auto it = releasesByGeneration_.find (generation);
    return it == releasesByGeneration_.end() ? 0 : it->second;
}

void AiApplyLedger::trim()
{
    // Bounded: drop the oldest entries that are no longer undoable first.
    while (entries_.size() > kMaxEntries)
    {
        auto it = std::find_if (entries_.begin(), entries_.end(),
                                [] (const AiLedgerEntry& e) { return e.state != AiEntryState::Applied; });
        entries_.erase (it != entries_.end() ? it : entries_.begin());
    }
}

// ---------------------------------------------------------------------------
// Lane L3c: the autonomous apply's own records.

void AiApplyLedger::pruneAutonomy (std::int64_t nowMs)
{
    while (! autoApplied_.empty() && nowMs - autoApplied_.front().ms >= kAiAutonomousWindowMs)
        autoApplied_.pop_front();
    while (! autoUndoMs_.empty() && nowMs - autoUndoMs_.front() >= kAiUndoBreakerWindowMs)
        autoUndoMs_.pop_front();
    while (! autoDeepens_.empty() && nowMs - autoDeepens_.front().ms >= kAiDeepenGapPerNotchMs)
        autoDeepens_.pop_front();
    while (! autoHolds_.empty() && nowMs - autoHolds_.front().ms >= kAiHoldWindowMs)
        autoHolds_.pop_front();
    offLimits_.erase (std::remove_if (offLimits_.begin(), offLimits_.end(),
                                      [nowMs] (const NotchStamp& s) { return nowMs >= s.ms; }),
                      offLimits_.end());
}

// Same place = same slot, bin index within one of each other, THE LANE IGNORED (phase review F2). Keyed by place,
// not by nid: a notch that was released and re-placed at the same bin is the same notch to the operator who said
// no to it, and on a linked stereo slot the left and the right notch of a pair are one notch to the operator
// (the controller places one per lane). Strictly tighter than the lane-keyed form it replaces. The lane stays in
// the stamp (it is logged), but never in the comparison.
bool AiApplyLedger::sameNotch (const NotchStamp& s, int slot, int /*lane*/, float hz) const
{
    if (s.slot != slot)
        return false;
    const double bin = binHz_ > 0.0 ? binHz_ : 23.4375;
    return std::llabs (std::llround ((double) s.hz / bin) - std::llround ((double) hz / bin)) <= 1;
}

int AiApplyLedger::autonomousAppliedInWindow() const
{
    const auto t = now();
    int n = 0;
    for (const auto& r : autoApplied_)
        if (t - r.ms < kAiAutonomousWindowMs)
            ++n;
    return n;
}

int AiApplyLedger::autonomousUndosSince (std::int64_t windowMs) const
{
    const auto t = now();
    int n = 0;
    for (const auto ms : autoUndoMs_)
        if (t - ms < windowMs)
            ++n;
    return n;
}

std::int64_t AiApplyLedger::deepenLockedMs (int slot, int lane, float hz) const
{
    std::int64_t best = 0;
    for (const auto& s : autoDeepens_)
        if (sameNotch (s, slot, lane, hz))
            best = std::max (best, kAiDeepenGapPerNotchMs - (now() - s.ms));
    return best;
}

std::int64_t AiApplyLedger::offLimitsMs (int slot, int lane, float hz) const
{
    std::int64_t best = 0;
    for (const auto& s : offLimits_)
        if (sameNotch (s, slot, lane, hz))
            best = std::max (best, s.ms - now());
    return best;
}

int AiApplyLedger::holdsInWindow (int slot, int lane, float hz) const
{
    int n = 0;
    for (const auto& s : autoHolds_)
        if (now() - s.ms < kAiHoldWindowMs && sameNotch (s, slot, lane, hz))
            ++n;
    return n;
}

void AiApplyLedger::fillAutonomy (AiPolicyState& policy, std::uint32_t globalNid, std::uint32_t generation,
                                  int lane, float hz) const
{
    const int slot = AiSupervisor::slotOfGlobalNid (globalNid);
    const auto local = AiSupervisor::localNidOf (globalNid);
    policy.autoDeepensThisTurn = policy.autoHoldsThisTurn = policy.autoActionsOnNotchThisTurn = 0;
    policy.autoAppliedInWindow = 0;
    policy.lastAutoDeepenOnNotchMs.reset();
    policy.offLimitsUntilMs.reset();

    for (const auto& r : autoApplied_)
    {
        if (policy.nowMs - r.ms < kAiAutonomousWindowMs)
            ++policy.autoAppliedInWindow;
        if (r.generation != generation)
            continue;
        if (r.tool == Tool::Deepen) ++policy.autoDeepensThisTurn;
        if (r.tool == Tool::Hold)   ++policy.autoHoldsThisTurn;
        if (r.slot == slot && r.localNid == local) ++policy.autoActionsOnNotchThisTurn;
    }
    policy.autoHoldsOnNotchInWindow = holdsInWindow (slot, lane, hz);
    for (const auto& s : autoDeepens_)
        if (sameNotch (s, slot, lane, hz) && (! policy.lastAutoDeepenOnNotchMs || s.ms > *policy.lastAutoDeepenOnNotchMs))
            policy.lastAutoDeepenOnNotchMs = s.ms;
    for (const auto& s : offLimits_)
        if (sameNotch (s, slot, lane, hz) && (! policy.offLimitsUntilMs || s.ms > *policy.offLimitsUntilMs))
            policy.offLimitsUntilMs = s.ms;
}
