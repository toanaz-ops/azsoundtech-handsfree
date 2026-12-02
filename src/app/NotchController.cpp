#include "app/NotchController.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

NotchController::NotchController (LockFreeRingBuffer<float>& tapLane0,
                                  LockFreeRingBuffer<float>* tapLane1,
                                  LockFreeRingBuffer<NotchCommand>& commands,
                                  ClockSource& clock, int slotId)
    : juce::Thread ("AZNotchDetector")
    , commands_ (commands), clock_ (clock), slotId_ (slotId)
    , lastPollMs_ (clock.nowMs())
{
    taps_[0] = &tapLane0;
    taps_[1] = tapLane1;
    eventOutbox_.reserve ((std::size_t) kMaxPendingEvents);
    eventScratch_.reserve ((std::size_t) kMaxPendingEvents);
    candidateOutbox_.reserve ((std::size_t) kMaxPendingCandidates);
    candidateScratch_.reserve ((std::size_t) kMaxPendingCandidates);
    outbox_.reserve (kOutboxReserve);
    pendingScratch_.reserve (kOutboxReserve);
}

NotchController::NotchController (LockFreeRingBuffer<float>& tap,
                                  LockFreeRingBuffer<NotchCommand>& commands,
                                  ClockSource& clock, int slotId)
    : NotchController (tap, nullptr, commands, clock, slotId) {}

NotchController::~NotchController()
{
    // Safety net only: normal shutdown goes through MainComponent's explicit
    // stop(). 2 s is generous for a loop whose step is ~5 ms.
    stop (2000);
}

void NotchController::start()
{
    if (isThreadRunning())
        return;
    startThread();
}

void NotchController::stop (int timeoutMs)
{
    // JUCE force-kills a thread that outlives the timeout. A kill inside a
    // modelMutex_ region leaves the mutex locked and the next GUI
    // setNotch()/copySnapshot() deadlocks, so the caller's 1 s is a floor, not
    // a promise: wait at least kMinStopTimeoutMs, and make a timeout loud.
    if (isThreadRunning())
    {
        const bool stopped = stopThread (std::max (timeoutMs, kMinStopTimeoutMs));
        jassert (stopped);   // a thread that had to be killed may hold modelMutex_
        juce::ignoreUnused (stopped);
    }
    // Whatever queued since the last poll -- or ever, if the thread never
    // ran -- reaches the sink before this returns (spec test 11). A sink
    // that re-enters clearNotch()/setNotch() from THIS flush queues more
    // events that nothing drains afterwards, so loop until the outbox is
    // actually empty; capped so a sink that never stops re-entering cannot
    // hang shutdown forever (review round 1).
    for (int i = 0; i < 8 && flushEventOutbox(); ++i) {}
    publishNnStats();   // the thread is joined (or never ran): safe to read the plain counters
}

void NotchController::setEventSink (EventSink sink)
{
    // Precondition: thread STOPPED (see header). Same contract as setWidth().
    eventSink_ = std::move (sink);
}

std::uint64_t NotchController::droppedEvents() const { return droppedEvents_.load (std::memory_order_relaxed); }

void NotchController::setCandidateSink (CandidateSink sink)
{
    // Precondition: thread STOPPED, same contract as setEventSink().
    candidateSink_ = std::move (sink);
}

void NotchController::setCandidateClassifier (std::unique_ptr<CandidateClassifier> classifier)
{
    // Precondition: thread STOPPED, same contract as setCandidateSink().
    classifier_ = std::move (classifier);
}

std::optional<float> NotchController::shadowScore (const CandidateClassifier::RawInput& in)
{
    // Detector thread. Read-only: no lock, no allocation, no logging. The
    // timing uses a fixed array, so this stays allocation-free as well.
    if (! shadowScoringEnabled_.load (std::memory_order_relaxed))
        return std::nullopt;   // lane L3a: AI mode Off -- no opinion asked, none logged
    const auto t0 = juce::Time::getHighResolutionTicks();
    const auto s = classifier_->score (in);
    const auto dt = (std::uint64_t) std::max<juce::int64> (0, juce::Time::getHighResolutionTicks() - t0);

    int bucket = 0;
    for (std::uint64_t v = dt; v > 1 && bucket < kNnBuckets - 1; v >>= 1)
        ++bucket;
    ++nnHist_[(std::size_t) bucket];
    ++nnCalls_;
    nnMaxTicks_ = std::max (nnMaxTicks_, dt);
    return s;
}

void NotchController::setNetworkActs (bool acts, float threshold) noexcept
{
    // Disarmed (-1) for anything that is not a plainly valid threshold: a NaN, an
    // inf or an out-of-range value must never arm the network, and `acts` false
    // always disarms. One store, so the detector sees a consistent pair.
    const bool arm = acts && CandidateClassifier::isValidAssistThreshold (threshold);
    networkAssistThreshold_.store (arm ? threshold : -1.0f, std::memory_order_relaxed);
}

float NotchController::networkAssistThreshold() const noexcept
{
    return std::max (0.0f, networkAssistThreshold_.load (std::memory_order_relaxed));
}

void NotchController::publishNnStats()
{
    // Writer side only: the detector thread (end of runOnce) or the caller of
    // stop() after the join. Readers use relaxed loads in nnStats().
    if (nnCalls_ == nnPublishedCalls_)
        return;
    for (int b = 0; b < kNnBuckets; ++b)
        nnPubHist_[(std::size_t) b].store (nnHist_[(std::size_t) b], std::memory_order_relaxed);
    nnPubMaxTicks_.store (nnMaxTicks_, std::memory_order_relaxed);
    nnPubCalls_.store (nnCalls_, std::memory_order_relaxed);
    nnPublishedCalls_ = nnCalls_;
}

NotchController::NnStats NotchController::nnStats() const
{
    NnStats out;
    out.calls = nnPubCalls_.load (std::memory_order_relaxed);
    if (out.calls == 0)
        return out;
    const double usPerTick = 1.0e6 / (double) juce::Time::getHighResolutionTicksPerSecond();
    const auto maxTicks = nnPubMaxTicks_.load (std::memory_order_relaxed);
    out.usMax = (double) maxTicks * usPerTick;

    std::uint64_t total = 0;
    std::array<std::uint64_t, kNnBuckets> h {};
    for (int b = 0; b < kNnBuckets; ++b)
        total += (h[(std::size_t) b] = nnPubHist_[(std::size_t) b].load (std::memory_order_relaxed));
    const std::uint64_t need = std::max<std::uint64_t> (1, (total * 99 + 99) / 100);
    std::uint64_t cum = 0;
    for (int b = 0; b < kNnBuckets; ++b)
    {
        cum += h[(std::size_t) b];
        if (cum >= need)
        {
            const auto upper = (std::uint64_t) 1 << (b + 1);   // bucket b holds [2^b, 2^(b+1))
            out.usP99 = (double) std::min (upper, maxTicks) * usPerTick;
            break;
        }
    }
    return out;
}

std::uint64_t NotchController::droppedCandidateEvents() const
{
    return droppedCandidates_.load (std::memory_order_relaxed);
}

int NotchController::pendingCandidatesForTest() const
{
    const std::lock_guard<std::mutex> lock (candidateMutex_);
    return (int) candidateOutbox_.size();
}

void NotchController::pushCandidateForTest (const CandidateRecord& r)
{
    pushCandidate (r);
}

bool NotchController::candidateFeaturesFinite (const CandidateRecord& r)
{
    for (const float f : { r.hz, r.peakiness, r.score, r.pNorm, r.rise, r.riseRatio,
                           r.novelty, r.penalty, r.asymmetry, r.thr })
        if (! std::isfinite (f))
            return false;
    if (r.hasLrRatio && ! std::isfinite (r.lrRatio))
        return false;
    for (const float m : r.nearMags)
        if (! std::isfinite (m))
            return false;
    return true;
}

void NotchController::pushCandidate (const CandidateRecord& r)
{
    // Own mutex, never modelMutex_: a candidate burst cannot touch the notch
    // event queue, and this can be called with modelMutex_ in any state.
    const std::lock_guard<std::mutex> lock (candidateMutex_);
    if (candidateSink_ == nullptr)
        return;   // no sink: nothing is ever queued
    if ((int) candidateOutbox_.size() >= kMaxPendingCandidates)
    {
        droppedCandidates_.fetch_add (1, std::memory_order_relaxed);
        return;
    }
    candidateOutbox_.push_back (r);   // within reserve(): no allocation
}

void NotchController::maybeLogCandidate (int lane, const PeakinessAnalyzer::Candidate& cand,
                                         const CandidateScorer::ScoreBreakdown& breakdown,
                                         float score, float asym, int persist, int persistNeeded,
                                         float thr, const float* now, const float* other,
                                         double nowMs)
{
    if (candidateSink_ == nullptr)
        return;
    const int bin = cand.bin;
    if (bin < 0 || bin >= Detector::kNumBins)
        return;

    auto& la = lanes_[(std::size_t) lane];

    // Per-second budget for the whole controller. A clock that moved backwards
    // also opens a fresh window instead of freezing the log.
    const bool windowOpen = (nowMs - candidateWindowStartMs_ >= 1000.0)
                            || (nowMs < candidateWindowStartMs_);
    if (! windowOpen && candidateWindowCount_ >= kMaxCandidateLogsPerSecond)
        return;

    // Per-bin limit, +-1 bin, same lane (lanes_ is per lane; slot is this
    // controller's). The stamp is written at the logged bin only; a later
    // neighbour finds it through this +-1 look.
    for (int b = std::max (0, bin - 1); b <= std::min (Detector::kNumBins - 1, bin + 1); ++b)
        if (nowMs - la.lastCandidateLogMs[(std::size_t) b] < kCandidateLogIntervalMs
            && nowMs >= la.lastCandidateLogMs[(std::size_t) b])
            return;

    CandidateRecord r;
    r.slot = slotId_; r.lane = lane; r.bin = bin;
    r.hz = (float) cand.frequencyHz;
    r.peakiness = breakdown.rawPeakiness;
    r.score = score;
    r.pNorm = breakdown.pNorm; r.rise = breakdown.rNorm; r.riseRatio = breakdown.riseRatio;
    r.novelty = breakdown.mNorm; r.penalty = breakdown.penalty; r.asymmetry = asym;
    r.thr = thr;
    r.persist = persist; r.persistNeeded = persistNeeded;
    if (other != nullptr)
    {
        r.hasLrRatio = true;
        r.lrRatio = now[bin] / std::max (other[bin], 1.0e-12f);
    }
    for (int k = 0; k < kCandidateNearBins; ++k)
    {
        const int b = bin + k - kCandidateNearBins / 2;
        r.nearMags[(std::size_t) k] = (b >= 0 && b < Detector::kNumBins) ? now[b] : 0.0f;
    }
    if (! candidateFeaturesFinite (r))
        return;   // never log a NaN/inf; costs no budget

    // Lane C1b (shadow): ask the classifier AFTER every gate and budget check
    // above, so it runs at most once per second per controller. Read-only:
    // the score only rides on the record into the log.
    if (classifier_ != nullptr && shadowScoringEnabled_.load (std::memory_order_relaxed))
    {
        CandidateClassifier::RawInput in;
        in.hz = r.hz; in.peakiness = r.peakiness; in.pNorm = r.pNorm; in.rNorm = r.rise;
        in.riseRatio = r.riseRatio; in.mNorm = r.novelty; in.penalty = r.penalty;
        in.hasOtherLane = r.hasLrRatio;
        in.lrRatio = r.hasLrRatio ? r.lrRatio : 0.0f;
        in.nearMags = r.nearMags;
        if (const auto s = shadowScore (in))
        {
            r.hasNnScore = true;
            r.nnScore = *s;
        }
    }

    if (windowOpen)
    {
        candidateWindowStartMs_ = nowMs;
        candidateWindowCount_   = 0;
    }
    ++candidateWindowCount_;
    la.lastCandidateLogMs[(std::size_t) bin] = nowMs;
    pushCandidate (r);
}

int NotchController::pendingEventsForTest() const
{
    const std::lock_guard<std::mutex> lock (modelMutex_);
    return (int) eventOutbox_.size();
}

bool NotchController::modelMutexIsFreeForTest()
{
    if (! modelMutex_.try_lock())
        return false;
    modelMutex_.unlock();
    return true;
}

void NotchController::failNextSetNotchOnLaneForTest (int lane)
{
    failSetNotchLaneForTest_.store (lane, std::memory_order_relaxed);
}

void NotchController::setWidth (int lanes)
{
    // Precondition: the detector thread is STOPPED (see header comment).
    // No lock: width_ has no concurrent reader while run() is not running.
    const int newWidth = std::clamp (lanes, 1, 2);
    if (newWidth < width_)
    {
        // Lanes leaving the slot take their notches with them: an active model
        // entry on a lane nobody analyses would never auto-release and would
        // keep a real filter running on a chain the operator thinks is idle.
        const std::lock_guard<std::mutex> lock (modelMutex_);
        for (int c = newWidth; c < kChannels; ++c)
            for (int i = 0; i < kSlots; ++i)
                pushClearLocked (c, i, ClearReason::WidthChange, Author::Human);
    }
    // No widening branch here (review round 1): resetting only the Detector
    // leaves CandidateScorer's rise history and baseline EMA holding
    // pre-mono audio, and once the zeroed frames age past
    // 0.45 x riseReferenceMs they become the reference and saturate the
    // rise/novelty axes (max(ref, 1e-12) floor) for ~100 ms -- a MORE
    // permissive detection window than the shipped behaviour. Lane D may not
    // change detection behaviour. Whether a re-entering lane should be gated
    // for riseReferenceMs after a widen is an OPEN OWNER DECISION for lane S
    // -- see SDD ledger 2026-09-05-data-loop, Task 3 ruling.
    width_ = newWidth;

    // A-R4 reset boundary: MainComponent's onAfterRestart hook calls
    // setSampleRate() and then setWidth() on every slot after EVERY engine
    // restart -- device change, sample-rate change, buffer change
    // (DevicePanel::onBeforeRestart/onAfterRestart). Unconditional: a restart that keeps
    // the same width still invalidated the scorer's view of the room. A brief
    // N/A on the chip is honest; a stale number is not. Readout only -- the
    // scorer, the persistence streaks and the model are untouched here.
    for (auto& l : lanes_)
        l.blocksSinceReset = 0;

    // Same boundary, same reason (spec 4.6): a restart means a different
    // device, rate or room, and a remembered depth from the old one would be
    // applied to a bin that now means a different frequency.
    {
        const std::lock_guard<std::mutex> lock (modelMutex_);
        clearRoomMemoryLocked();
    }
}

