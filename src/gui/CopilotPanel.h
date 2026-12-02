// CopilotPanel -- lane L2a (spec 2026-11-09-copilot-panel-design.md section 5).
//
// A PASSIVE view of what the copilot sidecar found in this show's session log:
// a caption with two buttons (PHAN TICH, CAI AI), one status sentence, a
// scrollable area and, lane L2b, an ask row (one-line editor + HOI/HUY).
// The scrollable area shows EITHER the findings rows OR one text block (the AI's
// answer, the fixed "blocked" sentence, or an error reason).
// It owns no thread, no SidecarRunner, no key store -- MainComponent runs the
// sidecar and tells this panel what happened through setState()/setFindings()/
// setAnswer(). It never opens a dialog: every outcome is one sentence on the
// status line.
//
// Row heights are variable. Advice is wrapped Vietnamese prose, so each row is
// measured with the real font through juce::TextLayout at the width it will be
// drawn at; a fixed row height clipped diacritic-heavy lines in earlier panels.

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "app/AiMode.h"
#include "app/AiSupervisor.h"
#include "app/CopilotAnswer.h"
#include "app/CopilotFindings.h"
#include "app/SidecarRunner.h"
#include "gui/SegmentedControl.h"

#include <functional>
#include <optional>
#include <vector>

namespace gui
{

class CopilotPanel : public juce::Component
{
public:
    enum class State
    {
        idle,
        running,
        findings,
        clean,
        noLog,
        sidecarMissing,
        timedOut,
        failed,
        // Lane L2b "ask the AI".
        asking,
        answer,
        blocked,
        askFailed,
        needsSetup,
        cancelled,
        busy            // a click was refused because a run is still unwinding
    };

    CopilotPanel();
    ~CopilotPanel() override;

    /** Any state other than `findings` also clears the list. */
    void setState (State newState);

    /** Sets `findings` (or `clean` when the list is empty) and rebuilds the rows. */
    void setFindings (std::vector<CopilotFinding> findings);

    /** Maps an answer to a state: answer -> answer, blocked -> blocked, error ->
        askFailed (the reason is the text block), invalid -> askFailed with a
        fixed sentence. */
    void setAnswer (const CopilotAnswer& answer);

    /** State askFailed with `reason` as the text block (one sentence). */
    void setAskFailed (const juce::String& reason);

    [[nodiscard]] State state() const noexcept { return state_; }

    /** Called on the message thread when the user presses the button. */
    std::function<void()> onAnalyse;

    // Lane L2b. All are called on the message thread.
    std::function<void()> onOpenSetup;
    std::function<void (juce::String)> onAsk;   // trimmed, non-empty question
    std::function<void()> onCancelAsk;

    // --- Lane L3a: the AI mode switch, the supervisor chip and the proposals ---
    // The panel only DISPLAYS these and reports clicks. MainComponent owns the mode
    // and the supervisor and pushes their state in; nothing here sets, retunes,
    // holds or clears a notch. The TU LAI segment stays disabled until lane L3c.
    // Lane L3b: APPLY / UNDO buttons act on IDS (never on row indices) and call the
    // callbacks below; a row that vanished between paint and click is a no-op.

    /** Which segment is lit (Act included, lane L3c). Whatever it says also ends a pending TU LAI confirmation. */
    void setAiMode (AiMode mode);

    /** Lane L3c. `available` = an API key is stored AND data-sharing consent is on (the supervise call's own
        preconditions); `lockedBy` = a circuit breaker took Act away for the rest of the session (it wins). The TU LAI
        segment is enabled only when available and not locked; otherwise a fixed reason label stays beside the switch. */
    void setActAvailability (bool available, std::optional<AiDemotion> lockedBy)
    {
        setActState (available ? ActBlock::None : ActBlock::NeedsKeyAndConsent, lockedBy, lockedBy.has_value());
    }
    /** D20: why TU LAI cannot be chosen right now (greyed, one fixed reason per case). */
    enum class ActBlock { None, NeedsKeyAndConsent, NeedsServerAndConsent, NeedsHttps, NeedsAuto };
    /** `block`: what is missing; `notice`: the last demotion (its sentence says whether it can be switched back
        on); `locked`: a judgement breaker took it for the session. Selectable only when block is None and not locked. */
    void setActState (ActBlock block, std::optional<AiDemotion> notice, bool locked);
    /** F4: an assist-authority network is loaded, so TU LAI also lets it deepen the start of new notches. Adds ONE fixed
        sentence to the TU LAI explainer and to the confirm step. With the shipped (shadow) model this is never true. */
    void setNetworkCanAct (bool canAct);
    /** F8: the setup the operator was about to confirm changed (provider / model / address / key): withdraw the question. */
    void cancelActConfirm();
    static juce::String actBlockText (ActBlock block);
    [[nodiscard]] bool isActUsable() const { return actUsable(); }
    [[nodiscard]] AiMode aiMode() const noexcept { return aiMode_; }

