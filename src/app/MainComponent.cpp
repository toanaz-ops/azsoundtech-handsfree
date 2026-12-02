#include "app/MainComponent.h"

#include "app/CloseGuard.h"
#include "app/EmbeddedClassifier.h"
#include "app/PresetFirstRun.h"
#include "app/PresetManager.h"
#include "gui/DeviceViewModel.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

namespace
{
// 5 Hz. The status line carries a latency figure and two channel counts; there
// is nothing here a soundman reads faster than that, and the poll costs three
// relaxed atomic loads plus a device query.
constexpr int kStatusRefreshMs = 200;

// Smallest spectrum worth looking at; resized() clamps the drawer against it.
constexpr int kMinSpectrumHeight = 120;

// Height of the notch list column: caption, column headers and ~3 visible
// notch rows.
constexpr int kNotchListHeight = 120;

// The largest share of the space under the transport the bottom floor may
// take, however much its contents want. See floorHeightFor().
constexpr float kMaxFloorShare = 0.55f;

// Breathing room added to the height the floor needs, so "it fits" is visibly
// true rather than true to the pixel. See heightThatFitsTheFloor().
constexpr int kFloorSlack = 24;

//==============================================================================
// Lane D (data loop): session-log event shaping. roundSig3 is what keeps a
// 1025-value spectrum array short in the JSONL file -- JSON::toString would
// otherwise print every double to full precision.
double roundSig3 (double v)
{
    if (v == 0.0 || ! std::isfinite (v)) return 0.0;
    const double e = std::floor (std::log10 (std::abs (v)));
    const double scale = std::pow (10.0, 2.0 - e);
    return std::round (v * scale) / scale;
}

juce::var spectrumVar (const std::array<float, Detector::kNumBins>& bins)
{
    juce::Array<juce::var> out;
    out.ensureStorageAllocated (Detector::kNumBins);
    for (float b : bins)
        out.add (roundSig3 ((double) b));
    return out;
}

const char* originName (NotchController::Origin o)
{
    switch (o)
    {
        case NotchController::Origin::Detector:   return "detector";
        case NotchController::Origin::Preset:     return "preset";
        case NotchController::Origin::Manual:     return "manual";
        case NotchController::Origin::Soundcheck: return "soundcheck";
    }
    return "unknown";
}

const char* reasonName (NotchController::ClearReason r)
{
    switch (r)
    {
        case NotchController::ClearReason::Manual:             return "manual";
        case NotchController::ClearReason::ClearAll:           return "clear_all";
        case NotchController::ClearReason::AutoRelease:        return "auto_release";
        case NotchController::ClearReason::WidthChange:        return "width_change";
        case NotchController::ClearReason::VerdictFalse:       return "verdict_false";
        case NotchController::ClearReason::PartialApplyUnwind: return "partial_apply_unwind";
        case NotchController::ClearReason::SoundcheckReplace:  return "soundcheck_replace";
        case NotchController::ClearReason::RateChange:         return "rate_change";
        case NotchController::ClearReason::SupervisorRelease:  return "supervisor_release";
    }
    return "unknown";
}

// Lane G. A FREE function, in the same anonymous namespace as originName and
// reasonName above -- notchEventToVar calls it unqualified from this same
// translation unit, and a `MainComponent::` member would need a header
// declaration it deliberately does not have.
const char* retuneReasonName (NotchController::RetuneReason r)
{
    switch (r)
    {
        case NotchController::RetuneReason::Deepen:  return "deepen";
        case NotchController::RetuneReason::Release: return "release";
        case NotchController::RetuneReason::Reclamp: return "reclamp";
        case NotchController::RetuneReason::Ceiling: return "ceiling";
        case NotchController::RetuneReason::Undo:    return "undo";
    }
    // Same fallthrough as originName and reasonName: an enumerator added
    // without a name here reads as "unknown" in the log rather than
    // masquerading as a deepening that never happened.
    return "unknown";
}

//==============================================================================
// LANE M Task 10 -- every operator-facing sentence, as EXPLICIT UTF-8 BYTES.
//
// This build passes no /utf-8 to MSVC and only one file in the tree carries a
// BOM, so a plain source literal is decoded with whatever the machine's active
// codepage happens to be -- the mojibake middle dot all over again
// (src/gui/DeviceViewModel.cpp:13, gui/SoundcheckPanel.h:44-48 are the
// precedents being followed). Each refusal gets its OWN sentence: "no device"
// and "the room is ringing" are different problems with different answers, and
// a single "could not measure" would send the operator looking in the wrong
// place (inv 19, F26).

// "Chua do duoc: thiet bi am thanh chua chay."
const char* kScEngineNotRunning =
    "Ch\xc6\xb0" "a \xc4\x91o \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c: thi\xe1\xba\xbft b\xe1\xbb\x8b \xc3\xa2m thanh ch\xc6\xb0" "a ch\xe1\xba\xa1y.";
// "Chua do duoc: thiet bi khong co kenh vao hoac kenh ra."
const char* kScNoChannels =
    "Ch\xc6\xb0" "a \xc4\x91o \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c: thi\xe1\xba\xbft b\xe1\xbb\x8b kh\xc3\xb4ng c\xc3\xb3 k\xc3\xaanh v\xc3\xa0o ho\xe1\xba\xb7" "c k\xc3\xaanh ra.";
// "Chua do duoc: chua co slot nao duoc bat voi do rong hop le."
const char* kScSlotDisabled =
    "Ch\xc6\xb0" "a \xc4\x91o \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c: ch\xc6\xb0" "a c\xc3\xb3 slot n\xc3\xa0o \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c b\xe1\xba\xadt v\xe1\xbb\x9bi \xc4\x91\xe1\xbb\x99 r\xe1\xbb\x99ng h\xe1\xbb\xa3p l\xe1\xbb\x87.";
// "Chua do duoc: dinh tuyen kenh sai. Kiem tra lai bang routing."
const char* kScInvalidChannelPair =
    "Ch\xc6\xb0" "a \xc4\x91o \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c: \xc4\x91\xe1\xbb\x8bnh tuy\xe1\xba\xbfn k\xc3\xaanh sai. Ki\xe1\xbb\x83m tra l\xe1\xba\xa1i b\xe1\xba\xa3ng routing.";
// "Chua do duoc: phong dang co nguy co hu. Ha gain roi thu lai."
const char* kScRingRiskRising =
    "Ch\xc6\xb0" "a \xc4\x91o \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c: ph\xc3\xb2ng \xc4\x91" "ang c\xc3\xb3 nguy c\xc6\xa1 h\xc3\xba. H\xe1\xba\xa1 gain r\xe1\xbb\x93i th\xe1\xbb\xad l\xe1\xba\xa1i.";
// "Chua do duoc: tham so chay khong hop le (tran notch hoac nguong nen chua dat)."
const char* kScInvalidParams =
    "Ch\xc6\xb0" "a \xc4\x91o \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c: tham s\xe1\xbb\x91 ch\xe1\xba\xa1y kh\xc3\xb4ng h\xe1\xbb\xa3p l\xe1\xbb\x87 (tr\xe1\xba\xa7n notch ho\xe1\xba\xb7" "c ng\xc6\xb0\xe1\xbb\xa1ng n\xe1\xbb\x81n ch\xc6\xb0" "a \xc4\x91\xe1\xba\xb7t).";
// "Dang do roi."
const char* kScAlreadyRunning = "\xc4\x90" "ang \xc4\x91o r\xe1\xbb\x93i.";
// "Chua do duoc: lan do truoc con dang tat tieng dan. Doi mot nhip roi bam lai."
const char* kScRampOutPending =
    "Ch\xc6\xb0" "a \xc4\x91o \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c: l\xe1\xba\xa7n \xc4\x91o tr\xc6\xb0\xe1\xbb\x9b" "c c\xc3\xb2n \xc4\x91" "ang t\xe1\xba\xaft ti\xe1\xba\xbfng d\xe1\xba\xa7n. \xc4\x90\xe1\xbb\xa3i m\xe1\xbb\x99t nh\xe1\xbb\x8bp r\xe1\xbb\x93i b\xe1\xba\xa5m l\xe1\xba\xa1i.";
// "Chua do duoc: ly do khong xac dinh."
const char* kScUnknownRefusal =
    "Ch\xc6\xb0" "a \xc4\x91o \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c: l\xc3\xbd do kh\xc3\xb4ng x\xc3\xa1" "c \xc4\x91\xe1\xbb\x8bnh.";
// "Chua do duoc: thiet bi dang bao loi. " -- the device's own text follows.
const char* kScDeviceError =
    "Ch\xc6\xb0" "a \xc4\x91o \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c: thi\xe1\xba\xbft b\xe1\xbb\x8b \xc4\x91" "ang b\xc3\xa1o l\xe1\xbb\x97i. ";
// "Chua do duoc: chua co hop thoai xac nhan."
const char* kScNoConfirmHook =
    "Ch\xc6\xb0" "a \xc4\x91o \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c: ch\xc6\xb0" "a c\xc3\xb3 h\xe1\xbb\x99p tho\xe1\xba\xa1i x\xc3\xa1" "c nh\xe1\xba\xadn.";
// "Dang do: khong nap preset duoc. Bam BO hoac doi do xong."
const char* kScPresetRefused =
    "\xc4\x90" "ang \xc4\x91o: kh\xc3\xb4ng n\xe1\xba\xa1p preset \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c. B\xe1\xba\xa5m B\xe1\xbb\x8e ho\xe1\xba\xb7" "c \xc4\x91\xe1\xbb\xa3i \xc4\x91o xong.";
// "Thiet bi vua khoi dong lai: phep do da dung."
const char* kScAbortedByRestart =
    "Thi\xe1\xba\xbft b\xe1\xbb\x8b v\xe1\xbb\xab" "a kh\xe1\xbb\x9fi \xc4\x91\xe1\xbb\x99ng l\xe1\xba\xa1i: ph\xc3\xa9p \xc4\x91o \xc4\x91\xc3\xa3 d\xe1\xbb\xabng.";
// "Da go " ... " notch cu va khong dat lai duoc cai nao. Phong dang kem hon
// truoc khi bam AP DUNG."  THE outcome that must never be silent.
const char* kScWorseOffHead = "\xc4\x90\xc3\xa3 g\xe1\xbb\xa1 ";
const char* kScWorseOffTail =
    " notch c\xc5\xa9 v\xc3\xa0 kh\xc3\xb4ng \xc4\x91\xe1\xba\xb7t l\xe1\xba\xa1i \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c c\xc3\xa1i n\xc3\xa0o. Ph\xc3\xb2ng \xc4\x91" "ang k\xc3\xa9m h\xc6\xa1n tr\xc6\xb0\xe1\xbb\x9b" "c khi b\xe1\xba\xa5m \xc3\x81P D\xe1\xbb\xa4NG.";

// The confirmation. "HA MASTER TRUOC" is the title; the body states the level
// HONESTLY (spec 4.3 / F13: no SPL figure, because the app cannot know one)
// and the real cost in seconds.
// "Bo qua xac nhan cu: bang dieu khien da doi tu luc hoi. Bam DO lai."
const char* kScStaleConfirmation =
    "B\xe1\xbb\x8f qua x\xc3\xa1" "c nh\xe1\xba\xadn c\xc5\xa9: b\xe1\xba\xa3ng \xc4\x91i\xe1\xbb\x81u khi\xe1\xbb\x83n \xc4\x91\xc3\xa3 \xc4\x91\xe1\xbb\x95i t\xe1\xbb\xab l\xc3\xba" "c h\xe1\xbb\x8fi. B\xe1\xba\xa5m \xc4\x90O l\xe1\xba\xa1i.";
// "Dang cho xac nhan. Tra loi hop thoai truoc."
const char* kScConfirmAlreadyOpen =
    "\xc4\x90" "ang ch\xe1\xbb\x9d x\xc3\xa1" "c nh\xe1\xba\xadn. Tr\xe1\xba\xa3 l\xe1\xbb\x9di h\xe1\xbb\x99p tho\xe1\xba\xa1i tr\xc6\xb0\xe1\xbb\x9b" "c.";

// ONE SENTENCE PER ABORT REASON. Every abort but the two a finger causes is
// decided on the lane M thread, which may not touch a component -- so this is
// the only place the operator is ever told WHY a run vanished, and "a mic that
// was too hot" and "a room that was already ringing" want different answers
// from them. DUNG and Esc get nothing: they already know.
// "Da dung do: tin hieu mic qua lon. Ha gain dau vao roi do lai."
const char* kScAbortMicHot =
    "\xc4\x90\xc3\xa3 d\xe1\xbb\xabng \xc4\x91o: t\xc3\xadn hi\xe1\xbb\x87u mic qu\xc3\xa1 l\xe1\xbb\x9bn. H\xe1\xba\xa1 gain \xc4\x91\xe1\xba\xa7u v\xc3\xa0o r\xe1\xbb\x93i \xc4\x91o l\xe1\xba\xa1i.";
// "Da dung do: phong da hu san truoc khi phat. Ha gain roi do lai."
const char* kScAbortRoomRinging =
    "\xc4\x90\xc3\xa3 d\xe1\xbb\xabng \xc4\x91o: ph\xc3\xb2ng \xc4\x91\xc3\xa3 h\xc3\xba s\xe1\xba\xb5n tr\xc6\xb0\xe1\xbb\x9b" "c khi ph\xc3\xa1t. H\xe1\xba\xa1 gain r\xe1\xbb\x93i \xc4\x91o l\xe1\xba\xa1i.";
// "Da dung do: thiet bi am thanh da dung."
const char* kScAbortEngineStopped =
    "\xc4\x90\xc3\xa3 d\xe1\xbb\xabng \xc4\x91o: thi\xe1\xba\xbft b\xe1\xbb\x8b \xc3\xa2m thanh \xc4\x91\xc3\xa3 d\xe1\xbb\xabng.";
// "Da dung do: thiet bi bao loi."
const char* kScAbortDeviceError =
    "\xc4\x90\xc3\xa3 d\xe1\xbb\xabng \xc4\x91o: thi\xe1\xba\xbft b\xe1\xbb\x8b b\xc3\xa1o l\xe1\xbb\x97i.";
// "Da dung do: thiet bi hoac dinh tuyen doi giua chung."
const char* kScAbortDeviceChanged =
    "\xc4\x90\xc3\xa3 d\xe1\xbb\xabng \xc4\x91o: thi\xe1\xba\xbft b\xe1\xbb\x8b ho\xe1\xba\xb7" "c \xc4\x91\xe1\xbb\x8bnh tuy\xe1\xba\xbfn \xc4\x91\xe1\xbb\x95i gi\xe1\xbb\xaf" "a ch\xe1\xbb\xabng.";
// "Da dung do: mat du lieu mic. Tang buffer roi do lai."
const char* kScAbortCaptureDrop =
    "\xc4\x90\xc3\xa3 d\xe1\xbb\xabng \xc4\x91o: m\xe1\xba\xa5t d\xe1\xbb\xaf li\xe1\xbb\x87u mic. T\xc4\x83ng buffer r\xe1\xbb\x93i \xc4\x91o l\xe1\xba\xa1i.";
// "Da dung do: khong do duoc nen nhieu. Kiem tra kenh mic."
const char* kScAbortNoiseFloor =
    "\xc4\x90\xc3\xa3 d\xe1\xbb\xabng \xc4\x91o: kh\xc3\xb4ng \xc4\x91o \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c n\xe1\xbb\x81n nhi\xe1\xbb\x85u. Ki\xe1\xbb\x83m tra k\xc3\xaanh mic.";

const char* kScConfirmTitle  = "H\xe1\xba\xa0 MASTER TR\xc6\xaf\xe1\xbb\x9a" "C";
const char* kScConfirmOk     = "\xc4\x90O";
const char* kScConfirmCancel = "H\xe1\xbb\xa6Y";
// "Sweep phat o " N " dB duoi toan thang, tai vi tri master hien tai cua ban.
//  Master mo het thi muc do van rat to: HA MASTER TRUOC."
const char* kScConfirmHead  = "Sweep ph\xc3\xa1t \xe1\xbb\x9f ";
const char* kScConfirmHead2 =
    " dB d\xc6\xb0\xe1\xbb\x9bi to\xc3\xa0n thang, t\xe1\xba\xa1i v\xe1\xbb\x8b tr\xc3\xad master hi\xe1\xbb\x87n t\xe1\xba\xa1i c\xe1\xbb\xa7" "a b\xe1\xba\xa1n. Master m\xe1\xbb\x9f h\xe1\xba\xbft th\xc3\xac m\xe1\xbb\xa9" "c \xc4\x91\xc3\xb3 v\xe1\xba\xabn r\xe1\xba\xa5t to: H\xe1\xba\xa0 MASTER TR\xc6\xaf\xe1\xbb\x9a" "C.\x0a\x0a";
// "Moi luot do lam kenh ngo ra do im hoan toan " X " giay. " N " luot do tren "
// M " kenh ngo ra, tong khoang " Y " giay."
//
// TWO COUNTS, because they differ and the difference is the operator's time
// (review M-1). A PASS is one (slot, lane) measurement; two slots feeding one
// output are two passes on ONE channel. The seconds follow the PASSES -- that
// is what the machine actually spends -- while the channel count is what the
// operator recognises on their patch. Printing the pass count as "N kenh ngo
// ra" overstated how much of their rig goes quiet.
const char* kScConfirmSilence  = "M\xe1\xbb\x97i l\xc6\xb0\xe1\xbb\xa3t \xc4\x91o l\xc3\xa0m k\xc3\xaanh ng\xc3\xb5 ra \xc4\x91\xc3\xb3 im ho\xc3\xa0n to\xc3\xa0n ";
const char* kScConfirmSilence2 = " gi\xc3\xa2y. ";
const char* kScConfirmPasses   = " l\xc6\xb0\xe1\xbb\xa3t \xc4\x91o tr\xc3\xaan ";
const char* kScConfirmTotal    = " k\xc3\xaanh ng\xc3\xb5 ra, t\xe1\xbb\x95ng kho\xe1\xba\xa3ng ";
const char* kScConfirmTotal2   = " gi\xc3\xa2y.";
// "Trong suot phep do, bo chong hu TAT tren moi slot. Neu phong bat dau hu,
//  bam DUNG ngay."
//
// THE FACT THE DIALOG DID NOT STATE (final review I-1). arm() calls
// setDetectionActiveOnAllSlots(false) -- EVERY slot, for the WHOLE run, not
// only the channel being swept -- so for up to ~72 seconds the rig has no
// feedback protection on any chain. The operator is being asked to drop their
// master; they are owed the fact that the safety net goes down with it, and
// the one escape that is left. Leading blank line so it lands as its own
// paragraph and not as a footnote to the duration.
const char* kScConfirmDetectionOff =
    "\x0a\x0aTrong su\xe1\xbb\x91t ph\xc3\xa9p \xc4\x91o, b\xe1\xbb\x99 ch\xe1\xbb\x91ng h\xc3\xba T\xe1\xba\xaeT tr\xc3\xaan m\xe1\xbb\x8di slot. N\xe1\xba\xbfu ph\xc3\xb2ng b\xe1\xba\xaft \xc4\x91\xe1\xba\xa7u h\xc3\xba, b\xe1\xba\xa5m D\xe1\xbb\xaaNG ngay.";

// "LOI: phep do khong dung duoc khi thiet bi khoi dong lai. Kiem tra lai thiet
//  bi truoc khi do tiep."  DISTINCT from the normal abort sentence (review M-4):
// abortAndJoin() returning false means the machine did NOT reach Idle, which is
// a different and much worse situation than "your measurement was cancelled".
const char* kScRestartJoinFailed =
    "L\xe1\xbb\x96I: ph\xc3\xa9p \xc4\x91o kh\xc3\xb4ng d\xe1\xbb\xabng \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c khi thi\xe1\xba\xbft b\xe1\xbb\x8b kh\xe1\xbb\x9fi \xc4\x91\xe1\xbb\x99ng l\xe1\xba\xa1i. Ki\xe1\xbb\x83m tra l\xe1\xba\xa1i thi\xe1\xba\xbft b\xe1\xbb\x8b tr\xc6\xb0\xe1\xbb\x9b" "c khi \xc4\x91o ti\xe1\xba\xbfp.";

const char* modeName (AudioEngine::Mode m)
{
    switch (m)
    {
        case AudioEngine::Mode::Bypass:     return "bypass";
        case AudioEngine::Mode::Auto:       return "auto";
        case AudioEngine::Mode::Soundcheck: return "soundcheck";
    }
    return "unknown";
}
} // namespace

