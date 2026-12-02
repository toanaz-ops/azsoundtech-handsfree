// NotchController: the detector side of the audio<->detector bridge.
//
// Owns the AUTHORITATIVE notch model (owner decision D-05: the detector is
// the sole author of every Set/Clear) and is the sole producer of
// NotchCommands into the SPSC command ring that AudioEngine owns and drains.
//
// A sole author does not need to read back what it wrote -- it remembers what
// it commanded. The model is richer than NotchChain::NotchInfo because
// auto-release needs per-notch clocks (lockedAtMs, lastDetectedMs), which an
// audio-thread struct cannot carry.
//
// Threading (final form, arrived at over successive tasks):
//   - Policy entry points (setNotch/clearNotch/clearAll/adoptPreset):
//     message thread.
//   - run(): the detector thread loop -- runOnce() then wait(5). Polling,
//     never signalled from the audio thread: a WaitableEvent signal is a
//     kernel transition on a thread whose contract here is no locks/
//     allocation/logging; polling costs one wake per 5 ms against a ~170 ms
//     tap margin (design §4).
//   - Everything shared between those sides sits under modelMutex_. Neither
//     side is real-time, so an ordinary mutex is correct here; lock-free
//     machinery is reserved for the two channels touching the audio thread.
//
// Validation-before-send (bridge design §3, amended): the detector validates
// every command with the same predicates Biquad::setNotchFilter applies --
// sampleRate > 0, Q > 0, 0 < freq < sampleRate/2, depthDB <= 0 -- so the
// biquad's silent-rejection path is unreachable in practice.

#pragma once

#include "app/AiMode.h"
#include "app/CandidateClassifier.h"
#include "app/PresetManager.h"
#include "app/SlotConfig.h"
#include "dsp/CandidateScorer.h"
#include "dsp/ClockSource.h"
#include "dsp/Detector.h"
#include "dsp/LockFreeRingBuffer.h"
#include "dsp/NotchCommand.h"
#include "dsp/PeakinessAnalyzer.h"

#include <juce_events/juce_events.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

// private inheritance: the thread is an implementation detail; nothing
// external should see Thread's interface.
class NotchController : private juce::Thread
{
public:
    // Recorded because D-05's rejected alternative ("detector leaves preset
    // notches alone") becomes a one-line policy change if origin is kept,
    // and impossible to add later if it is not.
    // KD-7: Soundcheck-origin notches are EXEMPT from auto-release -- they
    // clear only via an explicit clearNotch/clearAll.
    enum class Origin { Detector, Preset, Manual, Soundcheck };

    // Lane D (data loop). Why a notch left the model -- the session log's
    // training label depends on it, so the two internal unwind sites MUST say
    // PartialApplyUnwind rather than hide behind the Manual default.
    enum class ClearReason : std::uint8_t
    {
        Manual, ClearAll, AutoRelease, WidthChange, VerdictFalse, PartialApplyUnwind,
        // Lane M: the active soundcheck replacing its OWN previous proposal on
        // this slot. A separate value because the alternative -- reusing Manual
        // -- makes an automatic cleanup indistinguishable from an operator
        // pulling a notch by hand, in the one file lane D built to tell them
        // apart (spec 4.6b, F21).
        SoundcheckReplace,
        // Review 2026-11-09 LOW-3: the sample rate changed and the notch's
        // frequency is at or above the new Nyquist.
        RateChange,
        // Lane L3b: the last rung of a SUPERVISOR release (a human applied an AI
        // `propose_release`). The only clear an AI proposal can cause, and it is
        // reached through the lane-G release ladder, never directly. Skips room
        // memory: the AI judged the notch not worth keeping.
        SupervisorRelease
    };

    static constexpr int kChannels   = 2;
    static constexpr int kSlots      = 16;
    static constexpr int kTotalSlots = kChannels * kSlots;
    static_assert (kChannels == kMaxSlotLanes, "lanes and channels are the same axis");

    // Auto-release measures real elapsed time but ONLY while the tap is
    // delivering audio (owner decision D-06). The gate is "the tap delivered
    // RECENTLY", not "it delivered this poll" -- see the design doc §4 for
    // why the naive form halves the clock rate. 250 ms exceeds the longest
    // legitimate gap between tap writes (2048 samples @ 44.1 kHz = 46.4 ms)
    // with >5x margin. Bound assumed: buffer sizes up to ~2730 @ 44.1 kHz.
    static constexpr double kTapSilenceTimeoutMs = 250.0;
    // Spec §5.2 step 7 as amended by lane G (spec 4.5, Q3): 30 s of quiet
    // buys the FIRST rung of the release ladder, not a Clear. kReleaseStepMs
    // (10 s) buys each rung after it, and only the notch already sitting at
    // -6 dB is cleared. The name and value are kept because this is still
    // "how long the first release takes"; kReleaseFirstMs is its lane-G alias.
    static constexpr double kAutoReleaseMs       = 30000.0;

    static constexpr double kSoundcheckDurationMs = 15000.0;
    // Spec 5.2 step 6: a candidate must persist this many consecutive blocks
    // before a Set is emitted (~30 ms at a 10.67 ms hop). Runtime-tunable
    // (brief 2026-08-24); kPersistenceBlocks is only the DEFAULT.
    static constexpr int kPersistenceBlocks       = 3;
    static constexpr int kMinPersistenceBlocks    = 1;
    static constexpr int kMaxPersistenceBlocks    = 10;
    // Automatic-notch defaults (KD-5), runtime-tunable per the brief. Q in
    // [8, 50], depth dB in [-24, -6]; clamped on set.
    static constexpr double kDefaultNotchQ      = 30.0;
    static constexpr double kDefaultNotchDepthDb = -18.0;   // was -12 pre-brief
    // Every Set this controller emits, for ANY Origin, carries a Q in this
    // range (review 2026-10-20, M1). A preset is not a trusted source: Q 0.01
    // at -24 dB is a cut several octaves wide.
    static constexpr double kMinNotchQ = 8.0;
    static constexpr double kMaxNotchQ = 50.0;

    // === Lane G: the depth ladder (spec 4.9). Fixed for 1.2.0 and
    // deliberately NOT exposed on the GUI -- these are the numbers the
    // ladder's behaviour was reasoned about with, and a slider on any of them
    // turns every future bug report into "which value was it on?".
    //
    // A Detector notch only ever STANDS on a rung. Deeper == more negative.
    static constexpr double kDepthLadderDb[4] = { -6.0, -12.0, -18.0, -24.0 };
    static constexpr int    kDepthLadderSize  = 4;
    static constexpr double kDepthStepDb      = 6.0;
    // Invariant 1: no Set this controller emits may be deeper than this, for
    // ANY Origin (Q12). -24 dB already kills any howl this app can hear.
    static constexpr double kMaxDepthDb       = -24.0;
    // How long a rung must hold before the ladder buys the next one down (Q2).
    // Measured against liveMs_, which advances once per runOnce AFTER the
    // drain loop, so the gate cannot fire twice inside one drain.
    static constexpr double kDeepenAfterMs    = 300.0;
    // A candidate whose RAW rise ratio is at least this starts on the second
    // rung (Q6). Magnitudes are amplitudes, so 2.0 == +6 dB over the rise
    // window. rNorm cannot express this: it saturates at 1.5.
    static constexpr float  kSteepRiseRatio   = 2.0f;
    // Release ladder (Q3): the FIRST rung costs 30 s of quiet, every rung
    // after it 10 s. kAutoReleaseMs keeps its name and value as the first step.
    static constexpr double kReleaseFirstMs   = kAutoReleaseMs;
    static constexpr double kReleaseStepMs    = 10000.0;
    // "Room memory" (Q6/Q10): a howl returning to the SAME BIN within this
    // window restarts at the depth it needed last time.
    static constexpr double kMemoryTtlMs      = 300000.0;
    static constexpr int    kMemoryEntriesPerLane = 16;
    // Release-clock freeze (Q4). The SAME fraction the GUI's RISING band uses
    // -- one constant, not two that can drift apart. This IS the definition:
    // gui::SpectrumView::kRingRiskRisingFraction is changed in Task 7 to alias
    // this name, so there is no second 0.55f literal anywhere. Frozen at
    // score >= 0.55 x CandidateScorer::kConfirmScore = 0.385.
    //
    // Do not move this declaration into a .cpp or behind an accessor: the GUI
    // header includes app/NotchController.h and needs it as a constant
    // expression.
    static constexpr float  kRiskFreezeFraction = 0.55f;

