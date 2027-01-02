// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// prepare() and execute() against a simulated machine.
#include "machine.h"
#include "overrides/core_curve.h"
#include "power_relationships.h"

using namespace druta::ui::overrides;
using namespace druta::ui::overrides::fixture;

TEST(transaction_applies_and_restores_one_edit_of_every_group) {
    Machine machine;
    const Original original(machine);
    Json edit = kPowerEdit;
    edit["clock_vf_changes"] = {{"clock_vf.monotonicity", false}};
    edit["named_changes"] = {{kSpeedo, 2100}};
    const Json receipt = prepare(machine.card.gpu, edit, machine);
    CHECK(original.in(machine, true));
    CHECK_EQ(receipt["state"], "prepared");
    CHECK_EQ(receipt["uuid"], "GPU-aaaa");
    std::ifstream backup(path_of(receipt).replace_extension(".rom"), std::ios::binary);
    CHECK(Bytes(std::istreambuf_iterator<char>(backup), {}) == machine.bios);

    machine.quiet();
    const Json applied = machine.run(load_receipt(machine, path_of(receipt)));
    CHECK_EQ(applied["state"], "active");
    CHECK_EQ(applied["ok"], true);
    CHECK_EQ(applied["message"], "Registry overrides active; exact running BIOS image verified; "
                                 "selected driver readbacks verified");
    CHECK_EQ(applied["runtime_verified_fields"], (Json{"power.2.maximum", kSpeedo, "clock_vf.monotonicity"}));
    CHECK_EQ(machine.maximum(), 500000);
    CHECK_EQ(machine.flags[0xA], 0);
    CHECK_EQ(machine.count("write"), 1u);
    CHECK_EQ(machine.count("restart"), 1u);
    CHECK_EQ(machine.count("replay"), 0u);  // no voltage setting is part of this edit
    CHECK_EQ(machine.values.size(), 4u);
    // The undo is on disk and findable before the first registry write.
    const std::vector<std::string> start(machine.log.begin() + 1, machine.log.begin() + 5);
    CHECK_EQ(start, (std::vector<std::string>{"registry", "save", "point", "write"}));

    const Json active = active_receipt(machine, machine.target);
    CHECK(active == applied);
    CHECK_EQ(refusal([&] { prepare(machine.card.gpu, edit, machine); }),
             "The selected settings already match the registry");
    const Json restored = machine.run(active, true);
    CHECK_EQ(restored["state"], "restored");
    CHECK(original.in(machine, false));
    CHECK(active_receipt(machine, machine.target).is_null());
}

TEST(transaction_keeps_fermi_memory_at_the_high_voltage) {
    Machine machine;
    const Json edit{{"memory_voltage_changes", {{"memory_voltage.high", true}}}};
    for (const unsigned generation : {DC_ARCH_TESLA, DC_ARCH_KEPLER, DC_ARCH_MAXWELL, 6u}) {
        machine.card.set_nvml_architecture(generation);
        CHECK(contains(refusal([&] { prepare(machine.card.gpu, edit, machine); }), "Only Fermi"));
    }
    machine.card.set_nvml_architecture(DC_ARCH_FERMI);
    machine.values["Other"] = dword(7);
    const Json before = machine.values;
    const Json active = machine.apply(edit);
    CHECK_EQ(machine.values.at("RmHighFbvddqAlways").dump(), dword(1).dump());
    CHECK_EQ(machine.count("restart"), 1u);
    // The driver does not say what it made of the value, so nothing is claimed about it.
    CHECK(active["runtime_verified_fields"].empty());
    CHECK(!contains(active["message"], "readbacks verified"));
    CHECK_EQ(Json(machine.run(active, true)["state"]), "restored");
    CHECK_EQ(machine.values.dump(), before.dump());

    // Off takes the value away, whatever its case; Restore brings back exactly the one that was there.
    machine.values["rmhighfbvddqalways"] = dword(5);
    const Json off = machine.apply({{"memory_voltage_changes", {{"memory_voltage.high", false}}}});
    CHECK(!machine.values.contains("rmhighfbvddqalways") && machine.values.contains("Other"));
    CHECK_EQ(Json(machine.run(off, true)["state"]), "restored");
    CHECK_EQ(machine.values.at("rmhighfbvddqalways").dump(), dword(5).dump());

    machine.values["rmhighfbvddqalways"] = {{"type", 1}, {"value", "1"}};  // text is no setting of ours
    CHECK(contains(refusal([&] { prepare(machine.card.gpu, edit, machine); }), "not an understood DWORD"));
}

TEST(transaction_stacks_edits_and_undoes_them_in_order) {
    Machine machine;
    const Original original(machine);
    const Json first = machine.apply(kPowerEdit), second = machine.apply(power(520));
    const Json third = machine.apply({{"clock_vf_changes", {{"clock_vf.smoothening", false}}}});
    CHECK_EQ(first["parent"], nullptr);
    CHECK_EQ(second["parent"], first["path"]);
    CHECK_EQ(third["parent"], second["path"]);
    CHECK(third["verify_bios"] == true);  // earlier BIOS records are still in effect
    CHECK_EQ(machine.values.size(), 4u);  // the later record is appended, never merged into the first
    const int maxima[] = {520000, 500000, 450000};
    for (const int maximum : maxima) {
        CHECK_EQ(state_of(machine.run(active_receipt(machine, machine.target), true)), "restored");
        CHECK_EQ(machine.maximum(), maximum);
    }
    CHECK(original.in(machine, false) && active_receipt(machine, machine.target).is_null());
}

TEST(transaction_locks_the_core_clock_curve_and_undoes_it) {
    Machine machine(core_curve_bios());
    const Original original(machine);
    const Json edit{{"changes", {{kBoostLock, true}}}};
    const auto loaded = [&](int index) { return f32(machine.speedo_control, index * 0xA0 + 0x70); };
    CHECK(loaded(1) == 105 && loaded(3) == FLT_MAX);
    const Json applied = machine.apply(edit);
    CHECK_EQ(applied["runtime_verified_fields"], Json{kBoostLock});
    CHECK(loaded(1) == -5 && loaded(3) == 0);
    CHECK_EQ(f32(machine.speedo_control, 0xA0 + 0x6C), -5.0f);
    CHECK_EQ(active_change(machine, kSlot, kBoostLock)["id"], applied["id"]);
    CHECK(active_change(machine, kSlot, "power.2.maximum").is_null());
    CHECK(fixes_core_curve(applied) && !fixes_core_curve(nullptr) && !fixes_core_curve(Json::object()));
    Json capped = applied;
    capped["core_curve_contracts"]["after"]["1"]["minimum"] = -10.0;
    CHECK(!fixes_core_curve(capped));
    CHECK_EQ(loaded(2), 105.0f);
    CHECK_EQ(machine.count("restart"), 1u);
    CHECK_EQ(state_of(machine.run(active_receipt(machine, machine.target), true)), "restored");
    CHECK(original.in(machine, false) && loaded(1) == 105 && loaded(3) == FLT_MAX);
    CHECK(active_change(machine, kSlot, kBoostLock).is_null());

    // A driver that keeps other limits than those of its image: the change is taken back.
    machine.quiet();
    machine.on_observe = [&] {
        if (!machine.count("restart")) return;
        put_f32(machine.speedo_control, 0xA0 + 0x70, 105);
    };
    const Json undone = machine.run(prepare(machine.card.gpu, edit, machine));
    CHECK_EQ(undone["state"], "rolled-back");
    CHECK(contains(undone["message"], "temperature limits the driver loaded"));
    CHECK(original.in(machine, false));
}

TEST(transaction_takes_the_temperature_out_of_an_rtx_20_core_clock) {
    Machine machine(turing_bios());
    machine.card.set_nvml_architecture(6);
    const Original original(machine);
    const Json edit{{"changes", {{kBoostLock, true}}}};
    const auto slope = [&](int row) { return f32(machine.voltage.control, control_at(row) + 0x14); };
    const auto reads = [&](int row) { return machine.voltage.info[info_at(row) + 0x6D]; };
    CHECK(slope(5) == 7.125f && reads(7) == 3 && reads(8) == 4);
    const Json applied = machine.apply(edit);
    CHECK_EQ(applied["runtime_verified_fields"], Json{kBoostLock});
    // Asked for by either name it is the one without the hold, and it ends with the next start of the driver.
    CHECK(applied[kTemperatureOnly] == true && applied[kOneStart] == true && fixes_core_curve(applied));
    CHECK(slope(5) == 0 && slope(9) == 0 && reads(7) == 0 && reads(8) == 2);
    CHECK(slope(10) == -714.2857f);  // the voltage the memory needs still follows the temperature
    CHECK_EQ(state_of(machine.run(active_receipt(machine, machine.target), true)), "restored");
    CHECK(original.in(machine, false) && slope(5) == 7.125f && reads(7) == 3);

    // A driver that loads something else than its image says: the change is taken back.
    machine.quiet();
    machine.on_observe = [&] {
        if (machine.count("restart") == 1) put_f32(machine.voltage.control, control_at(7) + 0x14, -1);
    };
    const Json undone = machine.run(prepare(machine.card.gpu, edit, machine));
    CHECK_EQ(undone["state"], "rolled-back");
    CHECK(contains(undone["message"], "clock equations the driver loaded differ"));
    CHECK(original.in(machine, false));
    machine.on_observe = [] {};

    // Equations that are not those of the BIOS are refused before anything changes.
    put_f32(machine.voltage.control, control_at(5) + 0x14, 7);
    CHECK(contains(refusal([&] { prepare(machine.card.gpu, edit, machine); }), "equation differs from the BIOS"));
    CHECK(original.in(machine, false));
}