MainComponent::MainComponent()
    : notchControllers_ ([this]
      {
          // Heap allocation per slot -- see the member comment in the header
          // for why these cannot live inside this object's stack frame.
          decltype (notchControllers_) controllers;
          for (int i = 0; i < kMaxSlots; ++i)
              controllers[(std::size_t) i] =
                  std::make_unique<NotchController> (engine_.getTapBuffer (i, 0),
                                                     &engine_.getTapBuffer (i, 1),
                                                     engine_.getCommandQueue (i),
                                                     systemClock_, i);
          return controllers;
      }())
    , spectrumView_ (*notchControllers_[0])
    , modeRail_ (gui::ModeRail::Orientation::Horizontal)
    , notchListPanel_ (*notchControllers_[0])
    , deviceDrawer_ (devicePanel_)
{
    // The Sodium Rack theme, applied once here and inherited by every child
    // through the Component::getLookAndFeel() chain.
    setLookAndFeel (&azLookAndFeel_);

    // Lane D (data loop): every controller's Set/Clear events feed the
    // session log. Wired here, with every detector thread still stopped, so
    // setEventSink()'s precondition holds; see the destructor for the
    // matching teardown order.
    for (auto& controller : notchControllers_)
        controller->setEventSink ([this] (const NotchController::NotchEvent& e)
        {
            // I-2: notchEventToVar() rounds and boxes up to three 1025-value
            // spectra. 26 tests and the snapshot tool construct MainComponent
            // with the logger never started, and log() would drop the var on
            // arrival anyway -- so do not build it. isActive() is a relaxed
            // atomic load; a stop() racing this line only costs the event the
            // logger was about to drop regardless.
            if (sessionLogger_.isActive())
                sessionLogger_.log (notchEventToVar (e));

            // Lane L3a: a detector placement feeds the supervisor's recurrence
            // history -- but the supervisor is message-thread only, so the
            // event waits here until the GUI timer drains it. Bounded.
            if (e.kind == NotchController::NotchEvent::Kind::Set
                && e.origin == NotchController::Origin::Detector)
            {
                const std::lock_guard<std::mutex> lock (placementMutex_);
                if (pendingPlacements_.size() < 256)
                    pendingPlacements_.push_back ({ e.slot, e.lane, (double) e.hz,
                                                    (std::int64_t) juce::Time::getMillisecondCounterHiRes() });
            }
        });

    // Lane C0: near-miss candidates arrive on their own sink (and queue), so
    // they can never evict a notch_set/notch_clear. Same teardown order.
    for (auto& controller : notchControllers_)
        controller->setCandidateSink ([this] (const NotchController::CandidateRecord& r)
        {
            if (sessionLogger_.isActive())
                sessionLogger_.log (candidateToVar (r));
        });
    sessionLogger_.setDroppedCandidatesProvider ([this] { return droppedCandidatesTotal(); });

    // Lane L3a: the supervisor, on its OWN SidecarRunner (never the ask box's).
    aiSupervisor_ = makeAiSupervisor (std::make_unique<SidecarAiLauncher>());

    // Lane C1b (shadow): the candidate classifier. Loaded HERE and nowhere
    // else, with every detector thread still stopped -- the same precondition
    // as setCandidateSink(). One instance per controller (score() writes
    // scratch state). The model is the embedded UNTRAINED fixture: its score
    // means nothing about feedback and, with authority shadow, nothing reads it for
    // a decision; it only reaches the session log. Lane C2: a model with authority
    // `assist` is the only one that can arm refreshNetworkActs(); the shipped one
    // never does. If it does not load, no controller gets a classifier and the app
    // runs exactly as before.
    loadNetworkModel ([] (juce::String& error) { return makeEmbeddedCandidateClassifier (error); });
    // After the model is known: the first `ai_mode` log line then reports the network's
    // real ceiling (lane C2), and the first refreshNetworkActs() sees its authority.
    setAiModeFromSettings();
    sessionLogger_.setSessionEndExtraFields ([this] (juce::DynamicObject& o)
    {
        if (nnModelName_.isEmpty())
            return;
        // Pooled over the slots: calls add up; p99 is the WORST slot's p99 (an
        // upper bound for the pool), max is the worst call of any slot.
        std::uint64_t calls = 0;
        double p99 = 0.0, mx = 0.0;
        for (const auto& c : notchControllers_)
        {
            const auto s = c->nnStats();
            calls += s.calls;
            p99 = std::max (p99, s.usP99);
            mx = std::max (mx, s.usMax);
        }
        o.setProperty ("nn_calls", (juce::int64) calls);
        o.setProperty ("nn_us_p99", roundSig3 (p99));
        o.setProperty ("nn_us_max", roundSig3 (mx));
    });

    //==========================================================================
    // LANE M (Task 10). THE THREE CALLBACKS ARE ASSIGNED HERE, ONCE, AND NEVER
    // AGAIN (SoundcheckController.h, I-10/N-2). They are bare public
    // std::functions with no lock, invoked from the lane M thread AND from
    // whatever thread calls stop() / abortAndJoin() / the destructor -- so
    // assigning one while it could be invoked is a data race. This is the only
    // point in the program's life where no such thread can exist: the
    // controller has never been started.
    soundcheck_.setDetectionActiveOnAllSlots = [this] (bool on)
    {
        // ONE RELAXED ATOMIC STORE PER SLOT AND NOTHING ELSE
        // (NotchController::setDetectionActive). That is the entire reason this
        // is safe from the lane M thread, and the entire reason it lives HERE
        // rather than inside SoundcheckController, which holds no
        // NotchController pointer at all (inv 17).
        //
        // It restores detection UNCONDITIONALLY, which is not the same thing as
        // restoring the MODE's gating -- Bypass means no detection, and a
        // disabled slot has no chain to protect. endSoundcheckSession() runs
        // applyModeGating over every slot on the message thread afterwards,
        // which is where that difference is settled.
        for (auto& c : notchControllers_)
            c->setDetectionActive (on);
    };
    soundcheck_.logEvent = [this] (const juce::var& v) { sessionLogger_.log (v); };
    soundcheck_.onStateChanged = [this]
    {
        // LANE M THREAD (and the caller thread of stop()/abortAndJoin()/~dtor).
        // A relaxed store is ALL it may do: every component touch happens later
        // in syncSoundcheckUi(), on the message thread, off the status timer.
        soundcheckDirty_.store (true, std::memory_order_release);
    };

    // Seed the shipped presets exe-adjacent -> user dir, never overwriting.
    // Source: <exe dir>/presets (the installer puts them there, P1). Running
    // from the repo, or from a test/snapshot exe with no presets/ beside it,
    // the source dir is simply absent -- seedDefaultPresets reports that in
    // SeedResult::errors and the app carries on. Message thread, runs once,
    // touches no audio state.
    {
        const auto exeDir = juce::File::getSpecialLocation (
            juce::File::currentExecutableFile).getParentDirectory();
        const auto seeded = presetfirstrun::seedDefaultPresets (
            exeDir.getChildFile ("presets"),
            PresetManager::getPresetDirectory());
        // Result deliberately ignored: the only failure modes are a missing
        // source dir (the normal repo/test/snapshot case) or a copy error, and
        // neither should block startup -- the app runs fine without seeded
        // presets, and logging the missing-source case would just be noise.
        juce::ignoreUnused (seeded);
    }

    // The window sizes itself from this (DocumentWindow::setContentOwned), so
    // an unsized content component opens at the resize LIMIT instead.
    //
    // Taken as the LARGER of the nominal default and the height the floor
    // actually needs: the routing table's height depends on how many rows are
    // showing, so a fixed number is a guess that goes stale the moment that
    // changes. parentHierarchyChanged() re-checks once a real window exists.
    setSize (kDefaultWidth, juce::jmax (kDefaultHeight, heightThatFitsTheFloor()));

    // Per-slot tuning (brief 2026-08-24): every slot starts on Global.
    slotUsesGlobalTuning_.fill (true);

    addAndMakeVisible (spectrumView_);

    // RING RISK (docs/spec-ring-risk.md section 4, lane R ruling A-R6). The
    // number comes from the DETECTOR of the slot the console is MONITORING --
    // not slot 0, and never from anything the GUI computes for itself: a
    // second, separately-derived peakiness on screen would disagree with the
    // one the filters follow, and the operator could not tell which.
    //
    // The band this returns is RAW. SpectrumView::timerCallback runs it
    // through the 750 ms anti-flicker hold before anything is painted, so
    // holding here as well would hold twice.
    //
    // A fresh copySnapshot per tick, as the spec asks: ~8 KB at 30 fps, off
    // one uncontended mutex, on the message thread. Reusing the view's own
    // snapshot_ would save that and couple the readout to the refresh order
    // of the plot -- not a trade worth making before anything has measured a
    // problem.
    spectrumView_.ringRiskProvider = [this]
    {
        NotchController::SnapshotBuffer snapshot {};
        notchControllers_[(std::size_t) displayedSlot_]->copySnapshot (snapshot);
        return gui::SpectrumView::riskForScore (snapshot);
    };

    addAndMakeVisible (modeRail_);
    // LANE M Task 9. Added as a CHILD COMPONENT, not made visible: the panel
    // starts in Mode::Hidden and shows itself when the owner sets a mode.
    // Added AFTER spectrumView_ so it paints over the analyser rather than
    // under it. Nothing here connects it to a SoundcheckController -- that is
    // Task 10; this console only owns, lays out and renders it.
    addChildComponent (soundcheckPanel_);

    // The strip takes a band off the analyser rather than covering it, so a
    // mode change changes the layout and the console has to be told.
    soundcheckPanel_.onModeChanged = [this] { resized(); };
    addAndMakeVisible (deviceDrawer_);
    addAndMakeVisible (slotScroller_);
    // The notch list is a FIXED bottom strip -- always visible.
    addAndMakeVisible (notchListPanel_);
    copilotPanel_.onAnalyse = [this] { analyseWithCopilot(); };
    copilotPanel_.onOpenSetup = [this] { openCopilotSetup(); };
    copilotPanel_.onAsk = [this] (juce::String question) { askCopilot (std::move (question)); };
    copilotPanel_.onCancelAsk = [this]
    {
        if (copilotRunner_ != nullptr)
            copilotRunner_->cancel();
        copilotPanel_.setState (gui::CopilotPanel::State::cancelled);
    };
    // Lane L3a: the AI mode switch, the supervisor chip and the proposals. The
    // panel only displays; every action lands on the mode setting or on the
    // supervisor's dismiss() -- none of them touches a notch.
    copilotPanel_.onAiModeSelected = [this] (AiMode mode) { setAiMode (mode); };
    copilotPanel_.onDismissProposal = [this] (std::uint32_t id) { aiSupervisor_->dismiss (id); };
    copilotPanel_.onDismissAllProposals = [this] { aiSupervisor_->dismissAll(); };

    // Lane L3b: the operator's APPLY / UNDO clicks. Message thread, synchronous (no async path to
    // guard). The buttons act on IDS: a proposal or an entry that is gone from the book / the ledger
    // since the row was painted is a silent no-op. Every refusal is shown as a FIXED sentence.
    copilotPanel_.onApplyProposal = [this] (std::uint32_t id)
    {
        bool onBook = false;
        for (const auto& p : aiSupervisor_->proposals())
            onBook = onBook || p.id == id;
        if (! onBook)
            return;

        const auto outcome = aiSupervisor_->applyShownProposal (id);
        if (outcome.applied)
            copilotPanel_.setNotice (gui::CopilotPanel::appliedNoticeText(), false);
        else if (outcome.refusal)
            copilotPanel_.setNotice (gui::CopilotPanel::refusalText (*outcome.refusal), true);
        else if (outcome.controllerStatus)
            copilotPanel_.setNotice (gui::CopilotPanel::controllerStatusText (*outcome.controllerStatus), true);
        else
            copilotPanel_.setNotice (gui::CopilotPanel::notAppliedNoticeText(), true);
    };
    copilotPanel_.onUndoEntry = [this] (std::uint32_t id)
    {
        bool undoable = false;
        for (const auto& e : aiSupervisor_->aiLedger())
            undoable = undoable || (e.id == id && e.state == AiEntryState::Applied);
        if (! undoable)
            return;

        const auto outcome = aiSupervisor_->undoAiEntry (id);
        if (outcome.blocked != AiApplyLedger::Block::None)
            copilotPanel_.setNotice (gui::CopilotPanel::undoBlockedNoticeText (outcome.blocked), true);
        else if (! outcome.undone)
            copilotPanel_.setNotice (gui::CopilotPanel::undoFailedNoticeText(), true);
        else if (outcome.ringing)   // D7: allowed, but the operator is told the bin was ringing
            copilotPanel_.setNotice (gui::CopilotPanel::ringingNoticeText(), true);
        else
            copilotPanel_.setNotice (gui::CopilotPanel::undoneNoticeText(), false);
    };
    copilotPanel_.onUndoAll = [this]
    {
        const auto blocked = aiSupervisor_->undoBlock();
        const int n = aiSupervisor_->undoAllAi();
        if (blocked != AiApplyLedger::Block::None)
        {
            copilotPanel_.setNotice (gui::CopilotPanel::undoBlockedNoticeText (blocked), true);
            return;
        }
        copilotPanel_.setNotice (n > 0 ? gui::CopilotPanel::undoneManyNoticeText (n)
                                       : gui::CopilotPanel::nothingToUndoNoticeText(), false);
    };
    aiSupervisor_->onChanged = [this] { refreshAiViews(); };
    refreshAiViews();
    addChildComponent (copilotPanel_);   // shown by resized() when the column has room

    // Lane L2b: the setup overlay. Hidden until CAI AI is pressed; it covers the
    // left column only, so the mode rail on the right is never under it.
    copilotSetupPanel_.setKeyStoreSupported (CopilotCredentialStore::isSupported());
    copilotSetupPanel_.onClose = [this] { closeCopilotSetup(); };
    copilotSetupPanel_.onValuesChanged = [this] (gui::CopilotSetupValues v)
    {
        settings_.copilotProvider = v.provider;
        settings_.copilotModel    = v.model;
        settings_.copilotBaseUrl  = v.baseUrl;
        settings_.copilotConsent  = v.consent;
        saveSettings();   // the same path the UI mode is saved through
        noteCredentialsMayHaveChanged();   // lane L3c: a provider / model / consent change can make Act unusable
    };
    copilotSetupPanel_.onConsentWithdrawn = [this]
    {
        settings_.copilotConsent = false;
        saveSettings();
        stopAiAfterCredentialChange();
    };
    copilotSetupPanel_.onProviderChanged = [this] (juce::String)
    {
        refreshCopilotKeyStatus();
    };
    copilotSetupPanel_.onBaseUrlChanged = [this] { refreshCopilotKeyStatus(); };
    copilotSetupPanel_.onStoreKey = [this] (juce::String provider, juce::String key)
    {
        // An OpenAI-compatible key is bound to the address typed in the panel now.
        const auto baseUrl = copilotSetupPanel_.currentValues().baseUrl;
        if (provider == "openai_compatible" && ! isValidCopilotBaseUrl (baseUrl))
        {
            key = {};
            copilotSetupPanel_.setKeyUrlInvalid();
            return;
        }

        const bool stored = credentialStore().storeKey (provider, key, baseUrl);
        key = {};
        if (stored)
        {
            refreshCopilotKeyStatus();
            copilotPanel_.cancelActConfirm();   // F8: a new key is a changed setup: a pending TU LAI question is withdrawn
            noteCredentialsMayHaveChanged();   // lane L3c: TU LAI may have just become selectable
        }
        else
            copilotSetupPanel_.setKeyStatus (false, juce::String::fromUTF8 ("Kh\xc3\xb4ng c\xe1\xba\xa5t \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c kho\xc3\xa1."));
    };
    copilotSetupPanel_.onDeleteKey = [this] (juce::String provider)
    {
        credentialStore().deleteKey (provider);
        refreshCopilotKeyStatus();
        stopAiAfterCredentialChange();
    };
    addChildComponent (copilotSetupPanel_);
    // statusBar_ / modeBar_ stay alive but hidden: see MainComponent.h.

    // Lane D: a FALSE verdict is written to the log BEFORE the clear it
    // causes -- the clear's own notch_clear event carries reason
    // verdict_false, but the verdict itself (which lane/index/hz a human
    // rejected) only exists here.
    notchListPanel_.onVerdict = [this] (int slot, int lane, int index, float hz, bool good, double ageMs)
    {
        auto v = SessionLogger::makeEvent ("verdict");
        auto* o = v.getDynamicObject();
        o->setProperty ("slot", slot); o->setProperty ("lane", lane); o->setProperty ("index", index);
        o->setProperty ("hz", (double) hz);
        o->setProperty ("verdict", good ? "good" : "false");
        o->setProperty ("age_ms", ageMs);
        sessionLogger_.log (v);   // written BEFORE the clear it causes

        if (! good && slot >= 0 && slot < kMaxSlots)
            notchControllers_[(std::size_t) slot]->clearNotch (lane, index, NotchController::ClearReason::VerdictFalse);
    };

    modeBar_.onModeRequested = [this] (AudioEngine::Mode mode) { requestMode (mode); };

    // New console wiring. The rail requests modes through the same
    // requestMode() path the old bar used -- one route to the engine.
    modeRail_.onSoundcheck = [this] { requestMode (AudioEngine::Mode::Soundcheck); };
    modeRail_.onAuto       = [this] { requestMode (AudioEngine::Mode::Auto); };
    modeRail_.onBypass     = [this] { requestMode (AudioEngine::Mode::Bypass); };

    // R-3 already guards this behind ModeRail's confirmation hook. Only the
    // slots the engine has enabled hold live notches.
    modeRail_.onClearAllConfirmed = [this]
    {
        aiSupervisor_->noteWorldEvent (AiDemotion::WorldChanged);   // L3a: a call in flight described the chain CLEAR ALL is about to wipe (L3c: and ends Act)
        for (int i = 0; i < kMaxSlots; ++i)
            if (engine_.getSlotConfig (i).enabled)
                notchControllers_[(std::size_t) i]->clearAll();
    };
    // LANE M (Q16). A SEPARATE button from SOUNDCHECK, because the two things
    // are separate: SOUNDCHECK waits 15 s for the room to howl on its own, DO
    // plays a swept signal into the PA for up to ~72 s.
    modeRail_.onMeasure = [this] { beginSoundcheck(); };

    // DUNG -- and Esc, which SoundcheckPanel routes through this same callback
    // (SoundcheckPanel::keyPressed). Best effort by construction: the SOUND
    // stops on this thread inside requestStop(); the state machine catches up
    // at its next poll, which is what re-arms detection.
    soundcheckPanel_.onStop = [this]
    {
        soundcheck_.requestStop (SoundcheckController::AbortReason::UserStop);
    };
    soundcheckPanel_.onApply   = [this] { applySoundcheckProposals(); };
    soundcheckPanel_.onDismiss = [this]
    {
        // BO from Results, and the only control an Applied report carries.
        // dismissRequested() is a no-op outside Results, so one lambda serves
        // both without asking which mode the strip happens to be in.
        soundcheck_.dismissRequested();
        endSoundcheckSession (gui::SoundcheckPanel::Mode::Hidden);
    };

    // The confirmation, defaulting to a native ASYNC box for the same reason
    // ModeRail::confirmHook does (R-3): JUCE_MODAL_LOOPS_PERMITTED is off, so
    // nothing here may block. Injectable, so a headless test answers it
    // without a dialog (memory/gui-console-lessons-2026-08-24.md).
    soundcheckConfirmHook = [] (const juce::String& text,
                                std::function<void (bool)> onAnswer)
    {
        auto options = juce::MessageBoxOptions::makeOptionsOkCancel (
            juce::MessageBoxIconType::WarningIcon,
            juce::String::fromUTF8 (kScConfirmTitle),
            text,
            juce::String::fromUTF8 (kScConfirmOk),
            juce::String::fromUTF8 (kScConfirmCancel),
            nullptr);

        juce::NativeMessageBox::showAsync (options,
            [onAnswer = std::move (onAnswer)] (int result) { onAnswer (result == 1); });
    };

    modeRail_.getSoundcheckRemainingMs = [this]
    {
        double remaining = 0.0;
        for (auto& controller : notchControllers_)
            remaining = juce::jmax (remaining, controller->getSoundcheckRemainingMs());
        return remaining;
    };

    // PRESET row (Task P3). The drawer only reports the request; the chooser and
    // the load/save live here. The choosers are injectable so a headless test
    // can hand the inner callback a known file with no native dialog.
    presetLoadChooser = [] (std::function<void (const juce::File&)> onPicked)
    {
        // Kept alive across the async call by the shared_ptr captured in the
        // completion lambda (memory gui-console-lessons-2026-08-24).
        auto chooser = std::make_shared<juce::FileChooser> (
            "Load preset", PresetManager::getPresetDirectory(), "*.json");

        chooser->launchAsync (
            juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [chooser, onPicked] (const juce::FileChooser& fc)
            {
                const auto file = fc.getResult();
                if (file != juce::File{})   // a cancel returns an invalid file
                    onPicked (file);
            });
    };

    presetSaveChooser = [] (std::function<void (const juce::File&)> onPicked)
    {
        auto chooser = std::make_shared<juce::FileChooser> (
            "Save preset", PresetManager::getPresetDirectory(), "*.json");

        chooser->launchAsync (
            juce::FileBrowserComponent::saveMode
                | juce::FileBrowserComponent::canSelectFiles
                | juce::FileBrowserComponent::warnAboutOverwriting,
            [chooser, onPicked] (const juce::FileChooser& fc)
            {
                const auto file = fc.getResult();
                if (file != juce::File{})
                    onPicked (file);
            });
    };

    // The button requests route through the injectable choosers to load/save.
    // The outer lambda is invoked synchronously by the drawer's onClick, so a
    // plain `this` capture there is fine. But the INNER callback (onPicked) is
    // stored inside the chooser and fires later, after launchAsync returns --
    // possibly after MainComponent has been destroyed if the user closes the
    // window while the native picker is open. That inner callback crosses the
    // async boundary back into MainComponent, so it captures a
    // Component::SafePointer and no-ops if the component is already gone. The
    // shared_ptr<FileChooser> above keeps the chooser itself alive for the
    // duration of the async call; the SafePointer guards the completion.
    deviceDrawer_.onLoadRequested = [this]
    {
        if (presetLoadChooser)
        {
            const juce::Component::SafePointer<MainComponent> safe (this);
            presetLoadChooser ([safe] (const juce::File& f)
            {
                if (safe != nullptr)
                    safe->loadPreset (f);
            });
        }
    };
    deviceDrawer_.onSaveRequested = [this]
    {
        if (presetSaveChooser)
        {
            const juce::Component::SafePointer<MainComponent> safe (this);
            presetSaveChooser ([safe] (const juce::File& f)
            {
                if (safe != nullptr)
                    safe->savePreset (f);
            });
        }
    };

    // The protection badge is MASTHEAD furniture, not drawer furniture. It
    // answers the question the whole window exists to answer, so it belongs in
    // the one band that is always visible and never scrolls.
    addAndMakeVisible (statusBadge_);

    // The masthead's slot selector. It reflects and reports; what a selection
    // MEANS is owned here, in setDisplayedSlot.
    slotTabs_.setSlotCount (slotPanel_.getVisibleRowCount());
    slotTabs_.onSlotSelected = [this] (int slot) { setDisplayedSlot (slot); };

    // Hosted BY the notch panel, so it sits directly above the table it
    // changes. It re-points the analyser too -- that is this class's job to
    // know, not the panel's.
    notchListPanel_.setSlotTabs (&slotTabs_);

    // Seed the display at slot 0 through the SAME route a click takes, so the
    // notch table's caption names its slot from the first frame instead of
    // only after the user has picked something.
    setDisplayedSlot (0);

    // Bridge design §6.5: a device change in the panel is always an engine
    // RESTART, and the rings are cleared on the way -- so the detector thread
    // must be joined first and relaunched after. These hooks live on the ONE
    // DevicePanel instance; re-parenting it into the drawer changed nothing.
    devicePanel_.onBeforeRestart = [this]
    {
        aiSupervisor_->noteWorldEvent (AiDemotion::WorldChanged);   // L3a: device restart makes an in-flight answer stale (L3c: and ends Act)

        // LANE M FIRST (F15) -- the shared abort, see abortSoundcheckForRestart().
        abortSoundcheckForRestart();

        // §6.5 for EVERY slot: all detector threads must be joined before a
        // device restart can clear the rings.
        for (auto& controller : notchControllers_)
            controller->stop (1000);
    };
    devicePanel_.onAfterRestart  = [this]
    {
        // setWidth() is only legal while the thread is stopped, so the width
        // from the (freshly restarted) engine config is applied here, then
        // the poll loop relaunches.
        // The detector's rate too (review 2026-10-20, B1): it was built at
        // 48 kHz and nothing else ever retargets it, so on a 44.1 or 96 kHz
        // device every bin mapped to the wrong frequency and the chain --
        // which DOES follow the device -- notched beside the howl.
        //
        // Review 2026-11-09 LOW-6: on a driver restart this hook runs one
        // message-loop turn after the callback resumed, with every consumer
        // joined, so the 8192-sample rings may already be full. Whatever sits
        // there is a gap-spanning backlog; its overflow would show up as false
        // splice-drop counts. The caller is the only consumer right now, so it
        // drains it (an ordinary SPSC read, no clear()) and rebases the counts.
        engine_.discardTapBacklog();

        // This all-eight relaunch does the job a queued driver relaunch would.
        driverRelaunchQueued_ = false;

        const double rate = engine_.getCurrentSampleRateHz();
        for (int i = 0; i < kMaxSlots; ++i)
        {
            auto& controller = *notchControllers_[(std::size_t) i];
            controller.setSampleRate (rate);
            controller.setWidth (engine_.getSlotConfig (i).width);
            controller.start();
        }

        // *** abortAndJoin() LEFT THE POLL THREAD STOPPED *** and nothing
        // restarts it there (SoundcheckController.h:219-220). Without this line
        // the next DO would arm a run that never polls: the first target would
        // sit in NoiseFloor for ever with the taps suspended and detection off.
        soundcheck_.start();

        // LANE U. The operator picked a device other than the one JUCE fell
        // back to: that is a deliberate choice, and the memory may follow it.
        resolveMismatchAfterRestart (engine_.getCurrentDeviceType(),
                                     engine_.getCurrentDeviceName(), engine_.isRunning());

        // While the wizard is open, a device change is not yet a decision:
        // only XONG commits it (verification I-1). Saving here would let a
        // HUỶ leave the step-1 card -- and, after a mismatch, an all-off
        // routing -- in the memory.
        if (setupWizard_.isOpen())
            ++wizardGeneration_;
        else
            saveSettings();
    };

    // Review 2026-10-20, I1: a restart the DRIVER starts -- JUCE's ASIO device
    // answering a reset, buffer-size or sample-rate request from its own
    // timer -- reaches the engine without passing through the two hooks above,
    // and audioDeviceAboutToStart() cleared every ring with eight detector
    // threads still reading and writing them. Every restart the APP starts
    // joins the detectors in onBeforeRestart() BEFORE it touches the device,
    // so a device that stops while a detector still runs is, by construction,
    // one nobody here asked for. That test needs no flag to keep in step with
    // the half-dozen call sites that run the hooks.
    deferToMessageLoop = [] (std::function<void()> fn)
    {
        juce::MessageManager::callAsync (std::move (fn));
    };
    engine_.onDeviceStopping = [this]
    {
        if (! anyDetectorRunning())
            return;   // an app restart: onBeforeRestart already ran

        // The hooks drive the GUI and join threads; off the message thread
        // there is nothing safe to do but leave the old behaviour.
        if (! juce::MessageManager::existsAndIsCurrentThread())
        {
            jassertfalse;
            return;
        }

        devicePanel_.onBeforeRestart();
        driverRestartPending_ = true;
    };
    engine_.onDeviceStarted = [this]
    {
        if (! std::exchange (driverRestartPending_, false))
            return;

        // NOT inline: this runs inside the device's start(), under JUCE's
        // audio callback lock, and onAfterRestart() saves settings and
        // starts threads. The detectors stay joined until the loop runs it --
        // detection is off for that moment, nothing else is.
        juce::Component::SafePointer<MainComponent> safe (this);
        driverRelaunchQueued_ = true;
        deferToMessageLoop ([safe]
        {
            if (safe == nullptr)
                return;
            // An app restart that ran in between already relaunched them (and
            // cleared the flag). A slot edit in between does NOT count: it
            // leaves the flag set and starts no controller.
            const bool queued = std::exchange (safe->driverRelaunchQueued_, false);
            if (! queued || safe->anyDetectorRunning())
                return;
            safe->devicePanel_.onAfterRestart();
        });
    };

    // A setting the hardware refused. Held rather than flashed: the user needs
    // to still be reading it a few seconds later.
    devicePanel_.onMessage = [this] (const juce::String& message)
    {
        panelMessage_ = message;
        refreshStatus();
    };

    // The routing table never touches the engine itself: a mapping change is
    // the SAME §6.5 shape as a device change, and it goes through the ONE
    // restart cycle (changeSlotConfig, shared with nothing else) rather than
    // re-typing the thread-join/restart bodies here.
    slotScroller_.setViewedComponent (&slotPanel_, false);
    // The Add button grows the table through this callback: MainComponent::
    // resized() is what sizes slotPanel_ from getPreferredHeight(), and the
    // Viewport parent alone never would.
    slotPanel_.onPreferredHeightChanged = [this]
    {
        // Revealing a routing row also makes that slot selectable: a slot with
        // no row in the table is a slot the user has no way to configure, and
        // monitoring one would show a spectrum they cannot act on.
        slotTabs_.setSlotCount (slotPanel_.getVisibleRowCount());

        if (displayedSlot_ >= slotPanel_.getVisibleRowCount())
            setDisplayedSlot (0);

        // The "+ Add slot" button revealed a row; the window takes the height
        // to show it rather than pushing the button under a scrollbar. Called
        // BEFORE resized() so the layout runs once, at the final size.
        growWindowToFitFloor();

        resized();
    };
    slotPanel_.onSlotConfigChanged = [this] (int slotIndex, const SlotConfig& config)
    {
        changeSlotConfig (slotIndex, config);
        slotPanel_.refresh();

        // Lane U: the operator is routing THIS device by hand, so what they
        // build here is the routing to remember, mismatch or not.
        deviceMismatch_ = false;
        saveSettings();
    };

    // Per-slot LINK/INDEP (Task 7): the panel only ever asks for/reports the
    // policy; setSlotLinked/isSlotLinked own what it means at runtime.
    slotPanel_.onSlotLinkChanged = [this] (int slotIndex, bool linked)
    {
        setSlotLinked (slotIndex, linked);
    };
    slotPanel_.slotLinkedProvider = [this] (int slotIndex)
    {
        return isSlotLinked (slotIndex);
    };

    // Per-slot tuning (brief 2026-08-24): the panel reports a COMPLETE
    // SlotTuning; here is where it means something. Global just flips the
    // flag -- the strip keeps driving the controller. Custom applies the five
    // values to THAT slot's controller through the existing clamping setters.
    slotPanel_.onSlotTuningChanged = [this] (int slotIndex,
                                             const gui::SlotPanel::SlotTuning& t)
    {
        if (slotIndex < 0 || slotIndex >= kMaxSlots)
            return;

        auto& controller = *notchControllers_[(std::size_t) slotIndex];
        slotUsesGlobalTuning_[(std::size_t) slotIndex] = t.usesGlobal;

        if (! t.usesGlobal)
        {
            controller.setRiseReferenceMs (t.riseMs);
            controller.setPersistenceBlocks (t.persist);
            controller.setNotchDefaults (t.q, t.depthDb);
            controller.setPeakinessThreshold ((float) t.thr);
        }

        auto v = SessionLogger::makeEvent ("tuning");
        auto* o = v.getDynamicObject();
        o->setProperty ("slot", slotIndex);
        o->setProperty ("uses_global", t.usesGlobal);
        o->setProperty ("rise_ms", t.riseMs);
        o->setProperty ("persist", t.persist);
        o->setProperty ("q", t.q);
        o->setProperty ("depth_db", t.depthDb);
        o->setProperty ("thr", t.thr);
        sessionLogger_.log (v);
    };

    // The editor seeds itself from the slot's controller plus its mode flag.
    slotPanel_.slotTuningProvider = [this] (int slotIndex) -> gui::SlotPanel::SlotTuning
    {
        if (slotIndex < 0 || slotIndex >= kMaxSlots)
            return {};

        const auto& c = *notchControllers_[(std::size_t) slotIndex];

        gui::SlotPanel::SlotTuning t;
        t.usesGlobal = slotUsesGlobalTuning_[(std::size_t) slotIndex];
        t.riseMs  = c.getRiseReferenceMs();
        t.persist = c.getPersistenceBlocks();
        t.depthDb = c.getNotchDepthDb();
        t.q       = c.getNotchQ();
        t.thr     = (double) c.getPeakinessThreshold();
        return t;
    };

    // Detection tuning (brief 2026-08-24): the panel never touches a
    // controller -- a Params change loops over the controllers HERE, exactly
    // like modeRail_'s CLEAR ALL loop. Per-slot tuning (brief 2026-08-24):
    // a slot switched to Custom is SKIPPED -- it keeps its own values until
    // its Tune combo goes back to G. Slot 0 is also the read-back source for
    // the strip: every Global controller carries the same values because every
    // change fans out to all of them.
    addAndMakeVisible (tuningPanel_);
    tuningPanel_.onTuningChanged = [this] (const gui::TuningPanel::Params& p)
    {
        for (int i = 0; i < kMaxSlots; ++i)
        {
            if (! slotUsesGlobalTuning_[(std::size_t) i])
                continue;

            auto& controller = *notchControllers_[(std::size_t) i];
            controller.setRiseReferenceMs ((double) p.riseReferenceMs);
            controller.setPersistenceBlocks (p.persistenceBlocks);
            controller.setNotchDefaults ((double) p.q, (double) p.depthDb);
            controller.setPeakinessThreshold (p.peakinessThreshold);
        }

        auto v = SessionLogger::makeEvent ("tuning");
        auto* o = v.getDynamicObject();
        o->setProperty ("slot", -1);
        // M-8: TuningPanel::Params holds int/float where SlotPanel::SlotTuning
        // holds double. Cast so BOTH tuning events carry the same JSON types
        // for the same field -- logstats reads one column, not two.
        o->setProperty ("rise_ms", (double) p.riseReferenceMs);
        o->setProperty ("persist", p.persistenceBlocks);
        o->setProperty ("q", (double) p.q);
        o->setProperty ("depth_db", (double) p.depthDb);
        o->setProperty ("thr", (double) p.peakinessThreshold);
        sessionLogger_.log (v);
    };
    tuningPanel_.paramsProvider = [this]
    {
        const auto& c = *notchControllers_[0];
        return gui::TuningPanel::Params { (int) c.getRiseReferenceMs(),
                                          c.getPersistenceBlocks(),
                                          (int) c.getNotchDepthDb(),
                                          (int) c.getNotchQ(),
                                          c.getPeakinessThreshold() };
    };

    //==========================================================================
    // LANE U. Every Dumb switch calls the SAME function the Geek console calls
    // for that job (spec invariant 1): the soundcheck strip's own lambdas,
    // beginSoundcheck(), requestMode(). There is no second control path.
    dumbView_.onMeasure = [this] { beginSoundcheck();                         refreshDumbView(); };
    dumbView_.onStop    = [this] { if (soundcheckPanel_.onStop)    soundcheckPanel_.onStop();    refreshDumbView(); };
    dumbView_.onApply   = [this] { if (soundcheckPanel_.onApply)   soundcheckPanel_.onApply();   refreshDumbView(); };
    dumbView_.onDismiss = [this] { if (soundcheckPanel_.onDismiss) soundcheckPanel_.onDismiss(); refreshDumbView(); };
    dumbView_.onEnable  = [this] { requestMode (AudioEngine::Mode::Auto);   refreshDumbView(); };
    dumbView_.onDisable = [this] { requestMode (AudioEngine::Mode::Bypass); refreshDumbView(); };
    dumbView_.onSwitchToGeek = [this] { setUiMode (UiMode::Geek); };

    // Added LAST and opaque, so in Dumb it covers the whole console and JUCE
    // clips every Geek child out of the paint. The Geek layout keeps running
    // underneath: switching back is instant and nothing has to be re-laid out.
    dumbView_.setOpaque (true);
    addChildComponent (dumbView_);

    //--------------------------------------------------------------------
    // The wizard. Every read is the engine's own; every write goes through a
    // path Geek already uses: DevicePanel::restartWith (with its 6.5 hooks)
    // for the device, changeSlotConfig for the routing.
    setupWizard_.typeNamesProvider     = [this] { return engine_.getAvailableDeviceTypeNames(); };
    setupWizard_.deviceNamesProvider   = [this] { return engine_.getAvailableDeviceNames(); };
    setupWizard_.currentTypeProvider   = [this] { return engine_.getCurrentDeviceType(); };
    setupWizard_.currentDeviceProvider = [this] { return engine_.getCurrentDeviceName(); };
    setupWizard_.channelCountsProvider = [this]
    {
        // Only counts the CURRENT device has delivered: after a card swap the
        // getters still describe the old card until the first callback.
        if (! engine_.isRunning() || ! engine_.hasDeliveredSinceStart())
            return std::pair<int, int> {};
        return std::pair<int, int> { engine_.getNumInputChannels(), engine_.getNumOutputChannels() };
    };
    setupWizard_.inputPeakProvider = [this] (int ch) { return engine_.takeInputPeak (ch); };
    setupWizard_.onMeterEnabled    = [this] (bool on) { engine_.setInputMeterEnabled (on); };
    setupWizard_.onDeviceChosen    = [this] (const juce::String& type, const juce::String& name)
    {
        wizardChangedDevice_ = true;
        devicePanel_.restartWith (type, name);
        devicePanel_.refresh();
        slotPanel_.refresh();
        setupWizard_.refreshDevice();
    };
    setupWizard_.onFinish = [this] (const SlotConfig& slot0)
    {
        if (wizardConfirmPending_)
            return;   // one box at a time (I-3)

        std::array<SlotConfig, kMaxSlots> current;
        for (int i = 0; i < kMaxSlots; ++i)
            current[(std::size_t) i] = engine_.getSlotConfig (i);

        if (! SetupWizardModel::needsOverwriteConfirm (current))
        {
            applyWizardResult (slot0);
            return;
        }

        int on = 0;
        for (const auto& c : current)
            on += c.enabled ? 1 : 0;

        if (wizardConfirmHook == nullptr)
            return;   // no way to ask = no overwrite

        juce::Component::SafePointer<MainComponent> safe (this);
        const int generation  = wizardGeneration_;
        wizardConfirmPending_ = true;
        wizardConfirmHook (juce::String::fromUTF8 ("Thay ") + juce::String (on)
                               + juce::String::fromUTF8 (" \xc4\x91\xc6\xb0\xe1\xbb\x9dng hi\xe1\xbb\x87n c\xc3\xb3 b\xe1\xba\xb1ng 1 \xc4\x91\xc6\xb0\xe1\xbb\x9dng?"),
                           [safe, slot0, generation] (bool ok)
                           {
                               if (safe == nullptr)
                                   return;
                               safe->wizardConfirmPending_ = false;

                               // Answered about THIS wizard, on THIS device?
                               if (! ok)
                                   return;

                               if (safe->setupWizard_.isOpen()
                                   && generation == safe->wizardGeneration_)
                               {
                                   safe->applyWizardResult (slot0);
                                   return;
                               }

                               // Round 2 MINOR: an OK that no longer applies
                               // says so, rather than vanishing.
                               safe->showMessage (juce::String::fromUTF8 (
                                   "Sound card \xc4\x91\xc3\xa3 \xc4\x91\xe1\xbb\x95i \xe2\x80\x94 b\xe1\xba\xa5m XONG l\xe1\xba\xa1i."));
                           });
    };
    setupWizard_.onCancel = [this]
    {
        ++wizardGeneration_;

        // Spec 3.5 HUỶ: nothing is committed. The memory goes back to what it
        // was when the wizard opened (I-1). If step 1 changed the card, the
        // card now open is NOT the remembered one -- which is exactly a
        // mismatch: every slot comes off (the old routing must not run on a
        // card nobody confirmed) and the memory is kept for the next start.
        // The AI call-start times are NOT wizard state: keep the live list so a
        // CANCEL cannot hand the supervisor back spent budget.
        const auto aiCallStarts = settings_.aiCallStartsMs;
        settings_ = wizardSnapshot_;
        settings_.aiCallStartsMs = aiCallStarts;

        if (! wizardChangedDevice_)
        {
            deviceMismatch_ = wizardSnapshotMismatch_;
            refreshDumbView();
            return;
        }

        // Step 1 restarted the device. What matters is WHICH card is open now,
        // not that a pick happened (round 2, I-1): Y then back to X is X.
        const bool onRemembered = openDeviceIsRemembered (engine_.getCurrentDeviceType(),
                                                          engine_.getCurrentDeviceName());

        if (! onRemembered)
        {
            // A card nobody confirmed: the old routing must not run on it.
            deviceMismatch_     = true;
            mismatchDeviceName_ = engine_.getCurrentDeviceName();
            restorePending_     = false;
            for (int i = 0; i < kMaxSlots; ++i)
            {
                auto c = engine_.getSlotConfig (i);
                if (! c.enabled)
                    continue;
                c.enabled = false;
                changeSlotConfig (i, c);
            }
            saveSettings();   // once per batch; the mismatch flag keeps the memory
        }
        else
        {
            // Back on the remembered card -- possibly the one a start-up
            // fallback had lost. Its own routing comes back with it, and is
            // checked against its channels at the first real count.
            if (wizardSnapshotMismatch_ && settings_.hasRouting)
            {
                restoreRememberedRouting (engine_.getCurrentDeviceName());
            }
            else
            {
                deviceMismatch_ = false;
                restorePending_ = true;
                saveSettings();
            }
        }

        slotPanel_.refresh();
        refreshDumbView();
    };
    wizardConfirmHook = [] (const juce::String& text, std::function<void (bool)> onAnswer)
    {
        auto options = juce::MessageBoxOptions::makeOptionsOkCancel (
            juce::MessageBoxIconType::QuestionIcon,
            juce::String::fromUTF8 ("C\xc3\xa0i \xc4\x91\xe1\xba\xb7t"), text,
            "OK", juce::String::fromUTF8 ("HU\xe1\xbb\xb6"), nullptr);
        juce::NativeMessageBox::showAsync (options,
            [onAnswer = std::move (onAnswer)] (int result) { onAnswer (result == 1); });
    };
    addChildComponent (setupWizard_);
    dumbView_.onOpenWizard = [this] { openSetupWizard(); };

    simpleModeButton_.setButtonText (juce::String::fromUTF8 ("\xc4\x90\xc6\xa0N GI\xe1\xba\xa2N"));
    simpleModeButton_.getProperties().set ("azStyle", "ghost");
    simpleModeButton_.onClick = [this] { setUiMode (UiMode::Dumb); };
    addAndMakeVisible (simpleModeButton_);

    // Enumeration is safe with no device open -- every AudioEngine query used
    // here guards getCurrentAudioDevice() being null. The rate and buffer
    // combos will come up empty and are refilled by startAudio().
    devicePanel_.refresh();
    modeBar_.setDisplayedMode (engine_.getMode());
    refreshStatus();

    startTimer (kStatusRefreshMs);

    setSize (800, 600);
}

