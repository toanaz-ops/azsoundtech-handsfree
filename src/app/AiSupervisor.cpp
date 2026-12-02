#include "app/AiSupervisor.h"
#include "app/AppSettings.h"

#include "app/SessionLogger.h"

#include <algorithm>
#include <cmath>

static_assert (AiSupervisor::kMaxPersistedCallStarts == kAiCallStartsKept, "the settings file keeps as many call starts as the supervisor persists");

namespace
{
// Same rounding the other session-log shapers use: JSON::toString would print a
// double to full precision.
double roundSig3 (double v)
{
    if (v == 0.0 || ! std::isfinite (v)) return 0.0;
    const double e = std::floor (std::log10 (std::abs (v)));
    const double scale = std::pow (10.0, 2.0 - e);
    return std::round (v * scale) / scale;
}

// State-file numbers: 2 decimals, always finite.
double round2 (double v)
{
    if (! std::isfinite (v)) return 0.0;
    return std::round (v * 100.0) / 100.0;
}

// next_rung_db is a TARGET the model echoes back and the validator compares at
// 0.001 dB: 2 decimals could move an off-ladder ceiling by up to 0.005 dB.
double round3 (double v)
{
    if (! std::isfinite (v)) return 0.0;
    return std::round (v * 1000.0) / 1000.0;
}

const char* originText (NotchController::Origin o)
{
    switch (o)
    {
        case NotchController::Origin::Detector:   return "detector";
        case NotchController::Origin::Preset:     return "preset";
        case NotchController::Origin::Manual:     return "manual";
        case NotchController::Origin::Soundcheck: return "soundcheck";
    }
    return "detector";
}

const char* engineModeText (AiEngineMode m)
{
    switch (m)
    {
        case AiEngineMode::Auto:       return "auto";
        case AiEngineMode::Soundcheck: return "soundcheck";
        case AiEngineMode::Bypass:     return "bypass";
    }
    return "auto";
}

const char* ringRiskText (AiRingRisk r)
{
    switch (r)
    {
        case AiRingRisk::Na:       return "na";
        case AiRingRisk::Low:      return "low";
        case AiRingRisk::Rising:   return "rising";
        case AiRingRisk::Critical: return "critical";
    }
    return "na";
}

// Fixed Vietnamese status lines, UTF-8 escaped (MSVC is not run with /utf-8).
juce::String viText (const char* utf8) { return juce::String::fromUTF8 (utf8); }
} // namespace

//==============================================================================
juce::var aiModeEventToVar (AiMode requested, AiMode effectiveLlm, AiMode effectiveNetwork)
{
    auto v = SessionLogger::makeEvent ("ai_mode");
    auto* o = v.getDynamicObject();
    o->setProperty ("mode", juce::String (aiModeToString (requested)));
    o->setProperty ("effective_llm", juce::String (aiModeToString (effectiveLlm)));
    o->setProperty ("effective_network", juce::String (aiModeToString (effectiveNetwork)));
    return v;
}

juce::var aiModeDemotionEventToVar (AiDemotion cause, AiMode effectiveNetwork)
{
    auto v = SessionLogger::makeEvent ("ai_mode");
    auto* o = v.getDynamicObject();
    o->setProperty ("mode", juce::String (aiModeToString (AiMode::Suggest)));
    o->setProperty ("effective_llm", juce::String (aiModeToString (AiMode::Suggest)));
    o->setProperty ("effective_network", juce::String (aiModeToString (effectiveNetwork)));
    o->setProperty ("from", juce::String (aiModeToString (AiMode::Act)));
    o->setProperty ("to", juce::String (aiModeToString (AiMode::Suggest)));
    o->setProperty ("cause", juce::String (aiDemotionName (cause)));
    return v;
}

juce::var aiCallEventToVar (const juce::String& trigger, std::uint32_t generation,
                            double ms, const juce::String& status, const AiUsage* usage)
{
    auto v = SessionLogger::makeEvent ("ai_call");
    auto* o = v.getDynamicObject();
    o->setProperty ("trigger", trigger);
    o->setProperty ("gen", (juce::int64) generation);
    o->setProperty ("ms", roundSig3 (ms));
    o->setProperty ("status", status);
    if (usage != nullptr)
    {
        // null, not 0, for a count the provider did not report.
        auto* u = new juce::DynamicObject();
        u->setProperty ("input_tokens",  usage->inputTokens  ? juce::var ((juce::int64) *usage->inputTokens)  : juce::var());
        u->setProperty ("output_tokens", usage->outputTokens ? juce::var ((juce::int64) *usage->outputTokens) : juce::var());
        o->setProperty ("usage", juce::var (u));
    }
    return v;
}

juce::var aiProposalEventToVar (std::uint32_t generation, const AiProposal& p)
{
    auto v = SessionLogger::makeEvent ("ai_proposal");
    auto* o = v.getDynamicObject();
    o->setProperty ("gen", (juce::int64) generation);
    o->setProperty ("tool", juce::String (aiToolName (p.tool)));
    if (p.tool != AiProposal::Tool::NoAction)   // no_action addresses no notch
    {
        // `p.nid` is the GLOBAL id; a log reader joins on notch_set lines, which
        // carry the controller-local nid, so the line says slot + local nid.
        o->setProperty ("slot", AiSupervisor::slotOfGlobalNid (p.nid));
        o->setProperty ("nid", (juce::int64) AiSupervisor::localNidOf (p.nid));
        o->setProperty ("hz", roundSig3 ((double) p.expectHz));
    }
    if (p.tool == AiProposal::Tool::Deepen)
        o->setProperty ("target_db", roundSig3 ((double) p.targetDb));
    if (p.tool == AiProposal::Tool::Hold)
        o->setProperty ("hold_s", p.holdSeconds);
    o->setProperty ("reason", juce::String (aiReasonName (p.reason)));
    return v;
}

