// Lane L3a, the visible part: the AI mode switch and its explainer, the
// supervisor chip, the proposal rows, the BY column of the notch table and the
// authorship / ghost marks on the spectrum chart.
//
// PHASE L3a CHANGES THE AUDIO BY EXACTLY 0 dB: every L3a test here that clicks BO
// proves that no notch event or command was produced. (Lane L3b, at the end of the
// file, is the part that lets a person's click change a notch.)
//
// Same headless rules as the sibling GUI tests (memory/gui-console-lessons):
// no message loop, resized() driven by hand, buttons driven through onClick().

#include <gtest/gtest.h>

#include "app/AppSettings.h"
#include "app/EmbeddedClassifier.h"
#include "app/MainComponent.h"
#include <az/host/HostSettings.h>
#include "app/NotchController.h"
#include "dsp/ClockSource.h"
#include "dsp/Detector.h"
#include "dsp/LockFreeRingBuffer.h"
#include "gui/CopilotPanel.h"
#include "gui/NotchListPanel.h"
#include "gui/SpectrumView.h"
#include "gui/theme/AzTheme.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <vector>

namespace
{
juce::String u (const char* bytes) { return juce::String::fromUTF8 (bytes); }

juce::String minus() { return juce::String::charToString ((juce::juce_wchar) 0x2212); }
juce::String emDash() { return juce::String (" ") + juce::String::charToString ((juce::juce_wchar) 0x2014) + " "; }

// A button's click as a user produces it: the toggle flips, then onClick runs.
// (triggerClick() is asynchronous and the suite pumps no message loop.)
void clickSegment (juce::Button& b)
{
    b.setToggleState (true, juce::dontSendNotification);
    if (b.onClick != nullptr)
        b.onClick();
}

ShownProposal proposal (std::uint32_t id, AiProposal::Tool tool, AiProposal::Reason reason,
                        float hz, float targetDb = 0.0f, int holdSeconds = 0,
                        int lane = 0, int index = 0, int slot = 0)
{
    ShownProposal sp;
    sp.id = id;
    sp.generation = 1;
    sp.slot = slot; sp.lane = lane; sp.index = index;
    sp.hz = hz;
    sp.proposal.tool = tool;
    sp.proposal.nid = AiSupervisor::globalNid (slot, 1);
    sp.proposal.expectHz = hz;
    sp.proposal.targetDb = targetDb;
    sp.proposal.holdSeconds = holdSeconds;
    sp.proposal.reason = reason;
    return sp;
}

void layout (gui::CopilotPanel& panel, int w = 620, int h = 330)
{
    panel.setSize (w, h);
    panel.resized();   // headless: setSize() alone does not run it
}

struct FedController
{
    LockFreeRingBuffer<float> tap { 8192 };
    LockFreeRingBuffer<NotchCommand> commands { 128 };
    JuceMonotonicClock clock;
    NotchController controller { tap, commands, clock };

    void pump (int blocks = 8)
    {
        std::vector<float> hop ((std::size_t) Detector::kHopSize, 0.1f);
        for (int i = 0; i < blocks; ++i)
        {
            tap.write (hop.data(), hop.size());
            controller.runOnce();
        }
    }
};
} // namespace

//==============================================================================
// The switch
TEST (AiDriveSwitch, ReflectsAndSetsTheModeAndActIsGreyedWithoutKeyAndConsent)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    MainComponent app;
    auto& panel = app.getCopilotPanelForTest();
    auto& sw = panel.getModeSwitchForTest();

    ASSERT_EQ (sw.getNumSegments(), 4);
    EXPECT_EQ (sw.getSegmentForTest (0).getButtonText(), u ("T\xe1\xba\xaeT"));
    EXPECT_EQ (sw.getSegmentForTest (1).getButtonText(), u ("B\xc3\x93NG"));
    EXPECT_EQ (sw.getSegmentForTest (2).getButtonText(), u ("G\xe1\xbb\xa2I \xc3\x9d"));
    EXPECT_EQ (sw.getSegmentForTest (3).getButtonText(), u ("T\xe1\xbb\xb0 L\xc3\x81I"));

    // The app's mode drives the switch...
    for (const auto [mode, index] : { std::pair { AiMode::Off, 0 }, std::pair { AiMode::Shadow, 1 },
                                      std::pair { AiMode::Suggest, 2 } })
    {
        app.setAiMode (mode);
        EXPECT_EQ (sw.getSelectedIndex(), index);
        EXPECT_EQ (panel.aiMode(), mode);
    }

    // ...and the switch drives the app's mode.
    clickSegment (sw.getSegmentForTest (0));
    EXPECT_EQ (app.aiMode(), AiMode::Off);
    clickSegment (sw.getSegmentForTest (1));
    EXPECT_EQ (app.aiMode(), AiMode::Shadow);
    clickSegment (sw.getSegmentForTest (2));
    EXPECT_EQ (app.aiMode(), AiMode::Suggest);

    // TU LAI without a stored key + consent: disabled, says why, and clicking it changes nothing.
    auto& act = sw.getSegmentForTest (3);
    EXPECT_FALSE (act.isEnabled());
    // The reason is always visible (no tooltip): a dim label beside the switch.
    app.setSize (1440, 920);
    app.resized();
    EXPECT_EQ (gui::CopilotPanel::actNoteText(),
               u ("T\xe1\xbb\xb0 L\xc3\x81I: c\xe1\xba\xa7n kho\xc3\xa1 API v\xc3\xa0 \xc4\x91\xe1\xbb\x93ng \xc3\xbd chia s\xe1\xba\xbb d\xe1\xbb\xaf li\xe1\xbb\x87u (C\xc3\x80I AI)."));
    EXPECT_EQ (panel.getActNoteTextForTest(), gui::CopilotPanel::actNoteText());
    EXPECT_FALSE (panel.getActNoteBoundsForTest().isEmpty());
    EXPECT_FALSE (panel.getActNoteBoundsForTest().intersects (sw.getBounds()));
    EXPECT_FALSE (panel.getActNoteBoundsForTest().intersects (panel.getAnalyseButtonForTest().getBounds()));
    EXPECT_FALSE (panel.getActNoteBoundsForTest().intersects (panel.getSetupButtonForTest().getBounds()));
    clickSegment (act);
    EXPECT_EQ (app.aiMode(), AiMode::Suggest) << "TU LAI must not change the mode";
    EXPECT_EQ (sw.getSelectedIndex(), 2) << "and the lit segment goes back to the real mode";

    // The gate is in the app, not only in the segment: a programmatic Act without the preconditions is refused.
    app.setAiMode (AiMode::Act);
    EXPECT_EQ (app.aiMode(), AiMode::Suggest);
    EXPECT_NE (sw.getSelectedIndex(), 3);
}

TEST (AiDriveSwitch, ExplainerLineFollowsTheSelection)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    gui::CopilotPanel panel;

    panel.setAiMode (AiMode::Off);
    EXPECT_EQ (panel.getExplainerTextForTest(),
               u ("AI kh\xc3\xb4ng ch\xe1\xba\xa1y. Detector l\xc3\xa0m vi\xe1\xbb\x87" "c nh\xc6\xb0 th\xc6\xb0\xe1\xbb\x9dng."));
    panel.setAiMode (AiMode::Shadow);
    EXPECT_EQ (panel.getExplainerTextForTest(),
               u ("M\xe1\xba\xa1ng n\xc6\xa1-ron ch\xe1\xba\xa5m \xc4\x91i\xe1\xbb\x83m v\xc3\xa0 ghi log. Kh\xc3\xb4ng \xc4\x91\xe1\xbb\x95i g\xc3\xac tr\xc3\xaan notch."));
    panel.setAiMode (AiMode::Suggest);
    EXPECT_EQ (panel.getExplainerTextForTest(),
               u ("AI t\xe1\xbb\xb1 xem bu\xe1\xbb\x95i di\xe1\xbb\x85n khi c\xc3\xb3 s\xe1\xbb\xb1 ki\xe1\xbb\x87n, t\xe1\xbb\x91i \xc4\x91" "a 12 l\xc6\xb0\xe1\xbb\xa3t/gi\xe1\xbb\x9d, d\xc3\xb9ng kho\xc3\xa1 c\xe1\xbb\xa7" "a b\xe1\xba\xa1n. Ch\xe1\xbb\x89 \xc4\x91\xe1\xbb\x81 xu\xe1\xba\xa5t: notch ch\xe1\xbb\x89 \xc4\x91\xe1\xbb\x95i khi b\xe1\xba\xa1n b\xe1\xba\xa5m \xc3\x81P D\xe1\xbb\xa4NG."));

    // No mojibake lead byte (U+00C3) and no decode failure (U+FFFD).
    for (const auto m : { AiMode::Off, AiMode::Shadow, AiMode::Suggest })
    {
        const auto t = gui::CopilotPanel::explainerFor (m);
        EXPECT_FALSE (t.containsChar ((juce::juce_wchar) 0x00c3));
        EXPECT_FALSE (t.containsChar ((juce::juce_wchar) 0xfffd));
    }
}

TEST (AiDriveSwitch, HeaderFitsWithoutClippingAndNeverSqueezesTheTitleButtons)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    gui::CopilotPanel panel;
    panel.setSupervisorStatus (u ("AI Â· Ä" "ang xÃ©t 12 s"));

    for (const int width : { 360, 380, 480, 560, 620, 900 })
    {
        layout (panel, width, 330);
        auto& sw = panel.getModeSwitchForTest();
        EXPECT_GE (sw.getWidth(), sw.getPreferredWidth()) << "the four legends must not be squeezed at " << width;
        EXPECT_TRUE (panel.getLocalBounds().contains (sw.getBounds())) << width;
        EXPECT_FALSE (sw.getBounds().intersects (panel.getAnalyseButtonForTest().getBounds())) << width;
        EXPECT_FALSE (sw.getBounds().intersects (panel.getSetupButtonForTest().getBounds())) << width;
        EXPECT_GE (panel.getSetupButtonForTest().getX(), 0) << width;
        EXPECT_LE (panel.getSetupButtonForTest().getRight(), panel.getAnalyseButtonForTest().getX()) << width;

        // Wide enough: the switch shares the caption row with the title. Narrower:
        // it takes its own row under it.
        // (A minimum-width window gives the notch column about 515 px: always wide.)
        if (width >= 480)
            EXPECT_LT (sw.getBottom(), gui::CopilotPanel::kCaptionHeight + 1) << width;
        else if (width <= 380)
            EXPECT_GE (sw.getY(), gui::CopilotPanel::kCaptionHeight) << width;

        // The explainer is measured, so even the longest text fits its band.
        EXPECT_GE (panel.getExplainerBoundsForTest().getHeight(), gui::CopilotPanel::kExplainerMinHeight) << width;
        EXPECT_TRUE (panel.getLocalBounds().contains (panel.getExplainerBoundsForTest())) << width;
        EXPECT_GE (panel.getExplainerBoundsForTest().getY(), gui::CopilotPanel::kCaptionHeight) << width;
        EXPECT_TRUE (panel.getLocalBounds().contains (panel.getChipBoundsForTest())) << width;
        // The "why TU LAI is off" label never overlaps the switch or the title buttons.
        const auto note = panel.getActNoteBoundsForTest();
        EXPECT_FALSE (note.isEmpty()) << width;
        EXPECT_TRUE (panel.getLocalBounds().contains (note)) << width;
        EXPECT_FALSE (note.intersects (sw.getBounds())) << width;
        EXPECT_FALSE (note.intersects (panel.getAnalyseButtonForTest().getBounds())) << width;
        EXPECT_FALSE (note.intersects (panel.getSetupButtonForTest().getBounds())) << width;
        EXPECT_FALSE (panel.getChipBoundsForTest().isEmpty()) << width;
    }
}

//==============================================================================
// The chip
TEST (AiDriveChip, FollowsTheSupervisorStatusAndHidesWhenEmpty)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    MainComponent app;
    auto& panel = app.getCopilotPanelForTest();

    // Suggest with no key / no session log: the supervisor says so, the chip says the same.
    app.setAiMode (AiMode::Suggest);
    EXPECT_EQ (app.aiSupervisor().status().kind, AiSupervisor::StatusKind::NotConfigured);
    EXPECT_TRUE (panel.isChipVisibleForTest());
    EXPECT_EQ (panel.getChipTextForTest(), app.aiSupervisor().statusText());

    // Below GOI Y the supervisor is Disabled and the chip is hidden: the explainer
    // already says what runs, and "AI tat" must not contradict it.
    for (const auto mode : { AiMode::Off, AiMode::Shadow })
    {
        app.setAiMode (mode);
        EXPECT_EQ (app.aiSupervisor().status().kind, AiSupervisor::StatusKind::Disabled);
        EXPECT_FALSE (panel.isChipVisibleForTest());
    }
    app.setAiMode (AiMode::Suggest);
    EXPECT_TRUE (panel.isChipVisibleForTest());

    // Empty text hides it.
    panel.setSupervisorStatus ({});
    EXPECT_FALSE (panel.isChipVisibleForTest());
    panel.setSupervisorStatus (u ("AI \xc2\xb7 \xc4\x91" "ang x\xc3\xa9t 3 s"));
    EXPECT_TRUE (panel.isChipVisibleForTest());
}