MainComponent::~MainComponent()
{
    stopTimer();
    if (aiSupervisor_ != nullptr)
    {
        aiSupervisor_->onChanged = nullptr;   // the views it refreshes are about to go
        aiSupervisor_->shutdown();   // cancels a supervision call; its runner joins with the member
    }
    if (copilotRunner_ != nullptr)
        copilotRunner_->cancel();   // end a child process now; the member dtor joins the worker

    // engine_.stop() below fires audioDeviceStopped(): the hooks must not
    // reach a component that is half torn down.
    engine_.onDeviceStopping = nullptr;
    engine_.onDeviceStarted  = nullptr;

    // LANE M FIRST, and explicitly rather than by relying on member order.
    // stop() stands the RUN down, not just the thread: it joins, then restores
    // detection, lifts the tap suspension and logs the abort ON THIS THREAD. It
    // needs engine_, sessionLogger_ and every NotchController alive to do that,
    // and all three are still alive here. (soundcheck_ is also the LAST-declared
    // member, so its own destructor would run before any of them die anyway --
    // this line just makes the ordering a statement instead of an inference.)
    soundcheck_.stop (2000);
    // Detach the look and feel while every child is still alive -- a
    // Component must not outlive the LookAndFeel it points at.
    setLookAndFeel (nullptr);
    // §6.5: every detector thread must be dead before the engine tears down.
    // Lane D (amendment A-3): each stop() flushes its last events into the
    // logger, which is still alive -- sessionLogger_ is declared before
    // systemClock_ and the controllers, so it outlives every one of these
    // joins.
    for (auto& controller : notchControllers_)
        controller->stop (1000);
    sessionLogger_.stop();   // session_end, then the file closes
    for (auto& controller : notchControllers_)
    {
        controller->setEventSink (nullptr);   // threads are joined: precondition holds
        controller->setCandidateSink (nullptr);
    }
    engine_.stop();
}

bool MainComponent::anyDetectorRunning() const
{
    for (const auto& controller : notchControllers_)
        if (controller->isRunning())
            return true;
    return false;
}

AudioEngine& MainComponent::getAudioEngine()
{
    return engine_;
}

NotchController* MainComponent::getNotchControllerForTest (int slot)
{
    if (slot < 0 || slot >= kMaxSlots)
        return nullptr;

    return notchControllers_[(std::size_t) slot].get();
}

void MainComponent::setSlotLinked (int slotIndex, bool linked)
{
    if (slotIndex < 0 || slotIndex >= kMaxSlots)
        return;

    slotLinked_[(std::size_t) slotIndex] = linked;
    notchControllers_[(std::size_t) slotIndex]->setLinked (linked);
}

bool MainComponent::isSlotLinked (int slotIndex) const
{
    return slotIndex >= 0 && slotIndex < kMaxSlots && slotLinked_[(std::size_t) slotIndex];
}

//==============================================================================
// Lane D (data loop): the session log.

juce::var MainComponent::notchEventToVar (const NotchController::NotchEvent& e)
{
    using Ev = NotchController::NotchEvent;
    // B-3: `ev` is the key tools/logstats.py dispatches on, and the ternary
    // this replaced would have written every Retune as a notch_clear -- which
    // closes the notch's record at its first 300 ms deepening and makes every
    // deepened notch look like a 300 ms false positive.
    const char* evName = e.kind == Ev::Kind::Set    ? "notch_set"
                       : e.kind == Ev::Kind::Retune ? "notch_retune"
                                                    : "notch_clear";
    auto v = SessionLogger::makeEvent (evName);
    auto* o = v.getDynamicObject();
    o->setProperty ("slot", e.slot);
    o->setProperty ("lane", e.lane);
    o->setProperty ("index", e.index);
    o->setProperty ("hz", (double) e.hz);
    o->setProperty ("q", (double) e.q);
    o->setProperty ("depth_db", (double) e.depthDb);
    o->setProperty ("origin", originName (e.origin));
    // Schema 4 (lane L3a): who, and which notch. Every notch line, all three
    // kinds, before any early return below. nid is uint32 -- widen first so a
    // value above 2^31 is not written negative.
    o->setProperty ("author", authorName (e.author));
    o->setProperty ("nid", (juce::int64) e.nid);

    if (e.kind == Ev::Kind::Retune)
    {
        o->setProperty ("reason", retuneReasonName (e.retuneReason));
        o->setProperty ("from_db", (double) e.fromDepthDb);
        o->setProperty ("age_ms", e.ageMs);
        if (e.aiAssist)
            o->setProperty ("ai_assist", "reclamp");   // F3: back to a depth an AI apply earned (attribution only)
        return v;   // no score, no ctx: a retune is not a placement decision
    }

    if (e.kind == Ev::Kind::Clear)
    {
        o->setProperty ("reason", reasonName (e.reason));
        o->setProperty ("age_ms", e.ageMs);
        return v;
    }

    if (! e.hasScore)
        return v;

    o->setProperty ("confirmed_lane", e.confirmedLane);
    o->setProperty ("score", (double) e.score);
    o->setProperty ("peakiness", (double) e.peakiness);
    o->setProperty ("p_norm", (double) e.pNorm);
    o->setProperty ("rise", (double) e.rise);
    o->setProperty ("novelty", (double) e.novelty);
    o->setProperty ("penalty", (double) e.penalty);
    o->setProperty ("asymmetry", (double) e.asymmetry);
    o->setProperty ("persist_needed", e.persistNeeded);
    o->setProperty ("thr", (double) e.thr);
    // Lane C0: the RAW rise ratio (`rise` above saturates at rNorm 1.5) and
    // the L/R magnitude ratio at the notch bin (stereo only).
    o->setProperty ("rise_ratio", roundSig3 ((double) e.riseRatio));
    if (e.hasLrRatio)
        o->setProperty ("lr_ratio", roundSig3 ((double) e.lrRatio));
    // Lane C1b: absent, never 0, when the classifier had no opinion.
    if (e.hasNnScore)
        o->setProperty ("nn_score", roundSig3 ((double) e.nnScore));
    // Lane C2 (K1): the network deepened this placement's starting depth. The
    // field is ABSENT otherwise (tools/nn/dataset.py keeps such rows, tagged, D8).
    if (e.nnAssistDepth)
        o->setProperty ("nn_assist", "depth");
    else if (e.nnAssistMemory)
        o->setProperty ("nn_assist", "memory");   // depth came from a room-memory entry the network earned
    if (e.aiAssist)
        o->setProperty ("ai_assist", "memory");   // F3: depth came from a room-memory entry an AI apply earned

    if (e.ctx != nullptr)
    {
        auto* c = new juce::DynamicObject();
        c->setProperty ("bins", e.ctx->bins);
        c->setProperty ("bin_hz", e.ctx->binHz);
        c->setProperty ("now", spectrumVar (e.ctx->now));
        // M-3: refAgeMs describes the reference FRAME. With no reference
        // frame it is 0.0, which reads as "compared against something 0 ms
        // old" -- so it travels inside the same guard as "ref".
        if (e.ctx->hasRef)
        {
            c->setProperty ("ref", spectrumVar (e.ctx->ref));
            c->setProperty ("ref_age_ms", e.ctx->refAgeMs);
        }
        if (e.ctx->hasOther) c->setProperty ("other_lane_now", spectrumVar (e.ctx->other));
        o->setProperty ("ctx", juce::var (c));
    }

    return v;
}

juce::var MainComponent::candidateToVar (const NotchController::CandidateRecord& r)
{
    auto v = SessionLogger::makeEvent ("candidate_features");
    auto* o = v.getDynamicObject();
    o->setProperty ("slot", r.slot);
    o->setProperty ("lane", r.lane);
    o->setProperty ("bin", r.bin);
    // Same 3-significant-digit rounding as the spectra: juce::JSON prints a
    // double with up to 18 digits (data-loop lesson, 2026-09-05).
    o->setProperty ("hz", roundSig3 ((double) r.hz));
    o->setProperty ("peakiness", roundSig3 ((double) r.peakiness));
    o->setProperty ("score", roundSig3 ((double) r.score));
    o->setProperty ("p_norm", roundSig3 ((double) r.pNorm));
    o->setProperty ("rise", roundSig3 ((double) r.rise));
    o->setProperty ("rise_ratio", roundSig3 ((double) r.riseRatio));
    o->setProperty ("novelty", roundSig3 ((double) r.novelty));
    o->setProperty ("penalty", roundSig3 ((double) r.penalty));
    o->setProperty ("asymmetry", roundSig3 ((double) r.asymmetry));
    if (r.hasLrRatio)
        o->setProperty ("lr_ratio", roundSig3 ((double) r.lrRatio));
    o->setProperty ("persist", r.persist);
    o->setProperty ("persist_needed", r.persistNeeded);
    o->setProperty ("thr", roundSig3 ((double) r.thr));
    if (r.hasNnScore)   // lane C1b: absent, never 0, when there is no opinion
        o->setProperty ("nn_score", roundSig3 ((double) r.nnScore));
    juce::Array<juce::var> nearMags;
    for (const float m : r.nearMags)
        nearMags.add (roundSig3 ((double) m));
    o->setProperty ("near", nearMags);
    return v;
}

//==============================================================================
// Lane L3a: AI log events. Pure; see the declarations in MainComponent.h.

juce::var MainComponent::aiModeEventToVar (AiMode requested, AiMode effectiveLlm, AiMode effectiveNetwork)
{
    return ::aiModeEventToVar (requested, effectiveLlm, effectiveNetwork);
}