TEST(transaction_locks_the_crossbar_and_sys_clock_curves_too) {
    Machine machine(core_curve_bios(105, FLT_MAX, true));
    const Original original(machine);
    const Json edit{{"changes", {{kBoostLock, true}}}};
    const auto reads = [&](int equation) { return machine.voltage.control[control_at(equation) + 0x14]; };
    const auto compares = [&](int equation) { return machine.voltage.info[info_at(equation) + 0x6D]; };
    CHECK(reads(10) == 6 && compares(12) == 6 && reads(13) == 6 && reads(15) == 6);
    const Json applied = machine.apply(edit);
    CHECK_EQ(applied["runtime_verified_fields"], Json{kBoostLock});
    CHECK(reads(10) == 1 && compares(12) == 1 && reads(13) == 1);
    CHECK_EQ(reads(15), 6);  // the voltage the memory needs
    CHECK(fixes_core_curve(applied));
    CHECK_EQ(state_of(machine.run(active_receipt(machine, machine.target), true)), "restored");
    CHECK(original.in(machine, false) && reads(10) == 6 && compares(12) == 6);

    // Two parts of the edit the driver may ignore: the change is taken back.
    for (const bool term : {true, false}) {
        machine.quiet();
        machine.on_observe = [&] {
            if (machine.count("restart") != 1) return;
            if (term) machine.voltage.control[control_at(13) + 0x14] = 6;
            else machine.voltage.info[info_at(12) + 0x6D] = 6;
        };
        const Json undone = machine.run(prepare(machine.card.gpu, edit, machine));
        CHECK_EQ(undone["state"], "rolled-back");
        CHECK(contains(undone["message"], "clock equations the driver loaded differ"));
        CHECK(original.in(machine, false));
    }
    machine.on_observe = [] {};

    // A driver whose equations are not those of the BIOS is refused before anything changes.
    machine.voltage.info[info_at(12) + 0x6D] = 2;
    CHECK(contains(refusal([&] { prepare(machine.card.gpu, edit, machine); }), "equation differs from the BIOS"));
}

namespace {
const Json kBoostEdit{{"changes", {{kBoostLock, true}}}};
Json with_boost(Json edit) {
    edit["changes"][kBoostLock] = true;
    return edit;
}
// Undoes the newest change, one after the other, as Druta offers them.
int undo_everything(Machine& machine) {
    int undone = 0;
    for (Json receipt; !(receipt = recovery_receipt(machine, kSlot)).is_null() && undone < 5; ++undone) {
        machine.quiet();
        const Json restored = machine.run(receipt, true);
        if (!CHECK(restored["state"] == "restored")) std::printf("  %s\n", restored["message"].dump().c_str());
    }
    return undone;
}
}  // namespace

// A BIOS change while the boost runs, and both at once: one restart loads both, and only the boost ends with
// the next start of the driver.
TEST(transaction_loads_a_bios_change_together_with_the_boost) {
    const auto cap = [](Machine& machine) { return f32(machine.speedo_control, 0xA0 + 0x70); };
    for (const bool running : {true, false}) {
        Machine machine(core_curve_bios());
        const Json below = machine.apply(kPowerEdit);
        const Original original(machine);
        Json boost = kBoostEdit;
        boost[kTemperatureOnly] = true;
        Json edit = power(520);
        Json first;
        if (running) first = machine.apply(boost);
        else (edit = with_boost(edit))[kTemperatureOnly] = true;
        machine.quiet();
        const Json applied = machine.apply(edit);
        CHECK_EQ(machine.count("restart"), 1u);
        CHECK(!applied["changes"].contains(kBoostLock) && !applied.contains(kLayer) && !applied.contains(kOneStart));
        CHECK(contains(applied["message"], "a restart of Windows ends Temp Boost"));
        CHECK(machine.maximum() == 520000 && cap(machine) == -5.0f);
        CHECK(machine.values == applied["after"] && machine.values != original.values);
        // The boost is the newest change, above the edit and what was there before.
        const Json layer = active_receipt(machine, machine.target);
        CHECK(layer[kOneStart] == true && layer[kTemperatureOnly] == true && fixes_core_curve(layer));
        CHECK(layer["parent"] == applied["path"] && applied["parent"] == below["path"]);
        CHECK_EQ(layer["id"], active_change(machine, kSlot, kBoostLock)["id"]);
        if (running) CHECK_EQ(state_of(load_receipt(machine, path_of(first))), "restored");
        end_unloaded(machine.card.gpu, machine);
        CHECK_EQ(active_receipt(machine, machine.target)["id"], layer["id"]);

        // Another change on top of both, then the driver starts again: the changes stay, the boost ends.
        const Json more = machine.apply(power(530));
        CHECK(machine.maximum() == 530000 && cap(machine) == -5.0f && more["parent"] == applied["path"]);
        machine.boot();
        CHECK(machine.maximum() == 530000 && cap(machine) == 105.0f);
        end_unloaded(machine.card.gpu, machine);
        CHECK_EQ(active_receipt(machine, machine.target)["id"], more["id"]);
        CHECK_EQ(state_of(machine.run(active_receipt(machine, machine.target), true)), "restored");
        CHECK(machine.maximum() == 520000);

        // Turned on again and off: only the boost goes.
        machine.apply(kBoostEdit);
        CHECK_EQ(state_of(machine.run(active_receipt(machine, machine.target), true)), "restored");
        CHECK(machine.maximum() == 520000 && cap(machine) == 105.0f);
        CHECK_EQ(state_of(machine.run(active_receipt(machine, machine.target), true)), "restored");
        CHECK(original.in(machine, false));
        CHECK_EQ(undo_everything(machine), 1);
    }
}

// The window asks it whether to hold the clock after the restart: only for a boost that is newly turned on.
TEST(transaction_names_the_boost_that_an_edit_turns_on) {
    Machine machine(core_curve_bios());
    CHECK(new_boost(prepare(machine.card.gpu, power(520), machine), machine).is_null());
    CHECK(new_boost(prepare(machine.card.gpu, kBoostEdit, machine), machine)["changes"][kBoostLock] == true);
    Json both = with_boost(power(520));
    both[kTemperatureOnly] = true;
    const Json layer = new_boost(prepare(machine.card.gpu, both, machine), machine);
    CHECK(fixes_core_curve(layer) && layer[kTemperatureOnly] == true);
    machine.apply(both);
    CHECK(new_boost(prepare(machine.card.gpu, power(530), machine), machine).is_null());
}

// A recovery without the window undoes what the registry holds, not the boost that ends by itself.
TEST(transaction_recovery_skips_the_boost_of_one_start) {
    Machine machine(core_curve_bios());
    const Original original(machine);
    const Json edit = machine.apply(with_boost(power(520)));
    const Json boost = active_receipt(machine, machine.target);
    const Json left = without_one_start(boost, machine);
    CHECK_EQ(left["id"], edit["id"]);
    CHECK_EQ(state_of(load_receipt(machine, path_of(boost))), "restored");
    CHECK_EQ(active_receipt(machine, machine.target)["id"], edit["id"]);
    CHECK_EQ(state_of(machine.run(left, true)), "restored");
    CHECK(original.in(machine, false) && active_receipt(machine, machine.target).is_null());
    // On its own it is all there is to undo.
    const Json alone = machine.apply(kBoostEdit);
    CHECK_EQ(without_one_start(alone, machine)["id"], alone["id"]);
}