    // Why a notch's depth moved. Lane D writes it into the session log as
    // `reason` on a notch_retune line.
    // Lane L3b: Undo = a human took an AI depth change back (ramped, state kept).
    enum class RetuneReason : std::uint8_t { Deepen, Release, Reclamp, Ceiling, Undo };

    // Ladder arithmetic. Pure and static, so it is testable without a rig.
    //
    // Q13: the EFFECTIVE ladder is the fixed rungs SHALLOWER than the ceiling,
    // plus the ceiling itself as the last rung -- so ceiling -10 (the shipped
    // presets/Music.json) gives -6 -> -10, and ceiling -6 gives a one-rung
    // ladder that never deepens. The `ceilingRung` IS the ceiling value and
    // may be an odd number: it is the ONLY place a Detector notch stands off a
    // fixed rung. There is deliberately no quantisation helper -- v2 had one
    // (`ceilingRungDb`), and quantising -10 down to -6 made Music 4 dB
    // shallower than 1.1.3 with nothing saying so.
    //
    // nextDeeperRungDb: the shallowest fixed rung strictly deeper than
    //   `currentDb`, capped at `ceilingDb`. Fix-round 1 (review finding
    //   "Important 2"): AT the ceiling this returns `currentDb` unchanged;
    //   DEEPER than the ceiling (currentDb < ceilingDb -- a lowered slider
    //   left an existing notch past its new ceiling) this returns the
    //   ceiling itself, which is SHALLOWER than currentDb. A caller that only
    //   ever deepens must compare the result against currentDb before
    //   sending a command, or it will re-send a shallower depth as if it were
    //   a step down.
    // nextShallowerRungDb: the deepest fixed rung strictly shallower than
    //   `currentDb`, saturating at -6. Needs no ceiling -- a release always
    //   moves toward a fixed rung.
    static double nextDeeperRungDb (double currentDb, double ceilingDb);
    static double nextShallowerRungDb (double currentDb);

    NotchController (LockFreeRingBuffer<float>& tapLane0,
                     LockFreeRingBuffer<float>* tapLane1,
                     LockFreeRingBuffer<NotchCommand>& commands,
                     ClockSource& clock,
                     int slotId = 0);
    // Legacy shape: one tap. Behaves LINKED whatever setLinked() says (S-6):
    // with no lane-1 spectrum there is nothing to be independent about.
    NotchController (LockFreeRingBuffer<float>& tap,
                     LockFreeRingBuffer<NotchCommand>& commands,
                     ClockSource& clock,
                     int slotId = 0);

    bool hasLaneOneTapForTest() const { return taps_[1] != nullptr; }   // TEST ACCESSOR ONLY

    ~NotchController() override;

    // Lifecycle. start() launches the poll loop; stop(timeoutMs) joins the
    // thread. MainComponent MUST stop() this before any device restart can
    // clear the rings (bridge design §6.5 -- clear()'s precondition).
    // Lane D: stop() ALSO flushes the event outbox after the join (or
    // immediately, if the thread never ran) -- see flushEventOutbox().
    void start();
    void stop (int timeoutMs);
    // True while the poll thread runs (MainComponent's driver-restart hooks).
    bool isRunning() const { return isThreadRunning(); }

    // Routing-slot width: how many lanes (channels 0..width-1) THIS slot's
    // controller drives. Accepts 1 or 2; anything else clamps into [1, 2].
    // Default 2 (the legacy stereo behaviour). Message thread ONLY, and only
    // while the detector thread is STOPPED -- same precondition as the policy
    // entry points below; width_ is read unlocked by runOnce(), so writing it
    // while the thread runs is a data race. Narrowing (2 -> 1) queues a Clear
    // for every active notch on the lanes leaving the slot, so they don't
    // linger in the model or keep running on the audio thread's chain.
    void setWidth (int lanes);

    // LINK mode (design §4.3). INDEP is the default: a confirm on lane l
    // notches lane l ONLY, so a howl into the left mic no longer costs the
    // right side a filter it never needed. LINK restores the 1.0.4 fan-out:
    // any lane's confirm notches BOTH at one index. Atomic, so unlike
    // setWidth() this may be flipped while the detector thread runs; a flip
    // never touches notches already placed (design §4.3 -- CLEAR ALL is how
    // an operator asks for symmetry back).
    void setLinked (bool linked) { linked_.store (linked, std::memory_order_relaxed); }
    bool isLinked() const        { return linked_.load (std::memory_order_relaxed); }
    // LINKED behaviour is forced whenever independence is impossible (S-6):
    // one lane driven, or no lane-1 tap to be independent ABOUT.
    bool effectiveLinked() const { return isLinked() || width_ < 2 || taps_[1] == nullptr; }

    // Policy entry points. Message thread. setNotch validates BEFORE touching
    // anything; false means nothing changed anywhere.
    bool setNotch (int channel, int index,
                   double frequency, double Q, double depthDB,
                   Origin origin);
    void clearNotch (int channel, int index, ClearReason reason = ClearReason::Manual);
    void clearAll (ClearReason reason = ClearReason::ClearAll);

    // === Lane L3b: the AI apply entry points (spec 5.1, 5.4) ===============
    // Message thread. Each takes modelMutex_, RE-VALIDATES under it (the app
    // layer's check may be a snapshot old) and changes the model only through
    // the lane-G machinery: a retune is pushRetuneLocked (same freq and Q, so
    // NotchChain ramps the depth over 10 ms and KEEPS the filter state); a
    // release arms the existing release ladder. NOTHING here calls setNotch
    // (it would re-close lockedAtMs and reset the ladder) and nothing clears a
    // notch directly. Only Origin::Detector notches are addressable, by `nid`
    // (the controller-local id) plus `expectHz` (+-1 analysis bin).
    //
    // `author` is attribution only; the apply path passes Author::Llm for an AI
    // proposal a human approved (decision D16.2) and Author::Human for an undo.
    enum class AiApplyStatus : std::uint8_t
    {
        Ok, NotFound, FrequencyMismatch, NotDetectorOrigin, InvalidArgument,
        NotDeeper, BeyondCeiling, MoreThanOneRung,
        RingRiskNotLow,      // release only: the slot's ring risk is not valid-and-low
        ReleaseRunning,      // a supervisor release is already climbing on this slot
        HoldActive,          // release on a held notch
        NotReleasing,        // cancelRelease: no supervisor release is running on that notch
        StateChanged,        // an undo: the notch is no longer in the state the AI left it in
        Rejected,            // pushRetuneLocked refused the depth (range / sample rate)
        // Fix round 2 (D18): a deepen or a hold on a notch whose supervisor release is climbing (the ladder
        // would take the rung back ~10 s later), and a hold on a notch that already has one.
        NotchReleasing,
        HoldAlreadyActive
    };
    [[nodiscard]] static const char* aiApplyStatusName (AiApplyStatus status) noexcept;

