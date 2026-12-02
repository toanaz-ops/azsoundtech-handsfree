#include "gui/CopilotPanel.h"

#include "gui/NotchListPanel.h"
#include "gui/theme/AzTheme.h"

#include <algorithm>
#include <cmath>

namespace gui
{

namespace
{
// Display strings are written as escaped UTF-8 bytes: this project compiles
// without /utf-8, so a raw literal would be re-read through the execution
// charset and come out as mojibake (same rule as DumbView.cpp).
const char* const kButton = "PH\xc3\x82N T\xc3\x8d" "CH";
const char* const kIdle = "B\xe1\xba\xa5m PH\xc3\x82N T\xc3\x8d" "CH \xc4\x91\xe1\xbb\x83 xem nh\xe1\xba\xadn x\xc3\xa9t v\xe1\xbb\x81 bu\xe1\xbb\x95i di\xe1\xbb\x85n n\xc3\xa0y.";
const char* const kRunning = "\xc4\x90" "ang ph\xc3\xa2n t\xc3\xad" "ch\xe2\x80\xa6";
const char* const kClean = "Kh\xc3\xb4ng th\xe1\xba\xa5y v\xe1\xba\xa5n \xc4\x91\xe1\xbb\x81 n\xc3\xa0o trong log.";
const char* const kNoLog = "Ch\xc6\xb0" "a c\xc3\xb3 log bu\xe1\xbb\x95i di\xe1\xbb\x85n.";
const char* const kMissing = "Ch\xc6\xb0" "a c\xc3\xa0i th\xc3\xa0nh ph\xe1\xba\xa7n copilot.";
const char* const kTimedOut = "Ph\xc3\xa2n t\xc3\xad" "ch qu\xc3\xa1 l\xc3\xa2u, \xc4\x91\xc3\xa3 d\xe1\xbb\xabng.";
const char* const kFailed = "Kh\xc3\xb4ng ph\xc3\xa2n t\xc3\xad" "ch \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c log.";
const char* const kFindingsSuffix = " nh\xe1\xba\xadn x\xc3\xa9t";
const char* const kSetupButton = "C\xc3\x80I AI";
const char* const kAskButton = "H\xe1\xbb\x8eI";
const char* const kCancelButton = "HU\xe1\xbb\xb6";
const char* const kPlaceholder = "H\xe1\xbb\x8fi v\xe1\xbb\x81 bu\xe1\xbb\x95i di\xe1\xbb\x85n n\xc3\xa0y\xe2\x80\xa6";
const char* const kAsking = "\xc4\x90" "ang h\xe1\xbb\x8fi AI\xe2\x80\xa6 t\xe1\xbb\x91i \xc4\x91" "a 2 ph\xc3\xbat.";
const char* const kAnswered = "AI \xc4\x91\xc3\xa3 tr\xe1\xba\xa3 l\xe1\xbb\x9di.";
const char* const kBlockedStatus = "C\xc3\xa2u tr\xe1\xba\xa3 l\xe1\xbb\x9di b\xe1\xbb\x8b ch\xe1\xba\xb7n.";
const char* const kAskFailed = "Kh\xc3\xb4ng h\xe1\xbb\x8fi \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c.";
const char* const kNeedsSetup = "Ch\xc6\xb0" "a c\xc3\xa0i AI. B\xe1\xba\xa5m C\xc3\x80I AI.";
const char* const kCancelled = "\xc4\x90\xc3\xa3 hu\xe1\xbb\xb7 c\xc3\xa2u h\xe1\xbb\x8fi.";
const char* const kBlockedBody = "C\xc3\xa2u tr\xe1\xba\xa3 l\xe1\xbb\x9di c\xe1\xbb\xa7" "a m\xc3\xb4 h\xc3\xacnh \xc4\x91\xc3\xa3 b\xe1\xbb\x8b ch\xe1\xba\xb7n v\xc3\xac n\xc3\xb3 khuy\xc3\xaan m\xe1\xbb\x99t vi\xe1\xbb\x87" "c c\xc3\xb3 th\xe1\xbb\x83 g\xc3\xa2y h\xc3\xba. H\xc3\xa3y h\xe1\xbb\x8fi l\xe1\xba\xa1i, ho\xe1\xba\xb7" "c \xc4\x91\xe1\xbb\x95i m\xc3\xb4 h\xc3\xacnh.";
const char* const kInvalidReply = "Ti\xe1\xba\xbfn tr\xc3\xacnh ph\xe1\xbb\xa5 tr\xe1\xba\xa3 v\xe1\xbb\x81 d\xe1\xbb\xaf li\xe1\xbb\x87u kh\xc3\xb4ng \xc4\x91\xe1\xbb\x8d" "c \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c.";
const char* const kBadSetup = "C\xc3\xa0i \xc4\x91\xe1\xba\xb7t AI ch\xc6\xb0" "a h\xe1\xbb\xa3p l\xe1\xbb\x87. B\xe1\xba\xa5m C\xc3\x80I AI.";
// "Dang ban, thu lai sau mot giay."
const char* const kBusy = "\xc4\x90" "ang b\xe1\xba\xad" "n, th\xe1\xbb\xad l\xe1\xba\xa1i sau m\xe1\xbb\x99t gi\xc3\xa2y.";
const char* const kDot ="\xc2\xb7";
// "AI co the sai. Dung tang gain hay tat chong hu theo loi nay."
const char* const kCaution = "AI c\xc3\xb3 th\xe1\xbb\x83 sai. \xc4\x90\xe1\xbb\xabng t\xc4\x83ng gain hay t\xe1\xba\xaft ch\xe1\xbb\x91ng h\xc3\xba theo l\xe1\xbb\x9di n\xc3\xa0y.";

// Lane L3a: the AI mode switch, the proposals list. Same escaped-UTF-8 rule.
const char* const kModeOff = "T\xe1\xba\xaeT";
const char* const kModeShadow = "B\xc3\x93NG";
const char* const kModeSuggest = "G\xe1\xbb\xa2I \xc3\x9d";
const char* const kModeAct = "T\xe1\xbb\xb0 L\xc3\x81I";
const char* const kExplainOff = "AI kh\xc3\xb4ng ch\xe1\xba\xa1y. Detector l\xc3\xa0m vi\xe1\xbb\x87" "c nh\xc6\xb0 th\xc6\xb0\xe1\xbb\x9dng.";
const char* const kExplainShadow = "M\xe1\xba\xa1ng n\xc6\xa1-ron ch\xe1\xba\xa5m \xc4\x91i\xe1\xbb\x83m v\xc3\xa0 ghi log. Kh\xc3\xb4ng \xc4\x91\xe1\xbb\x95i g\xc3\xac tr\xc3\xaan notch.";
const char* const kExplainSuggest = "AI t\xe1\xbb\xb1 xem bu\xe1\xbb\x95i di\xe1\xbb\x85n khi c\xc3\xb3 s\xe1\xbb\xb1 ki\xe1\xbb\x87n, t\xe1\xbb\x91i \xc4\x91" "a 12 l\xc6\xb0\xe1\xbb\xa3t/gi\xe1\xbb\x9d, d\xc3\xb9ng kho\xc3\xa1 c\xe1\xbb\xa7" "a b\xe1\xba\xa1n. Ch\xe1\xbb\x89 \xc4\x91\xe1\xbb\x81 xu\xe1\xba\xa5t: notch ch\xe1\xbb\x89 \xc4\x91\xe1\xbb\x95i khi b\xe1\xba\xa1n b\xe1\xba\xa5m \xc3\x81P D\xe1\xbb\xa4NG.";
const char* const kProposalsCaption = "\xc4\x90\xe1\xbb\x80 XU\xe1\xba\xa4T";
const char* const kApply = "\xc3\x81P D\xe1\xbb\xa4NG";
const char* const kDismiss = "B\xe1\xbb\x8e";
const char* const kDismissAll = "B\xe1\xbb\x8e H\xe1\xba\xbeT";
const char* const kDeepen = "\xc4\x90\xc3\xa0o s\xc3\xa2u notch ";
const char* const kDeepenTo = " xu\xe1\xbb\x91ng ";
const char* const kHold = "Gi\xe1\xbb\xaf notch ";
const char* const kHoldMore = " th\xc3\xaam ";
const char* const kRelease = "Nh\xe1\xba\xa3 notch ";
const char* const kReasonRecurring = "t\xe1\xba\xa7n s\xe1\xbb\x91 quay l\xe1\xba\xa1i nhi\xe1\xbb\x81u l\xe1\xba\xa7n";
const char* const kReasonStill = "v\xe1\xba\xabn rung \xe1\xbb\x9f \xc4\x91\xe1\xbb\x99 s\xc3\xa2u hi\xe1\xbb\x87n t\xe1\xba\xa1i";
const char* const kReasonShow = "\xc4\x91" "ang di\xe1\xbb\x85n";
const char* const kReasonFalse = "\xc4\x91\xc6\xb0\xe1\xbb\xa3" "c ch\xe1\xba\xa5m l\xc3\xa0 nh\xe1\xba\xa7m";
const char* const kReasonStale = "l\xc3\xa2u kh\xc3\xb4ng t\xc3\xa1i di\xe1\xbb\x85n";
// Lane L3b: APPLY / UNDO. Fixed sentences, one per refusal / state value; no model text ever.
const char* const kLedgerCaption = "\xc4\x90\xc3\x83 \xc3\x81P D\xe1\xbb\xa4NG";
const char* const kUndo = "HO\xc3\x80N T\xc3\x81" "C";
const char* const kUndoAll = "HO\xc3\x80N T\xc3\x81" "C H\xe1\xba\xbeT AI";
const char* const kStateApplied = "\xc4\x91" "ang \xc3\xa1p d\xe1\xbb\xa5ng";
const char* const kStateUndone = "\xc4\x91\xc3\xa3 ho\xc3\xa0n t\xc3\xa1" "c";
const char* const kStateSuperseded = "\xc4\x91\xc3\xa3 b\xe1\xbb\x8b thay";
const char* const kStateNotUndoable = "kh\xc3\xb4ng ho\xc3\xa0n t\xc3\xa1" "c \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c";
const char* const kNoticeApplied = "\xc4\x90\xc3\xa3 \xc3\xa1p d\xe1\xbb\xa5ng.";
const char* const kNoticeUndone = "\xc4\x90\xc3\xa3 ho\xc3\xa0n t\xc3\xa1" "c.";
const char* const kNoticeUndoneSuffix = " thay \xc4\x91\xe1\xbb\x95i c\xe1\xbb\xa7" "a AI \xc4\x91\xc3\xa3 ho\xc3\xa0n t\xc3\xa1" "c.";
const char* const kNoticeNothingToUndo = "Kh\xc3\xb4ng c\xc3\xb3 g\xc3\xac \xc4\x91\xe1\xbb\x83 ho\xc3\xa0n t\xc3\xa1" "c.";
const char* const kNoticeRinging = "\xc4\x90\xc3\xa3 ho\xc3\xa0n t\xc3\xa1" "c, nh\xc6\xb0ng notch n\xc3\xa0y c\xc3\xb2n rung. Theo d\xc3\xb5i.";
const char* const kNoticeUndoFailed = "Kh\xc3\xb4ng ho\xc3\xa0n t\xc3\xa1" "c \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c.";
const char* const kNoticeNotApplied = "Kh\xc3\xb4ng \xc3\xa1p d\xe1\xbb\xa5ng \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c.";
const char* const kRefUnknownNid = "Notch n\xc3\xa0y kh\xc3\xb4ng c\xc3\xb2n n\xe1\xbb\xaf" "a.";
const char* const kRefFrequencyMismatch = "Notch \xc4\x91\xc3\xa3 d\xe1\xbb\x9di sang t\xe1\xba\xa7n s\xe1\xbb\x91 kh\xc3\xa1" "c.";
const char* const kRefNotDetectorOrigin = "Notch n\xc3\xa0y do ng\xc6\xb0\xe1\xbb\x9di \xc4\x91\xe1\xba\xb7t, AI kh\xc3\xb4ng \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c \xc4\x91\xe1\xbb\xa5ng.";
const char* const kRefNotDeeper = "Notch \xc4\x91\xc3\xa3 s\xc3\xa2u b\xe1\xba\xb1ng m\xe1\xbb\xa9" "c \xc4\x91\xe1\xbb\x81 xu\xe1\xba\xa5t.";
const char* const kRefBeyondCeiling = "\xc4\x90\xc3\xa3 t\xe1\xbb\x9bi \xc4\x91\xe1\xbb\x99 s\xc3\xa2u t\xe1\xbb\x91i \xc4\x91" "a c\xe1\xbb\xa7" "a notch.";
const char* const kRefMoreThanOneRung = "\xc4\x90\xe1\xbb\x81 xu\xe1\xba\xa5t v\xc6\xb0\xe1\xbb\xa3t qu\xc3\xa1 m\xe1\xbb\x99t n\xe1\xba\xa5" "c.";
const char* const kRefRingRiskNotLow = "C\xc3\xb2n nguy c\xc6\xa1 h\xc3\xba, ch\xc6\xb0" "a nh\xe1\xba\xa3 \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c.";
const char* const kRefInvalidField = "\xc4\x90\xe1\xbb\x81 xu\xe1\xba\xa5t kh\xc3\xb4ng h\xe1\xbb\xa3p l\xe1\xbb\x87.";
const char* const kRefStale = "\xc4\x90\xe1\xbb\x81 xu\xe1\xba\xa5t \xc4\x91\xc3\xa3 c\xc5\xa9: thi\xe1\xba\xbft b\xe1\xbb\x8b ho\xe1\xba\xb7" "c c\xe1\xba\xa5u h\xc3\xacnh v\xe1\xbb\xab" "a \xc4\x91\xe1\xbb\x95i.";
const char* const kRefEngineNotAuto = "Ch\xe1\xbb\x89 \xc3\xa1p d\xe1\xbb\xa5ng \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c \xe1\xbb\x9f ch\xe1\xba\xbf \xc4\x91\xe1\xbb\x99 AUTO.";
const char* const kRefMeasuring = "\xc4\x90" "ang \xc4\x91o soundcheck.";
const char* const kRefModeNotEnabled = "AI ch\xc6\xb0" "a \xe1\xbb\x9f n\xe1\xba\xa5" "c G\xe1\xbb\xa2I \xc3\x9d.";
const char* const kRefModeBelowAct = "T\xe1\xbb\xb0 L\xc3\x81I ch\xc6\xb0" "a m\xe1\xbb\x9f \xe1\xbb\x9f b\xe1\xba\xa3n n\xc3\xa0y.";
const char* const kRefNoActionTool = "Kh\xc3\xb4ng c\xc3\xb3 g\xc3\xac \xc4\x91\xe1\xbb\x83 \xc3\xa1p d\xe1\xbb\xa5ng.";
const char* const kRefReleaseRunning = "\xc4\x90" "ang nh\xe1\xba\xa3 m\xe1\xbb\x99t notch \xe1\xbb\x9f \xc4\x91\xc3\xa2y.";
const char* const kRefHoldActive = "Notch \xc4\x91" "ang \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c gi\xe1\xbb\xaf.";
const char* const kRefReleaseTooSoon = "V\xe1\xbb\xab" "a nh\xe1\xba\xa3 xong, ch\xe1\xbb\x9d {m} ph\xc3\xbat.";
const char* const kRefTooManyReleases = "L\xc6\xb0\xe1\xbb\xa3t n\xc3\xa0y \xc4\x91\xc3\xa3 nh\xe1\xba\xa3 \xc4\x91\xe1\xbb\xa7 {n} notch.";
const char* const kRefNotchReleasing = "Notch " "\xc4\x91" "ang " "\xc4\x91\xc6\xb0\xe1\xbb\xa3" "c nh\xe1\xba\xa3, ho\xc3\xa0n t\xc3\xa1" "c l\xe1\xbb\x87nh nh\xe1\xba\xa3 tr\xc6\xb0\xe1\xbb\x9b" "c.";
const char* const kActNeedsCreds = "T\xe1\xbb\xb0 L\xc3\x81I: c\xe1\xba\xa7n kho\xc3\xa1 API v\xc3\xa0 \xc4\x91\xe1\xbb\x93ng \xc3\xbd chia s\xe1\xba\xbb d\xe1\xbb\xaf li\xe1\xbb\x87u (C\xc3\x80I AI).";
const char* const kActNeedsServer = "T\xe1\xbb\xb0 L\xc3\x81I: c\xe1\xba\xa7n \xc4\x91\xe1\xbb\x8b" "a ch\xe1\xbb\x89 m\xc3\xa1y ch\xe1\xbb\xa7 h\xe1\xbb\xa3p l\xe1\xbb\x87 v\xc3\xa0 \xc4\x91\xe1\xbb\x93ng \xc3\xbd chia s\xe1\xba\xbb d\xe1\xbb\xaf li\xe1\xbb\x87u (C\xc3\x80I AI).";
const char* const kActNeedsHttps = "T\xe1\xbb\xb0 L\xc3\x81I: m\xc3\xa1y ch\xe1\xbb\xa7 ngo\xc3\xa0i m\xc3\xa1y n\xc3\xa0y ph\xe1\xba\xa3i d\xc3\xb9ng https:// (C\xc3\x80I AI).";
const char* const kActNeedsAuto = "Ch\xe1\xbb\x89 b\xe1\xba\xadt T\xe1\xbb\xb0 L\xc3\x81I khi \xc4\x91" "ang \xe1\xbb\x9f AUTO.";
const char* const kDemoFailures = "T\xe1\xbb\xb0 L\xc3\x81I \xc4\x91\xc3\xa3 t\xe1\xba\xaft: AI l\xe1\xbb\x97i {n} l\xc6\xb0\xe1\xbb\xa3t li\xc3\xaan ti\xe1\xba\xbfp. M\xe1\xbb\x9f l\xe1\xba\xa1i app \xc4\x91\xe1\xbb\x83 b\xe1\xba\xadt l\xe1\xba\xa1i.";
const char* const kDemoUndos = "T\xe1\xbb\xb0 L\xc3\x81I \xc4\x91\xc3\xa3 t\xe1\xba\xaft: b\xe1\xba\xa1n ho\xc3\xa0n t\xc3\xa1" "c {n} l\xe1\xba\xa7n trong {m} ph\xc3\xbat. M\xe1\xbb\x9f l\xe1\xba\xa1i app \xc4\x91\xe1\xbb\x83 b\xe1\xba\xadt l\xe1\xba\xa1i.";
const char* const kDemoEngine = "T\xe1\xbb\xb0 L\xc3\x81I \xc4\x91\xc3\xa3 t\xe1\xba\xaft: m\xc3\xa1y r\xe1\xbb\x9di AUTO ho\xe1\xba\xb7" "c \xc4\x91" "ang \xc4\x91o. V\xe1\xbb\x81 AUTO r\xe1\xbb\x93i b\xe1\xba\xa5m T\xe1\xbb\xb0 L\xc3\x81I \xc4\x91\xe1\xbb\x83 b\xe1\xba\xadt l\xe1\xba\xa1i.";
const char* const kDemoCredentials = "T\xe1\xbb\xb0 L\xc3\x81I \xc4\x91\xc3\xa3 t\xe1\xba\xaft: kho\xc3\xa1 API, \xc4\x91\xe1\xbb\x93ng \xc3\xbd ho\xe1\xba\xb7" "c c\xe1\xba\xa5u h\xc3\xacnh AI \xc4\x91\xc3\xa3 \xc4\x91\xe1\xbb\x95i. Ki\xe1\xbb\x83m tra C\xc3\x80I AI r\xe1\xbb\x93i b\xe1\xba\xa5m T\xe1\xbb\xb0 L\xc3\x81I \xc4\x91\xe1\xbb\x83 b\xe1\xba\xadt l\xe1\xba\xa1i.";
const char* const kDemoWorld = "T\xe1\xbb\xb0 L\xc3\x81I \xc4\x91\xc3\xa3 t\xe1\xba\xaft: \xc4\x91\xe1\xbb\x95i thi\xe1\xba\xbft b\xe1\xbb\x8b, n\xe1\xba\xa1p preset ho\xe1\xba\xb7" "c xo\xc3\xa1 h\xe1\xba\xbft notch. B\xe1\xba\xa5m T\xe1\xbb\xb0 L\xc3\x81I \xc4\x91\xe1\xbb\x83 b\xe1\xba\xadt l\xe1\xba\xa1i.";
const char* const kActConfirm = "AI s\xe1\xba\xbd t\xe1\xbb\xb1 \xc4\x91\xc3\xa0o s\xc3\xa2u m\xe1\xbb\x99t b\xe1\xba\xad" "c, gi\xe1\xbb\xaf ho\xe1\xba\xb7" "c nh\xe1\xba\xa3 c\xc3\xa1" "c notch do detector \xc4\x91\xe1\xba\xb7t, kh\xc3\xb4ng bao gi\xe1\xbb\x9d t\xc4\x83ng m\xe1\xbb\xa9" "c. B\xe1\xba\xa1n ho\xc3\xa0n t\xc3\xa1" "c \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c \xe1\xbb\x9f \xc4\x90\xc3\x83 \xc3\x81P D\xe1\xbb\xa4NG.";
const char* const kActNetworkNote = "M\xe1\xba\xa1ng n\xc6\xa1-ron c\xc5\xa9ng c\xc3\xb3 th\xe1\xbb\x83 \xc4\x91\xc3\xa0o s\xc3\xa2u th\xc3\xaam m\xe1\xbb\x99t b\xe1\xba\xad" "c \xc4\x91\xe1\xbb\x99 s\xc3\xa2u kh\xe1\xbb\x9fi \xc4\x91\xe1\xba\xa7u c\xe1\xbb\xa7" "a notch m\xe1\xbb\x9bi. C\xc3\xa1" "c l\xe1\xba\xa7n \xc4\x91\xc3\xb3 kh\xc3\xb4ng n\xe1\xba\xb1m trong \xc4\x90\xc3\x83 \xc3\x81P D\xe1\xbb\xa4NG v\xc3\xa0 kh\xc3\xb4ng ho\xc3\xa0n t\xc3\xa1" "c \xe1\xbb\x9f \xc4\x91\xc3\xb3 (c\xe1\xbb\x99t BY hi\xe1\xbb\x87n N).";
const char* const kActConfirmButton = "X\xc3\x81" "C NH\xe1\xba\xacN";
const char* const kActCancelButton = "H\xe1\xbb\xa6Y";
const char* const kActConfirmStatus = "B\xe1\xba\xadt T\xe1\xbb\xb0 L\xc3\x81I?";
const char* const kExplainAct = "AI t\xe1\xbb\xb1 \xc3\xa1p d\xe1\xbb\xa5ng \xc4\x91\xe1\xbb\x81 xu\xe1\xba\xa5t \xc4\x91\xc3\xa3 qua ki\xe1\xbb\x83m: \xc4\x91\xc3\xa0o s\xc3\xa2u m\xe1\xbb\x99t b\xe1\xba\xad" "c, gi\xe1\xbb\xaf, nh\xe1\xba\xa3 notch do detector \xc4\x91\xe1\xba\xb7t (t\xe1\xbb\x91i \xc4\x91" "a {n} vi\xe1\xbb\x87" "c / {m} ph\xc3\xbat). Ho\xc3\xa0n t\xc3\xa1" "c \xe1\xbb\x9f \xc4\x90\xc3\x83 \xc3\x81P D\xe1\xbb\xa4NG.";
const char* const kTagAi = "AI";
const char* const kTagYou = "B\xe1\xba\xa0N";
const char* const kRefTooManyDeepens = "L\xc6\xb0\xe1\xbb\xa3t n\xc3\xa0y AI \xc4\x91\xc3\xa3 t\xe1\xbb\xb1 \xc4\x91\xc3\xa0o s\xc3\xa2u \xc4\x91\xe1\xbb\xa7 {n} notch.";
const char* const kRefTooManyHolds = "L\xc6\xb0\xe1\xbb\xa3t n\xc3\xa0y AI \xc4\x91\xc3\xa3 t\xe1\xbb\xb1 gi\xe1\xbb\xaf \xc4\x91\xe1\xbb\xa7 {n} notch.";
const char* const kRefNotchActed = "AI \xc4\x91\xc3\xa3 t\xe1\xbb\xb1 x\xe1\xbb\xad l\xc3\xbd notch n\xc3\xa0y trong l\xc6\xb0\xe1\xbb\xa3t n\xc3\xa0y.";
const char* const kRefRollingLimit = "AI \xc4\x91\xc3\xa3 t\xe1\xbb\xb1 l\xc3\xa0m \xc4\x91\xe1\xbb\xa7 {n} vi\xe1\xbb\x87" "c trong {m} ph\xc3\xbat.";
const char* const kRefDeepenTooSoon = "Notch n\xc3\xa0y v\xe1\xbb\xab" "a \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c AI \xc4\x91\xc3\xa0o s\xc3\xa2u, ch\xe1\xbb\x9d {m} ph\xc3\xbat.";
const char* const kRefOffLimits = "B\xe1\xba\xa1n v\xe1\xbb\xab" "a ho\xc3\xa0n t\xc3\xa1" "c notch n\xc3\xa0y, AI \xc4\x91\xe1\xbb\x83 y\xc3\xaan {m} ph\xc3\xbat.";
const char* const kRefHoldBudget = "AI \xc4\x91\xc3\xa3 t\xe1\xbb\xb1 gi\xe1\xbb\xaf notch n\xc3\xa0y \xc4\x91\xe1\xbb\xa7 {n} l\xe1\xba\xa7n trong {m} ph\xc3\xbat.";
const char* const kRefHoldAlreadyActive = "Notch \xc4\x91\xc3\xa3 c\xc3\xb3 l\xe1\xbb\x87nh gi\xe1\xbb\xaf AI, ho\xc3\xa0n t\xc3\xa1" "c l\xe1\xbb\x87nh gi\xe1\xbb\xaf tr\xc6\xb0\xe1\xbb\x9b" "c.";
const char* const kNoticeUndoNewerFirst = "Ho\xc3\xa0n t\xc3\xa1" "c l\xe1\xbb\x87nh m\xe1\xbb\x9bi h\xc6\xa1n tr\xc6\xb0\xe1\xbb\x9b" "c.";
const char* const kNoticeUndoMeasuring = "\xc4\x90" "ang \xc4\x91o soundcheck, ch\xc6\xb0" "a ho\xc3\xa0n t\xc3\xa1" "c \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c.";
const char* const kNoticeUndoSoundcheck = "\xc4\x90" "ang \xe1\xbb\x9f ch\xe1\xba\xbf \xc4\x91\xe1\xbb\x99 SOUNDCHECK, ch\xc6\xb0" "a ho\xc3\xa0n t\xc3\xa1" "c \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c.";
const char* const kStNotReleasing = "Kh\xc3\xb4ng c\xc3\xb3 l\xc6\xb0\xe1\xbb\xa3t nh\xe1\xba\xa3 n\xc3\xa0o \xc4\x91" "ang ch\xe1\xba\xa1y.";
const char* const kStStateChanged = "Notch \xc4\x91\xc3\xa3 kh\xc3\xa1" "c l\xc3\xba" "c AI \xc4\x91\xe1\xba\xb7t: kh\xc3\xb4ng ho\xc3\xa0n t\xc3\xa1" "c \xc4\x91\xc6\xb0\xe1\xbb\xa3" "c.";
const char* const kStRejected = "B\xe1\xbb\x99 l\xe1\xbb\x8d" "c t\xe1\xbb\xab ch\xe1\xbb\x91i \xc4\x91\xe1\xbb\x99 s\xc3\xa2u n\xc3\xa0y.";

juce::String utf8 (const char* s) { return juce::String::fromUTF8 (s); }

constexpr float kLeftPad      = 10.0f;
constexpr float kRightPad     = 10.0f;
constexpr float kDotSize      = 7.0f;
constexpr float kDotGap       = 8.0f;
constexpr float kTitleSize    = 14.0f;
constexpr float kAdviceSize   = 13.0f;
constexpr int   kRowPadTop    = 7;
constexpr int   kRowPadBottom = 8;
constexpr int   kTitleGap     = 3;
constexpr int   kButtonHeight = 22;
constexpr float kFooterSize   = 12.0f;
constexpr int   kBlockPad     = 8;
constexpr int   kFooterGap    = 6;
constexpr int   kButtonGap    = 6;
constexpr float kCautionSize  = 12.0f;
constexpr int   kCautionPad   = 5;

// Lane L3a.
constexpr int   kSwitchHeight       = 22;
constexpr int   kChipGap            = 12;
constexpr float kExplainerSize      = 12.0f;
constexpr int   kExplainerPad       = 2;
constexpr int   kProposalPadV       = 6;
constexpr int   kProposalButtonH    = 22;
constexpr int   kProposalButtonGap  = 4;
constexpr int   kProposalTextGap    = 10;
constexpr int   kMinProposalsRows   = 46;    // the proposals section always keeps one row's room
constexpr int   kMinMainListHeight  = 40;    // and the answer area never gets squeezed below this

juce::StringArray modeLabels()
{
    return juce::StringArray { utf8 (kModeOff), utf8 (kModeShadow), utf8 (kModeSuggest), utf8 (kModeAct) };
}

int segmentOf (AiMode mode)
{
    switch (mode)
    {
        case AiMode::Off:     return 0;
        case AiMode::Shadow:  return 1;
        case AiMode::Suggest: return 2;
        case AiMode::Act:     return 3;
    }
    return 1;
}

constexpr int kActSegment = 3;

// The sentence of a proposal as (text, isNumber) parts: numbers go in the mono
// face, words in the body face. Built ONLY from typed fields -- there is no
// model text anywhere in a proposal.
using SentencePart = std::pair<juce::String, bool>;

std::vector<SentencePart> sentenceParts (const ShownProposal& sp)
{
    using Tool = AiProposal::Tool;
    const auto dash = juce::String (" ") + juce::String::charToString ((juce::juce_wchar) 0x2014) + " ";
    const auto hz = NotchListPanel::formatFrequency (sp.hz);

    std::vector<SentencePart> parts;
    switch (sp.proposal.tool)
    {
        case Tool::Deepen:
            parts = { { utf8 (kDeepen), false }, { hz, true }, { utf8 (kDeepenTo), false },
                      { NotchListPanel::formatDepthDb (sp.proposal.targetDb), true } };
            break;
        case Tool::Hold:
            parts = { { utf8 (kHold), false }, { hz, true }, { utf8 (kHoldMore), false },
                      { juce::String (sp.proposal.holdSeconds) + " s", true } };
            break;
        case Tool::Release:
            parts = { { utf8 (kRelease), false }, { hz, true } };
            break;
        case Tool::NoAction:
            return {};   // never shown
    }
    parts.push_back ({ dash, false });
    parts.push_back ({ CopilotPanel::reasonText (sp.proposal.reason), false });
    return parts;
}

float textLeft() { return kLeftPad + kDotSize + kDotGap; }

juce::Colour dotColour (const juce::String& severity)
{
    if (severity == "alert") return az::theme::danger;
    if (severity == "warn")  return az::theme::warn;
    return az::theme::dim;
}
} // namespace

//==============================================================================
class CopilotPanel::ListContent : public juce::Component
{
public:
    struct Row
    {
        juce::Colour dot;
        juce::String title;
        juce::String advice;
        juce::TextLayout layout;
        int titleH = 0;
        int height = 0;
    };