juce::var aiDecisionEventToVar (std::uint32_t generation, std::uint32_t nid,
                                AiProposal::Tool tool, AiDecision decision,
                                std::optional<AiRefusal> refusal, const char* reason)
{
    auto v = SessionLogger::makeEvent ("ai_decision");
    auto* o = v.getDynamicObject();
    o->setProperty ("gen", (juce::int64) generation);
    o->setProperty ("slot", AiSupervisor::slotOfGlobalNid (nid));   // `nid` is GLOBAL: log slot + local nid
    o->setProperty ("nid", (juce::int64) AiSupervisor::localNidOf (nid));
    o->setProperty ("tool", juce::String (aiToolName (tool)));
    o->setProperty ("decision", juce::String (aiDecisionName (decision)));
    if (refusal)
        o->setProperty ("refusal", juce::String (aiRefusalName (*refusal)));
    // `reason` explains an `expired` decision (superseded, or the validator's
    // refusal name when the proposal stopped validating against the live notch).
    if (reason != nullptr)
        o->setProperty ("reason", juce::String (reason));
    return v;
}

const char* aiTriggerName (AiTrigger t) noexcept
{
    switch (t)
    {
        case AiTrigger::RecurringBin: return "recurring_bin";
        case AiTrigger::AtCeiling:    return "at_ceiling";
        case AiTrigger::Heartbeat:    return "heartbeat";
        case AiTrigger::Manual:       return "manual";
    }
    return "manual";
}

//==============================================================================
std::uint32_t AiSupervisor::globalNid (int slot, std::uint32_t localNid) noexcept
{
    if (slot < 0 || slot >= kMaxSlots || localNid == 0 || localNid > 0xFFFFFFu)
        return 0;
    return ((std::uint32_t) slot << 24) | localNid;
}

juce::String AiSupervisor::buildStateJson (const AiStateSnapshot& state, std::uint32_t generation,
                                           AiMode aiMode, AiTrigger trigger, const AiAutonomyView* autonomy)
{
    const double sr = std::isfinite (state.sampleRate) && state.sampleRate >= 1.0 ? state.sampleRate : 48000.0;
    const double binHz = std::isfinite (state.binHz) && state.binHz >= 0.001 ? state.binHz : sr / 2048.0;

    auto* root = new juce::DynamicObject();
    root->setProperty ("schema", 2);
    root->setProperty ("generation", (juce::int64) generation);
    // The file only ever says what the supervisor is allowed to be: suggest or act.
    root->setProperty ("ai_mode", aiMode == AiMode::Act ? "act" : "suggest");
    root->setProperty ("engine_mode", engineModeText (state.engineMode));
    root->setProperty ("sample_rate", round2 (sr));
    root->setProperty ("bin_hz", round2 (binHz) >= 0.01 ? round2 (binHz) : binHz);
    root->setProperty ("trigger", aiTriggerName (trigger));

    // Lane L3c: in Act the model is shown the limits C++ holds it to ("a rule C++ enforces must be visible to the
    // model"). Same numbers as the constants the validator reads; written ONLY in Act, so a Suggest-mode file is
    // byte-identical to L3b's and an older sidecar still reads it.
    const bool showLimits = aiMode == AiMode::Act;
    if (showLimits)
    {
        auto* lim = new juce::DynamicObject();
        lim->setProperty ("max_deepens_per_turn", kAiMaxDeepensPerTurn);
        lim->setProperty ("max_holds_per_turn", kAiMaxHoldsPerTurn);
        lim->setProperty ("max_releases_per_turn", kAiMaxReleasesPerTurn);
        lim->setProperty ("max_actions_per_notch_per_turn", kAiMaxActionsPerNotchPerTurn);
        lim->setProperty ("max_applied_per_window", kAiMaxAutonomousPerWindow);
        lim->setProperty ("window_s", (int) (kAiAutonomousWindowMs / 1000));
        lim->setProperty ("applied_in_window", autonomy != nullptr ? autonomy->appliedInWindow : 0);
        lim->setProperty ("deepen_gap_s", (int) (kAiDeepenGapPerNotchMs / 1000));
        lim->setProperty ("min_release_gap_s", (int) (kAiMinReleaseGapMs / 1000));
        lim->setProperty ("undo_off_limits_s", (int) (kAiUndoOffLimitsMs / 1000));
        lim->setProperty ("max_holds_per_notch_per_window", kAiMaxHoldsPerNotchPerWindow);   // D20
        lim->setProperty ("hold_window_s", (int) (kAiHoldWindowMs / 1000));
        lim->setProperty ("undo_breaker_count", kAiUndoBreakerCount);                      // D20: the numbers the prompt quotes
        lim->setProperty ("undo_breaker_window_s", (int) (kAiUndoBreakerWindowMs / 1000));
        root->setProperty ("limits", juce::var (lim));
    }

    juce::Array<juce::var> slots;
    std::set<std::uint32_t> seenNids;
    std::set<int> seenSlots;
    for (const auto& s : state.slots)
    {
        if ((int) slots.size() >= kMaxSlots)
            break;
        if (s.slot < 0 || s.slot >= kMaxSlots || ! seenSlots.insert (s.slot).second)
            continue;

        auto* so = new juce::DynamicObject();
        so->setProperty ("slot", s.slot);
        so->setProperty ("ring_risk", ringRiskText (s.ringRisk));
        const bool scoreOk = s.hasRingRiskScore && std::isfinite (s.ringRiskScore)
                             && s.ringRiskScore >= 0.0f && s.ringRiskScore <= 1.0e6f;
        so->setProperty ("ring_risk_score", scoreOk ? juce::var (round2 ((double) s.ringRiskScore)) : juce::var());

        juce::Array<juce::var> notches;
        for (const auto& n : s.notches)
        {
            if ((int) notches.size() >= kMaxNotchesPerSlot)
                break;
            const auto gnid = globalNid (s.slot, n.nid);
            if (gnid == 0 || seenNids.count (gnid) != 0)
                continue;
            const double hz = round2 ((double) n.hz), q = round2 ((double) n.q);
            if (! std::isfinite ((double) n.hz) || ! std::isfinite ((double) n.q) || ! std::isfinite ((double) n.depthDb)
                || ! std::isfinite ((double) n.ceilingDb) || ! std::isfinite (n.seenS)
                || hz < 0.01 || hz > sr / 2.0 || q < 0.01
                || n.lane < 0 || n.lane > 1 || n.index < 0 || n.index > 63)
                continue;
            seenNids.insert (gnid);

            auto* no = new juce::DynamicObject();
            no->setProperty ("nid", (juce::int64) gnid);
            no->setProperty ("lane", n.lane);
            no->setProperty ("index", n.index);
            no->setProperty ("hz", hz);
            no->setProperty ("q", q);
            // All three dB fields are rounded the same way, and the advertised
            // rung is computed FROM the rounded values the file carries, so the
            // sidecar's "beyond the ceiling" check can never disagree with it.
            const double depthR   = round3 (juce::jlimit (-120.0, 0.0, (double) n.depthDb));
            const double ceilingR = round3 (juce::jlimit (-120.0, 0.0, (double) n.ceilingDb));
            no->setProperty ("depth_db", depthR);
            no->setProperty ("ceiling_db", ceilingR);
            // The ONE legal deepen target (the validator's own function), or null.
            const auto nextRung = aiNextRungDb (depthR, ceilingR);
            no->setProperty ("next_rung_db", nextRung ? juce::var (round3 (*nextRung)) : juce::var());
            no->setProperty ("origin", originText (n.origin));
            no->setProperty ("placed_by", authorName (n.placedBy));
            no->setProperty ("last_changed_by", authorName (n.lastChangedBy));
            no->setProperty ("seen_s", round2 (juce::jlimit (0.0, 1.0e8, n.seenS)));
            no->setProperty ("hold_s", 0);   // L3a: nothing is held
            no->setProperty ("verdict", "none");
            if (showLimits)
            {
                const auto lockedOf = [&] (const std::map<std::uint32_t, int>* m)
                {
                    if (m == nullptr)
                        return 0;
                    const auto it = m->find (gnid);
                    return it == m->end() ? 0 : it->second;
                };
                no->setProperty ("deepen_locked_s", lockedOf (autonomy != nullptr ? &autonomy->deepenLockedS : nullptr));
                no->setProperty ("off_limits_s", lockedOf (autonomy != nullptr ? &autonomy->offLimitsS : nullptr));
                no->setProperty ("holds_left", juce::jmax (0, kAiMaxHoldsPerNotchPerWindow
                                                                 - lockedOf (autonomy != nullptr ? &autonomy->holdsUsed : nullptr)));
            }
            notches.add (juce::var (no));
        }
        so->setProperty ("notches", notches);
        slots.add (juce::var (so));
    }
    root->setProperty ("slots", slots);
    return juce::JSON::toString (juce::var (root), false);
}

