#include <JuceHeader.h>
#include "app/DataRoot.h"
#include "app/MainComponent.h"
#include "app/SessionLogger.h"
#include "app/WindowFit.h"

class HandsFreeApplication : public juce::JUCEApplication
{
public:
    HandsFreeApplication() = default;

    const juce::String getApplicationName() override
    {
        return "AZ Soundtech Hands-free";
    }

    const juce::String getApplicationVersion() override
    {
        return JUCE_APPLICATION_VERSION_STRING;   // the one place the number lives: CMakeLists project()
    }

    bool moreThanOneInstanceAllowed() override
    {
        // A test-profile instance must neither hand its launch to, nor be
        // refused by, the owner's real running app. It is guarded by its own
        // per-profile lock in initialise() instead.
        return DataRoot::isTestProfile();
    }

    void initialise(const juce::String&) override
    {
        const auto data = DataRoot::current();
        if (! data.ok)
        {
            // Never fall back to real data: say why and exit.
            juce::Logger::writeToLog(data.error);
            juce::NativeMessageBox::showAsync(juce::MessageBoxOptions()
                                                  .withIconType(juce::MessageBoxIconType::WarningIcon)
                                                  .withTitle(getApplicationName())
                                                  .withMessage(data.error),
                                              juce::ModalCallbackFunction::create([] (int)
                                              {
                                                  juce::JUCEApplication::getInstance()->quit();
                                              }));
            setApplicationReturnValue(2);
            return;
        }

        if (data.testProfile)
        {
            juce::Logger::writeToLog("TEST PROFILE active: " + data.profileDir.getFullPathName());
            const auto key = juce::String::toHexString(data.profileDir.getFullPathName().hashCode64());
            profileLock = std::make_unique<juce::InterProcessLock>("AZHandsFreeTestProfile_" + key);
            if (! profileLock->enter(0))
            {
                juce::Logger::writeToLog("TEST PROFILE already in use by another instance; exiting.");
                setApplicationReturnValue(3);
                quit();
                return;
            }
        }

        mainWindow = std::make_unique<MainWindow>(
            getApplicationName() + (data.testProfile ? " [TEST PROFILE]" : ""));
    }

    void shutdown() override
    {
        // Lane U: the last save happens while the content still exists. The
        // component's destructor does no file I/O (26 tests and the snapshot
        // tool construct it), so this is the one place quitting is remembered.
        if (mainWindow != nullptr)
            if (auto* content = dynamic_cast<MainComponent*> (mainWindow->getContentComponent()))
                content->saveSettings();

        mainWindow.reset();
    }

    void systemRequestedQuit() override
    {
        quit();
    }

private:
    class MainWindow : public juce::DocumentWindow
    {
    public:
        MainWindow(const juce::String& name)
            : DocumentWindow(name,
                             juce::Desktop::getInstance().getDefaultLookAndFeel()
                                 .findColour(juce::ResizableWindow::backgroundColourId),
                             DocumentWindow::allButtons)
        {
            setUsingNativeTitleBar(true);

            auto* content = new MainComponent();
            content->setAppVersion(JUCE_APPLICATION_VERSION_STRING);
            setContentOwned(content, true);

            setResizable(true, true);
            // Minimum window: must fit the 96 px rail above a usable spectrum
            // with no overlap (spec 2026-08-23 section 3).
            // Lives here because setResizeLimits is a ResizableWindow API.
            setResizeLimits(MainComponent::kMinimumWidth,
                            MainComponent::kMinimumHeight,
                            16384, 16384);
            // First open: clamp to the primary display's usable area (taskbar
            // excluded) so a 1366x768 screen does not lose the bottom edge.
            // No window state is persisted yet; when it is, restored bounds
            // should go through fitWindowBounds too (keep on-screen only).
            if (const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())
                setBounds(fitWindowBounds({ getWidth(), getHeight() },
                                          { MainComponent::kMinimumWidth, MainComponent::kMinimumHeight },
                                          display->userArea));
            else
                centreWithSize(getWidth(), getHeight());
            setVisible(true);

            // Opening the audio device is an explicit call, not a MainComponent
            // constructor side effect -- that is what keeps the whole component
            // constructible in a test on a machine with no audio hardware.
            // Done AFTER setVisible so a device that refuses to open leaves a
            // visible window showing why, rather than nothing at all.
            // Lane U: settings first -- they name the device startAudio()
            // opens and carry the routing it sizes the detectors from.
            content->enableSettings(defaultAppSettingsFile());
            content->startAudio();
            // Lane D: the session log opens AFTER the device, so its header
            // names the device actually in use. A failed start (no %APPDATA%)
            // is not fatal -- the app runs without a log.
            // I-3: a refused start is not fatal, but it must not be silent --
            // the operator would otherwise finish a show believing there is a
            // log to look at. ASCII in the literal on purpose: MSVC's default
            // execution charset mangles non-ASCII source literals.
            if (! content->startSessionLog(SessionLogger::defaultDirectory()))
            {
                const auto where = SessionLogger::defaultDirectory().getFullPathName();
                juce::Logger::writeToLog("session log: could not open " + where);
                content->showMessage("LOG: khong ghi duoc " + where);
            }
        }

