#include "app/AiAction.h"

#include <cmath>
#include <initializer_list>
#include <limits>

namespace
{
using Tool   = AiProposal::Tool;
using Reason = AiProposal::Reason;

constexpr double kMinHz = 20.0, kMaxHz = 24000.0;
constexpr double kMinTargetDb = -60.0, kMaxTargetDb = 0.0;
constexpr int    kMinHoldSeconds = 30, kMaxHoldSeconds = 600;
constexpr double kDepthEpsilonDb = 1.0e-3;   // targets arrive as JSON doubles, depths as floats

bool isInteger (const juce::var& v)
{
    return v.isInt() || v.isInt64();   // a double (even 5.0) and a bool are NOT integers here
}

bool readNumber (const juce::var& v, double& out)
{
    if (! (v.isInt() || v.isInt64() || v.isDouble()))
        return false;   // strings, bools, arrays and objects all fail here
    const double d = (double) v;
    if (! std::isfinite (d))
        return false;
    out = d;
    return true;
}

bool readNid (const juce::var& v, std::uint32_t& out)
{
    if (! isInteger (v))
        return false;
    const auto n = (juce::int64) v;
    if (n < 1 || n > (juce::int64) std::numeric_limits<std::uint32_t>::max())
        return false;
    out = (std::uint32_t) n;
    return true;
}

bool readHz (const juce::var& v, float& out)
{
    double d = 0.0;
    if (! readNumber (v, d) || d < kMinHz || d > kMaxHz)
        return false;
    out = (float) d;
    return true;
}

struct ReasonEntry { const char* name; Reason reason; };

bool readReason (const juce::var& v, Tool tool, Reason& out)
{
    if (! v.isString())
        return false;
    const auto text = v.toString();
    static const ReasonEntry deepen[]  = { { "recurring_at_frequency", Reason::RecurringAtFrequency },
                                           { "still_ringing_at_depth", Reason::StillRingingAtDepth } };
    static const ReasonEntry hold[]    = { { "recurring_at_frequency", Reason::RecurringAtFrequency },
                                           { "show_in_progress", Reason::ShowInProgress } };
    static const ReasonEntry release[] = { { "judged_false", Reason::JudgedFalse },
                                           { "stale_no_recurrence", Reason::StaleNoRecurrence } };
    static const ReasonEntry none[]    = { { "nothing_to_do", Reason::NothingToDo },
                                           { "insufficient_data", Reason::InsufficientData },
                                           { "outside_scope", Reason::OutsideScope } };
    const ReasonEntry* table = none;
    int n = 3;
    switch (tool)
    {
        case Tool::Deepen:   table = deepen;  n = 2; break;
        case Tool::Hold:     table = hold;    n = 2; break;
        case Tool::Release:  table = release; n = 2; break;
        case Tool::NoAction: break;
    }
    for (int i = 0; i < n; ++i)
        if (text == table[i].name)
        {
            out = table[i].reason;
            return true;
        }
    return false;
}

// The exact key set an action of this tool may carry: nothing missing, nothing
// extra. (No free-text key exists for any tool.)
bool hasExactlyKeys (const juce::DynamicObject& obj, std::initializer_list<const char*> keys)
{
    const auto& props = obj.getProperties();
    if (props.size() != (int) keys.size())
        return false;
    for (const auto* k : keys)
        if (! props.contains (juce::Identifier (k)))
            return false;
    return true;
}

// Whole action or nothing.
bool parseAction (const juce::var& v, AiProposal& out)
{
    const auto* obj = v.getDynamicObject();
    if (obj == nullptr)
        return false;
    const auto toolVar = obj->getProperty ("tool");
    if (! toolVar.isString())
        return false;
    const auto toolName = toolVar.toString();

    AiProposal p;
    if (toolName == "propose_deepen")
    {
        p.tool = Tool::Deepen;
        if (! hasExactlyKeys (*obj, { "tool", "nid", "expect_hz", "target_db", "reason" }))
            return false;
        double target = 0.0;
        if (! readNid (obj->getProperty ("nid"), p.nid)
            || ! readHz (obj->getProperty ("expect_hz"), p.expectHz)
            || ! readNumber (obj->getProperty ("target_db"), target)
            || target < kMinTargetDb || target > kMaxTargetDb)
            return false;
        p.targetDb = (float) target;
    }
    else if (toolName == "propose_hold")
    {
        p.tool = Tool::Hold;
        if (! hasExactlyKeys (*obj, { "tool", "nid", "expect_hz", "hold_s", "reason" }))
            return false;
        const auto hold = obj->getProperty ("hold_s");
        if (! readNid (obj->getProperty ("nid"), p.nid)
            || ! readHz (obj->getProperty ("expect_hz"), p.expectHz)
            || ! isInteger (hold)
            || (juce::int64) hold < kMinHoldSeconds || (juce::int64) hold > kMaxHoldSeconds)
            return false;
        p.holdSeconds = (int) (juce::int64) hold;
    }
    else if (toolName == "propose_release")
    {
        p.tool = Tool::Release;
        if (! hasExactlyKeys (*obj, { "tool", "nid", "expect_hz", "reason" }))
            return false;
        if (! readNid (obj->getProperty ("nid"), p.nid)
            || ! readHz (obj->getProperty ("expect_hz"), p.expectHz))
            return false;
    }
    else if (toolName == "no_action")
    {
        p.tool = Tool::NoAction;
        if (! hasExactlyKeys (*obj, { "tool", "reason" }))
            return false;
    }
    else
        return false;   // unknown tool

    if (! readReason (obj->getProperty ("reason"), p.tool, p.reason))
        return false;

    out = p;
    return true;
}

std::optional<std::int64_t> readCount (const juce::var& v)
{
    if (! isInteger (v))
        return std::nullopt;
    const auto n = (juce::int64) v;
    if (n < 0)
        return std::nullopt;
    return (std::int64_t) n;
}
} // namespace

