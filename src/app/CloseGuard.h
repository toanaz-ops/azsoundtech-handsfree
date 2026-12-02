#pragma once

#include "AudioEngine.h"

// Close-window confirmation policy (owner decision HW-413.Q9).
//
// Closing the window cuts the mic insert path. Ask first only when audio is
// actually being processed: the engine is running AND the mode is not Bypass
// (Bypass passes the signal straight through, so quitting loses nothing a
// listener would notice beyond the app itself). Pure function so the decision
// is testable without a window or a device; the caller shows the dialog
// asynchronously on the message thread.
inline bool shouldConfirmClose (const bool engineRunning, const AudioEngine::Mode mode) noexcept
{
    return engineRunning && mode != AudioEngine::Mode::Bypass;
}
