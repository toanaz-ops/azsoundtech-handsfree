// Lane L3a (docs/superpowers/specs/2026-11-09-ai-drive-design.md sections 2, 3):
// the AI mode switch and the notch "author" tag.
//
// Both are ATTRIBUTION / GATING data only. Nothing in the detector, the
// scorer or the notch ladder reads `Author`; the mode reaches the detector only
// through NotchController::setNetworkActs (lane C2), which stays disarmed for any
// model without authority "assist" -- so the shipped build changes the audio by
// exactly 0 dB at every output. Header-only, no JUCE.

#pragma once

#include <cstdint>
#include <string_view>

// What the operator asked the AI to do. Persisted as the REQUESTED mode; each
// actor (network, LLM) is then clamped by its own ceiling (effectiveAiMode).
enum class AiMode : std::uint8_t { Off, Shadow, Suggest, Act };

[[nodiscard]] constexpr const char* aiModeToString (AiMode m) noexcept
{
    switch (m)
    {
        case AiMode::Off:     return "off";
        case AiMode::Shadow:  return "shadow";
        case AiMode::Suggest: return "suggest";
        case AiMode::Act:     return "act";
    }
    return "shadow";   // unreachable for a valid enumerator; the safe default
}

// Unknown or empty text is Shadow (today's behaviour: score and log only).
[[nodiscard]] constexpr AiMode aiModeFromString (std::string_view s) noexcept
{
    if (s == "off")     return AiMode::Off;
    if (s == "suggest") return AiMode::Suggest;
    if (s == "act")     return AiMode::Act;
    return AiMode::Shadow;
}

// The lower of the two: an actor can never do more than the operator asked, nor
// more than its own ceiling allows.
[[nodiscard]] constexpr AiMode effectiveAiMode (AiMode requested, AiMode ceiling) noexcept
{
    return (std::uint8_t) requested < (std::uint8_t) ceiling ? requested : ceiling;
}

// Lane C2 (spec section 2): the network's own ceiling. Shadow (score and log only)
// unless the loaded model carries `assist` authority, which only a model that
// passed `tools/nn/gate.py --for assist` can. The shipped model never does.
[[nodiscard]] constexpr AiMode networkAiCeiling (bool modelMayAssist) noexcept
{
    return modelMayAssist ? AiMode::Act : AiMode::Shadow;
}

// May the network deepen a detector placement's starting depth RIGHT NOW? Every
// condition must hold: the operator asked for Act, the model has assist authority
// (so the ceiling above lets Act through), the engine is in AUTO (not BYPASS, not
// SOUNDCHECK) and lane M is not measuring. Pure, so the whole table is a test.
[[nodiscard]] constexpr bool networkMayAct (AiMode requested, bool modelMayAssist,
                                            bool engineIsAuto, bool laneMMeasuring) noexcept
{
    return modelMayAssist && engineIsAuto && ! laneMMeasuring
           && effectiveAiMode (requested, networkAiCeiling (modelMayAssist)) == AiMode::Act;
}

// Who is responsible for a notch's existence or last change. Attribution only;
// NotchCommand (src/dsp) deliberately does not carry it.
enum class Author : std::uint8_t { Detector, Human, Network, Llm };

[[nodiscard]] constexpr const char* authorName (Author a) noexcept
{
    switch (a)
    {
        case Author::Detector: return "detector";
        case Author::Human:    return "human";
        case Author::Network:  return "network";
        case Author::Llm:      return "llm";
    }
    return "detector";
}
