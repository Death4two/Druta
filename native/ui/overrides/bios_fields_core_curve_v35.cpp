// Copyright (C) 2026 Thermetery Technology Co Limited
// Table layouts after NVIDIA's nvgpu, include/nvgpu/bios.h (MIT).
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Temp Boost for the clock tables of version 0x35 (RTX 20, GTX 16).
//
// One equation gives the core clock of every voltage; the crossbar, SYS and the other clocks of its
// programming entry are a share of it. Its temperature also decides the lowest voltages of the chip and of
// the memory, so that variable stays as it is. Instead the terms of the core clock are worked out for one
// temperature: what follows the temperature alone becomes a constant, and what follows its product with the
// speedo or the voltage follows only that.
//
// The temperature is the lowest at which no correction for a cold chip is left. Below it these BIOSes take
// clock away again; above it the clock falls at every voltage the chip boosts with.
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <functional>
#include <set>

#include "bios_fields_internal.h"
#include "core_curve.h"

namespace druta::ui::overrides {
namespace {

constexpr std::uint32_t kNone = 0xFF;  // an absent equation or variable
constexpr std::size_t kVfeHeader = 9, kVariableSize = 25, kEquationSize = 24;
constexpr std::size_t kClockHeader = 9, kClockSize = 11, kProgramHeader = 10, kProgramSize = 13;
constexpr float kNeverReached = 100;  // degrees C; the GPU has switched itself off before
constexpr float kCold = 50;           // a correction that ends above this is none for a cold chip

enum VariableKind { kTemperature = 3, kProduct = 5, kSum = 6, kLastVariable = 7 };
enum EquationKind { kQuadratic = 1, kMinMax, kCompare, kQuadraticFixed, kMinMaxFixed, kScalar };

using Set = std::set<std::uint32_t>;

class Model {
public:
    Model(const BiosImage& image, std::size_t vfe) : image_(image), vfe_(vfe) {
        const Bytes header = image.span(vfe, kVfeHeader);
        if (header[0] != 0x30 || header[1] != kVfeHeader || header[2] != kVariableSize || header[4] != kEquationSize ||
            !header[3] || !header[5])
            bad_layout("unrecognized voltage equation layout");
        variables_ = header[3];
        count_ = header[5];
        image.own(vfe, kVfeHeader + kVariableSize * variables_ + kEquationSize * count_);
    }
    std::uint32_t count() const { return count_; }
    std::size_t at(std::uint32_t equation) const {
        return vfe_ + kVfeHeader + kVariableSize * variables_ + kEquationSize * equation;
    }
    int type(std::uint32_t equation) const { return image_.byte(at(equation)); }
    std::uint32_t variable(std::uint32_t equation) const { return image_.byte(at(equation) + 1); }
    float coefficient(std::uint32_t equation, int power) const { return image_.real(at(equation) + 11 + 4 * power); }
    float low(std::uint32_t equation) const { return image_.real(at(equation) + 3); }
    float high(std::uint32_t equation) const { return image_.real(at(equation) + 7); }
    bool sloped(std::uint32_t equation) const { return coefficient(equation, 1) != 0 || coefficient(equation, 2) != 0; }