    /** The chip text under the mode switch; empty hides the chip. */
    void setSupervisorStatus (const juce::String& text);

    /** Rebuilds the proposal rows. An empty list hides the section. `verdicts` says, per
        proposal id, whether APPLY would be refused right now (AiSupervisor::applyVerdicts()):
        a refused row greys its APPLY button and shows the fixed sentence of the refusal;
        a row with no verdict stays disabled (nothing is known about it). */
    void setProposals (const std::vector<ShownProposal>& proposals,
                       const std::vector<AiSupervisor::ApplyVerdict>& verdicts = {});

    /** Lane L3b: the undo ledger (AiSupervisor::aiLedger(), oldest first; shown newest first).
        An empty ledger hides the section. */
    void setLedger (const std::vector<AiLedgerEntry>& entries);

    /** Lane L3b: one fixed sentence that replaces the status line for a few seconds (the
        outcome of the last click). `warning` paints it in the warn colour. Empty clears it. */
    void setNotice (const juce::String& text, bool warning);

    /** User picked a selectable segment (Off / Shadow / Suggest). */
    std::function<void (AiMode)> onAiModeSelected;
    std::function<void (std::uint32_t)> onDismissProposal;   // one row's BO
    std::function<void()> onDismissAllProposals;             // BO HET
    // Lane L3b. Message thread, synchronous; the ids are ShownProposal::id / AiLedgerEntry::id.
    std::function<void (std::uint32_t)> onApplyProposal;     // one row's AP DUNG
    std::function<void (std::uint32_t)> onUndoEntry;         // one ledger row's HOAN TAC
    std::function<void()> onUndoAll;                         // HOAN TAC HET AI

    // Fixed texts and sentences: ONE definition the panel paints and the tests assert.
    static juce::String modeLabel (AiMode mode);
    static juce::String explainerFor (AiMode mode, bool networkCanAct = false);
    static juce::String reasonText (AiProposal::Reason reason);    // empty for the no_action reasons
    static juce::String proposalSentence (const ShownProposal& proposal);
    static juce::String actNoteText();        // why TU LAI is greyed when there is no key / consent
    static juce::String demotionText (AiDemotion cause);   // one sentence per circuit breaker (exhaustive switch)
    static juce::String actConfirmText (bool networkCanAct = false);   // the ONE sentence the inline confirmation shows (+ one when the network may act too)
    static juce::String actNetworkNoteText();   // F4: the neural network may also deepen the start of new notches; not in the ledger
    static juce::String actConfirmStatusText();
    static juce::String actConfirmLabel();
    static juce::String actCancelLabel();
    static juce::String entryActorTag (const AiLedgerEntry& entry);   // "AI" (autonomous) / "BAN" (a click)
    // Lane L3b: ONE definition of every fixed sentence; the tests loop over the enumerators.
    static juce::String refusalText (AiRefusal refusal);                        // why APPLY is refused
    static juce::String controllerStatusText (NotchController::AiApplyStatus status);   // the controller's own "no" (empty for Ok)
    static juce::String entryStateText (AiEntryState state);
    static juce::String entrySentence (const AiLedgerEntry& entry);             // what the entry did, without its state
    static juce::String appliedNoticeText();
    static juce::String undoneNoticeText();
    static juce::String undoneManyNoticeText (int count);
    static juce::String nothingToUndoNoticeText();
    static juce::String ringingNoticeText();                                    // D7: undone while the bin was ringing
    static juce::String undoFailedNoticeText();
    static juce::String undoBlockedNoticeText (AiApplyLedger::Block block);   // why an undo did not even try
    static juce::String notAppliedNoticeText();                                 // neither a refusal nor a status was given
    static juce::String undoLabel();
    static juce::String undoAllLabel();
    static juce::String ledgerCaption();

    // Geometry shared with MainComponent's layout and the tests.
    static constexpr int kCaptionHeight = 26;
    static constexpr int kModeRowHeight = 28;   // the switch's own row, ONLY when the caption row is too narrow for it
    static constexpr int kExplainerMinHeight = 18;   // one line; the real height is measured
    static constexpr int kStatusHeight  = 22;
    static constexpr int kMinListHeight = 78;   // room for about two short rows (it scrolls)
    static constexpr int kAskHeight     = 34;   // ask row: 22 px controls + padding
    static constexpr int kProposalHeadingHeight = 22;
    static constexpr int kLedgerHeadingHeight   = 22;
    static constexpr int kLedgerMaxContentHeight = 104;   // the ledger list scrolls beyond about three rows
    // The WIDE header keeps the switch in the caption row, so the minimum height
    // is the one the panel had before lane L3a plus its one-line explainer, taken
    // out of the list (which scrolls). The panel is not hidden on a window that
    // used to show it.
    static constexpr int kMinHeight     = kCaptionHeight + kExplainerMinHeight + kStatusHeight
                                        + kMinListHeight + kAskHeight;