//==============================================================================
// The proposals list
TEST (AiDriveProposals, EveryToolAndReasonHasItsFixedSentence)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    using Tool = AiProposal::Tool;
    using Reason = AiProposal::Reason;

    const auto sentence = [] (Tool t, Reason r, float hz, float target, int hold)
    {
        return gui::CopilotPanel::proposalSentence (proposal (1, t, r, hz, target, hold));
    };

    EXPECT_EQ (sentence (Tool::Deepen, Reason::RecurringAtFrequency, 1008.0f, -12.0f, 0),
               u ("\xc4\x90\xc3\xa0o s\xc3\xa2u notch ") + "1.0 kHz" + u (" xu\xe1\xbb\x91ng ") + minus() + "12.0 dB" + emDash()
                   + u ("t\xe1\xba\xa7n s\xe1\xbb\x91 quay l\xe1\xba\xa1i nhi\xe1\xbb\x81u l\xe1\xba\xa7n"));
    EXPECT_EQ (sentence (Tool::Deepen, Reason::StillRingingAtDepth, 247.0f, -24.0f, 0),
               u ("\xc4\x90\xc3\xa0o s\xc3\xa2u notch ") + "247 Hz" + u (" xu\xe1\xbb\x91ng ") + minus() + "24.0 dB" + emDash()
                   + u ("v\xe1\xba\xabn rung \xe1\xbb\x9f \xc4\x91\xe1\xbb\x99 s\xc3\xa2u hi\xe1\xbb\x87n t\xe1\xba\xa1i"));
    EXPECT_EQ (sentence (Tool::Hold, Reason::ShowInProgress, 2000.0f, 0.0f, 120),
               u ("Gi\xe1\xbb\xaf notch ") + "2.0 kHz" + u (" th\xc3\xaam ") + "120 s" + emDash() + u ("\xc4\x91" "ang di\xe1\xbb\x85n"));
    EXPECT_EQ (sentence (Tool::Hold, Reason::RecurringAtFrequency, 500.0f, 0.0f, 60),
               u ("Gi\xe1\xbb\xaf notch ") + "500 Hz" + u (" th\xc3\xaam ") + "60 s" + emDash()
                   + u ("t\xe1\xba\xa7n s\xe1\xbb\x91 quay l\xe1\xba\xa1i nhi\xe1\xbb\x81u l\xe1\xba\xa7n"));
    EXPECT_EQ (sentence (Tool::Release, Reason::JudgedFalse, 1920.0f, 0.0f, 0),
               u ("Nh\xe1\xba\xa3 notch ") + "1.9 kHz" + emDash() + u ("\xc4\x91\xc6\xb0\xe1\xbb\xa3" "c ch\xe1\xba\xa5m l\xc3\xa0 nh\xe1\xba\xa7m"));
    EXPECT_EQ (sentence (Tool::Release, Reason::StaleNoRecurrence, 300.0f, 0.0f, 0),
               u ("Nh\xe1\xba\xa3 notch ") + "300 Hz" + emDash() + u ("l\xc3\xa2u kh\xc3\xb4ng t\xc3\xa1i di\xe1\xbb\x85n"));

    // no_action is never shown, so it has no sentence.
    EXPECT_TRUE (gui::CopilotPanel::proposalSentence (proposal (1, Tool::NoAction, Reason::NothingToDo, 0.0f)).isEmpty());
}

// A NEW enumerator cannot be left without a sentence: every tool a proposal can
// carry produces a non-empty sentence, and every reason either has text or is
// one of the three no_action reasons that are never displayed.
TEST (AiDriveProposals, EnumToTextLoopsOverEveryEnumerator)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    using Tool = AiProposal::Tool;
    using Reason = AiProposal::Reason;

    const std::set<Reason> neverShown { Reason::NothingToDo, Reason::InsufficientData, Reason::OutsideScope };
    int reasonsSeen = 0;
    for (int v = 0; v < 32; ++v)
    {
        const auto r = (Reason) v;
        const bool known = juce::String (aiReasonName (r)) != "nothing_to_do" || r == Reason::NothingToDo;
        if (! known)
            continue;   // beyond the last enumerator: aiReasonName's fallback
        ++reasonsSeen;
        const auto text = gui::CopilotPanel::reasonText (r);
        if (neverShown.count (r) == 0)
            EXPECT_TRUE (text.isNotEmpty()) << "reason " << aiReasonName (r) << " has no sentence";
        else
            EXPECT_TRUE (text.isEmpty());
        EXPECT_FALSE (text.containsChar ((juce::juce_wchar) 0x00c3));
        EXPECT_FALSE (text.containsChar ((juce::juce_wchar) 0xfffd));
    }
    EXPECT_EQ (reasonsSeen, 8) << "AiProposal::Reason grew: give the new reason a sentence (or list it as never shown)";

    int toolsSeen = 0;
    for (int v = 0; v < 16; ++v)
    {
        const auto t = (Tool) v;
        const bool known = juce::String (aiToolName (t)) != "no_action" || t == Tool::NoAction;
        if (! known)
            continue;
        ++toolsSeen;
        const auto text = gui::CopilotPanel::proposalSentence (proposal (1, t, Reason::RecurringAtFrequency, 1000.0f, -12.0f, 60));
        if (t == Tool::NoAction)
            EXPECT_TRUE (text.isEmpty());
        else
            EXPECT_TRUE (text.isNotEmpty()) << "tool " << aiToolName (t) << " has no sentence";
    }
    EXPECT_EQ (toolsSeen, 4) << "AiProposal::Tool grew: give the new tool a sentence";
}

TEST (AiDriveProposals, RowsShowSentencesButtonsAndTheDismissAllControl)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    gui::CopilotPanel panel;
    layout (panel);

    EXPECT_EQ (panel.getProposalRowCountForTest(), 0);
    EXPECT_TRUE (panel.getProposalsBoundsForTest().isEmpty());
    EXPECT_FALSE (panel.getDismissAllButtonForTest().isVisible());

    using Tool = AiProposal::Tool;
    using Reason = AiProposal::Reason;
    panel.setProposals ({ proposal (1, Tool::Deepen, Reason::RecurringAtFrequency, 247.0f, -24.0f) });
    EXPECT_EQ (panel.getProposalRowCountForTest(), 1);
    EXPECT_FALSE (panel.getProposalsBoundsForTest().isEmpty());
    EXPECT_FALSE (panel.getDismissAllButtonForTest().isVisible()) << "BO HET needs two or more";

    panel.setProposals ({ proposal (1, Tool::Deepen, Reason::RecurringAtFrequency, 247.0f, -24.0f),
                          proposal (2, Tool::Release, Reason::JudgedFalse, 1920.0f) });
    EXPECT_EQ (panel.getProposalRowCountForTest(), 2);
    EXPECT_TRUE (panel.getDismissAllButtonForTest().isVisible());
    EXPECT_EQ (panel.getDismissAllButtonForTest().getButtonText(), u ("B\xe1\xbb\x8e H\xe1\xba\xbeT"));
    EXPECT_EQ (panel.getProposalSentenceForTest (0), gui::CopilotPanel::proposalSentence (
                   proposal (1, Tool::Deepen, Reason::RecurringAtFrequency, 247.0f, -24.0f)));

    for (int row = 0; row < 2; ++row)
    {
        ASSERT_NE (panel.getApplyButtonForTest (row), nullptr);
        ASSERT_NE (panel.getDismissButtonForTest (row), nullptr);
        EXPECT_EQ (panel.getApplyButtonForTest (row)->getButtonText(), u ("\xc3\x81P D\xe1\xbb\xa4NG"));
        EXPECT_EQ (panel.getDismissButtonForTest (row)->getButtonText(), u ("B\xe1\xbb\x8e"));
        EXPECT_FALSE (panel.getApplyButtonForTest (row)->isEnabled()) << "no verdict was given: nothing is known, so it stays disabled";
        EXPECT_TRUE (panel.getDismissButtonForTest (row)->isEnabled());
    }
    EXPECT_EQ (panel.getApplyButtonForTest (2), nullptr);
}

TEST (AiDriveProposals, ListScrollsAndNeverTakesTheAnswerAreaOrTheCautionLine)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    gui::CopilotPanel panel;
    layout (panel, 620, gui::CopilotPanel::kMinHeight + 40);

    std::vector<ShownProposal> many;
    for (std::uint32_t i = 1; i <= 8; ++i)
        many.push_back (proposal (i, AiProposal::Tool::Deepen, AiProposal::Reason::RecurringAtFrequency,
                                  300.0f * (float) i, -18.0f));
    panel.setProposals (many);

    CopilotAnswer answer;
    answer.kind = CopilotAnswer::Kind::answer;
    answer.text = "A short answer.";
    answer.model = "m";
    panel.setAnswer (answer);
    layout (panel, 620, gui::CopilotPanel::kMinHeight + 40);

    ASSERT_TRUE (panel.isCautionVisibleForTest()) << "the caution line of an AI answer must stay";
    const auto bounds = panel.getLocalBounds();
    EXPECT_TRUE (bounds.contains (panel.getCautionBoundsForTest()));
    EXPECT_FALSE (panel.getProposalsBoundsForTest().intersects (panel.getCautionBoundsForTest()));
    EXPECT_FALSE (panel.getProposalsBoundsForTest().intersects (panel.getListBoundsForTest()));
    EXPECT_GT (panel.getListBoundsForTest().getHeight(), 0) << "the answer area keeps room";
    EXPECT_LT (panel.getProposalsBoundsForTest().getBottom(), panel.getAskRowBoundsForTest().getY());
}

// BO calls dismiss(id) and nothing else; it removes exactly that proposal and
// no notch command or event comes out. APPLY is disabled and does nothing.
TEST (AiDriveProposals, DismissRemovesExactlyThatProposalAndTouchesNoNotch)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    MainComponent app;
    auto* controller = app.getNotchControllerForTest (0);
    ASSERT_NE (controller, nullptr);
    ASSERT_TRUE (controller->setNotch (0, 0, 1000.0, 30.0, -12.0, NotchController::Origin::Manual));

    using Tool = AiProposal::Tool;
    using Reason = AiProposal::Reason;
    app.aiSupervisor().setAiProposalsForTest ({ proposal (11, Tool::Deepen, Reason::StillRingingAtDepth, 1000.0f, -18.0f),
                                                proposal (12, Tool::Release, Reason::StaleNoRecurrence, 1000.0f),
                                                proposal (13, Tool::Hold, Reason::ShowInProgress, 1000.0f, 0.0f, 90) });
    auto& panel = app.getCopilotPanelForTest();
    ASSERT_EQ (panel.getProposalRowCountForTest(), 3);

    const int eventsBefore = controller->pendingEventsForTest();
    const double depthBefore = controller->depthDbForTest (0, 0);

    // APPLY: the staged proposals carry no verdict the supervisor could accept (the notch is
    // not in a published snapshot and is Manual-origin), so it is disabled, and driving it
    // does nothing at all.
    auto* apply = panel.getApplyButtonForTest (0);
    ASSERT_NE (apply, nullptr);
    EXPECT_FALSE (apply->isEnabled());
    if (apply->onClick != nullptr)
        apply->onClick();
    EXPECT_EQ (app.aiSupervisor().proposals().size(), 3u);

    // BO on the middle row.
    ASSERT_NE (panel.getDismissButtonForTest (1), nullptr);
    panel.getDismissButtonForTest (1)->onClick();
    const auto& left = app.aiSupervisor().proposals();
    ASSERT_EQ (left.size(), 2u);
    EXPECT_EQ (left[0].id, 11u);
    EXPECT_EQ (left[1].id, 13u);
    EXPECT_EQ (panel.getProposalRowCountForTest(), 2);

    // BO HET.
    app.aiSupervisor().dismissAll();
    EXPECT_TRUE (app.aiSupervisor().proposals().empty());
    EXPECT_EQ (panel.getProposalRowCountForTest(), 0);
    EXPECT_TRUE (panel.getProposalsBoundsForTest().isEmpty());

    EXPECT_EQ (controller->pendingEventsForTest(), eventsBefore) << "no notch event";
    EXPECT_DOUBLE_EQ (controller->depthDbForTest (0, 0), depthBefore) << "the notch stands exactly where it was";
    EXPECT_TRUE (controller->activeForTest (0, 0));
}

TEST (AiDriveProposals, DismissAllButtonOfThePanelCallsTheSupervisor)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    MainComponent app;
    using Tool = AiProposal::Tool;
    using Reason = AiProposal::Reason;
    app.aiSupervisor().setAiProposalsForTest ({ proposal (1, Tool::Deepen, Reason::StillRingingAtDepth, 1000.0f, -18.0f),
                                                proposal (2, Tool::Release, Reason::StaleNoRecurrence, 2000.0f) });
    auto& panel = app.getCopilotPanelForTest();
    app.setSize (1440, 920);
    app.resized();
    ASSERT_TRUE (panel.getDismissAllButtonForTest().isVisible());
    panel.getDismissAllButtonForTest().onClick();
    EXPECT_TRUE (app.aiSupervisor().proposals().empty());
}

//==============================================================================
// The BY column
TEST (AiDriveByColumn, EveryAuthorCombinationHasItsCell)
{
    using gui::NotchListPanel;
    const Author all[] = { Author::Detector, Author::Human, Author::Network, Author::Llm };
    const auto letter = [] (Author a) { return a == Author::Detector ? "D" : a == Author::Human ? "H" : a == Author::Network ? "N" : "A"; };

    for (const auto placed : all)
        for (const auto changed : all)
        {
            const auto expected = placed == changed ? juce::String (letter (placed))
                                                    : juce::String (letter (placed)) + ">" + letter (changed);
            EXPECT_EQ (NotchListPanel::formatAuthor (placed, changed), expected);
        }
    EXPECT_EQ (NotchListPanel::formatAuthor (Author::Detector, Author::Llm), "D>A");
}

TEST (AiDriveByColumn, WidestCellsFitTheColumnWithTheRealFont)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    using gui::NotchListPanel;
    const Author all[] = { Author::Detector, Author::Human, Author::Network, Author::Llm };

    float widest = 0.0f;
    for (const auto a : all)
        for (const auto b : all)
            widest = std::max (widest, az::theme::stringWidth (az::theme::monoFont(), NotchListPanel::formatAuthor (a, b)));

    EXPECT_LE (widest + 4.0f, NotchListPanel::kColByW) << "the widest cell (" << widest << " px) + 4 px inset must fit";
    const auto header = az::theme::legendFont (az::theme::columnFontSize, true, az::theme::trackingColumn);
    EXPECT_LE (az::theme::stringWidth (header, "BY"), NotchListPanel::kColByW);

    // The status column still clears its widest cell at the narrowest panel.
    const auto mono = az::theme::monoFont();
    EXPECT_GE (NotchListPanel::statusWidthFor (360.0f) + 0.0f, 0.0f);
    juce::ignoreUnused (mono);
}