// --- Lane G ladder arithmetic (spec 4.1, Q13). Pure: no state, no locks. ---

double NotchController::nextDeeperRungDb (double currentDb, double ceilingDb)
{
    // A NaN ceiling means "unresolved" -- callers must pass ceilingDbFor()'s
    // result, never a raw ModelNotch::ceilingDb (which is NaN for Detector).
    jassert (! std::isnan (ceilingDb));

    // The shallowest FIXED rung strictly deeper than `currentDb` ...
    double next = kDepthLadderDb[kDepthLadderSize - 1];
    for (int i = 0; i < kDepthLadderSize; ++i)
        if (kDepthLadderDb[i] < currentDb)
        {
            next = kDepthLadderDb[i];
            break;
        }
    // ... capped at the ceiling, which is the effective ladder's LAST rung
    // (Q13). std::max picks the SHALLOWER of the two, because deeper is more
    // negative: ceiling -10 turns "-6 -> -12" into "-6 -> -10".
    //
    // Fix-round 1 (review finding "Important 2"): the true contract, past
    // what the comment used to say. AT the ceiling (currentDb == ceilingDb)
    // this returns currentDb unchanged. DEEPER than the ceiling (currentDb <
    // ceilingDb -- e.g. the slider moved after a Detector notch already stood
    // past the new ceiling) this returns the ceiling itself, which is
    // SHALLOWER than currentDb -- a step in the wrong direction for a caller
    // that only ever deepens. Such a caller MUST compare the result against
    // currentDb before sending it as a command.
    return std::max (next, ceilingDb);
}

double NotchController::nextShallowerRungDb (double currentDb)
{
    // The deepest rung strictly shallower than `currentDb`, saturating at the
    // ladder top. An odd Preset/Manual depth resolves upward.
    for (int i = kDepthLadderSize - 1; i >= 0; --i)
        if (kDepthLadderDb[i] > currentDb)
            return kDepthLadderDb[i];
    return kDepthLadderDb[0];
}

// The `ceilingRung` of spec 4.1 -- under Q13 that IS the ceiling value, so
// there is nothing to quantise. A Detector notch (ceilingDb == NaN) follows
// the LIVE slider; everything else carries its own (Q8).
double NotchController::ceilingDbFor (const ModelNotch& n) const
{
    return std::isnan (n.ceilingDb) ? notchDepthDb_.load (std::memory_order_relaxed)
                                    : n.ceilingDb;
}

void NotchController::run()
{
    while (! threadShouldExit())
    {
        runOnce();
        wait (5);
    }
}

bool NotchController::setNotch (int channel, int index,
                                double frequency, double Q, double depthDB,
                                Origin origin)
{
    // The public entry points are the message thread's: a person (or a file a
    // person loaded) is asking. The detector goes through setNotchImpl itself.
    return setNotchImpl (channel, index, frequency, Q, depthDB, origin, Author::Human, nullptr);
}

bool NotchController::setNotchAuthoredForTest (int channel, int index, double frequency, double Q,
                                               double depthDB, Author author)
{
    // TEST ONLY. Detector origin so the ladder treats it like a detector notch;
    // the author is the one thing that differs.
    return setNotchImpl (channel, index, frequency, Q, depthDB, Origin::Detector, author, nullptr);
}

bool NotchController::setNotchAuthoredForTest (int channel, int index, double frequency, double Q,
                                               double depthDB, Author placedBy, Author lastChangedBy)
{
    // TEST ONLY. Same placement as the single-author seam, then the
    // last-changed attribution is overwritten in place (no event, no command).
    if (! setNotchImpl (channel, index, frequency, Q, depthDB, Origin::Detector, placedBy, nullptr))
        return false;
    const std::lock_guard<std::mutex> lock (modelMutex_);
    model_[slotOf (channel, index)].lastChangedBy = lastChangedBy;
    return true;
}

bool NotchController::setNotchImpl (int channel, int index, double frequency, double Q, double depthDB,
                                    Origin origin, Author author, const NotchEvent* scored)
{
    // width gates the policy surface; internal fan-out loops never exceed it.
    if (channel < 0 || channel >= width_ || index < 0 || index >= kSlots)
        return false;

    // Q12 / invariant 1: nothing deeper than the ladder floor leaves this
    // controller, whatever asked for it -- a preset file is not a trusted
    // source, and -24 dB already kills any howl this app can hear. Applied
    // BEFORE validation, so a positive depth is still refused below.
    const double depth = std::max (depthDB, kMaxDepthDb);

    // Same predicates Biquad::setNotchFilter applies (see header comment).
    const double sampleRate = lanes_[0].detector.getSampleRate();
    if (! (sampleRate > 0.0))                       return false;
    if (! (Q > 0.0))                                return false;
    // M1: finite and positive by now, so the clamp is well-defined.
    Q = std::clamp (Q, kMinNotchQ, kMaxNotchQ);
    if (! (frequency > 0.0 && frequency < sampleRate * 0.5))
                                                    return false;
    if (! (depth <= 0.0))                           return false;  // positive depth would BOOST

    if (failSetNotchLaneForTest_.load (std::memory_order_relaxed) == channel)
    {
        failSetNotchLaneForTest_.store (-1, std::memory_order_relaxed);
        return false;   // TEST ONLY: forces the partial-apply unwind path
    }

    const NotchCommand cmd { NotchCommandType::Set,
                             (std::uint8_t) channel, (std::uint8_t) index,
                             (float) frequency, (float) Q, (float) depth,
                             slotId_ };

    {
        const std::lock_guard<std::mutex> lock (modelMutex_);
        auto& n = model_[slotOf (channel, index)];
        n.frequency      = frequency;
        n.Q              = Q;
        n.depthDB        = depth;
        n.origin         = origin;
        n.active         = true;
        n.lockedAtMs     = liveMs_;
        n.lastDetectedMs = liveMs_;
        // Lane G (B-2): the one place a slot becomes active is the one place
        // the ladder can be trusted to start clean.
        n.deepestDb        = depth;
        n.stageChangedAtMs = liveMs_;
        n.quietMs          = 0.0;
        n.releasedSteps    = 0;
        n.ceilingDb        = (origin == Origin::Detector)
                                 ? std::numeric_limits<double>::quiet_NaN()
                                 : depth;
        // Lane L3a: a notch is a NEW notch every time this runs, including a
        // re-place after a clear and a replace of a live slot (the ladder
        // restarts too), so it gets a new identity. Attribution only.
        n.placedBy         = author;
        n.lastChangedBy    = author;
        n.nid              = nextNid_++;
        if (nextNid_ == 0)
            nextNid_ = 1;   // 0 means "no notch"
        // Lane L3b (B-2 again): a reused slot must not inherit an AI hold or a
        // running supervisor release from the notch that stood there before.
        n.aiHoldUntilLiveMs = 0.0;
        n.supervisorRelease = false;
        n.releaseAuthor     = Author::Llm;
        n.revision          = 0;
        n.aiDeepened        = false;   // F3: a new notch owes the AI nothing
        outbox_.push_back (cmd);

        NotchEvent ev = scored != nullptr ? *scored : NotchEvent {};
        ev.kind = NotchEvent::Kind::Set;
        ev.slot = slotId_; ev.lane = channel; ev.index = index;
        ev.hz = (float) frequency; ev.q = (float) Q; ev.depthDb = (float) depth;
        ev.origin = origin;
        ev.author = author;
        ev.nid    = n.nid;
        pushEventLocked (std::move (ev));
    }
    return true;
}

void NotchController::pushEventLocked (NotchEvent&& event)
{
    if (eventSink_ == nullptr)
        return;   // no sink: nothing is ever queued (spec test 10)
    if ((int) eventOutbox_.size() >= kMaxPendingEvents)
    {
        droppedEvents_.fetch_add (1, std::memory_order_relaxed);
        return;
    }
    eventOutbox_.push_back (std::move (event));
}

void NotchController::pushClearLocked (int channel, int index, ClearReason reason, Author author)
{
    auto& n = model_[slotOf (channel, index)];
    if (! n.active)
        return;
    n.active = false;
    n.aiHoldUntilLiveMs = 0.0;   // lane L3b: nothing of an AI hold or release outlives the notch
    n.supervisorRelease = false;
    outbox_.push_back ({ NotchCommandType::Clear,
                         (std::uint8_t) channel, (std::uint8_t) index,
                         0.0f, 0.0f, 0.0f, slotId_ });

    NotchEvent ev;
    ev.kind = NotchEvent::Kind::Clear;
    ev.slot = slotId_; ev.lane = channel; ev.index = index;
    ev.hz = (float) n.frequency; ev.q = (float) n.Q; ev.depthDb = (float) n.depthDB;
    ev.origin = n.origin; ev.reason = reason;
    ev.author = author;
    ev.nid    = n.nid;
    ev.ageMs = liveMs_ - n.lockedAtMs;
    pushEventLocked (std::move (ev));
}

bool NotchController::pushRetuneLocked (int channel, int index, double newDepthDb,
                                        RetuneReason reason, Author author)
{
    // modelMutex_ HELD (the caller's contract, see the header). Documents the
    // precondition every caller already relies on -- slotOf() below would
    // otherwise index out of `model_` silently in a Release build.
    jassert (channel >= 0 && channel < kChannels && index >= 0 && index < kSlots);

    auto& n = model_[slotOf (channel, index)];
    if (! n.active)
        return false;

    // Validate-before-send: the same five predicates as setNotchImpl plus the
    // ladder floor (spec 4.4). Nothing is touched when any of them fails -- a
    // refused retune leaves the model AND the chain on the depth they already
    // agreed on, which is the only state where they cannot disagree.
    const double sampleRate = lanes_[0].detector.getSampleRate();
    if (! (sampleRate > 0.0))                                    return false;
    if (! (n.Q > 0.0))                                           return false;
    if (! (n.frequency > 0.0 && n.frequency < sampleRate * 0.5)) return false;
    if (! (newDepthDb <= 0.0))                                   return false;
    if (! (newDepthDb >= kMaxDepthDb))                           return false;

    // freq and Q come from the STORED notch, never from notchQ_ (m-2): a Q
    // differing by one bit sends NotchChain::setNotch down the reset path, and
    // a reset mid-signal is the click this whole lane exists to avoid.
    outbox_.push_back ({ NotchCommandType::Set,
                         (std::uint8_t) channel, (std::uint8_t) index,
                         (float) n.frequency, (float) n.Q, (float) newDepthDb,
                         slotId_ });

    NotchEvent ev;
    ev.kind = NotchEvent::Kind::Retune;
    ev.slot = slotId_; ev.lane = channel; ev.index = index;
    ev.hz = (float) n.frequency; ev.q = (float) n.Q;
    ev.fromDepthDb = (float) n.depthDB;
    ev.depthDb     = (float) newDepthDb;
    ev.origin = n.origin;
    ev.author = author;
    ev.nid    = n.nid;
    ev.retuneReason = reason;
    // F3: a reclamp returns to deepestDb, and an AI apply lowered it: attribution only (same depth).
    ev.aiAssist = reason == RetuneReason::Reclamp && n.aiDeepened;
    // Age from PLACEMENT, like a Clear's. lockedAtMs, origin and
    // lastDetectedMs are deliberately left alone: this is the same notch, and
    // lane D's labels are keyed to when it was placed (B-1).
    ev.ageMs = liveMs_ - n.lockedAtMs;
    pushEventLocked (std::move (ev));

    // Final review (M-1): the stamp lives HERE, beside the write it describes,
    // not at the call sites. stageChangedAtMs means "liveMs_ at the last depth
    // change", and the only place a depth changes is this line -- a caller that
    // forgets to stamp (or a new caller written later) would leave a notch
    // looking like it had stood at its depth since placement, and the DEEPEN
    // gate (liveMs_ - stageChangedAtMs >= kDeepenAfterMs) would let it climb
    // rung after rung inside one 300 ms window.
    n.depthDB          = newDepthDb;
    n.stageChangedAtMs = liveMs_;
    n.lastChangedBy    = author;   // L3a attribution; nid and placedBy stay
    ++n.revision;                  // L3b: an AI undo is valid only against the revision it recorded
    return true;
}

// --- Lane G room memory (spec 4.6, Q3/Q6/Q10). modelMutex_ HELD by every
// caller; see the header for why that lock and no other. -------------------