    struct AiApplyResult
    {
        AiApplyStatus status = AiApplyStatus::NotFound;
        int    lane = -1, index = -1;
        double hz = 0.0;                      // the notch's LIVE frequency (phase review F5: place stamps use it, never the model's expect_hz)
        double fromDb = 0.0, toDb = 0.0;      // depth before / after (a release: the depth at the click)
        double priorDeepestDb = 0.0;          // deepestDb before the call (for the undo)
        int    priorReleasedSteps = 0;
        std::uint32_t revision = 0;           // the notch's depth revision AFTER the call
        [[nodiscard]] bool ok() const noexcept { return status == AiApplyStatus::Ok; }
    };

    // propose_deepen: `targetDb` must be exactly the next ladder rung (or the
    // ceiling when that comes first), strictly deeper than the running depth,
    // by at most ONE rung, never past ceilingDbFor. deepestDb follows, the
    // deepen gate re-arms, the quiet clock restarts.
    AiApplyResult retuneNotch (std::uint32_t nid, double expectHz, double targetDb, Author author);
    // propose_hold: holdSeconds 30..600 of LIVE time during which the quiet
    // clock does not accumulate. The quiet clock ONLY: detection, deepening,
    // reclamp, the ceiling and ring risk run as before. 0 dB at apply time.
    AiApplyResult holdNotch (std::uint32_t nid, double expectHz, int holdSeconds, Author author);
    // propose_release: arms the lane-G release ladder (one rung per kReleaseStepMs,
    // final clear = ClearReason::SupervisorRelease, no room memory). A notch that
    // is already on the shallowest rung waits one step before it clears. Cancelled
    // by ring risk at the freeze level and by any reinforcement of the bin.
    AiApplyResult requestRelease (std::uint32_t nid, double expectHz, Author author);

    // The inverses (spec 5.4). Each acts only if the notch is still in the state
    // the AI left it in; otherwise StateChanged / NotReleasing and NOTHING moves.
    // undoRetune: depth, revision and (restored) deepestDb. Allowed while the bin
    // rings (D7: a human action, ramped 10 ms, shallower only).
    // The restore depth must be < 0 dB, deeper than 0 and at most ONE rung shallower than the running
    // depth (the AI deepened exactly one rung; an undo is never a bigger step back than that).
    AiApplyResult undoRetune (std::uint32_t nid, double expectDepthDb, std::uint32_t expectRevision,
                              double restoreDb, double restoreDeepestDb, Author author);
    AiApplyResult cancelHold (std::uint32_t nid);
    // cancelRelease: clears the flag. restoreDb finite = retune back toward it: AT MOST ONE rung deeper than
    // the running depth per call (a multi-rung jump back is never one step), clamped to the live ceiling and
    // only if deeper than where the ladder left the notch; releasedSteps drops by the rung returned.
    // NaN = flag only (the notch stays where the ladder left it).
    AiApplyResult cancelRelease (std::uint32_t nid, double restoreDb, Author author);
    // True when the slot's ring risk is valid and at or above the release-freeze
    // level (both sides 0..1 products). Part 2's D7 chip reads it.
    [[nodiscard]] bool isRingRiskRaised() const;

    // The authoritative state of one notch for the undo ledger, read under the
    // model lock (the published snapshot only refreshes when an audio block
    // arrives, so it still shows the OLD state right after an apply).
    struct AiNotchProbe
    {
        bool   found = false;
        double depthDb = 0.0, deepestDb = 0.0;
        std::uint32_t revision = 0;
        bool   held = false, supervisorRelease = false;
    };
    [[nodiscard]] AiNotchProbe probeNotchByNid (std::uint32_t nid) const;

    // Owner decision D-05: a preset loaded mid-show is ADOPTED -- its notches
    // enter the model with Origin::Preset and auto-release treats them like
    // any other notch (30 s un-reinforced -> released). Each preset notch is
    // installed on ALL width_ lanes of this slot (design §2 sizes the command
    // burst as lanes x 16). Returns how many preset notches were adopted; a
    // notch whose parameters fail validation on a lane is skipped entirely.
    // `skippedOut` (optional) receives the count of notches naming a lane
    // this slot does not have -- today only lane 1 on a mono slot. A notch
    // that fails validation on every lane it targets is neither adopted nor
    // counted here.
    int adoptPreset (const std::vector<PresetNotch>& notches, int* skippedOut = nullptr);

    // Lane D (data loop): one event per notch set / clear, delivered to the
    // sink from the detector thread by flushEventOutbox(), or from the
    // caller of stop() after the join; never concurrently. Never from the
    // audio thread. Events queue in eventOutbox_ (cap kMaxPendingEvents, then
    // drop + count) and go out at the end of every runOnce() and once more
    // from stop(). With no sink the outbox is emptied, never grown.
    // setEventSink() requires the thread to be STOPPED, like setWidth().
    struct SpectralContext            // filled by Task 4 only
    {
        int    bins = Detector::kNumBins;
        double binHz = 0.0;
        double refAgeMs = 0.0;
        bool   hasRef = false, hasOther = false;
        std::array<float, Detector::kNumBins> now {}, ref {}, other {};
    };

    struct NotchEvent
    {
        // Retune: a depth change on a notch that stays where it is (lane G).
        // Neither a Set nor a Clear -- MainComponent::notchEventToVar MUST
        // give it its own `ev` name, or tools/logstats.py closes the notch's
        // record at the first 300 ms deepening (B-3).
        enum class Kind : std::uint8_t { Set, Clear, Retune };
        Kind  kind = Kind::Set;
        int   slot = 0, lane = 0, index = 0;
        float hz = 0.0f, q = 0.0f, depthDb = 0.0f;
        Origin      origin = Origin::Detector;              // Set, Retune
        ClearReason reason = ClearReason::Manual;           // Clear
        RetuneReason retuneReason = RetuneReason::Deepen;   // Retune
        float        fromDepthDb  = 0.0f;                   // Retune: the depth it left
        // Lane L3a: attribution only -- NOTHING reads these for a decision.
        // Set: who placed it. Retune: who changed the depth. Clear: who
        // cleared it. `nid` is the notch's identity (ModelNotch::nid), 0 = none.
        Author         author = Author::Detector;
        std::uint32_t  nid    = 0;
        // Set: the RAW rise ratio the placement policy read (B-5). `rise`
        // below is rNorm, which SATURATES at rise 1.5 -- so it cannot tell a
        // 1.6 from a 40, and a test cannot use it to prove that a ramped
        // fixture actually landed in the -6 band rather than merely failing to
        // confirm. One float, filled from pc.breakdown.riseRatio, no
        // allocation, and not written for Clear or Retune.
        float        riseRatio    = 0.0f;
        double ageMs = 0.0;                                 // Clear/Retune: liveMs_ - lockedAtMs
        // Detector placements only (Task 4):
        bool  hasScore = false;
        int   confirmedLane = 0;
        float score = 0.0f, peakiness = 0.0f, pNorm = 0.0f, rise = 0.0f, novelty = 0.0f,
              penalty = 1.0f, asymmetry = 1.0f, thr = 0.0f;
        int   persistNeeded = 0;
        // Lane C0: this lane's magnitude at the notch bin divided by the other
        // lane's at the same bin (denominator floored at 1e-12). Only when the
        // other lane produced a block in the same drain iteration.
        bool  hasLrRatio = false;
        float lrRatio = 0.0f;
        // Lane C1b (shadow): the candidate classifier's opinion on this
        // placement. Detector-origin placements only, and only when a
        // classifier is loaded AND had an opinion. It is written to the session
        // log, and (lane C2) read by ONE decision: step 2b of placeConfirmed, only
        // while setNetworkActs armed the network, which needs an assist model.
        bool  hasNnScore = false;
        float nnScore = 0.0f;
        // Lane C2 (K1): true when the network deepened this placement's STARTING
        // depth (the notch is the detector's, only the first rung moved). Set
        // events only; logged as nn_assist: "depth" and mirrored in `author`
        // (Author::Network). Never true unless setNetworkActs armed the network.
        bool  nnAssistDepth = false;
        // Lane C2 (K1, review fix): true when the starting depth came out deeper
        // because the room memory handed back a depth that a network-deepened
        // notch had earned (see MemoryEntry::networkBoosted). Logged as
        // nn_assist: "memory", author Network. Mutually exclusive with
        // nnAssistDepth. ATTRIBUTION ONLY: the depth is what it would have been.
        bool  nnAssistMemory = false;
        // Phase review F3 (lane L3c): the depth of this line was EARNED by an AI apply
        // (retuneNotch, either source) and is being handed back by the room memory
        // (Set, logged `ai_assist: "memory"`) or by a reclamp (Retune, `ai_assist:
        // "reclamp"`). ATTRIBUTION ONLY: the depth is what it would have been. Independent
        // of the nn_assist pair (both may be set); logstats keeps such a line out of
        // detector_deepest_db so the AI's own action never feeds the copilot's ceiling rule.
        bool  aiAssist = false;
        std::shared_ptr<const SpectralContext> ctx;   // null unless hasScore
    };
    using EventSink = std::function<void (const NotchEvent&)>;