// Changes that the crossbar and SYS curves, the driver flags and the voltage inputs are part of.
TEST(transaction_loads_other_kinds_of_changes_below_the_boost) {
    Machine machine(core_curve_bios(105, FLT_MAX, true));
    const Original original(machine);
    const auto reads = [&](int equation) { return machine.voltage.control[control_at(equation) + 0x14]; };
    machine.apply(kBoostEdit);
    const Json edits[] = {power(520), {{"clock_vf_changes", {{"clock_vf.smoothening", false}}}}, {{"named_changes", {{kSpeedo, 2100}}}}};
    for (const Json& edit : edits) {
        const Json applied = machine.apply(edit);
        CHECK(reads(10) == 1 && reads(13) == 1 && machine.values == applied["after"]);
        CHECK(fixes_core_curve(active_receipt(machine, machine.target)));
    }
    CHECK_EQ(undo_everything(machine), 4);
    CHECK(original.in(machine, false) && reads(10) == 6);
    // What replaces the whole image or checks every input of the model stays separate, and says what to do.
    const Json iddq{{"named_changes", {{"RmPmgrIddqNvvddOverride", 19500}}}};
    CHECK(contains(refusal([&] { prepare(machine.card.gpu, [&] { Json both = iddq; both["changes"][kBoostLock] = true; return both; }(), machine); }),
                   "Apply this change first, then turn on Boost Lock+"));
    machine.apply(kBoostEdit);
    CHECK(contains(refusal([&] { prepare(machine.card.gpu, iddq, machine); }), "For this change, first turn off Boost Lock+"));
    CHECK(contains(refusal([&] { prepare(machine.card.gpu, kBoostEdit, machine); }), "is on already"));
}

// The change and its boost are one step: without a crash both are there or neither is, and after a crash at
// any point everything can be undone.
TEST(transaction_undoes_a_change_with_the_boost_after_every_interruption) {
    for (const bool running : {true, false}) {
        Machine machine(core_curve_bios());
        const Original original(machine);
        const auto prepared = [&] {
            if (running) machine.apply(kBoostEdit);
            const Json receipt = prepare(machine.card.gpu, running ? power(520) : with_boost(power(520)), machine);
            machine.quiet();
            return receipt;
        };
        CHECK_EQ(state_of(machine.run(prepared())), "active");
        const std::vector<std::string> calls = machine.log;
        CHECK_EQ(undo_everything(machine), 2);
        for (const Break& stop : interruptions(calls)) {
            const std::string where = describe(stop, calls), &call = calls[static_cast<std::size_t>(stop.at) - 1];
            const Json receipt = prepared();
            machine.stop = stop;
            Json result;
            try {
                result = machine.run(receipt);
            } catch (const Crash&) {
            }
            CHECK(machine.count("restart") <= 2);
            if (!stop.crash) {
                const bool applied = result["state"] == "active";
                // A failed read is repeated. After the restart a failed write or save only keeps the boost in the registry.
                if (!CHECK(applied ? call != "restart" && call != "registry"
                                   : machine.values == original.values && machine.maximum() == 450000))
                    std::printf("  %s after %s: %s\n", result["state"].dump().c_str(), where.c_str(), result["message"].dump().c_str());
                if (applied) CHECK(machine.maximum() == 520000 && f32(machine.speedo_control, 0xA0 + 0x70) == -5.0f);
            }
            machine.quiet();
            undo_everything(machine);
            if (!CHECK(original.in(machine, false) && recovery_receipt(machine, kSlot).is_null())) std::printf("  after %s\n", where.c_str());
        }
    }
}

// The next start of the driver, for example after a crash, is without it.
TEST(transaction_boost_lock_lasts_for_one_start_of_the_driver) {
    const Json edit{{"changes", {{kBoostLock, true}}}};
    Machine machine(core_curve_bios());
    const Json below = machine.apply(kPowerEdit);
    const Original original(machine);
    const Json applied = machine.apply(edit);
    CHECK(applied[kOneStart] == true && machine.values == original.values && machine.running != original.running);
    CHECK(contains(applied["message"], "a restart of Windows ends it"));
    CHECK(!below.contains(kOneStart) && !applied.contains(kTemperatureOnly));

    // While it is loaded it stays listed, and the BIOS that other changes start from is not the one of the registry.
    end_unloaded(machine.card.gpu, machine);
    CHECK_EQ(active_change(machine, kSlot, kBoostLock)["id"], applied["id"]);
    // What cannot be read now decides nothing.
    machine.boot();
    const Bytes rom = machine.running;
    machine.running.resize(16);
    end_unloaded(machine.card.gpu, machine);
    CHECK_EQ(active_change(machine, kSlot, kBoostLock)["id"], applied["id"]);
    machine.running = rom;
    // The driver started again: nothing is left of it, and the change below is the active one.
    CHECK(original.in(machine, false));
    end_unloaded(machine.card.gpu, machine);
    CHECK(active_change(machine, kSlot, kBoostLock).is_null());
    CHECK_EQ(active_receipt(machine, machine.target)["id"], below["id"]);
    CHECK_EQ(state_of(load_receipt(machine, path_of(applied))), "restored");

    // Temp Boost is the same change under its own name.
    Json temperature = edit;
    temperature[kTemperatureOnly] = true;
    const Json second = machine.apply(temperature);
    CHECK(second[kTemperatureOnly] == true && second[kOneStart] == true && fixes_core_curve(second));
    CHECK(contains(refusal([&] { prepare(machine.card.gpu, edit, machine); }), "is on already"));
    CHECK_EQ(state_of(machine.run(active_receipt(machine, machine.target), true)), "restored");
    CHECK(original.in(machine, false));

    // A registry that cannot be written back keeps the change, and the message says so.
    machine.quiet();
    machine.on_write = [&] { if (machine.count("write") == 1) fail("denied"); };
    const Json kept = machine.apply(edit);
    machine.on_write = [] {};
    CHECK(!kept.contains(kOneStart) && contains(kept["message"], "also stays after a restart of Windows"));
    machine.quiet();
    CHECK(machine.values != original.values);
    CHECK_EQ(state_of(machine.run(active_receipt(machine, machine.target), true)), "restored");
    CHECK(original.in(machine, false));
}

TEST(transaction_undoes_every_edit_in_one_go) {
    Machine machine(core_curve_bios());
    const Original original(machine);
    machine.apply(kPowerEdit);
    machine.apply({{"clock_vf_changes", {{"clock_vf.smoothening", false}}}});
    machine.apply({{"changes", {{kBoostLock, true}}}});
    CHECK(!active_change(machine, kSlot, "power.2.maximum").is_null());  // below the newest one
    const Applied applied(machine);
    machine.quiet();
    Json last = restore_all(active_receipt(machine, machine.target), machine);
    CHECK_EQ(state_of(last), "restored");
    CHECK_EQ(machine.count("restart"), 3u);
    CHECK(original.in(machine, false) && active_receipt(machine, machine.target).is_null());

    // One that fails or needs a reboot ends it; the ones below stay for the next time.
    for (const Restart& outcome : {Restart{false, false, "refused"}, Restart{false, true, "reboot"}}) {
        applied.again(machine);
        machine.on_restart = [&] {
            if (machine.count("restart") == 2) machine.outcome = outcome;
        };
        last = restore_all(active_receipt(machine, machine.target), machine);
        CHECK_EQ(last["ok"], false);
        CHECK(contains(last["changes"].dump() + last["clock_vf_changes"].dump(), "smoothening"));
        CHECK_EQ(machine.count("restart"), 2u);
        machine.on_restart = [] {};
        machine.outcome = {true, false, "Restart completed"};
        CHECK(!active_receipt(machine, machine.target).is_null());
        machine.quiet();
        CHECK_EQ(state_of(restore_all(active_receipt(machine, machine.target), machine)), "restored");
        CHECK(original.in(machine, false) && active_receipt(machine, machine.target).is_null());
    }
}

