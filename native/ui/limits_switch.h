// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "session.h"
#include "radeon_backend.h"
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
namespace druta::ui {
struct Appearance;
// The switch for XOC, the rail limits and I2C together, by the name messages use.
inline constexpr char limits_switch_label[] = "XOC + Rail + I2C";

// Brings the three session modes to what the switch says, one command at a time while the session is idle.
// Every newly opened card starts with them off, so a switch that is on is applied to each card again. A mode whose
// state this card does not report is left alone; a mode that fails is tried twice for each card and then left.
class LimitsFollow {
public:
    static constexpr int attempts = 2;
    // The saved setting when Druta starts, or a click.
    void set(bool on, bool clicked) {
        goal_ = on ? Goal::on : clicked ? Goal::off : Goal::none;
        clicked_ = clicked;
        for (int& tries : tries_) tries = 0;
    }
    bool wanted() const { return goal_ == Goal::on; }
    static bool any_on(const LiveData& data) {
        for (const auto& mode : modes) if (on(mode, data)) return true;
        return false;
    }
    std::optional<Command> next(const SessionSnapshot& s) {
        if (goal_ == Goal::none) return std::nullopt;
        if (generation_ != s.generation) {
            // Another card, or the same one opened again: its modes are off.
            if (generation_ && goal_ == Goal::off) { goal_ = Goal::none; return std::nullopt; }
            if (generation_) clicked_ = false;
            generation_ = s.generation;
            for (int& tries : tries_) tries = 0;
        }
        const auto index = pending(s);
        if (s.busy) return std::nullopt;
        if (!index) {
            // Off is done once; a profile may still turn a mode on for itself later.
            if (goal_ == Goal::off) goal_ = Goal::none;
            return std::nullopt;
        }
        ++tries_[*index];
        Command command;
        command.operation = modes[*index].operation;
        command.enabled = goal_ == Goal::on;
        command.quiet = !clicked_;
        return command;
    }
    // Session::submit refused the command of next(): it was no attempt.
    void refused(const Command& command) {
        for (std::size_t i = 0; i < std::size(modes); ++i) if (modes[i].operation == command.operation) --tries_[i];
    }
    // No command is left for this card.
    bool settled(const SessionSnapshot& s) const {
        return goal_ == Goal::none || (generation_ == s.generation && !s.busy && !pending(s));
    }
    // What stayed off on this card although the switch is on.
    std::string missing(const SessionSnapshot& s) const {
        std::string names;
        if (!wanted() || !s.data.connected || !settled(s)) return names;
        for (const auto& mode : modes) if (!on(mode, s.data)) names += (names.empty() ? "" : ", ") + std::string(mode.name);
        return names;
    }
private:
    enum class Goal { none, on, off };
    struct Mode { Command::Operation operation; const char* name; };
    // Off in the reverse order: taking back an I2C voltage comes before the ranges it was set with.
    static constexpr Mode modes[]{{Command::Operation::set_xoc, "XOC"}, {Command::Operation::set_rail_mode, "Rail limits"},
                                  {Command::Operation::i2c_gate, "I2C"}};
    static bool on(const Mode& mode, const LiveData& data) {
        if (mode.operation == Command::Operation::set_xoc) return data.xoc_known && data.xoc_enabled;
        if (mode.operation == Command::Operation::set_rail_mode) return data.rail_mode_known && data.rail_mode_enabled;
        return data.i2c.gate;
    }
    static bool known(const Mode& mode, const LiveData& data) {
        if (mode.operation == Command::Operation::set_xoc) return data.xoc_known;
        if (mode.operation == Command::Operation::set_rail_mode) return data.rail_mode_known;
        return data.i2c.available || data.i2c.gate;
    }
    std::optional<std::size_t> pending(const SessionSnapshot& s) const {
        if (!s.data.connected || s.opening || s.identity_mismatch || s.data.radeon) return std::nullopt;
        for (std::size_t n = 0; n < std::size(modes); ++n) {
            const auto i = goal_ == Goal::off ? std::size(modes) - 1 - n : n;
            if (known(modes[i], s.data) && on(modes[i], s.data) != (goal_ == Goal::on) && tries_[i] < attempts) return i;
        }
        return std::nullopt;
    }
    Goal goal_ = Goal::none;
    bool clicked_ = false;
    std::optional<std::uint64_t> generation_;
    int tries_[3]{};
};

// The same for the Direct access switch of Radeon cards: brings the register driver of the open card to what the switch
// says. A start that fails, or that reaches only a part, is tried once more and then left to the page's button.
class DirectAccessFollow {
public:
    static constexpr int attempts = 2;
    // The saved setting when Druta starts, or a click.
    void set(bool on, bool clicked) { on_ = on; off_ = !on && clicked; clicked_ = clicked; tries_ = 0; }
    bool wanted() const { return on_; }
    static bool offered(const LiveData& data) { return data.radeon && data.radeon->clocks_offered; }
    std::optional<Command> next(const SessionSnapshot& s) {
        if (generation_ != s.generation) {
            // Another card, or the same one opened again: it starts without the driver.
            if (generation_) { off_ = false; clicked_ = false; }
            generation_ = s.generation; tries_ = 0;
        }
        if (!s.data.connected || s.opening || s.identity_mismatch || s.busy || !offered(s.data) || tries_ >= attempts) return std::nullopt;
        const auto& card = *s.data.radeon;
        const bool all = card.clocks_ready && card.regulators_ready;
        if (!on_ && !card.clocks_ready) off_ = false;
        if (on_ ? all || !s.data.identity.admin : !off_) return std::nullopt;
        ++tries_;
        Command command;
        command.operation = on_ ? Command::Operation::radeon_clock_start : Command::Operation::radeon_clock_stop;
        command.quiet = !clicked_;
        return command;
    }
    // Session::submit refused the command of next(): it was no attempt.
    void refused() { --tries_; }
private:
    bool on_ = false, off_ = false, clicked_ = false;
    std::optional<std::uint64_t> generation_;
    int tries_ = 0;
};
// Only for cards that offer it. The choice is saved in prefs.
void draw_direct_access_switch(const SessionSnapshot& snapshot, bool unlocked, Appearance& prefs, DirectAccessFollow& follow);

// The switch. The first time it is turned on, a window says what it does and asks; the answer is saved in prefs and
// counts for every card and version from then on. incomplete: a mode that is needed here is off, so a click turns all on.
void draw_limits_switch(const SessionSnapshot& snapshot, bool unlocked, Appearance& prefs, LimitsFollow& follow,
    double flash_until = 0, bool incomplete = false);
}