    // Lane C0 (candidate feature log): scalar features of a candidate that
    // nearly, but did not, become a notch. POD on purpose -- it lives in a
    // preallocated array on the detector thread and the JSON is built only
    // when it is flushed to the sink.
    static constexpr int kCandidateNearBins = 11;   // bins -5..+5 around the peak
    struct CandidateRecord
    {
        int   slot = 0, lane = 0, bin = 0;
        float hz = 0.0f, peakiness = 0.0f;
        float score = 0.0f;   // 0..1 PRODUCT, same scale as kConfirmScore (not peakiness)
        float pNorm = 0.0f, rise = 0.0f, riseRatio = 0.0f, novelty = 0.0f,
              penalty = 1.0f, asymmetry = 1.0f, thr = 0.0f;
        bool  hasLrRatio = false;
        float lrRatio = 0.0f;
        int   persist = 0, persistNeeded = 0;
        std::array<float, kCandidateNearBins> nearMags {};
        // Lane C1b (shadow): the classifier's opinion, absent (not 0) when
        // there is no classifier or it declined. Never read for a decision.
        bool  hasNnScore = false;
        float nnScore = 0.0f;
    };
    using CandidateSink = std::function<void (const CandidateRecord&)>;

    // Logged when score (0..1 product) >= kCandidateLogScore, the candidate was
    // NOT placed in this block, and the rate limits below allow it. Below
    // kConfirmScore (0.7, same 0..1 product scale) by construction OR above it
    // with the persistence streak still short.
    static constexpr float  kCandidateLogScore         = 0.35f;
    static constexpr double kCandidateLogIntervalMs    = 2000.0;   // per bin (+-1), per slot and lane
    static constexpr int    kMaxCandidateLogsPerSecond = 1;        // per controller
    static constexpr int    kMaxPendingCandidates      = 16;       // own outbox, own drop counter
    // True when every float feature in the record is finite (NaN/inf never logged).
    static bool candidateFeaturesFinite (const CandidateRecord& r);

    static constexpr int kMaxPendingEvents = 64;
    // Lifetime: the sink must outlive this controller's LAST stop() -- the
    // destructor calls stop(2000) and may invoke the sink from it. An owner
    // that captures `this` in the sink must call stop() on the controller
    // before its own members are destroyed, or call setEventSink(nullptr)
    // after that join.
    void setEventSink (EventSink sink);              // detector thread STOPPED; nullptr = off
    std::uint64_t droppedEvents() const;
    // Lane C0. Same lifetime/threading contract as setEventSink(): detector
    // thread STOPPED. Without a candidate sink nothing is ever queued.
    void setCandidateSink (CandidateSink sink);
    // Lane C1b (shadow mode). Same contract as setCandidateSink(): detector
    // thread STOPPED, message thread. One instance per controller, NEVER
    // shared (CandidateClassifier::score() writes scratch state). nullptr =
    // no classifier. The classifier changes NOTHING but the score carried on
    // CandidateRecord / NotchEvent -- unless setNetworkActs() armed it (lane C2),
    // which only a model with authority assist can cause.
    void setCandidateClassifier (std::unique_ptr<CandidateClassifier> classifier);
    bool hasCandidateClassifier() const { return classifier_ != nullptr; }

    // Timing of score() on the detector thread: log2 buckets of
    // juce::Time::getHighResolutionTicks() deltas. Published to atomics when
    // the thread stops (and at the end of a runOnce() that added calls), so
    // any thread may read it. p99 is the upper edge of its bucket (capped at
    // the exact max), in microseconds.
    struct NnStats
    {
        std::uint64_t calls = 0;
        double usP99 = 0.0, usMax = 0.0;
    };
    NnStats nnStats() const;
    std::uint64_t droppedCandidateEvents() const;
    // TEST ACCESSORS ONLY
    int  pendingEventsForTest() const;
    int  pendingCandidatesForTest() const;
    void pushCandidateForTest (const CandidateRecord& r);   // saturation seam
    // Runs the same timed path call sites A and B use. Detector thread
    // stopped, or the caller IS the thread driving runOnce().
    std::optional<float> shadowScoreForTest (const CandidateClassifier::RawInput& in)
        { return classifier_ != nullptr ? shadowScore (in) : std::nullopt; }
    // Lane L3a: false = the shadow classifier is never asked (AI mode Off), so
    // no nn_score is produced or logged. Thread-safe, relaxed, default true.
    // Lane C2: with scoring off there is no score, so the network cannot act
    // either (AI mode Off). Not otherwise read by any placement / ladder decision.
    void setShadowScoringEnabled (bool enabled) noexcept { shadowScoringEnabled_.store (enabled, std::memory_order_relaxed); }
    bool shadowScoringEnabled() const noexcept { return shadowScoringEnabled_.load (std::memory_order_relaxed); }

    // Lane C2 (K1, docs/superpowers/specs/2026-11-09-ai-drive-design.md section 4).
    // Arms the network to deepen the STARTING depth of a detector placement to the
    // second ladder rung (-12 dB) when its score is >= `threshold` and the
    // placement's own detector score is >= kConfirmScore. This one relaxed atomic
    // is the ONLY AI state the detector path reads. Safe from any thread. `acts`
    // false, or a threshold that is NaN or outside
    // [CandidateClassifier::kMinAssistThreshold, kMaxAssistThreshold], disarms it.
    // The network never vetoes, never places, never reaches below the ceiling
    // (the existing max() still runs after it) and never touches a Soundcheck
    // placement. Default: disarmed.
    void setNetworkActs (bool acts, float threshold) noexcept;
    bool  networkActs() const noexcept { return networkAssistThreshold_.load (std::memory_order_relaxed) >= 0.0f; }
    float networkAssistThreshold() const noexcept;   // 0 when disarmed
    bool modelMutexIsFreeForTest();                  // try_lock + unlock
    void failNextSetNotchOnLaneForTest (int lane);   // -1 = off
    // Lane L3a, TEST ONLY: places a Detector-origin notch tagged with `author`,
    // so a test can stage Network / Llm notches (this phase never produces
    // them) and prove that no decision depends on the tag.
    bool setNotchAuthoredForTest (int channel, int index, double frequency, double Q,
                                  double depthDB, Author author);
    // Same seam with the two attributions apart (a notch the detector placed and
    // someone else last changed, e.g. D>A). Emits exactly what the one above emits.
    bool setNotchAuthoredForTest (int channel, int index, double frequency, double Q,
                                  double depthDB, Author placedBy, Author lastChangedBy);