juce::var MainComponent::aiCallEventToVar (const juce::String& trigger, std::uint32_t generation,
                                           double ms, const juce::String& status, const AiUsage* usage)
{
    return ::aiCallEventToVar (trigger, generation, ms, status, usage);
}

juce::var MainComponent::aiProposalEventToVar (std::uint32_t generation, const AiProposal& p)
{
    return ::aiProposalEventToVar (generation, p);
}

juce::var MainComponent::aiDecisionEventToVar (std::uint32_t generation, std::uint32_t nid,
                                               AiProposal::Tool tool, AiDecision decision,
                                               std::optional<AiRefusal> refusal)
{
    return ::aiDecisionEventToVar (generation, nid, tool, decision, refusal);
}

std::uint64_t MainComponent::droppedCandidatesTotal() const
{
    std::uint64_t total = 0;
    for (const auto& controller : notchControllers_)
        if (controller != nullptr)
            total += controller->droppedCandidateEvents();
    return total;
}

juce::var MainComponent::sessionHeader() const
{
    auto v = SessionLogger::makeEvent ("session_start");
    auto* o = v.getDynamicObject();
    // Lane C0: log format version. A log without this field is schema 1.
    // Schema 3 (lane C1b) adds nn_score and the nn_* header/footer fields.
    // Schema 4 (lane L3a) adds ai_mode here and author/nid on every notch line.
    o->setProperty ("log_schema", 4);
    o->setProperty ("ai_mode", juce::String (aiModeToString (settings_.aiMode)));
    if (nnModelName_.isNotEmpty())
    {
        o->setProperty ("nn_model", nnModelName_);
        o->setProperty ("nn_feature_set", CandidateClassifier::kFeatureSet);
        // Lane C2: what the model was ALLOWED to do this session (tools/logstats.py).
        o->setProperty ("nn_authority", nnAuthority_ == CandidateClassifier::Authority::Assist ? "assist" : "shadow");
    }
    o->setProperty ("app_version", appVersion_);
    o->setProperty ("os", juce::SystemStats::getOperatingSystemName());
    o->setProperty ("device", engine_.getCurrentDeviceName());
    o->setProperty ("sample_rate", engine_.getCurrentSampleRateHz());
    o->setProperty ("buffer_size", engine_.getCurrentBufferSize());

    juce::Array<juce::var> slots;
    for (int i = 0; i < kMaxSlots; ++i)
    {
        const auto cfg = engine_.getSlotConfig (i);
        auto* s = new juce::DynamicObject();
        s->setProperty ("index", i);
        s->setProperty ("enabled", cfg.enabled);
        s->setProperty ("width", cfg.width);

        juce::Array<juce::var> in, out;
        for (int l = 0; l < cfg.width; ++l)
        {
            in.add (cfg.inputChannels[l]);
            out.add (cfg.outputChannels[l]);
        }
        s->setProperty ("in", in);
        s->setProperty ("out", out);
        s->setProperty ("linked", slotLinked_[(std::size_t) i]);
        slots.add (juce::var (s));
    }
    o->setProperty ("slots", slots);

    return v;
}

void MainComponent::setAppVersion (const juce::String& version)
{
    appVersion_ = version;
}

void MainComponent::showMessage (const juce::String& message)
{
    panelMessage_ = message;
    refreshStatus();
}

bool MainComponent::startSessionLog (const juce::File& directory)
{
    if (! sessionLogger_.start (directory, sessionHeader()))
        return false;

    // T6: the log must record the mode the session STARTED in. requestMode()
    // is the only other producer of a `mode` event, so a session nobody ever
    // switches would otherwise carry none at all and a reader could not tell
    // Auto from Bypass.
    auto v = SessionLogger::makeEvent ("mode");
    v.getDynamicObject()->setProperty ("mode", modeName (engine_.getMode()));
    sessionLogger_.log (v);
    return true;
}

void MainComponent::stopSessionLog()
{
    sessionLogger_.stop();
}

void MainComponent::setCopilotBackendForTest (std::unique_ptr<CopilotBackend> backend,
                                              SidecarRunner::Poster poster)
{
    copilotRunner_ = std::make_unique<SidecarRunner> (std::move (backend), std::move (poster));
}

CopilotCredentialStore& MainComponent::credentialStore()
{
    if (copilotCredentials_ == nullptr)
        copilotCredentials_ = copilotCredentialDirectory_ == juce::File()
                                  ? std::make_unique<CopilotCredentialStore>()
                                  : std::make_unique<CopilotCredentialStore> (copilotCredentialDirectory_);
    return *copilotCredentials_;
}

// The key status line for the provider and address now in the setup panel.
void MainComponent::refreshCopilotKeyStatus()
{
    const auto v = copilotSetupPanel_.currentValues();
    using K = CopilotCredentialStore::KeyState;
    switch (credentialStore().keyState (v.provider, v.baseUrl))
    {
        case K::ready:       copilotSetupPanel_.setKeyStatus (true);  break;
        case K::otherOrigin: copilotSetupPanel_.setKeyOtherOrigin();  break;
        case K::none:        copilotSetupPanel_.setKeyStatus (false); break;
    }
}

void MainComponent::openCopilotSetup()
{
    if (uiMode_ != UiMode::Geek)
        return;

    gui::CopilotSetupValues v;
    v.provider = settings_.copilotProvider;
    v.model    = settings_.copilotModel;
    v.baseUrl  = settings_.copilotBaseUrl;
    v.consent  = settings_.copilotConsent;
    copilotSetupPanel_.setValues (v);
    refreshCopilotKeyStatus();
    if (! CopilotCredentialStore::isSupported())
        copilotSetupPanel_.setKeyStoreSupported (false);

    copilotSetupOpen_ = true;
    layoutCopilotSetup();
}

void MainComponent::closeCopilotSetup()
{
    copilotSetupOpen_ = false;
    layoutCopilotSetup();
}

// Shows the overlay over the left column when it is open, the console is in
// Geek and the column is tall enough to hold every row; hides it otherwise.
void MainComponent::layoutCopilotSetup()
{
    const bool fits = uiMode_ == UiMode::Geek && ! leftColumnBounds_.isEmpty()
                      && leftColumnBounds_.getHeight()
                             >= copilotSetupPanel_.preferredHeightForWidth (leftColumnBounds_.getWidth());

    if (copilotSetupOpen_ && fits)
    {
        copilotSetupPanel_.setBounds (leftColumnBounds_);
        copilotSetupPanel_.resized();
        copilotSetupPanel_.setVisible (true);
        copilotSetupPanel_.toFront (false);
    }
    else
    {
        copilotSetupPanel_.setVisible (false);
    }
}

void MainComponent::askCopilot (juce::String question)
{
    using P = gui::CopilotPanel::State;

    // One process at a time: while the findings run or a question is in flight,
    // asking is ignored (the panel's own buttons are disabled too).
    if (copilotRunner_ != nullptr && copilotRunner_->isBusy())
    {
        showCopilotBusy();
        return;
    }

    const auto logFile = currentSessionLogFile();
    if (logFile == juce::File() || ! logFile.existsAsFile())
    {
        copilotPanel_.setState (P::noLog);
        return;
    }

    const auto& s = settings_;
    if (! copilotUsable())
    {
        copilotPanel_.setState (P::needsSetup);
        return;
    }

    if (copilotRunner_ == nullptr)
        copilotRunner_ = std::make_unique<SidecarRunner>();

    CopilotRequest request;
    request.executable = defaultCopilotExecutable();
    request.sessionLog = logFile;
    request.timeoutMs  = 120000;
    request.question   = std::move (question);
    request.provider   = s.copilotProvider;
    request.model      = s.copilotModel;
    request.baseUrl    = s.copilotProvider == "openai_compatible" ? s.copilotBaseUrl : juce::String();

    juce::Component::SafePointer<MainComponent> self (this);
    if (copilotRunner_->request (std::move (request), [self] (CopilotRunResult result)
        {
            if (self != nullptr)
                gui::applyCopilotAskResult (self->copilotPanel_, result);
        }))
        copilotPanel_.setState (P::asking);
    else
        showCopilotBusy();
}

void MainComponent::showCopilotBusy()
{
    using P = gui::CopilotPanel::State;
    // A run that is genuinely in flight already says so; only a click refused
    // while a cancelled run unwinds needs the one-line notice.
    if (copilotPanel_.state() != P::running && copilotPanel_.state() != P::asking)
        copilotPanel_.setState (P::busy);
}

void MainComponent::analyseWithCopilot()
{
    if (copilotRunner_ != nullptr && copilotRunner_->isBusy())
    {
        showCopilotBusy();
        return;
    }

    const auto logFile = currentSessionLogFile();
    if (logFile == juce::File() || ! logFile.existsAsFile())
    {
        copilotPanel_.setState (gui::CopilotPanel::State::noLog);
        return;
    }

    if (copilotRunner_ == nullptr)
        copilotRunner_ = std::make_unique<SidecarRunner>();

    juce::Component::SafePointer<MainComponent> self (this);
    CopilotRequest request;
    request.executable = defaultCopilotExecutable();
    request.sessionLog = logFile;
    request.timeoutMs  = 30000;

    // False means a run is still in flight or unwinding.
    if (copilotRunner_->request (std::move (request), [self] (CopilotRunResult result)
        {
            if (self != nullptr)
                gui::applyCopilotResult (self->copilotPanel_, result);
        }))
        copilotPanel_.setState (gui::CopilotPanel::State::running);
    else
        showCopilotBusy();
}

bool MainComponent::copilotUsable()
{
    const auto& s = settings_;
    const bool knownProvider = s.copilotProvider == "anthropic" || s.copilotProvider == "openai_compatible";
    return knownProvider && s.copilotConsent && isValidCopilotModel (s.copilotModel)
           && (s.copilotProvider == "anthropic"
                   ? credentialStore().hasKey ("anthropic")
                   : isValidCopilotBaseUrl (s.copilotBaseUrl));
}

std::unique_ptr<AiSupervisor> MainComponent::makeAiSupervisor (std::unique_ptr<AiLauncher> launcher)
{
    AiSupervisor::Environment env;
    env.nowMs = [] { return (std::int64_t) juce::Time::getMillisecondCounterHiRes(); };
    env.launcher = std::move (launcher);
    env.readState = [this] { return readAiState (juce::Time::getMillisecondCounterHiRes()); };
    env.logSink = [this] (const juce::var& v) { if (sessionLogger_.isActive()) sessionLogger_.log (v); };
    env.isAskRunning = [this] { return copilotRunner_ != nullptr && copilotRunner_->isBusy(); };
    // Lane L3b: the apply path reaches a notch only through this door (and only from
    // AiSupervisor::applyShownProposal, which part 2 binds to the APPLY button).
    env.controllerFor = [this] (int slot) -> NotchController*
    {
        return slot >= 0 && slot < kMaxSlots ? notchControllers_[(std::size_t) slot].get() : nullptr;
    };
    // Spend limits survive a restart: the call-start times live in the settings
    // file (wall-clock epoch ms); the supervisor never sees the settings object.
    env.wallMs = [] { return (std::int64_t) juce::Time::currentTimeMillis(); };
    env.loadCallStarts = [this] { return settings_.aiCallStartsMs; };
    env.saveCallStarts = [this] (const std::vector<std::int64_t>& starts)
    {
        settings_.aiCallStartsMs = starts;
        saveSettings();
    };
    auto supervisor = std::make_unique<AiSupervisor> (std::move (env));
    // Lane L3c: a circuit breaker took Act away. ONE path keeps the supervisor, the settings, the panel and the
    // network's gate in step: the requested mode itself becomes Suggest (so the switch never says TU LAI over a
    // supervisor that is not driving), and the saved setting follows.
    supervisor->onModeDemoted = [this] (AiDemotion)
    {
        settings_.aiMode = AiMode::Suggest;
        applyAiMode (AiMode::Suggest);
        saveSettings();
        refreshAiViews();
    };
    // Lane C2: a supervisor rebuilt later (a test swaps the launcher) must keep the
    // network's real ceiling, not fall back to the shipped Shadow one.
    supervisor->setNetworkCeiling (networkAiCeiling (nnAuthority_ == CandidateClassifier::Authority::Assist));
    return supervisor;
}

// copilotUsable() decrypts the key. D20: read ONLY after an event that can change the answer (the setup panel's
// provider / model / address / consent / key edits, a deleted key, a withdrawn consent) -- never on a timer, so a
// session in Off or Shadow does no DPAPI work at all after the first read. The test seam parks the answer.
bool MainComponent::aiUsableNow()
{
    if (aiUsableCheckedMs_ < 0)
    {
        aiUsableCached_ = copilotUsable();
        aiUsableCheckedMs_ = 0;
        ++aiUsableReads_;
    }
    return aiUsableCached_;
}

bool MainComponent::actEngineReady() const
{
    return engine_.getMode() == AudioEngine::Mode::Auto && soundcheckLock_ != SoundcheckLock::Measuring
           && ! soundcheckConfirmPending_;
}

gui::CopilotPanel::ActBlock MainComponent::actBlockNow()
{
    using Block = gui::CopilotPanel::ActBlock;
    const bool openai = settings_.copilotProvider == "openai_compatible";
    if (! aiUsableNow())
        return openai ? Block::NeedsServerAndConsent : Block::NeedsKeyAndConsent;
    if (openai && ! isActBaseUrlAllowed (settings_.copilotBaseUrl))
        return Block::NeedsHttps;
    if (! actEngineReady())
        return Block::NeedsAuto;
    return Block::None;
}

// Lane L3c: the key / consent / provider may have changed (setup panel). Re-read now; if TU LAI is on and the
// preconditions are gone, it ends (the same path as a withdrawn consent). The panel's segment follows.
juce::String MainComponent::currentSetupSignature() const
{
    return settings_.copilotProvider + "|" + settings_.copilotModel + "|" + settings_.copilotBaseUrl;
}

void MainComponent::noteCredentialsMayHaveChanged()
{
    aiUsableCheckedMs_ = -1;
    (void) aiUsableNow();
    // D20: ANY change of provider / model / address while TU LAI is on ends it (the operator confirmed THIS setup),
    // even when the new one is usable; a first sight of the setup is not a change.
    const auto signature = currentSetupSignature();
    const bool setupChanged = actSetupSignature_.isNotEmpty() && signature != actSetupSignature_;
    actSetupSignature_ = signature;
    if (aiSupervisor_ != nullptr && aiSupervisor_->requestedMode() == AiMode::Act
        && (setupChanged || actBlockNow() == gui::CopilotPanel::ActBlock::NeedsKeyAndConsent
            || actBlockNow() == gui::CopilotPanel::ActBlock::NeedsServerAndConsent
            || actBlockNow() == gui::CopilotPanel::ActBlock::NeedsHttps))
        aiSupervisor_->abortAndDropPending();
    refreshAiViews();
}

// Consent withdrawn or a key deleted: the AI must stop NOW. Cancels a call in flight, drops pending triggers and
// forgets the cached "usable" answer so the next read re-reads it. (D20: the answer is cached by EVENT, not by a
// timer; a key removed outside the app is only seen when one of these events fires or the failure breaker trips.)
void MainComponent::stopAiAfterCredentialChange()
{
    aiUsableCheckedMs_ = -1;
    aiUsableCached_ = false;
    if (aiSupervisor_ != nullptr)
        aiSupervisor_->abortAndDropPending();
}

void MainComponent::setAiLauncherForTest (std::unique_ptr<AiLauncher> launcher)
{
    aiSupervisor_->onChanged = nullptr;
    aiSupervisor_->shutdown();
    aiSupervisor_ = makeAiSupervisor (std::move (launcher));
    aiSupervisor_->onChanged = [this] { refreshAiViews(); };
    setAiModeFromSettings();
}

void MainComponent::setAiUsableForTest (bool usable)
{
    // A check time far in the future keeps readAiState() from re-asking the DPAPI store.
    aiUsableCached_ = usable;
    aiUsableCheckedMs_ = std::numeric_limits<std::int64_t>::max() / 2;
    refreshAiViews();   // the TU LAI segment follows the gate at once
}

void MainComponent::loadNetworkModel (const std::function<std::unique_ptr<CandidateClassifier> (juce::String&)>& make)
{
    // Every detector thread is stopped (constructor, or a test that never started
    // them). One instance per controller: score() writes scratch state. If any
    // load fails NO controller keeps a classifier and the app runs as before.
    nnModelName_ = juce::String();
    nnAuthority_ = CandidateClassifier::Authority::Shadow;
    nnAssistThreshold_ = 0.0f;
    for (auto& controller : notchControllers_)
    {
        juce::String error;
        auto classifier = make (error);
        if (classifier == nullptr)
        {
            nnModelName_ = juce::String();
            nnAuthority_ = CandidateClassifier::Authority::Shadow;
            nnAssistThreshold_ = 0.0f;
            for (auto& c : notchControllers_)
                c->setCandidateClassifier (nullptr);
            break;
        }
        nnModelName_ = classifier->modelName();
        nnAuthority_ = classifier->authority();
        nnAssistThreshold_ = classifier->assistThreshold();
        controller->setCandidateClassifier (std::move (classifier));
    }
    if (aiSupervisor_ != nullptr)
        aiSupervisor_->setNetworkCeiling (networkAiCeiling (nnAuthority_ == CandidateClassifier::Authority::Assist));
    refreshNetworkActs();
}

void MainComponent::refreshNetworkActs()
{
    // Lane C2. Everything the network needs to be allowed to act, read on the
    // message thread and pushed to each detector as ONE relaxed atomic. With the
    // shipped model (authority shadow) this is false in every AI mode.
    const bool measuring = soundcheckLock_ == SoundcheckLock::Measuring || soundcheckConfirmPending_;
    const bool mayAct = networkMayAct (settings_.aiMode, nnAuthority_ == CandidateClassifier::Authority::Assist,
                                       engine_.getMode() == AudioEngine::Mode::Auto, measuring);
    for (auto& controller : notchControllers_)
        controller->setNetworkActs (mayAct, nnAssistThreshold_);
}

void MainComponent::applyAiMode (AiMode mode)
{
    // Off really means no AI runs: the shadow classifier is gated off too. The
    // flag only gates the classifier call and its nn_* log fields; no placement
    // or ladder decision reads it.
    for (auto& controller : notchControllers_)
        controller->setShadowScoringEnabled (mode != AiMode::Off);
    refreshNetworkActs();
}

void MainComponent::setAiMode (AiMode mode)
{
    // Lane L3c: TU LAI needs what a supervise call needs (a stored key and data-sharing consent, as copilotUsable()
    // reads them) and a breaker that has not taken it away. The panel greys the segment, but THIS is the gate:
    // a programmatic caller gets the same refusal, and the mode simply stays where it was.
    // D20: also refused up front (never demote + lock) while the engine is not in AUTO, lane M measures or a soundcheck
    // confirmation is pending: the segment is greyed there, and a programmatic caller gets the same answer.
    if (mode == AiMode::Act && (aiSupervisor_->actLocked() || actBlockNow() != gui::CopilotPanel::ActBlock::None))
    {
        refreshAiViews();
        return;
    }
    if (mode == AiMode::Act)   // D20: the operator confirmed THIS provider / model / address
        actSetupSignature_ = currentSetupSignature();
    settings_.aiMode = mode;
    applyAiMode (mode);
    aiSupervisor_->setRequestedMode (mode);   // logs ai_mode, invalidates an in-flight call
    saveSettings();
    refreshAiViews();
}

void MainComponent::refreshAiViews()
{
    if (aiSupervisor_ == nullptr)
        return;

    const auto& supervisor = *aiSupervisor_;
    const auto& proposals = supervisor.proposals();

    // F8: the operator is being asked to confirm TU LAI for THIS provider / model / address; if the setup changes under
    // the question, it is withdrawn (they would be confirming something they never saw).
    {
        const auto signature = currentSetupSignature();
        if (lastSeenSetupSignature_.isNotEmpty() && signature != lastSeenSetupSignature_)
            copilotPanel_.cancelActConfirm();
        lastSeenSetupSignature_ = signature;
    }
    copilotPanel_.setNetworkCanAct (nnAuthority_ == CandidateClassifier::Authority::Assist);   // F4
    copilotPanel_.setActState (actBlockNow(), supervisor.lastDemotion(), supervisor.actLocked());
    copilotPanel_.setAiMode (settings_.aiMode);
    // Nothing to say while idle with no proposals, and nothing while the
    // supervisor is Disabled (mode below GOI Y): the explainer already says what
    // runs, and "AI tat" under "the network scores" would contradict it.
    const auto kind = supervisor.status().kind;
    copilotPanel_.setSupervisorStatus ((kind == AiSupervisor::StatusKind::Idle && proposals.empty())
                                               || kind == AiSupervisor::StatusKind::Disabled
                                           ? juce::String()
                                           : supervisor.statusText());
    copilotPanel_.setProposals (proposals, supervisor.applyVerdicts());
    copilotPanel_.setLedger (supervisor.aiLedger());

    // Ghosts on the chart: the proposals of the DISPLAYED slot, at the depth the
    // notch stands at now (read from the controller's snapshot, as the chart does).
    std::vector<gui::SpectrumView::ProposalGhost> ghosts;
    bool any = false;
    for (const auto& p : proposals)
        any = any || p.slot == displayedSlot_;

    if (any && juce::isPositiveAndBelow (displayedSlot_, (int) notchControllers_.size()))
    {
        auto snap = std::make_unique<NotchController::SnapshotBuffer>();
        notchControllers_[(std::size_t) displayedSlot_]->copySnapshot (*snap);

        for (const auto& p : proposals)
        {
            if (p.slot != displayedSlot_)
                continue;

            for (std::uint32_t i = 0; i < snap->notchCount && i < snap->notches.size(); ++i)
            {
                const auto& n = snap->notches[i];
                if (n.nid == 0 || n.nid != AiSupervisor::localNidOf (p.proposal.nid))
                    continue;

                gui::SpectrumView::ProposalGhost g;
                g.hz = n.frequency;
                g.lane = n.channel;
                g.currentDb = n.depthDB;
                switch (p.proposal.tool)
                {
                    case AiProposal::Tool::Deepen:
                        g.kind = gui::SpectrumView::ProposalGhost::Kind::Deepen;
                        g.targetDb = p.proposal.targetDb;
                        break;
                    case AiProposal::Tool::Hold:    g.kind = gui::SpectrumView::ProposalGhost::Kind::Hold; break;
                    case AiProposal::Tool::Release: g.kind = gui::SpectrumView::ProposalGhost::Kind::Release; break;
                    case AiProposal::Tool::NoAction: continue;
                }
                ghosts.push_back (g);
                break;
            }
        }
    }
    spectrumView_.setProposalGhosts (std::move (ghosts));
}

void MainComponent::setAiModeFromSettings()
{
    applyAiMode (settings_.aiMode);
    aiSupervisor_->setRequestedMode (settings_.aiMode);
}

AiRingRisk MainComponent::heldAiRingRisk (gui::SpectrumView::RingRiskHysteresis& hold, bool valid,
                                          float score, float threshold, double nowMs)
{
    using View = gui::SpectrumView;
    View::RingRisk raw = View::RingRisk::Low;
    if (! valid)
        raw = View::RingRisk::Unavailable;
    else if (score >= threshold)
        raw = View::RingRisk::Critical;
    else if (score >= NotchController::kRiskFreezeFraction * threshold)
        raw = View::RingRisk::Rising;
    switch (hold.apply (raw, nowMs))
    {
        case View::RingRisk::Unavailable: return AiRingRisk::Na;
        case View::RingRisk::Low:         return AiRingRisk::Low;
        case View::RingRisk::Rising:      return AiRingRisk::Rising;
        case View::RingRisk::Critical:    return AiRingRisk::Critical;
    }
    return AiRingRisk::Na;
}

