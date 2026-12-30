// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Boost Lock+: the temperatures that the V/F equations of the core, crossbar and SYS clocks read.
//
// The equations lower the clock of every voltage as the chip gets warmer, and once more when the
// temperature sensors disagree. Each variable of the equations is held between two stored limits
// before it is used. With both limits of the temperatures at one value and the upper limit of the
// differences at zero the clocks no longer follow the temperature. The value is the lowest that the
// BIOS allows, but not below kLockedCelsius: the colder, the higher the clocks.
//
// The crossbar and SYS clocks share their temperature with the voltages the memory needs. That one
// stays as it is: their equations read the fixed temperature of the core clock instead.
#include <algorithm>
#include <cmath>
#include <functional>
#include <set>

#include "bios_fields_internal.h"
#include "core_curve.h"

namespace druta::ui::overrides {
namespace {

constexpr std::uint32_t kNone = 0xFFFF;  // an absent equation
constexpr std::uint8_t kNoVariable = 0xFF;
constexpr std::size_t kHeader = 14, kVariableSize = 29, kVariables = 255, kEquationSize = 25, kTermSize = 5;
constexpr float kLockedCelsius = -5;
constexpr float kEarlierCelsius = 30;  // what earlier versions fixed them at; every understood range has it
constexpr float kNeverReached = 100;  // degrees C; the GPU has switched itself off before

enum VariableKind { kTemperature = 3, kProduct = 5, kSum = 6 };
enum EquationKind { kQuadratic = 1, kMinMax = 2, kCompare = 3, kPolynomial = 7 };
constexpr std::uint8_t kCriterionEquation = 0x10;  // a comparison with another equation, not with a number
constexpr std::uint8_t kVariableTerm = 2, kEquationTerm = 3;

using Set = std::set<std::uint32_t>;

struct Use {  // of one variable by one equation
    std::uint8_t variable;
    bool compared;       // decides between two equations; otherwise its value enters the result
    double limit;        // the number it is compared with, when it is one
    std::size_t at;      // where the image names the variable
    std::uint32_t equation;
    int term;            // which of the terms of a polynomial names it, or -1
};

class Equations {
public:
    Equations(const BiosImage& image, std::size_t vfe) : image_(image), vfe_(vfe) {
        if (image.span(vfe, 5) != Bytes{0x30, kHeader, kVariableSize, kVariables, kEquationSize})
            bad_layout("unrecognized voltage equation layout");
        count_ = image.byte(vfe + 5) | std::uint32_t{image.byte(vfe + 10)} << 8;
        if (!count_ || count_ > 4096) bad_layout("voltage equation count outside understood layout");
        voltage_equation_users(image, vfe, base(), count_);  // throws unless every active one is understood
    }
    std::size_t base() const { return vfe_ + kHeader + kVariableSize * kVariables; }
    std::uint32_t count() const { return count_; }
    std::size_t variable_at(std::uint32_t index) const { return vfe_ + kHeader + kVariableSize * index; }
    std::uint8_t kind_of(std::uint32_t variable) const { return image_.byte(variable_at(variable)); }
    float low(std::uint32_t variable) const { return image_.real(variable_at(variable) + 1); }
    float high(std::uint32_t variable) const { return image_.real(variable_at(variable) + 5); }