    // TEST ACCESSORS ONLY (lane G). The ladder lives entirely under
    // modelMutex_ and is otherwise observable only through emitted commands,
    // which cannot tell "did not move" from "moved and moved back".
    double depthDbForTest   (int channel, int index) const;
    double deepestDbForTest (int channel, int index) const;
    double quietMsForTest   (int channel, int index) const;
    // B-3: ModelNotch::active, NOT "depthDB < 0". pushClearLocked lowers only
    // `active` and leaves depthDB alone on purpose (the Clear event reads it),
    // so a depth-based liveness probe matches every slot that has ever held a
    // notch. Tasks 5-8 use this accessor for every "is a notch there?" check.
    bool   activeForTest    (int channel, int index) const;
    // Drives pushRetuneLocked the way the detector thread does, taking
    // modelMutex_ exactly once. Tasks 5-7 call the locked helper from loops
    // that already hold it; this seam is what lets the command path be tested
    // before those callers exist.
    bool   retuneForTest (int channel, int index, double newDepthDb, RetuneReason reason);
    // Fix-round 1 (review finding "Important 1"): ceilingDbFor and the rest of
    // ModelNotch's ladder state had no accessor at all, so nothing asserted
    // "Detector follows the live slider, everything else keeps its own depth"
    // (Q8), nor that a reused slot's stageChangedAtMs/releasedSteps/ceilingDb
    // are actually re-initialised alongside deepestDb/quietMs.
    //
    // ceilingDbForTest: the RESOLVED ceiling -- what ceilingDbFor(n) returns
    // (the live slider for a Detector notch, n.ceilingDb for everything else).
    double ceilingDbForTest       (int channel, int index) const;
    // rawCeilingDbForTest: the STORED field itself -- NaN for a Detector
    // notch, the caller's own depth otherwise. Distinct from ceilingDbForTest
    // so a test can tell "resolves to the slider" from "IS the slider".
    double rawCeilingDbForTest    (int channel, int index) const;
    int    releasedStepsForTest   (int channel, int index) const;
    // Lane L3b test accessors (model state only; no decision reads them).
    bool   supervisorReleaseForTest (int channel, int index) const;
    double aiHoldUntilLiveMsForTest (int channel, int index) const;
    std::uint32_t revisionForTest   (int channel, int index) const;
    double stageChangedAtMsForTest (int channel, int index) const;
    // Forces the pair the release freeze reads (spec 4.5 seam, M-6):
    // {valid, score}. nullopt restores the real frameScoreValid_/frameMaxScore_.
    // A static tone cannot hold score >= 0.385 for 30 s -- mNorm is a
    // log-ratio against a 3 s EMA and decays to 0 within seconds -- so the
    // freeze is untestable through audio alone.
    void   setRingRiskOverrideForTest (std::optional<std::pair<bool, float>> override);

    // KD-9: detection gating (Bypass must never place notches). Snapshot
    // publication is NOT affected by this flag.
    void setDetectionActive (bool active);

    // Spec 5.3: soundcheck detects for 15 s of LIVE time and its notches do
    // not auto-release. Sets detection active for the duration.
    void startSoundcheck();
    bool soundcheckActive() const;
    double getSoundcheckRemainingMs() const;   // 0 when inactive

    // One synchronous pump step: drain the spectrum, advance the live clock,
    // apply auto-release, flush the outbox.
    void runOnce();

    // Detection tuning (brief 2026-08-24). Message thread; every value lives
    // in an atomic loaded relaxed by the detector thread, so these are safe
    // WHILE the controller runs -- unlike setWidth(). Each forwards to the
    // owning analyzer/scorer or to this controller's own notch defaults.
    void   setRiseReferenceMs (double ms);        // clamped 100..1000, -> scorer
    double getRiseReferenceMs() const;
    double getRiseReferenceMs (int lane) const;
    void   setPersistenceBlocks (int blocks);     // clamped 1..10
    int    getPersistenceBlocks() const;
    void   setNotchDefaults (double q, double depthDb);   // Q 8..50, depth -24..-6
    double getNotchQ() const;
    double getNotchDepthDb() const;
    void   setPeakinessThreshold (float t);       // clamped 5..20, -> analyzer
    float  getPeakinessThreshold() const;
    float  getPeakinessThreshold (int lane) const;

    // Lane asymmetry bonus (design §4.4). A howl is geometrically asymmetric
    // -- one loudspeaker into one mic -- while stereo programme material is
    // not, so a candidate that is peaky on THIS lane and flat on the other is
    // more likely feedback. 1.0 is deliberately the DEFAULT and the floor:
    // the number has not been swept against real-room data yet, so out of the
    // box this changes no placement decision at all.
    static constexpr float kMinLaneAsymmetryBonus = 1.0f;
    static constexpr float kMaxLaneAsymmetryBonus = 2.0f;
    void  setLaneAsymmetryBonus (float b);        // clamped 1..2
    float getLaneAsymmetryBonus() const;

    // TEST ACCESSOR ONLY: the multiplier §4.4 applies to a candidate at `bin`.
    static float asymmetryMultiplierForTest (const float* mine, const float* other, int bin, float bonus)
        { return asymmetryMultiplier (mine, other, bin, bonus); }

    // TEST ACCESSOR ONLY -- like Detector::getAnalysisWindowForTest().
    double liveMsForTest() const;
    // TEST SEAMS (review 2026-11-09 LOW-4): write one room-memory entry, count
    // the live entries of a lane.
    void rememberReleaseForTest (int lane, double hz, double deepestDb, bool networkBoosted = false, bool aiDeepened = false)
    {
        const std::lock_guard<std::mutex> lock (modelMutex_);
        rememberReleaseLocked (lane, hz, deepestDb, false, networkBoosted, aiDeepened);
    }
    [[nodiscard]] int memoryEntryCountForTest (int lane) const
    {
        const std::lock_guard<std::mutex> lock (modelMutex_);
        int n = 0;
        for (const auto& e : roomMemory_[(std::size_t) lane])
            n += e.used ? 1 : 0;
        return n;
    }
    [[nodiscard]] const float* analysisWindowForTest (int lane) const
        { return lanes_[(std::size_t) lane].detector.getAnalysisWindowForTest(); }

    // TEST ACCESSOR ONLY -- the detection gate is otherwise observable only
    // through a live spectrum; headless tests assert the disarm directly.
    bool detectionActiveForTest() const
        { return detectionActive_.load (std::memory_order_relaxed); }

    // One consistent frame for the GUI: the spectrum and the notch list are
    // captured under one lock at one instant (bridge design §5). Caller owns
    // the destination -- returning a container would allocate every paint.
    struct SnapshotNotch
    {
        float frequency = 0.0f;
        float Q         = 0.0f;
        float depthDB   = 0.0f;   // the depth RUNNING right now
        // Lane G (Q11): the deepest rung this notch has ever stood on.
        // savePreset writes THIS rather than depthDB, so a preset saved while
        // the room is quiet still records what the room NEEDED, not what the
        // release ladder had wound back to.
        float deepestDb = 0.0f;
        // Lane M (spec 4.6, F7): which policy placed this notch. model_ is
        // private and SnapshotNotch is the only view outward, so without this
        // field nothing can find the preventive notches of a previous
        // soundcheck run in order to replace them -- and they never
        // auto-release (the age-release pass in NotchController::runOnce), so the chain drains.
        Origin origin = Origin::Detector;
        std::uint8_t channel = 0;
        std::uint8_t index   = 0;
        // Lane L3a: who placed it / last changed it, and its identity. Appended
        // LAST so positional initialisers of the fields above stay valid.
        // Display and log only -- no decision reads them.
        Author        placedBy      = Author::Detector;
        Author        lastChangedBy = Author::Detector;
        std::uint32_t nid           = 0;
        // Lane L3b: an AI hold is running / a supervisor release is climbing.
        // Appended after nid; display and the AI state file only.
        bool          aiHeld            = false;
        bool          supervisorRelease = false;
    };