TEST(transaction_moves_the_power_limits_of_the_connector_too) {
    // One simulated card at a time.
    const auto rom = [](std::vector<SetLimit> limits) {
        return voltage_rom(8).add(kPointersP + 0xF4, 0x21, kLimitSets, limit_sets(limits)).bytes();
    };
    {
        Machine machine(rom({{6, 2, false, 300000}, {7, 2, false, 450000}, {7, 2, true, 360000}}));
        const Original original(machine);
        const Json first = machine.apply(power(500));
        CHECK_EQ(machine.maximum(), 500000);
        CHECK(first["changes"] == power(500)["changes"]);  // what the user asked for
        machine.apply({{"changes", {{"power.2.maximum", 520000}, {"power.2.default", 510000}}}});
        CHECK_EQ(machine.maximum(), 520000);
        CHECK_EQ(machine.driver.policies.at(2).standard, 510000u);
        CHECK_EQ(u32(machine.running, kLimitSets + kFirstLimitSet + 73 * 6 + 6), 300000u);  // another state
        for (int i = 0; i < 2; ++i)
            CHECK_EQ(state_of(machine.run(active_receipt(machine, machine.target), true)), "restored");
        CHECK(original.in(machine, false));
    }
    {   // Lowered to the values of another state, a second edit still changes only the state in use.
        Machine machine(rom({{6, 2, false, 300000}, {7, 2, false, 450000}, {7, 2, true, 360000}}));
        const Original original(machine);
        machine.apply({{"changes", {{"power.2.maximum", 300000}, {"power.2.default", 300000}}}});
        machine.apply({{"clock_vf_changes", {{"clock_vf.smoothening", false}}}});
        machine.apply(power(500));
        CHECK_EQ(machine.maximum(), 500000);
        CHECK_EQ(u32(machine.running, kLimitSets + kFirstLimitSet + 73 * 6 + 6), 300000u);
        for (int i = 0; i < 3; ++i)
            CHECK_EQ(state_of(machine.run(active_receipt(machine, machine.target), true)), "restored");
        CHECK(original.in(machine, false));
    }
    {   // A lost older receipt does not stop the next edit.
        Machine machine(rom({{7, 2, false, 450000}, {7, 2, true, 360000}}));
        const Json first = machine.apply({{"clock_vf_changes", {{"clock_vf.smoothening", false}}}});
        machine.apply(kStartupEdit);
        std::filesystem::remove(path_of(first));
        machine.apply(power(500));
        CHECK_EQ(machine.maximum(), 500000);
    }
    {   // Lowering the default of the policy never raises the maximum of the state.
        Machine machine(rom({{7, 2, false, 300000}}));
        machine.apply({{"changes", {{"power.2.default", 350000}}}});
        CHECK_EQ(machine.maximum(), 300000);
    }
    {   // A state with nothing but a maximum, below the default of the policy.
        Machine machine(rom({{7, 2, false, 300000}}));
        const Original original(machine);
        CHECK_EQ(machine.maximum(), 300000);
        machine.apply({{"changes", {{"power.2.maximum", 290000}, {"power.2.default", 280000}}}});
        CHECK_EQ(machine.maximum(), 290000);
        CHECK_EQ(machine.driver.policies.at(2).standard, 280000u);
        machine.apply({{"changes", {{"power.2.maximum", 470000}, {"power.2.default", 460000}}}});
        CHECK_EQ(machine.maximum(), 470000);
        CHECK_EQ(machine.driver.policies.at(2).standard, 460000u);
        for (int i = 0; i < 2; ++i)
            CHECK_EQ(state_of(machine.run(active_receipt(machine, machine.target), true)), "restored");
        CHECK(original.in(machine, false));
    }
    {   // The policy allows this default; the set has to follow.
        Machine machine(rom({{7, 2, false, 400000}, {7, 2, true, 360000}}));
        CHECK_EQ(machine.maximum(), 400000);
        machine.apply({{"changes", {{"power.2.default", 420000}}}});
        CHECK_EQ(machine.maximum(), 420000);
        CHECK_EQ(machine.driver.policies.at(2).standard, 420000u);
    }
    {   // Without a set for the state the driver found, the limits of the policy count.
        Machine machine(rom({{6, 2, false, 300000}}));
        machine.apply(power(500));
        CHECK_EQ(machine.maximum(), 500000);
    }
}

TEST(transaction_changes_the_number_of_fan_outputs) {
    Machine machine(spare_fan_bios(voltage_rom(8)));
    const Original original(machine);
    for (const int count : {3, 1}) {
        machine.apply({{"changes", {{"fan.channels", count}}}});
        CHECK_EQ(field_of(inspect_bios(machine.running), "fan.channels")["current"], count);
        CHECK_EQ(state_of(machine.run(active_receipt(machine, machine.target), true)), "restored");
        CHECK(original.in(machine, false));
    }
    CHECK_EQ(refusal([&] { prepare(machine.card.gpu, {{"changes", {{"fan.channels", 3}, {"fan.0.rpm_maximum", 3100}}}}, machine); }),
             "Apply the number of fan outputs separately from other fan settings");
}

TEST(crash_anywhere_keeps_the_original_settings) {
    Machine machine;
    interrupt_everywhere(machine, kPowerEdit, false);
}
TEST(crash_anywhere_keeps_the_voltage_requests) {
    Machine machine;
    interrupt_everywhere(machine, kStartupEdit, true);
}

TEST(transaction_without_disk_space_keeps_the_original_settings) {
    for (const Json& edit : {kPowerEdit, kStartupEdit}) {
        Machine machine;
        const Original original(machine);
        const Json receipt = prepare(machine.card.gpu, edit, machine);
        machine.quiet();
        machine.run(receipt);
        const std::vector<std::string> calls = machine.log;
        check_recovery(machine, original, edit == kStartupEdit, "the whole run");
        for (int at = 1; at <= static_cast<int>(calls.size()); ++at) {
            const std::string& call = calls[static_cast<std::size_t>(at) - 1];
            if (call != "save" && call != "point") continue;
            machine.quiet();
            machine.stop.at = at;
            machine.stop.disk_full = true;
            const Json result = machine.run(receipt);
            CHECK_EQ(result["ok"], false);
            CHECK(machine.values == original.values);
            CHECK(result["journal_errors"].is_array());
            check_recovery(machine, original, edit == kStartupEdit, "a full disk at " + std::to_string(at));
        }
    }
}

TEST(crash_during_a_rollback) {
    Machine machine;
    const Original original(machine);
    const Json receipt = prepare(machine.card.gpu, kPowerEdit, machine);
    machine.quiet();
    machine.run(receipt);
    const std::vector<std::string> calls = machine.log;
    check_recovery(machine, original, false, "the whole run");
    for (Break stop : interruptions(calls)) {
        if (stop.crash) continue;
        for (stop.crash_at = stop.at + 1;; ++stop.crash_at) {
            machine.quiet();
            machine.stop = stop;
            bool crashed = false;
            try {
                machine.run(receipt);
            } catch (const Crash&) {
                crashed = true;
            }
            check_recovery(machine, original, false,
                           describe(stop, calls) + ", then a crash at call " + std::to_string(stop.crash_at));
            if (!crashed) break;
        }
    }
}

TEST(crash_during_a_restore_never_brings_the_override_back) {
    Machine machine;
    interrupt_restore(machine, kPowerEdit, false);
}

TEST(transaction_reports_why_an_apply_was_undone) {
    Machine machine;
    const Original original(machine);
    const auto attempt = [&](const std::function<void()>& arrange) {
        const Json receipt = prepare(machine.card.gpu, kPowerEdit, machine);
        machine.quiet();
        arrange();
        const Json result = machine.run(receipt);
        CHECK_EQ(result["ok"], false);
        CHECK(machine.values == original.values);
        CHECK(load_receipt(machine, path_of(result)) == result);
        machine.loads = [](Bytes image) { return image; };
        machine.on_restart = [] {};
        machine.outcome = {true, false, "Restart completed"};
        machine.driver.policies[3].channel = 0;
        return result;
    };
    // A driver that loads something else is only believed about the image it runs.
    Json result = attempt([&] {
        machine.loads = [&](Bytes image) {
            if (image != machine.bios) image[policy_at(5) + 13] ^= 1;
            return image;
        };
    });
    CHECK_EQ(result["message"], "The driver did not load exactly the expected BIOS image; "
                                "previous registry and running image restored");
    CHECK_EQ(result["state"], "rolled-back");
    CHECK_EQ(machine.count("restart"), 2u);

    result = attempt([&] { machine.on_restart = [&] { machine.driver.policies[3].channel ^= 1; }; });
    CHECK(contains(result["message"], "unselected policy 3 metadata changed"));

    // The rollback is held to the same checks: the edited image is still loaded, then another driver state.
    result = attempt([&] {
        machine.on_restart = [&] {
            if (machine.count("restart") == 1) machine.outcome = {false, false, "The restart was refused"};
            else machine.outcome = {true, false, "Restart completed"}, machine.loads = [edited = machine.running](Bytes) {
                Bytes image = edited;
                put32(image, policy_at(2) + 21, 500000);
                return image;
            };
        };
    });
    CHECK(contains(result["message"], "recovery required: Rollback image differs from the captured original"));
    CHECK_EQ(result["state"], "recovery-required");
    CHECK(machine.values == original.values);
    check_recovery(machine, original, false, "a rollback to another image");
    result = attempt([&] {
        machine.on_restart = [&] {
            if (machine.count("restart") == 1) machine.outcome = {false, false, "The restart was refused"};
            else machine.outcome = {true, false, "Restart completed"}, machine.driver.policies[3].channel ^= 1;
        };
    });
    CHECK(contains(result["message"], "The restart was refused; recovery required: "));
    CHECK(contains(result["message"], "unselected policy 3 metadata changed"));
    CHECK_EQ(result["state"], "recovery-required");
    check_recovery(machine, original, false, "a rollback to another driver state");

    // Windows wants a reboot: the registry is original again, and no second restart is tried.
    result = attempt([&] { machine.outcome = {false, true, "Windows requested a reboot"}; });
    CHECK_EQ(result["message"], "Windows requested a reboot; recovery required: Registry restored; "
                                "Windows requested reboot, which was not performed");
    CHECK_EQ(result["state"], "recovery-required");
    CHECK_EQ(result["reboot_required"], true);
    CHECK_EQ(machine.count("restart"), 1u);
    CHECK_EQ(machine.count("observe"), 1u);
    check_recovery(machine, original, false, "a requested reboot");

    result = attempt([&] { machine.outcome = {false, false, "The restart was refused"}; });
    CHECK_EQ(result["state"], "recovery-required");
    CHECK_EQ(machine.count("restart"), 2u);
    CHECK(!recovery_receipt(machine, kSlot).is_null());
    check_recovery(machine, original, false, "a refused restart");
    CHECK(original.in(machine, false));
}