        void closeButtonPressed() override
        {
            // Closing while audio is being processed cuts the mic insert path,
            // so ask first (owner decision HW-413.Q9). The box is ASYNC (no
            // modal loop, JUCE_MODAL_LOOPS_PERMITTED is off), runs on the
            // message thread only and never touches the audio thread: Stay /
            // dismiss leaves the engine untouched; Quit takes the same path as
            // before (systemRequestedQuit -> quit -> shutdown()).
            // Only the X button comes through here. System shutdown / session
            // end reach HandsFreeApplication::systemRequestedQuit() directly
            // and are never blocked by this dialog.
            auto* content = dynamic_cast<MainComponent*> (getContentComponent());
            if (content == nullptr || ! content->shouldConfirmClose())
            {
                requestQuit();
                return;
            }

            if (closeConfirmPending)
                return;   // a box is already up; do not stack another

            closeConfirmPending = true;

            // ASCII-escaped UTF-8 (MSVC execution charset); literals are split
            // after each escape run so a following hex digit cannot join it.
            const auto title = juce::String::fromUTF8 ("Tho" "\xc3\xa1" "t " "\xe1\xbb\xa9" "ng d" "\xe1\xbb\xa5" "ng?");
            const auto message = juce::String::fromUTF8 ("\xc3\x82" "m thanh " "\xc4\x91" "ang " "\xc4\x91" "\xc6\xb0" "\xe1\xbb\xa3" "c x" "\xe1\xbb\xad" " l" "\xc3\xbd" ". Tho" "\xc3\xa1" "t s" "\xe1\xba\xbd" " c" "\xe1\xba\xaf" "t " "\xc4\x91" "\xc6\xb0" "\xe1\xbb\x9d" "ng mic. V" "\xe1\xba\xab" "n tho" "\xc3\xa1" "t?");
            const auto quitLabel = juce::String::fromUTF8 ("Tho" "\xc3\xa1" "t");
            const auto stayLabel = juce::String::fromUTF8 ("\xe1\xbb\x9e" " l" "\xe1\xba\xa1" "i");

            auto options = juce::MessageBoxOptions::makeOptionsOkCancel (
                juce::MessageBoxIconType::WarningIcon, title, message,
                quitLabel, stayLabel, this);

            juce::NativeMessageBox::showAsync (options,
                [safe = juce::Component::SafePointer<MainWindow> (this)] (int result)
                {
                    if (safe != nullptr)
                        safe->closeConfirmPending = false;

                    // Button 1 (Quit) returns 1; Stay or dismiss returns 0.
                    if (result == 1)
                        if (auto* app = juce::JUCEApplication::getInstance())
                            app->systemRequestedQuit();
                });
        }

    private:
        static void requestQuit()
        {
            if (auto* app = juce::JUCEApplication::getInstance())
                app->systemRequestedQuit();
        }

        bool closeConfirmPending = false;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainWindow)
    };

    std::unique_ptr<MainWindow> mainWindow;
    std::unique_ptr<juce::InterProcessLock> profileLock;
};

START_JUCE_APPLICATION(HandsFreeApplication)