    std::vector<Use> uses(std::uint32_t index) const {
        const std::size_t at = equation_at(index);
        const std::uint8_t kind = image_.byte(at), variable = image_.byte(at + 1);
        std::vector<Use> found;
        if (kind == kQuadratic && variable != kNoVariable && (image_.real(at + 15) != 0 || image_.real(at + 19) != 0))
            found.push_back({variable, false, -HUGE_VAL, at + 1, index, -1});
        if (kind == kCompare && variable != kNoVariable)
            found.push_back({variable, true, by_equation(at) ? -HUGE_VAL : static_cast<double>(image_.real(at + 11)),
                             at + 1, index, -1});
        if (kind == kPolynomial)
            for_terms(at, [&](int number, std::size_t term, std::uint8_t type, std::uint32_t value) {
                if (type == kVariableTerm)
                    found.push_back({static_cast<std::uint8_t>(value), false, -HUGE_VAL, term + 1, index, number});
            });
        return found;
    }
    // Everything that decides the value of these equations, themselves included.
    Set reachable(std::vector<std::uint32_t> todo) const {
        Set seen;
        while (!todo.empty()) {
            const std::uint32_t index = todo.back();
            todo.pop_back();
            if (index == kNone) continue;
            if (index >= count_ || !image_.byte(equation_at(index))) bad_layout("an equation link leads nowhere");
            if (!seen.insert(index).second) continue;
            const std::size_t at = equation_at(index);
            const auto link = [&](std::size_t low, std::size_t high) {
                todo.push_back(image_.byte(at + low) | std::uint32_t{image_.byte(at + high)} << 8);
            };
            link(2, 24);
            switch (image_.byte(at)) {
                case kMinMax: link(11, 15), link(12, 16); break;
                case kCompare:
                    link(15, 19), link(16, 20);
                    if (by_equation(at)) link(11, 12);
                    break;
                case kPolynomial:
                    for_terms(at, [&](int, std::size_t, std::uint8_t type, std::uint32_t value) {
                        if (type == kEquationTerm) todo.push_back(value);
                    });
                    break;
                default: break;
            }
        }
        return seen;
    }
    // The variables this one is made of, itself included.
    Set parts(std::uint32_t variable) const {
        Set seen;
        std::vector<std::uint32_t> todo{variable};
        while (!todo.empty()) {
            const std::uint32_t index = todo.back();
            todo.pop_back();
            if (index >= kVariables || !kind_of(index)) bad_layout("an equation variable is absent");
            if (!seen.insert(index).second || !derived(index)) continue;
            todo.push_back(image_.byte(variable_at(index) + 9));
            todo.push_back(image_.byte(variable_at(index) + 10));
        }
        return seen;
    }
    bool derived(std::uint32_t variable) const {
        return kind_of(variable) == kProduct || kind_of(variable) == kSum;
    }
    bool active(std::uint32_t index) const { return image_.byte(equation_at(index)) != 0; }

private:
    std::size_t equation_at(std::uint32_t index) const { return base() + kEquationSize * index; }
    bool by_equation(std::size_t at) const { return image_.byte(at + 23) & kCriterionEquation; }
    void for_terms(std::size_t at,
                   const std::function<void(int, std::size_t, std::uint8_t, std::uint32_t)>& each) const {
        static constexpr std::size_t coefficients[] = {0, 3, 6, 10};
        const std::size_t first = image_.word(at + 11), variables = image_.byte(at + 13) & 3;
        for (std::size_t i = first; i < first + variables + coefficients[variables]; ++i) {
            const std::size_t term = base() + kEquationSize * count_ + kTermSize * i;
            const std::uint8_t type = image_.byte(term);
            each(static_cast<int>(i - first), term, type, type == kVariableTerm ? image_.byte(term + 1) : image_.word(term + 1));
        }
    }

    const BiosImage& image_;
    std::size_t vfe_;
    std::uint32_t count_ = 0;
};

// The rows of the clock table, in the order the driver numbers its clocks, and the word that names each.
struct Clock {
    std::uint8_t row;
    std::uint16_t name;
};
constexpr Clock kCore{0, 0x43}, kFollowers[] = {{1, 0x84}, {3, 0xC5}};  // the crossbar and SYS

// Nothing for a BIOS whose clock table has another layout.
std::optional<std::size_t> clock_table(const BiosImage& image) {
    const BitToken* token = image.token('C');
    if (!token || token->size < 12) return std::nullopt;
    const std::size_t at = image.pointer('C', 8);
    const Bytes header = image.span(at, 6);
    if (header[0] != 0x50 || header[1] != 13 || header[2] != 15 || !header[3]) return std::nullopt;
    return at;
}
// The programming entry that holds the V/F equation of a clock.
std::uint32_t clock_entry(const BiosImage& image, std::size_t table, const Clock& clock) {
    constexpr std::uint8_t kSlave = 2;
    const std::size_t stride = 15 + std::size_t{3} * image.byte(table + 5);
    if (clock.row >= image.byte(table + 3)) bad_layout("a clock is absent from the clock table");
    const std::size_t row = table + image.byte(table + 1) + stride * clock.row;
    const std::uint8_t entry = image.byte(row + 1);
    if (image.byte(row) != kSlave || image.word(row + 9) != clock.name || image.byte(row + 2) != entry)
        bad_layout("unrecognized row of the clock table");
    return entry;
}

// What has to change so that a set of clocks no longer follows the temperature.
struct Plan {
    Set equations;                          // of these clocks
    std::map<std::uint32_t, bool> limited;  // by variable: whether it is a difference
    std::vector<Use> moved;                 // these read the fixed temperature instead
    bool follows = false;                   // the value of a temperature enters the clock
    float celsius = kLockedCelsius;         // the lowest temperature that all of their ranges allow
};

class TemperaturePlanner {
public:
    explicit TemperaturePlanner(const Equations& equations) : equations_(equations) {}