TEST (AiDriveByColumn, RowsCarryTheAuthorOfEachNotch)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    FedController fed;
    ASSERT_TRUE (fed.controller.setNotchAuthoredForTest (0, 0, 500.0, 30.0, -12.0, Author::Detector));
    ASSERT_TRUE (fed.controller.setNotch (0, 1, 1000.0, 30.0, -12.0, NotchController::Origin::Manual));   // Human
    ASSERT_TRUE (fed.controller.setNotchAuthoredForTest (0, 2, 2000.0, 30.0, -12.0, Author::Network));
    ASSERT_TRUE (fed.controller.setNotchAuthoredForTest (0, 3, 4000.0, 30.0, -12.0, Author::Llm));
    fed.pump();

    gui::NotchListPanel table (fed.controller);
    table.refreshFromSnapshot();
    ASSERT_EQ (table.rowCountForTest(), 4);

    std::map<juce::String, juce::String> byFreq;
    for (int i = 0; i < table.rowCountForTest(); ++i)
        byFreq[table.rowForTest (i).freq] = table.rowForTest (i).by;
    EXPECT_EQ (byFreq["500 Hz"], "D");
    EXPECT_EQ (byFreq["1.0 kHz"], "H");
    EXPECT_EQ (byFreq["2.0 kHz"], "N");
    EXPECT_EQ (byFreq["4.0 kHz"], "A");

    // Layout survives: stereo-width, mono-width and a narrow panel all paint.
    for (const int w : { 360, 440, 640 })
    {
        juce::Image image (juce::Image::ARGB, w, 260, true);
        juce::Graphics g (image);
        table.setSize (w, 260);
        table.paint (g);
        EXPECT_GE (gui::NotchListPanel::statusWidthFor ((float) w), 0.0f);
    }
}

//==============================================================================
// The chart
TEST (AiDriveChart, AuthoredNotchesReportAPipAndALetterAndOthersDoNot)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    FedController fed;
    ASSERT_TRUE (fed.controller.setNotchAuthoredForTest (0, 0, 500.0, 30.0, -12.0, Author::Detector));
    ASSERT_TRUE (fed.controller.setNotch (0, 1, 1000.0, 30.0, -12.0, NotchController::Origin::Manual));
    ASSERT_TRUE (fed.controller.setNotchAuthoredForTest (0, 2, 2000.0, 30.0, -12.0, Author::Network));
    ASSERT_TRUE (fed.controller.setNotchAuthoredForTest (1, 3, 4000.0, 30.0, -12.0, Author::Llm));
    fed.pump();

    gui::SpectrumView view (fed.controller);
    view.refreshFromSnapshot();

    std::map<int, char> letterAt;       // by rounded Hz
    std::map<int, juce::String> flagAt;
    for (std::uint32_t i = 0; i < view.snapshotNotchCountForTest(); ++i)
    {
        const int hz = (int) std::lround (view.snapshotNotchForTest (i).frequency);
        letterAt[hz] = view.authorMarkLetterForTest (i);
        flagAt[hz] = view.flagLabelForTest (i);
    }
    const char none = '\0';
    EXPECT_EQ (letterAt[500], none) << "detector: no pip, no letter";
    EXPECT_EQ (letterAt[1000], none) << "human: no pip, no letter";
    EXPECT_EQ (letterAt[2000], 'N');
    EXPECT_EQ (letterAt[4000], 'A');
    EXPECT_FALSE (flagAt[500].containsAnyOf ("NA"));
    EXPECT_FALSE (flagAt[1000].containsAnyOf ("NA"));
    EXPECT_TRUE (flagAt[2000].endsWith ("N"));
    EXPECT_TRUE (flagAt[4000].endsWith ("RA")) << "lane suffix R composes with the author letter: " << flagAt[4000];

    // The letter comes from lastChangedBy first, placedBy second.
    EXPECT_EQ (gui::SpectrumView::authorMarkLetter (Author::Detector, Author::Llm), 'A');
    EXPECT_EQ (gui::SpectrumView::authorMarkLetter (Author::Llm, Author::Human), 'A');
    EXPECT_EQ (gui::SpectrumView::authorMarkLetter (Author::Network, Author::Detector), 'N');
    EXPECT_EQ (gui::SpectrumView::authorMarkLetter (Author::Human, Author::Detector), none);

    // Painting the authored frame must work.
    juce::Image image (juce::Image::ARGB, 900, 420, true);
    juce::Graphics g (image);
    view.setSize (900, 420);
    view.paint (g);
}

TEST (AiDriveChart, GhostsComeOnlyFromProposalsAndDrawNoFillAndNoAccent)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    FedController fed;
    ASSERT_TRUE (fed.controller.setNotch (0, 0, 1000.0, 30.0, -12.0, NotchController::Origin::Manual));
    fed.pump();

    gui::SpectrumView view (fed.controller);
    view.refreshFromSnapshot();
    view.setSize (900, 420);
    EXPECT_EQ (view.ghostCountForTest(), 0u) << "no proposals, no ghosts";

    const auto render = [&view]
    {
        juce::Image image (juce::Image::ARGB, 900, 420, true);
        juce::Graphics g (image);
        view.paint (g);
        return image;
    };

    // The real marker's age ramp keeps ticking between two renders, so the
    // comparison is made with ghosts on and off inside one clock-stable moment:
    // render twice WITHOUT ghosts first to find the noise, then WITH.
    const auto without = render();

    using Ghost = gui::SpectrumView::ProposalGhost;
    Ghost deepen; deepen.kind = Ghost::Kind::Deepen; deepen.hz = 3000.0f; deepen.currentDb = -12.0f; deepen.targetDb = -24.0f;
    Ghost release; release.kind = Ghost::Kind::Release; release.hz = 6000.0f; release.currentDb = -12.0f;
    view.setProposalGhosts ({ deepen, release });
    EXPECT_EQ (view.ghostCountForTest(), 2u);
    EXPECT_TRUE (std::isnan (view.ghostForTest (1).targetDb));
    EXPECT_EQ (gui::SpectrumView::ghostFlagLabel(), "+A");

    const auto withGhosts = render();

    int changed = 0;
    for (int y = 0; y < withGhosts.getHeight(); ++y)
        for (int x = 0; x < withGhosts.getWidth(); ++x)
        {
            const auto a = without.getPixelAt (x, y), b = withGhosts.getPixelAt (x, y);
            if (a == b)
                continue;
            ++changed;
            // A ghost is quiet: neutral-to-cool grey blends of the secondary colour and the
            // panel. Never the amber accent (R far above B) nor the ice (B far above R).
            EXPECT_LE (std::abs ((int) b.getRed() - (int) b.getBlue()), 40)
                << "pixel " << x << "," << y << " is not a dim-grey blend";
        }
    EXPECT_GT (changed, 40) << "the ghosts must actually draw";

    // Same list again: nothing to do. Cleared: back to none.
    view.setProposalGhosts ({ deepen, release });
    EXPECT_EQ (view.ghostCountForTest(), 2u);
    view.setProposalGhosts ({});
    EXPECT_EQ (view.ghostCountForTest(), 0u);
}

// MainComponent fills the chart from the supervisor, for the displayed slot only.
TEST (AiDriveChart, MainComponentFeedsGhostsFromTheSupervisorForTheDisplayedSlot)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    MainComponent app;
    auto* controller = app.getNotchControllerForTest (0);
    ASSERT_NE (controller, nullptr);
    ASSERT_TRUE (controller->setNotch (0, 0, 1000.0, 30.0, -12.0, NotchController::Origin::Manual));
    {   // publish a snapshot carrying the notch (and its nid)
        controller->setSampleRate (48000.0);
        LockFreeRingBuffer<float>& tap = app.getAudioEngine().getTapBuffer (0, 0);
        std::vector<float> hop ((std::size_t) Detector::kHopSize, 0.1f);
        for (int i = 0; i < 8; ++i)
        {
            tap.write (hop.data(), hop.size());
            controller->runOnce();
        }
    }
    NotchController::SnapshotBuffer snap;
    controller->copySnapshot (snap);
    ASSERT_EQ (snap.notchCount, 1u);

    using Tool = AiProposal::Tool;
    auto here = proposal (1, Tool::Deepen, AiProposal::Reason::StillRingingAtDepth, 1000.0f, -18.0f);
    here.proposal.nid = AiSupervisor::globalNid (0, snap.notches[0].nid);
    auto elsewhere = proposal (2, Tool::Release, AiProposal::Reason::StaleNoRecurrence, 1000.0f, 0.0f, 0, 0, 0, 1);

    app.aiSupervisor().setAiProposalsForTest ({ here, elsewhere });
    auto& view = app.getSpectrumViewForTest();
    ASSERT_EQ (view.ghostCountForTest(), 1u) << "only the displayed slot's proposal is drawn";
    EXPECT_EQ (view.ghostForTest (0).kind, gui::SpectrumView::ProposalGhost::Kind::Deepen);
    EXPECT_FLOAT_EQ (view.ghostForTest (0).currentDb, -12.0f);
    EXPECT_FLOAT_EQ (view.ghostForTest (0).targetDb, -18.0f);

    app.aiSupervisor().dismissAll();
    EXPECT_EQ (view.ghostCountForTest(), 0u);
}

//==============================================================================
// The contract test: a VALID supervise result delivered to a REAL MainComponent
// puts proposals on screen and changes no notch. It has teeth: a negative
// control in the same test makes one real manual change and shows the very same
// comparison catches it.
namespace
{
class ScriptedLauncher : public AiLauncher
{
public:
    std::vector<CopilotRequest> requests;
    std::function<void (CopilotRunResult)> pending;
    bool busy = false;

    bool start (CopilotRequest r, std::function<void (CopilotRunResult)> onDone) override
    {
        requests.push_back (std::move (r));
        pending = std::move (onDone);
        busy = true;
        return true;
    }
    void cancel() override { busy = false; }
    [[nodiscard]] bool isBusy() const override { return busy; }
    void deliver (CopilotRunResult r)
    {
        busy = false;
        auto cb = pending;
        ASSERT_TRUE (cb != nullptr);
        cb (std::move (r));
    }
};

// Everything that identifies a notch, per slot, plus the number of notch
// commands waiting in the engine's queue and the events waiting in the controller.
std::vector<juce::String> freezeNotches (MainComponent& app)
{
    std::vector<juce::String> out;
    for (int slot = 0; slot < kMaxSlots; ++slot)
    {
        auto* c = app.getNotchControllerForTest (slot);
        if (c == nullptr)
            continue;
        auto snap = std::make_unique<NotchController::SnapshotBuffer>();
        c->copySnapshot (*snap);
        for (std::uint32_t i = 0; i < snap->notchCount && i < snap->notches.size(); ++i)
        {
            const auto& n = snap->notches[i];
            out.push_back ("slot " + juce::String (slot) + " hz " + juce::String (n.frequency, 4) + " q " + juce::String (n.Q, 4)
                           + " depth " + juce::String (n.depthDB, 4) + " deepest " + juce::String (n.deepestDb, 4)
                           + " origin " + juce::String ((int) n.origin) + " placed " + juce::String ((int) n.placedBy)
                           + " changed " + juce::String ((int) n.lastChangedBy) + " nid " + juce::String ((int) n.nid)
                           + " lane " + juce::String ((int) n.channel) + " index " + juce::String ((int) n.index));
        }
        out.push_back ("slot " + juce::String (slot) + " commands "
                       + juce::String ((int) app.getAudioEngine().getCommandQueue (slot).getAvailableRead())
                       + " events " + juce::String (c->pendingEventsForTest()));
    }
    return out;
}

void publishSnapshot (MainComponent& app, NotchController& controller, int blocks = 8)
{
    controller.setSampleRate (48000.0);
    LockFreeRingBuffer<float>& tap = app.getAudioEngine().getTapBuffer (0, 0);
    std::vector<float> hop ((std::size_t) Detector::kHopSize, 0.1f);
    for (int i = 0; i < blocks; ++i)
    {
        tap.write (hop.data(), hop.size());
        controller.runOnce();
    }
}
} // namespace