    struct SnapshotBuffer
    {
        std::array<std::array<float, Detector::kNumBins>, kChannels> magnitudes {};
        std::uint32_t magnitudeCount = 0;
        std::uint32_t laneCount = 1;
        bool          linked = false;
        double sampleRate = 0.0;
        std::array<SnapshotNotch, kTotalSlots> notches {};
        std::uint32_t notchCount = 0;
        std::uint64_t sequence = 0;   // increments on every published frame

        // --- RING RISK readout (docs/spec-ring-risk.md §1) ---------------
        // The highest candidate confidence seen in the frame this snapshot
        // describes, 0 when no bin was scoreable. It is the SAME `score` the
        // placement decision compared against kConfirmScore -- post
        // asymmetry multiplier, max over every candidate of every analysed
        // lane of this slot (A-R1, A-R8) -- and never a second, separately
        // computed measure of the same thing.
        float ringRiskScore = 0.0f;
        // False until the detector actually scored this frame: detection
        // disarmed, or no lane had committed history to score against. The
        // GUI renders Unavailable while this is false rather than rendering
        // 0.0 as "low" -- an unwired indicator reading "low" is worse than
        // one reading "n/a", because a soundman would act on it.
        bool  ringRiskValid = false;
        // The live band line the GUI compares ringRiskScore against, so no
        // threshold is hardcoded on the GUI side (A-R3). Score is a 0..1
        // product, so this is CandidateScorer::kConfirmScore.
        float ringRiskThreshold = 0.0f;

        // Lane G (Q9): was the release clock frozen on the most recent tick?
        // Published for the GUI and the log to use LATER -- 1.2.0 draws
        // nothing with it. The RING RISK chip cannot stand in for it: it holds
        // for 750 ms and follows displayedSlot_ only, so it can read RISING
        // while the clock is running again, and a slot that is not displayed
        // can be frozen with nothing on screen saying so (M-8).
        bool  releaseFrozen = false;
    };

    void copySnapshot (SnapshotBuffer& destOwnedByCaller) const;

    // Commands that had to be retried because the command ring was full.
    // Sustained growth means the audio callback stopped draining -- a real
    // fault the UI should be able to surface.
    std::uint64_t retryCount() const;

    void setSampleRate (double sampleRate);

private:
    void run() override;

    struct ModelNotch
    {
        double frequency    = 0.0;
        double Q            = 0.0;
        double depthDB      = 0.0;
        double lockedAtMs   = 0.0;
        double lastDetectedMs = 0.0;
        Origin origin       = Origin::Detector;
        bool   active       = false;

        // --- lane G ladder state (spec 4.2) -------------------------------
        // All five are re-initialised by setNotchImpl, the ONE place a slot
        // becomes active, for every Origin and every path (placeConfirmed,
        // adoptPreset, the GUI's setNotch, the partial-apply unwind).
        // pushClearLocked only lowers `active`, so a reused slot would
        // otherwise inherit the previous tenant's ladder (B-2).

        // Deepest rung held since placement -- also where a reclamp jumps to.
        double deepestDb        = 0.0;
        // liveMs_ at the last depth change (deepen, release, reclamp, ceiling).
        // Stamped by pushRetuneLocked itself, beside the depthDB write (M-1);
        // the reclamp site stamps it a second time for the one path that
        // reclamps without pushing anything.
        double stageChangedAtMs = 0.0;
        // ACCUMULATED quiet time since the last depth change or reinforce, in
        // live ms. A counter rather than a timestamp precisely so the freeze
        // can stop it without losing what it had banked.
        double quietMs          = 0.0;
        // Rungs released from deepestDb. 0 == not releasing. An integer count
        // instead of comparing doubles (m-3).
        int    releasedSteps    = 0;
        // This notch's own ceiling. Preset/Manual/Soundcheck: the depth the
        // caller asked for -- the slider must not drag a notch a human or a
        // file set explicitly (Q8). Detector: NaN, meaning "follow the live
        // slider", resolved by ceilingDbFor().
        double ceilingDb        = 0.0;

        // --- lane L3a attribution (spec 3). NOT policy: no branch in this
        // file reads these to decide anything. Origin decides policy.
        // `nid` is assigned by setNotchImpl from nextNid_ (never reused for the
        // life of the controller, 0 == no notch), and survives retunes.
        Author        placedBy      = Author::Detector;
        Author        lastChangedBy = Author::Detector;
        std::uint32_t nid           = 0;

        // --- lane L3b AI apply state. Re-initialised by setNotchImpl and
        // lowered by pushClearLocked, like the ladder fields above (B-2).
        // aiHoldUntilLiveMs: liveMs_ at which an AI hold ends (<= liveMs_ = none).
        // Read ONLY by the quiet-clock line of the release ladder.
        double        aiHoldUntilLiveMs = 0.0;
        // A supervisor release is climbing: the ladder's steps and its final
        // clear are attributed to the AI, and the final clear skips room memory.
        bool          supervisorRelease = false;
        Author        releaseAuthor     = Author::Llm;
        // ++ by pushRetuneLocked on every depth change: an undo acts only if the
        // revision it recorded is still current (depth equality alone passes
        // after a deepen -> release -> deepen round trip).
        std::uint32_t revision          = 0;
        // Phase review F3 (attribution only, nothing reads it for a decision): an AI apply
        // (retuneNotch, either source) lowered deepestDb of this notch. Carried into the room
        // memory and stamped on the Set / reclamp that hands the depth back. Sticky: an undo
        // does not clear it (a later reader may only err toward 'not detector evidence').
        bool          aiDeepened        = false;
    };

    static constexpr int slotOf (int channel, int index) { return channel * kSlots + index; }

    void flushOutbox();
    // `author` is attribution only (lane L3a): the public setNotch is the
    // message-thread caller (Human); placeConfirmed is the detector (Detector).
    bool setNotchImpl (int channel, int index, double frequency, double Q, double depthDB,
                       Origin origin, Author author, const NotchEvent* scored);
    // Same as clearNotch but names who is clearing (the detector's own
    // partial-apply unwind is not a human action).
    void clearNotchAs (int channel, int index, ClearReason reason, Author author);
    void pushClearLocked (int channel, int index, ClearReason reason, Author author);
    // modelMutex_ HELD. Re-sends `index` as a Set at a new depth, keeping the
    // notch's stored frequency, Q, lockedAtMs, origin and lastDetectedMs.
    // Applies the same five predicates setNotchImpl does plus the -24 floor,
    // and returns false changing NOTHING when any fails or the slot is not
    // active.
    //
    // It exists because both callers -- the reinforce loop in
    // processSpectrumForDetection and step 3 of runOnce -- already hold
    // modelMutex_, which is NOT recursive: calling setNotch/setNotchImpl from
    // either would deadlock, and setNotchImpl would also stamp a fresh
    // lockedAtMs, destroying lane D's age label (B-1).
    bool pushRetuneLocked (int channel, int index, double newDepthDb, RetuneReason reason,
                           Author author);
    // modelMutex_ HELD. The active notch with this nid, or null (r.status = NotFound).
    // On success r.lane / r.index are filled.
    ModelNotch* findNotchByNidLocked (std::uint32_t nid, AiApplyResult& r);
    // Same, plus: Origin::Detector and |frequency - expectHz| <= one analysis bin.
    ModelNotch* findAiTargetLocked (std::uint32_t nid, double expectHz, AiApplyResult& r);