//==============================================================================
namespace
{
struct NotchWhere { int slot, lane, index; float hz; };

// The notches as the validator sees them (shared by the book's re-check and the
// result path, so the two cannot disagree about ring risk or bin width).
std::vector<AiLiveNotch> buildLiveNotches (const AiStateSnapshot& state, double binHzHint,
                                           std::map<std::uint32_t, NotchWhere>* where)
{
    std::vector<AiLiveNotch> live;
    for (const auto& s : state.slots)
        for (const auto& n : s.notches)
        {
            const auto g = AiSupervisor::globalNid (s.slot, n.nid);
            if (g == 0)
                continue;
            AiLiveNotch l;
            l.nid = g; l.slot = s.slot; l.lane = n.lane; l.index = n.index; l.hz = n.hz; l.depthDb = n.depthDb;
            l.ringRiskValid = s.hasRingRiskScore; l.ringRiskScore = s.ringRiskScore;
            l.held = n.held; l.supervisorRelease = n.supervisorRelease;
            l.ceilingDb = n.ceilingDb; l.origin = n.origin;
            l.binHz = (float) (state.binHz > 0.0 ? state.binHz : binHzHint);
            l.ringRisk = s.ringRisk;
            live.push_back (l);
            if (where != nullptr)
                (*where)[g] = { s.slot, n.lane, n.index, n.hz };
        }
    return live;
}
} // namespace

AiSupervisor::AiSupervisor (Environment env)
    : env_ (std::move (env))
    , ledger_ (AiApplyLedger::Environment { env_.controllerFor, env_.nowMs, env_.logSink })
{
    jassert (env_.nowMs != nullptr && env_.launcher != nullptr && env_.readState != nullptr);
    appStartMs_ = env_.nowMs();
    reloadPersistedState();
}

// Reads the persisted call starts and MERGES them with the ones this process
// already holds (never drops an in-process start). Called at construction and
// again whenever the stored data may have changed under us (MainComponent calls
// it from enableSettings(): the supervisor is built before the settings file
// is read, so the constructor alone saw an empty list).
void AiSupervisor::reloadPersistedState()
{
    if (! env_.loadCallStarts)
        return;
    // Malformed entries (non-positive) are dropped; order is not trusted.
    auto merged = callStartsWall_;
    for (const auto v : env_.loadCallStarts())
        if (v > 0)
            merged.push_back (v);
    // A start more than kFutureToleranceMs ahead of the wall clock cannot be
    // real. Trade-off: if the clock was set back, those entries stop counting
    // (budget is freed); but a clock that was set forward and back again can
    // no longer brick the supervisor behind an entry dated days ahead. Entries
    // within the tolerance stay and count as "now" (see spendLimitsAllow).
    const auto wall = wallNow();
    merged.erase (std::remove_if (merged.begin(), merged.end(),
                                  [wall] (std::int64_t v) { return v > wall + kFutureToleranceMs; }),
                  merged.end());
    std::sort (merged.begin(), merged.end());
    merged.erase (std::unique (merged.begin(), merged.end()), merged.end());
    if ((int) merged.size() > kMaxPersistedCallStarts)
        merged.erase (merged.begin(), merged.end() - kMaxPersistedCallStarts);
    callStartsWall_ = std::move (merged);
}

std::int64_t AiSupervisor::wallNow() const
{
    return env_.wallMs ? env_.wallMs() : env_.nowMs();
}

AiSupervisor::~AiSupervisor()
{
    shutdown();
}