    void setBlock (const juce::String& text, const juce::String& footer, juce::Colour colour)
    {
        rows_.clear();
        hasBlock_ = true;
        blockText_ = text;
        blockFooter_ = footer;
        blockColour_ = colour;
    }

    juce::String blockText() const { return hasBlock_ ? blockText_ : juce::String(); }
    juce::String blockFooter() const { return hasBlock_ ? blockFooter_ : juce::String(); }

    void setFindings (const std::vector<CopilotFinding>& findings)
    {
        hasBlock_ = false;
        rows_.clear();
        for (const auto& f : findings)
        {
            Row r;
            r.dot    = dotColour (f.severity);
            r.title  = f.title;
            r.advice = f.advice;
            rows_.push_back (std::move (r));
        }
    }

    // Measures every row with the real font at the width it will be drawn at.
    void layoutForWidth (int width)
    {
        width_ = juce::jmax (1, width);
        const float adviceW = juce::jmax (1.0f, (float) width_ - textLeft() - kRightPad);

        int total = 0;

        if (hasBlock_)
        {
            juce::AttributedString as;
            as.setJustification (juce::Justification::topLeft);
            as.setWordWrap (juce::AttributedString::byWord);
            as.append (blockText_, az::theme::baseFont (kAdviceSize), blockColour_);
            blockLayout_.createLayout (as, juce::jmax (1.0f, (float) width_ - kLeftPad - kRightPad));

            blockTextH_ = (int) std::ceil (blockLayout_.getHeight());
            blockFooterH_ = blockFooter_.isEmpty()
                                ? 0
                                : juce::roundToInt (std::ceil (az::theme::monoFont (kFooterSize).getHeight()));
            total = kBlockPad + blockTextH_
                    + (blockFooterH_ > 0 ? kFooterGap + blockFooterH_ : 0) + kBlockPad;
        }

        for (auto& r : rows_)
        {
            juce::AttributedString as;
            as.setJustification (juce::Justification::topLeft);
            as.setWordWrap (juce::AttributedString::byWord);
            as.append (r.advice, az::theme::baseFont (kAdviceSize), az::theme::dim);
            r.layout.createLayout (as, adviceW);

            r.titleH = juce::roundToInt (std::ceil (az::theme::baseFont (kTitleSize).getHeight()));
            const int adviceH = (int) std::ceil (r.layout.getHeight());
            r.height = kRowPadTop + r.titleH + (adviceH > 0 ? kTitleGap + adviceH : 0) + kRowPadBottom;
            total += r.height;
        }

        setSize (width_, total);
        repaint();
    }