TEST(transaction_repeats_reads_within_a_bound) {
    Machine machine;
    const Original original(machine);
    const auto attempt = [&](int unreadable, const char* state) {
        const Json receipt = prepare(machine.card.gpu, kPowerEdit, machine);
        machine.quiet();
        machine.on_restart = [&, unreadable] { machine.unreadable = unreadable; };
        const Json result = machine.run(receipt);
        machine.on_restart = [] {};
        CHECK_EQ(result["state"], state);
        return result;
    };
    attempt(7, "active");
    CHECK_EQ(machine.pauses, 7);
    CHECK_EQ(machine.count("restart"), 1u);
    check_recovery(machine, original, false, "slow reads");

    const Json result = attempt(1000, "recovery-required");
    CHECK(contains(result["message"], "Fresh driver read failed: The driver is still starting; recovery required"));
    CHECK_EQ(machine.count("restart"), 2u);
    CHECK_EQ(machine.count("observe"), 17u);
    CHECK(machine.values == original.values);
    check_recovery(machine, original, false, "no reads at all");

    // One observation of the snapshot is late. The others are read again with it.
    const Json receipt = prepare(machine.card.gpu, {{"named_changes", {{kSpeedo, 2100}}}}, machine);
    void* const variables = machine.card.nvapi[0x5D387298];
    machine.quiet();
    machine.on_restart = [&] {
        machine.card.nvapi[0x5D387298] = fake::bind<int(void*, void*)>([](void*, void*) { return -1; });
    };
    machine.on_observe = [&] {
        if (machine.pauses == 3) machine.card.nvapi[0x5D387298] = variables;
    };
    CHECK_EQ(state_of(machine.run(receipt)), "active");
    CHECK_EQ(machine.pauses, 3);
}

TEST(transaction_keeps_outside_registry_changes_and_refuses_conflicts) {
    Machine machine;
    const Json original = machine.values, other = dword(7);
    const Json active = machine.apply(kPowerEdit);
    machine.values["RmPerfLimitsOverride"] = other;  // set by another program meanwhile
    CHECK_EQ(state_of(machine.run(active, true)), "restored");
    Json expected = original;
    expected["RmPerfLimitsOverride"] = other;
    CHECK(machine.values == expected);
    machine.values = original;

    // The record was replaced: whose bytes would the undo remove?
    const Json again = machine.apply(kPowerEdit);
    machine.values[kRecord]["value"] = "00";
    const Json conflict = machine.values;
    machine.quiet();
    const Json refused = machine.run(again, true);
    CHECK_EQ(refused["ok"], false);
    CHECK(machine.values == conflict);
    CHECK_EQ(machine.count("write"), 0u);
    CHECK_EQ(machine.count("restart"), 0u);
    machine.values = again["after"];
    CHECK_EQ(state_of(machine.run(again, true)), "restored");

    // Between the comparison and the write, and between the write and the rollback.
    const Json receipt = prepare(machine.card.gpu, kPowerEdit, machine);
    machine.quiet();
    machine.on_write = [&] {
        if (machine.count("write") == 0) machine.values["RmPerfLimitsOverride"] = other;
    };
    CHECK_EQ(state_of(machine.run(receipt)), "rolled-back");
    CHECK(machine.values == expected && !machine.count("restart"));  // the driver never saw the edit
    machine.on_write = [] {};
    machine.values = original;
    machine.quiet();
    machine.outcome = {false, false, "The restart was refused"};
    machine.on_restart = [&] {
        if (machine.count("restart") == 1) machine.values[kRecord]["value"] = "00";
    };
    const Json stuck = machine.run(receipt);
    CHECK_EQ(stuck["state"], "recovery-required");
    CHECK_EQ(machine.values[kRecord]["value"], "00");
    CHECK_EQ(machine.count("write"), 1u);
    CHECK(recovery_receipt(machine, kSlot)["path"] == receipt["path"]);
}

TEST(transaction_refuses_an_altered_or_used_receipt_before_any_write) {
    Machine machine;
    const Original original(machine);
    Json edit = kPowerEdit;
    edit["clock_vf_changes"] = {{"clock_vf.monotonicity", false}};
    edit["named_changes"] = {{kSpeedo, 2100}};
    const Json receipt = prepare(machine.card.gpu, edit, machine);
    const auto refused = [&](const std::string& what, const Json& altered) {
        machine.quiet();
        const Json result = machine.run(altered);
        const std::string state = altered.value("state", "");
        if (!CHECK(result["ok"] == false && result["state"] == (state.empty() || state == "prepared" ? "failed" : state) &&
                   !machine.count("write") &&
                   !machine.count("restart") && !machine.count("replay") && original.in(machine, true)))
            std::printf("  altered %s: %s\n", what.c_str(), result["message"].dump().c_str());
        machine.quiet();
        std::filesystem::remove(path_of(altered));
    };
    for (const char* state : {"active", "restored", "rolled-back", "failed", "recovery-required"}) {
        Json used = receipt;
        used["state"] = state;
        refused(state, used);
    }
    const std::pair<const char*, Json> alterations[] = {
        {"/changes/power.2.maximum", 510000},
        {"/changes/power.3.maximum", 510000},
        {"/changes/clock.0.maximum", 1},
        {"/changes", Json::object()},
        {"/clock_vf_changes/clock_vf.monotonicity", true},
        {"/clock_vf_changes/clock_vf.smoothening", false},
        {"/clock_vf_contracts", Json::object()},
        {"/clock_vf_contracts/clock_vf.monotonicity/after", true},
        {"/named_changes/RMHwSpeedoOverride", 2150},
        {"/model_contracts", Json::object()},
        {"/model_contracts/RMHwSpeedoOverride/label", "Other"},
        {"/policy_contracts", Json::object()},
        {"/policy_contracts/power.2.maximum/before_bounds/maximum", 460000},
        {"/policy_contracts/power.2.maximum/after_bounds/default", 360001},
        {"/policy_contracts/power.2.maximum/schema", 3},
        {"/clock_bios_contract_version", 2},
        {"/fan_stop_contract_version", 2},
        {"/lpwr_contract_version", 7},
        {"/voltage_startup_contracts", {{"schema", 1}}},
        {"/voltage_replay_contracts", {{"schema", 1}, {"before", Json::object()}}},
        {"/startup_changes", {{kStartupField, true}}},
        {"/pstate_changes", {{"pstates.all_editable", true}}},
        {"/plan/patches", Json::array()},
        {"/plan/patches/0/after", "0000"},
        {"/plan/patches/0/offset", 14618},
        {"/plan/baseline_sha256", std::string(64, '0')},
        {"/plan/expected_sha256", std::string(64, '0')},
        {"/before", Json::object()},
        {"/before/EnableGpuFirmware/value", 0x11},
        {"/after", Json::object()},
        {"/after/romOverride00/value", "00"},
        {"/after/EnableGpuFirmware/value", 0x11},
        {"/before_image_sha256", std::string(64, '0')},
        {"/after_image_sha256", std::string(64, '0')},
        {"/verify_bios", false},
        {"/target/slot", "0000:02:00.0"},
        {"/target/driver_key", "SYSTEM\\Class\\0002"},
        {"/target/instance_id", machine.target.instance_id + "2"},
        {"/firmware_selector_policy", "legacy-enable"},
    };
    for (const auto& [where, value] : alterations) {
        Json altered = receipt;
        altered[Json::json_pointer(where)] = value;
        if (altered != receipt) refused(where, altered);
        else CHECK_EQ(where, "nothing altered");
    }
    CHECK_EQ(state_of(machine.run(receipt)), "active");
}