void NotchController::rememberReleaseLocked (int lane, double frequencyHz,
                                             double deepestDb, bool bothLanes, bool networkBoosted, bool aiDeepened)
{
    const int first = bothLanes ? 0 : lane;
    const int last  = bothLanes ? width_ - 1 : lane;
    // Every caller reaches this from a lane index the release loop already
    // bounded to [0, width_); a negative one would index the array out of
    // range, so it is asserted rather than silently skipped.
    jassert (first >= 0);
    for (int l = first; l <= last && l < kChannels; ++l)
    {
        auto& bank = roomMemory_[(std::size_t) l];

        // One pass, two answers.
        //
        // `target`: an existing entry for the same frequency, MERGED onto
        // rather than duplicated. A LINKED pair clears on the same tick and
        // both lanes write both banks, so without this the ring fills with
        // duplicates and a lookup consumes one while leaving its twin behind.
        //
        // `firstFree`: the first slot holding nothing -- never written, or
        // emptied by a consume or a TTL expiry. Refilling a hole before
        // touching the head is what makes the ring hold sixteen LIVE entries:
        // without it a consumed slot rots as a permanent gap while the head
        // walks past it and evicts a live neighbour instead, so a room that
        // howls at a few bins repeatedly ends up with a memory that holds far
        // fewer than the sixteen the header promises.
        //
        // "Same frequency" means the SAME BIN (review 2026-11-09 LOW-4), as the
        // lookup does: sub-bin estimates differ from episode to episode, so an
        // exact Hz compare let one howl fill the 16-entry ring with duplicates.
        const double binWidthHz = lanes_[0].detector.getSampleRate()
                                  / (double) Detector::kFftSize;
        const bool   haveBins   = binWidthHz > 0.0;
        const long   newBin     = haveBins ? std::lround (frequencyHz / binWidthHz) : 0;
        int target = -1, firstFree = -1;
        for (int k = 0; k < kMemoryEntriesPerLane; ++k)
        {
            auto& slot = bank[(std::size_t) k];
            if (slot.used)
            {
                const bool same = haveBins
                    ? std::lround (slot.frequencyHz / binWidthHz) == newBin
                    : slot.frequencyHz == frequencyHz;
                if (same)
                {
                    target = k;
                    break;
                }
            }
            else if (firstFree < 0)
                firstFree = k;
        }

        const bool merging = target >= 0;
        if (! merging)
        {
            if (firstFree >= 0)
            {
                // A hole: fill it and leave the head where it is, so the
                // oldest LIVE entry keeps its place in the eviction order.
                target = firstFree;
            }
            else
            {
                // Every slot live: the head is the oldest write, and it goes.
                target = roomMemoryHead_[(std::size_t) l];
                roomMemoryHead_[(std::size_t) l] = (target + 1) % kMemoryEntriesPerLane;
            }
        }

        auto& e = bank[(std::size_t) target];
        // The DEEPEST of the two wins: whichever lane needed more is what the
        // room needed (M-11). min() picks the deeper, deeper being more negative.
        // The attribution flag follows the winning depth (attribution only): the
        // newer notch wins a tie, the older entry keeps its flag when it was deeper.
        e.networkBoosted = (merging && e.deepestDb < deepestDb) ? e.networkBoosted : networkBoosted;
        e.aiDeepened     = (merging && e.deepestDb < deepestDb) ? e.aiDeepened : aiDeepened;   // F3: same rule
        e.deepestDb   = merging ? std::min (e.deepestDb, deepestDb) : deepestDb;
        e.frequencyHz = frequencyHz;
        e.clearedAtMs = liveMs_;
        e.used        = true;
    }
}

double NotchController::takeRememberedDepthLocked (int lane, double frequencyHz,
                                                   double binWidthHz, bool bothLanes,
                                                   bool* networkBoosted, bool* aiDeepened)
{
    if (networkBoosted != nullptr)
        *networkBoosted = false;
    if (aiDeepened != nullptr)
        *aiDeepened = false;
    if (! (binWidthHz > 0.0))
        return std::numeric_limits<double>::quiet_NaN();

    const long targetBin = std::lround (frequencyHz / binWidthHz);
    const int  first = bothLanes ? 0 : lane;
    const int  last  = bothLanes ? width_ - 1 : lane;
    jassert (first >= 0);   // as in rememberReleaseLocked: a validated lane

    double best = std::numeric_limits<double>::quiet_NaN();
    for (int l = first; l <= last && l < kChannels; ++l)
    {
        for (auto& e : roomMemory_[(std::size_t) l])
        {
            if (! e.used)
                continue;
            // Q10: SAME bin, +-0. One bin is 21.5 Hz at 44.1 kHz / 2048, and a
            // partial next door must not inherit a deep cut on its first block.
            if (std::lround (e.frequencyHz / binWidthHz) != targetBin)
                continue;
            if (liveMs_ - e.clearedAtMs > kMemoryTtlMs)
            {
                // Expired: drop it while we are here. Emptied WHOLE, not just
                // un-`used`, so the slot really goes back into service --
                // rememberReleaseLocked refills a hole before it evicts a live
                // entry, and a half-cleared slot still carrying a frequency is
                // an invitation for a later reader to match on it.
                e = MemoryEntry {};
                continue;
            }
            if (networkBoosted != nullptr)
            {
                if (std::isnan (best) || e.deepestDb < best)
                    *networkBoosted = e.networkBoosted;
                else if (e.deepestDb == best)
                    *networkBoosted = *networkBoosted && e.networkBoosted;
            }
            if (aiDeepened != nullptr)
            {
                if (std::isnan (best) || e.deepestDb < best)
                    *aiDeepened = e.aiDeepened;
                else if (e.deepestDb == best)
                    *aiDeepened = *aiDeepened && e.aiDeepened;
            }
            best = std::isnan (best) ? e.deepestDb : std::min (best, e.deepestDb);
            e    = MemoryEntry {};   // one use only (spec 4.6), slot reclaimed
        }
    }
    return best;
}

void NotchController::clearRoomMemoryLocked()
{
    for (auto& bank : roomMemory_)
        for (auto& e : bank)
            e = MemoryEntry {};
    roomMemoryHead_.fill (0);
}

void NotchController::clearNotch (int channel, int index, ClearReason reason)
{
    clearNotchAs (channel, index, reason, Author::Human);
}

void NotchController::clearNotchAs (int channel, int index, ClearReason reason, Author author)
{
    // width gates the policy surface; internal fan-out loops never exceed it.
    if (channel < 0 || channel >= width_ || index < 0 || index >= kSlots)
        return;
    const std::lock_guard<std::mutex> lock (modelMutex_);
    pushClearLocked (channel, index, reason, author);
}

void NotchController::clearAll (ClearReason reason)
{
    const std::lock_guard<std::mutex> lock (modelMutex_);
    for (int c = 0; c < kChannels; ++c)
        for (int i = 0; i < kSlots; ++i)
            pushClearLocked (c, i, reason, Author::Human);
    // CLEAR ALL is the operator saying "forget everything you think you know
    // about this room" -- leaving the memory would have the next howl come
    // back deep-notched immediately.
    clearRoomMemoryLocked();
}

// === Lane L3b: AI apply entry points (spec 5.1, 5.4). See the header. ========

const char* NotchController::aiApplyStatusName (AiApplyStatus s) noexcept
{
    switch (s)
    {
        case AiApplyStatus::Ok:                return "ok";
        case AiApplyStatus::NotFound:          return "not_found";
        case AiApplyStatus::FrequencyMismatch: return "frequency_mismatch";
        case AiApplyStatus::NotDetectorOrigin: return "not_detector_origin";
        case AiApplyStatus::InvalidArgument:   return "invalid_argument";
        case AiApplyStatus::NotDeeper:         return "not_deeper";
        case AiApplyStatus::BeyondCeiling:     return "beyond_ceiling";
        case AiApplyStatus::MoreThanOneRung:   return "more_than_one_rung";
        case AiApplyStatus::RingRiskNotLow:    return "ring_risk_not_low";
        case AiApplyStatus::ReleaseRunning:    return "release_running";
        case AiApplyStatus::HoldActive:        return "hold_active";
        case AiApplyStatus::NotReleasing:      return "not_releasing";
        case AiApplyStatus::StateChanged:      return "state_changed";
        case AiApplyStatus::Rejected:          return "rejected";
        case AiApplyStatus::NotchReleasing:    return "notch_releasing";
        case AiApplyStatus::HoldAlreadyActive: return "hold_already_active";
    }
    return "rejected";
}

namespace
{
// Float depths travel as JSON doubles and are stored as floats; the same slack
// the validator uses (AiAction.cpp kDepthEpsilonDb).
constexpr double kAiDepthEpsilonDb = 1.0e-3;
}

NotchController::ModelNotch* NotchController::findNotchByNidLocked (std::uint32_t nid, AiApplyResult& r)
{
    if (nid != 0)
        for (int c = 0; c < kChannels; ++c)
            for (int i = 0; i < kSlots; ++i)
            {
                auto& n = model_[slotOf (c, i)];
                if (n.active && n.nid == nid)
                {
                    r.lane = c; r.index = i; r.hz = n.frequency;
                    return &n;
                }
            }
    r.status = AiApplyStatus::NotFound;
    return nullptr;
}

NotchController::ModelNotch* NotchController::findAiTargetLocked (std::uint32_t nid, double expectHz,
                                                                  AiApplyResult& r)
{
    auto* n = findNotchByNidLocked (nid, r);
    if (n == nullptr)
        return nullptr;
    // Written so that a NaN on either side refuses.
    const double sr = lanes_[0].detector.getSampleRate();
    const double binHz = sr / (double) (2 * (Detector::kNumBins - 1));
    if (! (binHz > 0.0 && std::isfinite (expectHz) && std::fabs (n->frequency - expectHz) <= binHz))
    {
        r.status = AiApplyStatus::FrequencyMismatch;
        return nullptr;
    }
    if (n->origin != Origin::Detector)
    {
        r.status = AiApplyStatus::NotDetectorOrigin;
        return nullptr;
    }
    return n;
}

// valid + score of the slot's ring risk. The PUBLISHED frame (or the test seam),
// not frameMaxScore_ (detector-thread only). Its own scope: snapshotMutex_ is
// never taken while modelMutex_ is held (M-5).
static void readPublishedRingRisk (const std::optional<std::pair<bool, float>>& overrideForTest,
                                   bool ringRiskValid, float ringRiskScore, bool& valid, float& score)
{
    if (overrideForTest.has_value())
    {
        valid = overrideForTest->first;
        score = overrideForTest->second;
        return;
    }
    valid = ringRiskValid;
    score = ringRiskScore;
}

bool NotchController::isRingRiskRaised() const
{
    bool valid = false;
    float score = 0.0f;
    {
        const std::lock_guard<std::mutex> lock (snapshotMutex_);
        readPublishedRingRisk (ringRiskOverrideForTest_, latest_.ringRiskValid,
                               latest_.ringRiskScore, valid, score);
    }
    // BOTH sides are 0..1 PRODUCTS (CandidateScorer score vs kConfirmScore), not
    // peakiness: the freeze level is kRiskFreezeFraction x kConfirmScore = 0.385.
    return valid && score >= kRiskFreezeFraction * CandidateScorer::kConfirmScore;
}

NotchController::AiApplyResult NotchController::retuneNotch (std::uint32_t nid, double expectHz,
                                                             double targetDb, Author author)
{
    AiApplyResult r;
    if (! std::isfinite (expectHz) || ! std::isfinite (targetDb))
    {
        r.status = AiApplyStatus::InvalidArgument;
        return r;
    }
    const std::lock_guard<std::mutex> lock (modelMutex_);
    auto* n = findAiTargetLocked (nid, expectHz, r);
    if (n == nullptr)
        return r;
    if (n->supervisorRelease)
    {
        r.status = AiApplyStatus::NotchReleasing;   // the ladder would take the rung back ~10 s later
        return r;
    }

    const double depth   = n->depthDB;
    const double ceiling = ceilingDbFor (*n);
    if (! std::isfinite (ceiling))
    {
        r.status = AiApplyStatus::InvalidArgument;
        return r;
    }
    if (! (targetDb < depth - kAiDepthEpsilonDb))
    {
        r.status = AiApplyStatus::NotDeeper;
        return r;
    }
    if (targetDb < ceiling - kAiDepthEpsilonDb)
    {
        r.status = AiApplyStatus::BeyondCeiling;
        return r;
    }
    // The only legal target is the ladder's own next rung (the ceiling when it
    // comes first). `next` is computed here, from the live depth and ceiling, and
    // IS what is sent -- the caller's float is only compared against it.
    const double next = nextDeeperRungDb (depth, ceiling);
    if (! (next < depth - kAiDepthEpsilonDb) || next < ceiling - kAiDepthEpsilonDb
        || std::fabs (targetDb - next) > kAiDepthEpsilonDb)
    {
        r.status = AiApplyStatus::MoreThanOneRung;
        return r;
    }

    r.fromDb = depth;
    r.priorDeepestDb = n->deepestDb;
    r.priorReleasedSteps = n->releasedSteps;
    if (! pushRetuneLocked (r.lane, r.index, next, RetuneReason::Deepen, author))
    {
        r.status = AiApplyStatus::Rejected;
        return r;
    }
    // stageChangedAtMs (the deepen gate) is stamped inside pushRetuneLocked. The
    // rest is what every other depth-change site does: the memory follows the
    // depth, and the quiet clock restarts.
    n->deepestDb = std::min (n->deepestDb, next);
    n->quietMs   = 0.0;
    n->aiDeepened = true;   // F3: attribution only
    r.toDb = next;
    r.revision = n->revision;
    r.status = AiApplyStatus::Ok;
    return r;
}

NotchController::AiApplyResult NotchController::holdNotch (std::uint32_t nid, double expectHz,
                                                           int holdSeconds, Author /*author*/)
{
    AiApplyResult r;
    if (! std::isfinite (expectHz) || holdSeconds < 30 || holdSeconds > 600)
    {
        r.status = AiApplyStatus::InvalidArgument;
        return r;
    }
    const std::lock_guard<std::mutex> lock (modelMutex_);
    auto* n = findAiTargetLocked (nid, expectHz, r);
    if (n == nullptr)
        return r;
    if (n->supervisorRelease)
    {
        r.status = AiApplyStatus::NotchReleasing;   // a hold and a release would contradict each other
        return r;
    }
    if (n->aiHoldUntilLiveMs > liveMs_)
    {
        // A second hold would silently replace the first, and an undo of the older entry would then cancel the newer.
        r.status = AiApplyStatus::HoldAlreadyActive;
        return r;
    }
    // Nothing is sent and no depth moves: 0 dB at apply time. The hold is read by
    // exactly one line of the release ladder (the quiet-clock accumulation).
    n->aiHoldUntilLiveMs = liveMs_ + (double) holdSeconds * 1000.0;
    r.fromDb = r.toDb = n->depthDB;
    r.revision = n->revision;
    r.status = AiApplyStatus::Ok;
    return r;
}

