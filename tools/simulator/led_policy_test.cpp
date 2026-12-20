// Test the pure LED policy and the simulator's GPIO stub together. It is a host program:
// it does not need SDL3 or the full firmware, but it uses the same stub and policy the
// simulator/firmware will use. Run it after building the led-policy-test target.
#include <cstdint>
#include <cstdio>

#include "driver/gpio.h"
#include "ledPolicy.h"

namespace {

int failures = 0;

void expect(bool ok, const char *what)
{
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

void writeLed(bool on)
{
    gpio_set_level(GPIO_NUM_48, on ? 1 : 0);
}

int pinLevel()
{
    return gpio_get_level(GPIO_NUM_48);
}

void check(LedBehaviour behaviour, int64_t nowUs, int64_t activityUntilUs, bool inputHeld,
           bool forced, bool legacyOn, bool expected, const char *what)
{
    const bool on = ledShouldBeOn(behaviour, nowUs, activityUntilUs, inputHeld, forced, legacyOn);
    writeLed(on);
    expect(pinLevel() == (expected ? 1 : 0), what);
}

void checkActivity(LedActivityState &activity, int64_t nowUs, bool inputHeld, bool forced,
                   bool expected, const char *what)
{
    activity.update(nowUs, inputHeld);
    const bool on = ledShouldBeOn(LedBehaviour::OnActivity, nowUs, activity.untilUs,
                                  inputHeld, forced, false);
    writeLed(on);
    expect(pinLevel() == (expected ? 1 : 0), what);
}

int tracePins(gpio_num_t pin)
{
    int count = 0;
    for (size_t i = 0; i < simulator_gpio::traceCount; ++i)
        if (simulator_gpio::trace_entry(i).pin == pin)
            ++count;
    return count;
}

void setupLed()
{
    gpio_reset_pin(GPIO_NUM_48);
    gpio_set_direction(GPIO_NUM_48, GPIO_MODE_OUTPUT);
    simulator_gpio::reset_trace();
}

}   // namespace

int main()
{
    const LedBehaviour constant = LedBehaviour::Constant;
    const LedBehaviour onActivity = LedBehaviour::OnActivity;

    // Constant: the caller's legacy state wins; activity/held do not turn it on or off,
    // while a forced diagnostic still overrides it.
    setupLed();
    check(constant, 0, 0, false, false, true, true, "Constant keeps legacy on");
    check(constant, 100000, 200000, false, false, true, true, "Constant ignores activity with legacy on");
    check(constant, 100000, 200000, true, false, true, true, "Constant ignores held with legacy on");
    check(constant, 100000, 200000, false, false, false, false, "Constant legacy off stays off");
    check(constant, 100000, 200000, true, false, false, false, "Constant ignores held with legacy off");
    check(constant, 0, 0, false, true, false, true, "Constant forced on");

    // OnActivity: idle off, press/tail/held/expiry, release tail, rapid input, forced.
    setupLed();
    int64_t deadline = 0;
    check(onActivity, 0, deadline, false, false, false, false, "OnActivity idle off");

    deadline = ledActivityExtend(10000, deadline);
    check(onActivity, 10000, deadline, false, false, false, true, "OnActivity press on");
    check(onActivity, 100000, deadline, false, false, false, true, "OnActivity tail on");
    check(onActivity, 210000, deadline, false, false, false, false, "OnActivity tail expires at deadline");
    check(onActivity, 220000, deadline, false, false, false, false, "OnActivity well after tail off");

    deadline = ledActivityDeadline(300000);   // 500000
    check(onActivity, 400000, deadline, true, false, false, true, "OnActivity held on within tail");
    check(onActivity, 600000, deadline, true, false, false, true, "OnActivity held on after deadline");
    deadline = ledActivityExtend(600000, deadline);   // release event starts the tail
    check(onActivity, 600000, deadline, false, false, false, true, "OnActivity release tail on");
    check(onActivity, 700000, deadline, false, false, false, true, "OnActivity release tail still on");
    check(onActivity, 800000, deadline, false, false, false, false, "OnActivity release tail expires");

    // Rapid input extends the deadline instead of letting the LED drop between taps.
    deadline = ledActivityExtend(900000, deadline);   // 1100000
    check(onActivity, 950000, deadline, false, false, false, true, "OnActivity rapid input on");
    deadline = ledActivityExtend(1000000, deadline);  // 1200000
    check(onActivity, 1100000, deadline, false, false, false, true, "OnActivity rapid input keeps on");
    check(onActivity, 1200000, deadline, false, false, false, false, "OnActivity rapid input tail expires");

    // Forced diagnostics override the policy and return to it when they end.
    check(onActivity, 1300000, 1200000, false, true, false, true, "OnActivity forced error on");
    check(onActivity, 1400000, 1200000, false, false, false, false, "OnActivity forced ends off");

    // Sleep/wake: with no input the policy is off; a wake button press is activity again.
    check(onActivity, 1500000, 1200000, false, false, false, false, "OnActivity sleep/idle off");
    deadline = ledActivityExtend(1600000, deadline);
    check(onActivity, 1600000, deadline, false, false, false, true, "OnActivity wake press on");

    // Saved/console values: the two known modes are accepted, anything else falls back to
    // the default (old settings without the key already have it).
    expect(ledBehaviourFromInt(0) == LedBehaviour::Constant, "validation accepts Constant");
    expect(ledBehaviourFromInt(1) == LedBehaviour::OnActivity, "validation accepts OnActivity");
    expect(ledBehaviourFromInt(2) == kLedDefaultBehaviour, "validation rejects unknown with default");
    expect(ledBehaviourFromInt(-1) == kLedDefaultBehaviour, "validation rejects negative with default");

    // The same state machine used by Device records an event, extends while held, and
    // starts a fresh tail on release. This catches the failure mode where the LED is only
    // ever given an idle/off policy and never receives user activity.
    LedActivityState activity;
    expect(!activity.update(0, false), "activity state starts idle/off");
    activity.noteInput(10000);
    expect(activity.update(10000, false), "activity event turns LED on");
    expect(activity.update(100000, false), "activity event keeps LED on during tail");
    expect(!activity.update(210000, false), "activity state turns off at tail deadline");

    activity.noteInput(300000);
    expect(activity.update(400000, true), "held input keeps LED on");
    expect(activity.update(600000, true), "long hold extends activity deadline");
    expect(activity.update(650000, false), "release starts a fresh tail");
    expect(activity.update(849999, false), "release tail remains on until deadline");
    expect(!activity.update(850000, false), "release tail expires");

    // Apply the shared activity state through the same policy decision and GPIO trace used
    // by the simulator, including the reported on-press/off-after-release behavior.
    setupLed();
    LedActivityState drivenActivity;
    checkActivity(drivenActivity, 0, false, false, false, "GPIO activity starts off");
    drivenActivity.noteInput(10000);
    checkActivity(drivenActivity, 10000, false, false, true, "GPIO turns on for button input");
    checkActivity(drivenActivity, 209999, false, false, true, "GPIO stays on through tail");
    checkActivity(drivenActivity, 210000, false, false, false, "GPIO turns off at tail expiry");
    checkActivity(drivenActivity, 220000, false, true, true, "forced indication overrides idle");

    expect(tracePins(GPIO_NUM_48) > 0, "GPIO stub traces LED changes");

    if (failures == 0)
        std::printf("led policy/stub test: OK\n");
    else
        std::printf("led policy/stub test: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