TEST(transaction_writes_nothing_when_the_preview_is_out_of_date) {
    Machine machine;
    const Json receipt = prepare(machine.card.gpu, kPowerEdit, machine);
    const auto refused = [&](const char* message, const std::function<void()>& change) {
        const Json values = machine.values;
        const Bytes running = machine.running;
        machine.quiet();
        change();
        const Json present = machine.values, result = machine.run(receipt);
        if (!CHECK(contains(result["message"], message))) std::printf("  %s\n", result["message"].dump().c_str());
        CHECK_EQ(result["state"], "failed");
        CHECK(machine.values == present && machine.count("write") + machine.count("restart") == 0);
        CHECK(active_receipt(machine, machine.target).is_null());
        machine.values = values;
        machine.running = running;
        machine.target.slot = kSlot;
        machine.driver.policies[2].maximum = 450000;
    };
    refused("The running BIOS changed after the preview", [&] { machine.running[policy_at(5) + 13] ^= 1; });
    refused("power.2.maximum", [&] { machine.driver.policies[2].maximum = 460000; });
    refused("Registry settings differ from the saved transaction",
            [&] { machine.values["RmPerfLimitsOverride"] = dword(1); });
    refused("Selected GPU or its driver registry mapping changed", [&] { machine.target.slot = "0000:02:00.0"; });
    refused("Fresh driver read failed", [&] { machine.unreadable = 8; });
    CHECK_EQ(state_of(machine.run(receipt)), "active");
}

TEST(transaction_refuses_settings_waiting_in_the_registry) {
    Machine machine;
    const Json original = machine.values, active = machine.apply(kPowerEdit);
    const Json record = machine.values[kRecord];
    CHECK_EQ(state_of(machine.run(active, true)), "restored");
    const std::size_t files = static_cast<std::size_t>(
        std::distance(std::filesystem::directory_iterator(machine.directory()), std::filesystem::directory_iterator()));
    const auto refused = [&](const char* name, const Json& value, const Json& edit) {
        machine.values = original;
        machine.values[name] = value;  // written by something else, not loaded yet
        CHECK(refusal([&] { prepare(machine.card.gpu, edit, machine); }) != "accepted");
    };
    const Json flag{{"clock_vf_changes", {{"clock_vf.smoothening", false}}}};
    for (const Json& edit : {power(510), flag}) {
        refused(kRecord, record, edit);
        refused("romOverride01", record, edit);
        refused("vbios", {{"type", kBinary}, {"value", "55aa"}}, edit);
        refused(kFlags, dword(3), edit);
        refused(kSpeedo, dword(2100), edit);
    }
    machine.values = original;
    CHECK_EQ(refusal([&] { prepare(machine.card.gpu, Json::object(), machine); }), "No changes selected");
    // A startup adjustment stands alone, and a refused preview leaves no receipt.
    Json both = kPowerEdit;
    both["startup_changes"] = kStartupEdit["startup_changes"];
    CHECK(contains(refusal([&] { prepare(machine.card.gpu, both, machine); }), "separately"));
    both = kCeiling;
    both["clock_vf_changes"] = flag["clock_vf_changes"];
    CHECK(contains(refusal([&] { prepare(machine.card.gpu, both, machine); }), "separately"));
    CHECK_EQ(static_cast<std::size_t>(std::distance(std::filesystem::directory_iterator(machine.directory()),
                                                    std::filesystem::directory_iterator())), files);

    // Druta's own state and the registry disagree: something else removed the edit.
    machine.apply(kPowerEdit);
    machine.values = original;
    machine.boot();
    CHECK(contains(refusal([&] { prepare(machine.card.gpu, power(520), machine); }), "last saved state"));
}

TEST(transaction_restore_never_sends_requests_from_before) {
    const Json minimum{{"changes", {{"voltage.0.VMIN", 756250}}}};
    using Offsets = decltype(Machine().voltage.offsets);
    for (const Json& edit : {kCeiling, minimum}) {
        // The first restore dies before it has read the present requests.
        Machine machine;
        const Json active = machine.apply(edit);
        machine.voltage.offsets = {};
        machine.voltage.boost = 0;
        machine.quiet();
        machine.on_observe = [] { throw Crash{}; };
        try { machine.run(active, true); } catch (const Crash&) {}
        machine.on_observe = [] {};
        CHECK_EQ(state_of(machine.run(recovery_receipt(machine, kSlot), true)), "restored");
        CHECK(machine.voltage.boost == 0 && machine.voltage.offsets == Offsets{});
    }
    {   // After a restart only the driver's own adjustment is left of what the edit captured.
        Machine machine;
        machine.voltage.offsets = {};
        machine.voltage.offsets[1][0] = 25000;
        machine.voltage.boost = 0;
        const Json active = machine.apply(kStartupEdit);
        machine.boot();
        const Json restored = machine.run(active, true);
        CHECK_EQ(restored["state"], "restored");
        CHECK(contains(restored["message"], "no voltage boost or rail offsets were sent again"));
        CHECK(machine.voltage.boost == 0 && machine.voltage.offsets == Offsets{});
    }
    {   // A receipt of an older version holds no requests: the present ones still survive.
        Machine machine;
        const Original original(machine);
        Json active = machine.apply(minimum);
        active["voltage_replay_contracts"] = Json::object();
        machine.save(path_of(active), active);
        CHECK_EQ(state_of(machine.run(load_receipt(machine, path_of(active)), true)), "restored");
        CHECK(machine.voltage.boost == original.boost && machine.voltage.offsets == original.offsets);
    }
    for (const Json& edit : {kCeiling, minimum}) {  // no setter: nothing can be sent, and the message says so
        Machine machine;
        machine.voltage.offsets = {};
        machine.voltage.boost = 0;
        machine.card.nvapi.erase(fake::id::VoltRailsCtlSet);
        machine.card.close();
        machine.card.open();
        const Json active = machine.apply(edit);
        machine.voltage.boost = 50;
        const Json restored = machine.run(active, true);
        CHECK_EQ(restored["state"], "restored");
        CHECK(contains(restored["message"], "could not be sent again") || contains(restored["message"], "were sent again"));
    }
}

TEST(transaction_applies_the_voltage_limits_in_one_restart) {
    const Json edit{{"changes", {{"voltage.0.REL.value", 1050000}, {"voltage.0.ALT.addend", 30000},
                                 {"voltage.0.OV.constant", 1175000}, {"power.2.maximum", 500000}}}};
    Machine machine;
    const Original original(machine);
    const Json active = machine.apply(edit);
    CHECK_EQ(active["runtime_verified_fields"].size(), 4u);
    CHECK_EQ(machine.maximum(), 500000);
    const Json restored = machine.run(active, true);
    CHECK_EQ(restored["state"], "restored");
    CHECK(original.in(machine, true));
}