    int kind(std::uint32_t variable) const {
        if (variable >= variables_) bad_layout("an equation variable is absent");
        const int kind = image_.byte(variable_at(variable));
        if (!kind || kind > kLastVariable) bad_layout("an equation variable is not understood");
        return kind;
    }
    float least(std::uint32_t variable) const { return image_.real(variable_at(variable) + 1); }
    float most(std::uint32_t variable) const { return image_.real(variable_at(variable) + 5); }
    std::uint32_t factor(std::uint32_t variable, int which) const {
        return image_.byte(variable_at(variable) + 9 + static_cast<std::size_t>(which));
    }
    // The sensed temperatures a variable is made of.
    Set temperatures(std::uint32_t variable, int depth = 0) const {
        if (depth > 8) bad_layout("an equation variable refers to itself");
        const int own = kind(variable);
        if (own == kTemperature) return {variable};
        if (own != kProduct && own != kSum) return {};
        Set found = temperatures(factor(variable, 0), depth + 1);
        found.merge(temperatures(factor(variable, 1), depth + 1));
        return found;
    }
    // The equations whose value enters this one.
    std::vector<std::uint32_t> links(std::uint32_t equation) const {
        const std::size_t row = at(equation);
        std::vector<std::uint32_t> found{image_.byte(row + 2)};
        switch (type(equation)) {
            case kQuadratic: case kQuadraticFixed: break;
            case kMinMax: case kMinMaxFixed: found.push_back(image_.byte(row + 11)), found.push_back(image_.byte(row + 12)); break;
            case kCompare: found.push_back(image_.byte(row + 15)), found.push_back(image_.byte(row + 16)); break;
            case kScalar: found.push_back(image_.byte(row + 11)); break;
            default: bad_layout("unrecognized voltage equation kind");
        }
        found.erase(std::remove(found.begin(), found.end(), kNone), found.end());
        return found;
    }
    Set reachable(std::vector<std::uint32_t> todo) const {
        Set seen;
        while (!todo.empty()) {
            const std::uint32_t equation = todo.back();
            todo.pop_back();
            if (equation == kNone) continue;
            if (equation >= count_ || !type(equation)) bad_layout("an equation link leads nowhere");
            if (!seen.insert(equation).second) continue;
            const auto next = links(equation);
            todo.insert(todo.end(), next.begin(), next.end());
        }
        return seen;
    }

private:
    std::size_t variable_at(std::uint32_t variable) const { return vfe_ + kVfeHeader + kVariableSize * variable; }