void AiSupervisor::setRequestedMode (AiMode mode)
{
    if (mode == AiMode::Act && actLocked_)
        mode = AiMode::Suggest;   // a circuit breaker took Act away until the app restarts
    if (mode == requested_)
        return;
    requested_ = mode;
    if (mode == AiMode::Act)
        lastDemotion_.reset();   // D20: the operator switched it back on; the old notice is answered
    consecutiveFailures_ = 0;   // any AI-mode change lifts the failure pause
    log (aiModeEventToVar (requested_, effectiveLlmMode(), effectiveNetworkMode()));
    cancelWorld();

    if (effectiveLlmMode() < AiMode::Suggest)
    {
        pendingRecurring_ = pendingManual_ = false;
        while (! proposals_.empty())
            removeProposal (proposals_.size() - 1, AiDecision::Expired);
    }
    changed();
}

void AiSupervisor::bumpGeneration()
{
    ++generation_;
    if (generation_ == 0)
        generation_ = 1;
}

void AiSupervisor::invalidate()
{
    cancelWorld();
}

void AiSupervisor::noteWorldEvent (AiDemotion cause)
{
    if (effectiveLlmMode() == AiMode::Act)
        demoteAct (cause);
    else
        cancelWorld();
}

// Act -> Suggest (for the rest of the session only when the cause is a judgement breaker, D20). ONE path: the requested mode itself moves (so the switch, the
// settings and the log all say the same thing -- a switch that says TU LAI over a Suggest supervisor is the
// lie D13 refused), and the pause counter is NOT reset (a failure demotion keeps its pause).
void AiSupervisor::demoteAct (AiDemotion cause)
{
    if (requested_ != AiMode::Act)
        return;
    requested_ = AiMode::Suggest;
    actLocked_ = aiDemotionIsSticky (cause);   // D20: only a judgement breaker is for the whole session
    lastDemotion_ = cause;
    pendingRecurring_ = pendingManual_ = false;
    cancelWorld();   // cancels a call in flight (its result is dropped) and makes every shown proposal stale
    log (aiModeDemotionEventToVar (cause, effectiveNetworkMode()));
    if (onModeDemoted)
        onModeDemoted (cause);
    changed();
}

// F1 (phase review): the count is the operator's judgement of what the AI did by itself, so it must not depend on the
// mode the operator happens to be in when taking it back. "BYPASS (or GOI Y) -> UNDO ALL AI -> AUTO -> TU LAI" used
// to walk around the old Act-only check. In Act: the usual demotion. Otherwise there is nothing to demote, so the
// sticky lock is set here, with the same reason, and Act cannot be selected again this session.
void AiSupervisor::checkUndoBreaker()
{
    if (ledger_.autonomousUndosSince (kAiUndoBreakerWindowMs) < kAiUndoBreakerCount)
        return;
    if (requested_ == AiMode::Act)
    {
        demoteAct (AiDemotion::HumanUndos);
        return;
    }
    if (actLocked_)
        return;
    actLocked_ = true;
    lastDemotion_ = AiDemotion::HumanUndos;
    auto v = aiModeEventToVar (requested_, effectiveLlmMode(), effectiveNetworkMode());
    if (auto* o = v.getDynamicObject())
        o->setProperty ("cause", juce::String (aiDemotionName (AiDemotion::HumanUndos)));
    log (v);
    changed();
}

AiAutonomyView AiSupervisor::autonomyViewFor (const AiStateSnapshot& state) const
{
    AiAutonomyView v;
    v.appliedInWindow = ledger_.autonomousAppliedInWindow();
    for (const auto& s : state.slots)
        for (const auto& n : s.notches)
        {
            const auto g = globalNid (s.slot, n.nid);
            if (g == 0)
                continue;
            const auto deepen = ledger_.deepenLockedMs (s.slot, n.lane, n.hz);
            const auto off = ledger_.offLimitsMs (s.slot, n.lane, n.hz);
            if (deepen > 0) v.deepenLockedS[g] = (int) ((deepen + 999) / 1000);
            if (off > 0)    v.offLimitsS[g]    = (int) ((off + 999) / 1000);
            if (const int used = ledger_.holdsInWindow (s.slot, n.lane, n.hz); used > 0)
                v.holdsUsed[g] = used;
        }
    return v;
}

void AiSupervisor::cancelWorld()
{
    bumpGeneration();
    // Lane L3b: a world-changing event. A proposal accepted before it can no longer be
    // applied, and a supervisor release still climbing is cancelled (flag only): with
    // detection off (BYPASS) nothing would freeze it, and nobody is watching.
    ++epoch_;
    ledger_.onInvalidate();
    if (inFlight_)
    {
        const auto call = *inFlight_;
        inFlight_.reset();
        lastCancelled_ = call;
        env_.launcher->cancel();
        log (aiCallEventToVar (aiTriggerName (call.trigger), call.generation,
                               (double) (now() - call.startMs), "cancelled", nullptr));
        changed();
    }
}

void AiSupervisor::shutdown()
{
    if (shutDown_)
        return;
    cancelWorld();
    env_.launcher->cancel();
    shutDown_ = true;
}

void AiSupervisor::notePlacement (int slot, int lane, double hz, std::int64_t nowMs)
{
    if (shutDown_ || ! std::isfinite (hz) || hz <= 0.0)
        return;
    const int bin = (int) std::lround (hz / binHzHint_);
    auto& q = placements_[{ slot, lane, bin }];
    q.push_back (nowMs);
    while (! q.empty() && nowMs - q.front() > kRecurringWindowMs)
        q.pop_front();
    if ((int) q.size() >= kRecurringCount && effectiveLlmMode() >= AiMode::Suggest)
        pendingRecurring_ = true;
}

void AiSupervisor::abortAndDropPending()
{
    pendingRecurring_ = pendingManual_ = false;
    // Lane L3c: the AI was driving on a key / consent that is gone: Act ends for this session.
    noteWorldEvent (AiDemotion::CredentialsLost);   // cancels the child, logs `cancelled`, makes a late result stale
    // Consent withdrawn / key deleted: nothing may stay on screen.
    while (! proposals_.empty())
        removeProposal (proposals_.size() - 1, AiDecision::Expired, "consent_withdrawn");
    changed();
}

void AiSupervisor::requestManualCall()
{
    if (effectiveLlmMode() >= AiMode::Suggest)
        pendingManual_ = true;
}