TEST(transaction_sends_the_voltage_requests_once_per_phase) {
    const Json minimum{{"changes", {{"voltage.0.VMIN", 756250}}}};
    for (const Json& edit : {kCeiling, kStartupEdit, minimum}) {
        Machine machine;
        const Original original(machine);
        CHECK(original.boost != 0 && original.offsets != decltype(original.offsets){});  // what a restart would lose
        const Json receipt = prepare(machine.card.gpu, edit, machine);
        CHECK(Json(receipt).dump().size() < kReceiptBytes / 2);
        machine.quiet();
        const Json active = machine.run(receipt);
        CHECK_EQ(active["state"], "active");
        CHECK_EQ(machine.count("replay"), 1u);
        CHECK_EQ(machine.voltage.sets.size(), 1u);
        CHECK_EQ(machine.voltage.boost, original.boost);
        auto expected = original.offsets;
        if (edit == kStartupEdit) expected[1][0] -= 50000;  // the adjustment on top of the user's request
        CHECK(machine.voltage.offsets == expected);
        CHECK_EQ(state_of(machine.run(active, true)), "restored");
        CHECK_EQ(machine.voltage.sets.size(), 2u);
        CHECK(original.in(machine, true));

        // The user changed boost and offsets since: a restore keeps those, not the ones of the edit.
        const Json used = machine.run(receipt);
        CHECK_EQ(used["state"], "active");
        expected = original.offsets;
        expected[0][3] = 0;
        expected[1][3] = 0;
        machine.voltage.offsets[0][3] = machine.voltage.offsets[1][3] = 0;
        machine.voltage.boost = 0;
        machine.quiet();
        const Json restored = machine.run(used, true);
        CHECK_EQ(restored["state"], "restored");
        CHECK(contains(restored["message"], "present voltage boost and rail offsets were kept"));
        CHECK(!contains(restored["message"], "could not"));
        CHECK(machine.voltage.boost == 0 && machine.voltage.offsets == expected);
        machine.voltage.offsets = original.offsets;
        machine.voltage.boost = original.boost;

        // The send fails: undone, with one send of the original requests after the second restart.
        machine.quiet();
        machine.voltage.sets.clear();
        machine.voltage.on_set = [&](const std::uint8_t* packet) {
            return machine.voltage.sets.size() == 1 ? -5 : machine.voltage.accept(packet);
        };
        Json failed = machine.run(receipt);
        CHECK_EQ(failed["state"], "rolled-back");
        CHECK_EQ(machine.voltage.sets.size(), 2u);
        CHECK_EQ(machine.count("restart"), 2u);
        CHECK(original.in(machine, true));

        // It fails for good: two attempts, the registry is original, and the undo stays available.
        machine.quiet();
        machine.voltage.sets.clear();
        machine.voltage.on_set = [](const std::uint8_t*) { return -5; };
        failed = machine.run(receipt);
        CHECK_EQ(failed["state"], "recovery-required");
        CHECK_EQ(machine.voltage.sets.size(), 2u);
        CHECK(machine.values == original.values);
        machine.voltage.on_set = [&](const std::uint8_t* packet) { return machine.voltage.accept(packet); };
        check_recovery(machine, original, true, "a failed send");

        // Another image is running than the one verified: nothing is sent.
        machine.quiet();
        machine.voltage.sets.clear();
        machine.loads = [&](Bytes image) {
            if (machine.values != original.values) image[policy_at(5) + 13] ^= 1;
            return image;
        };
        CHECK_EQ(state_of(machine.run(receipt)), "rolled-back");
        CHECK_EQ(machine.voltage.sets.size(), 1u);
        CHECK(original.in(machine, true));
        machine.loads = [](Bytes image) { return image; };

        // The answer names other requests, or another image runs afterwards.
        const auto answered = [&](const char* message, const std::function<void(Json&)>& change) {
            machine.quiet();
            machine.on_replay = [&](Json answer) {
                if (machine.count("replay") == 1) change(answer);
                return answer;
            };
            const Json result = machine.run(receipt);
            machine.on_replay = [](Json answer) { return answer; };
            CHECK_EQ(result["state"], "rolled-back");
            CHECK(contains(result["message"], message));
            CHECK_EQ(machine.count("replay"), 2u);
            CHECK(original.in(machine, true));
        };
        answered("did not preserve", [](Json& answer) { answer["after"]["boost_percent"] = 21; });
        answered("did not preserve", [](Json& answer) { answer["verified"] = false; });
        answered("Running BIOS changed after voltage replay", [&](Json&) { machine.running.back() ^= 1; });

        // The user moved a slider after the preview.
        machine.quiet();
        machine.voltage.offsets[0][0] += 1000;
        failed = machine.run(receipt);
        CHECK_EQ(failed["state"], "failed");
        CHECK_EQ(failed["message"], "Voltage requests changed after the preview");
        CHECK_EQ(machine.count("write"), 0u);
    }

    // The driver ignored the startup setting. Sending requests that include it would only look like success.
    Machine machine;
    const Original original(machine);
    const Json receipt = prepare(machine.card.gpu, kStartupEdit, machine);
    machine.quiet();
    machine.on_observe = [&] {
        if (machine.count("restart") == 1 && !machine.count("replay")) machine.voltage.offsets[1][0] = 0;
    };
    CHECK_EQ(state_of(machine.run(receipt)), "rolled-back");
    CHECK_EQ(machine.count("replay"), 1u);  // of the original requests
    CHECK(original.in(machine, true));
}

TEST(transaction_refuses_altered_voltage_receipts) {
    const auto refused = [](const Json& edit, std::initializer_list<std::pair<const char*, Json>> alterations) {
        Machine machine;
        const Original original(machine);
        const Json receipt = prepare(machine.card.gpu, edit, machine);
        for (const auto& [where, value] : alterations) {
            Json altered = receipt;
            altered[Json::json_pointer(where)] = value;
            CHECK(altered != receipt);
            machine.quiet();
            const Json result = machine.run(altered);
            if (!CHECK(result["state"] == "failed" && !machine.count("write") && !machine.count("replay") &&
                       original.in(machine, true)))
                std::printf("  altered %s: %s\n", where, result["message"].dump().c_str());
        }
    };
    const Json none = Json::object();
    refused(kCeiling, {{"/voltage_replay_contracts", none},
                       {"/voltage_replay_contracts/before/boost_percent", 30},
                       {"/voltage_replay_contracts/before/policy", none},
                       {"/voltage_replay_contract_version", 2},
                       {"/voltage_ceiling_contracts", none},
                       {"/voltage_ceiling_contracts/before/boost_percent", 30},
                       {"/voltage_ceiling_contract_version", nullptr},
                       {"/clock_vf_changes", {{"clock_vf.monotonicity", false}}},
                       {"/verify_bios", false}});
    refused(kStartupEdit, {{"/voltage_startup_contracts", none},
                           {"/voltage_startup_contracts/after_requests/boost_percent", 30},
                           {"/voltage_startup_contracts/before/requests/boost_percent", 30},
                           {"/voltage_startup_contract_version", 0},
                           {"/startup_changes/rail_rel_adjustment", false},
                           {"/verify_bios", false}});
}

TEST(transaction_undo_is_bound_to_the_gpu_of_every_contract) {
    Machine machine;
    const Json active = machine.apply({{"clock_vf_changes", {{"clock_vf.smoothening", false}}}});
    const std::function<int(Json&)> move = [&](Json& value) {
        int moved = 0;
        if (value.is_object() && value.contains("slot")) value["slot"] = "0000:02:00.0", ++moved;
        if (value.is_structured())
            for (Json& child : value) moved += move(child);
        return moved;
    };
    Json altered = active;
    CHECK(move(altered["clock_vf_contracts"]) > 0);
    const Json present = machine.values;
    machine.quiet();
    CHECK_EQ(state_of(machine.run(altered, true)), "active");
    CHECK(machine.values == present && !machine.count("write") && !machine.count("restart"));
    CHECK_EQ(state_of(machine.run(active, true)), "restored");
}

TEST(transaction_undo_after_the_pc_changed) {
    // A clean driver installation: another key without the records.
    {
        Machine machine;
        machine.apply(kPowerEdit);
        machine.apply({{"clock_vf_changes", {{"clock_vf.smoothening", false}}}});
        const Json with_records = machine.values;
        machine.target.driver_key.back() = '7';
        CHECK(!active_receipt(machine, machine.target).is_null());  // the records came along
        machine.values = Json::object();
        machine.boot();
        CHECK(active_receipt(machine, machine.target).is_null() && recovery_receipt(machine, kSlot).is_null());
        CHECK_EQ(state_of(machine.run(prepare(machine.card.gpu, kPowerEdit, machine))), "active");
    }
    // Another device was added in front of the GPU.
    {
        Machine machine;
        const Original original(machine);
        machine.apply(kPowerEdit);
        const std::string slot = "0000:02:00.0";
        const Target moved{slot, machine.target.instance_id, machine.target.driver_key};
        const Json receipt = active_receipt(machine, moved);
        CHECK(target_of(receipt) == moved && load_receipt(machine, path_of(receipt)) == receipt);
        CHECK(receipt["plan"] == load_receipt(machine, path_of(receipt))["plan"]);
    }
    // Another GPU took the slot; Windows keeps the key of the old one.
    {
        struct Pc : Machine {
            std::optional<Target> present(const std::string&) override { return target; }
        } machine;
        machine.apply(kPowerEdit);
        CHECK(!recovery_receipt(machine, kSlot).is_null());
        machine.target.instance_id.replace(machine.target.instance_id.find("DEV_") + 4, 4, "2C02");
        machine.target.driver_key.back() = '2';
        CHECK(recovery_receipt(machine, kSlot).is_null());
    }
}