NotchController::AiApplyResult NotchController::requestRelease (std::uint32_t nid, double expectHz,
                                                                Author author)
{
    AiApplyResult r;
    if (! std::isfinite (expectHz))
    {
        r.status = AiApplyStatus::InvalidArgument;
        return r;
    }
    // A release beside a ringing (or not yet scored) slot is refused: unknown is
    // not low. Read BEFORE the model lock, in its own scope.
    {
        bool valid = false;
        float score = 0.0f;
        {
            const std::lock_guard<std::mutex> lock (snapshotMutex_);
            readPublishedRingRisk (ringRiskOverrideForTest_, latest_.ringRiskValid,
                                   latest_.ringRiskScore, valid, score);
        }
        if (! valid || score >= kRiskFreezeFraction * CandidateScorer::kConfirmScore)
        {
            r.status = AiApplyStatus::RingRiskNotLow;
            return r;
        }
    }
    const std::lock_guard<std::mutex> lock (modelMutex_);
    auto* n = findAiTargetLocked (nid, expectHz, r);
    if (n == nullptr)
        return r;
    for (const auto& other : model_)
        if (other.active && other.supervisorRelease)
        {
            r.status = AiApplyStatus::ReleaseRunning;   // one supervisor release per slot
            return r;
        }
    if (n->aiHoldUntilLiveMs > liveMs_)
    {
        r.status = AiApplyStatus::HoldActive;
        return r;
    }

    // Arm the EXISTING ladder, uniformly: NO shallower step for a full kReleaseStepMs after the click
    // (the quiet clock is SET to one step short of what the next rung needs, never to what it needs, and
    // never kept at a larger banked value), then one rung per kReleaseStepMs. Banking the full amount
    // let a click that landed just after an ordinary ladder step produce a second rung ~100 ms later,
    // and made a notch on the shallowest rung clear on the very next tick.
    const double needed = (n->releasedSteps == 0) ? kReleaseFirstMs : kReleaseStepMs;
    n->quietMs = needed - kReleaseStepMs;
    n->supervisorRelease = true;
    n->releaseAuthor = author;
    r.fromDb = r.toDb = n->depthDB;
    r.priorDeepestDb = n->deepestDb;
    r.priorReleasedSteps = n->releasedSteps;
    r.revision = n->revision;
    r.status = AiApplyStatus::Ok;
    return r;
}

NotchController::AiApplyResult NotchController::undoRetune (std::uint32_t nid, double expectDepthDb,
                                                            std::uint32_t expectRevision, double restoreDb,
                                                            double restoreDeepestDb, Author author)
{
    AiApplyResult r;
    if (! std::isfinite (expectDepthDb) || ! std::isfinite (restoreDb) || ! std::isfinite (restoreDeepestDb))
    {
        r.status = AiApplyStatus::InvalidArgument;
        return r;
    }
    const std::lock_guard<std::mutex> lock (modelMutex_);
    auto* n = findNotchByNidLocked (nid, r);
    if (n == nullptr)
        return r;
    // Still exactly the state the AI left: same revision AND same depth.
    if (n->revision != expectRevision || std::fabs (n->depthDB - expectDepthDb) > kAiDepthEpsilonDb)
    {
        r.status = AiApplyStatus::StateChanged;
        return r;
    }
    // An undo only ever gives depth BACK, by at most one rung, and never all the way to 0 dB:
    // restoreDb is the depth the notch had BEFORE the AI deepened it (a rung, < 0 dB).
    if (! (restoreDb > n->depthDB + kAiDepthEpsilonDb)
        || ! (restoreDb < 0.0)
        || restoreDb > nextShallowerRungDb (n->depthDB) + kAiDepthEpsilonDb)
    {
        r.status = AiApplyStatus::StateChanged;
        return r;
    }
    r.fromDb = n->depthDB;
    r.priorDeepestDb = n->deepestDb;
    if (! pushRetuneLocked (r.lane, r.index, restoreDb, RetuneReason::Undo, author))
    {
        r.status = AiApplyStatus::Rejected;
        return r;
    }
    n->deepestDb = restoreDeepestDb;   // otherwise the undone depth returns through reclamp / room memory
    n->quietMs   = 0.0;
    r.toDb = restoreDb;
    r.revision = n->revision;
    r.status = AiApplyStatus::Ok;
    return r;
}

NotchController::AiApplyResult NotchController::cancelHold (std::uint32_t nid)
{
    AiApplyResult r;
    const std::lock_guard<std::mutex> lock (modelMutex_);
    auto* n = findNotchByNidLocked (nid, r);
    if (n == nullptr)
        return r;
    if (! (n->aiHoldUntilLiveMs > liveMs_))
    {
        r.status = AiApplyStatus::StateChanged;   // already over
        return r;
    }
    n->aiHoldUntilLiveMs = 0.0;
    r.fromDb = r.toDb = n->depthDB;
    r.status = AiApplyStatus::Ok;
    return r;
}

NotchController::AiApplyResult NotchController::cancelRelease (std::uint32_t nid, double restoreDb, Author author)
{
    AiApplyResult r;
    const std::lock_guard<std::mutex> lock (modelMutex_);
    auto* n = findNotchByNidLocked (nid, r);
    if (n == nullptr)
        return r;
    if (! n->supervisorRelease)
    {
        r.status = AiApplyStatus::NotReleasing;
        return r;
    }
    r.fromDb = n->depthDB;
    n->supervisorRelease = false;
    n->quietMs = 0.0;
    if (std::isfinite (restoreDb))
    {
        // Back toward the depth it had at the click -- but ONE rung at a time (never a multi-rung jump),
        // never past the LIVE ceiling (the slider may have come up since; same max() as the reclamp site)
        // and only if that is deeper than where the ladder left it.
        const double ceiling = ceilingDbFor (*n);
        if (std::isfinite (ceiling))
        {
            const double oneRung = nextDeeperRungDb (n->depthDB, ceiling);
            const double target = std::max (std::max (restoreDb, oneRung), ceiling);
            if (target < n->depthDB - kAiDepthEpsilonDb
                && pushRetuneLocked (r.lane, r.index, target, RetuneReason::Undo, author))
            {
                // The rung given back is no longer "released". deepestDb is untouched by a release.
                n->releasedSteps = std::max (0, n->releasedSteps - 1);
            }
        }
    }
    r.toDb = n->depthDB;
    r.revision = n->revision;
    r.status = AiApplyStatus::Ok;
    return r;
}

NotchController::AiNotchProbe NotchController::probeNotchByNid (std::uint32_t nid) const
{
    AiNotchProbe out;
    if (nid == 0)
        return out;
    const std::lock_guard<std::mutex> lock (modelMutex_);
    for (const auto& n : model_)
        if (n.active && n.nid == nid)
        {
            out.found = true;
            out.depthDb = n.depthDB; out.deepestDb = n.deepestDb; out.revision = n.revision;
            out.held = n.aiHoldUntilLiveMs > liveMs_;
            out.supervisorRelease = n.supervisorRelease;
            break;
        }
    return out;
}

bool NotchController::supervisorReleaseForTest (int channel, int index) const
{
    const std::lock_guard<std::mutex> lock (modelMutex_);
    return model_[slotOf (std::clamp (channel, 0, kChannels - 1), std::clamp (index, 0, kSlots - 1))].supervisorRelease;
}

double NotchController::aiHoldUntilLiveMsForTest (int channel, int index) const
{
    const std::lock_guard<std::mutex> lock (modelMutex_);
    return model_[slotOf (std::clamp (channel, 0, kChannels - 1), std::clamp (index, 0, kSlots - 1))].aiHoldUntilLiveMs;
}

std::uint32_t NotchController::revisionForTest (int channel, int index) const
{
    const std::lock_guard<std::mutex> lock (modelMutex_);
    return model_[slotOf (std::clamp (channel, 0, kChannels - 1), std::clamp (index, 0, kSlots - 1))].revision;
}

int NotchController::adoptPreset (const std::vector<PresetNotch>& notches, int* skippedOut)
{
    int adopted = 0, skipped = 0, clamped = 0;
    for (const auto& p : notches)
    {
        // S-8: the file's index, always. A named lane lands on that lane; an
        // unnamed one lands on every lane, all-or-nothing, whatever linked_ says
        // (linked_ only steers where the DETECTOR places new notches -- it has
        // no say over what a preset file explicitly names).
        const int firstLane = (p.lane < 0) ? 0 : p.lane;
        const int lastLane  = (p.lane < 0) ? width_ - 1 : p.lane;
        if (firstLane >= width_)
        {
            ++skipped;   // lane 1 named on a mono slot: not adoptable here
            continue;
        }

        int applied = 0;
        for (int lane = firstLane; lane <= lastLane; ++lane)
            if (setNotch (lane, p.index, p.freq, p.Q, p.depthDB, Origin::Preset))
            {
                ++applied;
                // Q12: setNotchImpl does the clamping; count it HERE so the
                // operator is told a hand-edited file asked for more than the
                // app allows, instead of quietly getting a different filter
                // than the file names.
                //
                // M-5: counted only when the notch was ACTUALLY adopted and
                // the clamp actually moved the value. Counting at the top of
                // the loop body -- above the `firstLane >= width_` skip and
                // above setNotchImpl's own validation -- reports clamps on
                // notches that were never applied at all: a lane-1 notch on a
                // mono slot, a freq past Nyquist, a positive depth.
                // `lane == firstLane` makes it one count per PresetNotch, not
                // one per lane of a mirrored stereo pair.
                if (lane == firstLane
                    && (p.depthDB < kMaxDepthDb || p.Q < kMinNotchQ || p.Q > kMaxNotchQ))
                    ++clamped;
            }
        const int wanted = lastLane - firstLane + 1;
        if (applied == wanted)
            ++adopted;
        else if (applied > 0)
            for (int lane = firstLane; lane <= lastLane; ++lane)
                clearNotch (lane, p.index, ClearReason::PartialApplyUnwind);
    }
    if (clamped > 0)
        juce::Logger::writeToLog ("preset: clamped " + juce::String (clamped)
                                  + " notch(es) to depth >= " + juce::String (kMaxDepthDb, 1)
                                  + " dB, Q " + juce::String (kMinNotchQ, 0) + ".."
                                  + juce::String (kMaxNotchQ, 0)
                                  + " (slot " + juce::String (slotId_) + ")");
    if (skippedOut != nullptr)
        *skippedOut = skipped;
    return adopted;
}