std::uint64_t AiSupervisor::signatureOf (const AiStateSnapshot& state) const
{
    std::uint64_t h = 1469598103934665603ull;
    const auto mix = [&h] (std::uint64_t v) { h ^= v; h *= 1099511628211ull; };
    for (const auto& s : state.slots)
        for (const auto& n : s.notches)
        {
            mix ((std::uint64_t) globalNid (s.slot, n.nid));
            mix ((std::uint64_t) std::llround ((double) n.hz * 10.0));
            mix ((std::uint64_t) (std::int64_t) std::llround ((double) n.depthDb * 10.0));
        }
    return h;
}

void AiSupervisor::removeProposal (std::size_t index, AiDecision decision, const char* reason)
{
    const auto p = proposals_[index];
    proposals_.erase (proposals_.begin() + (std::ptrdiff_t) index);
    log (aiDecisionEventToVar (p.generation, p.proposal.nid, p.proposal.tool, decision, std::nullopt, reason));
}

void AiSupervisor::dismiss (std::uint32_t id)
{
    for (std::size_t i = 0; i < proposals_.size(); ++i)
        if (proposals_[i].id == id)
        {
            removeProposal (i, AiDecision::Dismissed);
            changed();
            return;
        }
}

void AiSupervisor::dismissAll()
{
    if (proposals_.empty())
        return;
    while (! proposals_.empty())
        removeProposal (proposals_.size() - 1, AiDecision::Dismissed);
    changed();
}

void AiSupervisor::setAiProposalsForTest (std::vector<ShownProposal> proposals)
{
    proposals_ = std::move (proposals);
    changed();
}

void AiSupervisor::expireProposals (const AiStateSnapshot& state, std::int64_t nowMs)
{
    if (proposals_.empty())
        return;
    const double binHz = state.binHz > 0.0 ? state.binHz : binHzHint_;
    const auto liveNotches = buildLiveNotches (state, binHzHint_, nullptr);
    bool any = false;
    for (std::size_t i = proposals_.size(); i-- > 0;)
    {
        const auto& p = proposals_[i];
        const AiStateNotch* live = nullptr;
        for (const auto& s : state.slots)
            if (s.slot == p.slot)
                for (const auto& n : s.notches)
                    if (globalNid (s.slot, n.nid) == p.proposal.nid) { live = &n; break; }

        const bool gone  = live == nullptr;
        const bool moved = live != nullptr && std::abs ((double) live->hz - (double) p.hz) > binHz;
        const bool old   = nowMs - p.receivedMs > kProposalLifetimeMs;
        if (gone || moved || old)
        {
            removeProposal (i, AiDecision::Expired);
            any = true;
            continue;
        }
        // Re-check against the notch and slot as they are NOW: a deepen whose
        // rung is no longer the next one, a release beside a slot that began to
        // ring, a notch that is no longer detector-owned.
        if (const auto refusal = validateProposal (p.proposal, liveNotches))
        {
            removeProposal (i, AiDecision::Expired, aiRefusalName (*refusal));
            any = true;
        }
    }
    if (any)
        changed();
}

void AiSupervisor::trackCeiling (const AiStateSnapshot& state, std::int64_t nowMs)
{
    std::set<std::uint32_t> atCeiling;
    for (const auto& s : state.slots)
        for (const auto& n : s.notches)
            if (n.origin == NotchController::Origin::Detector && n.depthDb <= n.ceilingDb + 0.05f)
            {
                const auto g = globalNid (s.slot, n.nid);
                if (g != 0)
                    atCeiling.insert (g);
            }

    for (auto it = atCeilingSince_.begin(); it != atCeilingSince_.end();)
        it = atCeiling.count (it->first) != 0 ? std::next (it) : atCeilingSince_.erase (it);
    for (const auto g : atCeiling)
        atCeilingSince_.emplace (g, nowMs);

    // A notch that is gone can never trigger again.
    for (auto it = ceilingTriggered_.begin(); it != ceilingTriggered_.end();)
        it = atCeilingSince_.count (*it) != 0 ? std::next (it) : ceilingTriggered_.erase (it);
}

std::optional<AiTrigger> AiSupervisor::pickTrigger (const AiStateSnapshot& state, std::int64_t nowMs)
{
    // Paused after repeated failures: only an operator's manual call may go.
    if (consecutiveFailures_ >= kPauseAfterFailures)
    {
        pendingRecurring_ = false;
        return pendingManual_ ? std::optional<AiTrigger> (AiTrigger::Manual) : std::nullopt;
    }
    if (pendingRecurring_)
        return AiTrigger::RecurringBin;
    for (const auto& [g, since] : atCeilingSince_)
        if (nowMs - since >= kAtCeilingMs && ceilingTriggered_.count (g) == 0)
            return AiTrigger::AtCeiling;
    if (nowMs - lastCallMs_ >= kHeartbeatMs && signatureOf (state) != lastSignature_)
        return AiTrigger::Heartbeat;
    if (pendingManual_)
        return AiTrigger::Manual;
    return std::nullopt;
}