const char* aiToolName (AiProposal::Tool tool) noexcept
{
    switch (tool)
    {
        case Tool::Deepen:   return "propose_deepen";
        case Tool::Hold:     return "propose_hold";
        case Tool::Release:  return "propose_release";
        case Tool::NoAction: return "no_action";
    }
    return "no_action";
}

const char* aiReasonName (AiProposal::Reason reason) noexcept
{
    switch (reason)
    {
        case Reason::RecurringAtFrequency: return "recurring_at_frequency";
        case Reason::StillRingingAtDepth:  return "still_ringing_at_depth";
        case Reason::ShowInProgress:       return "show_in_progress";
        case Reason::JudgedFalse:          return "judged_false";
        case Reason::StaleNoRecurrence:    return "stale_no_recurrence";
        case Reason::NothingToDo:          return "nothing_to_do";
        case Reason::InsufficientData:     return "insufficient_data";
        case Reason::OutsideScope:         return "outside_scope";
    }
    return "nothing_to_do";
}

const char* aiRefusalName (AiRefusal refusal) noexcept
{
    switch (refusal)
    {
        case AiRefusal::UnknownNid:        return "unknown_nid";
        case AiRefusal::FrequencyMismatch: return "frequency_mismatch";
        case AiRefusal::NotDetectorOrigin: return "not_detector_origin";
        case AiRefusal::NotDeeper:         return "not_deeper";
        case AiRefusal::BeyondCeiling:     return "beyond_ceiling";
        case AiRefusal::MoreThanOneRung:   return "more_than_one_rung";
        case AiRefusal::RingRiskNotLow:    return "ring_risk_not_low";
        case AiRefusal::InvalidField:      return "invalid_field";
        case AiRefusal::StaleGeneration:   return "stale_generation";
        case AiRefusal::EngineNotAuto:     return "engine_not_auto";
        case AiRefusal::Measuring:         return "measuring";
        case AiRefusal::ModeNotEnabled:    return "mode_not_enabled";
        case AiRefusal::ModeBelowAct:      return "mode_below_act";
        case AiRefusal::NoActionTool:      return "no_action_tool";
        case AiRefusal::ReleaseRunning:    return "release_running";
        case AiRefusal::HoldActive:        return "hold_active";
        case AiRefusal::ReleaseTooSoon:    return "release_too_soon";
        case AiRefusal::TooManyReleasesInTurn: return "too_many_releases_in_turn";
        case AiRefusal::NotchReleasing:    return "notch_releasing";
        case AiRefusal::HoldAlreadyActive: return "hold_already_active";
        case AiRefusal::TooManyDeepensInTurn: return "too_many_deepens_in_turn";
        case AiRefusal::TooManyHoldsInTurn:   return "too_many_holds_in_turn";
        case AiRefusal::NotchActedThisTurn:   return "notch_acted_this_turn";
        case AiRefusal::RollingLimitReached:  return "rolling_limit_reached";
        case AiRefusal::NotchDeepenTooSoon:   return "notch_deepen_too_soon";
        case AiRefusal::NotchHoldBudgetSpent: return "notch_hold_budget_spent";
        case AiRefusal::NotchOffLimits:       return "notch_off_limits";
    }
    return "unknown_nid";
}