AiStateSnapshot MainComponent::readAiState (double riskNowMs)
{
    AiStateSnapshot out;
    switch (engine_.getMode())
    {
        case AudioEngine::Mode::Bypass:     out.engineMode = AiEngineMode::Bypass; break;
        case AudioEngine::Mode::Soundcheck: out.engineMode = AiEngineMode::Soundcheck; break;
        case AudioEngine::Mode::Auto:       out.engineMode = AiEngineMode::Auto; break;
    }
    out.measuring = soundcheckLock_ == SoundcheckLock::Measuring || soundcheckConfirmPending_;

    const auto logFile = aiLogFileOverrideForTest_ != juce::File() ? aiLogFileOverrideForTest_ : currentSessionLogFile();
    const bool usable = aiUsableNow();   // DPAPI decrypt: not on every tick
    out.configured = logFile != juce::File() && logFile.existsAsFile() && usable;

    out.request.executable = defaultCopilotExecutable();
    out.request.sessionLog = logFile;
    out.request.provider   = settings_.copilotProvider;
    out.request.model      = settings_.copilotModel;
    out.request.baseUrl    = settings_.copilotProvider == "openai_compatible" ? settings_.copilotBaseUrl
                                                                              : juce::String();

    const auto nowMs = (std::int64_t) juce::Time::getMillisecondCounterHiRes();
    std::map<std::uint32_t, std::int64_t> seen;

    for (int slot = 0; slot < kMaxSlots; ++slot)
    {
        if (! engine_.getSlotConfig (slot).enabled)
            continue;

        NotchController::SnapshotBuffer snap {};
        const auto& controller = *notchControllers_[(std::size_t) slot];
        controller.copySnapshot (snap);
        if (snap.sampleRate > 0.0)
        {
            out.sampleRate = snap.sampleRate;
            out.binHz = snap.sampleRate / (double) (2 * (Detector::kNumBins - 1));
        }

        AiStateSlot s;
        s.slot = slot;
        s.hasRingRiskScore = snap.ringRiskValid;
        s.ringRiskScore = snap.ringRiskScore;
        // The level goes through the SAME 750 ms hold as the RING RISK chip
        // (RingRiskHysteresis, kHoldMs): a supervisor tick samples every 500 ms,
        // and the level must agree with the chip. RingRiskHysteresis steps UP
        // immediately and only delays the step DOWN, so the hold stops a level
        // flapping back down; a single Critical frame still expires a release
        // (conservative, intended). "No score" (Unavailable) passes straight
        // through, so Na stays Na.
        s.ringRisk = heldAiRingRisk (aiRiskHold_[(std::size_t) slot], snap.ringRiskValid,
                                     snap.ringRiskScore, snap.ringRiskThreshold, riskNowMs);

        const float sliderCeiling = (float) controller.getNotchDepthDb();
        for (std::uint32_t i = 0; i < snap.notchCount && i < snap.notches.size(); ++i)
        {
            const auto& n = snap.notches[i];
            if (n.nid == 0)
                continue;
            AiStateNotch a;
            a.nid = n.nid; a.lane = n.channel; a.index = n.index;
            a.hz = n.frequency; a.q = n.Q; a.depthDb = n.depthDB;
            // A Detector notch obeys the LIVE slider; the others keep the depth they were set at.
            a.ceilingDb = n.origin == NotchController::Origin::Detector ? sliderCeiling : n.deepestDb;
            a.origin = n.origin; a.placedBy = n.placedBy; a.lastChangedBy = n.lastChangedBy;
            a.held = n.aiHeld; a.supervisorRelease = n.supervisorRelease;   // lane L3b

            // Age as the supervisor has seen it: the snapshot carries none, and
            // NotchController is out of scope for this phase.
            const auto g = AiSupervisor::globalNid (slot, n.nid);
            const auto it = aiNotchFirstSeenMs_.find (g);
            const auto first = it != aiNotchFirstSeenMs_.end() ? it->second : nowMs;
            seen[g] = first;
            a.seenS = (double) (nowMs - first) / 1000.0;
            s.notches.push_back (a);
        }
        out.slots.push_back (std::move (s));
    }
    aiNotchFirstSeenMs_ = std::move (seen);
    return out;
}

juce::File MainComponent::sessionLogFileForTest() const
{
    return sessionLogger_.currentFile();
}

juce::File MainComponent::currentSessionLogFile() const
{
    return sessionLogger_.currentFile();
}

int MainComponent::lastLoadSkippedNotchesForTest() const
{
    return lastLoadSkipped_;
}

void MainComponent::startWorkersIfEngineRunning()
{
    if (! engine_.isRunning())
        return;

    // A controller the restart hooks already launched (checkRestoredDevice ->
    // changeSlotConfig) has had its rate and width set; setWidth()/
    // setSampleRate() are only legal while the thread is stopped (review
    // 2026-11-09 LOW-2), so a running one is left alone.
    const double rate = engine_.getCurrentSampleRateHz();
    for (int i = 0; i < kMaxSlots; ++i)
    {
        auto& controller = *notchControllers_[(std::size_t) i];
        if (controller.isRunning())
            continue;
        controller.setSampleRate (rate);
        controller.setWidth (engine_.getSlotConfig (i).width);
        controller.start();
    }

    // The lane M poll thread follows the DEVICE, exactly as the detectors do:
    // arm() refuses outright while the engine is not running, so there is
    // nothing for it to poll before this point. start() is idempotent.
    soundcheck_.start();
}

bool MainComponent::shouldConfirmClose() const
{
    return ::shouldConfirmClose (engine_.isRunning(), engine_.getMode());
}

void MainComponent::startAudio()
{
    // Task 16: prefer ASIO, but do NOT require it. The plan said "filter to
    // show ASIO devices only"; the ASIO SDK is excluded from this repo for
    // licensing reasons, so on CI and on this dev machine the ASIO type is
    // never registered and an ASIO-only list is empty. Asking the engine for a
    // type that IS registered also matters: AudioEngine's own default is the
    // literal string "ASIO", and JUCE silently keeps whatever type is current
    // when the requested one does not exist.
    //
    // LANE U (spec 3.2 step 3): a SAVED driver type wins when it is registered
    // here; otherwise the same default as before. The saved device name rides
    // with it -- under the wrong type it would name nothing.
    const auto types = engine_.getAvailableDeviceTypeNames();
    const auto& saved = settings_.device;
    const bool restoringDevice = settingsFile_ != juce::File() && saved.type.isNotEmpty()
                              && types.contains (saved.type);

    engine_.setAudioDeviceType (restoringDevice ? saved.type
                                                : gui::chooseDefaultDeviceType (types));
    if (restoringDevice)
        engine_.setAudioDevice (saved.name);

    engine_.start();
    audioStarted_ = true;

    // If JUCE fell back to another device, the restored routing comes off
    // here. changeSlotConfig restarts only the slot it edits (and only when the
    // engine runs), and does not save: checkRestoredDevice saves ONCE after its
    // loop, which writes back the routing read from disk (deviceMismatch_).
    if (settingsFile_ != juce::File() && saved.type.isNotEmpty())
        checkRestoredDevice (engine_.getCurrentDeviceType(), engine_.getCurrentDeviceName());

    // The device is open: the detectors can start pumping -- but only if it
    // really opened (review 2026-11-09 item (a)): with no device nothing feeds
    // the taps and eight spinning threads are pure idle CPU.
    startWorkersIfEngineRunning();

    // LANE U (spec 3.2 step 5): the saved rate and buffer, each a device
    // restart, so each goes through the SAME 6.5 hooks DevicePanel's own
    // setters use. Not on a mismatched device: those numbers belong to the
    // interface that is not here.
    if (restoringDevice && ! deviceMismatch_ && engine_.isRunning())
    {
        const auto restart = [this] (auto&& change)
        {
            devicePanel_.onBeforeRestart();
            const bool ok = change();
            devicePanel_.onAfterRestart();
            return ok;
        };

        if (saved.sampleRate > 0.0 && saved.sampleRate != engine_.getCurrentSampleRateHz())
            if (! restart ([&] { return engine_.setSampleRate (saved.sampleRate); }))
                showMessage (gui::refusedSampleRateMessage (saved.sampleRate,
                                                            engine_.getCurrentSampleRateHz()));

        if (saved.bufferSize > 0)
            if (! restart ([&] { return engine_.setBufferSize (saved.bufferSize); }))
                showMessage (juce::String::fromUTF8 ("Sound card t\xe1\xbb\xab ch\xe1\xbb\x91i buffer \xc4\x91\xc3\xa3 l\xc6\xb0u (")
                             + juce::String (saved.bufferSize) + ").");
    }

    // Only now do getAvailableSampleRates() and getAvailableBufferSizes()
    // return anything.
    devicePanel_.refresh();
    // Same for the routing table's channel names: empty until the device is
    // open, which is why refresh() has to run again here.
    slotPanel_.refresh();
    refreshStatus();
}

//==============================================================================
// LANE U (spec 2026-10-18 section 3.2) -- settings memory and the UI modes.

void MainComponent::enableSettings (const juce::File& file)
{
    settingsFile_ = file;

    const auto loaded = az::host::loadHostSettings (file);
    settingsMayOverwrite_ = loaded.mayOverwrite;

    if (loaded.error.isNotEmpty())
    {
        juce::Logger::writeToLog ("MainComponent: " + loaded.error);
        showMessage (juce::String::fromUTF8 ("Kh\xc3\xb4ng \xc4\x91\xe1\xbb\x8d\x63 \xc4\x91\xc6\xb0\xe1\xbb\xa3\x63 c\xe1\xba\xa5u h\xc3\xacnh \xc4\x91\xc3\xa3 l\xc6\xb0u; d\xc3\xb9ng m\xe1\xba\xb7\x63 \xc4\x91\xe1\xbb\x8bnh."));
    }

    settings_ = appSettingsFromHost (loaded.settings);

    // Q11: no file yet, but presets exist -- a 1.3.x tester, who knows the
    // console. Only a genuinely fresh machine opens in Dumb.
    if (! file.existsAsFile() && loaded.error.isEmpty())
        settings_.uiMode = PresetManager::getPresetDirectory().isDirectory() ? UiMode::Geek
                                                                            : UiMode::Dumb;

    // Spec 3.2 step 2: into the STOPPED engine, so no restart cycle is needed;
    // startAudio() sizes every detector from getSlotConfig(). The channel check
    // waits for a real channel count (restorePending_).
    if (settings_.hasRouting && ! engine_.isRunning())
    {
        for (int i = 0; i < kMaxSlots; ++i)
            engine_.setSlotConfig (i, settings_.slots[(std::size_t) i]);

        restorePending_ = true;
        slotPanel_.refresh();
    }

    setUiMode (settings_.uiMode);

    // The supervisor was built (in the constructor) before settings_ held the
    // saved call starts: merge them in now so the hourly cap survives a restart.
    if (aiSupervisor_ != nullptr)
        aiSupervisor_->reloadPersistedState();

    // Lane L3a: the saved AI mode. enableSettings() runs BEFORE
    // startSessionLog() (src/main.cpp), so session_start's `ai_mode` already
    // reads the loaded value; this pushes it to the supervisor and controllers.
    setAiModeFromSettings();
}

void MainComponent::checkRestoredDevice (const juce::String& openType, const juce::String& openName)
{
    const auto& saved = settings_.device;

    // An empty saved name means "the driver's default" and any device of the
    // saved type satisfies it.
    const bool same = openType == saved.type
                   && (saved.name.isEmpty() || openName == saved.name);

    if (same)
        return;

    // Q12: the saved routing does not run on an interface nobody chose. Every
    // slot comes off; the memory itself is kept for when the card comes back.
    deviceMismatch_     = true;
    mismatchDeviceName_ = openName;
    restorePending_     = false;

    for (int i = 0; i < kMaxSlots; ++i)
    {
        auto c = engine_.getSlotConfig (i);
        if (! c.enabled)
            continue;
        c.enabled = false;
        changeSlotConfig (i, c);   // THE path; deviceMismatch_ is already set,
                                   // so the save below keeps the memory
    }
    saveSettings();   // once per batch (HW-174.Q3)
    slotPanel_.refresh();

    showMessage (juce::String::fromUTF8 ("Kh\xc3\xb4ng th\xe1\xba\xa5y ")
                 + (saved.name.isNotEmpty() ? saved.name : saved.type)
                 + juce::String::fromUTF8 (". C\xe1\xba\xa7n c\xc3\xa0i \xc4\x91\xe1\xba\xb7t l\xe1\xba\xa1i."));
}

bool MainComponent::openDeviceIsRemembered (const juce::String& openType,
                                            const juce::String& openName) const
{
    const auto& remembered = settings_.device;
    return remembered.type.isEmpty()
        || (openType == remembered.type
            && (remembered.name.isEmpty() || openName == remembered.name));
}

void MainComponent::restoreRememberedRouting (const juce::String& openName)
{
    // Round 3: a save while the mismatch is still set writes the memory back
    // unchanged; clearing the flag first would make a save store slots 1-7 as
    // off -- to disk AND into settings_, which the loop then reads back. So: a
    // local copy, the flag held until the loop is done, one save after.
    // (changeSlotConfig itself no longer saves; HW-174.Q3.)
    const auto rememberedSlots = settings_.slots;
    deviceMismatch_ = true;
    // resolveMismatchAfterRestart clears the flag whenever the open card
    // differs from mismatchDeviceName_ -- and the remembered card always does.
    // Point it at the open card so the flag really holds (round 4).
    mismatchDeviceName_ = openName;
    for (int i = 0; i < kMaxSlots; ++i)
        changeSlotConfig (i, rememberedSlots[(std::size_t) i]);

    deviceMismatch_ = false;
    restorePending_ = true;
    saveSettings();
    slotPanel_.refresh();
    refreshDumbView();
}

void MainComponent::resolveMismatchAfterRestart (const juce::String& openType,
                                                 const juce::String& openName,
                                                 const bool running)
{
    // The operator picked a device other than the one JUCE fell back to: that
    // is a deliberate choice, and the memory may follow it -- unless the card
    // picked is the REMEMBERED one coming back (review 2026-11-09, MEDIUM-1),
    // in which case clearing the flag alone would let the next save write the
    // all-off routing over the file. Its routing is re-applied instead. While
    // the wizard is open nothing is decided: its HUY does the same on close.
    if (! deviceMismatch_ || ! running || openName == mismatchDeviceName_)
        return;

    if (! setupWizard_.isOpen() && settings_.hasRouting
        && openDeviceIsRemembered (openType, openName))
    {
        restoreRememberedRouting (openName);
        return;
    }

    deviceMismatch_ = false;
}

void MainComponent::validateRestoredSlots (const int numIn, const int numOut)
{
    restorePending_ = false;

    // Spec invariant 7: against a count of 0 every slot is "invalid", so this
    // must never run without one.
    if (numIn <= 0 || numOut <= 0)
    {
        jassertfalse;
        return;
    }

    int disabled = 0;
    for (int i = 0; i < kMaxSlots; ++i)
    {
        auto c = engine_.getSlotConfig (i);
        if (! c.enabled || slotConfigIsValid (c, numIn, numOut))
            continue;

        // DISABLED, never clamped: a clamped channel is a mic routed to an
        // output nobody picked.
        c.enabled = false;
        changeSlotConfig (i, c);
        ++disabled;
    }

    if (disabled > 0)
    {
        saveSettings();   // once per batch (HW-174.Q3)
        slotPanel_.refresh();
        showMessage (juce::String (disabled)
                     + juce::String::fromUTF8 (" \xc4\x91\xc6\xb0\xe1\xbb\x9dng \xc4\x91\xc3\xa3 l\xc6\xb0u kh\xc3\xb4ng kh\xe1\xbb\x9b\x70 sound card, \xc4\x91\xc3\xa3 t\xe1\xba\xaft."));
    }
}

bool MainComponent::saveSettings()
{
    if (settingsFile_ == juce::File() || ! settingsMayOverwrite_)
        return false;

    AppSettings out = settings_;
    out.uiMode = uiMode_;

    // Spec 3.2 "never erase the memory": while the saved device is missing,
    // or nothing opened at all, the device and routing read from disk are
    // written back untouched. Only a device that is actually running and is
    // the one the operator chose replaces them.
    const bool deviceIsTheChosenOne = engine_.isRunning() && ! deviceMismatch_
                                   && engine_.getLastDeviceError().isEmpty();

    if (deviceIsTheChosenOne)
    {
        out.device.type       = engine_.getCurrentDeviceType();
        out.device.name       = engine_.getCurrentDeviceName();
        out.device.sampleRate = engine_.getCurrentSampleRateHz();
        out.device.bufferSize = engine_.getCurrentBufferSize();

        // Still waiting to check the restored routing against the channels?
        // Then the engine holds exactly what was read; writing it is a no-op,
        // and writing "after the check" would be a guess.
        out.hasRouting = true;
        for (int i = 0; i < kMaxSlots; ++i)
            out.slots[(std::size_t) i] = engine_.getSlotConfig (i);
    }

    if (! az::host::saveHostSettings (settingsFile_, appSettingsToHost (out)))
        return false;

    settings_ = out;
    ++settingsWriteCount_;
    return true;
}

void MainComponent::openSetupWizard()
{
    if (soundcheckLock_ != SoundcheckLock::None || soundcheckConfirmPending_)
    {
        showMessage (juce::String::fromUTF8 ("\xc4\x90" "ang \xc4\x91o ph\xc3\xb2ng \xe2\x80\x94 c\xc3\xa0i \xc4\x91\xe1\xba\xb7t sau khi xong."));
        return;
    }

    wizardChangedDevice_    = false;
    wizardSnapshot_         = settings_;
    wizardSnapshotMismatch_ = deviceMismatch_;
    ++wizardGeneration_;
    setupWizard_.setBounds (getLocalBounds());
    setupWizard_.open();
}

void MainComponent::applyWizardResult (const SlotConfig& slot0)
{
    // THE routing path (B-6): restart cycle, setWidth, mode gating.
    changeSlotConfig (0, slot0);
    for (int i = 1; i < kMaxSlots; ++i)
    {
        auto c = engine_.getSlotConfig (i);
        if (! c.enabled)
            continue;
        c.enabled = false;
        changeSlotConfig (i, c);
    }

    // Set up by hand on this device: it is now the device and the routing to
    // remember.
    deviceMismatch_ = false;
    restorePending_ = false;
    slotPanel_.refresh();
    setupWizard_.close();
    ++wizardGeneration_;
    saveSettings();
    refreshDumbView();
}

void MainComponent::setUiMode (const UiMode mode)
{
    uiMode_ = mode;

    // The wizard belongs to Dumb; leaving for Geek is a cancel.
    if (mode == UiMode::Geek && setupWizard_.isOpen())
        setupWizard_.cancel();

    const bool dumb = mode == UiMode::Dumb;
    dumbView_.setVisible (dumb);
    simpleModeButton_.setVisible (! dumb);
    if (dumb)
        closeCopilotSetup();

    if (dumb)
    {
        dumbView_.toFront (false);
        refreshDumbView();
    }

    saveSettings();
}

gui::DumbInputs MainComponent::buildDumbInputs() const
{
    gui::DumbInputs in;

    const int numIn  = engine_.getNumInputChannels();
    const int numOut = engine_.getNumOutputChannels();
    const auto slot0 = engine_.getSlotConfig (0);

    in.configured = engine_.isRunning() && ! deviceMismatch_
                 && engine_.getLastDeviceError().isEmpty()
                 && slot0.enabled && slotConfigIsValid (slot0, numIn, numOut);

    const auto mode = engine_.getMode();
    in.bypassed = mode == AudioEngine::Mode::Bypass;
    in.autoMode = mode == AudioEngine::Mode::Auto;

    // updateMeasureEnabled's predicate, verbatim -- one condition, two consoles.
    in.measureAllowed = soundcheckLock_ == SoundcheckLock::None && ! soundcheckConfirmPending_;

    // Lane L3c (D9): a read-only label while the LLM is really driving; there is no switch in Dumb mode.
    in.aiActing = aiSupervisor_ != nullptr && aiSupervisor_->effectiveLlmMode() == AiMode::Act;

    using PanelMode = gui::SoundcheckPanel::Mode;
    switch (soundcheckPanel_.getMode())
    {
        case PanelMode::Hidden:  in.phase = gui::DumbInputs::Phase::Idle;      break;
        case PanelMode::Running: in.phase = gui::DumbInputs::Phase::Measuring; break;
        case PanelMode::Results:
            in.phase       = gui::DumbInputs::Phase::Results;
            in.resultCount = soundcheckPanel_.getModel().hotSpots;
            break;
        case PanelMode::Applied:
            in.phase       = gui::DumbInputs::Phase::Applied;
            in.resultCount = soundcheckPanel_.getModel().placed;
            break;
    }

    using Risk = gui::SpectrumView::RingRisk;
    switch (dumbRisk_)
    {
        case Risk::Unavailable: in.risk = gui::DumbInputs::Risk::Unavailable; break;
        case Risk::Low:         in.risk = gui::DumbInputs::Risk::Low;         break;
        case Risk::Rising:      in.risk = gui::DumbInputs::Risk::Rising;      break;
        case Risk::Critical:    in.risk = gui::DumbInputs::Risk::Critical;    break;
    }

    for (int i = 0; i < kMaxSlots; ++i)
    {
        if (! engine_.getSlotConfig (i).enabled)
            continue;
        NotchController::SnapshotBuffer snap {};
        notchControllers_[(std::size_t) i]->copySnapshot (snap);
        in.notchCount += (int) snap.notchCount;
    }

    return in;
}

void MainComponent::refreshDumbView()
{
    // The worst slot, through the same band function and a hold of its own.
    int slot = -1;
    const auto worst = worstRingRiskSnapshot (slot);
    dumbRisk_ = dumbRiskHold_.apply (slot < 0 ? gui::SpectrumView::RingRisk::Unavailable
                                              : gui::SpectrumView::riskForScore (worst),
                                     juce::Time::getMillisecondCounterHiRes());

    dumbView_.setInputs (buildDumbInputs(), statusMessage_);
}

void MainComponent::requestMode (AudioEngine::Mode mode)
{
    // Soundcheck sets the mode and nothing else. The specified countdown is NOT
    // implemented, deliberately: owner decision D-06 freezes the detector's
    // timers while the tap is dead, so a GUI-side wall-clock juce::Timer would
    // disagree with a frozen detector and show a countdown that does not match
    // what the app is doing. The remaining time has to come from the detector's
    // getSoundcheckSecondsRemaining() (bridge design section 4), which does not
    // exist yet.
    const auto modeBefore = engine_.getMode();
    engine_.setMode (mode);
    refreshNetworkActs();   // lane C2: BYPASS / SOUNDCHECK disarm the network at once
    modeBar_.setDisplayedMode (engine_.getMode());
    // L3a: an engine-mode change makes an in-flight answer stale. L3c: a REAL change also ends Act for the session
    // (pressing the mode that is already on is not a change).
    if (engine_.getMode() != modeBefore)
        aiSupervisor_->noteWorldEvent (AiDemotion::EngineOrMeasuring);
    else
        aiSupervisor_->invalidate();

    {
        auto v = SessionLogger::makeEvent ("mode");
        v.getDynamicObject()->setProperty ("mode", modeName (engine_.getMode()));
        sessionLogger_.log (v);
    }

    // KD-9 detection gating lives HERE because this is the one object that owns
    // both the mode controls and the controllers: Bypass must never place a
    // notch, Soundcheck detects for its 15 s live-time window (KD-7 exempts its
    // notches from auto-release), Auto detects continuously. Applied to every
    // slot the engine has enabled -- a disabled slot has no live chain to
    // protect and its controller must stay silent.
    for (int i = 0; i < kMaxSlots; ++i)
        applyModeGating (i);
    refreshAiViews();   // D20: TU LAI is selectable only in AUTO; the switch follows at once, not at the next tick
}

void MainComponent::applyModeGating (int slotIndex)
{
    if (slotIndex < 0 || slotIndex >= kMaxSlots)
        return;

    auto& controller = *notchControllers_[(std::size_t) slotIndex];

    // A DISABLED SLOT IS GATED OFF, not skipped (lane M round 2, I-2). It used
    // to return here, which was harmless while nothing ever armed detection
    // behind this function's back -- and then lane M's restore did exactly
    // that, with one unconditional store per slot (inv 17 allows it nothing
    // else). A disabled slot has no live chain to protect, and a detector
    // scoring one is a notch waiting to be placed in a chain nobody is
    // listening to.
    if (! engine_.getSlotConfig (slotIndex).enabled)
    {
        controller.setDetectionActive (false);
        return;
    }

    switch (engine_.getMode())
    {
        case AudioEngine::Mode::Bypass:
            controller.setDetectionActive (false);
            break;
        case AudioEngine::Mode::Auto:
            controller.setDetectionActive (true);
            break;
        case AudioEngine::Mode::Soundcheck:
            controller.startSoundcheck();
            break;
    }
}