    const BiosImage& image_;
    std::size_t vfe_;
    std::uint32_t variables_ = 0, count_ = 0;
};

// The equations the clocks start from: of the core and the clocks that are a share of it, and of all others.
struct Roots {
    std::vector<std::uint32_t> core, others;
    bool crossbar_and_sys = false;
};
Roots clock_roots(const BiosImage& image, std::size_t clocks) {
    constexpr std::uint32_t kCoreRow = 0, kCrossbarRow = 1, kSysRow = 3;
    constexpr int kFixedClock = 0, kMasterClock = 1, kLastMaster = 1, kDisabled = 15;
    const Bytes header = image.span(clocks, kClockHeader);
    if (header[1] != kClockHeader || header[2] != kClockSize || header[3] <= kSysRow)
        bad_layout("unrecognized clock table layout");
    const auto row = [&](std::uint32_t index) { return clocks + kClockHeader + kClockSize * index; };
    if ((image.byte(row(kCoreRow)) & 15) != kMasterClock) bad_layout("unrecognized row of the clock table");
    const std::uint32_t first = image.byte(row(kCoreRow) + 1), last = image.byte(row(kCoreRow) + 2);

    const std::size_t programs = image.pointer('C', 0x0C);
    const Bytes layout = image.span(programs, kProgramHeader);
    if (layout[0] != 0x35 || layout[1] != kProgramHeader || layout[2] != kProgramSize || (layout[5] && layout[4] < 3) ||
        layout[6] != 1 || !layout[7] || (layout[9] && layout[8] != 2))
        bad_layout("unrecognized clock programming geometry");
    const std::size_t shares = std::size_t{layout[4]} * layout[5], stride =
        kProgramSize + shares + std::size_t{layout[6]} * layout[7] + std::size_t{layout[8]} * layout[9];
    if (first > last || last >= layout[3]) bad_layout("a clock has no programming of its own");
    image.own(programs, kProgramHeader + stride * layout[3]);
    // No other clock may be programmed by the same entries.
    for (std::uint32_t i = 1; i < header[3]; ++i)
        if ((image.byte(row(i)) & 15) != kFixedClock && image.byte(row(i) + 1) <= last && image.byte(row(i) + 2) >= first)
            bad_layout("another clock shares the programming of the core clock");

    Roots roots;
    bool crossbar = true, sys = true;
    for (std::uint32_t i = 0; i < layout[3]; ++i) {
        const std::size_t entry = programs + kProgramHeader + stride * i, curves = entry + kProgramSize + shares;
        const int kind = image.byte(entry) & 15;
        if (kind == kDisabled) continue;
        const bool core = i >= first && i <= last;
        auto& found = core ? roots.core : roots.others;
        for (std::size_t at = curves; at < entry + stride; ++at)
            if (image.byte(at) != kNone) found.push_back(image.byte(at));
        if (!core) continue;
        if (kind > kLastMaster || image.byte(curves) == kNone) bad_layout("a clock has no V/F equation of its own");
        const auto follows = [&](std::uint32_t clock) {
            for (std::size_t at = entry + kProgramSize; at < curves; at += layout[4])
                if (image.byte(at) == clock && image.word(at + 1)) return true;
            return false;
        };
        crossbar = crossbar && follows(kCrossbarRow);
        sys = sys && follows(kSysRow);
    }
    roots.crossbar_and_sys = crossbar && sys;
    return roots;
}
void add_rail_limits(const BiosImage& image, std::vector<std::uint32_t>& others) {
    constexpr std::size_t kSelectors[] = {4, 5, 6, 8, 9, 10};  // REL, ALT, OV, boot, VMIN and margin
    const std::size_t rail = image.pointer('P', 0x68);
    const Bytes header = image.span(rail, 5);
    if (header[0] != 0x10 || header[1] != 5 || header[2] <= kSelectors[5]) bad_layout("unrecognized rail selector layout");
    for (std::uint32_t i = 0; i < header[3]; ++i)
        for (const std::size_t selector : kSelectors) others.push_back(image.byte(rail + 5 + header[2] * i + selector));
}

// An equation of the core clock, for one temperature.
struct Rewrite {
    std::uint32_t equation, variable;
    float coefficients[3];
};

}  // namespace

bool BiosDecoder::core_curve_v35() {
    const BitToken* token = image_.token('C');
    if (!token || token->size < 0x10 || !image_.dword(token->offset + std::size_t{8})) return false;
    const std::size_t clocks = image_.pointer('C', 8);
    if (image_.byte(clocks) != 0x35) return false;
    const Model model(image_, image_.pointer('P', 0x20));
    Roots roots = clock_roots(image_, clocks);
    add_rail_limits(image_, roots.others);
    const Set mine = model.reachable(roots.core);

    // Where the temperature enters, and the lowest one without a correction for a cold chip.
    std::vector<std::uint32_t> follows;
    Set temperatures;
    float celsius = -FLT_MAX;
    bool fixed = false;
    for (const std::uint32_t equation : mine) {
        const int type = model.type(equation);
        if (type != kQuadratic && type != kCompare && type != kMinMax) bad_layout("unrecognized voltage equation kind");
        const std::uint32_t variable = model.variable(equation);
        if (type == kMinMax || variable == kNone) continue;
        const Set found = model.temperatures(variable);
        if (found.empty()) continue;
        const bool plain = model.kind(variable) == kTemperature;
        if (type == kCompare) {
            if (plain && model.coefficient(equation, 0) >= kNeverReached) continue;
            bad_layout("the clock uses temperature in a way that is not understood");
        }
        if (!model.sloped(equation)) {
            // A constant that is written as one has equal limits. Without them it is a term that was worked out.
            fixed |= plain && model.low(equation) < model.high(equation);
            continue;
        }
        if (!plain && model.kind(variable) != kProduct) bad_layout("the clock uses temperature in a way that is not understood");
        temperatures.insert(found.begin(), found.end());
        follows.push_back(equation);
        const float slope = model.coefficient(equation, 1);
        if (!plain || slope <= 0 || model.coefficient(equation, 2) != 0 || model.high(equation) >= FLT_MAX) continue;
        const float ends = std::round((model.high(equation) - model.coefficient(equation, 0)) / slope * 100) / 100;
        if (ends <= kCold) celsius = std::max(celsius, std::ceil(ends));
    }
    if (follows.empty() && !fixed) return true;  // this core clock does not follow the temperature
    for (const std::uint32_t temperature : temperatures) celsius = std::max(celsius, std::max(0.0f, model.least(temperature)));
    for (const std::uint32_t temperature : temperatures)
        if (!(celsius <= model.most(temperature))) bad_layout("the temperature range of the clock is not understood");

    std::vector<Rewrite> rewrites;
    for (const std::uint32_t equation : follows) {
        const std::uint32_t variable = model.variable(equation);
        const float c0 = model.coefficient(equation, 0), c1 = model.coefficient(equation, 1), c2 = model.coefficient(equation, 2);
        if (!std::isfinite(c0) || !std::isfinite(c1) || !std::isfinite(c2)) bad_layout("a V/F equation is not finite");
        if (model.kind(variable) == kTemperature) {
            const float value = c0 + c1 * celsius + c2 * celsius * celsius;
            rewrites.push_back({equation, variable, {std::min(std::max(value, model.low(equation)), model.high(equation)), 0, 0}});
            continue;
        }
        const std::uint32_t one = model.factor(variable, 0), two = model.factor(variable, 1);
        const bool first = model.kind(one) == kTemperature;
        const std::uint32_t other = first ? two : one;
        // The product itself is not limited, or the rest of it would not be all that is left.
        if (model.kind(first ? one : two) != kTemperature || !model.temperatures(other).empty() ||
            model.least(variable) > -FLT_MAX || model.most(variable) < FLT_MAX)
            bad_layout("the clock uses temperature in a way that is not understood");
        rewrites.push_back({equation, other, {c0, c1 * celsius, c2 * celsius * celsius}});
    }
    // Nothing but the core clock and its shares may end up with the changed terms.
    const Set shared = model.reachable(roots.others);
    for (const Rewrite& one : rewrites) {
        bool alone = !shared.count(one.equation);
        for (std::uint32_t equation = 0; equation < model.count() && alone; ++equation) {
            if (mine.count(equation) || !model.type(equation)) continue;
            const auto links = model.links(equation);
            alone = std::find(links.begin(), links.end(), one.equation) == links.end();
        }
        if (!alone) bad_layout("another clock or a voltage limit uses the temperature of the core clock");
    }

    const bool on = rewrites.empty();
    Json offsets = Json::array(), raw = Json::array(), rewritten = Json::array();
    for (const Rewrite& one : rewrites) {
        const std::size_t at = model.at(one.equation);
        Json before = Json::array(), after = Json::array();
        for (int power = 0; power < 3; ++power) {
            before.push_back(model.coefficient(one.equation, power));
            after.push_back(one.coefficients[power]);
            offsets.push_back(at + 11 + 4 * static_cast<std::size_t>(power));
            raw.push_back(before.back());
        }
        rewritten.push_back({{"equation", one.equation},
                             {"offset", at},
                             {"minimum", model.low(one.equation)},
                             {"maximum", model.high(one.equation)},
                             {"variable", model.variable(one.equation)},
                             {"coefficients", before},
                             {"locked_variable", one.variable},
                             {"locked", after}});
    }
    fields_.push_back({{"key", kBoostLock},
                       {"label", "Temp Boost"},
                       {"group", "Core clock curve"},
                       {"units", "enabled"},
                       {"current", on},
                       {"minimum", 0},
                       {"maximum", 1},
                       {"capability", on ? "read-only" : "editable"},
                       {"reason", on ? "Temp Boost is on. Restore previous registry settings turns it off." : ""},
                       {"offsets", offsets},
                       {"width", 4},
                       {"encoding", "f"},
                       {"scale", 1},
                       {"mask", 1},
                       {"raw", on ? Json() : raw.front()},
                       {"raw_values", raw},
                       {"limited_variables", Json::array()},
                       {"moved_inputs", Json::array()},
                       {"rewritten_equations", rewritten},
                       {"celsius", on ? Json() : Json(celsius)},
                       {kBoostOnly, true},
                       {"crossbar_and_sys", roots.crossbar_and_sys},
                       {"evidence", {{"layout", "https://github.com/OE4T/linux-nvgpu"}, {"runtime_effect", "unverified"}}}});
    return true;
}

}  // namespace druta::ui::overrides