const char* aiDemotionName (AiDemotion cause) noexcept
{
    switch (cause)
    {
        case AiDemotion::ConsecutiveFailures: return "consecutive_failures";
        case AiDemotion::HumanUndos:          return "human_undos";
        case AiDemotion::EngineOrMeasuring:   return "engine_or_measuring";
        case AiDemotion::CredentialsLost:     return "credentials_lost";
        case AiDemotion::WorldChanged:        return "world_changed";
    }
    return "world_changed";
}

const char* aiDecisionName (AiDecision decision) noexcept
{
    switch (decision)
    {
        case AiDecision::Dismissed: return "dismissed";
        case AiDecision::Expired:   return "expired";
        case AiDecision::Refused:   return "refused";
        case AiDecision::Stale:     return "stale";
        case AiDecision::Applied:   return "applied";
        case AiDecision::Undone:    return "undone";
        case AiDecision::Superseded: return "superseded";
        case AiDecision::Invalidated: return "invalidated";
        case AiDecision::UndoRefused: return "undo_refused";
    }
    return "dismissed";
}

AiParseResult parseSupervisorOutput (const juce::String& stdoutText, std::uint32_t expectedGeneration)
{
    AiParseResult r;
    const auto text = stdoutText.trim();
    juce::var root;
    if (! text.startsWithChar ('{') || ! text.endsWithChar ('}')
        || ! juce::JSON::parse (text, root).wasOk())
    {
        r.error = AiParseError::NotJson;
        return r;
    }
    const auto* obj = root.getDynamicObject();
    if (obj == nullptr)
    {
        r.error = AiParseError::NotObject;
        return r;
    }

    const auto supervise = obj->getProperty ("supervise");
    if (! (supervise.isBool() && (bool) supervise))
    {
        r.error = AiParseError::NotSupervise;
        return r;
    }

    const auto generation = obj->getProperty ("generation");
    if (! isInteger (generation))
    {
        r.error = AiParseError::BadGeneration;
        return r;
    }
    if ((juce::int64) generation != (juce::int64) expectedGeneration)
    {
        r.error = AiParseError::Stale;
        return r;
    }

    const auto* actions = obj->getProperty ("actions").getArray();
    if (actions == nullptr)
    {
        r.error = AiParseError::BadActions;
        return r;
    }
    if (actions->size() > kMaxAiActions)
    {
        r.error = AiParseError::TooManyActions;
        return r;
    }

    for (const auto& a : *actions)
    {
        AiProposal p;
        if (parseAction (a, p))
            r.proposals.push_back (p);
        else
            ++r.droppedActions;
    }

    if (const auto* u = obj->getProperty ("usage").getDynamicObject())
    {
        r.usage.inputTokens  = readCount (u->getProperty ("input_tokens"));
        r.usage.outputTokens = readCount (u->getProperty ("output_tokens"));
    }
    return r;
}

std::optional<double> aiNextRungDb (double depthDb, double ceilingDb)
{
    if (! std::isfinite (depthDb) || ! std::isfinite (ceilingDb))
        return std::nullopt;   // nextDeeperRungDb asserts on a NaN ceiling
    // The controller's function returns currentDb at the ceiling and something
    // SHALLOWER past it (its header says callers must compare): do that here.
    const double next = NotchController::nextDeeperRungDb (depthDb, ceilingDb);
    if (! (next < depthDb - kDepthEpsilonDb) || next < ceilingDb - kDepthEpsilonDb)
        return std::nullopt;
    return next;
}