    // --- "Room memory" (spec 4.6, Q3/Q6/Q10) ------------------------------
    // What a bin needed LAST time, so a howl that comes back inside
    // kMemoryTtlMs is answered at the depth that killed it rather than
    // crawling up the ladder again while the room rings. Per lane, fixed size:
    // a free slot is refilled first, and only when all kMemoryEntriesPerLane
    // are LIVE is the oldest write overwritten -- no allocation, ever.
    // Detector-thread reads
    // (placeConfirmed, the release path) and message-thread wipes (setWidth,
    // clearAll, setSampleRate) all go through modelMutex_, the lock every one
    // of those already takes: no new lock, no new order.
    //
    // NOT persisted. A preset describes a rig; this describes the last five
    // minutes of one room, and writing it to disk would let a soundman open a
    // file that silently deep-notches a frequency that is not ringing.
    struct MemoryEntry
    {
        double frequencyHz = 0.0;
        double deepestDb   = 0.0;
        double clearedAtMs = 0.0;
        bool   used        = false;   // false == empty slot
        // Lane C2 attribution (NOT policy: no depth, clamp or timing reads it).
        // True when `deepestDb` was earned by a notch whose start the network
        // deepened. A re-placement that comes out deeper because of this entry is
        // logged as network-originated (nn_assist "memory") so the offline tools
        // do not count the network's depth as detector evidence. Follows the value
        // that wins the "deeper of the two" merge; a tie takes the newer notch's.
        bool   networkBoosted = false;
        // Phase review F3: same shape for an AI apply (retuneNotch). Follows the winning depth.
        bool   aiDeepened = false;
    };

    // modelMutex_ HELD. Records what `frequencyHz` needed. `bothLanes` writes
    // the pair (M-11: a LINKED clear must not leave an orphan on one lane).
    // An existing entry for the SAME frequency is merged rather than
    // duplicated -- both lanes of a linked pair clear in the same tick and
    // would otherwise each write twice.
    void   rememberReleaseLocked (int lane, double frequencyHz, double deepestDb, bool bothLanes,
                                  bool networkBoosted = false, bool aiDeepened = false);
    // modelMutex_ HELD. The remembered depth for (lane, bin), CONSUMING the
    // entry -- one use only, and the slot is emptied so the ring can reuse it.
    // NaN when nothing matched. Bin equality is exact (Q10): one bin away is a
    // new howl. The caller may only ever DEEPEN a placement with the result
    // (Q14) -- see placeConfirmed step 3.
    // `networkBoosted` (optional out): the attribution flag of the entry that decided
    // the returned depth (a tie of depths is network-boosted only if both are).
    double takeRememberedDepthLocked (int lane, double frequencyHz, double binWidthHz, bool bothLanes,
                                      bool* networkBoosted = nullptr, bool* aiDeepened = nullptr);
    void   clearRoomMemoryLocked();
    // The ceiling this notch obeys: its own, or the LIVE slider for a Detector
    // notch (whose ceilingDb is NaN). Read fresh every tick, so lowering the
    // slider mid-show takes effect (spec 7).
    double ceilingDbFor (const ModelNotch& n) const;
    void pushEventLocked (NotchEvent&& event);   // modelMutex_ HELD
    // modelMutex_ NOT held when the sink runs. Returns true if it delivered
    // (or attempted to deliver, with no sink) anything -- false when the
    // outbox was already empty. stop() loops on this so a sink re-entering
    // clearNotch()/setNotch() during the flush still gets drained.
    bool flushEventOutbox();
    // Lane C0. Takes candidateMutex_ only (never modelMutex_), so it is safe
    // from the candidate loop and cannot contend with notch events.
    void pushCandidate (const CandidateRecord& r);
    // Detector thread: rate limits + finiteness, then pushCandidate().
    void maybeLogCandidate (int lane, const PeakinessAnalyzer::Candidate& cand,
                            const CandidateScorer::ScoreBreakdown& breakdown, float score,
                            float asym, int persist, int persistNeeded, float thr,
                            const float* now, const float* other, double nowMs);

    // `otherLaneMagnitudes` is the opposite lane's spectrum, at most one hop
    // apart from `block` (runOnce()'s per-lane drain invariant), or nullptr
    // when only one lane produced a block this iteration.
    void processSpectrumForDetection (int lane, const Detector::Spectrum& block,
                                      const float* otherLaneMagnitudes, double blockNowMs);

    static float asymmetryMultiplier (const float* mine, const float* other, int bin, float bonus);

    // Index search, both under modelMutex_ (the suffix is a promise, not a
    // decoration). INDEP asks only about the lane it is placing on; LINKED
    // must find an index free on EVERY driven lane (S-7) -- the pre-1.0.5
    // "look at lane 0 only" rule would silently overwrite a lane-1 notch that
    // INDEP had placed, with no Clear to tell the chain about it.
    int  firstFreeIndexLocked (int lane) const;
    int  firstFreeIndexAllLanesLocked() const;

    // Lane D (data loop): everything placeConfirmed needs to build the scored
    // NotchEvent and its SpectralContext, gathered by the candidate loop
    // while the frame it scored is still current (see the .cpp comment on
    // refFrame's lifetime).
    struct PlacementContext
    {
        const float* now = nullptr;
        const float* other = nullptr;        // may be null
        CandidateScorer::ScoreBreakdown breakdown;
        float finalScore = 0.0f;             // after the asymmetry multiplier
        float asymmetry = 1.0f;
        int   persistNeeded = 0;
        float thr = 0.0f;
        double sampleRate = 0.0;
    };
    void placeConfirmed (int lane, const PeakinessAnalyzer::Candidate& cand, bool linkedNow,
                         const PlacementContext& pc);

    double remainingSoundcheckMs() const;

    LockFreeRingBuffer<NotchCommand>& commands_;
    ClockSource&                    clock_;

    // Routing slot this controller owns; stamped onto EVERY NotchCommand it
    // emits so the engine routes it to the right chain.
    const int slotId_;
    // Lanes driven by this controller (1 or 2). Written only via setWidth()
    // with the detector thread stopped (see its comment); read from both
    // threads afterwards, which is safe because the write happens-before the
    // thread start/restart.
    int width_ = 2;

    // Per-lane detection state: one Detector/analyzer/scorer/persistence set
    // per channel, so each lane's FFT and candidate history is independent.
    struct LaneAnalysis
    {
        Detector          detector { 48000.0 };
        PeakinessAnalyzer analyzer;
        CandidateScorer   scorer;
        std::array<std::uint32_t, Detector::kNumBins> persistence {};
        double previousBlockNowMs = 0.0;   // <= 0: no previous block yet
        // Lane R (RING RISK validity, ruling A-R4): blocks this lane's scorer
        // has committed SINCE THE LAST RESET. It lives here, not in
        // CandidateScorer, precisely because the scorer must NOT be reset --
        // lane D removed that, and resetting it would change where notches
        // land. This counter is the readout's own memory: cleared by
        // setSampleRate() and setWidth(), so after a device/SR change the
        // chip reads N/A instead of publishing a number computed from rise
        // history and baseline EMAs that belong to the old rate, at bin
        // indices that now map to different frequencies. Saturating rather
        // than wrapping: a wrap to 0 would blink the chip to N/A once every
        // ~1.4 years of continuous running for no reason.
        std::uint32_t blocksSinceReset = 0;
        // Lane C0 (detector-thread only): clock time of the last candidate log
        // per bin, for the +-1 bin / 2 s limit. Far-past sentinel = never.
        std::array<double, Detector::kNumBins> lastCandidateLogMs {};
        LaneAnalysis() { lastCandidateLogMs.fill (-1.0e18); }
    };
    std::array<LockFreeRingBuffer<float>*, kChannels> taps_ {};   // [0] never null
    std::array<LaneAnalysis, kChannels> lanes_;