void NotchController::runOnce()
{
    // 1. Drain every block the tap already holds, so a large audio callback
    //    delivering several hops at once never leaves the detector behind.
    //    Each fresh block is published to the GUI snapshot IMMEDIATELY,
    //    while its magnitudes pointer is still valid (it dies at the next
    //    processLatestBlock call).
    const double now = clock_.nowMs();
    const int lanesToRead = analysedLanes();
    for (;;)
    {
        std::array<Detector::Spectrum, kChannels> spec {};
        bool any = false;
        for (int l = 0; l < lanesToRead; ++l)
        {
            spec[(std::size_t) l] = lanes_[(std::size_t) l].detector.processLatestBlock (*taps_[(std::size_t) l]);
            any = any || spec[(std::size_t) l].magnitudes != nullptr;
        }
        if (! any)
            break;

        // --- the frame the GUI will see -------------------------------
        // The notch list is gathered HERE, before this frame is scored, so
        // a notch this frame places still appears in the NEXT snapshot --
        // exactly as it did before the publish moved (spec acceptance 2: the
        // risk chip must reach Critical BEFORE the notch shows up in ACTIVE
        // NOTCHES, not with it).
        std::array<SnapshotNotch, kTotalSlots> notchList {};
        std::uint32_t notchCount = 0;
        {
            const std::lock_guard<std::mutex> lock (modelMutex_);
            lastDataMs_ = now;
            for (int c = 0; c < kChannels; ++c)
                for (int i = 0; i < kSlots; ++i)
                {
                    const auto& n = model_[slotOf (c, i)];
                    if (! n.active) continue;
                    notchList[notchCount++] = { (float) n.frequency, (float) n.Q,
                                                (float) n.depthDB, (float) n.deepestDb,
                                                n.origin,
                                                (std::uint8_t) c, (std::uint8_t) i,
                                                n.placedBy, n.lastChangedBy, n.nid,
                                                n.aiHoldUntilLiveMs > liveMs_,
                                                n.supervisorRelease };
                }
        }

        // One tick per lockstep drain iteration, BEFORE the per-lane dispatch
        // below, so every lane processed in this pass reads the same number.
        // Skipping 0 on wrap keeps the never-placed sentinel in
        // linkedPlacedAt_ unambiguous (the wrap is ~1.4 years of continuous
        // 10.7 ms drains away, but a stale stamp matching costs a missed
        // notch, so it is not left to luck).
        if (++drainIteration_ == 0)
            ++drainIteration_;

        // RING RISK accumulator for THIS frame (A-R2/A-R8): cleared before
        // the pass, filled by every lane in it, published just after it.
        frameMaxScore_   = 0.0f;
        frameScoreValid_ = false;

        // The cross-lane comparison (§4.4) compares magnitudes that are, per
        // the invariant above, never more than one hop apart: `other` is
        // handed over only when the opposite lane produced a block in THIS
        // drain iteration, and is nullptr otherwise.
        for (int l = 0; l < lanesToRead; ++l)
            if (spec[(std::size_t) l].magnitudes != nullptr)
            {
                const float* other = (lanesToRead == 2 && spec[(std::size_t) (1 - l)].magnitudes != nullptr)
                                         ? spec[(std::size_t) (1 - l)].magnitudes : nullptr;
                processSpectrumForDetection (l, spec[(std::size_t) l], other, now);
            }

        // --- snapshot publish (A-R2) ---------------------------------
        // Below the detection pass, not above it: the RING RISK score only
        // exists once this frame has been scored, and score, magnitudes and
        // notch list must leave under ONE lock as one instant. Nothing else
        // moved with it -- no new lock, no new thread, and spec[] is still
        // alive here (it dies at the next processLatestBlock, one iteration
        // from now).
        {
            const std::lock_guard<std::mutex> lock (snapshotMutex_);
            // magnitudeCount/laneCount below are set unconditionally even
            // though a lane with spec[l].magnitudes == nullptr skips its
            // copy and so keeps its PREVIOUS bins in latest_.magnitudes[l].
            // That is accepted by design, not an oversight: both rings of a
            // slot are written by the same audio callback with the same
            // sample count (bridge design), so both lanes' Detectors yield a
            // fresh block in the same drain iteration. A lane can only lag
            // the other if its ring dropped samples the other one did not --
            // equal ring capacities and one writer preclude that. So
            // magnitudes[l] is never more than one hop stale here, and there
            // is no need for a per-lane freshness flag in the snapshot.
            for (int l = 0; l < lanesToRead; ++l)
                if (spec[(std::size_t) l].magnitudes != nullptr)
                    std::copy (spec[(std::size_t) l].magnitudes,
                               spec[(std::size_t) l].magnitudes + Detector::kNumBins,
                               latest_.magnitudes[(std::size_t) l].begin());
            latest_.magnitudeCount = (std::uint32_t) Detector::kNumBins;
            latest_.laneCount      = (std::uint32_t) lanesToRead;
            // The operator's own switch, not effectiveLinked(): the panel
            // must show what was ASKED for, so a slot that is forced linked
            // by width or a missing tap still reads back INDEP.
            latest_.linked         = linked_.load (std::memory_order_relaxed);
            latest_.sampleRate     = spec[0].magnitudes != nullptr ? spec[0].sampleRate : spec[1].sampleRate;
            latest_.notches        = notchList;
            latest_.notchCount     = notchCount;
            // RING RISK: the frame just scored, straight from the placement
            // path -- 0 with valid=false when nothing scored this frame.
            latest_.ringRiskScore     = frameMaxScore_;
            latest_.ringRiskValid     = frameScoreValid_;
            latest_.ringRiskThreshold = CandidateScorer::kConfirmScore;
            ++latest_.sequence;
        }
    }

    // 2. Advance the LIVE clock. Wall-clock dt, gated by tap liveness --
    //    NOT by whether THIS poll delivered data (that halves the rate).
    const double nowPolled = clock_.nowMs();
    const double dt        = nowPolled - lastPollMs_;
    lastPollMs_            = nowPolled;

    bool tapAlive = false;
    {
        const std::lock_guard<std::mutex> lock (modelMutex_);
        tapAlive = (nowPolled - lastDataMs_) < kTapSilenceTimeoutMs;
        if (tapAlive)
            liveMs_ += dt;

        // Spec §5.3: soundcheck detects FOR THE DURATION -- nothing clears
        // detectionActive_ after the window, so without this the controller
        // detects forever after a single Soundcheck. The expiry is judged in
        // the SAME live time the countdown reports, immediately after the
        // same advance, so it cannot drift from getSoundcheckRemainingMs().
        // Clearing the deadline here is what makes the disarm happen exactly
        // once: later polls see no deadline and store nothing.
        const double endsAt = soundcheckEndsAtLiveMs_.load (std::memory_order_relaxed);
        if (endsAt > 0.0 && liveMs_ >= endsAt)
        {
            soundcheckEndsAtLiveMs_.store (-1.0, std::memory_order_relaxed);
            detectionActive_.store (false, std::memory_order_relaxed);
        }
    }

    // 3. Release ladder (spec 4.5), replacing 1.1.3's "30 s -> Clear" cliff.

    // --- step 1: FREEZE ----------------------------------------------------
    // Computed and PUBLISHED unconditionally, above the tapAlive gate (M-6).
    // Writing latest_.releaseFrozen only while the tap is alive would leave
    // the flag saying whatever it last said once the tap died -- a GUI or a
    // log reader would then be told "frozen" about a slot that has no audio
    // at all. A dead tap is not a frozen clock; it is no clock.
    //
    // Read the two detector-thread members the snapshot publish above just
    // wrote. snapshotMutex_ is deliberately NOT taken while modelMutex_ is
    // held: model -> snapshot would be a lock order this app has never had,
    // and inventing one for a readout is not a trade worth making (M-5).
    // These members are written and read only on this thread.
    bool  riskValid = frameScoreValid_;
    float riskScore = frameMaxScore_;
    if (ringRiskOverrideForTest_.has_value())
    {
        riskValid = ringRiskOverrideForTest_->first;
        riskScore = ringRiskOverrideForTest_->second;
    }
    // The GUI's RISING band, from ONE shared constant
    // (gui::SpectrumView::kRingRiskRisingFraction aliases this name). An
    // INVALID reading never freezes (invariant 7): detection off must release
    // exactly as 1.1.3 did, or turning detection off would strand every notch.
    const bool frozen = tapAlive
                     && riskValid
                     && riskScore >= kRiskFreezeFraction * CandidateScorer::kConfirmScore;

    // Its own scope, before modelMutex_ is taken anywhere below, so the two
    // mutexes stay un-nested. Q9: no time cap on the freeze, and 1.2.0 draws
    // nothing with this flag -- it exists so a later GUI or the session log
    // can say WHY a notch is not winding back.
    {
        const std::lock_guard<std::mutex> lock (snapshotMutex_);
        latest_.releaseFrozen = frozen;
    }

    //    The ladder itself is only meaningful while audio actually flows (D-06).
    if (tapAlive)
    {
        const std::lock_guard<std::mutex> lock (modelMutex_);
        for (int c = 0; c < kChannels; ++c)
            for (int i = 0; i < kSlots; ++i)
            {
                auto& n = model_[slotOf (c, i)];
                // KD-7: soundcheck notches never release, never deepen, never
                // follow the ceiling. They clear only on an explicit request.
                if (! n.active || n.origin == Origin::Soundcheck)
                    continue;

                // --- live ceiling (spec 4.1) -------------------------------
                // The ceiling is read fresh every tick, so an operator who
                // pulls the depth slider up mid-show sees it take effect.
                //
                // B-1: DETECTOR ONLY, and the guard is load-bearing, not
                // decoration. Q8 / spec 4.1 say the slider must not touch a
                // Preset or Manual notch, and the shipping path proves it
                // matters: tests/test_gui_wiring.cpp adopts a preset notch at
                // -9.0. Under spec v2's quantisation the ceiling for that
                // notch resolved to -6, so `-9 < -6` fired on the very first
                // runOnce() and pulled a preset 3 dB shallower than its file.
                // Q13 removes the quantisation (ceilingDbFor returns -9 and
                // the comparison is false), but the Origin test is what keeps
                // this branch off Preset/Manual whatever the arithmetic does
                // next.
                //
                // Raising the ceiling deepens nothing here, deliberately: the
                // comparison is one-way, so a raised ceiling only buys depth
                // through the reinforce path's deepen branch (spec 5.3).
                if (n.origin == Origin::Detector)
                {
                    const double ceiling = ceilingDbFor (n);

                    // M-B: clamp the MEMORY unconditionally, every tick, even
                    // when depthDB is already shallower than the ceiling and
                    // the Set below will not run. This line is the whole fix.
                    //
                    // The hole it closes: climb to -24 under a -24 slider
                    // (deepestDb -24) -> go quiet, release all the way to -6
                    // (deepestDb untouched, that is the point of it) ->
                    // operator drops the slider to -12. The test below reads
                    // `-6 < -12` = FALSE, so without this line nothing happens
                    // and deepestDb stays -24 -- and the next returning howl
                    // reclamps to -24, 12 dB past the ceiling. That violates
                    // Q1 and spec 4.10 invariant 2, and it is a LOUDER-than-
                    // asked-for outcome on a live PA, which is the one
                    // direction this codebase does not get to be sloppy in.
                    //
                    // Fix round 1 (Important 2): this clamp does NOT by
                    // itself stop a same-tick reclamp from seeing a stale
                    // deepestDb. Within one runOnce, step 1 (detection, which
                    // contains the reclamp branch) runs BEFORE this step 3,
                    // so on the exact tick the slider moves, the reclamp
                    // still sees whatever deepestDb held before this line
                    // ran this tick. What this line guarantees is that
                    // deepestDb is honest for every LATER tick, and for
                    // anything that reads it directly between now and the
                    // next reclamp -- savePreset, the snapshot. The actual
                    // PA-safety guarantee that a reclamp can never land past
                    // the ceiling is the independent
                    // std::max (n.deepestDb, ceilingDbFor (n)) at the
                    // reclamp site itself (below, in the detection pass) --
                    // it must not be removed even if this line's ordering
                    // ever changes.
                    //
                    // max() picks the SHALLOWER of the two (deeper is more
                    // negative). It never deepens deepestDb: a RAISED ceiling
                    // leaves max(deepestDb, ceiling) == deepestDb.
                    n.deepestDb = std::max (n.deepestDb, ceiling);

                    if (n.depthDB < ceiling)
                    {
                        // One ramped step, possibly more than 6 dB, and
                        // possibly landing off-rung (Q13: the ceiling IS the
                        // last rung). Invariant 3 bounds the DEEP direction
                        // only -- shallower is never dangerous.
                        if (pushRetuneLocked (c, i, ceiling, RetuneReason::Ceiling, Author::Detector))
                        {
                            // stageChangedAtMs is stamped inside
                            // pushRetuneLocked (M-1), next to the depth write.
                            n.quietMs = 0.0;   // a depth change restarts the clock
                        }
                        continue;   // one depth change per notch per tick
                    }
                }

                // --- steps 2-4: the quiet clock and the ladder -------------
                // Lane L3b: a ringing slot (the same freeze level) CANCELS a
                // running supervisor release. Only the flag goes: the depth work
                // is lane G's reclamp, and the ordinary ladder resumes from a
                // restarted quiet clock.
                if (frozen && n.supervisorRelease)
                {
                    n.supervisorRelease = false;
                    n.quietMs = 0.0;
                }
                // Lane L3b: an AI hold freezes the quiet clock and NOTHING else.
                // Detection, deepening, reclamp, the ceiling clamp above and the
                // ring-risk freeze are all untouched.
                const bool aiHeld = n.aiHoldUntilLiveMs > liveMs_;
                if (! frozen && ! aiHeld)
                    n.quietMs += dt;

                const double needed = (n.releasedSteps == 0) ? kReleaseFirstMs
                                                             : kReleaseStepMs;
                if (n.quietMs < needed)
                    continue;

                if (n.depthDB < kDepthLadderDb[0])
                {
                    // Up one rung, never two: nextShallowerRungDb returns the
                    // deepest rung strictly shallower than where the notch
                    // stands, so an odd Preset/Manual depth resolves to the
                    // nearest rung above it and nothing is skipped.
                    const double next = nextShallowerRungDb (n.depthDB);
                    if (pushRetuneLocked (c, i, next, RetuneReason::Release,
                                          n.supervisorRelease ? n.releaseAuthor : Author::Detector))
                    {
                        ++n.releasedSteps;
                        n.quietMs = 0.0;   // stageChangedAtMs: see pushRetuneLocked
                    }
                }
                else
                {
                    // Already on the shallowest rung: the notch has nothing
                    // left to give back, so it goes.
                    //
                    // What this bin needed, recorded before the record of it
                    // goes away with the notch (spec 4.6). ONLY on an
                    // AutoRelease: a manual clear, a CLEAR ALL, a width
                    // change, a FALSE verdict or a partial-apply unwind are
                    // all statements that this notch should not have been
                    // there, and remembering a depth from one of those would
                    // re-place it deep on the operator's next howl.
                    // placedBy == Network is attribution carried into the entry (a
                    // notch the network deepened remembers that it did), not policy.
                    //
                    // Lane L3b: a SUPERVISOR release (a human applied an AI
                    // `propose_release`) is the AI judging the notch not worth
                    // keeping: it clears with its own reason and writes NO room
                    // memory, so the next howl at this bin starts from scratch.
                    if (n.supervisorRelease)
                    {
                        pushClearLocked (c, i, ClearReason::SupervisorRelease, n.releaseAuthor);
                    }
                    else
                    {
                        rememberReleaseLocked (c, n.frequency, n.deepestDb, effectiveLinked(),
                                               n.placedBy == Author::Network, n.aiDeepened);
                        pushClearLocked (c, i, ClearReason::AutoRelease, Author::Detector);
                    }
                }
            }
    }

    // 4. Flush whatever the steps above queued.
    flushOutbox();
    flushEventOutbox();
    publishNnStats();   // detector thread: its own counters, cheap no-op when unchanged
}

double NotchController::liveMsForTest() const
{
    const std::lock_guard<std::mutex> lock (modelMutex_);
    return liveMs_;
}

double NotchController::depthDbForTest (int channel, int index) const
{
    const std::lock_guard<std::mutex> lock (modelMutex_);
    return model_[slotOf (std::clamp (channel, 0, kChannels - 1),
                          std::clamp (index, 0, kSlots - 1))].depthDB;
}

double NotchController::deepestDbForTest (int channel, int index) const
{
    const std::lock_guard<std::mutex> lock (modelMutex_);
    return model_[slotOf (std::clamp (channel, 0, kChannels - 1),
                          std::clamp (index, 0, kSlots - 1))].deepestDb;
}

double NotchController::quietMsForTest (int channel, int index) const
{
    const std::lock_guard<std::mutex> lock (modelMutex_);
    return model_[slotOf (std::clamp (channel, 0, kChannels - 1),
                          std::clamp (index, 0, kSlots - 1))].quietMs;
}