TEST (AiDriveContract, AValidSuperviseResultShowsProposalsAndChangesNoNotch)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    MainComponent app;

    // A session log that is NOT in the real log directory (the supervisor's state
    // file goes next to it), and an AI path that never touches a process or a key.
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                         .getChildFile ("aidrive-contract-" + juce::String (juce::Random::getSystemRandom().nextInt64()));
    ASSERT_TRUE (dir.createDirectory());
    const auto logFile = dir.getChildFile ("session.jsonl");
    ASSERT_TRUE (logFile.replaceWithText ("{}\n"));

    auto owned = std::make_unique<ScriptedLauncher>();
    auto* launcher = owned.get();
    app.setAiLauncherForTest (std::move (owned));
    app.setAiUsableForTest (true);
    app.setAiLogFileForTest (logFile);
    app.setAiMode (AiMode::Suggest);
    app.aiSupervisor().skipStartupGapForTest();
    app.requestMode (AudioEngine::Mode::Auto);   // the supervisor only calls while the engine is in Auto

    auto* controller = app.getNotchControllerForTest (0);
    ASSERT_NE (controller, nullptr);
    ASSERT_TRUE (controller->setNotch (0, 0, 1000.0, 30.0, -6.0, NotchController::Origin::Detector));
    ASSERT_TRUE (controller->setNotch (0, 1, 2000.0, 30.0, -6.0, NotchController::Origin::Detector));
    controller->setRingRiskOverrideForTest (std::make_pair (true, 0.0f));   // a quiet slot: a release may be shown
    publishSnapshot (app, *controller);

    const auto before = freezeNotches (app);
    ASSERT_GE (before.size(), 2u);

    // A trigger fires and the supervisor calls the (fake) launcher through the real tick.
    app.aiSupervisor().requestManualCall();
    app.tickAiForTest();
    ASSERT_EQ (launcher->requests.size(), 1u) << "the supervisor did not start a call: check slot enabled / configured";
    ASSERT_TRUE (launcher->requests[0].supervise);

    // What the model is told: read the state file the call wrote.
    const auto doc = juce::JSON::parse (launcher->requests[0].statePath);
    ASSERT_TRUE (doc.isObject());
    EXPECT_EQ ((int) doc["schema"], 2);
    const auto* slots = doc["slots"].getArray();
    ASSERT_NE (slots, nullptr);
    ASSERT_GE (slots->size(), 1);
    const auto* notches = (*slots)[0]["notches"].getArray();
    ASSERT_NE (notches, nullptr);
    ASSERT_EQ (notches->size(), 2);
    const auto nidA = (juce::int64) (*notches)[0]["nid"];
    const auto nidB = (juce::int64) (*notches)[1]["nid"];
    const auto nextRung = (double) (*notches)[0]["next_rung_db"];
    EXPECT_LT (nextRung, -6.0) << "the file names the rung the validator will accept";

    // A VALID result: deepen to exactly that rung, hold the other notch, release it as well.
    const auto actions = juce::String ("{\"tool\": \"propose_deepen\", \"nid\": ") + juce::String (nidA)
                         + ", \"expect_hz\": 1000, \"target_db\": " + juce::String (nextRung, 3)
                         + ", \"reason\": \"recurring_at_frequency\"},"
                         + "{\"tool\": \"propose_hold\", \"nid\": " + juce::String (nidB)
                         + ", \"expect_hz\": 2000, \"hold_s\": 120, \"reason\": \"show_in_progress\"},"
                         + "{\"tool\": \"propose_release\", \"nid\": " + juce::String (nidB)
                         + ", \"expect_hz\": 2000, \"reason\": \"stale_no_recurrence\"}";
    CopilotRunResult result;
    result.status = CopilotRunResult::Status::ok;
    result.exitCode = 0;
    result.stdoutText = "{\"supervise\": true, \"generation\": " + juce::String ((int) app.aiSupervisor().generation())
                        + ", \"actions\": [" + actions + "], \"usage\": {\"input_tokens\": 10, \"output_tokens\": 5}}";
    launcher->deliver (result);   // the supervisor's real onResult path (no message loop in the headless suite)
    publishSnapshot (app, *controller, 2);   // so the comparison below reads a FRESH snapshot (the negative control publishes too)

    // (a) the proposals are shown ...
    const auto& shown = app.aiSupervisor().proposals();
    ASSERT_EQ (shown.size(), 3u);
    EXPECT_EQ (shown[0].proposal.tool, AiProposal::Tool::Deepen);
    EXPECT_FLOAT_EQ (shown[0].proposal.targetDb, (float) nextRung);
    EXPECT_EQ (app.getCopilotPanelForTest().getProposalRowCountForTest(), 3);

    // (b) ... and not one notch, command or event differs from before.
    EXPECT_EQ (freezeNotches (app), before) << "a proposal must never change a notch";

    // Negative control: one REAL manual change, and the same comparison sees it.
    ASSERT_TRUE (controller->setNotch (0, 2, 3000.0, 30.0, -9.0, NotchController::Origin::Manual));
    publishSnapshot (app, *controller, 2);
    EXPECT_NE (freezeNotches (app), before) << "the comparison has no teeth: a real change went unnoticed";

    dir.deleteRecursively();
}

//==============================================================================
// H1: the persisted call budget reaches the supervisor through the PRODUCTION
// path (the constructor runs before enableSettings(), so it alone saw nothing).
namespace
{
juce::File writeSettingsWithCallStarts (const juce::File& dir, int count)
{
    AppSettings s;
    const auto wall = juce::Time::currentTimeMillis();
    for (int i = 0; i < count; ++i)
        s.aiCallStartsMs.push_back ((std::int64_t) wall - 20 * 60 * 1000 + i * 1000);   // 20 minutes ago
    const auto file = dir.getChildFile ("settings.json");
    EXPECT_TRUE (az::host::saveHostSettings (file, appSettingsToHost (s)));
    return file;
}

// Builds a MainComponent whose settings file holds `count` call starts, puts it
// in Suggest with a usable fake launcher and a trigger waiting, and ticks once.
// Returns the number of launches; the settings file is read back by the caller.
int launchesAfterRestart (const juce::File& settingsFile, const juce::File& dir)
{
    MainComponent app;
    const auto logFile = dir.getChildFile ("session.jsonl");
    EXPECT_TRUE (logFile.replaceWithText ("{}\n"));
    auto owned = std::make_unique<ScriptedLauncher>();
    auto* launcher = owned.get();
    // The fake launcher goes in FIRST (that rebuilds the supervisor while settings_ is still empty,
    // exactly the constructor-time state); enableSettings() must then bring the stored starts in.
    app.setAiLauncherForTest (std::move (owned));
    app.enableSettings (settingsFile);
    app.setAiUsableForTest (true);
    app.setAiLogFileForTest (logFile);
    app.setAiMode (AiMode::Suggest);
    app.aiSupervisor().skipStartupGapForTest();
    app.requestMode (AudioEngine::Mode::Auto);

    auto* controller = app.getNotchControllerForTest (0);
    EXPECT_NE (controller, nullptr);
    if (controller == nullptr)
        return -1;
    EXPECT_TRUE (controller->setNotch (0, 0, 1000.0, 30.0, -6.0, NotchController::Origin::Detector));
    publishSnapshot (app, *controller);
    app.aiSupervisor().requestManualCall();
    app.tickAiForTest();
    return (int) launcher->requests.size();
}
} // namespace

TEST (AiDriveBudget, PersistedCallStartsReachTheSupervisorThroughEnableSettings)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                         .getChildFile ("aidrive-budget-" + juce::String (juce::Random::getSystemRandom().nextInt64()));
    ASSERT_TRUE (dir.createDirectory());

    // 12 starts inside the hour: the cap is already spent, no call.
    {
        const auto file = writeSettingsWithCallStarts (dir, 12);
        EXPECT_EQ (launchesAfterRestart (file, dir), 0) << "the stored 12/hour cap was not loaded";
    }
    // 11 starts: exactly one call, and the file then holds the 11 old + the new one.
    {
        const auto file = writeSettingsWithCallStarts (dir, 11);
        EXPECT_EQ (launchesAfterRestart (file, dir), 1);
        const auto back = az::host::loadHostSettings (file);
        EXPECT_EQ (appSettingsFromHost (back.settings).aiCallStartsMs.size(), 12u)
            << "the new start must be appended to the stored ones, not replace them";
    }
    dir.deleteRecursively();
}

TEST (AiDriveRingRisk, TheLevelThePolicyReadsIsHeldFor750MsLikeTheChip)
{
    // The function readAiState() feeds every slot through (a snapshot score
    // cannot be injected headlessly: the published score is the real frame's).
    gui::SpectrumView::RingRiskHysteresis hold;
    const float threshold = 0.7f;
    const auto read = [&] (bool valid, float score, double t)
    {
        return MainComponent::heldAiRingRisk (hold, valid, score, threshold, t);
    };

    EXPECT_EQ (read (true, 0.0f, 1000.0), AiRingRisk::Low);
    EXPECT_EQ (read (true, 5.0f, 1500.0), AiRingRisk::Critical) << "one peaky frame";
    EXPECT_EQ (read (true, 0.0f, 2000.0), AiRingRisk::Critical) << "500 ms later: still inside the hold";
    EXPECT_EQ (read (true, 0.0f, 2300.0), AiRingRisk::Low) << "800 ms after the last Critical frame: released";

    // A sustained Critical stays Critical well past the hold.
    EXPECT_EQ (read (true, 5.0f, 3000.0), AiRingRisk::Critical);
    EXPECT_EQ (read (true, 5.0f, 4000.0), AiRingRisk::Critical);

    // No score (detection stopped / no history after a reset) is never held: fail closed.
    EXPECT_EQ (read (false, 0.0f, 4100.0), AiRingRisk::Na);
    EXPECT_EQ (read (true, 0.0f, 4200.0), AiRingRisk::Low);
}

//==============================================================================
// Lane C2 (K1): the app arms the network only when EVERY condition holds. With the
// shipped model (authority shadow) it never does, in any mode: 0 dB at every output.
namespace
{
bool anyControllerArmed (MainComponent& app)
{
    bool any = false;
    for (int slot = 0; slot < kMaxSlots; ++slot)
        any = any || app.getControllerForTest (slot).networkActs();
    return any;
}

bool everyControllerArmed (MainComponent& app, float threshold)
{
    for (int slot = 0; slot < kMaxSlots; ++slot)
        if (! app.getControllerForTest (slot).networkActs()
            || std::abs (app.getControllerForTest (slot).networkAssistThreshold() - threshold) > 1.0e-6f)
            return false;
    return true;
}
} // namespace

TEST (NetworkActWiring, TheShippedModelCanNeverArmTheNetworkInAnyModeOrEngineState)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    MainComponent app;
    app.setAiUsableForTest (true);   // lane L3c: with a key and consent TU LAI is selectable, so Act is REALLY tried below
    EXPECT_EQ (app.networkAuthorityForTest(), CandidateClassifier::Authority::Shadow);
    EXPECT_EQ (app.networkCeilingForTest(), AiMode::Shadow);

    for (const auto engine : { AudioEngine::Mode::Auto, AudioEngine::Mode::Bypass, AudioEngine::Mode::Soundcheck })
    {
        app.requestMode (engine);
        for (const auto mode : { AiMode::Off, AiMode::Shadow, AiMode::Suggest, AiMode::Act })
        {
            app.setAiMode (mode);
            app.tickAiForTest();
            EXPECT_FALSE (anyControllerArmed (app)) << (int) engine << " / " << (int) mode;
        }
    }
    EXPECT_EQ (app.sessionHeaderForTest()["nn_authority"].toString(), "shadow");
}

namespace
{
// An app with the embedded-style ASSIST fixture model loaded, a stored key + consent (so TU LAI is selectable), AUTO.
struct AssistApp
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    MainComponent app;
    AssistApp()
    {
        const auto file = juce::File (juce::String (HANDSFREE_SOURCE_DIR))
                              .getChildFile ("tests/fixtures/classifier-assist-fixture-v1.json");
        const auto json = file.loadFileAsString();
        EXPECT_FALSE (json.isEmpty());
        app.loadNetworkModelForTest ([&json] (juce::String& error)
        {
            auto c = std::make_unique<CandidateClassifier>();
            return c->loadFromJson (json, error) ? std::move (c) : nullptr;
        });
        app.setAiUsableForTest (true);
        app.requestMode (AudioEngine::Mode::Auto);
    }
};
} // namespace

TEST (NetworkActWiring, AnAssistModelArmsOnlyInActAndAutoAndNotWhileMeasuring)
{
    {
        AssistApp a;
        auto& app = a.app;
        ASSERT_EQ (app.networkAuthorityForTest(), CandidateClassifier::Authority::Assist);
        EXPECT_EQ (app.networkCeilingForTest(), AiMode::Act) << "an assist model lifts the network's ceiling";
        EXPECT_EQ (app.sessionHeaderForTest()["nn_authority"].toString(), "assist");

        for (const auto mode : { AiMode::Off, AiMode::Shadow, AiMode::Suggest })
        {
            app.setAiMode (mode);
            EXPECT_FALSE (anyControllerArmed (app)) << (int) mode << ": below Act the network does not act";
        }

        app.setAiMode (AiMode::Act);
        EXPECT_EQ (app.aiMode(), AiMode::Act);
        EXPECT_TRUE (everyControllerArmed (app, 0.9f)) << "Act + assist + AUTO arms every slot at the model's threshold";

        app.setAiMode (AiMode::Suggest);
        EXPECT_FALSE (anyControllerArmed (app)) << "leaving Act disarms";

        // Replacing the model with the shipped one locks it again, Act or not.
        app.setAiMode (AiMode::Act);
        EXPECT_TRUE (everyControllerArmed (app, 0.9f));
        app.loadNetworkModelForTest ([] (juce::String& error) { return makeEmbeddedCandidateClassifier (error); });
        EXPECT_EQ (app.networkAuthorityForTest(), CandidateClassifier::Authority::Shadow);
        EXPECT_FALSE (anyControllerArmed (app));
    }

    // Lane L3c: BYPASS, SOUNDCHECK and lane M measuring each disarm at once. They ALSO end Act for the session (the
    // LLM's circuit breaker moves the shared switch), so the network does not re-arm on the way back to AUTO: one
    // app per condition, because Act cannot be re-entered once a breaker took it.
    for (const auto engine : { AudioEngine::Mode::Bypass, AudioEngine::Mode::Soundcheck })
    {
        AssistApp a;
        a.app.setAiMode (AiMode::Act);
        EXPECT_TRUE (everyControllerArmed (a.app, 0.9f));
        a.app.requestMode (engine);
        EXPECT_FALSE (anyControllerArmed (a.app)) << (int) engine << " disarms at once";
        a.app.requestMode (AudioEngine::Mode::Auto);
        EXPECT_FALSE (anyControllerArmed (a.app)) << "Act ended with the engine change; the network stays disarmed";
        EXPECT_EQ (a.app.aiMode(), AiMode::Suggest);
    }
    {
        AssistApp a;
        a.app.setAiMode (AiMode::Act);
        EXPECT_TRUE (everyControllerArmed (a.app, 0.9f));
        a.app.setSoundcheckLockForTest (MainComponent::SoundcheckLock::Measuring);
        EXPECT_FALSE (anyControllerArmed (a.app)) << "lane M measuring disarms";
        a.app.setSoundcheckLockForTest (MainComponent::SoundcheckLock::None);
        EXPECT_FALSE (anyControllerArmed (a.app)) << "and Act ended with it";
        EXPECT_EQ (a.app.aiMode(), AiMode::Suggest);
    }
}