    // Detector-thread-only state -- runOnce() is never entered concurrently,
    // so neither of these needs a lock or an atomic.
    //
    // drainIteration_ ticks once per lockstep drain iteration in runOnce().
    // linkedPlacedAt_[bin] carries the iteration in which a LINKED pair was
    // last placed over that bin, so the candidate loop can tell "the other
    // lane already placed this pair, THIS iteration" from "a fresh streak".
    // 0 is the never-placed sentinel: the counter starts at 1 and skips 0 on
    // wrap, so a stale zero can never match (see placeConfirmed's note).
    std::uint32_t drainIteration_ = 0;
    std::array<std::uint32_t, Detector::kNumBins> linkedPlacedAt_ {};

    // RING RISK accumulator for the drain iteration in flight (A-R2). The
    // per-lane detection pass writes them; runOnce() clears them before that
    // pass and publishes them with the same frame's magnitudes, so the score
    // and the spectrum the operator sees describe one instant.
    float frameMaxScore_   = 0.0f;
    bool  frameScoreValid_ = false;

    // Lanes actually analysed this run: 2 only when stereo AND a lane-1 tap exists.
    int analysedLanes() const { return (width_ == 2 && taps_[1] != nullptr) ? 2 : 1; }

    std::atomic<bool> detectionActive_ { false };
    // INDEP by default (design §4.3). Atomic because setLinked() is allowed
    // while the detector thread runs, unlike width_.
    std::atomic<bool>  linked_ { false };
    std::atomic<float> laneAsymmetryBonus_ { kMinLaneAsymmetryBonus };
    // Runtime tuning state (brief 2026-08-24): message thread writes, the
    // detector thread loads relaxed inside processSpectrumForDetection().
    std::atomic<int>    persistenceBlocks_ { kPersistenceBlocks };
    std::atomic<double> notchQ_      { kDefaultNotchQ };
    std::atomic<double> notchDepthDb_ { kDefaultNotchDepthDb };
    // Atomic is belt-and-braces only: ALWAYS accessed under modelMutex_
    // together with liveMs_, which is what actually serialises it.
    std::atomic<double> soundcheckEndsAtLiveMs_ { -1.0 };

    mutable std::mutex modelMutex_;               // guards model_ and outbox_ (mutable: liveMsForTest() is const)
    std::array<ModelNotch, kTotalSlots> model_;
    // Lane L3a: the next notch identity. Under modelMutex_ with model_; only
    // ever incremented (never reset by clearAll/setWidth), so a nid is not
    // reused for the life of the controller. Wrap at 2^32 is ~4e9 placements.
    std::uint32_t nextNid_ = 1;
    std::vector<NotchCommand> outbox_;
    // Detector-thread only: flushOutbox() swaps it with outbox_ so neither
    // buffer is reallocated per flush. Both are reserved to kOutboxReserve.
    static constexpr std::size_t kOutboxReserve = 128;
public:
    // stop() waits at least this long for the detector thread (see stop()).
    static constexpr int kMinStopTimeoutMs = 5000;
private:
    std::vector<NotchCommand> pendingScratch_;

    // Room memory (spec 4.6). Fixed arrays, guarded by modelMutex_ exactly
    // like model_ above -- roomMemoryHead_[lane] is the next slot to overwrite.
    std::array<std::array<MemoryEntry, kMemoryEntriesPerLane>, kChannels> roomMemory_ {};
    std::array<int, kChannels> roomMemoryHead_ {};

    // Lane D. eventOutbox_ under modelMutex_; eventScratch_ is detector-thread
    // only (flushEventOutbox swaps them so the reserve() survives). eventSink_
    // is read under modelMutex_ by producers (pushEventLocked) and again,
    // unlocked, by flushEventOutbox() on the detector thread; it is written
    // ONLY by setEventSink() with the thread stopped, so both reads are a
    // benign same-value race and need no second mutex.
    EventSink eventSink_;
    std::vector<NotchEvent> eventOutbox_;
    std::vector<NotchEvent> eventScratch_;
    std::atomic<std::uint64_t> droppedEvents_ { 0 };
    // Lane C0: candidate records get their OWN queue, mutex and drop counter so
    // a burst of near-misses can never evict or delay a notch_set/notch_clear.
    // candidateOutbox_ under candidateMutex_; candidateScratch_ is
    // detector-thread only. Both reserved to kMaxPendingCandidates in the
    // constructor. candidateSink_ is written only with the thread stopped.
    CandidateSink candidateSink_;
    mutable std::mutex candidateMutex_;
    std::vector<CandidateRecord> candidateOutbox_;
    std::vector<CandidateRecord> candidateScratch_;
    std::atomic<std::uint64_t> droppedCandidates_ { 0 };
    // Detector-thread only: the one-second budget window.
    double candidateWindowStartMs_ = -1.0e18;
    int    candidateWindowCount_   = 0;
    // Lane C1b: the shadow classifier and its call timing. classifier_ is
    // written only with the thread stopped. The nn* fields below are
    // detector-thread-only (or the caller of runOnce() in headless tests);
    // nnPub* are their published copy.
    static constexpr int kNnBuckets = 32;
    std::unique_ptr<CandidateClassifier> classifier_;
    std::array<std::uint64_t, kNnBuckets> nnHist_ {};
    std::uint64_t nnCalls_ = 0, nnMaxTicks_ = 0, nnPublishedCalls_ = 0;
    std::array<std::atomic<std::uint64_t>, kNnBuckets> nnPubHist_ {};
    std::atomic<std::uint64_t> nnPubCalls_ { 0 }, nnPubMaxTicks_ { 0 };
    // Read-only: scores one candidate and times the call. nullopt = no opinion.
    std::optional<float> shadowScore (const CandidateClassifier::RawInput& in);
    // Lane L3a: AI mode Off. Gates ONLY the two shadowScore call sites (and so
    // the nn_* log fields, and -- lane C2 -- the score step 2b would read).
    std::atomic<bool> shadowScoringEnabled_ { true };
    // Lane C2: the armed threshold, or -1 = disarmed. ONE atomic, so the detector
    // can never see "armed" with a stale threshold.
    std::atomic<float> networkAssistThreshold_ { -1.0f };
    void publishNnStats();
    std::atomic<int> failSetNotchLaneForTest_ { -1 };
    // Lane G seam (M-6): forces {frameScoreValid_, frameMaxScore_} for the
    // release freeze. Detector-thread state; written only with the thread
    // stopped, like setWidth()/setEventSink().
    std::optional<std::pair<bool, float>> ringRiskOverrideForTest_;

    std::atomic<std::uint64_t> retryCount_ { 0 };

    // Live-clock state, all under modelMutex_. liveMs_ advances only while
    // the tap is alive; EVERY spec timer (30 ms candidate persistence,
    // 15 s soundcheck, 30 s auto-release) reads liveMs_, never the wall clock.
    double liveMs_     = 0.0;
    double lastPollMs_ = 0.0;
    // Sentinel far below any real time: "the tap has never delivered".
    double lastDataMs_ = -1.0e9;

    // One mutex, one struct (design §5): spectrum and notch list are always
    // paired to the same instant. mutable: copySnapshot is const.
    mutable std::mutex snapshotMutex_;
    SnapshotBuffer    latest_;
};