bool NotchController::activeForTest (int channel, int index) const
{
    // B-3: the FLAG. pushClearLocked lowers `active` and leaves
    // frequency/Q/depthDB standing -- the Clear event reads n.depthDB -- so
    // `depthDB < 0` is true for every slot that has ever held a notch.
    const std::lock_guard<std::mutex> lock (modelMutex_);
    return model_[slotOf (std::clamp (channel, 0, kChannels - 1),
                          std::clamp (index, 0, kSlots - 1))].active;
}

bool NotchController::retuneForTest (int channel, int index, double newDepthDb,
                                     RetuneReason reason)
{
    if (channel < 0 || channel >= kChannels || index < 0 || index >= kSlots)
        return false;
    const std::lock_guard<std::mutex> lock (modelMutex_);
    return pushRetuneLocked (channel, index, newDepthDb, reason, Author::Detector);
}

// Fix-round 1 (review finding "Important 1"): ceilingDbFor and the rest of
// ModelNotch's ladder state had no accessor and no test.
double NotchController::ceilingDbForTest (int channel, int index) const
{
    const std::lock_guard<std::mutex> lock (modelMutex_);
    return ceilingDbFor (model_[slotOf (std::clamp (channel, 0, kChannels - 1),
                                        std::clamp (index, 0, kSlots - 1))]);
}

double NotchController::rawCeilingDbForTest (int channel, int index) const
{
    const std::lock_guard<std::mutex> lock (modelMutex_);
    return model_[slotOf (std::clamp (channel, 0, kChannels - 1),
                          std::clamp (index, 0, kSlots - 1))].ceilingDb;
}

int NotchController::releasedStepsForTest (int channel, int index) const
{
    const std::lock_guard<std::mutex> lock (modelMutex_);
    return model_[slotOf (std::clamp (channel, 0, kChannels - 1),
                          std::clamp (index, 0, kSlots - 1))].releasedSteps;
}

double NotchController::stageChangedAtMsForTest (int channel, int index) const
{
    const std::lock_guard<std::mutex> lock (modelMutex_);
    return model_[slotOf (std::clamp (channel, 0, kChannels - 1),
                          std::clamp (index, 0, kSlots - 1))].stageChangedAtMs;
}

void NotchController::setRingRiskOverrideForTest (std::optional<std::pair<bool, float>> override)
{
    // Detector-thread state, written from the test thread with the detector
    // STOPPED -- same precondition as setWidth() and setEventSink().
    ringRiskOverrideForTest_ = override;
}

void NotchController::setDetectionActive (bool active)
{
    detectionActive_.store (active, std::memory_order_relaxed);
}

// --- Detection tuning (brief 2026-08-24). Message thread; atomics relaxed. --

void NotchController::setRiseReferenceMs (double ms)
{
    for (auto& l : lanes_)
        l.scorer.setRiseReferenceMs (ms);
}

double NotchController::getRiseReferenceMs() const
{
    return lanes_[0].scorer.getRiseReferenceMs();
}

double NotchController::getRiseReferenceMs (int lane) const
{
    return lanes_[(std::size_t) std::clamp (lane, 0, kChannels - 1)].scorer.getRiseReferenceMs();
}

void NotchController::setPersistenceBlocks (int blocks)
{
    persistenceBlocks_.store (std::clamp (blocks, kMinPersistenceBlocks, kMaxPersistenceBlocks),
                              std::memory_order_relaxed);
}

int NotchController::getPersistenceBlocks() const
{
    return persistenceBlocks_.load (std::memory_order_relaxed);
}

void NotchController::setNotchDefaults (double q, double depthDb)
{
    // Same floors as the UI combos, widened slightly: a Q of 8 is the lowest
    // musically usable notch width here and -24 dB is deep enough to kill any
    // howl; beyond either end a preset or future panel could only do harm.
    notchQ_.store      (std::clamp (q, kMinNotchQ, kMaxNotchQ), std::memory_order_relaxed);
    notchDepthDb_.store(std::clamp (depthDb, -24.0, -6.0), std::memory_order_relaxed);
}

double NotchController::getNotchQ() const
{
    return notchQ_.load (std::memory_order_relaxed);
}

double NotchController::getNotchDepthDb() const
{
    return notchDepthDb_.load (std::memory_order_relaxed);
}

void NotchController::setPeakinessThreshold (float t)
{
    for (auto& l : lanes_)
    {
        l.analyzer.setThreshold (t);   // clamped in PeakinessAnalyzer
        l.scorer.setPeakinessThreshold (t);   // same clamp; review I3
    }
}

float NotchController::getPeakinessThreshold() const
{
    return lanes_[0].analyzer.getThreshold();
}

float NotchController::getPeakinessThreshold (int lane) const
{
    return lanes_[(std::size_t) std::clamp (lane, 0, kChannels - 1)].analyzer.getThreshold();
}

void NotchController::startSoundcheck()
{
    const std::lock_guard<std::mutex> lock (modelMutex_);
    soundcheckEndsAtLiveMs_.store (liveMs_ + kSoundcheckDurationMs,
                                   std::memory_order_relaxed);
    detectionActive_.store (true, std::memory_order_relaxed);
}

// soundcheckEndsAtLiveMs_ is atomic<double> but is ALWAYS read under
// modelMutex_ together with liveMs_ -- the atomic is belt-and-braces only;
// the mutex is what actually keeps the pair consistent.
double NotchController::remainingSoundcheckMs() const
{
    const std::lock_guard<std::mutex> lock (modelMutex_);
    const double end = soundcheckEndsAtLiveMs_.load (std::memory_order_relaxed);
    if (! (end > 0.0))
        return 0.0;
    return std::max (0.0, end - liveMs_);
}

bool NotchController::soundcheckActive() const
{
    return remainingSoundcheckMs() > 0.0;
}

double NotchController::getSoundcheckRemainingMs() const
{
    return remainingSoundcheckMs();
}

void NotchController::setLaneAsymmetryBonus (float b)
{
    laneAsymmetryBonus_.store (std::clamp (b, kMinLaneAsymmetryBonus, kMaxLaneAsymmetryBonus),
                               std::memory_order_relaxed);
}

float NotchController::getLaneAsymmetryBonus() const
{
    return laneAsymmetryBonus_.load (std::memory_order_relaxed);
}

// Design §4.4. Neutral (1.0) whenever the comparison is not meaningful: no
// opposite-lane block this iteration, a bonus of exactly 1.0 (the default --
// no arithmetic, no rounding), or a bin too close to either end for
// peakinessAt to build a full annulus. The 0.5x margin says the other lane
// must be MARKEDLY flatter, not merely lower -- stereo programme material
// differs between lanes by a few dB all the time.
float NotchController::asymmetryMultiplier (const float* mine, const float* other, int bin, float bonus)
{
    if (other == nullptr || ! (bonus > 1.0f))
        return 1.0f;
    if (bin < PeakinessAnalyzer::kNeighbourOuterRadius
        || bin >= Detector::kNumBins - PeakinessAnalyzer::kNeighbourOuterRadius)
        return 1.0f;
    const float minePk  = PeakinessAnalyzer::peakinessAt (mine,  Detector::kNumBins, bin);
    const float otherPk = PeakinessAnalyzer::peakinessAt (other, Detector::kNumBins, bin);
    return (otherPk < 0.5f * minePk) ? bonus : 1.0f;
}

int NotchController::firstFreeIndexLocked (int lane) const
{
    for (int i = 0; i < kSlots; ++i)
        if (! model_[slotOf (lane, i)].active)
            return i;
    return -1;
}

int NotchController::firstFreeIndexAllLanesLocked() const
{
    for (int i = 0; i < kSlots; ++i)
    {
        bool free = true;
        for (int c = 0; c < width_; ++c)
            free = free && ! model_[slotOf (c, i)].active;
        if (free)
            return i;
    }
    return -1;
}