    /** The one sentence a state shows. `count` is used by `findings` only. */
    static juce::String statusTextFor (State s, int count = 0);

    // TEST ACCESSORS
    [[nodiscard]] juce::String getStatusTextForTest() const { return statusText_; }
    [[nodiscard]] int getRowCountForTest() const;
    [[nodiscard]] int getRowHeightForTest (int row) const;
    [[nodiscard]] int getContentHeightForTest() const;
    [[nodiscard]] juce::TextButton& getAnalyseButtonForTest() { return analyseButton_; }
    [[nodiscard]] juce::Rectangle<int> getListBoundsForTest() const { return viewport_.getBounds(); }
    [[nodiscard]] juce::TextButton& getSetupButtonForTest() { return setupButton_; }
    [[nodiscard]] juce::TextButton& getAskButtonForTest() { return askButton_; }
    [[nodiscard]] juce::TextEditor& getAskEditorForTest() { return askEditor_; }
    [[nodiscard]] juce::String getBlockTextForTest() const;
    [[nodiscard]] juce::String getFooterTextForTest() const;
    [[nodiscard]] juce::Rectangle<int> getAskRowBoundsForTest() const { return askRowBounds_; }
    [[nodiscard]] bool isCautionVisibleForTest() const { return ! cautionBounds_.isEmpty(); }
    [[nodiscard]] juce::Rectangle<int> getCautionBoundsForTest() const { return cautionBounds_; }
    [[nodiscard]] static juce::String cautionTextForTest();

    // Lane L3a test accessors.
    [[nodiscard]] SegmentedControl& getModeSwitchForTest() { return modeSwitch_; }
    [[nodiscard]] juce::String getExplainerTextForTest() const { return explainerText_; }
    [[nodiscard]] juce::String getChipTextForTest() const { return chipText_; }
    [[nodiscard]] bool isChipVisibleForTest() const { return chipText_.isNotEmpty(); }
    [[nodiscard]] int getProposalRowCountForTest() const;
    [[nodiscard]] juce::String getProposalSentenceForTest (int row) const;
    [[nodiscard]] juce::TextButton* getApplyButtonForTest (int row);
    [[nodiscard]] juce::TextButton* getDismissButtonForTest (int row);
    [[nodiscard]] juce::TextButton& getDismissAllButtonForTest() { return dismissAllButton_; }
    [[nodiscard]] juce::Rectangle<int> getProposalsBoundsForTest() const { return proposalsArea_; }
    [[nodiscard]] juce::Rectangle<int> getListAreaBoundsForTest() const { return listArea_; }
    [[nodiscard]] juce::Rectangle<int> getExplainerBoundsForTest() const { return explainerBounds_; }
    [[nodiscard]] juce::Rectangle<int> getChipBoundsForTest() const { return chipBounds_; }
    [[nodiscard]] juce::Rectangle<int> getActNoteBoundsForTest() const { return actNoteBounds_; }
    // Lane L3c.
    [[nodiscard]] juce::String getActNoteTextForTest() const { return currentActNote(); }
    [[nodiscard]] bool isActConfirmPendingForTest() const noexcept { return confirmPending_; }
    [[nodiscard]] juce::TextButton& getActConfirmButtonForTest() { return actConfirmButton_; }
    [[nodiscard]] juce::TextButton& getActCancelButtonForTest() { return actCancelButton_; }

