#pragma once
#include <cstdint>

// The blue LED's behaviour. Constant is the current firmware behaviour, including its
// flicker; the caller supplies the legacy on/off state it would use. OnActivity is the new
// battery-friendly mode: off unless the user is pressing/holding a button or key, with a
// short tail after the last input. Forced diagnostics (power hold, error/crash, bootloader)
// override the activity logic.
enum class LedBehaviour : int {
    Constant = 0,
    OnActivity = 1,
};

// The new setting's default. This is the single place to change it; the DeviceSettings
// initializer and old-settings fallback use it.
inline constexpr LedBehaviour kLedDefaultBehaviour = LedBehaviour::Constant;

// Validate a saved/console value. Unknown values fall back to the default rather than
// selecting a mode the menu cannot show; old settings without the key already have it.
inline LedBehaviour ledBehaviourFromInt(int value)
{
    return value == static_cast<int>(LedBehaviour::Constant) ||
                   value == static_cast<int>(LedBehaviour::OnActivity)
        ? static_cast<LedBehaviour>(value)
        : kLedDefaultBehaviour;
}

// How long OnActivity keeps the LED on after the last input or release. Short enough to
// respond without lingering; callers should extend it on every down/up/text/repeat event.
inline constexpr int64_t kLedActivityTailUs = 200000;

// The activity deadline after an input at nowUs. The caller stores this and passes it to
// ledShouldBeOn; it does not by itself turn anything on or off.
inline constexpr int64_t ledActivityDeadline(int64_t nowUs)
{
    return nowUs + kLedActivityTailUs;
}

// Extend/restart the activity deadline, keeping the later of the two. Call on every input
// event so continuous typing/navigation keeps the LED on.
inline constexpr int64_t ledActivityExtend(int64_t nowUs, int64_t activityUntilUs)
{
    const int64_t deadline = ledActivityDeadline(nowUs);
    return deadline > activityUntilUs ? deadline : activityUntilUs;
}

// Main-loop state for input-driven LED activity. Input events extend the tail; the main loop
// keeps it lit while a button/key is held and starts a fresh tail when the last held input is
// released. Keeping this independent of GPIO makes timing testable on the host.
struct LedActivityState {
    int64_t untilUs = 0;
    bool wasHeld = false;

    void noteInput(int64_t nowUs)
    {
        untilUs = ledActivityExtend(nowUs, untilUs);
    }

    bool update(int64_t nowUs, bool inputHeld)
    {
        if (inputHeld || (wasHeld && !inputHeld)) noteInput(nowUs);
        wasHeld = inputHeld;
        if (!inputHeld && untilUs && nowUs >= untilUs) untilUs = 0;
        return inputHeld || nowUs < untilUs;
    }

    void clear()
    {
        untilUs = 0;
        wasHeld = false;
    }
};

// Decide whether the blue LED should be on at nowUs.
//  - Constant: return the caller's legacy state (forced || legacyOn) unchanged; the new
//    activity logic must not alter the current flicker/boot/hold/error behaviour.
//  - OnActivity: on while a diagnostic/forced state is active, while a button/key is held,
//    or before the activity deadline after the last input; otherwise off.
// `legacyOn` is the caller's current/forced Constant state; for OnActivity it is ignored.
inline bool ledShouldBeOn(LedBehaviour behaviour, int64_t nowUs, int64_t activityUntilUs,
                         bool inputHeld, bool forced, bool legacyOn)
{
    if (behaviour == LedBehaviour::Constant)
        return forced || legacyOn;
    return forced || inputHeld || nowUs < activityUntilUs;
}