    // fixed: the temperature another plan already fixes, for clocks that share theirs.
    void add(Plan& plan, std::uint32_t root, std::optional<std::uint32_t> fixed) const {
        for (const std::uint32_t index : equations_.reachable({root})) {
            plan.equations.insert(index);
            for (const Use& use : equations_.uses(index)) add(plan, use, fixed);
        }
    }
    // By this version, or by an earlier one at its own value.
    bool already_fixed(std::uint32_t temperature) const {
        const float low = equations_.low(temperature);
        return low == equations_.high(temperature) && low >= kLockedCelsius && low <= kEarlierCelsius;
    }
    // Whether nothing but these clocks reads or decides what the plan changes.
    bool exclusive(const Plan& plan, const std::vector<std::uint32_t>& others) const {
        const Set shared = equations_.reachable(others);
        if (std::any_of(plan.moved.begin(), plan.moved.end(),
                        [&](const Use& use) { return shared.count(use.equation) != 0; }))
            return false;
        for (std::uint32_t index = 0; index < equations_.count(); ++index) {
            if (!equations_.active(index) || (plan.equations.count(index) && !shared.count(index))) continue;
            for (const Use& use : equations_.uses(index)) {
                if (beyond_operation(use)) continue;
                const Set parts = equations_.parts(use.variable);
                if (std::any_of(parts.begin(), parts.end(),
                                [&](std::uint32_t part) { return plan.limited.count(part) != 0; }))
                    return false;
            }
        }
        return true;
    }

private:
    bool beyond_operation(const Use& use) const {
        return use.compared && equations_.kind_of(use.variable) == kTemperature && use.limit >= kNeverReached;
    }
    void add(Plan& plan, const Use& use, std::optional<std::uint32_t> fixed) const {
        const Set parts = equations_.parts(use.variable);
        const bool temperature = std::any_of(parts.begin(), parts.end(), [&](std::uint32_t part) {
            return equations_.kind_of(part) == kTemperature;
        });
        if (!temperature || beyond_operation(use)) return;
        const bool difference = equations_.derived(use.variable);
        // Constants are fuses whose limits are equal.
        const bool plain = std::all_of(parts.begin(), parts.end(), [&](std::uint32_t part) {
            return equations_.derived(part) || equations_.kind_of(part) == kTemperature ||
                   equations_.low(part) == equations_.high(part);
        });
        if (difference && (!use.compared || !plain || equations_.low(use.variable) != 0 ||
                           !(equations_.high(use.variable) >= 0)))
            bad_layout("the clock uses temperature in a way that is not understood");
        if (!difference && !already_fixed(use.variable)) {
            if (!(equations_.low(use.variable) <= kEarlierCelsius && equations_.high(use.variable) >= kEarlierCelsius))
                bad_layout("the temperature range of the clock is not understood");
            plan.celsius = std::max(plan.celsius, equations_.low(use.variable));
        }
        plan.follows |= !difference && !use.compared;
        if (!difference && fixed && !plan.limited.count(use.variable)) plan.moved.push_back(use);
        else plan.limited[use.variable] = difference;
    }