void AiSupervisor::tick()
{
    if (shutDown_)
        return;
    const auto nowMs = now();
    if (lastTickMs_ >= 0 && nowMs - lastTickMs_ < kTickIntervalMs)
        return;
    lastTickMs_ = nowMs;
    ledger_.refresh();   // lane L3b: demote entries whose notch moved on (a handful of probes)

    // Below Suggest there is nothing to decide and (once the book is empty)
    // nothing to expire: do not pay for a snapshot of 16 slots.
    if (effectiveLlmMode() < AiMode::Suggest && proposals_.empty())
    {
        pendingRecurring_ = pendingManual_ = false;
        return;
    }

    const auto state = env_.readState();
    lastState_ = state;
    haveLastState_ = true;
    ++stateSeq_;
    configured_ = state.configured;
    if (state.binHz > 0.0)
    {
        binHzHint_ = state.binHz;
        ledger_.setBinHz (state.binHz);
    }

    // Lane L3c backstop: state, not events. soundcheckConfirmPending_ sets `measuring` without any
    // world-event call, and a missed call site must not leave Act running beside a frozen engine.
    if (effectiveLlmMode() == AiMode::Act && (state.engineMode != AiEngineMode::Auto || state.measuring))
    {
        demoteAct (AiDemotion::EngineOrMeasuring);
        return;
    }

    if (! baselineSet_)
    {
        baselineSet_ = true;
        lastCallMs_ = nowMs;
        lastSignature_ = signatureOf (state);
    }

    // BYPASS / SOUNDCHECK / measuring: nobody is supervising and the detectors
    // may not be scoring (ring risk reads Na), so re-validating now would wipe
    // every shown release on an A/B tap. Freeze the book -- no re-validation and
    // no lifetime expiry -- and give the frozen time back on return to AUTO.
    // Proposals leave the book only through: dismiss, re-validation (expireProposals),
    // the mode being lowered below Suggest, being superseded by a newer result for
    // the same tool and notch, or consent withdrawn. A generation bump alone does not.
    const bool frozen = state.engineMode != AiEngineMode::Auto || state.measuring;
    if (frozen)
    {
        if (freezeStartMs_ < 0)
            freezeStartMs_ = nowMs;
    }
    else
    {
        if (freezeStartMs_ >= 0)
        {
            const auto frozenFor = nowMs - freezeStartMs_;
            for (auto& p : proposals_)
                p.receivedMs = std::min (p.receivedMs + frozenFor, nowMs);   // a result that arrived mid-freeze must not be dated in the future
            freezeStartMs_ = -1;
        }
        expireProposals (state, nowMs);
    }

    if (effectiveLlmMode() < AiMode::Suggest)
    {
        pendingRecurring_ = pendingManual_ = false;
        return;
    }

    trackCeiling (state, nowMs);

    // The blocking conditions. None of them drops a pending trigger: it fires
    // once the way is clear (an ask in progress only defers it).
    if (state.engineMode != AiEngineMode::Auto || state.measuring || ! state.configured)
        return;
    if (inFlight_ || env_.launcher->isBusy())
        return;
    if (env_.isAskRunning && env_.isAskRunning())
        return;
    if (callsThisSession_ >= sessionBudget_)
        return;
    if (! spendLimitsAllow (nowMs))
        return;

    if (const auto trigger = pickTrigger (state, nowMs))
        startCall (state, *trigger, nowMs);
}

// The hourly cap and the minimum gap, both measured on the WALL clock against
// the persisted call starts so a restart does not reset them. An entry dated in
// the future counts as "now": setting the clock back must not free budget.
bool AiSupervisor::spendLimitsAllow (std::int64_t nowMs) const
{
    // The first call waits kMinGapMs from app start; later ones from the latest start.
    const auto anchorMs = std::max (appStartMs_, lastStartMs_);
    if (nowMs - anchorMs < kMinGapMs)
        return false;

    const auto wall = wallNow();
    int inLastHour = 0;
    std::int64_t latest = 0;
    for (const auto raw : callStartsWall_)
    {
        if (raw > wall + kFutureToleranceMs)
            continue;   // cannot be real (see reloadPersistedState): never a permanent brick
        const auto at = std::min (raw, wall);   // slightly future-dated = now
        latest = std::max (latest, at);
        if (wall - at < 3600 * 1000)
            ++inLastHour;
    }
    if (inLastHour >= kMaxCallsPerHour)
        return false;
    return latest == 0 || wall - latest >= kMinGapMs;
}

void AiSupervisor::startCall (const AiStateSnapshot& state, AiTrigger trigger, std::int64_t nowMs)
{
    bumpGeneration();
    const auto gen = generation_;

    CopilotRequest request = state.request;
    const auto logFile = request.sessionLog;
    if (logFile == juce::File())
    {
        lastFailed_ = true;
        changed();
        return;
    }
    const auto statePath = logFile.getParentDirectory().getChildFile (kStateFileName);

    // Temp file, then replace: the sidecar never reads a half-written file.
    {
        juce::TemporaryFile tmp (statePath);
        const auto autonomy = autonomyViewFor (state);
        const auto text = buildStateJson (state, gen, effectiveLlmMode(), trigger, &autonomy);
        if (! tmp.getFile().replaceWithText (text, false, false, "\n")
            || ! tmp.overwriteTargetFileWithTemporary())
        {
            failBeforeStart (trigger, gen, nowMs);
            return;
        }
    }

    request.supervise = true;
    request.statePath = statePath;
    request.timeoutMs = kWatchdogMs;

    if (! env_.launcher->start (std::move (request), [this, gen] (CopilotRunResult r) { onResult (gen, r); }))
        return;   // a cancelled run is still unwinding: not a call, costs no budget; try again next tick

    inFlight_ = InFlight { gen, trigger, nowMs };
    lastCallMs_ = nowMs;
    lastStartMs_ = nowMs;
    lastSignature_ = signatureOf (state);
    callStartsWall_.push_back (wallNow());
    if ((int) callStartsWall_.size() > kMaxPersistedCallStarts)
        callStartsWall_.erase (callStartsWall_.begin(), callStartsWall_.end() - kMaxPersistedCallStarts);
    if (env_.saveCallStarts)
        env_.saveCallStarts (callStartsWall_);
    ++callsThisSession_;
    pendingRecurring_ = false;
    pendingManual_ = false;
    if (trigger == AiTrigger::AtCeiling)
        for (const auto& [g, since] : atCeilingSince_)
            if (nowMs - since >= kAtCeilingMs)
                ceilingTriggered_.insert (g);
    changed();
}

void AiSupervisor::failCall (const InFlight& call, const char* status, const AiUsage* usage)
{
    lastFailed_ = true;
    // Only AUTOMATIC calls count toward the pause: an operator's manual retry is
    // the way out of it, so it must not be able to deepen it. (cancelled never
    // reaches here.)
    if (call.trigger != AiTrigger::Manual)
        ++consecutiveFailures_;
    log (aiCallEventToVar (aiTriggerName (call.trigger), call.generation,
                           (double) (now() - call.startMs), status, usage));
    // Lane L3c: the L3a pause (3 failed / invalid turns in a row) also takes Act away for the session.
    if (effectiveLlmMode() == AiMode::Act && consecutiveFailures_ >= kPauseAfterFailures)
        demoteAct (AiDemotion::ConsecutiveFailures);
    changed();
}

