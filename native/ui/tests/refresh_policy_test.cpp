// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "../refresh_policy.h"
#include "../renderer_recovery.h"

#include <cmath>
#include <cstdio>

namespace {
int failures = 0;
int checks = 0;
void check(bool condition, const char* message) {
    ++checks;
    if (!condition) {
        ++failures;
        std::printf("FAIL: %s\n", message);
    }
}
bool near(double actual, double expected) {
    return std::abs(actual - expected) < 1e-8;
}
using druta::ui::RefreshPolicy;

void default_and_input() {
    RefreshPolicy policy(100.0);
    check(!policy.always_refresh(), "Always refresh defaults off");
    check(policy.rendering_enabled() && policy.telemetry_enabled(), "visible default enables ordinary work");
    check(policy.render_due(100.0) && policy.telemetry_due(100.0), "initial frame and sample are due immediately");
    check(!policy.maintenance_due(100.0), "no maintenance unless an active mode needs it");
    policy.rendered(100.0);
    policy.sampled(100.0);
    check(near(policy.wait_seconds(100.0), 1.0 / 60.0), "initial interaction grace is 60 Hz");
    policy.note_activity(100.005);
    check(!policy.render_due(100.005), "input during active rendering does not bypass the 60 Hz ceiling");
    check(policy.render_due(100.017), "active frame becomes due on schedule");
    policy.rendered(100.017);
    check(!policy.telemetry_due(100.9) && policy.telemetry_due(101.0), "ordinary sampling stays at 1 Hz");
    policy.sampled(101.0);
    policy.rendered(101.0);
    check(near(policy.wait_seconds(101.0), 0.1), "quiet visible window settles to 10 Hz");
    check(!policy.render_due(101.05), "idle frame waits rather than spinning");
    policy.note_activity(101.05);
    check(policy.render_due(101.05), "input wakes an idle frame immediately");
    check(!policy.telemetry_due(101.05), "input does not create another telemetry read");
    policy.rendered(101.05);
    check(near(policy.wait_seconds(101.05), 1.0 / 60.0), "input renews the active grace period");
}

void minimize_pause_and_restore() {
    RefreshPolicy policy;
    policy.rendered(0.0);
    policy.sampled(0.0);
    policy.set_minimized(true, 0.1);
    check(!policy.rendering_enabled() && !policy.telemetry_enabled(), "ordinary minimization disables rendering and sampling");
    check(!policy.render_due(50.0) && !policy.telemetry_due(50.0), "time passing cannot restart paused work");
    check(std::isinf(policy.wait_seconds(50.0)), "quiet minimized app can block on messages");
    policy.set_always_refresh(true, 50.0);
    check(policy.render_due(50.0) && policy.telemetry_due(50.0), "Always refresh restarts both while minimized");
    policy.rendered(50.0);
    policy.sampled(50.0);
    check(near(policy.wait_seconds(60.0), 0.0), "overdue continuous work is immediately due once");
    policy.rendered(60.0);
    policy.sampled(60.0);
    check(near(policy.wait_seconds(60.0), 1.0 / 60.0), "continuous minimized rendering stays at 60 Hz after long inactivity");
    policy.set_explicit_pause(true, 60.1);
    check(!policy.rendering_enabled() && !policy.telemetry_enabled(), "explicit Pause overrides Always refresh");
    policy.set_always_refresh(false, 60.2);
    policy.set_always_refresh(true, 60.3);
    check(!policy.render_due(60.3) && !policy.telemetry_due(60.3), "changing preference cannot cancel explicit Pause");
    policy.set_minimized(false, 100.0);
    check(!policy.explicitly_paused() && policy.always_refresh(), "restore clears manual Pause and preserves preference");
    check(policy.render_due(100.0) && policy.telemetry_due(100.0), "restore requests one immediate frame and fresh sample");
    policy.rendered(100.0);
    policy.sampled(100.0);
    check(!policy.render_due(100.001) && !policy.telemetry_due(100.001), "restoration does not create a catch-up burst");
    policy.set_always_refresh(false, 100.1);
    policy.set_minimized(true, 100.2);
    policy.set_explicit_pause(false, 100.3);
    check(!policy.rendering_enabled(), "clearing explicit pause does not override ordinary minimization");
    policy.set_minimized(false, 101.0);
    policy.rendered(101.0);
    policy.sampled(101.0);
    check(near(policy.wait_seconds(101.0), 1.0 / 60.0), "ordinary restore also renews responsive rendering");
}

void monitoring_switch() {
    RefreshPolicy policy;
    check(policy.monitoring(), "Monitoring is on by default");
    policy.rendered(0.0);
    policy.sampled(0.0);
    policy.set_monitoring(false, 1.0);
    check(policy.rendering_enabled() && !policy.telemetry_enabled(), "Monitoring off stops telemetry and keeps the window drawing");
    check(policy.render_due(1.0) && !policy.telemetry_due(50.0), "the switch draws at once and no sample becomes due");
    policy.rendered(1.0);
    check(near(policy.wait_seconds(1.0), 1.0 / 60.0), "the window stays responsive while in use");
    policy.rendered(2.0);
    check(near(policy.wait_seconds(2.0), 1.0), "an untouched window settles to one frame a second");
    policy.set_undrawn_result(true);
    check(near(policy.wait_seconds(2.0), 0.1), "a worker result is drawn soon");
    policy.rendered(2.1);
    check(near(policy.wait_seconds(2.1), 1.0), "drawing the result returns to the quiet rate");
    policy.note_activity(2.5);
    check(policy.render_due(2.5) && !policy.telemetry_due(2.5), "input draws at once without a reading");
    policy.set_always_refresh(true, 3.0);
    policy.rendered(9.0);
    check(near(policy.wait_seconds(9.0), 1.0), "Always refresh does not force frames while Monitoring is off");
    policy.set_minimized(true, 10.0);
    check(!policy.rendering_enabled() && std::isinf(policy.wait_seconds(20.0)), "minimized with Monitoring off does nothing");
    policy.set_minimized(false, 21.0);
    check(!policy.monitoring() && !policy.telemetry_enabled(), "restoring the window keeps Monitoring off");
    policy.rendered(21.0);
    policy.set_monitoring(true, 22.0);
    check(policy.telemetry_due(22.0) && policy.render_due(22.0), "Monitoring on reads and draws at once");
}

void independent_maintenance() {
    RefreshPolicy policy;
    policy.set_explicit_pause(true, 0.0);
    policy.set_maintenance_required(true, 0.0);
    check(policy.maintenance_due(0.0), "newly required maintenance starts immediately while paused");
    check(!policy.render_due(0.0) && !policy.telemetry_due(0.0), "maintenance does not enable ordinary work");
    policy.maintained(0.0);
    check(near(policy.wait_seconds(0.0), 0.25), "paused maintenance owns its independent 250 ms deadline");
    check(!policy.maintenance_due(0.24) && policy.maintenance_due(0.25), "maintenance is neither early nor delayed by rendering");
    policy.maintained(4.0);
    check(!policy.maintenance_due(4.0) && near(policy.wait_seconds(4.0), 0.25), "slow maintenance has no catch-up burst");
    policy.set_maintenance_required(false, 4.1);
    check(!policy.maintenance_due(5.0) && std::isinf(policy.wait_seconds(5.0)), "releasing the last maintenance owner removes recurring wakeups");
    policy.set_maintenance_required(true, 5.1);
    check(policy.maintenance_due(5.1), "a new maintenance owner gets an immediate check");
    policy.maintained(5.1);
    policy.set_explicit_pause(false, 5.2);
    policy.rendered(5.2);
    policy.sampled(5.2);
    policy.rendered(6.0);
    policy.sampled(6.0);
    check(policy.wait_seconds(6.0) == 0.0 && policy.maintenance_due(6.0), "overdue maintenance wins over a later idle-frame deadline");
}

void slow_completion() {
    RefreshPolicy policy;
    policy.rendered(20.0);
    policy.sampled(20.0);
    check(near(policy.wait_seconds(20.0), 0.1), "slow idle render starts a fresh interval");
    check(!policy.render_due(20.05) && !policy.telemetry_due(20.5), "old render/read deadlines are not replayed");
    policy.set_always_refresh(true, 20.6);
    check(policy.render_due(20.6), "continuous preference wakes an overdue frame");
    policy.rendered(20.6);
    check(near(policy.wait_seconds(20.6), 1.0 / 60.0), "continuous rendering still uses completion-based pacing");
}

void renderer_backoff_preserves_services() {
    RefreshPolicy policy(9.0);
    policy.sampled(9.2);
    policy.rendered(10.0);
    check(near(policy.wait_seconds(10.0, 10.5), 0.2), "telemetry deadline wins over renderer retry backoff");
    check(!policy.render_due(10.2, 10.5) && policy.telemetry_due(10.2), "device backoff defers only rendering");
    policy.sampled(10.2);
    check(near(policy.wait_seconds(10.2, 10.5), 0.3), "renderer retry remains scheduled after telemetry finishes");
    policy.set_maintenance_required(true, 10.2);
    check(policy.wait_seconds(10.2, 10.5) == 0.0, "new maintenance starts immediately during renderer backoff");
    policy.maintained(10.2);
    check(near(policy.wait_seconds(10.2, 10.5), 0.25), "maintenance deadline wins over renderer retry backoff");
    check(policy.maintenance_due(10.45) && !policy.render_due(10.45, 10.5), "required maintenance runs before renderer recovery");
    check(policy.render_due(10.5, 10.5), "rendering becomes due at the retry deadline");
    policy.maintained(10.5);
    policy.rendered(10.5);
    check(near(policy.wait_seconds(10.5, 10.5), 0.1), "recovered rendering returns to completion-based idle cadence");
    policy.set_explicit_pause(true, 10.6);
    check(near(policy.wait_seconds(10.6, 99.0), 0.15), "paused maintenance is independent of renderer retry time");
    policy.set_maintenance_required(false, 10.6);
    check(std::isinf(policy.wait_seconds(10.6, 99.0)), "renderer retry does not wake a fully paused app");
}

void stranded_device_replacement() {
    {   // The first device: a driver that restarts has none for some seconds. Giving up has a limit.
        double clock = 100; int tries = 0, needed = 9; bool go_on = true;
        const auto start = [&] { return druta::ui::first_device([&] { return ++tries >= needed; }, [&] { return clock; },
                                                                [&] { clock += 0.5; return go_on; }); };
        check(start() && tries == 9 && clock == 104, "the first device is asked for until the driver gives one");
        tries = 0; needed = 1000000; clock = 100;
        check(!start() && clock == 100 + druta::ui::first_device_limit, "waiting for the first device ends");
        tries = 0; go_on = false;
        check(!start() && tries == 1, "closing ends the wait for the first device");
    }
    druta::ui::RendererRecovery recovery;
    check(!recovery.replacement_due(1000.0), "time without a failed attempt (minimized, paused) replaces nothing");
    recovery.failed(10.0);
    recovery.failed(10.25);
    recovery.failed(11.75);
    check(!recovery.replacement_due(11.75), "a device that is lost briefly is kept");
    recovery.presented();
    check(!recovery.replacement_due(13.0), "a presented frame clears the earlier failures");
    recovery.failed(20.0);
    check(!recovery.replacement_due(21.9) && recovery.replacement_due(22.0), "two seconds without recovery calls for a new device");
    recovery.replaced(22.0);
    recovery.failed(22.25);
    check(!recovery.replacement_due(23.9) && recovery.replacement_due(24.0), "a replacement that presents nothing is retried after two seconds");
    recovery.replaced(24.0);
    check(!recovery.replacement_due(27.9) && recovery.replacement_due(28.0), "the next retry waits four seconds");
    recovery.replaced(28.0);
    recovery.replaced(36.0);
    recovery.replaced(52.0);
    check(!recovery.replacement_due(67.9) && recovery.replacement_due(68.0), "a lasting loss (lock screen) is retried every sixteen seconds at most");
    recovery.presented();
    recovery.failed(100.0);
    check(!recovery.replacement_due(101.9) && recovery.replacement_due(102.0), "after a presented frame a new loss waits two seconds again");
}
} // namespace

int main() {
    default_and_input();
    minimize_pause_and_restore();
    monitoring_switch();
    independent_maintenance();
    slow_completion();
    renderer_backoff_preserves_services();
    stranded_device_replacement();
    std::printf("Refresh policy: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