std::optional<AiRefusal> validateProposal (const AiProposal& proposal,
                                           const std::vector<AiLiveNotch>& liveNotches)
{
    if (proposal.tool == Tool::NoAction)
        return std::nullopt;   // addresses nothing

    const AiLiveNotch* notch = nullptr;
    for (const auto& n : liveNotches)
        if (n.nid == proposal.nid)
        {
            notch = &n;
            break;
        }
    if (notch == nullptr || proposal.nid == 0)
        return AiRefusal::UnknownNid;

    // Written so that a NaN on either side refuses.
    if (! (notch->binHz > 0.0f && std::fabs (notch->hz - proposal.expectHz) <= notch->binHz))
        return AiRefusal::FrequencyMismatch;

    if (notch->origin != NotchController::Origin::Detector)
        return AiRefusal::NotDetectorOrigin;

    if (proposal.tool == Tool::Deepen)
    {
        if (! (proposal.targetDb < notch->depthDb - kDepthEpsilonDb))
            return AiRefusal::NotDeeper;
        if (! std::isfinite (notch->ceilingDb) || proposal.targetDb < notch->ceilingDb - kDepthEpsilonDb)
            return AiRefusal::BeyondCeiling;
        // The only legal target is the controller's own next rung (which is the
        // ceiling when the ceiling comes first). Read from the controller, not
        // copied: a change to the ladder must change this too.
        const auto next = aiNextRungDb (notch->depthDb, notch->ceilingDb);
        if (! next || std::fabs (proposal.targetDb - *next) > kDepthEpsilonDb)
            return AiRefusal::MoreThanOneRung;
    }

    if (proposal.tool == Tool::Release)
    {
        // Enum compared to enum: AiRingRisk::Low is the only level that allows a
        // release. Na (no score yet) is refused too -- unknown is not low.
        if (notch->ringRisk != AiRingRisk::Low)
            return AiRefusal::RingRiskNotLow;
    }

    // L3b: release rate limits and "one AI release in flight per slot" are
    // refused here, once something can actually be applied.
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// Lane L3b: the apply validator.

namespace
{
// Same closed reason sets as the parser (readReason), as a predicate.
bool reasonFitsTool (AiProposal::Tool tool, AiProposal::Reason r)
{
    switch (tool)
    {
        case Tool::Deepen:  return r == Reason::RecurringAtFrequency || r == Reason::StillRingingAtDepth;
        case Tool::Hold:    return r == Reason::RecurringAtFrequency || r == Reason::ShowInProgress;
        case Tool::Release: return r == Reason::JudgedFalse || r == Reason::StaleNoRecurrence;
        case Tool::NoAction: return r == Reason::NothingToDo || r == Reason::InsufficientData
                                    || r == Reason::OutsideScope;
    }
    return false;
}

// The parser already enforces all of this on what the model sends; this is for a
// proposal built any other way (a seam, a future caller, a fuzz). Every
// comparison is written so that NaN fails it.
bool proposalFieldsValid (const AiProposal& p)
{
    if ((int) p.tool < 0 || (int) p.tool > (int) Tool::NoAction)
        return false;
    if (p.tool == Tool::NoAction)
        return true;
    if (p.nid == 0)
        return false;
    if (! (std::isfinite (p.expectHz) && (double) p.expectHz >= kMinHz && (double) p.expectHz <= kMaxHz))
        return false;
    if (! reasonFitsTool (p.tool, p.reason))
        return false;
    if (p.tool == Tool::Deepen)
        return std::isfinite (p.targetDb) && (double) p.targetDb >= kMinTargetDb
               && (double) p.targetDb <= kMaxTargetDb;
    if (p.tool == Tool::Hold)
        return p.holdSeconds >= kMinHoldSeconds && p.holdSeconds <= kMaxHoldSeconds;
    return true;
}
} // namespace

std::optional<AiRefusal> validateApply (const AiProposal& proposal, std::uint32_t proposalEpoch,
                                        const std::vector<AiLiveNotch>& liveNotches,
                                        const AiPolicyState& policy, AiApplySource source)
{
    if (proposal.tool == Tool::NoAction)
        return AiRefusal::NoActionTool;
    if (! proposalFieldsValid (proposal))
        return AiRefusal::InvalidField;

    if (proposalEpoch != policy.currentEpoch)
        return AiRefusal::StaleGeneration;
    if (policy.engineMode != AiEngineMode::Auto)
        return AiRefusal::EngineNotAuto;
    if (policy.measuring)
        return AiRefusal::Measuring;

    // The mode gate. Below Act the LLM may not apply anything BY ITSELF
    // (Autonomous); a human may still apply what was SHOWN to them, which needs
    // Suggest (below it nothing is shown at all).
    if (source == AiApplySource::Autonomous)
    {
        if (policy.effectiveLlmMode < AiMode::Act)
            return AiRefusal::ModeBelowAct;
    }
    else if (policy.effectiveLlmMode < AiMode::Suggest)
        return AiRefusal::ModeNotEnabled;

    if (const auto shown = validateProposal (proposal, liveNotches))
        return shown;

    const AiLiveNotch* notch = nullptr;
    for (const auto& n : liveNotches)
        if (n.nid == proposal.nid)
        {
            notch = &n;
            break;
        }
    if (notch == nullptr)
        return AiRefusal::UnknownNid;   // unreachable: validateProposal found it

    if (proposal.tool == Tool::Release)
    {
        // Both sides are 0..1 PRODUCTS on CandidateScorer's scale (the slot's best
        // candidate score vs kConfirmScore x kRiskFreezeFraction = 0.385), not peakiness.
        if (notch->ringRiskValid
            && notch->ringRiskScore >= NotchController::kRiskFreezeFraction * CandidateScorer::kConfirmScore)
            return AiRefusal::RingRiskNotLow;
        for (const auto& n : liveNotches)
            if (n.slot == notch->slot && n.supervisorRelease)
                return AiRefusal::ReleaseRunning;
        if (notch->held)
            return AiRefusal::HoldActive;
        if (policy.lastReleaseAppliedMs && policy.nowMs - *policy.lastReleaseAppliedMs < kAiMinReleaseGapMs)
            return AiRefusal::ReleaseTooSoon;
        if (policy.releasesAppliedThisTurn >= kAiMaxReleasesPerTurn)
            return AiRefusal::TooManyReleasesInTurn;
    }
    else if (proposal.tool == Tool::Deepen)
    {
        // The ladder would take the rung back ~10 s later and end in a supervisor_release clear.
        if (notch->supervisorRelease)
            return AiRefusal::NotchReleasing;
    }
    else if (proposal.tool == Tool::Hold)
    {
        if (notch->supervisorRelease)
            return AiRefusal::NotchReleasing;
        if (notch->held)
            return AiRefusal::HoldAlreadyActive;   // a second hold would replace the first
    }

    // Lane L3c: the limits of an AUTONOMOUS apply. Every comparison fails closed; the checks come after
    // all the rules a human click is also held to. A human click skips this block entirely.
    if (source == AiApplySource::Autonomous)
    {
        if (policy.offLimitsUntilMs && policy.nowMs < *policy.offLimitsUntilMs)
            return AiRefusal::NotchOffLimits;
        if (policy.autoActionsOnNotchThisTurn >= kAiMaxActionsPerNotchPerTurn)
            return AiRefusal::NotchActedThisTurn;
        if (proposal.tool == Tool::Deepen)
        {
            if (policy.autoDeepensThisTurn >= kAiMaxDeepensPerTurn)
                return AiRefusal::TooManyDeepensInTurn;
            if (policy.lastAutoDeepenOnNotchMs && policy.nowMs - *policy.lastAutoDeepenOnNotchMs < kAiDeepenGapPerNotchMs)
                return AiRefusal::NotchDeepenTooSoon;
        }
        else if (proposal.tool == Tool::Hold)
        {
            if (policy.autoHoldsThisTurn >= kAiMaxHoldsPerTurn)
                return AiRefusal::TooManyHoldsInTurn;
            if (policy.autoHoldsOnNotchInWindow >= kAiMaxHoldsPerNotchPerWindow)
                return AiRefusal::NotchHoldBudgetSpent;
        }
        if (policy.autoAppliedInWindow >= kAiMaxAutonomousPerWindow)
            return AiRefusal::RollingLimitReached;
    }

    return std::nullopt;
}