// The state file could not be written: ONE failed call. The trigger that led to
// it is dropped (a retry every tick would hammer a broken disk 2x a second) and
// it counts toward the failure pause; nothing was started, so no budget is spent.
void AiSupervisor::failBeforeStart (AiTrigger trigger, std::uint32_t gen, std::int64_t nowMs)
{
    pendingRecurring_ = false;
    pendingManual_ = false;
    if (trigger == AiTrigger::AtCeiling)
        for (const auto& [g, since] : atCeilingSince_)
            if (nowMs - since >= kAtCeilingMs)
                ceilingTriggered_.insert (g);   // same as a started call: do not re-pick it every tick
    lastCallMs_ = nowMs;                        // and a heartbeat must not re-fire at once either
    failCall (InFlight { gen, trigger, nowMs }, "failed", nullptr);
}

void AiSupervisor::onResult (std::uint32_t generation, const CopilotRunResult& result)
{
    if (shutDown_ || ! inFlight_ || inFlight_->generation != generation || generation != generation_)
    {
        // Late delivery for a call that was invalidated: drop it, say so.
        const auto trig = (lastCancelled_ && lastCancelled_->generation == generation) ? lastCancelled_->trigger
                                                                                      : AiTrigger::Manual;
        const auto start = (lastCancelled_ && lastCancelled_->generation == generation) ? lastCancelled_->startMs : now();
        log (aiCallEventToVar (aiTriggerName (trig), generation, (double) (now() - start), "stale", nullptr));
        return;
    }

    // Lane L3c backstop: Act with the engine frozen (BYPASS / SOUNDCHECK / lane M measuring) drops the turn and
    // takes Act away; demoteAct cancels the in-flight call itself, so its result is never read.
    if (effectiveLlmMode() == AiMode::Act)
    {
        const auto frozenState = env_.readState();
        if (frozenState.engineMode != AiEngineMode::Auto || frozenState.measuring)
        {
            demoteAct (AiDemotion::EngineOrMeasuring);
            return;
        }
    }

    const auto call = *inFlight_;
    inFlight_.reset();

    if (result.status == CopilotRunResult::Status::timedOut)
        return failCall (call, "timeout", nullptr);
    if (result.status != CopilotRunResult::Status::ok || result.exitCode != 0)
        return failCall (call, "failed", nullptr);

    const auto parsed = parseSupervisorOutput (result.stdoutText, call.generation);
    if (! parsed.ok())
        return failCall (call, "failed", nullptr);

    lastFailed_ = false;
    consecutiveFailures_ = 0;   // a success lifts the failure pause
    log (aiCallEventToVar (aiTriggerName (call.trigger), call.generation,
                           (double) (now() - call.startMs), "ok", &parsed.usage));

    // Validate against the notches as they are NOW, not as the state file had them.
    const auto state = env_.readState();
    lastState_ = state;
    haveLastState_ = true;
    ++stateSeq_;
    std::map<std::uint32_t, NotchWhere> where;
    const auto live = buildLiveNotches (state, binHzHint_, &where);

    const auto nowMs = now();
    std::vector<std::uint32_t> addedIds;   // lane L3c: this turn's accepted proposals, in order
    for (const auto& p : parsed.proposals)
    {
        if (p.tool == AiProposal::Tool::NoAction)
        {
            log (aiProposalEventToVar (call.generation, p));   // logged, never shown
            continue;
        }
        if (const auto refusal = validateProposal (p, live))
        {
            log (aiDecisionEventToVar (call.generation, p.nid, p.tool, AiDecision::Refused, refusal));
            continue;
        }

        const auto w = where.find (p.nid);
        if (w == where.end())
            continue;   // validateProposal found it live; unreachable in practice

        // A newer proposal for the same (tool, notch) replaces the old one; the
        // old one is logged as expired (superseded) so the log never loses it.
        for (std::size_t i = proposals_.size(); i-- > 0;)
            if (proposals_[i].proposal.tool == p.tool && proposals_[i].proposal.nid == p.nid)
                removeProposal (i, AiDecision::Expired, "superseded");

        ShownProposal sp;
        sp.id = nextProposalId_++;
        sp.generation = call.generation;
        sp.proposal = p;
        sp.slot = w->second.slot; sp.lane = w->second.lane; sp.index = w->second.index;
        sp.hz = w->second.hz;
        sp.receivedMs = nowMs;
        sp.epoch = epoch_;
        proposals_.push_back (sp);
        addedIds.push_back (sp.id);
        log (aiProposalEventToVar (call.generation, p));
    }
    changed();

    // Lane L3c: in Act each accepted proposal goes through the SAME single door a human click uses, now, on the
    // message thread. One that fails validateApply (Autonomous) is NOT queued: it stays on the book as an ordinary
    // suggestion and the refusal is logged (`source: autonomous`). Below Act this block does not run at all
    // (no extra readState, no log line): Suggest / Shadow / Off are bit-identical to L3b.
    for (const auto id : addedIds)
    {
        if (effectiveLlmMode() != AiMode::Act || shutDown_)
            break;
        applyImpl (id, AiApplySource::Autonomous);
    }
}

//==============================================================================
AiSupervisor::Status AiSupervisor::status() const
{
    if (effectiveLlmMode() < AiMode::Suggest)
        return { StatusKind::Disabled, 0 };
    if (inFlight_)
        return { StatusKind::Pending, (int) std::max<std::int64_t> (0, (env_.nowMs() - inFlight_->startMs) / 1000) };
    if (! configured_)
        return { StatusKind::NotConfigured, 0 };
    if (callsThisSession_ >= sessionBudget_)
        return { StatusKind::BudgetExhausted, 0 };
    if (consecutiveFailures_ >= kPauseAfterFailures)
        return { StatusKind::Paused, 0 };
    if (lastFailed_)
        return { StatusKind::LastFailed, 0 };
    return { StatusKind::Idle, 0 };
}