    const Equations& equations_;
};

}  // namespace

void BiosDecoder::core_curve() {
    const auto table = clock_table(image_);
    if (!table) return;
    const std::uint32_t entry = clock_entry(image_, *table, kCore);
    const Equations equations(image_, image_.pointer('P', 0x20));
    const std::vector<ClockRoot> roots = voltage_clock_roots(image_, equations.base(), equations.count());
    // The equation that only this clock starts from.
    const auto root_of = [&](std::uint32_t wanted) -> std::uint32_t {
        for (const ClockRoot& one : roots)
            if (one.uses.size() == 1 && one.uses[0].entry == wanted && one.uses[0].kind == 1) return one.equation;
        bad_layout("a clock has no V/F equation of its own");
    };
    // What everything but these clocks starts from: the other clocks and the voltage limits.
    const std::size_t rail = image_.pointer('P', 0x68);
    if (image_.span(rail, 3) != Bytes{0x30, 5, 65}) bad_layout("unrecognized rail selector layout");
    const auto others = [&](const Set& mine) {
        std::vector<std::uint32_t> found;
        for (const ClockRoot& one : roots)
            if (!mine.count(one.equation)) found.push_back(one.equation);
        for (std::uint32_t i = 0; i < image_.byte(rail + 3); ++i)
            for (const std::uint8_t delta : kRailEquationWords) found.push_back(image_.word(rail + 5 + 65 * i + delta));
        return found;
    };

    const TemperaturePlanner planner(equations);
    const std::uint32_t core = root_of(entry);
    Plan plan;
    planner.add(plan, core, std::nullopt);
    if (!plan.follows) return;  // this core clock does not follow the temperature
    const auto fixed = std::find_if(plan.limited.begin(), plan.limited.end(), [](const auto& one) { return !one.second; });
    const std::uint32_t temperature = fixed->first;

    // The core clock does not depend on whether the other two are understood.
    bool followers = false;
    try {
        Plan all = plan;
        Set mine{core};
        for (const Clock& clock : kFollowers) {
            const std::uint32_t root = root_of(clock_entry(image_, *table, clock));
            mine.insert(root);
            planner.add(all, root, temperature);
        }
        if (!planner.exclusive(all, others(mine)))
            bad_layout("another clock or a voltage limit uses the temperature of the crossbar or SYS clock");
        plan = std::move(all);
        followers = true;
    } catch (const Error& error) {
        if (!planner.exclusive(plan, others({core})))
            bad_layout("another clock or a voltage limit uses the temperature of the core clock");
        diagnose("crossbar and SYS clock curves", error.what());
    }

    Json variables = Json::array(), offsets = Json::array(), raw = Json::array(), moved = Json::array();
    bool locked = plan.moved.empty();
    for (const auto& [index, difference] : plan.limited) {
        const float high = equations.high(index);
        const bool current = !difference && planner.already_fixed(index) && high < kEarlierCelsius;
        const float wanted = difference ? 0 : current ? high : plan.celsius;
        locked = locked && high == wanted && equations.low(index) == wanted;
        offsets.push_back(equations.variable_at(index) + 1);
        raw.push_back(equations.low(index));
        offsets.push_back(equations.variable_at(index) + 5);
        raw.push_back(high);
        variables.push_back({{"index", index},
                             {"offset", equations.variable_at(index) + 1},
                             {"minimum", equations.low(index)},
                             {"maximum", high},
                             {"locked", wanted}});
    }
    for (const Use& use : plan.moved)
        moved.push_back({{"offset", use.at},
                         {"equation", use.equation},
                         {"term", use.term},
                         {"variable", use.variable},
                         {"locked", temperature}});
    fields_.push_back({{"key", kBoostLock},
                       {"label", "Boost Lock+"},
                       {"group", "Core clock curve"},
                       {"units", "enabled"},
                       {"current", locked},
                       {"minimum", 0},
                       {"maximum", 1},
                       {"capability", locked ? "read-only" : "editable"},
                       {"reason", locked ? "Boost Lock+ is on. Restore previous registry settings turns it off." : ""},
                       {"offsets", offsets},
                       {"width", 4},
                       {"encoding", "f"},
                       {"scale", 1},
                       {"mask", 1},
                       {"raw", raw.front()},
                       {"raw_values", raw},
                       {"limited_variables", variables},
                       {"moved_inputs", moved},
                       {"crossbar_and_sys", followers},
                       {"evidence", {{"layout", "this project"}, {"runtime_effect", "unverified"}}}});
}

}  // namespace druta::ui::overrides