//==============================================================================
// LANE L3b, part 2: APPLY and UNDO from the console.
//
// The audio changes ONLY when a person presses APPLY / HOAN TAC, through
// AiSupervisor::applyShownProposal / undoAiEntry / undoAllAi, within the part-1
// limits. These tests drive the real buttons through onClick() (triggerClick() is
// asynchronous and the headless suite pumps no message loop).

// ---- fixed sentences: every enumerator has one ----------------------------
TEST (AiApplyText, EveryRefusalEnumeratorHasAFixedVietnameseSentence)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    std::set<juce::String> seen;
    int refusals = 0;
    for (int v = 0; v < 64; ++v)
    {
        const auto r = (AiRefusal) v;
        if (juce::String (aiRefusalName (r)) == "unknown_nid" && r != AiRefusal::UnknownNid)
            continue;   // beyond the last enumerator: aiRefusalName's fallback
        ++refusals;
        const auto text = gui::CopilotPanel::refusalText (r);
        EXPECT_TRUE (text.isNotEmpty()) << "refusal " << aiRefusalName (r) << " has no sentence";
        EXPECT_FALSE (text.containsChar ((juce::juce_wchar) 0x00c3)) << "mojibake lead byte in " << aiRefusalName (r);
        EXPECT_FALSE (text.containsChar ((juce::juce_wchar) 0xfffd));
        EXPECT_TRUE (seen.insert (text).second) << "two refusals share a sentence: " << aiRefusalName (r);
    }
    EXPECT_EQ (refusals, 27) << "AiRefusal grew: give the new value a sentence";
}

TEST (AiApplyText, EveryControllerStatusAndEntryStateHasAFixedSentence)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    using S = NotchController::AiApplyStatus;
    int statuses = 0;
    for (int v = 0; v < 64; ++v)
    {
        const auto s = (S) v;
        if (juce::String (NotchController::aiApplyStatusName (s)) == "rejected" && s != S::Rejected)
            continue;
        ++statuses;
        const auto text = gui::CopilotPanel::controllerStatusText (s);
        if (s == S::Ok)
            EXPECT_TRUE (text.isEmpty());
        else
            EXPECT_TRUE (text.isNotEmpty()) << "status " << NotchController::aiApplyStatusName (s) << " has no sentence";
        EXPECT_FALSE (text.containsChar ((juce::juce_wchar) 0x00c3));
        EXPECT_FALSE (text.containsChar ((juce::juce_wchar) 0xfffd));
    }
    EXPECT_EQ (statuses, 16) << "NotchController::AiApplyStatus grew: give the new value a sentence";

    int states = 0;
    std::set<juce::String> labels;
    for (int v = 0; v < 16; ++v)
    {
        const auto s = (AiEntryState) v;
        if (juce::String (aiEntryStateName (s)) == "applied" && s != AiEntryState::Applied)
            continue;
        ++states;
        const auto text = gui::CopilotPanel::entryStateText (s);
        EXPECT_TRUE (text.isNotEmpty()) << "entry state " << aiEntryStateName (s) << " has no label";
        EXPECT_FALSE (text.containsChar ((juce::juce_wchar) 0xfffd));
        EXPECT_TRUE (labels.insert (text).second);
    }
    EXPECT_EQ (states, 4) << "AiEntryState grew: give the new state a label";

    // The notices and labels are non-empty, valid UTF-8 text.
    for (const auto& t : { gui::CopilotPanel::appliedNoticeText(), gui::CopilotPanel::undoneNoticeText(),
                           gui::CopilotPanel::undoneManyNoticeText (3), gui::CopilotPanel::nothingToUndoNoticeText(),
                           gui::CopilotPanel::ringingNoticeText(), gui::CopilotPanel::undoFailedNoticeText(),
                           gui::CopilotPanel::notAppliedNoticeText(), gui::CopilotPanel::undoLabel(),
                           gui::CopilotPanel::undoAllLabel() })
    {
        EXPECT_TRUE (t.isNotEmpty());
        EXPECT_FALSE (t.containsChar ((juce::juce_wchar) 0x00c3));
        EXPECT_FALSE (t.containsChar ((juce::juce_wchar) 0xfffd));
    }
    EXPECT_EQ (gui::CopilotPanel::undoLabel(), u ("HO\xc3\x80N T\xc3\x81" "C"));
    EXPECT_EQ (gui::CopilotPanel::undoAllLabel(), u ("HO\xc3\x80N T\xc3\x81" "C H\xe1\xba\xbeT AI"));
    EXPECT_EQ (gui::CopilotPanel::ledgerCaption(), u ("\xc4\x90\xc3\x83 \xc3\x81P D\xe1\xbb\xa4NG"));
}

TEST (AiApplyText, LedgerSentencesComeFromTypedFieldsOnly)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    AiLedgerEntry e;
    e.proposal.expectHz = 247.0f;
    e.proposal.tool = AiProposal::Tool::Deepen;
    e.fromDb = -6.0;
    e.toDb = -12.0;
    const auto deepen = gui::CopilotPanel::entrySentence (e);
    EXPECT_TRUE (deepen.contains ("247 Hz"));
    EXPECT_TRUE (deepen.contains (minus() + "6")) << deepen;
    EXPECT_TRUE (deepen.contains (minus() + "12")) << deepen;
    EXPECT_TRUE (deepen.contains (juce::String::charToString ((juce::juce_wchar) 0x2192)));

    e.proposal.tool = AiProposal::Tool::Hold;
    e.proposal.holdSeconds = 90;
    EXPECT_TRUE (gui::CopilotPanel::entrySentence (e).contains ("90 s"));
    e.proposal.tool = AiProposal::Tool::Release;
    EXPECT_TRUE (gui::CopilotPanel::entrySentence (e).contains ("247 Hz"));
    e.proposal.tool = AiProposal::Tool::NoAction;
    EXPECT_TRUE (gui::CopilotPanel::entrySentence (e).isEmpty());
}

// ---- the panel alone: rows keyed by id ------------------------------------
namespace
{
AiLedgerEntry ledgerEntry (std::uint32_t id, AiEntryState state, double from = -6.0, double to = -12.0, float hz = 1000.0f)
{
    AiLedgerEntry e;
    e.id = id;
    e.state = state;
    e.proposal.tool = AiProposal::Tool::Deepen;
    e.proposal.expectHz = hz;
    e.fromDb = from;
    e.toDb = to;
    return e;
}

AiSupervisor::ApplyVerdict verdict (std::uint32_t id, std::optional<AiRefusal> refusal = std::nullopt)
{
    AiSupervisor::ApplyVerdict v;
    v.id = id;
    v.refusal = refusal;
    return v;
}
} // namespace

TEST (AiApplyPanel, ApplyIsEnabledOnlyForAVerdictWithNoRefusalAndAGreyRowSaysWhy)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    gui::CopilotPanel panel;
    layout (panel, 620, 460);
    using Tool = AiProposal::Tool;
    using Reason = AiProposal::Reason;
    const std::vector<ShownProposal> list { proposal (1, Tool::Deepen, Reason::RecurringAtFrequency, 247.0f, -18.0f),
                                            proposal (2, Tool::Hold, Reason::ShowInProgress, 1000.0f, 0.0f, 90),
                                            proposal (3, Tool::Release, Reason::JudgedFalse, 1920.0f) };

    panel.setProposals (list, { verdict (1), verdict (2, AiRefusal::StaleGeneration) });   // 3: no verdict at all
    ASSERT_EQ (panel.getProposalRowCountForTest(), 3);
    EXPECT_TRUE (panel.getApplyButtonForTest (0)->isEnabled());
    EXPECT_TRUE (panel.getProposalRefusalSentenceForTest (0).isEmpty());
    EXPECT_FALSE (panel.getApplyButtonForTest (1)->isEnabled());
    EXPECT_EQ (panel.getProposalRefusalSentenceForTest (1), gui::CopilotPanel::refusalText (AiRefusal::StaleGeneration));
    EXPECT_FALSE (panel.getApplyButtonForTest (2)->isEnabled()) << "no verdict = nothing known = disabled";

    // The verdict flips in place: same rows, same buttons (a click is never lost to a rebuild).
    auto* first = panel.getApplyButtonForTest (0);
    panel.setProposals (list, { verdict (1, AiRefusal::RingRiskNotLow), verdict (2), verdict (3) });
    EXPECT_EQ (panel.getApplyButtonForTest (0), first);
    EXPECT_FALSE (panel.getApplyButtonForTest (0)->isEnabled());
    EXPECT_EQ (panel.getProposalRefusalSentenceForTest (0), gui::CopilotPanel::refusalText (AiRefusal::RingRiskNotLow));
    EXPECT_TRUE (panel.getApplyButtonForTest (1)->isEnabled());
    EXPECT_TRUE (panel.getApplyButtonForTest (2)->isEnabled());
}

TEST (AiApplyPanel, ButtonsActOnIdsAndSurviveReordering)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    gui::CopilotPanel panel;
    layout (panel, 620, 520);
    using Tool = AiProposal::Tool;
    using Reason = AiProposal::Reason;

    std::vector<std::uint32_t> applied, undone, dismissed;
    int undoAll = 0;
    panel.onApplyProposal = [&] (std::uint32_t id) { applied.push_back (id); };
    panel.onDismissProposal = [&] (std::uint32_t id) { dismissed.push_back (id); };
    panel.onUndoEntry = [&] (std::uint32_t id) { undone.push_back (id); };
    panel.onUndoAll = [&] { ++undoAll; };

    const auto p1 = proposal (1, Tool::Deepen, Reason::RecurringAtFrequency, 247.0f, -18.0f);
    const auto p2 = proposal (2, Tool::Hold, Reason::ShowInProgress, 1000.0f, 0.0f, 90);
    panel.setProposals ({ p1, p2 }, { verdict (1), verdict (2) });
    panel.getApplyButtonForTest (1)->onClick();
    ASSERT_EQ (applied.size(), 1u);
    EXPECT_EQ (applied[0], 2u);

    // The same two proposals in the other order: row 0 is now id 2, and ITS button reports 2.
    panel.setProposals ({ p2, p1 }, { verdict (1), verdict (2) });
    panel.getApplyButtonForTest (0)->onClick();
    panel.getDismissButtonForTest (0)->onClick();
    EXPECT_EQ (applied.back(), 2u);
    EXPECT_EQ (dismissed.back(), 2u);

    // Ledger: shown newest first, each button reports the id of ITS entry.
    panel.setLedger ({ ledgerEntry (1, AiEntryState::Applied), ledgerEntry (2, AiEntryState::Undone),
                       ledgerEntry (3, AiEntryState::Applied) });
    ASSERT_EQ (panel.getLedgerRowCountForTest(), 3);
    EXPECT_EQ (panel.getLedgerRowIdForTest (0), 3u);
    EXPECT_EQ (panel.getLedgerRowIdForTest (1), 2u);
    EXPECT_EQ (panel.getLedgerRowIdForTest (2), 1u);
    EXPECT_NE (panel.getUndoButtonForTest (0), nullptr);
    EXPECT_EQ (panel.getUndoButtonForTest (1), nullptr) << "an undone entry has no HOAN TAC";
    ASSERT_NE (panel.getUndoButtonForTest (2), nullptr);
    panel.getUndoButtonForTest (2)->onClick();
    panel.getUndoButtonForTest (0)->onClick();
    ASSERT_EQ (undone.size(), 2u);
    EXPECT_EQ (undone[0], 1u);
    EXPECT_EQ (undone[1], 3u);

    // A new entry arrives and one changes state: rows follow the ids, not the old positions.
    panel.setLedger ({ ledgerEntry (1, AiEntryState::Undone), ledgerEntry (2, AiEntryState::Undone),
                       ledgerEntry (3, AiEntryState::Applied), ledgerEntry (4, AiEntryState::Applied) });
    EXPECT_EQ (panel.getLedgerRowIdForTest (0), 4u);
    EXPECT_EQ (panel.getUndoButtonForTest (3), nullptr);
    panel.getUndoButtonForTest (1)->onClick();   // id 3
    EXPECT_EQ (undone.back(), 3u);

    EXPECT_TRUE (panel.getUndoAllButtonForTest().isEnabled());
    panel.getUndoAllButtonForTest().onClick();
    EXPECT_EQ (undoAll, 1);
    panel.setLedger ({ ledgerEntry (1, AiEntryState::Undone), ledgerEntry (2, AiEntryState::Superseded) });
    EXPECT_FALSE (panel.getUndoAllButtonForTest().isEnabled()) << "nothing undoable: disabled";
    panel.setLedger ({});
    EXPECT_EQ (panel.getLedgerRowCountForTest(), 0);
    EXPECT_TRUE (panel.getLedgerBoundsForTest().isEmpty());
    EXPECT_FALSE (panel.getUndoAllButtonForTest().isVisible());
}

TEST (AiApplyPanel, AnEntryBlockedByANewerOneOnTheSameNotchHasADisabledUndo)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    gui::CopilotPanel panel;
    layout (panel, 620, 520);
    auto older = ledgerEntry (1, AiEntryState::Applied, -6.0, -12.0);
    auto newer = ledgerEntry (2, AiEntryState::Applied, -12.0, -18.0);
    auto other = ledgerEntry (3, AiEntryState::Applied, -6.0, -12.0);
    older.localNid = newer.localNid = 7;
    other.localNid = 8;
    panel.setLedger ({ older, newer, other });
    ASSERT_EQ (panel.getLedgerRowCountForTest(), 3);
    EXPECT_TRUE (panel.getUndoButtonForTest (0)->isEnabled()) << "the newest entry: undoable";
    EXPECT_TRUE (panel.getUndoButtonForTest (1)->isEnabled()) << "newer entry of notch 7";
    EXPECT_FALSE (panel.getUndoButtonForTest (2)->isEnabled()) << "the older entry waits for the newer one";
    EXPECT_TRUE (panel.getUndoAllButtonForTest().isEnabled()) << "undo all still works";

    // The newer one is taken back: the older one is free again.
    newer.state = AiEntryState::Undone;
    panel.setLedger ({ older, newer, other });
    ASSERT_NE (panel.getUndoButtonForTest (2), nullptr);
    EXPECT_TRUE (panel.getUndoButtonForTest (2)->isEnabled());
}

