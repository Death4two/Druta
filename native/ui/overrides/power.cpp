// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "power.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <map>
#include <utility>

namespace druta::ui::overrides {
namespace {

constexpr std::array<const char*, 3> kBounds{"minimum", "default", "maximum"};
constexpr std::array<const char*, 3> kIdentity{"type", "channel", "unit"};
constexpr const char* kEvidence = "vbios-fields/rated-max-transform-contract.json";

// Class in a V4 BIOS power row -> policy type in the driver.
constexpr std::pair<int, int> kRuntimeTypes[] = {{1, 0},   {2, 3},   {3, 4},   {4, 27},  {5, 28},  {6, 17},
                                                 {7, 18},  {8, 19},  {9, 20},  {10, 31}, {11, 30}, {12, 33},
                                                 {13, 32}, {14, 34}, {15, 36}, {16, 35}};

struct Selected {
    std::string key;
    int index;
    std::string role;
};
std::vector<Selected> selected(const Json& changes) {
    require(changes.is_object(), "Power policy changes need a field mapping");
    std::vector<Selected> found;
    for (const auto& item : changes.items())
        for (const char* role : kBounds)
            if (const int index = field_index(item.key(), "power.", std::string(".") + role); index >= 0)
                found.push_back({item.key(), index, role});
    return found;
}
std::string bound_key(int index, const std::string& role) { return "power." + std::to_string(index) + "." + role; }

using Rows = std::map<std::int64_t, const Json*>;
Rows by_index(const Json& rows) {
    require(rows.is_null() || rows.is_array(), "Power policy metadata is malformed");
    Rows found;
    for (const Json& row : rows) {
        const Json& index = member(row, "policy");
        require(integer_in(index, 0, INT64_MAX), "Power policy metadata contains an invalid index");
        require(found.emplace(index.get<std::int64_t>(), &row).second,
                "Power policy metadata contains a duplicate index");
    }
    return found;
}
// The policy's row when its INFO, CONTROL and STATUS records agree, or null.
const Json& usable_row(const Rows& rows, const Json& index) {
    static const Json none;
    const auto found = index.is_number_integer() ? rows.find(index.get<std::int64_t>()) : rows.end();
    return found != rows.end() && member(*found->second, "consistent") == true ? *found->second : none;
}
bool same_identity(const Json& a, const Json& b) {
    return std::all_of(kIdentity.begin(), kIdentity.end(),
                       [&](const char* name) { return member(a, name) == member(b, name); });
}

Json bounds(const Json& values, const std::string& what) {
    Json result = Json::object();
    for (const char* name : kBounds) {
        const Json& value = member(values, name);
        if (!integer_in(value, 0, INT32_MAX)) fail(what + ": missing or invalid power bounds");
        result[name] = value;
    }
    if (result["minimum"] > result["default"] || result["default"] > result["maximum"])
        fail(what + ": inconsistent power bounds");
    return result;
}

// ---- the rated-maximum transform ----------------------------------------------------------------------
//
// For runtime types 17 and 18 the GB20x driver may ignore the BIOS maximum and rebuild it from the default.
// Whether it does shows where the two differ: some policies keep the maximum of the BIOS.

bool rated_type(const Json& type) { return type == 17 || type == 18; }
bool rated_architecture(const Json& architecture) {
    const Json& implementation = member(architecture, "implementation");
    return member(architecture, "generation") == 10 && member(architecture, "architecture") == 0x1B0 &&
           integer_in(implementation, 2, 7) && implementation != 4;
}
Json project(Json values, const Json& mode) {
    require(mode == "native" || mode == "rated-maximum", "Unknown power policy contract mode");
    if (mode == "rated-maximum") values["maximum"] = values["default"];
    return values;
}
void require_rated_layout(const Json& inspection, const std::array<const Json*, 3>& fields, int index) {
    const Json& table =
        bios_power_table(inspection, "The transformed power policy needs one understood BIOS power table");
    const Json& header = member(table, "header_size");
    require(member(table, "version") == 0x40 && (header == 0x38 || header == 0x3D) && member(table, "stride") == 0x66 &&
                integer_in(member(table, "count"), std::int64_t{index} + 1, 255),
            "The transformed power policy BIOS layout is not understood");
    for (const Json* field : fields) {
        const Json &kind = member(*field, "policy_type"), &binding = member(*field, "runtime_binding");
        require((kind == 6 || kind == 7) && member(binding, "vbios_type") == kind &&
                    member(binding, "policy_index") == index &&
                    member(binding, "channel") == member(*field, "channel") &&
                    member(binding, "units") == member(*field, "units") &&
                    member(binding, "runtime_type") == power_runtime_type(kind),
                "The transformed policy class, index or BIOS field binding differs");
    }
}

// NVML's generation and, for Blackwell, the chip family from NVAPI: only GB20x applies the transform.
Json read_architecture(dc_gpu* gpu) {
    constexpr std::uint32_t kGetArchInfo = 0xD8265D24, kSize = 16;  // version, architecture, implementation, revision
    std::uint32_t generation = 0;
    require(dc_gpu_architecture(gpu, &generation) == DC_OK,
            "GPU architecture could not be read; refresh and retry", Fault::transient);
    if (generation != 10) return {{"generation", generation}};
    for (int attempt = 0; attempt < 2; ++attempt) {
        for (const std::uint32_t revision : {2u, 1u}) {
            const std::uint32_t version = kSize | revision << 16;
            Bytes packet(kSize);
            put32(packet, 0, version);
            int status = 0;
            try {
                status = nvapi_call(gpu, kGetArchInfo, packet);
            } catch (const Error& error) {
                require(error.fault != Fault::unsupported,
                        "Blackwell implementation metadata is unavailable; refresh and retry", Fault::unsupported);
                break;
            }
            if (status == -9) continue;  // incompatible structure version
            if (status != 0 || u32(packet, 0) != version || !u32(packet, 4)) break;
            return {{"generation", generation}, {"architecture", u32(packet, 4)}, {"implementation", u32(packet, 8)}};
        }
    }
    fail("Blackwell implementation metadata could not be read; refresh and retry", Fault::transient);
}

// ---- limit sets ----------------------------------------------------------------------------------------------

struct SetLimit {
    std::string key, role;
    int policy;
    Json value;
};
// The limits of the sets in use: the driver reports every limit of such a set.
std::vector<SetLimit> loaded_set_limits(const Rows& rows, const Json& inspection) {
    std::map<Json, std::vector<SetLimit>> sets;
    for (const Json& field : member(inspection, "fields"))
        if (field.contains("power_set") && field.at("capability") == "editable")
            sets[field["power_set"]].push_back({field.at("key"), field.at("power_set_role"),
                                                field.at("power_set_policy"), field.at("current")});
    // An earlier edit can give the set in use the values of another one; only the edited set is meant then.
    const Json& edited = member(inspection, "edited_power_sets");
    std::vector<SetLimit> found, known;
    for (auto& [set, limits] : sets)
        if (std::all_of(limits.begin(), limits.end(), [&](const SetLimit& one) {
                return member(usable_row(rows, one.policy), one.role.c_str()) == one.value;
            })) {
            const bool ours = edited.is_array() && std::find(edited.begin(), edited.end(), set) != edited.end();
            std::move(limits.begin(), limits.end(), std::back_inserter(ours ? known : found));
        }
    return known.empty() ? found : known;
}
// What the driver starts from: the limits of the policy, replaced by those of the set.
Json with_set(Json rom, const Json& set) {
    for (const auto& limit : set.items()) rom[limit.key()] = limit.value();
    // A set with nothing but a maximum caps the default of the policy.
    if (set.contains("maximum") && !set.contains("default") && rom["default"] > rom["maximum"])
        rom["default"] = rom["maximum"];
    return rom;
}

// ---- the contract -----------------------------------------------------------------------------------------

using Fields = std::map<Json, const Json*>;
Json policy_entry(int index, const std::string& key, const Json& row, const Json& architecture, const Json& inspection,
                  const Fields& fields, const std::vector<SetLimit>& sets, const Json& changes) {
    std::array<const Json*, 3> peers{};
    for (std::size_t i = 0; i < peers.size(); ++i) {
        const auto found = fields.find(bound_key(index, kBounds[i]));
        if (row.is_null() || found == fields.end()) fail(key + ": runtime policy or BIOS bounds are unavailable");
        peers[i] = found->second;
    }
    const Json &unit = member(row, "unit"), &type = member(row, "type");
    Json rom_before = Json::object();
    for (std::size_t i = 0; i < peers.size(); ++i) {
        const Json& peer = *peers[i];
        const Json& runtime_type = member(member(peer, "runtime_binding"), "runtime_type");
        if (runtime_type.is_null() || type != runtime_type)
            fail(key + ": BIOS-to-runtime policy class mapping is unavailable or differs");
        if (member(peer, "policy") != index || member(peer, "channel") != member(row, "channel") ||
            member(peer, "units") != unit || (unit != "mW" && unit != "mA"))
            fail(key + ": runtime policy identity differs from the BIOS field");
        rom_before[kBounds[i]] = member(peer, "current");
    }
    rom_before = bounds(rom_before, key);
    Json rom_after = rom_before;
    for (const char* role : kBounds)
        if (changes.contains(bound_key(index, role))) rom_after[role] = changes[bound_key(index, role)];
    rom_after = bounds(rom_after, key);

    Json set_before = Json::object(), set_after = Json::object(), set_changes = Json::object();
    for (const SetLimit& one : sets) {
        if (one.policy != index) continue;
        set_before[one.role] = one.value;
        set_after[one.role] = changes.value(bound_key(index, one.role), one.value);
    }
    // A raised default the policy itself allows must fit into the set too.
    if (const Json wanted = set_after.contains("default")                    ? set_after["default"]
                            : rom_after["default"] > rom_before["default"] ? rom_after["default"] : Json(0);
        set_after.contains("maximum") && !changes.contains(bound_key(index, "maximum")) && set_after["maximum"] < wanted)
        set_after["maximum"] = wanted;
    for (const SetLimit& one : sets)
        if (one.policy == index && set_after[one.role] != one.value) set_changes[one.key] = set_after[one.role];

    const Json before = bounds(row, key), start = bounds(with_set(rom_before, set_before), key);
    const bool needs_architecture = rated_type(type), kept = before == start && before["maximum"] != before["default"],
               rated = needs_architecture && !kept && rated_architecture(architecture);
    require(!needs_architecture || architecture.is_object(), "GPU architecture could not be read; refresh and retry");
    if (rated) {
        require_rated_layout(inspection, peers, index);
        // A default above the stored maximum has to take it along.
        const Json maximum = member(changes, bound_key(index, "maximum"));
        const bool raised = maximum == rom_after["default"] && maximum > rom_before["maximum"];
        if (!maximum.is_null() && !raised)
            fail(bound_key(index, "maximum") + ": the driver rebuilds this maximum from the rated/default limit; edit " +
                 bound_key(index, "default") + " to change the active ceiling and leave BIOS maximum unchanged");
    }
    const char* mode = rated ? "rated-maximum" : "native";
    if (before != project(start, mode))
        fail(key + ": driver adapts the BIOS limits outside the understood mapping");
    Json entry = {{"schema", 2},
            {"policy", index},
            {"mode", mode},
            {"type", type},
            {"channel", member(row, "channel")},
            {"unit", unit},
            {"before_bounds", before},
            {"after_bounds", project(bounds(with_set(rom_after, set_after), key), mode)},
            {"rom_before_bounds", rom_before},
            {"rom_after_bounds", rom_after},
            {"architecture", needs_architecture ? architecture : Json()},
            {"evidence", rated ? Json(kEvidence) : Json()}};
    if (!set_before.empty())
        entry.update({{"set_before", set_before}, {"set_after", set_after}, {"set_changes", set_changes}});
    return entry;
}

// Understood policies the edit does not touch, whose limits must survive it.
Json preserved_policies(const Rows& rows, const std::map<int, Json>& edited) {
    Json preserved = Json::object();
    for (const auto& [index, row] : rows) {
        const Json &type = member(*row, "type"), &unit = member(*row, "unit"), &channel = member(*row, "channel");
        const bool known = std::any_of(std::begin(kRuntimeTypes), std::end(kRuntimeTypes),
                                       [&](const auto& one) { return type == one.second; });
        if ((index <= INT32_MAX && edited.count(static_cast<int>(index))) || usable_row(rows, index).is_null() ||
            !known || (unit != "mW" && unit != "mA") || !is_integer(channel))
            continue;
        try {
            preserved[std::to_string(index)] = {{"policy", index},     {"type", type}, {"channel", channel},
                                                {"unit", unit}, {"bounds", bounds(*row, "policy")}};
        } catch (const Error&) {  // a row without usable limits is not something this edit can promise to keep
        }
    }
    return preserved;
}

// A saved schema 2 entry is self-consistent. Independent of any observation.
void check_entry(const std::string& key, int index, const Json& entry) {
    if (member(entry, "schema") != 2 || member(entry, "policy") != index)
        fail(key + ": power policy contract identity is invalid");
    const Json rom_before = bounds(member(entry, "rom_before_bounds"), key),
               rom_after = bounds(member(entry, "rom_after_bounds"), key);
    Json set_before = Json::object(), set_after = Json::object();
    if (entry.contains("set_changes")) {
        set_before = member(entry, "set_before");
        set_after = member(entry, "set_after");
        const Json& changes = entry["set_changes"];
        require(set_before.is_object() && set_after.is_object() && changes.is_object(),
                "Saved power policy contracts are malformed");
        for (const auto& change : changes.items()) {
            const std::size_t dot = change.key().rfind('.');
            require(change.key().rfind("power_set.", 0) == 0 &&
                        change.value() == member(set_after, change.key().substr(dot + 1).c_str()),
                    "Saved power policy contracts are malformed");
        }
    }
    const Json& mode = member(entry, "mode");
    if (mode == "rated-maximum" &&
        (!rated_type(member(entry, "type")) || !rated_architecture(member(entry, "architecture"))))
        fail(key + ": transformed policy architecture or class is invalid");
    if (bounds(member(entry, "before_bounds"), key) != project(with_set(rom_before, set_before), mode) ||
        bounds(member(entry, "after_bounds"), key) != project(with_set(rom_after, set_after), mode))
        fail(key + ": power policy contract projection is inconsistent");
}
void check_request(const Selected& one, const Json& entry, const Json& changes) {
    if (member(member(entry, "rom_after_bounds"), one.role) != changes.at(one.key))
        fail(one.key + ": requested value differs from the prepared power policy contract");
}

std::string number(const Json& value) { return value.is_null() ? "nothing" : value.dump(); }

// ---- the family ---------------------------------------------------------------------------------------------

std::int32_t DC_CALL policy_inputs(void* context, std::int32_t* has, std::int64_t* mw, dc_cl_statics* statics) {
    auto& gpu = *static_cast<dc_gpu*>(context);
    dc_capabilities found{};
    found.size = sizeof(found);
    if (dc_gpu_capabilities_get(&gpu, &found) == DC_OK) {
        const auto take = [&](std::uint32_t bit, std::uint32_t value, std::int32_t& state, std::int64_t& out) {
            if (!(found.present & bit)) return;
            state = DC_CL_STATIC_VALUE;
            out = value;
        };
        take(DC_C_PL_MIN, found.pl_min_mw, statics->pl_min_state, statics->pl_min_mw);
        take(DC_C_PL_DEF, found.pl_def_mw, statics->pl_def_state, statics->pl_def_mw);
        take(DC_C_PL_MAX, found.pl_max_mw, statics->pl_max_state, statics->pl_max_mw);
    }
    std::uint32_t value = 0;
    dc_error error{};
    error.size = sizeof(error);
    if (dc_pl_read(&gpu, statics, has, &value, &error) != DC_OK) *has = 0;
    *mw = value;
    return 0;
}

Json read(dc_gpu* gpu) {
    GpuLock lock(gpu);
    std::array<dc_policy_row, 32> found{};
    for (dc_policy_row& row : found) row.size = sizeof(row);
    std::uint32_t count = 0;
    dc_error error{};
    error.size = sizeof(error);
    // Without a clamp confirmation only "named_current" of an over-range derived current can differ.
    require_policy_read(dc_cl_power_policies_read(gpu, nullptr, nullptr, policy_inputs, gpu, found.data(),
                                                  static_cast<std::uint32_t>(found.size()), &count, &error),
                        error);
    require(count <= found.size(), "The driver reported more power policies than its mask can hold", Fault::malformed);
    Json rows = Json::array();
    for (std::uint32_t i = 0; i < count; ++i) {
        const dc_policy_row& row = found[i];
        rows.push_back({{"policy", row.policy},
                        {"type", row.type},
                        {"channel", row.channel},
                        {"unit", row.unit == 0 ? Json("mW") : row.unit == 1 ? Json("mA") : Json()},
                        {"minimum", row.minimum},
                        {"default", row.default_value},
                        {"maximum", row.maximum},
                        {"requested", row.requested},
                        {"limit", row.limit},
                        {"value", row.value},
                        {"pinned", row.has_pinned ? Json(row.pinned) : Json()},
                        {"named_current", row.named_current != 0},
                        {"board", row.board != 0},
                        {"maybe_board", row.maybe_board},
                        {"consistent", row.consistent != 0},
                        {"in_range", row.in_range != 0},
                        {"writable", row.writable != 0}});
    }
    return rows;
}

Json plan(dc_gpu* gpu, const Image& image, const Json& changes) {
    const std::vector<Selected> edits = selected(changes);
    if (edits.empty()) return Json::object();
    dc_gpu_identity identity{};
    identity.size = sizeof(identity);
    require(dc_gpu_identity_get(gpu, &identity) == DC_OK && !identity.pairing_error[0],
            "A paired power policy adapter is unavailable", Fault::identity);
    Json rows;
    try {
        rows = read(gpu);
    } catch (const Error& error) {
        fail(std::string("Power policy metadata is unavailable: ") + error.what(), error.fault);
    }
    const Rows found = by_index(rows);
    const bool needs_architecture = std::any_of(edits.begin(), edits.end(), [&](const Selected& one) {
        return rated_type(member(usable_row(found, one.index), "type"));
    });
    return power_policy_contract(rows, needs_architecture ? read_architecture(gpu) : Json(), image.inspection, changes);
}

void validate(const Json& changes, const Json& saved) {
    require(saved.is_object(), "Saved power policy contracts are malformed");
    for (const Selected& one : selected(changes)) {
        const Json& entry = member(saved, one.key);
        if (!entry.is_object() || !entry.contains("schema")) continue;  // an older receipt; checked by its limit
        check_entry(one.key, one.index, entry);
        check_request(one, entry, changes);
    }
}

std::vector<std::string> verify(const Json& rows, const Json& saved, bool restore) {
    require(saved.is_object(), "Saved power policy contracts are malformed");
    Json changes = Json::object();
    for (const Selected& one : selected(saved)) {
        const Json& entry = saved.at(one.key);
        const Json& value = restore ? member(entry, "before") : member(member(entry, "rom_after_bounds"), one.role);
        if (value.is_null()) fail(one.key + ": the saved power policy contract lacks the expected limit");
        changes[one.key] = value;
    }
    return verify_power_policies(rows, changes, saved, restore);
}

}  // namespace

int power_runtime_type(const Json& bios_class) {
    for (const auto& [bios, runtime] : kRuntimeTypes)
        if (bios_class == bios) return runtime;
    return -1;
}

int field_index(const std::string& key, const std::string& prefix, const std::string& suffix) {
    constexpr int kCap = 1000000;
    if (key.size() <= prefix.size() + suffix.size() || key.compare(0, prefix.size(), prefix) != 0 ||
        key.compare(key.size() - suffix.size(), suffix.size(), suffix) != 0)
        return -1;
    int index = 0;
    for (std::size_t i = prefix.size(); i < key.size() - suffix.size(); ++i) {
        if (key[i] < '0' || key[i] > '9') return -1;
        index = std::min(index * 10 + (key[i] - '0'), kCap);
    }
    return index;
}

const Json& bios_power_table(const Json& inspection, const char* message) {
    const Json* found = nullptr;
    const Json& tables = member(inspection, "tables");
    if (tables.is_array())
        for (const Json& table : tables)
            if (member(table, "name") == "power") {
                require(!found, message);
                found = &table;
            }
    require(found, message);
    return *found;
}

void require_policy_read(dc_status status, const dc_error& error) {
    if (status == DC_OK) return;
    const Fault fault = error.kind == DC_ERR_TRANSIENT     ? Fault::transient
                        : error.kind == DC_ERR_UNSUPPORTED ? Fault::unsupported
                                                           : Fault::invalid;
    fail(error.message[0] ? error.message : "The driver's power policy table is unavailable", fault);
}

Json power_policy_contract(const Json& rows, const Json& architecture, const Json& inspection, const Json& changes) {
    const std::vector<Selected> edits = selected(changes);
    if (edits.empty()) return Json::object();
    const Rows policies = by_index(rows);
    Fields fields;
    const Json& listed = member(inspection, "fields");
    require(listed.is_null() || listed.is_array(), "The BIOS inspection is malformed");
    for (const Json& field : listed)
        require(field.is_object() && !member(field, "key").is_structured() &&
                    fields.emplace(member(field, "key"), &field).second,
                "BIOS fields contain a duplicate binding");
    const std::vector<SetLimit> sets = loaded_set_limits(policies, inspection);
    std::map<int, Json> edited;
    Json contracts = Json::object();
    for (const Selected& one : edits) {
        auto found = edited.find(one.index);
        if (found == edited.end())
            found = edited.emplace(one.index, policy_entry(one.index, one.key, usable_row(policies, one.index),
                                                           architecture, inspection, fields, sets, changes)).first;
        Json& contract = contracts[one.key] = found->second;
        contract["before"] = found->second["before_bounds"][one.role];
    }
    const Json preserved = preserved_policies(policies, edited);
    for (Json& contract : contracts) contract["preserved_policies"] = preserved;
    return contracts;
}

Json power_set_changes(const Json& contracts) {
    Json changes = Json::object();
    if (contracts.is_object())
        for (const Json& contract : contracts)
            for (const auto& change : member(contract, "set_changes").items()) changes[change.key()] = change.value();
    return changes;
}

std::vector<std::string> verify_power_policies(const Json& rows, const Json& changes, const Json& contracts,
                                               bool restore) {
    const std::vector<Selected> edits = selected(changes);
    if (edits.empty()) return {};
    require(contracts.is_null() || contracts.is_object(), "Saved power policy contracts are malformed");
    const Rows policies = by_index(rows);
    std::vector<std::string> checked;
    for (const Selected& one : edits) {
        const std::string& key = one.key;
        const Json &row = usable_row(policies, one.index), &contract = member(contracts, key);
        if (row.is_null()) fail(key + ": runtime policy readback is unavailable");
        const bool saved = !contract.empty();
        if (saved && !contract.is_object()) fail(key + ": the saved power policy contract is malformed");
        if (saved && !same_identity(row, contract)) fail(key + ": runtime policy identity changed");
        checked.push_back(key);
        if (!saved || !contract.contains("schema")) {
            const Json& wanted = restore && saved ? member(contract, "before") : changes.at(key);
            const Json& actual = member(row, one.role);
            if (actual.is_null() || actual != wanted)
                fail(key + ": BIOS value " + number(wanted) + " loaded, but runtime policy reports " + number(actual));
            continue;
        }
        check_entry(key, one.index, contract);
        if (!restore) check_request(one, contract, changes);
        const Json &expected = contract.at(restore ? "before_bounds" : "after_bounds"), actual = bounds(row, key);
        if (actual != expected) {
            std::string details;
            for (const char* name : kBounds)
                details += (details.empty() ? "" : ", ") + std::string(name) + " " + number(actual[name]) +
                           " (expected " + number(expected[name]) + ")";
            fail(key + ": runtime policy reports different bounds: " + details);
        }
        const auto preserved = contract.find("preserved_policies");
        if (preserved == contract.end()) continue;
        if (!preserved->is_object()) fail(key + ": the saved power policy contract is malformed");
        for (const Json& peer : *preserved) {
            const Json& observed = usable_row(policies, member(peer, "policy"));
            if (observed.is_null() || !same_identity(observed, peer) ||
                bounds(observed, key) != bounds(member(peer, "bounds"), key))
                fail(key + ": unselected policy " + number(member(peer, "policy")) + " metadata changed");
        }
    }
    return checked;
}

const Family power_policy_family{"policy_contracts", "policies", read, plan, validate, nullptr, verify, false};

}  // namespace druta::ui::overrides