void MainComponent::abortSoundcheckForRestart()
{
    // LANE M FIRST (F15). audioDeviceAboutToStart() clears EVERY ring, and
    // that is only legal with "no producer and no consumer running"
    // (LockFreeRingBuffer.h) -- micCapture_ joined that block in Task 5, and
    // the lane M thread is its consumer. abortAndJoin() requests the stop,
    // JOINS, and only then stands the run down, so the caller is the one
    // thread left inside the machine (C-2).
    //
    // It is also the moment that makes the injected callbacks safe to touch
    // again (I-10) -- not that this hook touches them.
    // C-1 (round 2). EVERY CONFIRMATION ASKED BEFORE THIS POINT IS NOW
    // STALE, and the state checks alone cannot see that: with the machine
    // Idle and the box open, this hook tears the console down and puts the
    // lock back to None, so a later OK would find "Idle, unlocked, fine"
    // and arm with targets captured against the PREVIOUS device's routing.
    ++soundcheckConsoleGeneration_;

    // WAS THERE A MEASUREMENT TO LOSE? Mode::Applied is NOT one (review
    // M-2): the run is over, its proposals are placed, and the report on
    // screen is a record of work already done. Saying "your measurement was
    // stopped" there is a lie about something that finished successfully.
    const bool wasMeasuring =
        soundcheck_.getState() != SoundcheckController::State::Idle
        || soundcheckPanel_.getMode() == gui::SoundcheckPanel::Mode::Running;

    const bool idle = soundcheck_.abortAndJoin();

    if (! idle)
    {
        // The machine did NOT reach Idle after a request-join-stand-down.
        // That is not "your measurement was cancelled", it is a state this
        // code believes impossible -- the poll thread is joined and the
        // caller is the only thread left (C-2). A DIFFERENT sentence,
        // because the operator's next move is different: check the device
        // before measuring again (review M-4).
        jassertfalse;
        showMessage (juce::String::fromUTF8 (kScRestartJoinFailed));
    }
    else if (wasMeasuring)
    {
        // A restart the operator did not ask for CAN happen (the spec says
        // so), so it aborts rather than being locked out -- but a
        // measurement that vanished has to SAY it vanished, or the operator
        // waits for results that will never come.
        showMessage (juce::String::fromUTF8 (kScAbortedByRestart));
    }

    // Unlock, hand detection back to the mode, put the strip away. A run
    // torn down by a device change has no results worth showing.
    endSoundcheckSession (gui::SoundcheckPanel::Mode::Hidden);
}

bool MainComponent::slotEditDisturbsSoundcheck (int slotIndex, const SlotConfig& next) const
{
    const auto state = soundcheck_.getState();

    if (state == SoundcheckController::State::Idle)
    {
        // Nothing measuring, but a confirmation asked against the old routing
        // or a results/applied strip computed against it is now stale.
        return soundcheckLock_ != SoundcheckLock::None || soundcheckConfirmPending_;
    }

    // Results / Abort: no target is being measured, the strip is about to
    // become stale -- tear it down like any restart does.
    if (state == SoundcheckController::State::Results
        || state == SoundcheckController::State::Abort)
        return true;

    // A run is measuring one (slot, lane, out, in). Leave it alone unless this
    // edit touches that slot, or moves any lane of the edited slot (before or
    // after the edit) onto the measured input or output channel. When the
    // target cannot be identified, abort -- the safe answer.
    const auto targets = buildSoundcheckTargets();
    const int  index   = soundcheck_.getCurrentTargetIndex();
    if (index < 0 || index >= (int) targets.size())
        return true;

    const auto& t = targets[(std::size_t) index];
    if (t.slot == slotIndex)
        return true;

    const auto touches = [&t] (const SlotConfig& c)
    {
        if (! c.enabled)
            return false;
        for (int lane = 0; lane < kMaxSlotLanes; ++lane)
            if (c.inputChannels[lane] == t.inChannel || c.outputChannels[lane] == t.outChannel)
                return true;
        return false;
    };
    return touches (engine_.getSlotConfig (slotIndex)) || touches (next);
}

void MainComponent::changeSlotConfig (int slotIndex, const SlotConfig& config)
{
    // Owner HW-174.Q3 = A (review 2026-11-09 MEDIUM-3): a routing edit of ONE
    // slot restarts ONLY that slot's detector. AudioEngine::setSlotConfig is a
    // handful of relaxed atomics -- no device restart, no ring clear -- so the
    // only bridge 6.5 obligation is this slot's own: its consumer is joined
    // before anything of its rings/state is touched. The other seven detectors
    // keep running with their room memory and ring-risk history; a device,
    // rate or driver restart (the paired hooks) still resets all eight.
    //
    // This does NOT save: batch callers save once at the end, and the
    // interactive path (slotPanel_.onSlotConfigChanged) saves once itself.
    if (slotIndex < 0 || slotIndex >= kMaxSlots)
        return;

    // Decide on the soundcheck BEFORE anything moves: the answer depends on
    // the routing as it still is.
    const bool abortSoundcheck = slotEditDisturbsSoundcheck (slotIndex, config);
    if (abortSoundcheck)
        abortSoundcheckForRestart();

    auto& controller = *notchControllers_[(std::size_t) slotIndex];
    const bool wasRunning = controller.isRunning();
    controller.stop (1000);

    engine_.setSlotConfig (slotIndex, config);

    // This slot's rings may hold audio from the OLD routing. This thread is
    // now their only consumer; the other slots' consumers are untouched.
    engine_.discardTapBacklog (slotIndex);

    controller.setSampleRate (engine_.getCurrentSampleRateHz());
    controller.setWidth (engine_.getSlotConfig (slotIndex).width);

    // Like startWorkersIfEngineRunning(): no thread where none ran and no
    // device feeds it.
    // EXCEPT while a driver reset's all-eight relaunch is queued: starting one
    // controller now would make that relaunch think an app restart already ran
    // and leave the other seven stopped. It starts all eight with the current
    // rate and width, which were applied just above.
    if (! driverRelaunchQueued_ && (wasRunning || engine_.isRunning()))
        controller.start();

    // abortAndJoin() leaves the poll thread stopped (SoundcheckController.h).
    if (abortSoundcheck)
        soundcheck_.start();

    // The restart cycle restores widths and threads but NOT the detection
    // gate. A slot enabled or re-mapped while Auto/Soundcheck is already
    // running would otherwise stay DEAF until the next mode request --
    // protection shown on screen that does not exist in the chains. Re-arm it
    // to whatever the current mode says, right now. EXCEPT while a lane M run
    // is measuring: detection is deliberately off on every slot then, and
    // endSoundcheckSession() regates them all when the run ends.
    if (soundcheckLock_ != SoundcheckLock::Measuring)
        applyModeGating (slotIndex);
}

//==============================================================================
// LANE M Task 10 -- the DO flow. MESSAGE THREAD, every line of it.

std::vector<SoundcheckController::Target> MainComponent::buildSoundcheckTargets() const
{
    std::vector<SoundcheckController::Target> targets;
    targets.reserve ((std::size_t) kMaxSlots * (std::size_t) kMaxSlotLanes);

    for (int slot = 0; slot < kMaxSlots; ++slot)
    {
        const auto cfg = engine_.getSlotConfig (slot);

        if (! cfg.enabled)
            continue;

        // NOT deduplicated by output channel. Two slots feeding one output are
        // two DIFFERENT loops -- different microphones round the same speaker --
        // and each one's notches belong to its own slot. The spec's worst case
        // (8 stereo slots, 16 outputs, ~72 s) is exactly this count.
        const int lanes = juce::jlimit (0, kMaxSlotLanes, cfg.width);

        for (int lane = 0; lane < lanes; ++lane)
        {
            SoundcheckController::Target t;
            t.slot       = slot;
            t.lane       = lane;
            t.inChannel  = cfg.inputChannels[lane];
            t.outChannel = cfg.outputChannels[lane];
            targets.push_back (t);
        }
    }

    return targets;
}

SoundcheckController::RunParams MainComponent::buildSoundcheckRunParams() const
{
    // EVERYTHING A RUN NEEDS, READ HERE, ONCE, AND HANDED OVER FROZEN. A
    // threshold that moved mid-run would score channel 1 and channel 9 of one
    // measurement on two different rulers, and nobody reading the log could
    // tell (SoundcheckController.h, "RunParams IS FROZEN FOR THE RUN").
    const auto& tuning = *notchControllers_[0];

    SoundcheckController::RunParams params;
    // A PEAKINESS RATIO read live from the detector, so lane M's gate cannot
    // drift away from the detector's own (N1). Never a 0..1 score.
    params.noiseFloorGate    = tuning.getPeakinessThreshold();
    params.peak              = SoundcheckController::kSoundcheckMaxPeak;
    params.sampleRate        = engine_.getCurrentSampleRateHz();
    params.numInputChannels  = engine_.getNumInputChannels();
    params.numOutputChannels = engine_.getNumOutputChannels();
    // THE RUNNING PRESET'S CEILING -- the shallowest cut this run may propose.
    // Without it SoundcheckCandidates::Input::ceilingDb keeps its NaN "unset"
    // default and the run produces marks with no proposals at all, which reads
    // downstream as an excellent room (Task 3 I-3). Note that arm() cannot save
    // us from forgetting this line: a defaulted 0.0 is FINITE and passes its
    // isfinite() check, which is why a test asserts the value itself.
    params.ceilingDb         = tuning.getNotchDepthDb();
    params.notchQ            = tuning.getNotchQ();
    return params;
}

int MainComponent::distinctOutputCount (const std::vector<SoundcheckController::Target>& targets)
{
    // At most kMaxSlots * kMaxSlotLanes = 16 targets, so the quadratic scan is
    // cheaper than the allocation it replaces -- and the comment now matches the
    // code, which the first version did not: it claimed "no allocation" over a
    // std::vector.
    int count = 0;

    for (std::size_t i = 0; i < targets.size(); ++i)
    {
        bool seenEarlier = false;

        for (std::size_t j = 0; j < i; ++j)
            seenEarlier = seenEarlier || targets[j].outChannel == targets[i].outChannel;

        if (! seenEarlier)
            ++count;
    }

    return count;
}

juce::String MainComponent::soundcheckConfirmText (const int passCount, const int distinctOutputs)
{
    // Every number DERIVED, never re-typed: the dialog and the machine's own
    // deadlines cannot disagree (SoundcheckController.h kPerTargetMs).
    const double peakDbfs =
        20.0 * std::log10 (juce::jmax ((double) SoundcheckController::kSoundcheckMaxPeak, 1.0e-9));
    const double perPassSec = SoundcheckController::kPerTargetMs / 1000.0;
    const int    passes     = juce::jmax (0, passCount);
    const int    outputs    = juce::jlimit (0, passes, distinctOutputs);
    // THE PASSES, not the channels: a channel two slots feed goes quiet twice,
    // and the machine spends the time twice (review M-1).
    const double totalSec   = perPassSec * (double) passes;

    return juce::String::fromUTF8 (kScConfirmHead)
         + juce::String (juce::roundToInt (-peakDbfs))
         + juce::String::fromUTF8 (kScConfirmHead2)
         + juce::String::fromUTF8 (kScConfirmSilence)
         + juce::String (perPassSec, 1)
         + juce::String::fromUTF8 (kScConfirmSilence2)
         + juce::String (passes)
         + juce::String::fromUTF8 (kScConfirmPasses)
         + juce::String (outputs)
         + juce::String::fromUTF8 (kScConfirmTotal)
         + juce::String (totalSec, 1)
         + juce::String::fromUTF8 (kScConfirmTotal2)
         + juce::String::fromUTF8 (kScConfirmDetectionOff);
}

NotchController::SnapshotBuffer MainComponent::worstRingRiskSnapshot (int& slotOut) const
{
    // THE WORST VALID SNAPSHOT over every slot the run can touch (final review
    // I-2). Reading only the DISPLAYED slot was a real hole: arm() disarms
    // detection on EVERY slot and buildSoundcheckTargets() sweeps EVERY enabled
    // slot, so a room ringing on slot 1 while the console showed slot 0 was
    // swept anyway -- with the one detector that could have caught it already
    // switched off.
    //
    // The displayed slot stays in the set even when it is disabled, so this can
    // only ever refuse MORE runs than the old read did, never fewer. A gate is
    // not somewhere to trade safety for tidiness (global rule 10).
    //
    // ringRiskValid == false is skipped rather than compared: an unscored
    // detector publishes score 0.0f, and letting that win a max() would hide a
    // real reading behind a slot that has never measured anything.
    NotchController::SnapshotBuffer worst {};
    slotOut = -1;

    for (int slot = 0; slot < kMaxSlots; ++slot)
    {
        if (! engine_.getSlotConfig (slot).enabled && slot != displayedSlot_)
            continue;

        NotchController::SnapshotBuffer snap {};
        notchControllers_[(std::size_t) slot]->copySnapshot (snap);

        if (! snap.ringRiskValid)
            continue;

        if (slotOut < 0 || snap.ringRiskScore > worst.ringRiskScore)
        {
            worst   = snap;
            slotOut = slot;
        }
    }

    return worst;
}

juce::String MainComponent::soundcheckRefusalMessage (const SoundcheckController::Refusal r)
{
    switch (r)
    {
        case SoundcheckController::Refusal::None:               break;
        case SoundcheckController::Refusal::EngineNotRunning:   return juce::String::fromUTF8 (kScEngineNotRunning);
        case SoundcheckController::Refusal::NoChannels:         return juce::String::fromUTF8 (kScNoChannels);
        case SoundcheckController::Refusal::SlotDisabled:       return juce::String::fromUTF8 (kScSlotDisabled);
        case SoundcheckController::Refusal::InvalidChannelPair: return juce::String::fromUTF8 (kScInvalidChannelPair);
        case SoundcheckController::Refusal::RingRiskRising:     return juce::String::fromUTF8 (kScRingRiskRising);
        case SoundcheckController::Refusal::InvalidParams:      return juce::String::fromUTF8 (kScInvalidParams);
        case SoundcheckController::Refusal::AlreadyRunning:     return juce::String::fromUTF8 (kScAlreadyRunning);
        case SoundcheckController::Refusal::RampOutPending:     return juce::String::fromUTF8 (kScRampOutPending);
    }

    // Same fallthrough discipline as originName/reasonName above: an enumerator
    // added without a sentence here says so, rather than silently reusing
    // somebody else's reason.
    return juce::String::fromUTF8 (kScUnknownRefusal);
}

void MainComponent::beginSoundcheck()
{
    // ONE DIALOG AT A TIME (review I-2). Two stacked confirmations are two
    // arms: the second OK arrives against targets the first already consumed,
    // and arm() would either refuse (AlreadyRunning) with the operator
    // believing they started something, or -- if the first run had already
    // finished -- start a SECOND sweep nobody asked for. ModeRail::
    // handleClearAllClicked carries exactly this guard for exactly this reason.
    if (soundcheckConfirmPending_)
    {
        // A dead button that also says nothing is a button the operator presses
        // twice and then distrusts. DO is disabled here too (updateMeasureEnabled
        // shares this exact condition), so this only fires when something drove
        // the callback directly -- but it costs one line to be honest about it.
        showMessage (juce::String::fromUTF8 (kScConfirmAlreadyOpen));
        return;
    }

    if (soundcheck_.getState() != SoundcheckController::State::Idle)
    {
        showMessage (juce::String::fromUTF8 (kScAlreadyRunning));
        return;
    }

    // A DEVICE ERROR LATCHES until a successful start() (AudioEngine), so an
    // arm here would abort within a poll or two with nothing said. Surface it
    // BEFORE the dialog: the operator is being asked to drop their master for a
    // measurement that cannot happen.
    const auto deviceError = engine_.getLastDeviceError();
    if (deviceError.isNotEmpty())
    {
        showMessage (juce::String::fromUTF8 (kScDeviceError) + deviceError);
        return;
    }

    const auto targets = buildSoundcheckTargets();

    // THE WORST RISK IN THE RIG, not the one on screen (final review I-2). The
    // chip answers "what is the slot I am monitoring doing"; this question is
    // "is it safe to silence a whole output and blind every detector for 72
    // seconds", and the answer has to cover every chain the run touches.
    int        riskSlot = -1;
    const auto risk     = worstRingRiskSnapshot (riskSlot);

    const auto refusal = soundcheck_.preflight (targets, risk);
    if (refusal != SoundcheckController::Refusal::None)
    {
        showMessage (soundcheckRefusalMessage (refusal));
        return;
    }

    if (soundcheckConfirmHook == nullptr)
    {
        // NO HOOK MEANS NO RUN. The alternative -- arming an unconfirmed sweep
        // because the dialog was missing -- is the one failure mode this
        // confirmation exists to prevent.
        showMessage (juce::String::fromUTF8 (kScNoConfirmHook));
        return;
    }

    askForSoundcheckConfirmation (targets);
}

void MainComponent::askForSoundcheckConfirmation (
    const std::vector<SoundcheckController::Target>& targets)
{
    if (soundcheckConfirmPending_ || soundcheckConfirmHook == nullptr)
        return;

    // DO GOES DEAD FOR THE LIFE OF ITS OWN DIALOG (review I-2), and comes back
    // on every path that does not end in an armed run: a HUY, a stale answer
    // after the console moved on, or an arm() that refused. On the path that
    // DOES arm, the Measuring lock takes ownership of the button before this
    // one would have restored it.
    soundcheckConfirmPending_ = true;
    refreshNetworkActs();   // lane C2: a pending confirmation is lane M "measuring"
    updateMeasureEnabled();

    // The answer arrives after this returns, possibly after the window has been
    // closed, so it crosses back through a SafePointer -- the same pattern the
    // preset choosers use.
    const juce::Component::SafePointer<MainComponent> safe (this);
    // THE CONSOLE THIS QUESTION WAS ASKED ABOUT (C-1, round 2).
    const auto generation = soundcheckConsoleGeneration_;

    soundcheckConfirmHook (soundcheckConfirmText ((int) targets.size(),
                                                  distinctOutputCount (targets)),
        [safe, targets, generation] (bool confirmed)
        {
            if (safe == nullptr)
                return;

            safe->soundcheckConfirmPending_ = false;
            safe->refreshNetworkActs();

            if (! confirmed)
            {
                safe->updateMeasureEnabled();
                return;
            }

            // A STALE OK -- and the GENERATION is what catches it, not the
            // state. The console can be torn down and put back to Idle and
            // unlocked while the box is open (a device restart does exactly
            // that), and a state check would then see nothing wrong and arm
            // with `targets` captured against the previous device's routing.
            // The state checks stay as a second line: another run may have
            // started from somewhere else entirely.
            if (generation != safe->soundcheckConsoleGeneration_
                || safe->soundcheck_.getState() != SoundcheckController::State::Idle
                || safe->soundcheckLock_ != SoundcheckLock::None)
            {
                safe->updateMeasureEnabled();
                // SAY SO. An OK that does nothing, silently, teaches the
                // operator that the button is unreliable.
                safe->showMessage (juce::String::fromUTF8 (kScStaleConfirmation));
                return;
            }

            safe->armSoundcheck (targets);
        });
}

void MainComponent::armSoundcheck (const std::vector<SoundcheckController::Target>& targets)
{
    // S-1: a FRESH risk snapshot. preflight ran before the dialog and a room can
    // start ringing while the operator reads it; this is the read arm() logs.
    // Worst-over-slots, for the same reason preflight is (final review I-2) --
    // and the slot it came from goes into the log beside the score, so a
    // refusal a week later names the chain that caused it.
    int        riskSlot = -1;
    const auto risk     = worstRingRiskSnapshot (riskSlot);

    // The poll thread must exist BEFORE the machine leaves Idle: arm() enters
    // the first target itself and every phase after that is a poll. start() is
    // idempotent (juce::Thread::startThread returns false while running), so
    // this costs nothing on the normal path where startAudio() already ran --
    // and covers the path where a device was opened without it.
    soundcheck_.start();

    const auto refusal = soundcheck_.arm (targets, buildSoundcheckRunParams(), risk, riskSlot);

    if (refusal != SoundcheckController::Refusal::None)
    {
        // inv 19: not one sample was emitted and the state is still Idle. The
        // console is therefore NOT locked -- locking before the arm, as the
        // brief sketched, would leave the operator shut out of their own mode
        // buttons because of a refusal.
        showMessage (soundcheckRefusalMessage (refusal));
        updateMeasureEnabled();
        return;
    }

    setSoundcheckLock (SoundcheckLock::Measuring);

    // Show the strip now rather than up to one status tick later: the operator
    // pressed a button and the PA is about to go quiet.
    soundcheckDirty_.store (true, std::memory_order_release);
    syncSoundcheckUi();
}

void MainComponent::setSoundcheckLock (const SoundcheckLock lock)
{
    // Lane L3b (D18): a measuring run starts -> a running AI release must not keep climbing under it, and
    // an answer in flight / a proposal on the book described a chain the run is about to move.
    if (lock == SoundcheckLock::Measuring && soundcheckLock_ != SoundcheckLock::Measuring)
        aiSupervisor_->noteWorldEvent (AiDemotion::EngineOrMeasuring);   // L3c: and ends Act
    soundcheckLock_ = lock;
    refreshNetworkActs();   // lane C2: lane M measuring disarms the network
    refreshAiViews();       // D20: and TU LAI is not selectable while measuring

    const bool measuring = lock == SoundcheckLock::Measuring;
    // Measuring OR Pending: a run in flight, or proposals on screen waiting for
    // an answer. Both are states in which the chain must not move under the
    // operator.
    const bool held      = lock != SoundcheckLock::None;

    // SOUNDCHECK / AUTO / BYPASS / CLEAR ALL come BACK the moment the sweep
    // stops (spec 4.3, review I-3). BYPASS is how a soundman saves a show; a
    // results strip is not a reason to take it away from them.
    modeRail_.setModeControlsEnabled (! measuring);

    // DO does NOT come back with them. A second run while proposals are pending
    // would throw them away without asking, and arm() would refuse it anyway --
    // and an open confirmation holds it down too, whatever the lock says.
    updateMeasureEnabled();

    // PRESET LOAD, PRESET SAVE and every device control that would restart the
    // engine live in the drawer -- devicePanel_ is re-parented INTO it, and
    // Component::isEnabled() walks the parent chain
    // (juce_Component.cpp:3127-3131), so one call covers the whole column.
    // PRESET LOAD is the reason this stays dead through Results: adoptPreset
    // writes at the FILE's indices without checking n.active and would erase
    // every proposal the operator has not answered yet.
    deviceDrawer_.setEnabled (! held);

    // enable / width / routing / LINK-INDEP on every row, by the same
    // parent-chain mechanism. These are the controls that change the chain the
    // run is measuring -- and, through Results, the chain the proposals were
    // computed against (Task 7's stale-linked ruling).
    slotPanel_.setEnabled (! held);

    // The DETECTION strip. RunParams are FROZEN AT ARM, so a DEPTH move here
    // does not reach the run -- but it DOES reach applySoundcheckResults, which
    // clamps every proposal against the controller's live ceiling. Left live,
    // the operator could pull the ceiling two rungs shallower between reading
    // "5 hot spots" and pressing AP DUNG, and get cuts that are not the ones
    // the strip described (review I-1).
    tuningPanel_.setEnabled (! held);

    // THE NOTCH TABLE (review C-1, Critical). Its FALSE verdict button is one
    // click from clearNotch(VerdictFalse) -- a partial CLEAR ALL under another
    // name -- and mid-sweep it removes a notch from the very chain being
    // measured, which silently invalidates the run. The slot selector it hosts
    // freezes with it; that is display-only and the acceptable half of the
    // trade.
    notchListPanel_.setEnabled (! held);
}

void MainComponent::updateMeasureEnabled()
{
    // ONE PREDICATE (C-1, round 2). The button and beginSoundcheck's own guard
    // are now the same condition, so they cannot disagree: before this, a
    // device restart during a confirmation unlocked the console and lit DO back
    // up with the box still on screen -- a button that looked pressable and did
    // nothing, over a dialog whose OK was about to be dropped.
    modeRail_.setMeasureEnabled (soundcheckLock_ == SoundcheckLock::None
                                 && ! soundcheckConfirmPending_);
}