juce::String AiSupervisor::statusText() const
{
    const auto s = status();
    switch (s.kind)
    {
        case StatusKind::Idle:
            if (effectiveLlmMode() == AiMode::Act)   // lane L3c: say plainly that it is driving
                return viText ("AI \xc2\xb7 T\xe1\xbb\xb0 L\xc3\x81I");
            return viText ("AI \xc2\xb7 s\xe1\xba\xb5n s\xc3\xa0ng");
        case StatusKind::Disabled:
            return viText ("AI \xc2\xb7 t\xe1\xba\xaft");
        case StatusKind::NotConfigured:
            return viText ("AI \xc2\xb7 ch\xc6\xb0" "a c\xe1\xba\xa5u h\xc3\xacnh");
        case StatusKind::Pending:
            return viText ("AI \xc2\xb7 \xc4\x91" "ang x\xc3\xa9t ") + juce::String (s.seconds) + " s";
        case StatusKind::LastFailed:
            return viText ("AI \xc2\xb7 l\xe1\xba\xa7n x\xc3\xa9t g\xe1\xba\xa7n nh\xe1\xba\xa5t l\xe1\xbb\x97i");
        case StatusKind::Paused:
            return viText ("AI \xc2\xb7 t\xe1\xba\xa1m d\xe1\xbb\xabng sau 3 l\xe1\xbb\x97i li\xc3\xaan ti\xe1\xba\xbfp");
        case StatusKind::BudgetExhausted:
            return viText ("AI \xc2\xb7 h\xe1\xba\xbft l\xc6\xb0\xe1\xbb\xa3t phi\xc3\xaan n\xc3\xa0y");
    }
    return {};
}

//==============================================================================
// Lane L3b: apply and undo.

AiPolicyState AiSupervisor::policyFor (const AiStateSnapshot& state, const ShownProposal& proposal) const
{
    AiPolicyState policy;
    policy.engineMode = state.engineMode;
    policy.measuring = state.measuring;
    policy.effectiveLlmMode = effectiveLlmMode();
    policy.currentEpoch = epoch_;
    policy.nowMs = now();
    policy.lastReleaseAppliedMs = ledger_.lastReleaseAppliedMs();
    policy.releasesAppliedThisTurn = ledger_.releasesAppliedForGeneration (proposal.generation);
    ledger_.fillAutonomy (policy, proposal.proposal.nid, proposal.generation, proposal.lane, proposal.hz);   // lane L3c: read only for Autonomous
    return policy;
}

std::vector<AiSupervisor::ApplyVerdict> AiSupervisor::applyVerdicts() const
{
    if (proposals_.empty())
        return {};
    std::vector<ApplyVerdict> out;
    out.reserve (proposals_.size());
    if (! haveLastState_ || shutDown_)
    {
        for (const auto& sp : proposals_)
            out.push_back ({ sp.id, AiRefusal::UnknownNid });   // nothing captured yet: refuse, never guess
        return out;
    }
    // Read-only by construction: the state is the one the last tick captured, not a fresh readState().
    const auto live = buildLiveNotches (lastState_, binHzHint_, nullptr);
    for (const auto& sp : proposals_)
    {
        ApplyVerdict v;
        v.id = sp.id;
        v.refusal = validateApply (sp.proposal, sp.epoch, live, policyFor (lastState_, sp), AiApplySource::HumanClick);
        out.push_back (v);
    }
    return out;
}

AiApplyLedger::ApplyOutcome AiSupervisor::applyShownProposal (std::uint32_t proposalId)
{
    return applyImpl (proposalId, AiApplySource::HumanClick);
}

AiApplyLedger::ApplyOutcome AiSupervisor::applyImpl (std::uint32_t proposalId, AiApplySource source)
{
    AiApplyLedger::ApplyOutcome out;
    const ShownProposal* shown = nullptr;
    for (const auto& p : proposals_)
        if (p.id == proposalId)
        {
            shown = &p;
            break;
        }
    if (shown == nullptr || shutDown_)
    {
        out.refusal = AiRefusal::UnknownNid;   // the proposal is not on the book (any more)
        return out;
    }
    const ShownProposal sp = *shown;   // the book may change under us (changed() callbacks)

    // The state NOW, not the last tick's: the operator's click lands up to 500 ms after it.
    const auto state = env_.readState();
    const auto live = buildLiveNotches (state, binHzHint_, nullptr);

    const auto policy = policyFor (state, sp);

    out = ledger_.apply (sp.proposal, sp.id, sp.generation, sp.epoch, live, policy, source);
    if (out.applied)
    {
        // Its fate is the ai_decision "applied" line the ledger wrote: no dismissed/expired twin.
        for (std::size_t i = 0; i < proposals_.size(); ++i)
            if (proposals_[i].id == sp.id)
            {
                proposals_.erase (proposals_.begin() + (std::ptrdiff_t) i);
                break;
            }
    }
    changed();
    return out;
}

AiApplyLedger::Block AiSupervisor::undoBlock() const
{
    // The state NOW (an undo is a click): while lane M measures or the engine is in SOUNDCHECK the
    // notches are part of a measurement run and must not move under it. BYPASS does not block (D18).
    const auto state = env_.readState();
    if (state.measuring)
        return AiApplyLedger::Block::Measuring;
    if (state.engineMode == AiEngineMode::Soundcheck)
        return AiApplyLedger::Block::EngineSoundcheck;
    return AiApplyLedger::Block::None;
}

AiApplyLedger::UndoOutcome AiSupervisor::undoAiEntry (std::uint32_t entryId)
{
    const auto block = undoBlock();
    const auto out = block != AiApplyLedger::Block::None ? ledger_.refuseUndo (entryId, block) : ledger_.undo (entryId);
    checkUndoBreaker();   // lane L3c: a third human undo of an autonomous entry in 10 minutes ends Act
    changed();
    return out;
}

int AiSupervisor::undoAllAi()
{
    const auto block = undoBlock();
    if (block != AiApplyLedger::Block::None)
    {
        for (const auto& e : ledger_.entries())
            if (e.state == AiEntryState::Applied)
                ledger_.refuseUndo (e.id, block);
        changed();
        return 0;
    }
    const int n = ledger_.undoAll();
    checkUndoBreaker();
    changed();
    return n;
}
