// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "timing_driver.h"
#include <algorithm>
#include <functional>
#include <utility>
#include <vector>
namespace druta::ui {
// The timing registers of one card, in memory. Devices made from it share it,
// as programs share the registers of a real card.
struct TimingFixture {
    uint32_t boot0 = 0x132000A1; // GP102
    std::vector<std::pair<std::string, uint32_t>> words;
    std::vector<std::pair<std::string, uint32_t>> writes;
    std::string read_error, write_error;
    bool sent_with_error = true, ignore_writes = false;
    unsigned reads = 0;
    std::function<void()> after_write, before_read;
    uint32_t word(const std::string& name) const {
        const auto found = std::find_if(words.begin(), words.end(), [&](const auto& w) { return w.first == name; });
        return found == words.end() ? 0 : found->second;
    }
    void set(const std::string& name, uint32_t value) {
        for (auto& w : words) if (w.first == name) { w.second = value; return; }
        words.emplace_back(name, value);
    }
    std::unique_ptr<TimingDevice> device() {
        struct Device : TimingDevice {
            TimingFixture& card;
            explicit Device(TimingFixture& c) : card(c) {}
            TimingRead read() override {
                ++card.reads;
                if (card.before_read) card.before_read();
                TimingRead out;
                out.chip = timing_chip(card.boot0);
                out.error = card.read_error; out.ok = out.error.empty();
                if (out.ok) out.words = card.words;
                return out;
            }
            bool write(const std::string& reg, uint32_t value, std::string& error, bool& sent) override {
                sent = card.write_error.empty() || card.sent_with_error;
                error = card.write_error;
                if (!error.empty()) return false;
                card.writes.emplace_back(reg, value);
                if (!card.ignore_writes) card.set(reg, value);
                if (card.after_write) card.after_write();
                return true;
            }
        };
        return std::make_unique<Device>(*this);
    }
};
}