    int rowCount() const { return (int) rows_.size(); }
    int rowHeight (int i) const { return i >= 0 && i < rowCount() ? rows_[(size_t) i].height : 0; }
    // Findings rows or a text block (answer / error) are showing: the proposals
    // section must leave them their minimum room. An idle or clean list is empty.
    bool hasContent() const { return hasBlock_ || ! rows_.empty(); }

    void paint (juce::Graphics& g) override
    {
        using namespace az::theme;

        g.fillAll (panel);

        if (hasBlock_)
        {
            const float w = (float) width_ - kLeftPad - kRightPad;
            blockLayout_.draw (g, juce::Rectangle<float> (kLeftPad, (float) kBlockPad, w, (float) blockTextH_));

            if (blockFooterH_ > 0)
            {
                g.setColour (faded);
                g.setFont (monoFont (kFooterSize));
                g.drawText (blockFooter_,
                            juce::Rectangle<float> (kLeftPad, (float) (kBlockPad + blockTextH_ + kFooterGap),
                                                    w, (float) blockFooterH_),
                            juce::Justification::centredLeft, true);
            }
            return;
        }

        const auto clip = g.getClipBounds();
        int y = 0;

        for (const auto& r : rows_)
        {
            const int bottom = y + r.height;
            if (bottom >= clip.getY() && y <= clip.getBottom())
            {
                const float titleCentre = (float) (y + kRowPadTop) + (float) r.titleH * 0.5f;
                g.setColour (r.dot);
                g.fillEllipse (juce::Rectangle<float> (kDotSize, kDotSize)
                                   .withCentre ({ kLeftPad + kDotSize * 0.5f, titleCentre }));

                const float tx = textLeft();
                const float tw = (float) width_ - tx - kRightPad;

                g.setColour (text);
                g.setFont (baseFont (kTitleSize));
                g.drawText (r.title, juce::Rectangle<float> (tx, (float) (y + kRowPadTop), tw, (float) r.titleH),
                            juce::Justification::centredLeft, true);

                r.layout.draw (g, juce::Rectangle<float> (tx, (float) (y + kRowPadTop + r.titleH + kTitleGap),
                                                          tw, (float) (r.height - kRowPadTop - r.titleH - kTitleGap)));
            }

            g.setColour (shade);
            g.fillRect (0, bottom - 1, width_, 1);
            y = bottom;
        }
    }

private:
    std::vector<Row> rows_;
    int width_ = 1;

    bool hasBlock_ = false;
    juce::String blockText_, blockFooter_;
    juce::Colour blockColour_;
    juce::TextLayout blockLayout_;
    int blockTextH_ = 0, blockFooterH_ = 0;
};

//==============================================================================
// Lane L3a: the proposal rows. Each row is one fixed sentence plus two REAL
// buttons (the verdict-button pattern of the notch table: ghost style, mono
// face). The rows are rebuilt only when the list actually changes, so a click
// never lands on a button that a timer tick has just replaced; a rebuilt
// row's buttons are parked in `retired_` until the next rebuild, because BO
// (and, lane L3b, APPLY) removes its own row from inside the button's onClick.
//
// Lane L3b: APPLY is enabled when the supervisor says the proposal would be
// accepted NOW (a verdict per id). A change of verdict alone never rebuilds the
// rows: the button's enabled state and the one-line reason under the sentence are
// updated in place, so a click is never lost to a rebuild that a tick caused.
// Buttons act on ids; a click on a row whose proposal left the list does nothing
// (the handler in MainComponent re-checks the book).
class CopilotPanel::ProposalsContent : public juce::Component
{
public:
    struct Row
    {
        std::uint32_t id = 0;
        juce::String sentence;
        juce::String reason;               // the fixed refusal sentence; empty when APPLY is allowed
        bool allowed = false;
        std::vector<SentencePart> parts;
        juce::TextLayout layout;
        std::unique_ptr<juce::TextButton> apply, dismiss;
        int height = 0;
    };

    std::function<void (std::uint32_t)> onDismiss;
    std::function<void (std::uint32_t)> onApply;

