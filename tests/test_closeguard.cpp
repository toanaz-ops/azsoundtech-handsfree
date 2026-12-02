#include <gtest/gtest.h>

#include "app/CloseGuard.h"

TEST (CloseGuard, AsksWhenRunningInAutoOrSoundcheck)
{
    EXPECT_TRUE (shouldConfirmClose (true, AudioEngine::Mode::Auto));
    EXPECT_TRUE (shouldConfirmClose (true, AudioEngine::Mode::Soundcheck));
}

TEST (CloseGuard, DoesNotAskInBypass)
{
    EXPECT_FALSE (shouldConfirmClose (true, AudioEngine::Mode::Bypass));
}

TEST (CloseGuard, DoesNotAskWhenEngineStopped)
{
    EXPECT_FALSE (shouldConfirmClose (false, AudioEngine::Mode::Auto));
    EXPECT_FALSE (shouldConfirmClose (false, AudioEngine::Mode::Soundcheck));
    EXPECT_FALSE (shouldConfirmClose (false, AudioEngine::Mode::Bypass));
}