TEST(transaction_accepts_a_relocated_firmware_region) {
    Bytes command(0x7C);
    const std::pair<std::size_t, std::uint32_t> words[] = {
        {0, 0x50414D44}, {4, 0x00400003}, {0x0C, 44}, {0x2C, 0x15}, {0x50, 1}, {0x54, 24}, {0x64, 2},
        {0x68, 1}, {0x6C, 20}, {0x70, 0x1FE000}, {0x74, 0x100}, {0x78, 2}};
    for (const auto& [at, value] : words) put32(command, at, value);
    Bytes planned(0x200);
    std::copy(command.begin(), command.end(), planned.begin() + 0x40);
    Bytes running = planned;
    put32(running, 0x40 + 0x70, 0x123456);
    put32(running, 0x40 + 0x78, 1);
    CHECK(druta::ui::frts_relocation_only(planned, running, 6) && !druta::ui::frts_relocation_only(planned, running, 7));
    running[0x1F0] ^= 1;
    CHECK(!druta::ui::frts_relocation_only(planned, running, 6));

    // The driver moves the region at every start that finds an override record.
    Machine machine;
    const std::size_t at = machine.bios.size() - 0x100;
    bool more = false;
    machine.loads = [&](Bytes image) {
        std::copy(command.begin(), command.end(), image.begin() + static_cast<std::ptrdiff_t>(at));
        if (entry_of(machine.values, "romOverride00").is_null()) return image;
        put32(image, at + 0x70, 0x123456);
        put32(image, at + 0x78, 1);
        if (more) image[at + 0x90] ^= 1;
        return image;
    };
    machine.card.set_nvml_architecture(6);
    machine.boot();
    const Original original(machine);
    const Json active = machine.apply(kPowerEdit);
    CHECK(active["loaded_image_sha256"] == sha256(machine.running) &&
          active["loaded_image_sha256"] != active["after_image_sha256"]);
    CHECK_EQ(state_of(machine.run(active, true)), "restored");
    CHECK(machine.running == original.running && machine.values == original.values);
    more = true;  // any other difference is refused as before
    CHECK_EQ(state_of(machine.run(prepare(machine.card.gpu, kPowerEdit, machine))), "rolled-back");
}

TEST(transaction_loads_a_bios_file) {
    Machine machine;
    const Original original(machine);
    const std::filesystem::path path = machine.folder / "card.rom";
    Bytes file = whole_bios(machine.bios);
    const auto edit = [&](const Bytes& bytes, bool allow) -> Json {
        std::ofstream(path, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return {{kBiosFileChanges, {{"path", path.u8string()}, {"allow_different", allow}}}};
    };
    const auto stored = [&] {
        const Json& entry = entry_of(machine.values, "vbios");
        return entry.is_null() ? std::string() : entry.at("value").get<std::string>();
    };
    // The BIOS of the card itself: complete in the registry, and the same settings.
    Json active = machine.apply(edit(file, false));
    CHECK_EQ(machine.values["vbios"], (Json{{"type", kBinary}, {"value", hex(file)}}));
    CHECK_EQ(machine.values["EnableGpuFirmware"], dword(0x11));
    CHECK(machine.running == original.running);
    CHECK_EQ(active["bios_file"]["sha256"], sha256(file));

    // A change of a setting then goes into that file, and each undo takes back its own step.
    const Json second = machine.apply(kPowerEdit);
    CHECK_EQ(machine.maximum(), 500000);
    CHECK(entry_of(machine.values, kRecord).is_null() && stored() != hex(file));
    CHECK_EQ(stored().size(), 2 * file.size());
    CHECK_EQ(state_of(machine.run(second, true)), "restored");
    CHECK_EQ(stored(), hex(file));
    CHECK_EQ(state_of(machine.run(active_receipt(machine, machine.target), true)), "restored");
    CHECK(original.in(machine, false));

    // Another BIOS needs the user's word, and is checked like the first.
    put32(file, policy_at(2) + 21, 600000);
    CHECK(contains(refusal([&] { prepare(machine.card.gpu, edit(file, false), machine); }), "differs from the BIOS"));
    active = machine.apply(edit(file, true));
    CHECK_EQ(machine.maximum(), 600000);
    CHECK_EQ(state_of(machine.run(active, true)), "restored");
    CHECK(original.in(machine, false));

    // A driver that loads something else is undone.
    const Json receipt = prepare(machine.card.gpu, edit(file, true), machine);
    machine.loads = [&](Bytes image) {
        if (!stored().empty()) image[policy_at(3) + 21] ^= 1;
        return image;
    };
    CHECK_EQ(state_of(machine.run(receipt)), "rolled-back");
    CHECK(original.in(machine, false));
    machine.loads = [](Bytes image) { return image; };

    // The preview holds the file: a later change on disk has no effect.
    const Json gone = edit(file, true), saved = prepare(machine.card.gpu, gone, machine);
    std::filesystem::remove(path);
    CHECK_EQ(state_of(machine.run(saved)), "active");
    CHECK_EQ(state_of(machine.run(active_receipt(machine, machine.target), true)), "restored");
    CHECK(contains(refusal([&] { prepare(machine.card.gpu, gone, machine); }), "could not be read"));

    // It stands alone, and does not cover changes that are there already.
    Json both = edit(file, true);
    both["changes"] = kPowerEdit["changes"];
    CHECK(contains(refusal([&] { prepare(machine.card.gpu, both, machine); }), "separately"));
    machine.apply(kPowerEdit);
    CHECK(contains(refusal([&] { prepare(machine.card.gpu, edit(file, true), machine); }), "Restore the previous BIOS"));
}

TEST(transaction_restore_keeps_an_edit_another_window_added) {
    Machine machine;
    machine.apply({{"clock_vf_changes", {{"clock_vf.monotonicity", false}}}});
    const Json seen = active_receipt(machine, machine.target);  // what this window shows
    machine.apply({{"named_changes", {{kSpeedo, 2100}}}});
    const Json values = machine.values, newer = active_receipt(machine, machine.target);
    CHECK(contains(machine.run(seen, true)["message"].get<std::string>(), "another window"));
    CHECK(machine.values == values && active_receipt(machine, machine.target)["path"] == newer["path"]);
    CHECK(active_receipt(machine, machine.target)["state"] == "active");
    CHECK(machine.run(newer, true)["state"] == "restored");  // newest first, then the one below it
    CHECK(machine.run(active_receipt(machine, machine.target), true)["state"] == "restored");
    CHECK(active_receipt(machine, machine.target).is_null() && machine.values != values);
}

TEST(transaction_receipts_on_disk) {
    Machine machine;
    const Json receipt = machine.apply(kPowerEdit);
    const std::filesystem::path path = path_of(receipt), folder = machine.directory();
    CHECK(load_receipt(machine, folder / "." / path.filename()) == receipt);
    const auto refused = [&](const std::filesystem::path& other) {
        return refusal([&] { load_receipt(machine, other); }) != "accepted";
    };
    const std::string id = receipt["id"], next = new_id();
    CHECK(is_id(id) && !is_id(id + "0") && !is_id(std::string(32, 'G')) && !is_id(std::string(32, 'A')));
    std::filesystem::create_directories(folder / "inner");
    for (const auto& copy : {folder / "inner" / path.filename(), folder / (next + ".json"), folder / (id + ".txt"),
                             folder / "receipt.json", folder.parent_path() / path.filename()})
        std::filesystem::copy_file(path, copy);
    CHECK(refused(folder / "inner" / path.filename()));
    CHECK(refused(folder / (next + ".json")));  // it names another receipt
    CHECK(refused(folder / (id + ".txt")));
    CHECK(refused(folder / "receipt.json"));
    CHECK(refused(folder.parent_path() / path.filename()));
    CHECK(refused(folder / (new_id() + ".json")));
    std::filesystem::remove(folder.parent_path() / path.filename());
    Json changed = receipt;
    changed["schema"] = 2;
    std::ofstream(path, std::ios::binary) << changed.dump();
    CHECK(refused(path));
    std::ofstream(path, std::ios::binary) << receipt.dump();

    // The undo is found by slot. A damaged pointer is an error, never "nothing to undo".
    CHECK(recovery_receipt(machine, kSlot) == receipt);
    CHECK(recovery_receipt(machine, "0000:02:00.0").is_null());
    std::filesystem::path pointer;
    for (const auto& file : std::filesystem::directory_iterator(folder))
        if (file.path().filename().u8string().rfind("active-", 0) == 0) pointer = file.path();
    std::filesystem::copy_file(pointer, folder / "active-other.json");
    CHECK(contains(refusal([&] { recovery_receipt(machine, kSlot); }), "Multiple saved targets"));
    std::ofstream(folder / "active-other.json", std::ios::binary) << "{";
    CHECK(recovery_receipt(machine, kSlot) == receipt);  // the damaged one may be of another GPU
    CHECK(refusal([&] { recovery_receipt(machine, "0000:02:00.0"); }) != "accepted");
    std::filesystem::remove(folder / "active-other.json");
    for (const char* damaged : {"", "{", "{\"receipt\": 5}", "{\"receipt\": \"C:\\\\none.json\"}"}) {
        std::ofstream(pointer, std::ios::binary) << damaged;
        CHECK(refusal([&] { recovery_receipt(machine, kSlot); }) != "accepted");
        CHECK(refusal([&] { prepare(machine.card.gpu, power(520), machine); }) != "accepted");
    }
}