    static int applyWidth()   { return juce::roundToInt (az::theme::stringWidth (az::theme::monoFont (az::theme::chipFontSize), utf8 (kApply))) + 18; }
    static int dismissWidth() { return juce::roundToInt (az::theme::stringWidth (az::theme::monoFont (az::theme::chipFontSize), utf8 (kDismiss))) + 18; }

    static const AiSupervisor::ApplyVerdict* verdictFor (const std::vector<AiSupervisor::ApplyVerdict>& verdicts, std::uint32_t id)
    {
        for (const auto& v : verdicts)
            if (v.id == id)
                return &v;
        return nullptr;
    }

    // True when `proposals` would build exactly the rows already showing.
    bool sameAs (const std::vector<ShownProposal>& proposals) const
    {
        if (proposals.size() != rows_.size())
            return false;
        for (std::size_t i = 0; i < rows_.size(); ++i)
            if (rows_[i].id != proposals[i].id || rows_[i].sentence != CopilotPanel::proposalSentence (proposals[i]))
                return false;
        return true;
    }

    // Applies the verdicts to the rows already showing. True when anything visible changed
    // (the caller re-lays-out: a reason line changes a row's height).
    bool updateVerdicts (const std::vector<AiSupervisor::ApplyVerdict>& verdicts)
    {
        bool changed = false;
        for (auto& r : rows_)
        {
            const auto* v = verdictFor (verdicts, r.id);
            const bool allowed = v != nullptr && ! v->refusal.has_value();
            const auto reason = v != nullptr && v->refusal.has_value() ? CopilotPanel::refusalText (*v->refusal) : juce::String();
            if (allowed != r.allowed || reason != r.reason)
            {
                r.allowed = allowed;
                r.reason = reason;
                r.apply->setEnabled (allowed);
                changed = true;
            }
        }
        return changed;
    }

    void setProposals (const std::vector<ShownProposal>& proposals, const std::vector<AiSupervisor::ApplyVerdict>& verdicts)
    {
        retired_.clear();   // buttons retired by the PREVIOUS rebuild: nothing is inside their onClick any more
        for (auto& r : rows_)
        {
            for (auto* b : { r.apply.get(), r.dismiss.get() })
            {
                removeChildComponent (b);
                b->setVisible (false);
            }
            retired_.push_back (std::move (r.apply));
            retired_.push_back (std::move (r.dismiss));
        }
        rows_.clear();

        for (const auto& sp : proposals)
        {
            Row r;
            r.id = sp.id;
            r.parts = sentenceParts (sp);
            r.sentence = CopilotPanel::proposalSentence (sp);
            const auto* v = verdictFor (verdicts, sp.id);
            r.allowed = v != nullptr && ! v->refusal.has_value();
            r.reason = v != nullptr && v->refusal.has_value() ? CopilotPanel::refusalText (*v->refusal) : juce::String();

            r.apply = std::make_unique<juce::TextButton>();   // no tooltip argument: JUCE 9 trap
            r.apply->setButtonText (utf8 (kApply));
            r.apply->setEnabled (r.allowed);
            r.dismiss = std::make_unique<juce::TextButton>();
            r.dismiss->setButtonText (utf8 (kDismiss));
            const auto id = sp.id;
            r.apply->onClick = [this, id] { if (onApply != nullptr) onApply (id); };
            r.dismiss->onClick = [this, id] { if (onDismiss != nullptr) onDismiss (id); };

            for (auto* b : { r.apply.get(), r.dismiss.get() })
            {
                b->getProperties().set (juce::Identifier ("azStyle"), "ghost");
                b->setWantsKeyboardFocus (false);
                addAndMakeVisible (*b);
            }
            rows_.push_back (std::move (r));
        }
    }

    // Measures every sentence with the real fonts at the width it will be drawn at.
    void layoutForWidth (int width)
    {
        width_ = juce::jmax (1, width);
        const int buttonsW = applyWidth() + kProposalButtonGap + dismissWidth();
        const float textW = juce::jmax (1.0f, (float) width_ - kLeftPad - (float) buttonsW
                                                 - (float) kProposalTextGap - kRightPad);
        int y = 0;
        for (auto& r : rows_)
        {
            juce::AttributedString as;
            as.setJustification (juce::Justification::topLeft);
            as.setWordWrap (juce::AttributedString::byWord);
            for (const auto& [t, isNumber] : r.parts)
                as.append (t, isNumber ? az::theme::monoFont (kAdviceSize - 1.0f) : az::theme::baseFont (kAdviceSize),
                           az::theme::text);
            if (r.reason.isNotEmpty())
                as.append ("\n" + r.reason, az::theme::baseFont (kExplainerSize), az::theme::dim);
            r.layout.createLayout (as, textW);

            const int textH = (int) std::ceil (r.layout.getHeight());
            r.height = juce::jmax (textH, kProposalButtonH) + 2 * kProposalPadV;

            const int by = y + (r.height - kProposalButtonH) / 2;
            const int bx = width_ - (int) kRightPad - buttonsW;
            r.apply->setBounds (bx, by, applyWidth(), kProposalButtonH);
            r.dismiss->setBounds (bx + applyWidth() + kProposalButtonGap, by, dismissWidth(), kProposalButtonH);
            y += r.height;
        }
        setSize (width_, y);
        repaint();
    }

    int rowCount() const { return (int) rows_.size(); }
    int firstRowHeight() const { return rows_.empty() ? 0 : rows_.front().height; }
    juce::String sentence (int i) const { return i >= 0 && i < rowCount() ? rows_[(size_t) i].sentence : juce::String(); }
    juce::String reason (int i) const { return i >= 0 && i < rowCount() ? rows_[(size_t) i].reason : juce::String(); }
    juce::TextButton* applyButton (int i)   { return i >= 0 && i < rowCount() ? rows_[(size_t) i].apply.get() : nullptr; }
    juce::TextButton* dismissButton (int i) { return i >= 0 && i < rowCount() ? rows_[(size_t) i].dismiss.get() : nullptr; }

    void paint (juce::Graphics& g) override
    {
        using namespace az::theme;
        g.fillAll (panel);

        const auto clip = g.getClipBounds();
        const int buttonsW = applyWidth() + kProposalButtonGap + dismissWidth();
        const float tw = juce::jmax (1.0f, (float) width_ - kLeftPad - (float) buttonsW
                                               - (float) kProposalTextGap - kRightPad);
        int y = 0;
        for (const auto& r : rows_)
        {
            const int bottom = y + r.height;
            if (bottom >= clip.getY() && y <= clip.getBottom())
            {
                // Centred against the 22 px buttons when the sentence is one line.
                const float textH = r.layout.getHeight();
                const float ty = (float) y + ((float) r.height - textH) * 0.5f;
                r.layout.draw (g, juce::Rectangle<float> (kLeftPad, ty, tw, textH));
            }
            g.setColour (shade);
            g.fillRect (0, bottom - 1, width_, 1);
            y = bottom;
        }
    }

private:
    std::vector<Row> rows_;
    std::vector<std::unique_ptr<juce::TextButton>> retired_;
    int width_ = 1;
};

//==============================================================================
// Lane L3b: the undo ledger rows. One wrapped sentence ("what -- state") and, on an
// entry that can still be undone, a HOAN TAC button. The button's width is reserved
// on every row so the wrap does not change when an entry stops being undoable. A row
// is rebuilt only when an id or a state changes; the same retired_ scheme as above.
class CopilotPanel::LedgerContent : public juce::Component
{
public:
    struct Row
    {
        std::uint32_t id = 0;
        AiEntryState state = AiEntryState::Applied;
        juce::String sentence;             // what + em dash + state label
        std::vector<SentencePart> parts;
        juce::TextLayout layout;
        std::unique_ptr<juce::TextButton> undo;   // only while the entry is Applied
        bool blockedByNewer = false;              // a newer applied deepen of the same notch must be undone first
        int height = 0;
    };

    std::function<void (std::uint32_t)> onUndo;

    static int undoWidth() { return juce::roundToInt (az::theme::stringWidth (az::theme::monoFont (az::theme::chipFontSize), utf8 (kUndo))) + 18; }

    static std::vector<SentencePart> partsOf (const AiLedgerEntry& e)
    {
        const auto dash = juce::String (" ") + juce::String::charToString ((juce::juce_wchar) 0x2014) + " ";
        // Lane L3c: WHO did it, as a word (never a colour): "AI" for an autonomous apply, "BAN" for a click.
        return { { CopilotPanel::entryActorTag (e) + " " + juce::String::charToString ((juce::juce_wchar) 0x00b7) + " "
                       + CopilotPanel::entrySentence (e), false },
                 { dash, false }, { CopilotPanel::entryStateText (e.state), false } };
    }

    static juce::String joined (const std::vector<SentencePart>& parts)
    {
        juce::String out;
        for (const auto& p : parts)
            out += p.first;
        return out;
    }

    // `entries` is oldest first (the ledger's own order); the rows show it newest first.
    static std::vector<const AiLedgerEntry*> newestFirst (const std::vector<AiLedgerEntry>& entries)
    {
        std::vector<const AiLedgerEntry*> out;
        for (auto it = entries.rbegin(); it != entries.rend(); ++it)
            out.push_back (&*it);
        return out;
    }

    bool sameAs (const std::vector<AiLedgerEntry>& entries) const
    {
        const auto order = newestFirst (entries);
        if (order.size() != rows_.size())
            return false;
        for (std::size_t i = 0; i < rows_.size(); ++i)
            if (rows_[i].id != order[i]->id || rows_[i].state != order[i]->state)
                return false;
        return true;
    }

    void setEntries (const std::vector<AiLedgerEntry>& entries)
    {
        retired_.clear();
        for (auto& r : rows_)
            if (r.undo != nullptr)
            {
                removeChildComponent (r.undo.get());
                r.undo->setVisible (false);
                retired_.push_back (std::move (r.undo));
            }
        rows_.clear();

        for (const auto* e : newestFirst (entries))
        {
            Row r;
            r.id = e->id;
            r.state = e->state;
            r.parts = partsOf (*e);
            r.sentence = joined (r.parts);
            if (e->state == AiEntryState::Applied)
            {
                r.undo = std::make_unique<juce::TextButton>();
                r.undo->setButtonText (utf8 (kUndo));
                r.blockedByNewer = AiApplyLedger::blockedByNewer (entries, *e);
                r.undo->setEnabled (! r.blockedByNewer);
                const auto id = e->id;
                r.undo->onClick = [this, id] { if (onUndo != nullptr) onUndo (id); };
                r.undo->getProperties().set (juce::Identifier ("azStyle"), "ghost");
                r.undo->setWantsKeyboardFocus (false);
                addAndMakeVisible (*r.undo);
            }
            rows_.push_back (std::move (r));
        }
    }

    void layoutForWidth (int width)
    {
        width_ = juce::jmax (1, width);
        const float textW = juce::jmax (1.0f, (float) width_ - kLeftPad - (float) undoWidth()
                                                 - (float) kProposalTextGap - kRightPad);
        int y = 0;
        for (auto& r : rows_)
        {
            const auto colour = r.state == AiEntryState::Applied ? az::theme::text : az::theme::dim;
            juce::AttributedString as;
            as.setJustification (juce::Justification::topLeft);
            as.setWordWrap (juce::AttributedString::byWord);
            as.append (r.parts[0].first, az::theme::baseFont (kAdviceSize), colour);
            as.append (r.parts[1].first, az::theme::baseFont (kAdviceSize), az::theme::dim);
            as.append (r.parts[2].first, az::theme::baseFont (kAdviceSize), az::theme::dim);
            r.layout.createLayout (as, textW);

            const int textH = (int) std::ceil (r.layout.getHeight());
            r.height = juce::jmax (textH, kProposalButtonH) + 2 * kProposalPadV;
            if (r.undo != nullptr)
                r.undo->setBounds (width_ - (int) kRightPad - undoWidth(), y + (r.height - kProposalButtonH) / 2,
                                   undoWidth(), kProposalButtonH);
            y += r.height;
        }
        setSize (width_, y);
        repaint();
    }

    int rowCount() const { return (int) rows_.size(); }
    int firstRowHeight() const { return rows_.empty() ? 0 : rows_.front().height; }
    std::uint32_t idAt (int i) const { return i >= 0 && i < rowCount() ? rows_[(size_t) i].id : 0u; }
    juce::String sentence (int i) const { return i >= 0 && i < rowCount() ? rows_[(size_t) i].sentence : juce::String(); }
    juce::TextButton* undoButton (int i) { return i >= 0 && i < rowCount() ? rows_[(size_t) i].undo.get() : nullptr; }