juce::String MainComponent::soundcheckAbortMessage (const SoundcheckController::AbortReason r)
{
    using Reason = SoundcheckController::AbortReason;

    switch (r)
    {
        // THE OPERATOR DID THIS. They pressed DUNG, or Esc; saying "the
        // measurement was stopped" back at them is noise on a status strip that
        // has to stay worth reading.
        case Reason::UserStop:
        case Reason::Esc:                  return {};

        case Reason::MicHot:               return juce::String::fromUTF8 (kScAbortMicHot);
        case Reason::RoomRinging:          return juce::String::fromUTF8 (kScAbortRoomRinging);
        case Reason::EngineStopped:        return juce::String::fromUTF8 (kScAbortEngineStopped);
        case Reason::DeviceError:          return juce::String::fromUTF8 (kScAbortDeviceError);
        case Reason::DeviceChanged:        return juce::String::fromUTF8 (kScAbortDeviceChanged);
        case Reason::CaptureDrop:          return juce::String::fromUTF8 (kScAbortCaptureDrop);
        case Reason::NoiseFloorUnmeasured: return juce::String::fromUTF8 (kScAbortNoiseFloor);
    }

    // An enumerator added without a sentence here falls back to the generic
    // one rather than silently borrowing somebody else's reason -- the same
    // discipline originName/reasonName follow.
    return juce::String::fromUTF8 (kScAbortedByRestart);
}

void MainComponent::announceSoundcheckAbort()
{
    if (! soundcheck_.hasLastAbortReason())
        return;

    const auto message = soundcheckAbortMessage (soundcheck_.getLastAbortReason());

    if (message.isNotEmpty())
        showMessage (message);
}

void MainComponent::applyModeGatingToAllSlots()
{
    for (int i = 0; i < kMaxSlots; ++i)
        applyModeGating (i);
}

gui::SoundcheckPanel::Model MainComponent::soundcheckResultsModel() const
{
    gui::SoundcheckPanel::Model model;

    for (const auto& r : soundcheck_.copyResults())
    {
        // THREE DIFFERENT SENTENCES, kept apart on purpose (F26, Task 3 I-3):
        // "the patch is wrong", "I could not measure this one", and "I had
        // nothing to propose from" are different problems, and none of them is
        // "the room is clean".
        if (r.routingInvalid)                     { ++model.routingInvalid; continue; }
        if (! r.measured)                         { ++model.unmeasured;     continue; }
        if (r.ceilingMissing || r.ladderMissing)  { ++model.cannotPropose;  continue; }

        model.hotSpots      += r.candidateCount;
        model.saturatedBins += r.saturatedBins;
    }

    return model;
}

void MainComponent::refreshSoundcheckOverlay()
{
    // The analyser draws ONE lane of ONE slot, so the overlay is that result and
    // no other. Fed lane M's OWN arrays, never copySnapshot() -- the detector's
    // publish is frozen for the whole run (SpectrumView.h:207-223).
    const int lane = spectrumView_.getDisplayLane();

    for (const auto& r : soundcheck_.copyResultsForSlot (displayedSlot_))
    {
        if (r.lane != lane || ! r.measured || r.routingInvalid)
            continue;

        spectrumView_.setSoundcheckOverlay (r.marginDb.data(), r.marked.data(),
                                            r.trusted.data(),
                                            (int) r.marginDb.size(),
                                            engine_.getCurrentSampleRateHz());
        return;
    }

    // Nothing measured for this lane: an overlay from the OTHER lane would be a
    // curve labelled with the wrong channel.
    spectrumView_.clearSoundcheckOverlay();
}

void MainComponent::applySoundcheckProposals()
{
    // MESSAGE THREAD. This is the ONLY place a preventive notch is written.
    if (soundcheck_.getState() != SoundcheckController::State::Results)
        return;

    SoundcheckApplyStats total;
    // PER SLOT, because the totals cannot say it (final review I-3). A slot that
    // lost every notch it had and got none back is a chain that is now LESS
    // protected than before the operator pressed AP DUNG -- and adding its 0
    // placed to another slot's 6 turns that into a success on the strip. This
    // is the one outcome the report exists to refuse to hide.
    bool anySlotWorseOff = false;

    for (int slot = 0; slot < kMaxSlots; ++slot)
    {
        const auto forSlot = soundcheck_.copyResultsForSlot (slot);

        if (forSlot.empty())
            continue;

        // ONE LEDGER PER SLOT, alive for this component's lifetime: only what a
        // previous apply PLACED is ever replaced, so the notches the operator
        // locked in by hand with the SOUNDCHECK mode switch -- also stamped
        // Origin::Soundcheck -- survive (C-2/Q7).
        const auto stats = applySoundcheckResults (*notchControllers_[(std::size_t) slot],
                                                   slot, forSlot,
                                                   soundcheckLedgers_[(std::size_t) slot]);

        total.placed           += stats.placed;
        total.refused          += stats.refused;
        total.clearedPrevious  += stats.clearedPrevious;
        total.skippedLive      += stats.skippedLive;
        total.skippedOtherSlot += stats.skippedOtherSlot;
        total.skippedBadLane   += stats.skippedBadLane;

        // The SAME identity SoundcheckPanel::Model::worseOff() uses, evaluated
        // where the per-slot numbers still exist, one slot at a time.
        anySlotWorseOff = anySlotWorseOff
                       || (stats.clearedPrevious > 0 && stats.placed == 0);

        // The FIFTH lane M event, in the shape Task 8 owns -- never a second
        // one inlined here. One per slot applied, so a reader can see WHICH
        // chain the counts belong to; `slot` is the only field added.
        auto ev = makeSoundcheckApplyEvent (stats);
        if (auto* o = ev.getDynamicObject())
            o->setProperty ("slot", slot);
        sessionLogger_.log (ev);
    }

    soundcheck_.applyRequested();

    // THE REPORT. `clearedPrevious > 0 && placed == 0` is a REAL outcome, not a
    // bug and not a success: the previous proposals went and there was no room
    // to put the new ones back, so the operator is LESS protected than before
    // they pressed the button. Mode::Applied exists precisely so that cannot
    // ship silently (SoundcheckPanel.h:72-78).
    auto model = soundcheckResultsModel();
    model.placed          = total.placed;
    model.clearedPrevious = total.clearedPrevious;
    model.anySlotWorseOff = anySlotWorseOff;
    soundcheckPanel_.setResults (model);

    endSoundcheckSession (gui::SoundcheckPanel::Mode::Applied);

    // showWorseOff(), not worseOff(): the strip and the message say the same
    // thing about the same run, and a slot-level regression the strip flags in
    // danger red is not one to leave out of the sentence under it (I-3).
    if (model.showWorseOff())
        showMessage (juce::String::fromUTF8 (kScWorseOffHead)
                     + juce::String (model.clearedPrevious)
                     + juce::String::fromUTF8 (kScWorseOffTail));
}

void MainComponent::endSoundcheckSession (const gui::SoundcheckPanel::Mode panelMode)
{
    // Anything asked before this teardown is answering about a console that no
    // longer exists (C-1). One counter, bumped at every teardown, is what a
    // confirmation's answer is checked against.
    ++soundcheckConsoleGeneration_;

    // An APPLIED report is still a pending thing: its proposals are placed, but
    // the strip is on screen and the ledger, the routing and the ceiling they
    // were computed against must not move under the operator until they dismiss
    // it. Everything else is a full release (review I-3).
    setSoundcheckLock (panelMode == gui::SoundcheckPanel::Mode::Applied
                           ? SoundcheckLock::Pending
                           : SoundcheckLock::None);

    // DETECTION GOES BACK UNDER THE MODE'S RULES, not lane M's. The controller
    // restores it with one relaxed store per slot -- that is all its thread may
    // do (inv 17) -- which would leave BYPASS detecting and would arm a slot the
    // engine has disabled. applyModeGating is this console's own answer to
    // "what should this slot be doing", and it runs here, on the message
    // thread, exactly once per session end.
    //
    // THE WINDOW, NOW THAT BOTH EDGES CLOSE IT (M-3, rewritten in round 2).
    //
    // The controller restores detection on its own thread with one
    // unconditional store per slot -- inv 17 allows it nothing else -- so
    // between that store and a message-thread correction, BYPASS detects and a
    // disabled slot is armed. There are exactly two machine-driven paths, and
    // BOTH are corrected within one status tick (kStatusRefreshMs = 200 ms):
    //
    //   finishRun() -> Results : syncSoundcheckUi's Results edge gates (I-2)
    //   beginAbort() -> Idle   : syncSoundcheckUi's Idle edge lands here
    //
    // On every finger-driven path -- AP DUNG, BO, a device restart -- the gap is
    // ZERO, because those call this synchronously. The previous version of this
    // comment claimed the bound while the Results window, all 20 s of it, was
    // still running ungated; that hole is what I-2 closed.
    //
    // Even at 200 ms nothing can be placed: placement needs persistenceBlocks
    // consecutive confirmations at ~10.7 ms a hop AND a score over threshold,
    // and a bypassed chain is not ringing.
    applyModeGatingToAllSlots();

    if (panelMode == gui::SoundcheckPanel::Mode::Hidden)
        spectrumView_.clearSoundcheckOverlay();

    soundcheckPanel_.setMode (panelMode);

    // Swallow the edge this very call just created, so the next status tick
    // does not run the teardown a second time (and re-start a 15 s passive
    // soundcheck window with it).
    lastSoundcheckState_ = soundcheck_.getState();
    soundcheckDirty_.store (false, std::memory_order_relaxed);
}

double MainComponent::soundcheckCountdownMs() const
{
    return soundcheck_.getRemainingMsInRun();
}

void MainComponent::syncSoundcheckUi()
{
    using State = SoundcheckController::State;
    using Mode  = gui::SoundcheckPanel::Mode;

    const auto state   = soundcheck_.getState();
    const bool dirty   = soundcheckDirty_.exchange (false, std::memory_order_acq_rel);
    const bool changed = dirty || state != lastSoundcheckState_;
    lastSoundcheckState_ = state;

    // A run in flight. Preflight/Confirm/Arm are GUI-owned and this machine
    // never enters them (SoundcheckController.h:124-129), so "not Idle and not
    // Results" is exactly "measuring".
    if (state != State::Idle && state != State::Results)
    {
        if (soundcheckPanel_.getMode() != Mode::Running)
            soundcheckPanel_.setMode (Mode::Running);

        // THE COUNTDOWN IS LANE M'S OWN (F12). getRemainingMsInRun() runs off
        // the controller's injected ClockSource. NotchController::
        // getSoundcheckRemainingMs() -- the PASSIVE 15 s window -- is measured
        // in liveMs_, which is frozen while the taps are suspended, so it would
        // show a number that stands still or reads 0 for the whole run.
        soundcheckPanel_.setProgress (soundcheck_.getCurrentTargetIndex(),
                                      soundcheck_.getTargetCount(),
                                      soundcheckCountdownMs());
        return;
    }

    if (state == State::Results)
    {
        // Rebuilt on an EDGE, not per tick: copyResults() copies three
        // 1025-entry arrays per output, which is ~12 KB a result.
        if (changed || soundcheckPanel_.getMode() != Mode::Results)
        {
            // THE SOUND HAS STOPPED, so the mode rail comes back -- but DO, the
            // preset row, the routing table, the DETECTION strip and the notch
            // verdicts stay dead while proposals are on screen (review I-3).
            setSoundcheckLock (SoundcheckLock::Pending);

            // I-2 (round 2). DETECTION GOES BACK UNDER THE MODE'S RULES HERE
            // TOO, not only when the strip is dismissed. finishRun() restored it
            // with one unconditional store per slot -- that is all the lane M
            // thread may do (inv 17) -- so BYPASS would detect, and a slot the
            // engine has disabled would be armed, for the whole 20 s Results
            // window. This runs on the message thread, so it may call a
            // NotchController.
            applyModeGatingToAllSlots();

            soundcheckPanel_.setResults (soundcheckResultsModel());
            soundcheckPanel_.setMode (Mode::Results);
            refreshSoundcheckOverlay();
        }
        return;
    }

    // Idle. A run that ended anywhere other than AP DUNG lands here: an abort,
    // a BO, or the 20 s Results timeout. Applied is left alone -- its report is
    // the operator's to dismiss, and it was already stood down by the apply.
    if (changed && soundcheckPanel_.getMode() != Mode::Applied)
    {
        // WHY IT ENDED, BEFORE THE STRIP GOES AWAY. beginAbort() decided this
        // on the lane M thread and could not say a word about it from there;
        // this is the only place the operator is ever told that the mic was too
        // hot, or that the room was already ringing. Announced BEFORE the
        // teardown, because endSoundcheckSession() is also what a device
        // restart calls -- and that path has its own sentence.
        announceSoundcheckAbort();
        endSoundcheckSession (Mode::Hidden);
    }
}

bool MainComponent::loadPreset (const juce::File& file)
{
    // F10. PRESET LOAD IS REFUSED WHILE LANE M HOLDS THE CONSOLE, Results
    // included. adoptPreset() writes at the FILE's indices and overwrites
    // without checking n.active (NotchController.cpp setNotchImpl), so a load
    // here would silently erase every proposal the operator has not answered
    // yet -- and would do it to a chain a measurement is still describing.
    //
    // The refusal is VISIBLE: a false return with nothing on screen is
    // indistinguishable from a corrupt file.
    if (soundcheckLock_ != SoundcheckLock::None)
    {
        showMessage (juce::String::fromUTF8 (kScPresetRefused));
        return false;
    }

    aiSupervisor_->noteWorldEvent (AiDemotion::WorldChanged);   // L3a: a preset load replaces the notches an in-flight call described (L3c: and ends Act)

    // Channel counts come from the OPEN device. With no device yet the engine
    // reports zero, but the loader needs real numbers to clamp each slot's
    // channel mapping against -- stereo is what a default interface implies,
    // and matches what startAudio() will find on the common rig.
    const auto channelCount = [] (int reported)
    {
        return reported > 0 ? reported : 2;
    };

    const auto result = PresetManager::loadFromFile (
        file,
        channelCount (engine_.getNumInputChannels()),
        channelCount (engine_.getNumOutputChannels()));

    if (! result.ok)
        return false;

    if (result.skippedNotchCount > 0)
    {
        // A skipped notch is a WARNING, never a refused file (PresetManager.h).
        // The GUI toast is future work; until then the log carries it.
        juce::Logger::writeToLog (
            "preset \"" + file.getFileName() + "\": skipped "
            + juce::String (result.skippedNotchCount)
            + " notch(es) whose routing slot is out of range");
    }

    // Routing configs land FIRST, so the widths adopted below are read back
    // from the engine state this very load established.
    for (const auto& entry : result.preset.slots)
        engine_.setSlotConfig (entry.index, entry.config);

    // Detectors run exactly while audio does (startAudio / the after-restart
    // hook), so that is also the only time they need stopping for setWidth()
    // and adoptPreset(), whose precondition is a STOPPED detector thread.
    // Stop ALL of them once, mutate, restart once -- the §6.5 shape.
    const bool detectorsRunning = engine_.isRunning();

    if (detectorsRunning)
        for (auto& controller : notchControllers_)
            controller->stop (1000);

    // Width resync for EVERY slot whose config landed from the file -- not
    // just notch-bearing ones. A slot declared mono with zero notches today
    // must not detect on two lanes tomorrow. (The channel-aware loader also
    // auto-adds every referenced slot to this list, so every adopt below is
    // covered too. An out-of-range index was already ignored by
    // setSlotConfig() above and is ignored here for the same reason.)
    for (const auto& entry : result.preset.slots)
    {
        if (entry.index < 0 || entry.index >= kMaxSlots)
            continue;

        setSlotLinked (entry.index, entry.linked);

        notchControllers_[(std::size_t) entry.index]->setWidth (
            engine_.getSlotConfig (entry.index).width);
    }

    // Lane D / lane S loose end (A-9): lastLoadSkipped_ starts from
    // PresetManager's own out-of-range-slot count and adds every notch
    // adoptPreset() itself skips (today: a lane-1 notch on a mono slot) --
    // the two are different rejections and neither subsumes the other.
    lastLoadSkipped_ = result.skippedNotchCount;
    int adoptedTotal = 0;

    for (int s = 0; s < kMaxSlots; ++s)
    {
        std::vector<PresetNotch> notchesForSlot;

        for (const auto& notch : result.preset.notches)
            if (notch.slot == s)
                notchesForSlot.push_back (notch);

        if (! notchesForSlot.empty())
        {
            int skipped = 0;
            adoptedTotal += notchControllers_[(std::size_t) s]->adoptPreset (notchesForSlot, &skipped);
            if (skipped > 0)
            {
                lastLoadSkipped_ += skipped;
                juce::Logger::writeToLog ("preset \"" + file.getFileName() + "\": slot "
                    + juce::String (s + 1) + " is mono, skipped " + juce::String (skipped)
                    + " lane-R notch(es)");
            }
        }
    }

    if (detectorsRunning)
        for (auto& controller : notchControllers_)
            controller->start();

    // Q11, the READ side: the file's CEILING lands on the live controllers.
    //
    // savePreset writes notchDefaults from slot 0; without this nothing ever
    // read it back, so reopening a show tuned at -18 dB left the ceiling
    // wherever the tuning strip happened to be standing and capped every
    // detector notch placed after the load at that value instead.
    //
    // ONLY when the file actually carried the block. `hasNotchDefaults` is
    // false for a v1 preset and for anything written before the ceiling was
    // saved at all, and PresetNotchDefaults' -12 dB fallback must not be
    // mistaken for an operator's choice -- applying it would walk a rig tuned
    // at -18 back two rungs every time an old file was opened.
    //
    // Routing mirrors the TuningPanel handler above (the Global strip): every
    // slot on Global tuning follows, a slot switched to Custom keeps its own
    // values until its Tune combo goes back to G. The preset format carries
    // ONE global pair, so there is nothing per-slot to restore.
    //
    // EXPECTED LEVEL CHANGE -- this is NOT 0 dB, and the round-1 note that
    // said it was has been corrected here.
    //
    // A Detector notch carries no ceiling of its own (ModelNotch::ceilingDb is
    // NaN, so ceilingDbFor() reads the LIVE value this line writes). The
    // detection pass re-tunes any such notch standing DEEPER than the new
    // ceiling up to it on the very next tick -- NotchController.cpp, the
    // `n.depthDB < ceiling` branch -- as one ramped step of 10 ms. Loading a
    // shallower ceiling over a live -24 dB notch under Music.json's -10 dB is
    // therefore +14 dB at a bin that was ringing. Loading a DEEPER ceiling is
    // 0 dB now and only allows deeper rungs later. Preset, Manual and
    // Soundcheck notches carry their own ceiling (Q8) and are untouched either
    // way, as are the notches this load just adopted at their file depth.
    //
    // The pull itself is by design (Q1/Q8) and is not changed here; what is
    // added is that the load now SAYS it moved the ceiling, in the
    // `preset_load` event below.
    bool   ceilingApplied = false;
    double appliedQ       = 0.0;
    double appliedDepthDb = 0.0;

    if (result.preset.hasNotchDefaults)
    {
        for (int i = 0; i < kMaxSlots; ++i)
        {
            if (! slotUsesGlobalTuning_[(std::size_t) i])
                continue;

            // setNotchDefaults clamps to Q 8..50 / -24..-6 dB, so a file
            // carrying a legal-but-extreme pair cannot push the controller
            // outside the range the panels can reach.
            auto& controller = *notchControllers_[(std::size_t) i];
            controller.setNotchDefaults (result.preset.notchDefaults.Q,
                                         result.preset.notchDefaults.depthDB);

            // Read BACK, so the log carries the ceiling that is actually
            // standing rather than the number the file asked for. They differ
            // whenever the clamp above bit. Also: with every slot on Custom
            // this loop never runs, and the load really did apply nothing.
            if (! ceilingApplied)
            {
                ceilingApplied = true;
                appliedQ       = controller.getNotchQ();
                appliedDepthDb = controller.getNotchDepthDb();
            }
        }

        // The strip re-reads slot 0 through paramsProvider, so the Q and depth
        // combos show what the file just installed rather than the value the
        // operator left them on. A ceiling need not sit on a combo rung (Q13);
        // TuningPanel::refresh shows such a value as text.
        tuningPanel_.refresh();
    }

    // M-4: the mono-skip count had nowhere to go but a Logger line and a test
    // accessor. It belongs in the session log next to the notches the load
    // DID install -- a preset that silently loses half its notches on a mono
    // rig is exactly the kind of thing a show log has to be able to explain.
    // File NAME only: the full path can carry the operator's own name.
    {
        auto v = SessionLogger::makeEvent ("preset_load");
        auto* o = v.getDynamicObject();
        o->setProperty ("file", file.getFileName());
        o->setProperty ("adopted", adoptedTotal);
        o->setProperty ("skipped", lastLoadSkipped_);

        // The ceiling this load moved, if it moved one (fix round 2).
        //
        // A load that LOWERS the ceiling is NOT level-neutral: the controller
        // re-tunes every live detector notch deeper than the new ceiling up to
        // it on the next tick, which is a real level rise at a bin that was
        // ringing (a -24 dB notch under Music.json's -10 dB ceiling comes up
        // 14 dB, ramped over 10 ms). That has to be readable afterwards, so
        // the log says whether a ceiling was applied and which one.
        //
        // `ceiling_applied` is always written -- a reader must be able to tell
        // "this load moved nothing" from "the field is new" -- but q /
        // depth_db only when there is a ceiling to report. The names and the
        // double type match the `tuning` event's, so logstats reads one column
        // for both.
        o->setProperty ("ceiling_applied", ceilingApplied);

        if (ceilingApplied)
        {
            o->setProperty ("q",        appliedQ);
            o->setProperty ("depth_db", appliedDepthDb);
        }

        sessionLogger_.log (v);
    }

    slotPanel_.refresh();   // the routing table shows what the file just changed (lane S loose end)

    return true;
}

bool MainComponent::savePreset (const juce::File& file)
{
    Preset preset;
    preset.device     = engine_.getCurrentDeviceName();
    preset.bufferSize = engine_.getCurrentBufferSize();

    // The rate the notches were PUBLISHED at (SnapshotBuffer::sampleRate), taken
    // as the first non-zero one seen -- all slots share the device rate. Never
    // 0: saveToFile validates each notch's freq against this rate's Nyquist, and
    // a notch detected at rate R is below R/2 by construction. See PresetManager
    // decision [N]. If no slot ever published (idle app, no block pumped) this
    // stays 0 and saveToFile refuses the empty preset -- the honest outcome,
    // surfaced through the returned bool rather than by inventing a rate.
    double presetRate = 0.0;

    for (int s = 0; s < kMaxSlots; ++s)
    {
        NotchController::SnapshotBuffer snap {};
        notchControllers_[(std::size_t) s]->copySnapshot (snap);

        if (presetRate <= 0.0 && snap.sampleRate > 0.0)
            presetRate = snap.sampleRate;

        // ONE PresetNotch per SNAPSHOT notch -- (slot, lane, index), no dedup.
        //
        // This loop used to collapse the two lanes of a slot into one entry,
        // keeping the lowest channel and never writing "lane". That was
        // correct while lane P owned this file alone: detection was mono and
        // adoptPreset mirrored every notch onto both lanes, so the two lanes
        // held identical parameters and one of them described both.
        //
        // Spec S (docs/superpowers/specs/2026-09-05-stereo-aware-detection-
        // design.md) ended that. Every lane of a stereo slot now detects and
        // places its own notches, INDEP is the default, and LINK is per slot.
        // Under those rules a dedup silently DROPS every lane-1 notch: the
        // soundman saves a tuned rig and reopens half of it. So each snapshot
        // notch is written on its own, carrying sn.channel as `lane`.
        //
        // Uniqueness is per (slot, lane, index) in PresetManager::validate --
        // decision [S] -- so two notches sharing an index on different lanes
        // are a legal file, which is exactly what INDEP produces.
        for (std::uint32_t n = 0; n < snap.notchCount; ++n)
        {
            const auto& sn = snap.notches[n];

            PresetNotch pn;
            pn.index   = sn.index;
            pn.freq    = sn.frequency;
            pn.Q       = sn.Q;
            // Q11: the depth the room NEEDED, not the rung the release ladder
            // happens to be resting on when SAVE was pressed. A preset saved
            // during a quiet stretch would otherwise reload two rungs too
            // shallow and let the same howl come back.
            pn.depthDB = sn.deepestDb;
            pn.slot    = s;
            pn.lane    = sn.channel;
            preset.notches.push_back (pn);
        }
    }

    // The "slots" section: routing AND the per-slot LINK flag, for every slot
    // the engine reports enabled. Without it a saved preset restores notches
    // onto default stereo routing and with LINK cleared -- i.e. it loses the
    // half of the tuning that is not a notch. loadPreset() applies each
    // entry's `linked` before setWidth(), so the reloaded slot detects in the
    // mode it was saved in.
    for (int s = 0; s < kMaxSlots; ++s)
    {
        const SlotConfig config = engine_.getSlotConfig (s);

        if (! config.enabled)
            continue;

        PresetSlot entry;
        entry.index  = s;
        entry.config = config;
        entry.linked = isSlotLinked (s);
        preset.slots.push_back (entry);
    }

    preset.sampleRate = presetRate;

    // Q11: the CEILING is written here and read back by loadPreset(), which
    // applies it to every slot on Global tuning. Both halves are needed: a
    // preset whose ceiling is only WRITTEN reloads onto whatever the tuning
    // strip was left on, and one that is neither written nor read falls back
    // to PresetNotchDefaults' -12 dB (PresetManager.h), capping every detector
    // notch two rungs shallower than the show was tuned at.
    //
    // Slot 0 is the source because notchDefaults is a single global pair in
    // the format and every Global slot carries the same values. A slot on
    // Custom tuning is not represented in the file at all -- see
    // docs/superpowers/specs/2026-09-06-gain-aware-notch-design.md 4.8 / Q11
    // if per-slot ceilings ever arrive.
    preset.notchDefaults.Q       = notchControllers_[0]->getNotchQ();
    preset.notchDefaults.depthDB = notchControllers_[0]->getNotchDepthDb();

    juce::StringArray errors;
    const bool ok = PresetManager::saveToFile (preset, file, errors);

    if (! ok)
        juce::Logger::writeToLog (
            "savePreset \"" + file.getFileName() + "\" refused: " + errors.joinIntoString ("; "));

    return ok;
}