// The one place a confirmed candidate becomes notches. INDEP touches `lane`
// alone; LINKED takes one index free on every driven lane and writes them all.
void NotchController::placeConfirmed (int lane, const PeakinessAnalyzer::Candidate& cand, bool linkedNow,
                                      const PlacementContext& pc)
{
    // soundcheckActive() takes modelMutex_ itself, so it is asked BEFORE the
    // lock below -- never underneath it.
    const Origin origin  = soundcheckActive() ? Origin::Soundcheck : Origin::Detector;
    const double q       = notchQ_.load (std::memory_order_relaxed);
    // Lane G (spec 4.3, Q1): the depth default is now the CEILING, not the
    // depth. A notch is placed as SHALLOW as the policy allows and earns the
    // rest from the reinforce loop, so a room that only needs 6 dB keeps the
    // 12 dB of tone 1.1.3 threw away. Q13: the ceiling need not be a multiple
    // of 6 and is itself the deepest rung -- presets/Music.json ships -10.
    const double ceiling = notchDepthDb_.load (std::memory_order_relaxed);

    int index = -1, firstLane = lane, lastLane = lane;
    double remembered = std::numeric_limits<double>::quiet_NaN();
    bool rememberedFromNetwork = false;
    bool rememberedFromAi = false;   // F3
    {
        const std::lock_guard<std::mutex> lock (modelMutex_);
        if (linkedNow) { index = firstFreeIndexAllLanesLocked(); firstLane = 0; lastLane = width_ - 1; }
        else           { index = firstFreeIndexLocked (lane); }
        // Room memory (spec 4.6), looked up ONLY when a placement is actually
        // going to happen AND could use the answer: the entry is CONSUMED by
        // the lookup. Spending it on a placement that then bails on a full
        // chain would lose the room's history for nothing -- and so would
        // spending it on a Soundcheck placement, whose depth is the slider and
        // nothing else (KD-7, the override at the end of the depth choice
        // below). Consuming an entry there would silently throw the room's
        // history away and leave the next DETECTOR howl at that bin crawling
        // up from -6.
        if (index >= 0 && origin != Origin::Soundcheck)
            remembered = takeRememberedDepthLocked (lane, cand.frequencyHz,
                                                    pc.sampleRate / (double) Detector::kFftSize,
                                                    linkedNow, &rememberedFromNetwork, &rememberedFromAi);
    }
    if (index < 0)
        return;   // chain full on the lanes concerned: same outcome as today

    NotchEvent scored;
    scored.hasScore = true;
    scored.confirmedLane = lane;
    scored.score = pc.finalScore; scored.peakiness = pc.breakdown.rawPeakiness;
    scored.pNorm = pc.breakdown.pNorm; scored.rise = pc.breakdown.rNorm;
    scored.novelty = pc.breakdown.mNorm; scored.penalty = pc.breakdown.penalty;
    scored.riseRatio = pc.breakdown.riseRatio;   // B-5: the RAW ratio, not rNorm
    scored.asymmetry = pc.asymmetry; scored.persistNeeded = pc.persistNeeded; scored.thr = pc.thr;
    if (pc.other != nullptr && cand.bin >= 0 && cand.bin < Detector::kNumBins)
    {
        // Lane C0: this lane over the other lane at the notch bin; the same
        // 1e-12 floor the scorer uses for its reference division.
        scored.hasLrRatio = true;
        scored.lrRatio = pc.now[cand.bin] / std::max (pc.other[cand.bin], 1.0e-12f);
    }
    // Lane C1b (shadow): detector placements only. No lock held (modelMutex_ was
    // released above). `scored` is a local, so the score reaches the session log
    // through the event. Lane C2: this call now sits ABOVE the depth choice, because
    // step 2b below may read the score; the call itself, its inputs and its place
    // relative to the index lookup (it still runs only for a placement that will
    // happen) are unchanged.
    if (classifier_ != nullptr && shadowScoringEnabled_.load (std::memory_order_relaxed)
        && origin == Origin::Detector
        && cand.bin >= 0 && cand.bin < Detector::kNumBins)
    {
        CandidateClassifier::RawInput in;
        in.hz = (float) cand.frequencyHz; in.peakiness = scored.peakiness; in.pNorm = scored.pNorm;
        in.rNorm = scored.rise; in.riseRatio = scored.riseRatio; in.mNorm = scored.novelty;
        in.penalty = scored.penalty;
        in.hasOtherLane = scored.hasLrRatio;
        in.lrRatio = scored.hasLrRatio ? scored.lrRatio : 0.0f;
        for (int k = 0; k < kCandidateNearBins; ++k)
        {
            const int b = cand.bin + k - kCandidateNearBins / 2;
            in.nearMags[(std::size_t) k] = (b >= 0 && b < Detector::kNumBins) ? pc.now[b] : 0.0f;
        }
        if (const auto s = shadowScore (in))
        {
            scored.hasNnScore = true;
            scored.nnScore = *s;
        }
    }

    // --- the depth choice (spec 4.3). It lives BELOW the index lookup so that
    // Task 8's step 3 can read the room memory the lookup above provides.
    double depthDb = kDepthLadderDb[0];                       // step 1: -6
    if (pc.breakdown.riseRatio >= kSteepRiseRatio)            // step 2: +6 dB or more
        depthDb = kDepthLadderDb[1];                          //         over the rise
                                                              //         window -> -12
    // step 2b (lane C2, K1 -- docs/superpowers/specs/2026-11-09-ai-drive-design.md
    // section 4): a trained network with `assist` authority that is SURE this is a
    // real howl may start the notch on the second rung. It only ever lowers the
    // starting depth of a notch the detector already decided to place: the set of
    // notches, the index, the frequency and the Q do not change; it never vetoes;
    // it is never asked below kConfirmScore (there are no labels there); the
    // ceiling below still clamps it; and the Soundcheck override stays last.
    // `networkThr` is the one AI value the detector path reads (-1 = disarmed).
    const double depthBeforeBoost = depthDb;
    const float networkThr = networkAssistThreshold_.load (std::memory_order_relaxed);
    const bool networkMayBoost = networkThr >= 0.0f && origin == Origin::Detector
                                 && scored.hasNnScore && scored.nnScore >= networkThr
                                 && pc.finalScore >= CandidateScorer::kConfirmScore;
    if (networkMayBoost)
        depthDb = std::min (depthDb, kDepthLadderDb[1]);
    // step 3 (spec 4.6): this bin howled before, recently, and we know what it
    // took. Skip the crawl. Nowhere else: this is the ONE place a remembered
    // depth may enter a placement.
    //
    // Q14 (owner ruling 2026-09-07,
    // docs/superpowers/decisions/2026-09-06-lane-g-gain-aware-notch.md): the
    // memory may only ever DEEPEN a placement, never shallow it. min() picks
    // the deeper of the two because deeper is more negative. An entry records
    // what the bin needed last time -- and "last time" includes a notch that
    // never had to dig: a -6 that never reinforced, or an operator's Manual -3
    // left to age out. Assigning `remembered` outright would let such an entry
    // CLAMP the next placement to -3 and undercut the -12 the steep-rise
    // branch asked for, on a howl already loud enough to have triggered it --
    // i.e. the memory would make the app quieter-acting at exactly the bin it
    // was added to protect. Steps 1-2 stay the floor; the memory only lowers.
    const auto afterMemory = [&] (double d)
    {
        return std::isnan (remembered) ? d : std::min (d, remembered);
    };
    depthDb = afterMemory (depthDb);

    // step 4: never deeper than the ceiling, which under Q13 IS the deepest
    // rung. max() picks the SHALLOWER of the two because deeper is more
    // negative: ceiling -10 turns a steep-rise -12 into -10.
    //
    // This is also the ONLY thing done to a remembered depth on read (m-8): an
    // entry may legitimately hold an off-rung value -- a Manual -9 that
    // auto-released -- and max() clamps it to the CURRENT ceiling without any
    // rung quantisation. Snapping it to a rung would either throw away depth
    // the room needed (-9 -> -6) or place DEEPER than the notch ever ran
    // (-9 -> -12), which invariant 2 forbids.
    depthDb = std::max (depthDb, ceiling);

    // Lane C2: did the network actually change the outcome? Same steps 3-4 on
    // the depth WITHOUT step 2b. Only a strictly deeper result counts as a
    // boost: a memory entry or a ceiling that already put the notch there
    // leaves it the detector's own placement, attributed to the detector.
    const bool networkBoosted = networkMayBoost
                                && depthDb < std::max (afterMemory (depthBeforeBoost), ceiling);
    // Review fix (attribution only): the memory entry that deepened this placement
    // was itself earned by a network-deepened notch. Nothing about the depth
    // changes; the Set is stamped so logstats / copilot / dataset do not read the
    // network's depth as detector evidence. Not when the network deepened it just
    // now (that is "depth"), and never for Soundcheck (no memory there).
    const bool networkFromMemory = ! networkBoosted && rememberedFromNetwork
                                   && origin == Origin::Detector && ! std::isnan (remembered)
                                   && depthDb < std::max (depthBeforeBoost, ceiling);

    // F3 (attribution only): the same test as networkFromMemory, for a memory entry an AI apply earned.
    // Independent of the nn_assist pair: both may be true. The depth is untouched.
    const bool aiFromMemory = rememberedFromAi
                              && origin == Origin::Detector && ! std::isnan (remembered)
                              && depthDb < std::max (depthBeforeBoost, ceiling);

    // KD-7, and this line STAYS LAST: soundcheck has no ladder and no room
    // memory. Those notches never deepen, never release and never reclamp, so
    // starting them shallow -- or letting a remembered depth decide for them --
    // would leave a howl the operator explicitly asked to lock permanently
    // under-cut. Dropping this line reds SoundcheckPlacesAtTheFullSliderDepth
    // and SoundcheckNotchesNeverDeepen. Its POSITION is now load-bearing too:
    // step 3 above can hand back any remembered depth, including one deeper or
    // shallower than the ceiling, and only running this assignment after it
    // guarantees a Soundcheck notch is placed at the slider and nowhere else.
    if (origin == Origin::Soundcheck)
        depthDb = ceiling;

    // Lane D (data loop): the one allocation per placed notch, on the
    // detector thread (plan A-4). Shared by the lane-0 and lane-1 Set events
    // of a LINKED placement -- never allocated twice for one confirm.
    // pc.breakdown.refFrame points into the scorer's history_ and is only
    // guaranteed valid until la.scorer.commitBlock() runs; that call happens
    // AFTER the whole candidate loop in processSpectrumForDetection(), i.e.
    // after this placeConfirmed() returns, so copying it here is safe.
    auto ctx = std::make_shared<SpectralContext>();
    ctx->binHz = pc.sampleRate / (double) Detector::kFftSize;
    std::copy_n (pc.now, Detector::kNumBins, ctx->now.begin());
    if (pc.breakdown.refFrame != nullptr)
    {
        ctx->hasRef = true;
        ctx->refAgeMs = pc.breakdown.refAgeMs;
        std::copy_n (pc.breakdown.refFrame, Detector::kNumBins, ctx->ref.begin());
    }
    if (pc.other != nullptr)
    {
        ctx->hasOther = true;
        std::copy_n (pc.other, Detector::kNumBins, ctx->other.begin());
    }

    scored.ctx = ctx;
    scored.nnAssistDepth = networkBoosted;   // Soundcheck: networkMayBoost is false by origin
    scored.nnAssistMemory = networkFromMemory;
    scored.aiAssist = aiFromMemory;

    int applied = 0;
    for (int l = firstLane; l <= lastLane; ++l)
        if (setNotchImpl (l, index, cand.frequencyHz, q, depthDb, origin,
                          (networkBoosted || networkFromMemory) ? Author::Network : Author::Detector, &scored))
            ++applied;

    // Review finding (round 1, corrected in round 2): under LINKED, lane 0 and
    // lane 1 keep independent persistence counters per bin (§4.3 --
    // persistence is still counted per (lane, bin)). runOnce() drains lane 0
    // then lane 1 within the SAME iteration, so if a howl sits on BOTH lanes
    // their counters can both cross the confirm threshold before either
    // placement lands: lane 0's call sets index i on both lanes, then lane
    // 1's call -- unaware the pair is already placed -- sets index i+1 on
    // both lanes too. That is two notches for one frequency, double the cut
    // 1.0.4 never produced (it only ever analysed one lane), and a chain that
    // fills twice as fast.
    //
    // TWO mechanisms below, and they are complementary rather than redundant:
    //
    //   * the STAMP stops a lane processed AFTER this one in this same
    //     iteration. Zeroing that lane's counter cannot do that job: with
    //     persistenceBlocks == 1 -- operator-selectable from the DETECTION
    //     panel and what the AGGRESSIVE preset ships -- its very next ++ takes
    //     the counter 0 -> 1 >= 1 and it confirms anyway, in this same drain.
    //     processSpectrumForDetection() reads the stamp and skips the bin.
    //   * the RESET stops a lane processed BEFORE this one, whose streak for
    //     this bin is now stale. The stamp expires with the iteration, so it
    //     is never consulted on that lane's behalf; only zeroing its counter
    //     costs it the requiredBlocks it must now re-earn.
    //
    // Both cover bin-1..bin+1 (bounds-checked). A howl straddling two bins can
    // confirm on bin b on one lane and bin b+1 on the other, and one placed
    // pair should answer that whole neighbourhood: at 48 kHz / 2048 a bin is
    // 23.4 Hz, narrower than the notch just placed (Q 30 at 1 kHz is ~33 Hz
    // wide), so no second howl the analyser could actually tell apart is being
    // suppressed.
    //
    // lanes_[].persistence, linkedPlacedAt_ and drainIteration_ are all
    // detector-thread-only state (runOnce is never called concurrently from
    // two threads), so none of this needs a lock.
    if (linkedNow && applied > 0)
    {
        const int firstBin = std::max (0, cand.bin - 1);
        const int lastBin  = std::min (Detector::kNumBins - 1, cand.bin + 1);
        for (int b = firstBin; b <= lastBin; ++b)
        {
            linkedPlacedAt_[(std::size_t) b] = drainIteration_;
            for (int l = 0; l < width_; ++l)
                if (l != lane)
                    lanes_[(std::size_t) l].persistence[(std::size_t) b] = 0;
        }
    }

    // Partial-failure analysis, unchanged from 1.0.4: setNotch validates only
    // index bounds + params + sample rate, identical across lanes, so a
    // partial application has no realistic trigger. If it ever happens,
    // unwind rather than leave one lane unprotected while the GUI claims
    // protection.
    const int wanted = lastLane - firstLane + 1;
    if (applied != wanted && applied > 0)
        for (int l = firstLane; l <= lastLane; ++l)
            clearNotchAs (l, index, ClearReason::PartialApplyUnwind, Author::Detector);

    // One light line per detection event -- per PLACED notch, not per frame.
    // Logged outside every lock: juce::Logger is not a place to hold one.
    juce::Logger::writeToLog (
        "[detect] slot=" + juce::String (slotId_)
        + " lane=" + (linkedNow ? juce::String ("LR") : juce::String (lane == 0 ? "L" : "R"))
        + " idx=" + juce::String (index)
        + " freq=" + juce::String ((int) std::lround (cand.frequencyHz))
        + " Q=" + juce::String (q, 1) + " depth=" + juce::String (depthDb, 1)
        + " rise=" + juce::String ((int) std::lround (lanes_[(std::size_t) lane].scorer.getRiseReferenceMs())));
}