    void paint (juce::Graphics& g) override
    {
        using namespace az::theme;
        g.fillAll (panel);

        const auto clip = g.getClipBounds();
        const float tw = juce::jmax (1.0f, (float) width_ - kLeftPad - (float) undoWidth()
                                               - (float) kProposalTextGap - kRightPad);
        int y = 0;
        for (const auto& r : rows_)
        {
            const int bottom = y + r.height;
            if (bottom >= clip.getY() && y <= clip.getBottom())
            {
                const float textH = r.layout.getHeight();
                const float ty = (float) y + ((float) r.height - textH) * 0.5f;
                r.layout.draw (g, juce::Rectangle<float> (kLeftPad, ty, tw, textH));
            }
            g.setColour (shade);
            g.fillRect (0, bottom - 1, width_, 1);
            y = bottom;
        }
    }

private:
    std::vector<Row> rows_;
    std::vector<std::unique_ptr<juce::TextButton>> retired_;
    int width_ = 1;
};

// Lane L3b: a one-shot timer that clears the notice line a few seconds after a click.
class CopilotPanel::NoticeTimer : public juce::Timer
{
public:
    std::function<void()> onFire;
    void timerCallback() override
    {
        stopTimer();
        if (onFire != nullptr)
            onFire();
    }
};

//==============================================================================
CopilotPanel::CopilotPanel()
    : content_ (std::make_unique<ListContent>()),
      modeSwitch_ (modeLabels()),
      proposalsContent_ (std::make_unique<ProposalsContent>()),
      ledgerContent_ (std::make_unique<LedgerContent>()),
      listTabs_ (juce::StringArray { utf8 (kProposalsCaption), utf8 (kLedgerCaption) }),
      noticeTimer_ (std::make_unique<NoticeTimer>())
{
    analyseButton_.setButtonText (utf8 (kButton));
    analyseButton_.setColour (juce::TextButton::textColourOffId, az::theme::accent);
    analyseButton_.setWantsKeyboardFocus (false);
    analyseButton_.onClick = [this]
    {
        if (state_ == State::running)
            return;
        if (onAnalyse != nullptr)
            onAnalyse();
    };
    addAndMakeVisible (analyseButton_);

    setupButton_.setButtonText (utf8 (kSetupButton));
    setupButton_.setColour (juce::TextButton::textColourOffId, az::theme::accent);
    setupButton_.setWantsKeyboardFocus (false);
    setupButton_.onClick = [this]
    {
        if (onOpenSetup != nullptr)
            onOpenSetup();
    };
    addAndMakeVisible (setupButton_);

    askEditor_.setMultiLine (false);
    askEditor_.setReturnKeyStartsNewLine (false);
    askEditor_.setFont (az::theme::baseFont (13.0f));
    askEditor_.setInputRestrictions (2000);
    askEditor_.setTextToShowWhenEmpty (utf8 (kPlaceholder), az::theme::faded);
    askEditor_.setColour (juce::TextEditor::backgroundColourId, az::theme::well);
    askEditor_.setColour (juce::TextEditor::outlineColourId, az::theme::border);
    askEditor_.setColour (juce::TextEditor::focusedOutlineColourId, az::theme::accent);
    askEditor_.setColour (juce::TextEditor::textColourId, az::theme::text);
    askEditor_.setColour (juce::TextEditor::highlightColourId, az::theme::accent.withAlpha (0.3f));
    askEditor_.onReturnKey = [this] { if (askEditor_.isEnabled()) submitQuestion(); };
    addAndMakeVisible (askEditor_);

    askButton_.setButtonText (utf8 (kAskButton));
    askButton_.setColour (juce::TextButton::textColourOffId, az::theme::accent);
    askButton_.setWantsKeyboardFocus (false);
    askButton_.onClick = [this]
    {
        if (state_ == State::asking)
        {
            if (onCancelAsk != nullptr)
                onCancelAsk();
        }
        else if (state_ != State::running)
        {
            submitQuestion();
        }
    };
    addAndMakeVisible (askButton_);

    viewport_.setViewedComponent (content_.get(), false);
    viewport_.setScrollBarsShown (true, false);
    addAndMakeVisible (viewport_);

    // Lane L3a. The Act segment is shown but disabled: dimmed by the theme, no
    // hover or press, and a label beside the switch says why. Its click path can still be
    // driven programmatically, so the handler refuses it too.
    modeSwitch_.getSegmentForTest (kActSegment).setEnabled (false);   // until MainComponent says a key + consent exist
    modeSwitch_.onSelected = [this] (int index)
    {
        if (! juce::isPositiveAndBelow (index, kActSegment + 1))
        {
            modeSwitch_.setSelectedIndex (segmentOf (aiMode_));
            return;
        }
        if (index == kActSegment)
        {
            // Lane L3c. Selecting TU LAI never changes the mode by itself: it opens the one inline confirmation.
            // A disabled segment (no key / no consent / a breaker took it away) refuses even a programmatic click.
            modeSwitch_.setSelectedIndex (segmentOf (aiMode_));
            if (actUsable() && aiMode_ != AiMode::Act)
                beginActConfirm();
            return;
        }
        endActConfirm();
        const AiMode mode = index == 0 ? AiMode::Off : index == 1 ? AiMode::Shadow : AiMode::Suggest;
        aiMode_ = mode;
        reflectAiMode();
        if (onAiModeSelected != nullptr)
            onAiModeSelected (mode);
    };
    addAndMakeVisible (modeSwitch_);

    // Lane L3c: the inline confirmation (NOT an OS dialog; no async path, so nothing can outlive the panel).
    // Both buttons live in the status row while it is pending.
    actConfirmButton_.setButtonText (utf8 (kActConfirmButton));
    actConfirmButton_.setWantsKeyboardFocus (false);
    actConfirmButton_.onClick = [this] { confirmAct(); };
    addChildComponent (actConfirmButton_);
    actCancelButton_.setButtonText (utf8 (kActCancelButton));
    actCancelButton_.getProperties().set (juce::Identifier ("azStyle"), "ghost");
    actCancelButton_.setWantsKeyboardFocus (false);
    actCancelButton_.onClick = [this] { endActConfirm(); };
    addChildComponent (actCancelButton_);

    dismissAllButton_.setButtonText (utf8 (kDismissAll));
    dismissAllButton_.getProperties().set (juce::Identifier ("azStyle"), "ghost");
    dismissAllButton_.setWantsKeyboardFocus (false);
    dismissAllButton_.onClick = [this] { if (onDismissAllProposals != nullptr) onDismissAllProposals(); };
    addChildComponent (dismissAllButton_);

    proposalsContent_->onDismiss = [this] (std::uint32_t id) { if (onDismissProposal != nullptr) onDismissProposal (id); };
    proposalsContent_->onApply = [this] (std::uint32_t id) { if (onApplyProposal != nullptr) onApplyProposal (id); };
    proposalsViewport_.setViewedComponent (proposalsContent_.get(), false);
    proposalsViewport_.setScrollBarsShown (true, false);
    addChildComponent (proposalsViewport_);

    // Lane L3b: the undo ledger.
    undoAllButton_.setButtonText (utf8 (kUndoAll));
    undoAllButton_.getProperties().set (juce::Identifier ("azStyle"), "ghost");
    undoAllButton_.setWantsKeyboardFocus (false);
    undoAllButton_.setEnabled (false);
    undoAllButton_.onClick = [this] { if (onUndoAll != nullptr) onUndoAll(); };
    addChildComponent (undoAllButton_);

    ledgerContent_->onUndo = [this] (std::uint32_t id) { if (onUndoEntry != nullptr) onUndoEntry (id); };
    ledgerViewport_.setViewedComponent (ledgerContent_.get(), false);
    ledgerViewport_.setScrollBarsShown (true, false);
    addChildComponent (ledgerViewport_);

    listTabs_.onSelected = [this] (int index)
    {
        activeTab_ = index == 1 ? 1 : 0;
        userPickedTab_ = true;
        layoutList();
    };
    addChildComponent (listTabs_);

    noticeTimer_->onFire = [this] { setNotice ({}, false); };

    setOpaque (true);
    reflectAiMode();
    refreshStatus();
}

CopilotPanel::~CopilotPanel()
{
    noticeTimer_->stopTimer();
    viewport_.setViewedComponent (nullptr, false);
    proposalsViewport_.setViewedComponent (nullptr, false);
    ledgerViewport_.setViewedComponent (nullptr, false);
}

//==============================================================================
// Lane L3a
namespace
{
// D20: every number in a user-visible sentence is formatted from the ONE set of C++ constants.
juce::String fmtN (const char* text, int n = 0, int m = 0)
{
    return utf8 (text).replace ("{n}", juce::String (n)).replace ("{m}", juce::String (m));
}
int minutes (std::int64_t ms) { return (int) (ms / 60000); }
} // namespace

juce::String CopilotPanel::actNoteText() { return actBlockText (ActBlock::NeedsKeyAndConsent); }
juce::String CopilotPanel::actBlockText (const ActBlock block)
{
    switch (block)
    {
        case ActBlock::None:                  return {};
        case ActBlock::NeedsKeyAndConsent:    return utf8 (kActNeedsCreds);
        case ActBlock::NeedsServerAndConsent: return utf8 (kActNeedsServer);
        case ActBlock::NeedsHttps:            return utf8 (kActNeedsHttps);
        case ActBlock::NeedsAuto:             return utf8 (kActNeedsAuto);
    }
    return {};
}
juce::String CopilotPanel::demotionText (const AiDemotion cause)
{
    switch (cause)
    {
        case AiDemotion::ConsecutiveFailures: return fmtN (kDemoFailures, kAiFailureBreakerCount);
        case AiDemotion::HumanUndos:          return fmtN (kDemoUndos, kAiUndoBreakerCount, minutes (kAiUndoBreakerWindowMs));
        case AiDemotion::EngineOrMeasuring:   return utf8 (kDemoEngine);
        case AiDemotion::CredentialsLost:     return utf8 (kDemoCredentials);
        case AiDemotion::WorldChanged:        return utf8 (kDemoWorld);
    }
    return utf8 (kDemoWorld);
}
juce::String CopilotPanel::actConfirmText (const bool networkCanAct)
{
    // F4: ONE extra fixed sentence, only when an assist-authority network may ALSO deepen new notches.
    return utf8 (kActConfirm) + (networkCanAct ? " " + actNetworkNoteText() : juce::String());
}
juce::String CopilotPanel::actNetworkNoteText()    { return utf8 (kActNetworkNote); }
juce::String CopilotPanel::actConfirmStatusText()  { return utf8 (kActConfirmStatus); }
juce::String CopilotPanel::actConfirmLabel()       { return utf8 (kActConfirmButton); }
juce::String CopilotPanel::actCancelLabel()        { return utf8 (kActCancelButton); }
juce::String CopilotPanel::entryActorTag (const AiLedgerEntry& entry)
{
    return utf8 (entry.source == AiApplySource::Autonomous ? kTagAi : kTagYou);
}

// Lane L3b: every fixed sentence. Exhaustive switches (no default): a new enumerator is a compiler warning
// here and a failing loop in the tests, never a blank line on the console.
juce::String CopilotPanel::undoLabel()        { return utf8 (kUndo); }
juce::String CopilotPanel::undoAllLabel()     { return utf8 (kUndoAll); }
juce::String CopilotPanel::ledgerCaption()    { return utf8 (kLedgerCaption); }
juce::String CopilotPanel::appliedNoticeText()     { return utf8 (kNoticeApplied); }
juce::String CopilotPanel::undoneNoticeText()      { return utf8 (kNoticeUndone); }
juce::String CopilotPanel::undoneManyNoticeText (const int count) { return juce::String (count) + utf8 (kNoticeUndoneSuffix); }
juce::String CopilotPanel::nothingToUndoNoticeText() { return utf8 (kNoticeNothingToUndo); }
juce::String CopilotPanel::ringingNoticeText()     { return utf8 (kNoticeRinging); }
juce::String CopilotPanel::undoFailedNoticeText()  { return utf8 (kNoticeUndoFailed); }
juce::String CopilotPanel::undoBlockedNoticeText (const AiApplyLedger::Block block)
{
    switch (block)
    {
        case AiApplyLedger::Block::NewerFirst:       return utf8 (kNoticeUndoNewerFirst);
        case AiApplyLedger::Block::Measuring:        return utf8 (kNoticeUndoMeasuring);
        case AiApplyLedger::Block::EngineSoundcheck: return utf8 (kNoticeUndoSoundcheck);
        case AiApplyLedger::Block::None:             break;
    }
    return utf8 (kNoticeUndoFailed);
}
juce::String CopilotPanel::notAppliedNoticeText()  { return utf8 (kNoticeNotApplied); }

juce::String CopilotPanel::refusalText (const AiRefusal refusal)
{
    switch (refusal)
    {
        case AiRefusal::UnknownNid:             return utf8 (kRefUnknownNid);
        case AiRefusal::FrequencyMismatch:      return utf8 (kRefFrequencyMismatch);
        case AiRefusal::NotDetectorOrigin:      return utf8 (kRefNotDetectorOrigin);
        case AiRefusal::NotDeeper:              return utf8 (kRefNotDeeper);
        case AiRefusal::BeyondCeiling:          return utf8 (kRefBeyondCeiling);
        case AiRefusal::MoreThanOneRung:        return utf8 (kRefMoreThanOneRung);
        case AiRefusal::RingRiskNotLow:         return utf8 (kRefRingRiskNotLow);
        case AiRefusal::InvalidField:           return utf8 (kRefInvalidField);
        case AiRefusal::StaleGeneration:        return utf8 (kRefStale);
        case AiRefusal::EngineNotAuto:          return utf8 (kRefEngineNotAuto);
        case AiRefusal::Measuring:              return utf8 (kRefMeasuring);
        case AiRefusal::ModeNotEnabled:         return utf8 (kRefModeNotEnabled);
        case AiRefusal::ModeBelowAct:           return utf8 (kRefModeBelowAct);
        case AiRefusal::NoActionTool:           return utf8 (kRefNoActionTool);
        case AiRefusal::ReleaseRunning:         return utf8 (kRefReleaseRunning);
        case AiRefusal::HoldActive:             return utf8 (kRefHoldActive);
        case AiRefusal::ReleaseTooSoon:         return fmtN (kRefReleaseTooSoon, 0, minutes (kAiMinReleaseGapMs));
        case AiRefusal::TooManyReleasesInTurn:  return fmtN (kRefTooManyReleases, kAiMaxReleasesPerTurn);
        case AiRefusal::NotchReleasing:         return utf8 (kRefNotchReleasing);
        case AiRefusal::HoldAlreadyActive:      return utf8 (kRefHoldAlreadyActive);
        case AiRefusal::TooManyDeepensInTurn:   return fmtN (kRefTooManyDeepens, kAiMaxDeepensPerTurn);
        case AiRefusal::TooManyHoldsInTurn:     return fmtN (kRefTooManyHolds, kAiMaxHoldsPerTurn);
        case AiRefusal::NotchActedThisTurn:     return utf8 (kRefNotchActed);
        case AiRefusal::RollingLimitReached:    return fmtN (kRefRollingLimit, kAiMaxAutonomousPerWindow, minutes (kAiAutonomousWindowMs));
        case AiRefusal::NotchDeepenTooSoon:     return fmtN (kRefDeepenTooSoon, 0, minutes (kAiDeepenGapPerNotchMs));
        case AiRefusal::NotchOffLimits:         return fmtN (kRefOffLimits, 0, minutes (kAiUndoOffLimitsMs));
        case AiRefusal::NotchHoldBudgetSpent:   return fmtN (kRefHoldBudget, kAiMaxHoldsPerNotchPerWindow, minutes (kAiHoldWindowMs));
    }
    return utf8 (kNoticeNotApplied);
}

juce::String CopilotPanel::controllerStatusText (const NotchController::AiApplyStatus status)
{
    using S = NotchController::AiApplyStatus;
    switch (status)
    {
        case S::Ok:                return {};
        case S::NotFound:          return refusalText (AiRefusal::UnknownNid);
        case S::FrequencyMismatch: return refusalText (AiRefusal::FrequencyMismatch);
        case S::NotDetectorOrigin: return refusalText (AiRefusal::NotDetectorOrigin);
        case S::InvalidArgument:   return refusalText (AiRefusal::InvalidField);
        case S::NotDeeper:         return refusalText (AiRefusal::NotDeeper);
        case S::BeyondCeiling:     return refusalText (AiRefusal::BeyondCeiling);
        case S::MoreThanOneRung:   return refusalText (AiRefusal::MoreThanOneRung);
        case S::RingRiskNotLow:    return refusalText (AiRefusal::RingRiskNotLow);
        case S::ReleaseRunning:    return refusalText (AiRefusal::ReleaseRunning);
        case S::HoldActive:        return refusalText (AiRefusal::HoldActive);
        case S::NotReleasing:      return utf8 (kStNotReleasing);
        case S::StateChanged:      return utf8 (kStStateChanged);
        case S::Rejected:          return utf8 (kStRejected);
        case S::NotchReleasing:    return refusalText (AiRefusal::NotchReleasing);
        case S::HoldAlreadyActive: return refusalText (AiRefusal::HoldAlreadyActive);
    }
    return utf8 (kNoticeNotApplied);
}

juce::String CopilotPanel::entryStateText (const AiEntryState state)
{
    switch (state)
    {
        case AiEntryState::Applied:      return utf8 (kStateApplied);
        case AiEntryState::Undone:       return utf8 (kStateUndone);
        case AiEntryState::Superseded:   return utf8 (kStateSuperseded);
        case AiEntryState::NotUndoable:  return utf8 (kStateNotUndoable);
    }
    return {};
}

// What an entry did, from typed fields only (no model text): "Dao sau notch 247 Hz: -6 -> -12 dB",
// "Giu notch 247 Hz them 90 s", "Nha notch 247 Hz".
juce::String CopilotPanel::entrySentence (const AiLedgerEntry& entry)
{
    const auto hz = NotchListPanel::formatFrequency (entry.proposal.expectHz);
    const auto arrow = juce::String::charToString ((juce::juce_wchar) 0x2192);
    switch (entry.proposal.tool)
    {
        case AiProposal::Tool::Deepen:
            return utf8 (kDeepen) + hz + ": " + NotchListPanel::formatDepthDb ((float) entry.fromDb)
                   + " " + arrow + " " + NotchListPanel::formatDepthDb ((float) entry.toDb);
        case AiProposal::Tool::Hold:
            return utf8 (kHold) + hz + utf8 (kHoldMore) + juce::String (entry.proposal.holdSeconds) + " s";
        case AiProposal::Tool::Release:
            return utf8 (kRelease) + hz;
        case AiProposal::Tool::NoAction:
            return {};
    }
    return {};
}

juce::String CopilotPanel::modeLabel (const AiMode mode)
{
    switch (mode)
    {
        case AiMode::Off:     return utf8 (kModeOff);
        case AiMode::Shadow:  return utf8 (kModeShadow);
        case AiMode::Suggest: return utf8 (kModeSuggest);
        case AiMode::Act:     return utf8 (kModeAct);
    }
    return {};
}

juce::String CopilotPanel::explainerFor (const AiMode mode, const bool networkCanAct)
{
    switch (mode)
    {
        case AiMode::Off:     return utf8 (kExplainOff);
        case AiMode::Shadow:  return utf8 (kExplainShadow);
        case AiMode::Suggest: return utf8 (kExplainSuggest);
        case AiMode::Act:     return fmtN (kExplainAct, kAiMaxAutonomousPerWindow, minutes (kAiAutonomousWindowMs))
                                    + (networkCanAct ? " " + actNetworkNoteText() : juce::String());
    }
    return {};
}

juce::String CopilotPanel::reasonText (const AiProposal::Reason reason)
{
    using R = AiProposal::Reason;
    switch (reason)
    {
        case R::RecurringAtFrequency: return utf8 (kReasonRecurring);
        case R::StillRingingAtDepth:  return utf8 (kReasonStill);
        case R::ShowInProgress:       return utf8 (kReasonShow);
        case R::JudgedFalse:          return utf8 (kReasonFalse);
        case R::StaleNoRecurrence:    return utf8 (kReasonStale);
        case R::NothingToDo:
        case R::InsufficientData:
        case R::OutsideScope:         return {};   // no_action reasons: never displayed
    }
    return {};
}

juce::String CopilotPanel::proposalSentence (const ShownProposal& proposal)
{
    juce::String out;
    for (const auto& part : sentenceParts (proposal))
        out += part.first;
    return out;
}

void CopilotPanel::reflectAiMode()
{
    modeSwitch_.setSelectedIndex (segmentOf (aiMode_));
    explainerText_ = confirmPending_ ? actConfirmText (networkCanAct_) : explainerFor (aiMode_, networkCanAct_);
    repaint (explainerBounds_);
}

void CopilotPanel::setAiMode (const AiMode mode)
{
    // The mode comes from MainComponent every 200 ms (and on every supervisor change). A refresh that repeats the
    // mode already shown must NOT withdraw a pending confirmation -- it would live one timer tick (D20 item 1).
    // A real change (the operator picked another segment, a breaker demoted, a mode came from settings) does.
    const bool changed = mode != aiMode_;
    const bool hadConfirm = confirmPending_;
    if (changed)
        confirmPending_ = false;
    aiMode_ = mode;
    reflectAiMode();
    if (hadConfirm && ! confirmPending_)
        refreshAfterConfirmChange();
}

// ---- Lane L3c: TU LAI availability and the inline confirmation --------------------------------------------
bool CopilotPanel::actUsable() const
{
    return actBlock_ == ActBlock::None && ! actLocked_;
}

void CopilotPanel::setActState (const ActBlock block, const std::optional<AiDemotion> notice, const bool locked)
{
    if (block == actBlock_ && notice == actNotice_ && locked == actLocked_)
        return;
    const bool wasPending = confirmPending_;
    actBlock_ = block;
    actNotice_ = notice;
    actLocked_ = locked;
    modeSwitch_.getSegmentForTest (kActSegment).setEnabled (actUsable());
    if (! actUsable())
        confirmPending_ = false;   // the precondition went away under a pending confirmation: it can no longer be answered
    reflectAiMode();
    if (wasPending && ! confirmPending_)
        refreshAfterConfirmChange();
    else
        resized();   // the label beside the switch changes with the reason
}

juce::String CopilotPanel::currentActNote() const
{
    // A session lock says why for good; otherwise what is missing NOW is the actionable reason; once nothing is
    // missing, the last demotion says what ended it and that the operator may switch it back on.
    if (actLocked_ && actNotice_)
        return demotionText (*actNotice_);
    if (actBlock_ != ActBlock::None)
        return actBlockText (actBlock_);
    return actNotice_ ? demotionText (*actNotice_) : juce::String();
}

void CopilotPanel::beginActConfirm()
{
    if (! actUsable() || aiMode_ == AiMode::Act)
        return;
    confirmPending_ = true;
    reflectAiMode();
    refreshAfterConfirmChange();
}

void CopilotPanel::setNetworkCanAct (const bool canAct)
{
    if (canAct == networkCanAct_)
        return;
    networkCanAct_ = canAct;
    reflectAiMode();
    resized();   // the explainer is one or two lines taller
}

void CopilotPanel::cancelActConfirm()
{
    endActConfirm();
}

void CopilotPanel::endActConfirm()
{
    if (! confirmPending_)
        return;
    confirmPending_ = false;
    reflectAiMode();
    refreshAfterConfirmChange();
}

void CopilotPanel::confirmAct()
{
    if (! confirmPending_ || ! actUsable())
    {
        endActConfirm();
        return;
    }
    confirmPending_ = false;
    aiMode_ = AiMode::Act;
    reflectAiMode();
    refreshAfterConfirmChange();
    if (onAiModeSelected != nullptr)
        onAiModeSelected (AiMode::Act);
}

void CopilotPanel::refreshAfterConfirmChange()
{
    actConfirmButton_.setVisible (confirmPending_);
    actCancelButton_.setVisible (confirmPending_);
    resized();
    repaint();
}

void CopilotPanel::setSupervisorStatus (const juce::String& text)
{
    if (text == chipText_)
        return;
    chipText_ = text;
    layoutChip();
}

void CopilotPanel::setProposals (const std::vector<ShownProposal>& proposals,
                                 const std::vector<AiSupervisor::ApplyVerdict>& verdicts)
{
    if (proposalsContent_->sameAs (proposals))
    {
        // Same rows: only the buttons' enabled state and the reason lines may differ (in place).
        if (proposalsContent_->updateVerdicts (verdicts))
            layoutList();
        return;
    }
    proposalsContent_->setProposals (proposals, verdicts);
    refreshLayoutAfterListChange();
}

void CopilotPanel::setLedger (const std::vector<AiLedgerEntry>& entries)
{
    bool anyApplied = false;
    for (const auto& e : entries)
        anyApplied = anyApplied || e.state == AiEntryState::Applied;
    undoAllButton_.setEnabled (anyApplied);

    if (ledgerContent_->sameAs (entries))
        return;
    ledgerContent_->setEntries (entries);
    refreshLayoutAfterListChange();
}

// A list gained its first row or lost its last: the explainer line comes or goes, which moves
// every row below it, so the whole panel is laid out again (cheap). Otherwise only the list.
void CopilotPanel::refreshLayoutAfterListChange()
{
    const bool now = proposalsContent_->rowCount() > 0 || ledgerContent_->rowCount() > 0;
    if (now != actionable_)
    {
        actionable_ = now;
        resized();
    }
    else
    {
        layoutList();
    }
}

void CopilotPanel::setNotice (const juce::String& text, const bool warning)
{
    noticeText_ = text;
    noticeWarning_ = warning;
    if (text.isNotEmpty())
        noticeTimer_->startTimer (8000);
    else
        noticeTimer_->stopTimer();
    repaint (statusBounds_);
}

int CopilotPanel::getProposalRowCountForTest() const { return proposalsContent_->rowCount(); }
juce::String CopilotPanel::getProposalSentenceForTest (const int row) const { return proposalsContent_->sentence (row); }
juce::TextButton* CopilotPanel::getApplyButtonForTest (const int row) { return proposalsContent_->applyButton (row); }
juce::TextButton* CopilotPanel::getDismissButtonForTest (const int row) { return proposalsContent_->dismissButton (row); }
juce::String CopilotPanel::getProposalRefusalSentenceForTest (const int row) const { return proposalsContent_->reason (row); }
int CopilotPanel::getLedgerRowCountForTest() const { return ledgerContent_->rowCount(); }
juce::String CopilotPanel::getLedgerSentenceForTest (const int row) const { return ledgerContent_->sentence (row); }
std::uint32_t CopilotPanel::getLedgerRowIdForTest (const int row) const { return ledgerContent_->idAt (row); }
juce::TextButton* CopilotPanel::getUndoButtonForTest (const int row) { return ledgerContent_->undoButton (row); }

juce::String CopilotPanel::statusTextFor (const State s, const int count)
{
    switch (s)
    {
        case State::idle:           return utf8 (kIdle);
        case State::running:        return utf8 (kRunning);
        case State::findings:       return juce::String (count) + utf8 (kFindingsSuffix);
        case State::clean:          return utf8 (kClean);
        case State::noLog:          return utf8 (kNoLog);
        case State::sidecarMissing: return utf8 (kMissing);
        case State::timedOut:       return utf8 (kTimedOut);
        case State::failed:         return utf8 (kFailed);
        case State::asking:         return utf8 (kAsking);
        case State::answer:         return utf8 (kAnswered);
        case State::blocked:        return utf8 (kBlockedStatus);
        case State::askFailed:      return utf8 (kAskFailed);
        case State::needsSetup:     return utf8 (kNeedsSetup);
        case State::cancelled:      return utf8 (kCancelled);
        case State::busy:           return utf8 (kBusy);
    }
    return {};
}

void CopilotPanel::refreshStatus()
{
    statusText_ = statusTextFor (state_, findingCount_);
    const bool busy = state_ == State::running || state_ == State::asking;
    analyseButton_.setEnabled (! busy);

    // While a question is in flight the one button cancels it; while the
    // findings run, asking is off (MainComponent runs one process at a time).
    askButton_.setButtonText (utf8 (state_ == State::asking ? kCancelButton : kAskButton));
    askButton_.setEnabled (state_ != State::running);
    askEditor_.setEnabled (! busy);
    layoutList();
}

void CopilotPanel::submitQuestion()
{
    const auto question = askEditor_.getText().trim();
    if (question.isEmpty() || onAsk == nullptr)
        return;
    onAsk (question);
}

void CopilotPanel::setBlock (const juce::String& text, const juce::String& footer, const juce::Colour colour)
{
    content_->setBlock (text, footer, colour);
    content_->layoutForWidth (viewport_.getWidth() - viewport_.getScrollBarThickness());
    viewport_.setViewPosition (0, 0);
}

void CopilotPanel::setState (const State newState)
{
    state_ = newState;
    if (newState != State::findings)
    {
        findingCount_ = 0;
        content_->setFindings ({});
        content_->layoutForWidth (viewport_.getWidth() - viewport_.getScrollBarThickness());
    }
    if (newState == State::blocked)
        setBlock (utf8 (kBlockedBody), {}, az::theme::warn);
    refreshStatus();
}

void CopilotPanel::setAskFailed (const juce::String& reason)
{
    findingCount_ = 0;
    state_ = State::askFailed;
    setBlock (reason, {}, az::theme::warn);
    refreshStatus();
}

void CopilotPanel::setAnswer (const CopilotAnswer& a)
{
    findingCount_ = 0;
    switch (a.kind)
    {
        case CopilotAnswer::Kind::answer:
        {
            state_ = State::answer;
            juce::String tokens;
            if (a.inputTokens >= 0 || a.outputTokens >= 0)
                tokens = (a.inputTokens >= 0 ? juce::String (a.inputTokens) : juce::String ("?")) + " in / "
                         + (a.outputTokens >= 0 ? juce::String (a.outputTokens) : juce::String ("?")) + " out";

            juce::String footer = a.model;
            if (tokens.isNotEmpty())
                footer = footer.isEmpty() ? tokens : footer + " " + utf8 (kDot) + " " + tokens;

            setBlock (a.text, footer, az::theme::text);
            break;
        }
        case CopilotAnswer::Kind::blocked:
            state_ = State::blocked;
            setBlock (utf8 (kBlockedBody), {}, az::theme::warn);
            break;
        case CopilotAnswer::Kind::error:
            state_ = State::askFailed;
            setBlock (a.text, {}, az::theme::warn);
            break;
        case CopilotAnswer::Kind::invalid:
            state_ = State::askFailed;
            setBlock (utf8 (kInvalidReply), {}, az::theme::warn);
            break;
    }
    refreshStatus();
}

juce::String CopilotPanel::getBlockTextForTest() const { return content_->blockText(); }
juce::String CopilotPanel::getFooterTextForTest() const { return content_->blockFooter(); }
juce::String CopilotPanel::cautionTextForTest() { return utf8 (kCaution); }

void CopilotPanel::setFindings (std::vector<CopilotFinding> findings)
{
    findingCount_ = (int) findings.size();
    state_ = findings.empty() ? State::clean : State::findings;
    content_->setFindings (findings);
    content_->layoutForWidth (viewport_.getWidth() - viewport_.getScrollBarThickness());
    viewport_.setViewPosition (0, 0);
    refreshStatus();
}

int CopilotPanel::getRowCountForTest() const { return content_->rowCount(); }
int CopilotPanel::getRowHeightForTest (const int row) const { return content_->rowHeight (row); }
int CopilotPanel::getContentHeightForTest() const { return content_->getHeight(); }

// The explainer is measured with the real font at the panel's width, over ALL
// the texts it can show, so switching mode never makes the layout jump.
static int explainerHeightFor (const int width, const bool includeConfirm, const bool networkCanAct)
{
    int h = 0;
    juce::StringArray texts;
    for (const auto mode : { AiMode::Off, AiMode::Shadow, AiMode::Suggest, AiMode::Act })
        texts.add (CopilotPanel::explainerFor (mode, networkCanAct));
    if (includeConfirm)
        texts.add (CopilotPanel::actConfirmText (networkCanAct));
    for (const auto& t : texts)
    {
        juce::AttributedString as;
        as.setWordWrap (juce::AttributedString::byWord);
        as.append (t, az::theme::baseFont (kExplainerSize), az::theme::dim);
        juce::TextLayout layout;
        layout.createLayout (as, (float) juce::jmax (1, width - (int) (kLeftPad + kRightPad)));
        h = juce::jmax (h, (int) std::ceil (layout.getHeight()));
    }
    return juce::jmax (CopilotPanel::kExplainerMinHeight, h + 2 * kExplainerPad);
}

void CopilotPanel::resized()
{
    auto area = getLocalBounds();
    captionBounds_ = area.removeFromTop (kCaptionHeight);
    auto caption = captionBounds_;

    const auto font = az::theme::legendFont (az::theme::columnFontSize, true, az::theme::trackingColumn);
    const auto buttonWidth = [&font] (const juce::String& t)
    {
        return juce::roundToInt (az::theme::stringWidth (font, t)) + 28;
    };

    caption.removeFromRight (juce::roundToInt (kRightPad));
    const int analyseW = buttonWidth (analyseButton_.getButtonText());
    analyseButton_.setBounds (caption.removeFromRight (analyseW)
                                     .withSizeKeepingCentre (analyseW, kButtonHeight));
    caption.removeFromRight (kButtonGap);
    const int setupW = buttonWidth (setupButton_.getButtonText());
    setupButton_.setBounds (caption.removeFromRight (setupW)
                                   .withSizeKeepingCentre (setupW, kButtonHeight));

    // The mode switch sits in the caption row, between the title and the two
    // buttons, when all four fit. At a width where they do not it gets its own
    // row under the title, so the title and its buttons never lose room to it.
    const int titleW = juce::roundToInt (az::theme::stringWidth (
                           az::theme::legendFont (az::theme::captionFontSize, true, az::theme::trackingCaption),
                           "COPILOT")) + 1;
    const int switchW = modeSwitch_.getPreferredWidth();
    const int roomForSwitch = caption.getWidth() - (int) kLeftPad - titleW - 2 * kChipGap;

    // Why TU LAI is disabled, always visible: a dim label right after the switch
    // on the same row; when that row is too narrow it drops to the explainer band.
    const auto actNote = currentActNote();
    const int noteW = actNote.isNotEmpty()
                          ? juce::roundToInt (az::theme::stringWidth (az::theme::baseFont (kExplainerSize), actNote)) + 4
                          : 0;
    actNoteBounds_ = {};
    bool noteDropped = false;

    if (roomForSwitch >= switchW)
    {
        const int x = caption.getX() + (int) kLeftPad + titleW + kChipGap;
        modeSwitch_.setBounds (juce::Rectangle<int> (x, caption.getY(), switchW, caption.getHeight())
                                   .withSizeKeepingCentre (switchW, kSwitchHeight));
        if (noteW > 0)
        {
            if (roomForSwitch - switchW >= noteW + kChipGap)
                actNoteBounds_ = { x + switchW + kChipGap, caption.getY(), noteW, caption.getHeight() };
            else
                noteDropped = true;
        }
    }
    else
    {
        auto modeRow = area.removeFromTop (kModeRowHeight).withTrimmedLeft ((int) kLeftPad)
                                                          .withTrimmedRight ((int) kRightPad);
        const int w = juce::jmin (switchW, modeRow.getWidth());
        const auto sw = modeRow.removeFromLeft (w).withSizeKeepingCentre (w, kSwitchHeight);
        modeSwitch_.setBounds (sw);
        modeRow.removeFromLeft (kChipGap);
        if (noteW > 0)
        {
            if (modeRow.getWidth() >= noteW)
                actNoteBounds_ = modeRow.withWidth (noteW);
            else
                noteDropped = true;
        }
    }

    // While there is something to act on (a proposal or an undoable entry) the one-line
    // explainer gives its row to the list: the panel is short and the list scrolls.
    // (a pending TU LAI confirmation needs its sentence on screen, whatever the list holds)
    explainerBounds_ = (actionable_ && ! confirmPending_) ? juce::Rectangle<int>()
                                                          : area.removeFromTop (explainerHeightFor (getWidth(), confirmPending_, networkCanAct_));
    if (noteDropped)
    {
        // Too narrow for the label beside the switch: one extra dim line in the explainer band.
        const auto extra = area.removeFromTop (kExplainerMinHeight);
        actNoteBounds_ = extra.withTrimmedLeft ((int) kLeftPad).withWidth (noteW);
    }
    statusBounds_ = area.removeFromTop (kStatusHeight);
    askRowBounds_ = area.removeFromBottom (kAskHeight);

    // The ask button keeps one width for both of its legends so it does not jump.
    auto row = askRowBounds_.withTrimmedLeft ((int) kLeftPad).withTrimmedRight ((int) kRightPad);
    const int askW = juce::jmax (buttonWidth (utf8 (kAskButton)), buttonWidth (utf8 (kCancelButton)));
    askButton_.setBounds (row.removeFromRight (askW).withSizeKeepingCentre (askW, kButtonHeight));
    row.removeFromRight (kButtonGap);
    askEditor_.setBounds (row.withSizeKeepingCentre (row.getWidth(), kButtonHeight));

    layoutChip();
    listArea_ = area;
    layoutList();
}

// The supervisor chip sits at the right end of the status row, in the secondary
// colour; the status sentence keeps the room to its left (it ellipsises first).
void CopilotPanel::layoutChip()
{
    auto row = statusBounds_.withTrimmedLeft ((int) kLeftPad).withTrimmedRight ((int) kRightPad);
    chipBounds_ = {};
    if (confirmPending_)
    {
        // Lane L3c: XAC NHAN / HUY take the right end of the status row; the chip steps aside.
        const auto font = az::theme::legendFont (az::theme::columnFontSize, true, az::theme::trackingColumn);
        const auto w = [&font] (const juce::String& t) { return juce::roundToInt (az::theme::stringWidth (font, t)) + 28; };
        const int cancelW = w (actCancelButton_.getButtonText());
        const int confirmW = w (actConfirmButton_.getButtonText());
        actCancelButton_.setBounds (row.removeFromRight (cancelW).withSizeKeepingCentre (cancelW, kButtonHeight));
        row.removeFromRight (kButtonGap);
        actConfirmButton_.setBounds (row.removeFromRight (confirmW).withSizeKeepingCentre (confirmW, kButtonHeight));
        row.removeFromRight (kChipGap);
    }
    else if (chipText_.isNotEmpty() && ! row.isEmpty())
    {
        const int wanted = juce::roundToInt (az::theme::stringWidth (az::theme::baseFont (kExplainerSize), chipText_)) + 4;
        const int w = juce::jmin (wanted, row.getWidth() / 2);
        chipBounds_ = row.removeFromRight (w);
        row.removeFromRight (kChipGap);
    }
    statusTextBounds_ = row;
    repaint (statusBounds_);
}

// The caution strip is OUTSIDE the scrolled content, so a long answer can
// neither push it out of the panel nor overlap the model/token footer. The
// proposals section (lane L3a) is carved off the TOP of the same area with a
// cap: the answer area keeps its minimum, and the proposals scroll when short.
// Which of the two lists the shared area shows: the only non-empty one; with both, the one the
// operator last picked (proposals until they pick). The switch's segments follow the lists.
void CopilotPanel::chooseTab()
{
    const bool hasProposals = proposalsContent_->rowCount() > 0;
    const bool hasLedger = ledgerContent_->rowCount() > 0;
    if (! (hasProposals && hasLedger))
        userPickedTab_ = false;
    if (hasProposals && hasLedger)
        activeTab_ = userPickedTab_ ? activeTab_ : 0;
    else if (hasLedger)
        activeTab_ = 1;
    else
        activeTab_ = 0;
    listTabs_.setSelectedIndex (activeTab_);
    listTabs_.getSegmentForTest (0).setEnabled (hasProposals);
    listTabs_.getSegmentForTest (1).setEnabled (hasLedger);
}

void CopilotPanel::layoutList()
{
    auto area = listArea_;
    cautionBounds_ = {};
    proposalsArea_ = {};
    proposalsHeadingBounds_ = {};
    ledgerArea_ = {};

    // The proposals and the undo ledger share ONE list area (lane L3b: at 1440x920 the whole list
    // area of the panel is 68 px, so two stacked sections cannot both be usable). A two-segment
    // switch in the heading row picks which one is shown; the answer / findings list keeps
    // kMinListHeight before the section grows past its minimum (heading + one whole row).
    // Nothing here depends on the AI mode: the ledger shows whenever it has an entry.
    const int scrollbar = proposalsViewport_.getScrollBarThickness();
    const int propRows = proposalsContent_->rowCount();
    const int ledgerRows = ledgerContent_->rowCount();
    chooseTab();
    const bool showProposalsList = (propRows > 0 || ledgerRows > 0) && activeTab_ == 0;
    const bool showLedgerList = (propRows > 0 || ledgerRows > 0) && activeTab_ == 1;
    const int avail = area.getHeight();

    int sectionH = 0;
    if ((showProposalsList || showLedgerList) && avail > kProposalHeadingHeight)
    {
        if (showProposalsList)
            proposalsContent_->layoutForWidth (area.getWidth() - scrollbar);
        else
            ledgerContent_->layoutForWidth (area.getWidth() - scrollbar);

        const int firstRow = showProposalsList ? proposalsContent_->firstRowHeight() : ledgerContent_->firstRowHeight();
        const int content = showProposalsList ? proposalsContent_->getHeight()
                                              : juce::jmin (ledgerContent_->getHeight(), kLedgerMaxContentHeight);
        const int minH = kProposalHeadingHeight + firstRow;
        const int wantH = kProposalHeadingHeight + content;
        const int mainNice = content_->hasContent() ? kMinListHeight : 0;
        sectionH = juce::jmin (minH, avail);
        sectionH += juce::jmin (juce::jmax (0, avail - sectionH - mainNice), wantH - sectionH);
    }

    const bool showSection = sectionH > kProposalHeadingHeight;
    if (showSection)
    {
        auto section = area.removeFromTop (sectionH);
        proposalsHeadingBounds_ = section.removeFromTop (kProposalHeadingHeight);
        (showProposalsList ? proposalsArea_ : ledgerArea_) = section;
        if (showProposalsList)
        {
            proposalsViewport_.setBounds (section);
            proposalsContent_->layoutForWidth (proposalsViewport_.getWidth() - scrollbar);
        }
        else
        {
            ledgerViewport_.setBounds (section);
            ledgerContent_->layoutForWidth (ledgerViewport_.getWidth() - scrollbar);
        }
    }
    proposalsViewport_.setVisible (showSection && showProposalsList);
    ledgerViewport_.setVisible (showSection && showLedgerList);
    if (! (showSection && showProposalsList))
        proposalsViewport_.setBounds ({});
    if (! (showSection && showLedgerList))
        ledgerViewport_.setBounds ({});

    // Heading row: the switch at the left, the list's own "all" button at the right.
    listTabs_.setVisible (showSection);
    dismissAllButton_.setVisible (showSection && showProposalsList && propRows >= 2);
    undoAllButton_.setVisible (showSection && showLedgerList);
    if (showSection)
    {
        auto heading = proposalsHeadingBounds_.withTrimmedLeft ((int) kLeftPad).withTrimmedRight ((int) kRightPad);
        const int switchW = juce::jmin (listTabs_.getPreferredWidth(), heading.getWidth());
        listTabs_.setBounds (heading.removeFromLeft (switchW).withSizeKeepingCentre (switchW, kSwitchHeight));

        const auto fitButton = [&] (juce::TextButton& button, const char* text)
        {
            const int w = juce::roundToInt (az::theme::stringWidth (az::theme::monoFont (az::theme::chipFontSize), utf8 (text))) + 18;
            button.setBounds (heading.removeFromRight (w).withSizeKeepingCentre (w, kButtonHeight));
        };
        fitButton (dismissAllButton_, kDismissAll);
        fitButton (undoAllButton_, kUndoAll);   // only one of the two is ever visible
    }

    if (state_ == State::answer && ! area.isEmpty())
    {
        juce::AttributedString as;
        as.setWordWrap (juce::AttributedString::byWord);
        as.append (utf8 (kCaution), az::theme::baseFont (kCautionSize), az::theme::dim);
        juce::TextLayout layout;
        layout.createLayout (as, (float) juce::jmax (1, area.getWidth() - (int) (kLeftPad + kRightPad)));
        const int h = (int) std::ceil (layout.getHeight()) + 2 * kCautionPad;
        cautionBounds_ = area.removeFromBottom (juce::jmin (h, area.getHeight()));
    }
    viewport_.setBounds (area);
    content_->layoutForWidth (viewport_.getWidth() - viewport_.getScrollBarThickness());
    repaint();
}

void CopilotPanel::paint (juce::Graphics& g)
{
    using namespace az::theme;

    g.fillAll (panel);

    drawCaption (g, "COPILOT", captionBounds_.withTrimmedLeft ((int) kLeftPad), dim);
    drawEngravedDivider (g, captionBounds_.withTrimmedBottom (spacing));

    if (! actNoteBounds_.isEmpty())
    {
        g.setColour (dim);
        g.setFont (baseFont (kExplainerSize));
        g.drawText (currentActNote(), actNoteBounds_, juce::Justification::centredLeft, false);
    }

    // Lane L3a: the one-line explainer under the title, in the secondary colour:
    // quiet, not a control. Not drawn while it has no row (lane L3b: it yields to the list).
    if (! explainerBounds_.isEmpty())
    {
        juce::AttributedString as;
        as.setJustification (juce::Justification::topLeft);
        as.setWordWrap (juce::AttributedString::byWord);
        as.append (explainerText_, baseFont (kExplainerSize), dim);
        juce::TextLayout layout;
        const auto r = explainerBounds_.withTrimmedLeft ((int) kLeftPad).withTrimmedRight ((int) kRightPad)
                                       .withTrimmedTop (kExplainerPad);
        layout.createLayout (as, (float) juce::jmax (1, r.getWidth()));
        layout.draw (g, r.toFloat());
    }

    const bool problem = state_ == State::sidecarMissing || state_ == State::timedOut
                         || state_ == State::failed || state_ == State::blocked
                         || state_ == State::askFailed || state_ == State::needsSetup;
    // Lane L3b: the outcome of the last APPLY / UNDO click replaces the status line (and the chip)
    // for a few seconds: one fixed sentence, never model text.
    const bool noticeShown = noticeText_.isNotEmpty();
    g.setColour (confirmPending_ ? text : noticeShown ? (noticeWarning_ ? warn : text) : (problem ? warn : dim));
    g.setFont (baseFont (13.0f));
    g.drawText (confirmPending_ ? actConfirmStatusText() : noticeShown ? noticeText_ : statusText_,
                noticeShown ? statusBounds_.withTrimmedLeft ((int) kLeftPad).withTrimmedRight ((int) kRightPad) : statusTextBounds_,
                juce::Justification::centredLeft, true);

    // The supervisor chip: text straight from AiSupervisor::statusText().
    if (! noticeShown && ! confirmPending_ && chipText_.isNotEmpty() && ! chipBounds_.isEmpty())
    {
        g.setColour (dim);
        g.setFont (baseFont (kExplainerSize));
        g.drawText (chipText_, chipBounds_, juce::Justification::centredRight, true);
    }

    // The heading row's own rule and the list's bottom rule (lane L3b: the switch is a child, so
    // nothing is drawn here but the lines).
    if (! proposalsHeadingBounds_.isEmpty())
    {
        const auto listArea = proposalsArea_.isEmpty() ? ledgerArea_ : proposalsArea_;
        g.setColour (shade);
        g.fillRect (proposalsHeadingBounds_.getX(), (listArea.isEmpty() ? proposalsHeadingBounds_.getBottom() : listArea.getBottom()) - 1,
                    proposalsHeadingBounds_.getWidth(), 1);
    }

    if (! cautionBounds_.isEmpty())
    {
        g.setColour (shade);
        g.fillRect (cautionBounds_.withHeight (1));
        const auto r = cautionBounds_.reduced ((int) kLeftPad, kCautionPad);
        juce::AttributedString as;
        as.setJustification (juce::Justification::topLeft);
        as.setWordWrap (juce::AttributedString::byWord);
        as.append (utf8 (kCaution), baseFont (kCautionSize), dim);
        juce::TextLayout layout;
        layout.createLayout (as, (float) juce::jmax (1, r.getWidth()));
        layout.draw (g, r.toFloat());
    }

    if (! askRowBounds_.isEmpty())
        drawEngravedDivider (g, juce::Rectangle<int> (0, askRowBounds_.getY() - spacing, getWidth(), spacing));
}

void applyCopilotResult (CopilotPanel& panel, const CopilotRunResult& result)
{
    using S = CopilotRunResult::Status;
    using P = CopilotPanel::State;

    switch (result.status)
    {
        case S::sidecarMissing: panel.setState (P::sidecarMissing); return;
        case S::timedOut:       panel.setState (P::timedOut);       return;
        case S::failed:         panel.setState (result.exitCode == 2 ? P::noLog : P::failed); return;
        case S::ok:
            if (auto parsed = parseCopilotFindings (result.stdoutText))
                panel.setFindings (std::move (*parsed));
            else
                panel.setState (P::failed);
            return;
    }
    panel.setState (P::failed);
}

void applyCopilotAskResult (CopilotPanel& panel, const CopilotRunResult& result)
{
    using S = CopilotRunResult::Status;
    using P = CopilotPanel::State;

    if (result.status == S::sidecarMissing) { panel.setState (P::sidecarMissing); return; }
    if (result.status == S::timedOut)       { panel.setState (P::timedOut);       return; }

    if (result.exitCode == 5) { panel.setAskFailed (utf8 (kBadSetup)); return; }
    if (result.exitCode == 2) { panel.setState (P::noLog);             return; }

    // The exit code decides first: a failing run never shows an answer, whatever
    // its stdout says.
    if (result.exitCode == 4) { panel.setState (P::blocked); return; }

    const auto parsed = parseCopilotAnswer (result.stdoutText);
    using K = CopilotAnswer::Kind;
    if (result.exitCode == 0)
    {
        if (parsed.kind == K::answer || parsed.kind == K::blocked)
            panel.setAnswer (parsed);
        else
            panel.setAnswer (CopilotAnswer {}); // kind invalid -> "invalid data"
        return;
    }

    // Exit 3 and any other failure: the reported error text, else a generic sentence.
    if (parsed.kind == K::error && parsed.text.isNotEmpty())
        panel.setAskFailed (parsed.text);
    else
        panel.setAskFailed (utf8 (kAskFailed));
}

} // namespace gui