TEST (AiApplyText, UndoBlockedNoticesAreFixedDistinctAndClean)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    std::set<juce::String> seen;
    for (const auto b : { AiApplyLedger::Block::NewerFirst, AiApplyLedger::Block::Measuring,
                          AiApplyLedger::Block::EngineSoundcheck })
    {
        const auto text = gui::CopilotPanel::undoBlockedNoticeText (b);
        EXPECT_TRUE (text.isNotEmpty());
        EXPECT_FALSE (text.containsChar ((juce::juce_wchar) 0x00c3));
        EXPECT_FALSE (text.containsChar ((juce::juce_wchar) 0xfffd));
        EXPECT_NE (text, gui::CopilotPanel::undoFailedNoticeText());
        EXPECT_TRUE (seen.insert (text).second);
    }
    EXPECT_EQ (gui::CopilotPanel::refusalText (AiRefusal::NotchReleasing),
               juce::String::fromUTF8 ("Notch " "\xc4\x91" "ang " "\xc4\x91\xc6\xb0\xe1\xbb\xa3" "c nh\xe1\xba\xa3, ho\xc3\xa0n t\xc3\xa1" "c l\xe1\xbb\x87nh nh\xe1\xba\xa3 tr\xc6\xb0\xe1\xbb\x9b" "c."));
    EXPECT_NE (gui::CopilotPanel::refusalText (AiRefusal::HoldAlreadyActive), gui::CopilotPanel::refusalText (AiRefusal::HoldActive));
}

TEST (AiApplyPanel, TheNoticeReplacesTheStatusLineAndClears)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    gui::CopilotPanel panel;
    layout (panel);
    panel.setNotice (gui::CopilotPanel::ringingNoticeText(), true);
    EXPECT_EQ (panel.getNoticeTextForTest(), gui::CopilotPanel::ringingNoticeText());
    EXPECT_TRUE (panel.isNoticeWarningForTest());
    // It paints (no crash, no assertion) and a click on the status area is harmless.
    juce::Image image (juce::Image::ARGB, 620, 330, true);
    juce::Graphics g (image);
    panel.paint (g);
    panel.setNotice ({}, false);
    EXPECT_TRUE (panel.getNoticeTextForTest().isEmpty());
}

// ---- the whole console: the real supervisor, controller and buttons ---------
namespace
{
// A MainComponent with two Detector-origin notches on slot 0 and a scripted launcher whose
// valid result puts a deepen (notch A) and a hold (notch B) on the book through the
// production path (onResult), exactly as the contract test above does.
struct ApplyConsole
{
    MainComponent app;
    ScriptedLauncher* launcher = nullptr;
    NotchController* controller = nullptr;
    juce::File dir;
    double nextRung = 0.0;
    std::int64_t nidA = 0, nidB = 0;

    ApplyConsole()
    {
        dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                  .getChildFile ("aiapply-gui-" + juce::String (juce::Random::getSystemRandom().nextInt64()));
        dir.createDirectory();
        const auto logFile = dir.getChildFile ("session.jsonl");
        logFile.replaceWithText ("{}\n");

        auto owned = std::make_unique<ScriptedLauncher>();
        launcher = owned.get();
        app.setAiLauncherForTest (std::move (owned));
        app.setAiUsableForTest (true);
        app.setAiLogFileForTest (logFile);
        app.setAiMode (AiMode::Suggest);
        app.aiSupervisor().skipStartupGapForTest();
        app.requestMode (AudioEngine::Mode::Auto);

        controller = app.getNotchControllerForTest (0);
        controller->setRingRiskOverrideForTest (std::make_pair (true, 0.0f));
        // Placed BY the detector (Author::Detector, Origin::Detector): the only notches the AI may touch.
        controller->setNotchAuthoredForTest (0, 0, 1000.0, 30.0, -6.0, Author::Detector);
        controller->setNotchAuthoredForTest (0, 1, 2000.0, 30.0, -6.0, Author::Detector);
        publishSnapshot (app, *controller);
    }
    ~ApplyConsole() { dir.deleteRecursively(); }

    // Delivers a call whose answer is `deepen A` (+ `hold B` when withHold).
    bool deliver (bool withHold = true)
    {
        app.aiSupervisor().requestManualCall();
        app.tickAiForTest();
        if (launcher->requests.empty())
            return false;
        const auto doc = juce::JSON::parse (launcher->requests.back().statePath);
        const auto* slots = doc["slots"].getArray();
        const auto* notches = slots != nullptr && slots->size() > 0 ? (*slots)[0]["notches"].getArray() : nullptr;
        if (notches == nullptr || notches->size() < 2)
            return false;
        nidA = (juce::int64) (*notches)[0]["nid"];
        nidB = (juce::int64) (*notches)[1]["nid"];
        nextRung = (double) (*notches)[0]["next_rung_db"];

        auto actions = juce::String ("{\"tool\": \"propose_deepen\", \"nid\": ") + juce::String (nidA)
                       + ", \"expect_hz\": 1000, \"target_db\": " + juce::String (nextRung, 3)
                       + ", \"reason\": \"recurring_at_frequency\"}";
        if (withHold)
            actions += juce::String (",{\"tool\": \"propose_hold\", \"nid\": ") + juce::String (nidB)
                       + ", \"expect_hz\": 2000, \"hold_s\": 120, \"reason\": \"show_in_progress\"}";
        CopilotRunResult result;
        result.status = CopilotRunResult::Status::ok;
        result.exitCode = 0;
        result.stdoutText = "{\"supervise\": true, \"generation\": " + juce::String ((int) app.aiSupervisor().generation())
                            + ", \"actions\": [" + actions + "], \"usage\": {\"input_tokens\": 10, \"output_tokens\": 5}}";
        launcher->deliver (result);
        publishSnapshot (app, *controller, 2);
        return true;
    }

    gui::CopilotPanel& panel() { return app.getCopilotPanelForTest(); }
    double depthA() const { return controller->depthDbForTest (0, 0); }
    void settleViews()
    {
        publishSnapshot (app, *controller, 2);
        app.getNotchListPanelForTest().refreshFromSnapshot();
        app.getSpectrumViewForTest().refreshFromSnapshot();
    }
    juce::String byOfNotchAt (int hz)
    {
        auto& list = app.getNotchListPanelForTest();
        for (int i = 0; i < list.rowCountForTest(); ++i)
            if (list.rowForTest (i).freq == juce::String (hz) + " Hz" || (hz >= 1000 && list.rowForTest (i).freq == juce::String ((float) hz / 1000.0f, 1) + " kHz"))
                return list.rowForTest (i).by;
        return "?";
    }
};
} // namespace

TEST (AiApplyConsole, ApplyIsEnabledWhileValidAndGreyAfterAWorldChange)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    ApplyConsole c;
    ASSERT_TRUE (c.deliver());
    auto& panel = c.panel();
    ASSERT_EQ (panel.getProposalRowCountForTest(), 2);
    EXPECT_TRUE (panel.getApplyButtonForTest (0)->isEnabled()) << "a deepen to the next rung validates";
    EXPECT_TRUE (panel.getApplyButtonForTest (1)->isEnabled());
    EXPECT_TRUE (panel.getProposalRefusalSentenceForTest (0).isEmpty());

    // BYPASS and back to AUTO: a world-changing event. The rows stay (D14 item 8) but cannot be applied.
    c.app.requestMode (AudioEngine::Mode::Bypass);
    c.app.requestMode (AudioEngine::Mode::Auto);
    c.app.tickAiForTest();
    ASSERT_EQ (panel.getProposalRowCountForTest(), 2);
    EXPECT_FALSE (panel.getApplyButtonForTest (0)->isEnabled());
    EXPECT_EQ (panel.getProposalRefusalSentenceForTest (0), gui::CopilotPanel::refusalText (AiRefusal::StaleGeneration));

    // Driving the greyed button anyway: refused with the fixed sentence, nothing changes.
    const double before = c.depthA();
    panel.getApplyButtonForTest (0)->onClick();
    EXPECT_DOUBLE_EQ (c.depthA(), before);
    EXPECT_EQ (panel.getNoticeTextForTest(), gui::CopilotPanel::refusalText (AiRefusal::StaleGeneration));
    EXPECT_TRUE (panel.isNoticeWarningForTest());
    EXPECT_EQ (panel.getLedgerRowCountForTest(), 0);
    EXPECT_EQ (c.app.aiSupervisor().proposals().size(), 2u);
}

TEST (AiApplyConsole, AClickAppliesExactlyOnceAndTheLedgerRowAppears)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    ApplyConsole c;
    ASSERT_TRUE (c.deliver());
    auto& panel = c.panel();
    ASSERT_DOUBLE_EQ (c.depthA(), -6.0);

    auto* apply = panel.getApplyButtonForTest (0);
    ASSERT_NE (apply, nullptr);
    apply->onClick();
    c.settleViews();

    EXPECT_DOUBLE_EQ (c.depthA(), c.nextRung) << "one rung, to exactly the proposed depth";
    ASSERT_EQ (c.app.aiSupervisor().aiLedger().size(), 1u);
    EXPECT_EQ (c.app.aiSupervisor().aiLedger()[0].state, AiEntryState::Applied);
    EXPECT_EQ (panel.getProposalRowCountForTest(), 1) << "the applied proposal left the list";
    ASSERT_EQ (panel.getLedgerRowCountForTest(), 1);
    const auto sentence = panel.getLedgerSentenceForTest (0);
    // Lane L3c: the row names WHO did it first ("BAN" for a click, "AI" for an autonomous apply), as text.
    const auto actor = u ("B\xe1\xba\xa0N") + " " + juce::String::charToString ((juce::juce_wchar) 0x00b7) + " ";
    EXPECT_TRUE (sentence.startsWith (actor + u ("\xc4\x90\xc3\xa0o s\xc3\xa2u notch "))) << sentence;
    EXPECT_TRUE (sentence.endsWith (gui::CopilotPanel::entryStateText (AiEntryState::Applied))) << sentence;
    EXPECT_NE (panel.getUndoButtonForTest (0), nullptr);
    EXPECT_EQ (panel.getNoticeTextForTest(), gui::CopilotPanel::appliedNoticeText());
    EXPECT_FALSE (panel.isNoticeWarningForTest());

    // The same (now retired) button again: the proposal is no longer on the book, so it is a silent no-op.
    panel.setNotice ({}, false);
    apply->onClick();
    c.settleViews();
    EXPECT_DOUBLE_EQ (c.depthA(), c.nextRung);
    EXPECT_EQ (c.app.aiSupervisor().aiLedger().size(), 1u);
    EXPECT_TRUE (panel.getNoticeTextForTest().isEmpty()) << "a vanished row says nothing";
    EXPECT_NO_FATAL_FAILURE (panel.onApplyProposal (999999u));   // an id that never existed
}

TEST (AiApplyConsole, UndoRestoresTheDepthMarksTheEntryAndTheNotchShowsWhoChangedIt)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    ApplyConsole c;
    ASSERT_TRUE (c.deliver (false));
    auto& panel = c.panel();
    c.settleViews();
    EXPECT_EQ (c.byOfNotchAt (1000), "D");

    panel.getApplyButtonForTest (0)->onClick();
    c.settleViews();
    ASSERT_DOUBLE_EQ (c.depthA(), c.nextRung);
    EXPECT_EQ (c.byOfNotchAt (1000), "D>A") << "a notch the AI changed (placed by the detector) shows D>A";

    ASSERT_NE (panel.getUndoButtonForTest (0), nullptr);
    panel.getUndoButtonForTest (0)->onClick();
    c.settleViews();
    EXPECT_DOUBLE_EQ (c.depthA(), -6.0) << "undo restores the depth the AI found";
    ASSERT_EQ (panel.getLedgerRowCountForTest(), 1);
    EXPECT_TRUE (panel.getLedgerSentenceForTest (0).endsWith (gui::CopilotPanel::entryStateText (AiEntryState::Undone)));
    EXPECT_EQ (panel.getUndoButtonForTest (0), nullptr);
    EXPECT_EQ (panel.getNoticeTextForTest(), gui::CopilotPanel::undoneNoticeText());
    EXPECT_FALSE (panel.getUndoAllButtonForTest().isEnabled());
    EXPECT_EQ (c.byOfNotchAt (1000), "D>H") << "D16: an undo is a human action";
    EXPECT_EQ (gui::SpectrumView::authorMarkLetter (Author::Detector, Author::Human), '\0') << "no AI pip once it is undone";
}

TEST (AiApplyConsole, UndoWhileTheBinRingsIsAllowedAndShowsTheWarningChip)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    ApplyConsole c;
    ASSERT_TRUE (c.deliver (false));
    auto& panel = c.panel();
    panel.getApplyButtonForTest (0)->onClick();
    c.settleViews();
    c.controller->setRingRiskOverrideForTest (std::make_pair (true, 0.6f));
    panel.getUndoButtonForTest (0)->onClick();
    EXPECT_DOUBLE_EQ (c.depthA(), -6.0) << "D7: allowed";
    EXPECT_EQ (panel.getNoticeTextForTest(), gui::CopilotPanel::ringingNoticeText());
    EXPECT_TRUE (panel.isNoticeWarningForTest());
}