void NotchController::processSpectrumForDetection (int lane, const Detector::Spectrum& block,
                                                   const float* otherLaneMagnitudes,
                                                   double blockNowMs)
{
    if (! detectionActive_.load (std::memory_order_relaxed))
        return;

    auto& la = lanes_[(std::size_t) lane];
    // Read ONCE: a setLinked() landing mid-block must not have this frame
    // place with one policy and feed auto-release with the other.
    const bool linkedNow = effectiveLinked();

    // Real gap since the previous DRAINED block; the first block has no
    // predecessor and passes 0 (the EMA deliberately skips zero-dt updates).
    const double rawDt     = blockNowMs - la.previousBlockNowMs;
    const double elapsedMs = (la.previousBlockNowMs > 0.0 && rawDt > 0.0) ? rawDt : 0.0;
    la.previousBlockNowMs  = blockNowMs;

    la.scorer.beginBlock (block.sampleRate);

    // RING RISK validity (A-R4), taken BEFORE this frame is committed: a
    // scorer with no committed frame SINCE THE LAST RESET takes the "no
    // history at all -> rNorm 1" branch, or compares against magnitudes from
    // a rate/width this lane no longer runs at, so whatever it returns is not
    // a measurement of the room now. OR across the lanes analysed this
    // iteration -- one readout per slot.
    frameScoreValid_ = frameScoreValid_ || la.blocksSinceReset > 0;

    // Feed auto-release FIRST so a still-ringing locked notch stays fed by the
    // same frame the scorer looks at (spec 5.2 step 7).
    //
    // Which lanes a frame may reinforce is the placement policy read back:
    // INDEP feeds only the lane this spectrum came from (design §4.3 -- a
    // lane's notch is fed by "the spectrum of that same lane"); LINKED feeds
    // the whole pair from either lane, so a linked pair releases together.
    {
        const std::lock_guard<std::mutex> lock (modelMutex_);
        const double binWidthHz = block.sampleRate / (double) Detector::kFftSize;
        for (int c = 0; c < kChannels; ++c)
        {
            if (! linkedNow && c != lane)
                continue;
            for (int i = 0; i < kSlots; ++i)
            {
                auto& n = model_[slotOf (c, i)];
                if (! n.active || n.origin == Origin::Soundcheck)
                    continue;
                const int bin = (int) std::lround (n.frequency / binWidthHz);
                if (bin < 0 || bin >= Detector::kNumBins)
                    continue;
                // Same live threshold analyse() used to accept candidates --
                // a notch re-tested against a stale default would disagree
                // with the panel about whether it is still reinforced.
                if (PeakinessAnalyzer::peakinessAt (block.magnitudes,
                                                    Detector::kNumBins, bin)
                        > la.analyzer.getThreshold())
                {
                    n.lastDetectedMs = liveMs_;
                    // Lane G: the bin is loud again, so the release clock's
                    // banked quiet time is spent, not merely paused.
                    n.quietMs        = 0.0;
                    // Lane L3b: and a bin that is loud again is not "judged false":
                    // a running supervisor release is cancelled (the flag only;
                    // the reclamp below does the depth work).
                    n.supervisorRelease = false;

                    if (n.releasedSteps > 0)
                    {
                        // RECLAMP (spec 4.4, Q3). No 300 ms gate: the ladder
                        // had already PROVEN this bin needs deepestDb, and a
                        // howl coming back is the emergency the whole feature
                        // exists for. One step, ramped over kRampMs like every
                        // other depth change -- it may be more than 6 dB, and
                        // that is deliberate (invariant 3 bounds the DEEP
                        // direction per step; this is a return to a depth this
                        // notch already ran at).
                        //
                        // M-B: the target is CLAMPED to the live ceiling. The
                        // ceiling is read fresh every tick, and the operator
                        // may have pulled the slider up while this notch was
                        // releasing -- the ceiling branch of the release
                        // ladder cannot have caught that, because a notch
                        // sitting SHALLOWER than the new ceiling never enters
                        // it. Without the max() a notch that climbed to -24,
                        // released to -6 under a slider then dropped to -12
                        // would reclamp to -24: 12 dB past the ceiling,
                        // violating Q1 and spec 4.10 invariant 2. max() picks
                        // the SHALLOWER value. For Preset/Manual,
                        // ceilingDbFor(n) IS their own depth, which equals
                        // deepestDb, so this is identity.
                        //
                        // Fix round 1 (Important 2, mirror of the step-3
                        // comment at the ceiling clamp above): THIS max() is
                        // the actual PA-safety guarantee, not the step-3
                        // clamp. Step 1 (here) runs before step 3 within one
                        // runOnce, so on the tick the slider moves, deepestDb
                        // may still be stale when this line reads it -- this
                        // independent clamp is what keeps the reclamp target
                        // from ever landing past the live ceiling regardless.
                        const double target = std::max (n.deepestDb, ceilingDbFor (n));
                        // Task 7 review, edge (a): the operator may have set
                        // the slider to EXACTLY the rung the ladder wound this
                        // notch back to. The release ladder's per-tick ceiling
                        // clamp then pulled deepestDb down to that same value,
                        // so `target` is the depth ALREADY RUNNING. Sending it
                        // would restart Biquad's 10 ms ramp on a live PA for a
                        // depth change of zero. Short-circuit: the push is
                        // skipped, the bookkeeping below is NOT -- the notch is
                        // reclamped, it simply had nowhere to go, and leaving
                        // releasedSteps standing would make its next release
                        // come after 10 s instead of 30.
                        if (target == n.depthDB
                            || pushRetuneLocked (c, i, target, RetuneReason::Reclamp, Author::Detector))
                        {
                            // Keep the memory and the depth in step: when the
                            // ceiling did not bind, target == deepestDb and
                            // this is a no-op; when it did, the notch must not
                            // go on remembering a rung it is no longer allowed
                            // to stand on. The release ladder's per-tick clamp
                            // says the same thing from the other side.
                            n.deepestDb     = target;
                            n.releasedSteps = 0;
                            // The ONE stamp that stays outside pushRetuneLocked
                            // (M-1). This branch is also entered on the
                            // short-circuit above -- target == depthDB, nothing
                            // pushed -- and that path must still re-arm the
                            // DEEPEN gate: the notch WAS reclamped, it merely
                            // had nowhere to go. In the pushing path this is a
                            // no-op, pushRetuneLocked has already written the
                            // same liveMs_.
                            n.stageChangedAtMs = liveMs_;
                        }
                    }
                    else if (n.origin == Origin::Detector)
                    {
                        // DEEPEN (spec 4.4). Only Detector notches climb:
                        // Preset/Manual said what they wanted (Q8) and
                        // Soundcheck is already excluded above (KD-7).
                        //
                        // M-9, and it is a CONSEQUENCE of Q2, not a bug: the
                        // test that decides "deepen" is the same test that
                        // decides "still howling", run on the spectrum AFTER
                        // the notch. So the ladder stops at the first rung
                        // that quiets the bin and may never reach the
                        // ceiling. That is the point -- depth by need.
                        //
                        // M-3: no headless test can SEE that, because the
                        // fixture feeds the analyser the un-notched tone. It
                        // is a rig claim; the tester notes carry it.
                        //
                        // Q13: the ceiling IS the last rung, and it need not
                        // be a multiple of 6 -- presets/Music.json ships -10,
                        // so this loop's final step there is 4 dB, not 6.
                        const double ceiling = ceilingDbFor (n);
                        if (n.depthDB > ceiling
                            && (liveMs_ - n.stageChangedAtMs) >= kDeepenAfterMs)
                        {
                            // nextDeeperRungDb caps at the ceiling itself, so
                            // the step can never overshoot it.
                            //
                            // Fix-round 1 (M-1): the header contract on
                            // nextDeeperRungDb asks callers to COMPARE the
                            // result against currentDb before sending -- AT
                            // the ceiling it returns currentDb unchanged, and
                            // past the ceiling it can return something
                            // SHALLOWER. The `n.depthDB > ceiling` guard above
                            // already excludes both cases mathematically, but
                            // this makes the contract explicit rather than
                            // relying on that guard alone to keep holding.
                            const double next = nextDeeperRungDb (n.depthDB, ceiling);
                            if (next < n.depthDB
                                && pushRetuneLocked (c, i, next, RetuneReason::Deepen, Author::Detector))
                            {
                                // stageChangedAtMs: see pushRetuneLocked (M-1).
                                // It is what re-arms the 300 ms gate above, so
                                // a rung climbed here cannot be followed by
                                // another until the gate reopens.
                                n.deepestDb = next;
                            }
                        }
                    }
                }
            }
        }
    }

    // Locked fundamentals for the harmonic penalty (KD-3). Same lane rule as
    // the reinforcement loop above: under INDEP the lanes hold different
    // notches, and lane 1's fundamental has no business halving a lane-0
    // candidate's score (design §4.3). Under LINKED the two lists are
    // identical anyway, so 1.0.4's behaviour is preserved exactly.
    // Stack array, not a std::vector: this runs per lane per block (~190 Hz)
    // on the detector thread and the old vector allocated every time.
    // kTotalSlots is the hard upper bound on active notches.
    std::array<double, (std::size_t) kTotalSlots> locked {};
    std::size_t lockedCount = 0;
    {
        const std::lock_guard<std::mutex> lock (modelMutex_);
        for (int c = 0; c < kChannels; ++c)
        {
            if (! linkedNow && c != lane)
                continue;
            for (int i = 0; i < kSlots; ++i)
                if (model_[slotOf (c, i)].active)
                    locked[lockedCount++] = model_[slotOf (c, i)].frequency;
        }
    }

    const auto result = la.analyzer.analyse (block);
    for (std::size_t i = 0; i < result.count && i < (std::size_t) Detector::kNumBins; ++i)
    {
        const auto& cand = result.candidates[i];
        const int  bin  = cand.bin;

        // A LINKED pair placed THIS drain iteration -- by the other lane, or
        // by an earlier candidate of this same block -- already covers this
        // bin and its two neighbours on every driven lane. Confirming again
        // would stack a second pair at the next free index for one howl (see
        // placeConfirmed's note). The streak dies with it: the bin has been
        // answered, so what it accumulated is spent. Consulted only under
        // LINK -- INDEP never places on a lane it did not confirm on, so it
        // has no pair to double up on and its behaviour is untouched.
        if (linkedNow && linkedPlacedAt_[(std::size_t) bin] == drainIteration_)
        {
            la.persistence[(std::size_t) bin] = 0;
            continue;
        }

        const auto breakdown = la.scorer.scoreCandidateDetailed (
            cand, block.magnitudes,
            { locked.data(), lockedCount });
        // Design §4.4: neutral at the default bonus of 1.0.
        const float asym = asymmetryMultiplier (block.magnitudes, otherLaneMagnitudes, cand.bin,
                                                laneAsymmetryBonus_.load (std::memory_order_relaxed));
        const float score = breakdown.score * asym;

        // RING RISK readout (A-R1/A-R8): the highest of exactly these numbers
        // over every candidate of every lane of the slot, recorded before the
        // confirm test so the readout cannot disagree with the decision. Read
        // only -- nothing below this line looks at it.
        frameMaxScore_ = std::max (frameMaxScore_, score);

        // Lane C0: set only where placeConfirmed() is actually called below.
        bool placedThisBlock = false;

        // score and kConfirmScore are both the 0..1 PRODUCT of the scorer's
        // normalised axes (not peakiness, which is an unbounded ratio).
        if (score > CandidateScorer::kConfirmScore)
        {
            const std::uint32_t requiredBlocks =
                (std::uint32_t) persistenceBlocks_.load (std::memory_order_relaxed);
            if (++la.persistence[(std::size_t) bin] >= requiredBlocks)
            {
                la.persistence[(std::size_t) bin] = 0;

                // KD-5: automatic notch params are runtime defaults set from
                // the DETECTION panel. Which LANES and which INDEX the notch
                // lands on is now the placement policy's business (§4.3);
                // persistence is still counted per (lane, bin), so under LINK
                // a confirm on either lane is enough for the pair.
                PlacementContext pc;
                pc.now = block.magnitudes; pc.other = otherLaneMagnitudes;
                pc.breakdown = breakdown; pc.finalScore = score; pc.asymmetry = asym;
                pc.persistNeeded = (int) requiredBlocks;
                pc.thr = la.analyzer.getThreshold();
                pc.sampleRate = block.sampleRate;
                placeConfirmed (lane, cand, linkedNow, pc);
                placedThisBlock = true;
            }
        }
        else
        {
            // Any non-confirming block resets that bin's streak.
            la.persistence[(std::size_t) bin] = 0;
        }

        // Lane C0 (candidate feature log): a READ-ONLY tap placed after the
        // decision above. It touches no persistence counter, no model, no
        // command. score >= kCandidateLogScore (0.35) and kConfirmScore (0.7)
        // are the same 0..1 product scale.
        if (! placedThisBlock && score >= kCandidateLogScore)
            maybeLogCandidate (lane, cand, breakdown, score, asym,
                               (int) la.persistence[(std::size_t) bin],
                               persistenceBlocks_.load (std::memory_order_relaxed),
                               la.analyzer.getThreshold(),
                               block.magnitudes, otherLaneMagnitudes, blockNowMs);
    }

    la.scorer.commitBlock (block.magnitudes, elapsedMs);
    // Counted next to the commit it counts (A-R4). Saturates instead of
    // wrapping -- see the member's comment.
    if (la.blocksSinceReset < std::numeric_limits<std::uint32_t>::max())
        ++la.blocksSinceReset;
}

void NotchController::copySnapshot (SnapshotBuffer& destOwnedByCaller) const
{
    const std::lock_guard<std::mutex> lock (snapshotMutex_);
    destOwnedByCaller = latest_;
}

std::uint64_t NotchController::retryCount() const
{
    return retryCount_.load (std::memory_order_relaxed);
}

void NotchController::setSampleRate (double sampleRate)
{
    for (auto& l : lanes_)
    {
        l.detector.setSampleRate (sampleRate);
        // Review 2026-11-09 MEDIUM-2: the analysis window still holds up to
        // 2048 samples captured at the OLD rate; without this the first hops
        // after a switch are transformed with the new bin->Hz map (8.8 % off
        // for 44.1 -> 48 kHz, ~32 ms) and, with AGGRESSIVE persistence, one
        // block can place a notch on a frequency that never rang. Thread is
        // stopped here (setWidth() contract), so the zeroing cannot race.
        l.detector.reset();
        // A-R4 reset boundary. The scorer itself is deliberately NOT reset
        // (that would move notches; lane D removed it), so its rise history
        // and baseline EMAs still hold old-rate magnitudes at bin indices
        // that now mean different frequencies. Zeroing the readout's counter
        // is what stops the chip claiming a measurement it does not have --
        // it reads N/A until this lane has committed a block at the new rate.
        l.blocksSinceReset = 0;
    }

    // Called by MainComponent next to setWidth() after every device start
    // and restart (review 2026-10-20, B1 -- until then nothing in production
    // called it and the detector ran at 48 kHz on every device).
    {
        const std::lock_guard<std::mutex> lock (modelMutex_);

        // Review 2026-11-09 LOW-3: a notch at or above the new Nyquist cannot
        // exist at this rate (the chain refuses it and stays Idle), yet the
        // model would keep showing it Active. Take it out, with its own reason
        // so the session log can tell it from an operator action.
        if (sampleRate > 0.0)
        {
            const double nyquist = sampleRate * 0.5;
            for (int c = 0; c < kChannels; ++c)
                for (int i = 0; i < kSlots; ++i)
                    if (model_[slotOf (c, i)].active
                        && model_[slotOf (c, i)].frequency >= nyquist)
                        pushClearLocked (c, i, ClearReason::RateChange, Author::Detector);
        }

        clearRoomMemoryLocked();
    }
}

void NotchController::flushOutbox()
{
    // pendingScratch_ is detector-thread state (like eventScratch_): swapping
    // with it instead of with a fresh local vector keeps both buffers' reserve()
    // alive, so a steady state of Set/Clear traffic does not reallocate.
    pendingScratch_.clear();
    {
        const std::lock_guard<std::mutex> lock (modelMutex_);
        pendingScratch_.swap (outbox_);
    }
    if (pendingScratch_.empty())
        return;

    const std::size_t written = commands_.write (pendingScratch_.data(), pendingScratch_.size());
    if (written < pendingScratch_.size())
    {
        // Short write: the ring was full. Keep the unsent tail and retry on
        // the next pump -- a full queue DELAYS a notch, never loses one, so
        // the model cannot diverge from the chain (bridge design §2).
        const std::lock_guard<std::mutex> lock (modelMutex_);
        outbox_.insert (outbox_.end(),
                        pendingScratch_.begin() + (std::ptrdiff_t) written,
                        pendingScratch_.end());
        retryCount_.fetch_add (pendingScratch_.size() - written, std::memory_order_relaxed);
    }
    pendingScratch_.clear();
}

bool NotchController::flushEventOutbox()
{
    bool delivered = false;
    {
        const std::lock_guard<std::mutex> lock (modelMutex_);
        if (! eventOutbox_.empty())
        {
            eventScratch_.clear();
            eventScratch_.swap (eventOutbox_);   // both keep their reserve()
            delivered = true;
        }
    }
    if (delivered)
    {
        // Lock released: the sink may take its own locks, log, or call straight
        // back into clearNotch() (spec test 9). eventSink_ is only written with
        // the thread stopped, so reading it here is race-free.
        if (eventSink_ != nullptr)
            for (const auto& e : eventScratch_)
                eventSink_ (e);
        eventScratch_.clear();
    }

    // Lane C0: candidate records go out AFTER the notch events, from their own
    // queue, so they can never delay one.
    bool candidatesDelivered = false;
    {
        const std::lock_guard<std::mutex> lock (candidateMutex_);
        if (! candidateOutbox_.empty())
        {
            candidateScratch_.clear();
            candidateScratch_.swap (candidateOutbox_);   // both keep their reserve()
            candidatesDelivered = true;
        }
    }
    if (candidatesDelivered)
    {
        if (candidateSink_ != nullptr)
            for (const auto& c : candidateScratch_)
                candidateSink_ (c);
        candidateScratch_.clear();
    }
    return delivered || candidatesDelivered;
}