    // Lane L3b test accessors.
    [[nodiscard]] juce::String getProposalRefusalSentenceForTest (int row) const;   // empty when APPLY is enabled
    [[nodiscard]] int getLedgerRowCountForTest() const;
    [[nodiscard]] juce::String getLedgerSentenceForTest (int row) const;            // the sentence AND the state label
    [[nodiscard]] std::uint32_t getLedgerRowIdForTest (int row) const;
    [[nodiscard]] juce::TextButton* getUndoButtonForTest (int row);                 // null when the row has none (not Applied)
    [[nodiscard]] juce::TextButton& getUndoAllButtonForTest() { return undoAllButton_; }
    [[nodiscard]] juce::Rectangle<int> getLedgerBoundsForTest() const { return ledgerArea_; }
    [[nodiscard]] juce::Rectangle<int> getLedgerListBoundsForTest() const { return ledgerViewport_.getBounds(); }
    [[nodiscard]] SegmentedControl& getListTabsForTest() { return listTabs_; }
    [[nodiscard]] int getActiveTabForTest() const noexcept { return activeTab_; }
    [[nodiscard]] juce::Rectangle<int> getHeadingBoundsForTest() const { return proposalsHeadingBounds_; }
    [[nodiscard]] juce::Rectangle<int> getProposalsListBoundsForTest() const { return proposalsViewport_.getBounds(); }
    [[nodiscard]] juce::String getNoticeTextForTest() const { return noticeText_; }
    [[nodiscard]] bool isNoticeWarningForTest() const noexcept { return noticeWarning_; }
    [[nodiscard]] juce::Rectangle<int> getStatusTextBoundsForTest() const { return statusTextBounds_; }

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    class ListContent;
    class ProposalsContent;
    class LedgerContent;
    class NoticeTimer;

    void refreshStatus();
    void layoutList();
    void reflectAiMode();
    void layoutChip();
    void chooseTab();
    // Lane L3c.
    [[nodiscard]] bool actUsable() const;
    [[nodiscard]] juce::String currentActNote() const;
    void beginActConfirm();
    void endActConfirm();
    void confirmAct();
    void refreshAfterConfirmChange();
    void refreshLayoutAfterListChange();
    void submitQuestion();
    void setBlock (const juce::String& text, const juce::String& footer, juce::Colour colour);

    State state_ = State::idle;
    int findingCount_ = 0;
    juce::String statusText_;

    juce::TextButton analyseButton_;
    juce::TextButton setupButton_;
    juce::TextEditor askEditor_;
    juce::TextButton askButton_;
    juce::Rectangle<int> askRowBounds_;
    juce::Rectangle<int> captionBounds_, statusBounds_, statusTextBounds_;
    juce::Rectangle<int> listArea_;        // list + caution strip, set by resized()
    juce::Rectangle<int> cautionBounds_;   // fixed strip under an AI answer; empty otherwise
    juce::Viewport   viewport_;
    std::unique_ptr<ListContent> content_;

    // Lane L3a.
    SegmentedControl modeSwitch_;   // built in the constructor with the four Vietnamese legends
    AiMode aiMode_ = AiMode::Shadow;
    juce::String explainerText_, chipText_;
    // Lane L3c.
    ActBlock actBlock_ = ActBlock::NeedsKeyAndConsent;
    std::optional<AiDemotion> actNotice_;
    bool actLocked_ = false;
    bool confirmPending_ = false;
    bool networkCanAct_ = false;   // F4
    juce::TextButton actConfirmButton_, actCancelButton_;
    juce::Rectangle<int> explainerBounds_, chipBounds_, actNoteBounds_;
    juce::Rectangle<int> proposalsArea_;   // heading + list; empty when there are no proposals
    juce::Rectangle<int> proposalsHeadingBounds_;
    juce::TextButton dismissAllButton_;
    juce::Viewport proposalsViewport_;
    std::unique_ptr<ProposalsContent> proposalsContent_;

    // Lane L3b.
    // The proposals and the ledger SHARE one list area (the panel is short: 68 px of list at 1440x920),
    // chosen by a two-segment switch in the heading row. `activeTab_`: 0 = proposals, 1 = ledger.
    juce::Rectangle<int> ledgerArea_;
    juce::TextButton undoAllButton_;
    juce::Viewport ledgerViewport_;
    std::unique_ptr<LedgerContent> ledgerContent_;
    SegmentedControl listTabs_;
    int activeTab_ = 0;
    bool userPickedTab_ = false;
    bool actionable_ = false;   // proposals or ledger entries exist: the explainer line gives its row up
    juce::String noticeText_;
    bool noticeWarning_ = false;
    std::unique_ptr<NoticeTimer> noticeTimer_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CopilotPanel)
};

/** The one mapping from a sidecar run to the panel's state: sidecarMissing and
    timedOut map to themselves; exit code 2 (log unreadable) -> noLog; any other
    failure, or output that is not a findings array -> failed; ok -> the parsed
    findings. */
void applyCopilotResult (CopilotPanel&, const CopilotRunResult&);

/** Same idea for an "ask the AI" run (lane L2b): sidecarMissing / timedOut map to
    themselves; exit code 5 (the sidecar refused the arguments) -> askFailed with
    "setup not valid, press CAI AI"; exit code 2 -> noLog; anything else parses
    stdout with parseCopilotAnswer and goes through setAnswer(). */
void applyCopilotAskResult (CopilotPanel&, const CopilotRunResult&);

} // namespace gui