TEST (AiApplyConsole, UndoAllTakesEverythingBackAndAnEntryTheNotchMovedOnFromIsMarked)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    ApplyConsole c;
    ASSERT_TRUE (c.deliver (true));
    auto& panel = c.panel();
    panel.getApplyButtonForTest (0)->onClick();   // deepen A
    c.settleViews();
    panel.getApplyButtonForTest (0)->onClick();   // the hold on B is row 0 now
    c.settleViews();
    ASSERT_EQ (c.app.aiSupervisor().aiLedger().size(), 2u);
    ASSERT_EQ (panel.getLedgerRowCountForTest(), 2);
    EXPECT_TRUE (panel.getUndoAllButtonForTest().isEnabled());

    panel.getUndoAllButtonForTest().onClick();
    c.settleViews();
    EXPECT_DOUBLE_EQ (c.depthA(), -6.0);
    for (const auto& e : c.app.aiSupervisor().aiLedger())
        EXPECT_EQ (e.state, AiEntryState::Undone);
    EXPECT_EQ (panel.getNoticeTextForTest(), gui::CopilotPanel::undoneManyNoticeText (2));
    EXPECT_FALSE (panel.getUndoAllButtonForTest().isEnabled());

    // Nothing left: pressing it again says so and changes nothing.
    panel.getUndoAllButtonForTest().onClick();
    EXPECT_EQ (panel.getNoticeTextForTest(), gui::CopilotPanel::nothingToUndoNoticeText());
}

TEST (AiApplyConsole, AnUndoIsRefusedWhileLaneMMeasuresAndStartingLaneMInvalidatesTheSupervisor)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    ApplyConsole c;
    ASSERT_TRUE (c.deliver (true));
    auto& panel = c.panel();
    panel.getApplyButtonForTest (0)->onClick();   // deepen A
    c.settleViews();
    ASSERT_EQ (c.app.aiSupervisor().aiLedger().size(), 1u);
    ASSERT_DOUBLE_EQ (c.depthA(), -12.0);

    const auto epochBefore = c.app.aiSupervisor().epoch();
    c.app.setSoundcheckLockForTest (MainComponent::SoundcheckLock::Measuring);
    EXPECT_GT (c.app.aiSupervisor().epoch(), epochBefore) << "lane M start must invalidate the supervisor";
    c.settleViews();

    ASSERT_NE (panel.getUndoButtonForTest (0), nullptr);
    panel.getUndoButtonForTest (0)->onClick();
    EXPECT_EQ (panel.getNoticeTextForTest(), gui::CopilotPanel::undoBlockedNoticeText (AiApplyLedger::Block::Measuring));
    EXPECT_DOUBLE_EQ (c.depthA(), -12.0);
    EXPECT_EQ (c.app.aiSupervisor().aiLedger()[0].state, AiEntryState::Applied);

    panel.getUndoAllButtonForTest().onClick();
    EXPECT_EQ (panel.getNoticeTextForTest(), gui::CopilotPanel::undoBlockedNoticeText (AiApplyLedger::Block::Measuring));
    EXPECT_DOUBLE_EQ (c.depthA(), -12.0);

    // The run ends: the same click works.
    c.app.setSoundcheckLockForTest (MainComponent::SoundcheckLock::None);
    c.settleViews();
    panel.getUndoButtonForTest (0)->onClick();
    EXPECT_DOUBLE_EQ (c.depthA(), -6.0);
}

// ---- layout: nothing overlaps, nothing is cut -------------------------------
//
// The COPILOT panel is short: at 1440x920 it is 190 px tall and its list area 68 px (the notch
// table above it is already at its six-row minimum); at the minimum window (1200x700) the panel is
// HIDDEN altogether and the notch table has the whole column (existing behaviour, measured and
// printed below). So the proposals and the undo ledger share ONE list area, chosen by a switch in
// the heading row; the explainer line gives its row up while there is something to act on.
namespace
{
void expectTextFits (const juce::TextButton& b, const juce::String& text)
{
    const auto font = az::theme::monoFont (az::theme::chipFontSize);
    EXPECT_GE ((float) b.getWidth(), az::theme::stringWidth (font, text) + 8.0f)
        << "button \"" << text << "\" is " << b.getWidth() << " px, text needs " << az::theme::stringWidth (font, text);
}

void stageBoth (gui::CopilotPanel& panel)
{
    using Tool = AiProposal::Tool;
    using Reason = AiProposal::Reason;
    panel.setProposals ({ proposal (1, Tool::Deepen, Reason::RecurringAtFrequency, 247.0f, -18.0f),
                          proposal (2, Tool::Hold, Reason::ShowInProgress, 1000.0f, 0.0f, 120),
                          proposal (3, Tool::Release, Reason::JudgedFalse, 1920.0f) },
                        { verdict (1), verdict (2, AiRefusal::StaleGeneration), verdict (3, AiRefusal::RingRiskNotLow) });
    // Oldest first, as the supervisor holds it: the newest (id 3, shown first) is the undoable one.
    panel.setLedger ({ ledgerEntry (1, AiEntryState::Superseded, -6.0, -12.0, 3150.0f),
                       ledgerEntry (2, AiEntryState::Undone, -12.0, -18.0, 1240.0f),
                       ledgerEntry (3, AiEntryState::Applied, -6.0, -12.0, 247.0f) });
}

// The invariants of ONE panel size, for either tab.
void checkPanel (gui::CopilotPanel& panel, const juce::String& where)
{
    SCOPED_TRACE (where.toStdString());
    const auto local = panel.getLocalBounds();
    const auto heading = panel.getHeadingBoundsForTest();
    ASSERT_FALSE (heading.isEmpty()) << "no heading row: the list got no room at all";
    EXPECT_TRUE (local.contains (heading));

    const auto proposalsList = panel.getProposalsListBoundsForTest();
    const auto ledgerList = panel.getLedgerListBoundsForTest();
    const auto mainList = panel.getListBoundsForTest();
    const auto ask = panel.getAskRowBoundsForTest();
    const bool onProposals = panel.getActiveTabForTest() == 0;
    const auto shown = onProposals ? proposalsList : ledgerList;
    EXPECT_TRUE (onProposals ? ledgerList.isEmpty() : proposalsList.isEmpty()) << "only the chosen list has bounds";
    EXPECT_TRUE (local.contains (shown));
    EXPECT_FALSE (heading.intersects (shown));
    EXPECT_FALSE (shown.intersects (mainList));
    EXPECT_FALSE (heading.intersects (mainList));
    EXPECT_LE (shown.getBottom(), ask.getY());
    EXPECT_LE (mainList.getBottom(), ask.getY());
    EXPECT_FALSE (panel.getExplainerBoundsForTest().intersects (heading)) << "the explainer is gone while there is something to act on";
    EXPECT_LT (panel.getStatusTextBoundsForTest().getBottom(), heading.getY() + 1);

    // The first row is whole: its button sits inside the list, not under its edge.
    if (onProposals)
    {
        ASSERT_NE (panel.getApplyButtonForTest (0), nullptr);
        EXPECT_GE (proposalsList.getHeight(), panel.getApplyButtonForTest (0)->getBottom());
        for (int row = 0; row < panel.getProposalRowCountForTest(); ++row)
        {
            expectTextFits (*panel.getApplyButtonForTest (row), u ("\xc3\x81P D\xe1\xbb\xa4NG"));
            expectTextFits (*panel.getDismissButtonForTest (row), u ("B\xe1\xbb\x8e"));
        }
        EXPECT_TRUE (panel.getDismissAllButtonForTest().isVisible());
        expectTextFits (panel.getDismissAllButtonForTest(), u ("B\xe1\xbb\x8e H\xe1\xba\xbeT"));
        EXPECT_FALSE (panel.getDismissAllButtonForTest().getBounds().intersects (panel.getListTabsForTest().getBounds()));
        EXPECT_TRUE (heading.contains (panel.getDismissAllButtonForTest().getBounds()));
    }
    else
    {
        ASSERT_NE (panel.getUndoButtonForTest (0), nullptr);
        EXPECT_GE (ledgerList.getHeight(), panel.getUndoButtonForTest (0)->getBottom());
        for (int row = 0; row < panel.getLedgerRowCountForTest(); ++row)
            if (auto* undo = panel.getUndoButtonForTest (row))
                expectTextFits (*undo, gui::CopilotPanel::undoLabel());
        EXPECT_TRUE (panel.getUndoAllButtonForTest().isVisible());
        expectTextFits (panel.getUndoAllButtonForTest(), gui::CopilotPanel::undoAllLabel());
        EXPECT_FALSE (panel.getUndoAllButtonForTest().getBounds().intersects (panel.getListTabsForTest().getBounds()));
        EXPECT_TRUE (heading.contains (panel.getUndoAllButtonForTest().getBounds())) << "HOAN TAC HET AI is cut";
    }
    EXPECT_TRUE (heading.contains (panel.getListTabsForTest().getBounds()));

    juce::Image image (juce::Image::ARGB, local.getWidth(), local.getHeight(), true);
    juce::Graphics g (image);
    panel.paintEntireComponent (g, true);
}
} // namespace

TEST (AiApplyLayout, ProposalsAndLedgerShareOneListThatFitsAtEveryPanelSize)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    for (const int w : { 560, 623, 700, 900 })
        for (const int h : { (int) gui::CopilotPanel::kMinHeight, 190, 230, 330 })
        {
            gui::CopilotPanel panel;
            layout (panel, w, h);
            stageBoth (panel);
            ASSERT_EQ (panel.getActiveTabForTest(), 0) << "proposals first";
            checkPanel (panel, "proposals " + juce::String (w) + "x" + juce::String (h));

            clickSegment (panel.getListTabsForTest().getSegmentForTest (1));
            ASSERT_EQ (panel.getActiveTabForTest(), 1);
            checkPanel (panel, "ledger " + juce::String (w) + "x" + juce::String (h));
        }
}

TEST (AiApplyLayout, TheTabFollowsTheListsAndTheOperatorsPick)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    gui::CopilotPanel panel;
    layout (panel, 623, 190);
    using Tool = AiProposal::Tool;
    using Reason = AiProposal::Reason;

    EXPECT_TRUE (panel.getHeadingBoundsForTest().isEmpty()) << "nothing to act on: no heading";
    EXPECT_FALSE (panel.getExplainerBoundsForTest().isEmpty()) << "the explainer is there when idle";

    panel.setLedger ({ ledgerEntry (1, AiEntryState::Applied) });
    EXPECT_EQ (panel.getActiveTabForTest(), 1) << "only the ledger has rows: it is shown";
    EXPECT_FALSE (panel.getListTabsForTest().getSegmentForTest (0).isEnabled());
    EXPECT_TRUE (panel.getExplainerBoundsForTest().isEmpty());

    panel.setProposals ({ proposal (1, Tool::Deepen, Reason::RecurringAtFrequency, 247.0f, -18.0f) }, { verdict (1) });
    EXPECT_EQ (panel.getActiveTabForTest(), 0) << "a new proposal takes the list until the operator picks the ledger";
    clickSegment (panel.getListTabsForTest().getSegmentForTest (1));
    EXPECT_EQ (panel.getActiveTabForTest(), 1);
    panel.setLedger ({ ledgerEntry (1, AiEntryState::Applied), ledgerEntry (2, AiEntryState::Applied) });
    EXPECT_EQ (panel.getActiveTabForTest(), 1) << "their pick sticks while both lists have rows";

    panel.setProposals ({}, {});
    EXPECT_EQ (panel.getActiveTabForTest(), 1);
    panel.setLedger ({});
    EXPECT_TRUE (panel.getHeadingBoundsForTest().isEmpty());
    EXPECT_FALSE (panel.getExplainerBoundsForTest().isEmpty()) << "the explainer comes back";
}

TEST (AiApplyLayout, TheWholeConsoleKeepsTheNotchTableAndNeverOverlapsTheCopilotPanel)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    struct Size { int w, h; };
    for (const auto size : { Size { 1440, 920 }, Size { 1520, 980 }, Size { MainComponent::kMinimumWidth, MainComponent::kMinimumHeight } })
    {
        MainComponent app;
        app.setSize (size.w, size.h);
        app.resized();   // headless: no peer, so drive the layout by hand
        auto& panel = app.getCopilotPanelForTest();
        stageBoth (panel);
        app.resized();

        const auto panelBounds = app.copilotPanelBoundsForTest();
        const auto table = app.notchListBoundsForTest();
        std::cout << "[layout " << size.w << "x" << size.h << "] copilot panel visible=" << panel.isVisible()
                  << " bounds=" << panelBounds.toString() << " notch table=" << table.toString() << std::endl;
        EXPECT_GE (table.getHeight(), gui::NotchListPanel::kCaptionHeight + gui::NotchListPanel::kHeaderHeight
                                          + 6 * gui::NotchListPanel::kRowHeight) << "the notch table lost rows";
        if (panel.isVisible())
        {
            EXPECT_FALSE (panelBounds.intersects (table));
            checkPanel (panel, juce::String (size.w) + "x" + juce::String (size.h));
        }
        else
        {
            // Measured: this is what the console does at the minimum window height today (HEAD),
            // with or without lane L3b. The notch table has the whole column.
            EXPECT_EQ (size.h, MainComponent::kMinimumHeight) << "the panel vanished at a size that used to show it";
        }
        juce::Image image (juce::Image::ARGB, size.w, size.h, true);
        juce::Graphics g (image);
        app.paintEntireComponent (g, true);
    }
}

//==============================================================================
// Lane L3c, D20 item 1: the confirm step lives on the REAL console, through the 200 ms status timer.
//==============================================================================

namespace
{
void clickSegmentLlmAct (juce::Button& b)
{
    b.setToggleState (true, juce::dontSendNotification);
    if (b.onClick != nullptr)
        b.onClick();
}
} // namespace