void MainComponent::setDisplayedSlot (const int slotIndex)
{
    if (! juce::isPositiveAndBelow (slotIndex, slotPanel_.getVisibleRowCount()))
        return;

    displayedSlot_ = slotIndex;

    auto& controller = *notchControllers_[(std::size_t) slotIndex];

    // BOTH panels, together. Each drops everything it derived from the slot it
    // was on -- see their setController comments for why an age ledger cannot
    // cross a slot boundary.
    spectrumView_.setController (controller);
    notchListPanel_.setController (controller);
    notchListPanel_.setDisplayedSlot (slotIndex);
    refreshAiViews();   // lane L3a: the ghosts belong to the slot on display

    slotTabs_.setSelected (slotIndex);

    // The overlay belongs to the slot AND lane on display, so re-point it with
    // them. Skipped while the strip is away: with no run to draw, clearing is
    // the caller's job (endSoundcheckSession) and doing it here as well would
    // wipe an overlay a later Results state is about to want.
    if (soundcheckPanel_.getMode() != gui::SoundcheckPanel::Mode::Hidden)
        refreshSoundcheckOverlay();
}

void MainComponent::refreshStatus()
{
    gui::DeviceStatus status;
    status.running           = engine_.isRunning();
    status.sampleRateHz      = engine_.getCurrentSampleRateHz();
    status.numInputChannels  = engine_.getNumInputChannels();
    status.numOutputChannels = engine_.getNumOutputChannels();
    status.latencySeconds    = engine_.getCurrentLatency();

    // A device error outranks a refused setting: the refusal describes a device
    // that is no longer running.
    juce::String message = gui::formatDeviceBanner (engine_.getLastDeviceError());

    if (message.isEmpty())
        message = panelMessage_;

    statusBar_.setStatus (status, message);
    statusMessage_ = message;   // lane U: Dumb shows the same line

    // The masthead readout. A device error replaces the rig line entirely --
    // when the interface is gone, its sample rate is not the news.
    rigIsHealthy_ = status.running && message.isEmpty();

    // Device presence, stated separately from protection state.
    deviceIsUp_ = status.running;
    deviceLine_ = engine_.getLastDeviceError().isNotEmpty() ? "DEVICE ERROR"
                : status.running                           ? "DEVICE OK"
                                                           : "NO DEVICE";

    const double cpu = engine_.getCpuUsage();
    cpuIsHot_ = cpu >= kCpuWarnFraction;
    cpuLine_  = status.running
                    ? "CPU " + juce::String (juce::roundToInt (cpu * 100.0)) + "%"
                    : juce::String ("CPU --");

    const auto next = message.isNotEmpty() ? message
                                           : gui::formatStatusLine (status);

    if (next != rigLine_)
    {
        rigLine_ = next;
        repaint (getLocalBounds().removeFromTop (az::theme::mastheadHeight));
    }
}

void MainComponent::tickAi()
{
    // Lane L3a: placements the detector threads queued, then the supervisor's
    // own decision. Message thread; changes no notch.
    std::vector<PendingPlacement> placements;
    {
        const std::lock_guard<std::mutex> lock (placementMutex_);
        placements.swap (pendingPlacements_);
    }
    for (const auto& p : placements)
        aiSupervisor_->notePlacement (p.slot, p.lane, p.hz, p.atMs);
    aiSupervisor_->tick();
    // Lane L3c backstop: the key or consent went away by a route that called nothing (deleted outside the app,
    // provider switched): Act ends here -- as soon as actBlockNow() reads a changed answer. The usability answer is
    // cached by event (D20), so a key removed OUTSIDE the app is seen at the next event or at the 3-failure breaker.
    if (aiSupervisor_->requestedMode() == AiMode::Act)
    {
        const auto block = actBlockNow();
        if (block == gui::CopilotPanel::ActBlock::NeedsKeyAndConsent || block == gui::CopilotPanel::ActBlock::NeedsServerAndConsent
            || block == gui::CopilotPanel::ActBlock::NeedsHttps)
            aiSupervisor_->abortAndDropPending();
    }
    refreshNetworkActs();   // lane C2: also catches an engine-mode change made elsewhere
    refreshAiViews();   // the pending line counts seconds; ghosts follow the live depth
}

void MainComponent::timerCallback()
{
    refreshStatus();
    tickAi();

    // LANE U (spec 3.2 step 6): the restored routing is checked against the
    // device's channels at the FIRST tick that has any -- the counts read 0
    // until audio has flowed (AudioEngine.h), and every slot is "invalid"
    // against 0.
    // hasDeliveredSinceStart: after a restart the counts still describe the
    // previous card until this one's first callback.
    if (restorePending_ && engine_.isRunning() && engine_.hasDeliveredSinceStart()
        && engine_.getNumInputChannels() > 0 && engine_.getNumOutputChannels() > 0)
        validateRestoredSlots (engine_.getNumInputChannels(), engine_.getNumOutputChannels());

    if (uiMode_ == UiMode::Dumb)
    {
        refreshDumbView();

        // Q7: Dumb with nothing set up opens the wizard by itself, once. Not
        // before the routing check has run, and not while the device is open
        // but has not yet delivered a callback (counts 0) -- both would read
        // "not configured" for a rig that is.
        const bool countsKnown = ! engine_.isRunning()
                              || (engine_.hasDeliveredSinceStart()
                                  && engine_.getNumInputChannels() > 0 && engine_.getNumOutputChannels() > 0);
        if (audioStarted_ && ! wizardAutoOpenDone_ && ! restorePending_ && countsKnown)
        {
            wizardAutoOpenDone_ = true;
            if (! buildDumbInputs().configured)
                openSetupWizard();
        }
    }

    // LANE M's only route onto the message thread. The controller's
    // onStateChanged sets a flag from its own thread; everything that touches a
    // component happens here.
    syncSoundcheckUi();

    // The badge answers "is it protecting?" in one glance (spec sections 2
    // and 5): IDLE with no device running, BYPASSED when the mode says so,
    // PROTECTING only while audio actually flows through active detection.
    if (! engine_.isRunning())
        statusBadge_.setState (gui::ProtectionState::Idle);
    else if (engine_.getMode() == AudioEngine::Mode::Bypass)
        statusBadge_.setState (gui::ProtectionState::Bypassed);
    else
        statusBadge_.setState (gui::ProtectionState::Protecting);

    // The engine's mode can change from somewhere other than these buttons --
    // it already can via setMode(), and the detector will do it when Soundcheck
    // becomes real. setDisplayedMode() reflects without requesting, so this
    // cannot fight the user.
    modeBar_.setDisplayedMode (engine_.getMode());

    // The RAIL is the one the user actually looks at, and its lit lamp is the
    // primary "what mode am I in" signal in this design -- so it has to track
    // the engine too, not just the last click it received.
    switch (engine_.getMode())
    {
        case AudioEngine::Mode::Soundcheck:
            modeRail_.setDisplayedMode (gui::ModeRail::Mode::Soundcheck);
            break;
        case AudioEngine::Mode::Auto:
            modeRail_.setDisplayedMode (gui::ModeRail::Mode::Auto);
            break;
        case AudioEngine::Mode::Bypass:
            modeRail_.setDisplayedMode (gui::ModeRail::Mode::Bypass);
            break;
    }
}

//==============================================================================
// The window's own painting: the masthead, the raised transport and floor
// bands, and the engraved grooves that separate them. Every child paints its
// own inside.

void MainComponent::paint (juce::Graphics& g)
{
    using namespace az::theme;

    g.fillAll (background);

    auto area = getLocalBounds();

    //--------------------------------------------------------------------
    // Masthead: mark, rig readout, protection badge (a child, positioned in
    // resized()).
    auto masthead = area.removeFromTop (mastheadHeight);
    g.setColour (panel);
    g.fillRect (masthead);
    drawEngravedDivider (g, masthead);

    auto mark = masthead.reduced (kEdgePad, 0);

    // The sodium bar IS the brand mark. It is also the only place on screen
    // the accent appears without meaning "a notch just fired".
    g.setColour (accent);
    g.fillRect (mark.removeFromLeft (3).withSizeKeepingCentre (3, 18));
    mark.removeFromLeft (10);

    g.setColour (text);
    g.setFont (legendFont (brandFontSize, true, trackingCaption));
    g.drawText ("HANDS-FREE", mark.removeFromLeft (kNameWidth),
                juce::Justification::centredLeft, false);
    mark.removeFromLeft (gap + spacing);

    g.setColour (dim);
    g.setFont (legendFont (columnFontSize, false, trackingCaption));
    g.drawText ("AZ SOUNDTECH", mark.removeFromLeft (kCompanyWidth),
                juce::Justification::centredLeft, false);

    // Right of the masthead, reading outward from the protection badge:
    //
    //     ... rig line ...   CPU 12%   [• DEVICE OK]   [• PROTECTING]
    //
    // The badge itself is a child and was positioned in resized(); everything
    // else here is painted, because none of it is interactive.
    auto right = masthead.reduced (kEdgePad, 0);
    right.removeFromRight (kSimpleModeButtonWidth + gap);   // lane U, see resized()
    right.removeFromRight (kBadgeWidth + gap);

    const auto deviceChip = right.removeFromRight (kDeviceChipWidth)
                                 .withSizeKeepingCentre (kDeviceChipWidth, kBadgeHeight);
    right.removeFromRight (gap);

    const auto deviceColour = deviceLine_ == "DEVICE ERROR" ? danger
                            : deviceIsUp_                   ? ok
                                                            : dim;

    g.setColour (well);
    g.fillRoundedRectangle (deviceChip.toFloat(), cornerRadius);
    g.setColour (border);
    g.drawRoundedRectangle (deviceChip.toFloat().reduced (0.5f), cornerRadius, 1.0f);

    constexpr float dotSize = 8.0f;
    g.setColour (deviceColour);
    g.fillEllipse ((float) deviceChip.getX() + 10.0f,
                   (float) deviceChip.getCentreY() - dotSize * 0.5f,
                   dotSize, dotSize);

    g.setFont (legendFont (columnFontSize, true, trackingColumn));
    g.drawText (deviceLine_, deviceChip.withTrimmedLeft (24),
                juce::Justification::centredLeft, false);

    // CPU: a number, so mono, and no chrome around it -- it is a reading, not
    // a state.
    const auto cpuArea = right.removeFromRight (kCpuChipWidth);
    right.removeFromRight (gap);

    g.setColour (cpuIsHot_ ? warn : dim);
    g.setFont (monoFont (readoutFontSize));
    g.drawText (cpuLine_, cpuArea, juce::Justification::centredRight, false);

    // The rig readout fills whatever is left between the mark and those.
    auto rigArea = right.withTrimmedLeft (kMarkWidth);
    if (rigArea.getWidth() > 0)
    {
        g.setColour (rigIsHealthy_ ? dim : warn);
        g.setFont (monoFont (readoutFontSize));
        g.drawText (rigLine_, rigArea, juce::Justification::centredRight, true);
    }

    //--------------------------------------------------------------------
    // Transport: a raised band, so the switches sit ON something instead of
    // floating on the canvas.
    auto transport = area.removeFromTop (transportHeight);
    g.setColour (panel);
    g.fillRect (transport);
    drawEngravedDivider (g, transport);

    //--------------------------------------------------------------------
    // Floor: the same raised band at the window's bottom, with a vertical
    // groove milled between its two columns.
    const auto floor = floorBoundsForPaint();
    if (floor.getHeight() > 2 * gap)
    {
        g.setColour (panel);
        g.fillRect (floor);

        // The groove ABOVE the floor: drawEngravedDivider draws on a band's
        // bottom edge, so it is handed a zero-height band sitting one pixel up.
        drawEngravedDivider (g, floor.withHeight (0).translated (0, -1));

        const int grooveX = floor.getX() + kEdgePad
                          + juce::roundToInt ((float) (floor.getWidth() - 2 * kEdgePad)
                                              * kNotchColumnFraction)
                          + gap;

        g.setColour (shade);
        g.fillRect (grooveX, floor.getY() + gap, 1, floor.getHeight() - 2 * gap);
        g.setColour (sheen);
        g.fillRect (grooveX + 1, floor.getY() + gap, 1, floor.getHeight() - 2 * gap);
    }
}

//==============================================================================
// Layout.
//
// The shape, and why: masthead / transport / ANALYSER / floor. The analyser is
// the only thing on screen that changes thirty times a second, so it takes
// every pixel the fixed bands do not need. The pre-rebuild layout gave it a
// middling slice between seven equal-weight full-width strips, which is most
// of why nothing on screen read as more important than anything else.

int MainComponent::naturalFloorHeight() const
{
    using namespace az::theme;

    // What the rig column WANTS: device drawer, detection strip, routing table.
    const int rigColumn = deviceDrawer_.getPreferredHeight()
                        + gap + gui::TuningPanel::kPanelHeight
                        + gap + slotPanel_.getPreferredHeight();

    return juce::jmax (kNotchListHeight, rigColumn) + 2 * gap;
}

int MainComponent::heightThatFitsTheFloor() const
{
    using namespace az::theme;

    const int natural = naturalFloorHeight();
    const int chrome  = mastheadHeight + transportHeight;

    // BOTH ceilings in floorHeightFor have to clear, or the floor is trimmed
    // anyway and the extra height goes to the analyser instead of to the row
    // the user just asked for.
    const int forAnalyser = chrome + kMinSpectrumHeight + gap + natural;
    const int forShare    = chrome + juce::roundToInt ((float) natural / kMaxFloorShare);

    // Plus slack. Without it the floor fits EXACTLY, which means one pixel of
    // rounding anywhere puts the Add row under the window edge -- and "fits
    // exactly" is indistinguishable from "clipped" to the person looking at it.
    return juce::jmax (kMinimumHeight, juce::jmax (forAnalyser, forShare)) + kFloorSlack;
}

void MainComponent::parentHierarchyChanged()
{
    // The app used to open at a height where the routing table's "+ Add slot"
    // row landed exactly on the window's bottom edge, so the first thing a
    // user had to do was drag the window taller. Sizing here, once a real
    // window exists, is what makes the opening size honest.
    growWindowToFitFloor();
}

void MainComponent::growWindowToFitFloor()
{
    // Headless (and in every test): a component with no desktop peer is its
    // own top level, and there is no window to grow.
    auto* window = getTopLevelComponent();
    if (window == nullptr || window == this)
        return;

    const int wanted = heightThatFitsTheFloor();
    if (wanted <= getHeight())
        return;

    // Never past the display the window is on. A window taller than the screen
    // puts the row the user just revealed under the taskbar, which is the
    // problem this is here to solve.
    const auto* display = juce::Desktop::getInstance().getDisplays()
                              .getDisplayForRect (window->getScreenBounds());

    const int grown = window->getHeight() + (wanted - getHeight());
    const int ceiling = display != nullptr ? display->userArea.getHeight() : grown;

    window->setSize (window->getWidth(), juce::jmin (ceiling, grown));
}

int MainComponent::floorHeightFor (const int available) const
{
    using namespace az::theme;

    const int wanted = naturalFloorHeight();

    // TWO ceilings, and the floor gets the lower of them.
    //
    // The first is the analyser's hard minimum, reserved before the floor gets
    // anything: a short window shrinks the floor -- whose routing table
    // scrolls -- rather than the analyser, which has nowhere to go.
    //
    // The second is a SHARE cap, and it is the one that matters in practice.
    // The rig column's natural height is fixed (device + detection + two slot
    // rows), so without a cap a modest window hands the floor more pixels than
    // the analyser -- which inverts the whole point of the layout. The
    // analyser is the only thing on screen that moves, and it keeps the
    // majority of the space at every window size.
    const int analyserFloor = juce::jmax (0, available - kMinSpectrumHeight - gap);
    const int shareCeiling  = juce::roundToInt ((float) available * kMaxFloorShare);

    return juce::jlimit (0, juce::jmin (analyserFloor, shareCeiling), wanted);
}

juce::Rectangle<int> MainComponent::floorBoundsForPaint() const
{
    using namespace az::theme;

    auto area = getLocalBounds();
    area.removeFromTop (mastheadHeight);
    area.removeFromTop (transportHeight);

    return area.removeFromBottom (floorHeightFor (area.getHeight()));
}

void MainComponent::resized()
{
    using namespace az::theme;

    auto area = getLocalBounds();

    //--------------------------------------------------------------------
    // 1. Masthead -- painted; the badge is its only child.
    // LANE U: in Dumb the opaque view covers everything; the Geek layout
    // below still runs so switching back needs nothing re-laid out.
    dumbView_.setBounds (getLocalBounds());
    setupWizard_.setBounds (getLocalBounds());

    auto masthead = area.removeFromTop (mastheadHeight).reduced (kEdgePad, 0);

    // Lane U: the way back to Dumb sits OUTSIDE the readout group, at the far
    // right, so the device chip and the badge keep reading as one pair.
    // paint() reserves the same band.
    simpleModeButton_.setBounds (masthead.removeFromRight (kSimpleModeButtonWidth)
                                         .withSizeKeepingCentre (kSimpleModeButtonWidth, kBadgeHeight));
    masthead.removeFromRight (gap);

    statusBadge_.setBounds (masthead.removeFromRight (kBadgeWidth)
                                    .withSizeKeepingCentre (kBadgeWidth, kBadgeHeight));

    // The selector's WIDTH is set here and its position by its host panel:
    // the chip count follows the routing table's visible rows and changes
    // while the app runs, so the width is asked for rather than assumed.
    slotTabs_.setSize (slotTabs_.getPreferredWidth(), kBadgeHeight);

    //--------------------------------------------------------------------
    // 2. Transport. The rail owns its internal grid; all this owes it is a
    //    band of the right height with the window margin applied.
    auto transport = area.removeFromTop (transportHeight);
    modeRail_.setBounds (transport.reduced (kEdgePad, gap + spacing));

    //--------------------------------------------------------------------
    // 3. The floor, carved off the bottom BEFORE the analyser is measured.
    notchListPanel_.setVisible (true);

    auto floor = area.removeFromBottom (floorHeightFor (area.getHeight()));

    //--------------------------------------------------------------------
    // 4. The analyser takes everything that is left.
    auto analyser = area.reduced (kEdgePad, 0).withTrimmedBottom (gap);

    //--------------------------------------------------------------------
    // 4b. Lane M's strip TAKES A BAND off the bottom of the analyser; it does
    //     not lie on top of it.
    //
    // Round 1 of this task did lay it over the plot, and the render showed why
    // that is wrong: the strip buried the whole frequency axis AND the
    // overlay's own marked-bin rake, which lives along the plot floor. Both
    // are exactly what an operator reads a results screen for. No test noticed
    // -- the panel was inside its own bounds and every assertion passed.
    //
    // Bounds are set whether or not the strip is visible, so a panel shown
    // between two layout passes is never drawn at stale coordinates (the bug
    // that left the routing table an empty black rect on 2026-08-24).
    //
    // THE STRIP WINS, and the analyser goes under kMinSpectrumHeight if that is
    // what it costs. Round 1 had it the other way round -- below
    // kMinSpectrumHeight the strip went back on top of the plot -- and that is
    // the wrong trade twice over: it buries the frequency axis and the
    // marked-bin rake again, AND the strip it saves room for is the thing
    // carrying "1 kenh sai dinh tuyen", a sentence the operator has to read to
    // know the run told them nothing. A short analyser is a nuisance; a fault
    // sentence nobody sees is a room that stays wrong.
    //
    // The height ASKED FOR, not kPanelHeight: the summary's line count is
    // data-dependent, and SoundcheckPanel::paint does not truncate.
    {
        const int wanted = soundcheckPanel_.preferredHeight();
        const int stripH = juce::jmin (wanted, juce::jmax (0, analyser.getHeight()));

        if (soundcheckPanel_.isVisible())
            soundcheckPanel_.setBounds (analyser.removeFromBottom (stripH));
        else
            soundcheckPanel_.setBounds (analyser.withTop (analyser.getBottom() - stripH));
    }

    spectrumView_.setBounds (analyser);

    //--------------------------------------------------------------------
    // 5. Floor columns: the notch table reads left -- it is the answer -- and
    //    the rig sits right, because it is the setup you touch once.
    auto inner = floor.reduced (kEdgePad, gap);

    const int notchWidth = juce::roundToInt ((float) inner.getWidth() * kNotchColumnFraction);
    auto leftColumn = inner.removeFromLeft (notchWidth);
    leftColumnBounds_ = leftColumn;   // the setup overlay covers exactly this

    // The copilot panel takes the lower 50% of the left column. The notch list
    // is the answer the floor exists for and keeps at least its caption, header
    // and six rows; when the column cannot give both their minimum the copilot
    // panel is hidden and the notch list has the whole column, as before.
    {
        const int minNotch = gui::NotchListPanel::kCaptionHeight + gui::NotchListPanel::kHeaderHeight
                           + 6 * gui::NotchListPanel::kRowHeight;
        const int minCopilot = gui::CopilotPanel::kMinHeight;

        if (leftColumn.getHeight() >= minNotch + gap + minCopilot)
        {
            const int wanted = juce::roundToInt ((float) leftColumn.getHeight() * kCopilotColumnFraction);
            const int copilotH = juce::jlimit (minCopilot, leftColumn.getHeight() - minNotch - gap, wanted);
            copilotPanel_.setVisible (true);
            copilotPanel_.setBounds (leftColumn.removeFromBottom (copilotH));
            copilotPanel_.resized();
            leftColumn.removeFromBottom (gap);
        }
        else
        {
            copilotPanel_.setVisible (false);
        }
    }

    notchListPanel_.setBounds (leftColumn);
    notchListPanel_.resized();   // re-place the hosted selector at the new width
    inner.removeFromLeft (2 * gap + 2);   // the painted groove lives in here

    const int drawerHeight = juce::jmin (deviceDrawer_.getPreferredHeight(),
                                         inner.getHeight());
    deviceDrawer_.setBounds (inner.removeFromTop (drawerHeight));
    inner.removeFromTop (gap);

    if (inner.getHeight() > gui::TuningPanel::kPanelHeight)
    {
        tuningPanel_.setVisible (true);
        tuningPanel_.setBounds (inner.removeFromTop (gui::TuningPanel::kPanelHeight));
        inner.removeFromTop (gap);
    }
    else
    {
        tuningPanel_.setVisible (false);
    }

    // Visibility tracks the layout decision: a shrinking window that drops the
    // table must not leave the scroller sitting at stale bounds.
    slotScroller_.setVisible (inner.getHeight() > 0);

    if (inner.getHeight() > 0)
    {
        slotScroller_.setBounds (inner);

        // A Viewport never sizes its content by itself: without this the table
        // renders as an empty black rect (the 2026-08-24 bug). Full preferred
        // height for the CURRENT visible row count; the viewport adds a
        // scrollbar only when the column is shorter than the table.
        // At LEAST the table's own preferred width: below that the Viewport
        // scrolls sideways rather than clipping the TUNE column off the edge.
        slotPanel_.setSize (juce::jmax (slotScroller_.getMaximumVisibleWidth(),
                                        slotPanel_.getPreferredWidth()),
                            slotPanel_.getPreferredHeight());
    }

    layoutCopilotSetup();
}