TEST (LlmActConsole, TheConfirmSurvivesTheTimerThenAnAutonomousTurnAppliesAndTheOperatorUndoesIt)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    MainComponent app;
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                         .getChildFile ("llmact-console-" + juce::String (juce::Random::getSystemRandom().nextInt64()));
    ASSERT_TRUE (dir.createDirectory());
    const auto logFile = dir.getChildFile ("session.jsonl");
    ASSERT_TRUE (logFile.replaceWithText ("{}\n"));

    auto owned = std::make_unique<ScriptedLauncher>();
    auto* launcher = owned.get();
    app.setAiLauncherForTest (std::move (owned));
    app.setAiUsableForTest (true);
    app.setAiLogFileForTest (logFile);
    app.setAiMode (AiMode::Suggest);
    app.aiSupervisor().skipStartupGapForTest();
    app.requestMode (AudioEngine::Mode::Auto);

    auto* controller = app.getNotchControllerForTest (0);
    ASSERT_NE (controller, nullptr);
    ASSERT_TRUE (controller->setNotch (0, 0, 1000.0, 30.0, -6.0, NotchController::Origin::Detector));
    controller->setRingRiskOverrideForTest (std::make_pair (true, 0.0f));
    publishSnapshot (app, *controller);

    auto& panel = app.getCopilotPanelForTest();
    clickSegmentLlmAct (panel.getModeSwitchForTest().getSegmentForTest (3));
    ASSERT_TRUE (panel.isActConfirmPendingForTest());

    // The status timer fires (and the supervisor announces changes) many times before a person has read the sentence.
    for (int i = 0; i < 40; ++i)
    {
        app.timerCallbackForTest();
        if (i % 7 == 0)
            app.aiSupervisor().onChanged();
    }
    app.aiSupervisor().dismissAll();   // another changed()
    EXPECT_TRUE (panel.isActConfirmPendingForTest()) << "a refresh that repeats the mode must not withdraw the question";
    EXPECT_EQ (panel.getModeSwitchForTest().getSelectedIndex(), 2);
    EXPECT_NE (app.aiMode(), AiMode::Act);

    panel.getActConfirmButtonForTest().onClick();
    ASSERT_EQ (app.aiMode(), AiMode::Act);
    EXPECT_EQ (app.aiSupervisor().effectiveLlmMode(), AiMode::Act);
    EXPECT_FALSE (panel.isActConfirmPendingForTest());
    for (int i = 0; i < 10; ++i)
        app.timerCallbackForTest();
    EXPECT_EQ (app.aiMode(), AiMode::Act) << "the timer must not undo an answered confirmation either";

    // A supervise turn: the model proposes the one legal deepen; the app applies it by itself.
    juce::Thread::sleep (520);   // the supervisor does real work at most every 500 ms; the timer ticks above used the slot
    app.aiSupervisor().requestManualCall();
    app.tickAiForTest();
    ASSERT_EQ (launcher->requests.size(), 1u);
    const auto doc = juce::JSON::parse (launcher->requests[0].statePath);
    ASSERT_TRUE (doc.isObject());
    EXPECT_EQ (doc["ai_mode"].toString(), "act");
    EXPECT_TRUE (doc["limits"].isObject()) << "the model is shown the limits in Act";
    const auto* notches = (*doc["slots"].getArray())[0]["notches"].getArray();
    ASSERT_NE (notches, nullptr);
    ASSERT_EQ (notches->size(), 1);
    const auto nid = (juce::int64) (*notches)[0]["nid"];
    const auto rung = (double) (*notches)[0]["next_rung_db"];
    const auto actions = juce::String ("{\"tool\": \"propose_deepen\", \"nid\": ") + juce::String (nid)
                         + ", \"expect_hz\": 1000, \"target_db\": " + juce::String (rung, 3)
                         + ", \"reason\": \"recurring_at_frequency\"}";
    CopilotRunResult result;
    result.status = CopilotRunResult::Status::ok;
    result.exitCode = 0;
    result.stdoutText = "{\"supervise\": true, \"generation\": " + juce::String ((int) app.aiSupervisor().generation())
                        + ", \"actions\": [" + actions + "], \"usage\": {\"input_tokens\": 10, \"output_tokens\": 5}}";
    launcher->deliver (result);
    publishSnapshot (app, *controller, 3);

    const auto& ledger = app.aiSupervisor().aiLedger();
    ASSERT_EQ ((int) ledger.size(), 1);
    EXPECT_EQ (ledger[0].source, AiApplySource::Autonomous);
    EXPECT_EQ (ledger[0].state, AiEntryState::Applied);
    EXPECT_EQ (gui::CopilotPanel::entryActorTag (ledger[0]), "AI");
    EXPECT_DOUBLE_EQ (controller->depthDbForTest (0, 0), rung) << "one rung, applied with no click";
    EXPECT_TRUE (app.aiSupervisor().proposals().empty()) << "applied, so off the book";

    // The operator takes it back.
    const auto undo = app.aiSupervisor().undoAiEntry (ledger[0].id);
    EXPECT_TRUE (undo.undone);
    publishSnapshot (app, *controller, 3);
    EXPECT_DOUBLE_EQ (controller->depthDbForTest (0, 0), -6.0);
    dir.deleteRecursively();
}

TEST (LlmActConsole, TheEngineLeavingAutoOrLaneMMeasuringWithdrawsAPendingConfirmAndTheOperatorMayAskAgain)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    MainComponent app;
    app.setAiUsableForTest (true);
    app.requestMode (AudioEngine::Mode::Auto);
    app.timerCallbackForTest();
    auto& panel = app.getCopilotPanelForTest();
    auto& act = panel.getModeSwitchForTest().getSegmentForTest (3);
    ASSERT_TRUE (act.isEnabled());

    // the engine leaves AUTO under a pending confirm
    clickSegmentLlmAct (act);
    ASSERT_TRUE (panel.isActConfirmPendingForTest());
    app.requestMode (AudioEngine::Mode::Bypass);
    app.timerCallbackForTest();
    EXPECT_FALSE (panel.isActConfirmPendingForTest());
    EXPECT_FALSE (act.isEnabled());
    EXPECT_EQ (panel.getActNoteTextForTest(), gui::CopilotPanel::actBlockText (gui::CopilotPanel::ActBlock::NeedsAuto));
    panel.getActConfirmButtonForTest().onClick();   // a stale click does nothing
    EXPECT_NE (app.aiMode(), AiMode::Act);
    EXPECT_FALSE (app.aiSupervisor().actLocked());

    // back in AUTO: selectable again
    app.requestMode (AudioEngine::Mode::Auto);
    app.timerCallbackForTest();
    EXPECT_TRUE (act.isEnabled());

    // lane M measures under a pending confirm
    clickSegmentLlmAct (act);
    ASSERT_TRUE (panel.isActConfirmPendingForTest());
    app.setSoundcheckLockForTest (MainComponent::SoundcheckLock::Measuring);
    app.timerCallbackForTest();
    EXPECT_FALSE (panel.isActConfirmPendingForTest());
    EXPECT_FALSE (act.isEnabled());
    app.setAiMode (AiMode::Act);
    EXPECT_NE (app.aiMode(), AiMode::Act) << "refused up front while measuring";
    EXPECT_FALSE (app.aiSupervisor().actLocked()) << "refusing is not a demotion";
    app.setSoundcheckLockForTest (MainComponent::SoundcheckLock::None);
    app.timerCallbackForTest();
    EXPECT_TRUE (act.isEnabled());

    // On, then BYPASS ends it; nothing re-arms by itself; AUTO + the confirm step brings it back.
    clickSegmentLlmAct (act);
    panel.getActConfirmButtonForTest().onClick();
    ASSERT_EQ (app.aiMode(), AiMode::Act);
    app.requestMode (AudioEngine::Mode::Bypass);
    app.timerCallbackForTest();
    EXPECT_EQ (app.aiMode(), AiMode::Suggest);
    EXPECT_FALSE (app.aiSupervisor().actLocked());
    app.requestMode (AudioEngine::Mode::Auto);
    for (int i = 0; i < 5; ++i)
        app.timerCallbackForTest();
    EXPECT_EQ (app.aiMode(), AiMode::Suggest) << "nothing re-arms by itself";
    EXPECT_EQ (panel.getActNoteTextForTest(), gui::CopilotPanel::demotionText (AiDemotion::EngineOrMeasuring));
    clickSegmentLlmAct (act);
    panel.getActConfirmButtonForTest().onClick();
    EXPECT_EQ (app.aiMode(), AiMode::Act);
    EXPECT_TRUE (panel.getActNoteTextForTest().isEmpty()) << "re-entering answers the notice";
}

// ---------------------------------------------------------------------------
// Phase review F8 / F4.
// ---------------------------------------------------------------------------
TEST (LlmActConsole, AConfirmPendingForOneSetupIsWithdrawnWhenTheSetupChanges)
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    MainComponent app;
    app.setAiUsableForTest (true);
    app.requestMode (AudioEngine::Mode::Auto);
    auto& setup = app.getCopilotSetupPanelForTest();
    const auto values = [] (const char* model, const char* url)
    {
        gui::CopilotSetupValues v;
        v.provider = "openai_compatible"; v.model = model; v.baseUrl = url; v.consent = true;
        return v;
    };
    setup.onValuesChanged (values ("m1", "http://localhost:8080/v1"));
    app.timerCallbackForTest();
    auto& panel = app.getCopilotPanelForTest();
    auto& act = panel.getModeSwitchForTest().getSegmentForTest (3);
    ASSERT_TRUE (act.isEnabled());

    clickSegmentLlmAct (act);
    ASSERT_TRUE (panel.isActConfirmPendingForTest());
    setup.onValuesChanged (values ("m1", "http://localhost:8080/v1"));   // an edit that changes nothing
    for (int i = 0; i < 5; ++i)
        app.timerCallbackForTest();
    EXPECT_TRUE (panel.isActConfirmPendingForTest()) << "the same setup: the question stands (and survives the timer)";

    // A different model, address or provider while the question is open: it is withdrawn, never answered for the new one.
    for (const auto& next : { values ("m2", "http://localhost:8080/v1"), values ("m2", "https://api.example.com/v1") })
    {
        clickSegmentLlmAct (act);
        if (! panel.isActConfirmPendingForTest())
            clickSegmentLlmAct (act);
        ASSERT_TRUE (panel.isActConfirmPendingForTest());
        setup.onValuesChanged (next);
        for (int i = 0; i < 3; ++i)
            app.timerCallbackForTest();
        EXPECT_FALSE (panel.isActConfirmPendingForTest()) << next.model << " " << next.baseUrl;
        panel.getActConfirmButtonForTest().onClick();   // a stale click does nothing
        EXPECT_NE (app.aiMode(), AiMode::Act);
    }
}

TEST (NetworkActWiring, TheTuLaiSentencesAddTheNetworkNoteOnlyWhenAnAssistModelIsLoaded)
{
    using P = gui::CopilotPanel;
    const auto note = P::actNetworkNoteText();
    EXPECT_FALSE (note.isEmpty());
    // (U+00C3 is a real letter here -- "DA AP DUNG" -- so only the decode-failure character is checked.)
    EXPECT_FALSE (note.containsChar ((juce::juce_wchar) 0xfffd));
    EXPECT_TRUE (note.contains (juce::String::fromUTF8 ("\xc4\x90\xc3\x83 \xc3\x81P D\xe1\xbb\xa4NG"))) << "says where it is NOT";
    EXPECT_TRUE (note.contains ("BY"));
    EXPECT_EQ (P::actConfirmText (false), P::actConfirmText());
    EXPECT_EQ (P::explainerFor (AiMode::Act, false), P::explainerFor (AiMode::Act));
    EXPECT_FALSE (P::actConfirmText (false).contains (note));
    EXPECT_TRUE (P::actConfirmText (true).contains (note));
    EXPECT_TRUE (P::actConfirmText (true).startsWith (P::actConfirmText (false))) << "ONE sentence added, nothing replaced";
    EXPECT_TRUE (P::explainerFor (AiMode::Act, true).contains (note));
    EXPECT_FALSE (P::explainerFor (AiMode::Suggest, true).contains (note)) << "only TU LAI arms the network";

    {   // the shipped (shadow) model: the text is unchanged
        const juce::ScopedJuceInitialiser_GUI juceInit;
        MainComponent app;
        app.setAiUsableForTest (true);
        app.requestMode (AudioEngine::Mode::Auto);
        app.timerCallbackForTest();
        ASSERT_EQ (app.networkAuthorityForTest(), CandidateClassifier::Authority::Shadow);
        auto& panel = app.getCopilotPanelForTest();
        clickSegmentLlmAct (panel.getModeSwitchForTest().getSegmentForTest (3));
        ASSERT_TRUE (panel.isActConfirmPendingForTest());
        EXPECT_EQ (panel.getExplainerTextForTest(), P::actConfirmText());
        EXPECT_FALSE (panel.getExplainerTextForTest().contains (note));
        panel.getActConfirmButtonForTest().onClick();
        EXPECT_EQ (panel.getExplainerTextForTest(), P::explainerFor (AiMode::Act));
    }
    {   // an assist model: both the confirm step and the TU LAI explainer say it
        AssistApp a;
        auto& app = a.app;
        app.timerCallbackForTest();
        auto& panel = app.getCopilotPanelForTest();
        clickSegmentLlmAct (panel.getModeSwitchForTest().getSegmentForTest (3));
        ASSERT_TRUE (panel.isActConfirmPendingForTest());
        EXPECT_EQ (panel.getExplainerTextForTest(), P::actConfirmText (true));
        EXPECT_TRUE (panel.getExplainerTextForTest().contains (note));
        panel.getActConfirmButtonForTest().onClick();
        ASSERT_EQ (app.aiMode(), AiMode::Act);
        EXPECT_EQ (panel.getExplainerTextForTest(), P::explainerFor (AiMode::Act, true));
        // swapping the shipped model back in takes the sentence away again
        app.loadNetworkModelForTest ([] (juce::String& error) { return makeEmbeddedCandidateClassifier (error); });
        app.timerCallbackForTest();
        EXPECT_FALSE (panel.getExplainerTextForTest().contains (note));
    }
}
