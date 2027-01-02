// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
// Decoding and editing of a synthetic VBIOS capture.
#include "overrides/bios_fields.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <initializer_list>

#include "bios_fixture.h"
#include "overrides/bios_fields_internal.h"
#include "overrides/bios_file.h"
#include "overrides/core_curve.h"

using namespace druta::ui::overrides;
using namespace druta::ui::overrides::fixture;

namespace {

Json field(const Bytes& image, const char* key) { return field_of(inspect_bios(image), key); }
Json field(const Bytes& image, const char* key, const char* name) { return member(field(image, key), name); }
bool editable(const Bytes& image, const char* key) { return field(image, key, "capability") == "editable"; }

std::string refusal(const Bytes& image, const Json& changes, Fault fault = Fault::invalid) {
    try {
        plan_bios_edit(image, changes);
    } catch (const Error& error) {
        CHECK(error.fault == fault);
        return error.what();
    }
    return "accepted";
}
bool rejected(const Bytes& image) {
    try {
        inspect_bios(image);
    } catch (const Error& error) {
        return error.fault == Fault::malformed;
    }
    return false;
}

// A regulator with 180 steps of 5 mV: a leading and a following device on NVVDD, one on MSVDD.
Bytes regulator_table() {
    Bytes table = header(4 + 32 * 4, {0x10, 4, 32, 4});
    const auto wide = [&](std::size_t at, unsigned value) {
        for (int i = 0; i < 3; ++i) table[at + i] = static_cast<std::uint8_t>(value >> 8 * i);
    };
    for (const std::size_t i : {0, 1, 3}) {
        const std::size_t row = 4 + 32 * i;
        table[row] = 2, table[row + 1] = i == 3, table[row + 7] = 0xFF, table[row + 19] = 1;
        table[row + 11] = i == 1 ? 3 : 0, table[row + 15] = i != 1, table[row + 23] = static_cast<std::uint8_t>(0x81 + i);
        wide(row + 4, 600000), wide(row + 8, 445000), wide(row + 12, 1280000);
        wide(row + 16, 400000), wide(row + 20, 900000);
    }
    return table;
}

}  // namespace

TEST(bios_power_limit_sets) {
    const auto rom = [](const Bytes& sets) { return Rom().add(kPointersP + 0xF4, 0x21, kLimitSets, sets).bytes(); };
    const Bytes sets = limit_sets({{4, 2, false, 150000}, {7, 2, false, 450000}, {7, 2, true, 360000}});
    const Bytes image = rom(sets);
    CHECK_EQ(field(image, "power_set.4.2.maximum")["current"], 150000);
    CHECK_EQ(field(image, "power_set.7.2.default")["current"], 360000);
    const Bytes edited = applied(image, plan_bios_edit(image, {{"power_set.7.2.maximum", 500000}}));
    CHECK_EQ(field(edited, "power_set.7.2.maximum")["current"], 500000);
    CHECK_EQ(field(edited, "power.2.maximum")["current"], 450000);
    CHECK_EQ(refusal(image, {{"power_set.7.2.maximum", 350000}}), "power_set.7.2 requires minimum <= default <= maximum");

    Bytes off = sets, other = sets, unknown = sets;
    off[kFirstLimitSet + 73 * 7] = 0;
    other[3] = 5;                             // another geometry
    unknown[kFirstLimitSet + 73 * 7 + 3] = 2;  // a third kind of limit
    CHECK(field(rom(off), "power_set.7.2.maximum").is_null());
    CHECK(!field(rom(off), "power_set.4.2.maximum").is_null());
    CHECK(field(rom(other), "power_set.7.2.maximum").is_null());
    CHECK(!editable(rom(unknown), "power_set.4.2.maximum"));
    for (const Bytes& table : {off, other, unknown}) CHECK(editable(rom(table), "power.2.maximum"));
}

TEST(bios_power_edit_and_restore) {
    const Bytes image = Rom().bytes();
    const Json report = inspect_bios(image);
    CHECK_EQ(report["identity"]["vbios_version_raw"], 0x12345678);
    CHECK_EQ(report["selector"]["hex"], "123456789a");
    CHECK_EQ(report["images"].back()["complete"], false);

    const Json plan = plan_bios_edit(image, {{"power.2.maximum", 999000}, {"power.2.default", 360001}});
    const Bytes edited = applied(image, plan);
    CHECK_EQ(plan["expected_sha256"], sha256(edited));
    CHECK_EQ(plan["patches"].size(), 2u);
    CHECK_EQ(plan["changed_byte_count"], 4);  // the unchanged bytes of both words are not patched
    CHECK_EQ(u32(edited, policy_at(2) + 21), 999000u);
    CHECK_EQ(u32(edited, policy_at(2) + 17), 360001u);
    const Json restore = plan_bios_edit(edited, {{"power.2.maximum", 450000}, {"power.2.default", 360000}});
    CHECK(applied(edited, restore) == image);
    CHECK(plan_bios_edit(image, {{"power.2.maximum", 450000}})["patches"].empty());

    Json reordered = plan;
    std::swap(reordered["fields"][0], reordered["fields"][1]);
    CHECK(same_bios_plan(plan, reordered));
    reordered["patches"][0]["after"] = "00";
    CHECK(!same_bios_plan(plan, reordered));
}

TEST(bios_refuses_invalid_requests) {
    const Bytes image = Rom().bytes();
    CHECK_EQ(refusal(image, Json::object()), "changes must be a nonempty field/value mapping");
    CHECK_EQ(refusal(image, nullptr), "changes must be a nonempty field/value mapping");
    CHECK_EQ(refusal(image, {{"power.99.maximum", 1}}), "unknown field power.99.maximum");
    CHECK_EQ(refusal(image, {{"power.2.maximum", 450000.5}}),
             "power.2.maximum cannot represent the requested precision");
    CHECK_EQ(refusal(image, {{"power.2.maximum", 200000}}), "power.2 requires minimum <= default <= maximum");
    const Json unusable[] = {-1,           2147483648u, UINT64_MAX,     1e300, HUGE_VAL, std::nan(""),
                             true,         "450000",    Json::array(), nullptr};
    for (const Json& value : unusable)
        CHECK_EQ(refusal(image, {{"power.2.maximum", value}}), "power.2.maximum is outside its encoding bounds");
    // One bad change refuses the good one beside it.
    CHECK(refusal(image, {{"power.2.maximum", 460000}, {"power.3.maximum", 1}}) != "accepted");
}

TEST(bios_unknown_images_and_tables) {
    const Bytes good = Rom().bytes();
    CHECK(rejected({}));
    CHECK(rejected(Bytes(0x1000)));
    Bytes image = good;
    image[kBit + 11] ^= 1;
    CHECK(rejected(image));  // checksum
    image = good;
    put16(image, 0x84, 0x1002);
    CHECK(rejected(image));  // not an NVIDIA image
    image = good;
    put16(image, kBit + 12 + 6 + 4, 0xFFFF);
    CHECK(rejected(image));  // a token outside the image

    // A policy of an unknown class stays visible but cannot be edited.
    image = good;
    image[policy_at(2)] = 40;
    CHECK(!editable(image, "power.2.maximum"));
    CHECK(editable(image, "power.3.maximum"));
    CHECK(refusal(image, {{"power.2.maximum", 460000}}).find("power.2.maximum is read-only: ") == 0);

    // A capture that ends inside one table loses that table only.
    const Rom fans = fan_rom();
    Bytes cut = fans.bytes();
    cut.resize(0x4A08);
    CHECK(editable(cut, "power.2.maximum"));
    CHECK(field(cut, "fan.0.rpm_maximum").is_null());

    // A table whose object is not the expected one is not decoded.
    image = Rom().add(kPointersP + 0x80, 0x3A, 0x4500, header(15, {0x10, 10, 5, 1})).bytes();
    CHECK(field(image, "lpwr.gr_pg.0.enabled").is_null());
    CHECK(editable(image, "power.2.maximum"));

    const BiosImage parsed(good);
    CHECK_EQ(parsed.pointer('P', 0x2C), kPower);
    CHECK_EQ(parsed.own(kPower, 8).value_or(0), 0x13u);
    for (const auto& read : std::initializer_list<void (*)(const BiosImage&)>{
             [](const BiosImage& b) { b.span(b.bytes().size() - 1, 2); },
             [](const BiosImage& b) { b.span(SIZE_MAX, 2); },
             [](const BiosImage& b) { b.byte(b.bytes().size()); },
             [](const BiosImage& b) { b.dword(SIZE_MAX - 1); },
             [](const BiosImage& b) { b.own(kPower, 8, 0x14); },
             [](const BiosImage& b) { b.pointer('P', 0x50); }}) {
        bool threw = false;
        try {
            read(parsed);
        } catch (const Error& error) {
            threw = error.fault == Fault::malformed;
        }
        CHECK(threw);
    }
}

TEST(bios_policy_class_translation) {
    CHECK_EQ(power_runtime_type(0x40, 11), 30);
    CHECK_EQ(power_runtime_type(0x30, 1), 0);
    CHECK(power_runtime_type(0x40, 0).is_null() && power_runtime_type(0x40, 17).is_null());
    CHECK(power_runtime_type(0x30, 2).is_null());
    CHECK_EQ(short_power_runtime_type(8), 9);
    CHECK(short_power_runtime_type(2).is_null());
    CHECK(is_v40_runtime_type(36) && !is_v40_runtime_type(1));
}

TEST(bios_idle_power_can_only_be_disabled) {
    Bytes difr = header(11 + 18 * 2, {0x10, 11, 18, 2});
    put32(difr, 11, 0xF00000FF);
    const std::size_t at = 0x4500 + 11;
    const Bytes image = Rom().add(kPointersP + 0xE8, 0x8E, 0x4500, difr).bytes();
    CHECK(editable(image, "lpwr.difr.0.enabled") && !editable(image, "lpwr.difr.1.enabled"));
    CHECK(refusal(image, {{"lpwr.difr.1.enabled", true}}).find("read-only") != std::string::npos);
    CHECK_EQ(refusal(image, {{"lpwr.difr.0.enabled", 0}}), "lpwr.difr.0.enabled requires a boolean");
    // Flags of one word combine and leave its other bits alone.
    const Json plan = plan_bios_edit(image, {{"lpwr.difr.0.dfpr_enabled", false},
                                             {"lpwr.difr.0.sw_asr_enabled", true},
                                             {"lpwr.difr.0.cg_enabled", false}});
    CHECK_EQ(u32(applied(image, plan), at), 0xF00000F5u);
    CHECK_EQ(plan["patches"][0]["field_keys"].size(), 3u);
}

TEST(bios_fan_relationships) {
    const Bytes image = fan_rom().bytes();
    const Json report = inspect_bios(image);
    CHECK_EQ(report["fan_policy_binding"]["policies"].size(), 3u);
    CHECK_EQ(report["fan_policy_binding"]["client_id_to_index"],
             (Json{{"1", 0}, {"2", 1}, {"3", nullptr}, {"4", nullptr}}));

    const Json changes = {{"fan.zero_rpm", false}, {"fan_curve.0.0.temperature", 45.5}};
    const Bytes edited = applied(image, plan_bios_edit(image, changes));
    CHECK_EQ(edited[0x4504 + 50], 0x10);  // each policy keeps its other flags
    CHECK_EQ(edited[0x4504 + 51 * 4 + 50], 0x00);
    CHECK_EQ(u16(edited, 0x4504 + 18), 45.5 * 32);

    CHECK_EQ(refusal(image, {{"fan.0.rpm_maximum", 2900}}, Fault::malformed),
             "fan curve must remain inside every associated channel's limits");
    CHECK_EQ(refusal(image, {{"fan.1.rpm_minimum", 1600}}, Fault::malformed),
             "fan RPM limits must retain the linked speed-table value");
    CHECK_EQ(refusal(image, {{"fan_curve.0.1.temperature", 80}}, Fault::malformed),
             "fan curve temperatures must rise strictly from 0 to 110 C");
    CHECK_EQ(refusal(image, {{"fan_curve.4.1.rpm", 900}}, Fault::malformed),
             "fan curve RPM and level values must not fall");
    CHECK_EQ(refusal(image, {{"fan_stop.0.low", 35}}, Fault::malformed),
             "fan-stop temperature pair must rise strictly from above 0 to at most 110 C");

    Bytes disagreeing = image;
    disagreeing[0x4804 + 5] = 0;  // channel 1 is off in one table only
    CHECK(!editable(disagreeing, "fan.0.rpm_maximum"));
    CHECK(inspect_bios(disagreeing)["fan_policy_binding"].is_null());
}

TEST(bios_fan_channels) {
    const Bytes image = spare_fan_bios();
    CHECK_EQ(field(image, "fan.channels", "current"), 2);
    CHECK_EQ(field(image, "fan.channels", "maximum"), 3);
    for (const int count : {1, 3}) {
        const Bytes edited = applied(image, plan_bios_edit(image, {{"fan.channels", count}}));
        CHECK_EQ(field(edited, "fan.channels", "current"), count);
        CHECK_EQ(editable(edited, "fan.1.rpm_maximum"), count > 1);
        CHECK_EQ(editable(edited, "fan.2.rpm_maximum"), count > 2);
        CHECK_EQ(edited[0x4409 + 52 + 4], 11);  // the rest of the channel stays
        CHECK(applied(edited, plan_bios_edit(edited, {{"fan.channels", 2}})) == image);
    }
    CHECK_EQ(refusal(image, {{"fan.channels", 0}}), "fan.channels is outside its encoding bounds");
    CHECK_EQ(refusal(image, {{"fan.channels", 4}}), "fan.channels is outside its encoding bounds");

    // Without complete rows, without pins of its own or without a pin table there is no third channel.
    const auto most = [&](std::size_t at, std::uint8_t value) {
        Bytes other = image;
        other[at] = value;
        return field(other, "fan.channels", "maximum");
    };
    CHECK_EQ(most(0x4A04 + 12, 0), 2);        // no speed
    CHECK_EQ(most(0x4409 + 52 + 4, 9), 2);    // the output of the first channel
    CHECK_EQ(most(0xA46 + 5 * 4, 0), 2);      // the pin of the first channel
    CHECK_EQ(most(0xA06, 0), 2);              // no pin table
    CHECK_EQ(field(fan_rom().bytes(), "fan.channels", "maximum"), 2);
}

TEST(bios_regulator_voltage) {
    const auto base = [](const Bytes& image, std::size_t row) { return u32(image, row + 16) & 0xFFFFFF; };
    // In an object of an image with hashes, and in the legacy image with its byte sum.
    Bytes hashed = Rom().add(kPointersP + 0x6C, 0x15, 0x3600, regulator_table()).bytes();
    constexpr std::size_t kHashes = 0x3000 + 1114, kData = kHashes + 16 + 60 * 2;
    put16(hashed, 0x31F2, 0x6810);
    const std::uint32_t words[] = {3, 16, 2, 0x1234};
    for (std::size_t i = 0; i < 4; ++i) put32(hashed, kHashes + 4 * i, words[i]);
    const std::pair<std::size_t, std::size_t> objects[] = {{0x3600, 4 + 32 * 4}, {0x3700, 16}};
    for (std::size_t i = 0; i < 2; ++i) {
        const auto [at, size] = objects[i];
        put32(hashed, kHashes + 16 + 60 * i + 4, static_cast<std::uint32_t>(at - kData));
        put32(hashed, kHashes + 16 + 60 * i + 8, static_cast<std::uint32_t>(size));
        const Bytes hash = sha384(&hashed[at], size);
        std::copy(hash.begin(), hash.end(), hashed.begin() + static_cast<std::ptrdiff_t>(kHashes + 28 + 60 * i));
    }
    const auto directory = [&](const Bytes& image) { return sha384(&image[kHashes], kData - kHashes); };
    const Bytes top = directory(hashed);
    std::copy(top.begin(), top.end(), hashed.begin() + 0x3209);
    const Bytes legacy = Rom().add(kPointersP + 0x6C, 0x15, 0x900, regulator_table()).bytes();

    for (const auto& [image, table] : {std::pair{hashed, std::size_t{0x3600}}, {legacy, std::size_t{0x900}}}) {
        const Json found = field(image, "voltage.0.pwm_base");
        CHECK(editable(image, "voltage.0.pwm_base") && editable(image, "voltage.1.pwm_base"));
        CHECK_EQ(found["current"], 400000);
        CHECK_EQ(found["step"], 5000);
        const Bytes edited = applied(image, plan_bios_edit(image, {{"voltage.0.pwm_base", 390000}}));
        CHECK_EQ(base(edited, table + 4), 390000u);
        CHECK_EQ(base(edited, table + 36), 390000u);   // every device of the rail
        CHECK_EQ(base(edited, table + 100), 400000u);  // and no other rail
        CHECK_EQ(edited[table + 4 + 19], 1);
        CHECK(applied(edited, plan_bios_edit(edited, {{"voltage.0.pwm_base", 400000}})) == image);
        std::uint8_t sum = 0;
        for (std::size_t at = 0; at < 0x1000; ++at) sum = static_cast<std::uint8_t>(sum + edited[at]);
        CHECK_EQ(sum, 0);
        if (table != 0x3600) continue;
        const auto hash = [&](std::size_t at) {
            return Bytes(edited.begin() + static_cast<std::ptrdiff_t>(at), edited.begin() + static_cast<std::ptrdiff_t>(at + 48));
        };
        CHECK(hash(kHashes + 28) == sha384(&edited[0x3600], 4 + 32 * 4));
        CHECK(hash(kHashes + 88) == sha384(&edited[0x3700], 16));
        CHECK(hash(0x3209) == directory(edited));
        // Another field of this BIOS leaves the hashes alone.
        CHECK_EQ(plan_bios_edit(image, {{"power.2.maximum", 999000}})["patches"].size(), 1u);
    }
    CHECK_EQ(refusal(legacy, {{"voltage.0.pwm_base", 391000}}), "voltage.0.pwm_base must change in whole steps");
    CHECK_EQ(refusal(legacy, {{"voltage.0.pwm_base", 1280000}}), "voltage.0.pwm_base is outside its encoding bounds");
    // Rows Druta does not understand, or that disagree, are not offered; the rest of the BIOS is.
    for (const auto& [at, value] : {std::pair{0x904, 3}, {0x904 + 11, 1}, {0x904 + 32 + 8, 0}}) {
        Bytes other = legacy;
        other[static_cast<std::size_t>(at)] = static_cast<std::uint8_t>(value);
        CHECK(field(other, "voltage.0.pwm_base").is_null() && editable(other, "power.2.maximum"));
    }
}

TEST(bios_sha384) {
    const auto of = [](const std::string& text) {
        return hex(sha384(reinterpret_cast<const std::uint8_t*>(text.data()), text.size())).substr(0, 16);
    };
    CHECK_EQ(of(""), "38b060a751ac9638");
    CHECK_EQ(of("abc"), "cb00753f45a35e8b");
    CHECK_EQ(of(std::string(111, 'a')), "3c37955051cb5c30");  // the last length that fits one block
    CHECK_EQ(of(std::string(112, 'a')), "187d4e07cb306103");
    CHECK_EQ(of(std::string(128, 'a')), "edb12730a366098b");
    CHECK_EQ(of(std::string(300, 'a')), "0541e349b6d06749");
}

TEST(bios_files) {
    const Bytes running = Rom().bytes(), whole = whole_bios(running);
    const auto refused = [&](const Bytes& file, bool allow) -> std::string {
        try {
            check_bios_file(running, bios_file_image(file), allow);
        } catch (const Error& error) {
            return error.what();
        }
        return "accepted";
    };
    // A flash tool keeps other data in front of and behind the images.
    Bytes file(0x600, 0xEE);
    file.insert(file.end(), whole.begin(), whole.end());
    file.insert(file.end(), 0x333, 0xFF);
    CHECK(bios_file_image(file) == whole && is_start_of(running, whole));
    CHECK_EQ(refused(file, false), "accepted");
    CHECK_EQ(describe_bios_file(running, whole).value("version", ""), "12.34.56.78.9A");

    CHECK_EQ(refused(running, false), "The file contains no complete NVIDIA BIOS");  // it is cut off
    CHECK_EQ(refused(Bytes(100, 1), true), "The file contains no complete NVIDIA BIOS");
    CHECK_EQ(refused({}, true), "The file contains no complete NVIDIA BIOS");
    Bytes other = whole;
    other[0xF00] ^= 1;
    CHECK_EQ(refused(other, true), "The BIOS file is damaged: a checksum in it is wrong");
    // Other settings need the user's word; another GPU is never taken.
    other = whole;
    put32(other, policy_at(2) + 21, 600000);
    CHECK(refused(other, false).find("differs from the BIOS of this card") != std::string::npos);
    CHECK_EQ(refused(other, true), "accepted");
    Bytes both = whole;
    both.insert(both.end(), other.begin(), other.end());
    CHECK_EQ(refused(both, true), "The BIOS file contains two different BIOS images");
    other = whole;
    for (const std::size_t start : {0x0000, 0x1000, 0x2000, 0x3000}) {
        const std::size_t at = start + u16(other, start + 24) + 6;
        put16(other, at, u16(other, at) - 1u);
        other[start + 0xFFF] = static_cast<std::uint8_t>(other[start + 0xFFF] + 1);
    }
    put32(other, kDirectory + 12, 0x1233);
    CHECK_EQ(refused(other, true), "The BIOS file belongs to another GPU type");
}

TEST(bios_factory_clock_records) {
    Bytes clocks = header(13 + 21 * 9, {0x50, 13, 15, 9, 3, 2});
    const unsigned domains[] = {0x43, 0x84, 0x182, 0xC5, 0x106, 0x147, 0x8, 0x200, 0x1C1};
    for (std::size_t i = 0; i < 9; ++i) {
        const std::size_t row = 13 + 21 * i;
        clocks[row] = 2;
        put16(clocks, row + 3, 0x10000 - 1000);
        put16(clocks, row + 5, 1000);
        put16(clocks, row + 9, domains[i]);
    }
    Bytes factory = header(27, {0x10, 7, 5, 2, 5, 2, 0, 1});
    put32(factory, 8, 75000);
    const Bytes image =
        Rom().add(kPointersP + 0x98, 0x26, 0x4500, factory).add(kPointersC + 8, 3, 0x4600, clocks).bytes();
    CHECK_EQ(field(image, "factory.0.offset", "current"), 75);
    CHECK_EQ(field(image, "factory.3.rated", "current"), 0);
    CHECK_EQ(field(image, "clock.0.minimum", "current"), -1000);

    const Json changes = {{"factory.0.offset", 0}, {"factory.1.offset", -250}, {"factory.3.rated", 2800}};
    const Bytes edited = applied(image, plan_bios_edit(image, changes));
    CHECK_EQ(edited[0x4507], 0);  // a zero offset disables the record
    CHECK_EQ(edited[0x450C], 1);
    CHECK_EQ(i32(edited, 0x450D), -250000);
    CHECK_EQ(edited[0x4516], 1);
    CHECK_EQ(u32(edited, 0x4517), 2800000u);
    CHECK_EQ(edited[0x4511], 0);  // the base clock record is untouched
    CHECK_EQ(refusal(image, {{"factory.0.offset", 1.5}}), "factory clocks must be whole MHz");
    CHECK_EQ(refusal(image, {{"factory.0.offset", UINT64_MAX}}), "factory.0.offset is outside its encoding bounds");
    CHECK(!editable(image, "factory.0.value"));
}

TEST(bios_voltage_constants_and_clamp) {
    const Bytes image = voltage_rom().bytes();
    const Json rel = field(image, "voltage.0.REL.value");
    CHECK_EQ(rel["current"], 1120000);
    CHECK_EQ(rel["upper_clamp_binding"]["variables"].size(), 2u);
    CHECK_EQ(rel["upper_clamp_binding"]["coefficients"].size(), 6u);

    const Bytes edited = applied(image, plan_bios_edit(image, {{"voltage.0.VMIN", 760000},
                                                               {"voltage.0.ALT.addend", 0},
                                                               {"voltage.0.REL.value", 1000000}}));
    for (const std::size_t delta : {3, 7, 11}) {
        CHECK_EQ(f32(edited, equation_at(4) + delta), 760000.0f);
        CHECK_EQ(f32(edited, equation_at(1) + delta), 0.0f);
    }
    CHECK_EQ(f32(edited, equation_at(0) + 3), 1000000.0f);
    CHECK_EQ(f32(edited, equation_at(0) + 7), 1000000.0f);
    CHECK_EQ(u32(edited, equation_at(0) + 11), 2u << 16);

    CHECK_EQ(refusal(image, {{"voltage.0.ALT.addend", 20000.5}}), "voltage constants must be whole microvolts");
    CHECK_EQ(refusal(image, {{"voltage.0.VMIN", 16777217}}),
             "voltage.0.VMIN cannot exactly represent the requested float32 value");
    CHECK_EQ(refusal(image, {{"voltage.0.REL.value", 1000000}, {"voltage.0.REL.maximum", 1100000}}),
             "conflicting overlapping selected fields");
    CHECK_EQ(refusal(image, {{"voltage.0.REL.value", 700000}}, Fault::malformed),
             "evaluated VMIN would cross the complete REL chain's lower bound");
    CHECK(!editable(image, "voltage.0.INFO_VMIN.maximum"));
}

TEST(bios_rail_power_equation_index_is_no_voltage_equation) {
    // Byte 21 of a rail row counts in another table; its number may well be the one of ALT.
    for (const int index : {0, 1, 2}) {
        Bytes image = voltage_rom().bytes();
        image[0x800 + 5 + 21] = static_cast<std::uint8_t>(index);
        for (const char* key : {"voltage.0.ALT.addend", "voltage.0.REL.value", "voltage.0.OV.constant"})
            CHECK(editable(image, key));
    }
}

TEST(bios_shared_voltage_equations_are_read_only) {
    const Rom rom = voltage_rom();
    const Bytes image = rom.bytes();
    CHECK(editable(image, "voltage.0.VMIN"));

    Bytes used = image;  // the unclassified equation now continues with VMIN
    put16(used, equation_at(3) + 2, 4);
    used[equation_at(3) + 24] = 0;
    put_f32(used, equation_at(3) + 3, 900000);
    CHECK(!editable(used, "voltage.0.VMIN"));
    CHECK_EQ(field(used, "voltage.0.VMIN", "referenced_by"), Json::array({3}));

    Bytes cyclic = image;
    cyclic[equation_at(0) + 2] = 1;  // REL and ALT now continue with each other
    cyclic[equation_at(0) + 24] = 0;
    CHECK(!editable(cyclic, "voltage.0.REL.value"));
    CHECK(!editable(cyclic, "voltage.0.VMIN"));
    CHECK(field(cyclic, "voltage.0.VMIN", "rel_lowest_uv").is_null());

    // A clock whose programming evaluates the equation is another user of it.
    Bytes clocks = header(8 + 23, {0x50, 8, 23, 1, 0, 0, 0, 0, 1});
    put16(clocks, 8 + 3, 4);
    const Bytes clocked = Rom(rom).add(kPointersC + 0x0C, 4, 0x7800, clocks).bytes();
    CHECK(!editable(clocked, "voltage.0.VMIN"));
    CHECK_EQ(field(clocked, "voltage.0.VMIN", "clock_referenced_by").size(), 1u);
    CHECK(editable(clocked, "voltage.0.OV.constant"));
    clocks[1] = 9;  // an unknown layout may use any equation
    CHECK(!editable(Rom(rom).add(kPointersC + 0x0C, 4, 0x7800, clocks).bytes(), "voltage.0.OV.constant"));

    const BiosImage parsed(image);
    CHECK_EQ(voltage_equation_users(parsed, kVfe, kEquations, 5), (EquationUsers{{0, {1}}}));
    CHECK(voltage_clock_roots(parsed, kEquations, 5).empty());
    check_voltage_tables(parsed);
}

TEST(bios_core_clock_curve_lock) {
    const Json on{{kBoostLock, true}};
    const auto offered = [](const Bytes& image) { return !field(image, kBoostLock).is_null(); };
    const auto refused = [](const Bytes& image, const char* why) {
        const Json report = inspect_bios(image);
        CHECK(field_of(report, kBoostLock).is_null());
        CHECK(!field_of(report, "power.2.maximum").is_null());  // the other groups stay
        if (!CHECK(report["diagnostics"].dump().find(why) != std::string::npos))
            std::printf("  %s\n", report["diagnostics"].dump().c_str());
    };
    const Bytes image = core_curve_bios();
    CHECK(editable(image, kBoostLock));
    CHECK_EQ(field(image, kBoostLock, "current"), false);
    const Bytes locked = applied(image, plan_bios_edit(image, on));
    Bytes expected = image;  // the limits of the temperature and of the difference, apart from the checksum
    put_f32(expected, variable_at(1) + 1, -5);
    put_f32(expected, variable_at(1) + 5, -5);
    put_f32(expected, variable_at(3) + 5, 0);
    for (std::size_t at = 0x1000; at < image.size(); ++at)
        if (!CHECK(locked[at] == expected[at])) break;
    CHECK_EQ(field(locked, kBoostLock, "current"), true);
    CHECK_EQ(field(locked, kBoostLock, "capability"), "read-only");
    CHECK(refusal(image, {{kBoostLock, false}}) != "accepted");

    // Other cards: another range, other numbers of variables and equations in use.
    CHECK(editable(core_curve_bios(95, 50), kBoostLock));
    CHECK(editable(core_curve_bios(30), kBoostLock));
    // It never goes below what the BIOS allows, nor below -5 where a BIOS allows more. An earlier version's 30 is replaced.
    const auto fixed_at = [&](float low, float high) {
        Bytes one = image;
        variable(one, 1, 3, low, high);
        CHECK_EQ(field(one, kBoostLock, "current"), false);
        const Bytes result = applied(one, plan_bios_edit(one, on));
        CHECK_EQ(field(result, kBoostLock, "current"), true);
        const BiosImage parsed(result);
        CHECK_EQ(parsed.real(variable_at(1) + 1), parsed.real(variable_at(1) + 5));
        return parsed.real(variable_at(1) + 1);
    };
    CHECK_EQ(fixed_at(0, 105), 0.0f);
    CHECK_EQ(fixed_at(-40, 105), -5.0f);
    CHECK_EQ(fixed_at(30, 30), -5.0f);
    // A temperature that is only capped still moves the clock below the cap; the change completes it.
    const Bytes capped = core_curve_bios(30, 0);
    CHECK_EQ(field(capped, kBoostLock, "current"), false);
    CHECK_EQ(field(applied(capped, plan_bios_edit(capped, on)), kBoostLock, "current"), true);

    // Without the tables of these cards, or a curve without temperature, there is nothing to offer.
    CHECK(!offered(voltage_rom().bytes()));
    Bytes other = image;
    other[kClocks] = 0x40;
    CHECK(!offered(other));
    other = image;
    other[term_at(8) + 1] = 4;  // the polynomial follows a fuse
    CHECK(!offered(other));

    other = image;
    other[equation_at(8) + 11 + 2] = 0;  // the other clock now looks at an ordinary temperature
    refused(other, "another clock or a voltage limit uses the temperature");
    other = image;
    other[kClockProgramming + 8 + 23 + 3] = 5;
    refused(other, "no V/F equation of its own");
    other = image;
    put16(other, 0x800 + 5 + 35, 7);  // a voltage limit made of the core clock's equations
    refused(other, "another clock or a voltage limit uses the temperature");
    other = image;
    variable(other, 5, 5, -FLT_MAX, FLT_MAX, 2, 2);  // no plain difference, but it is only compared
    CHECK(offered(other));
    other[term_at(8) + 1] = 3;  // now its value enters the clock
    refused(other, "not understood");
    other = image;
    variable(other, 1, 3, 40, 105);
    refused(other, "temperature range");
    other = image;
    other[kVfe + 2] = 30;
    CHECK(!offered(other));
}

// The core clock the equations of this image give, as the driver adds them up.
double turing_clock(const Bytes& image, double speedo, double celsius, double uv, std::size_t index = 0) {
    const std::size_t at = turing_equation_at(index);
    const auto real = [&](std::size_t delta) { return static_cast<double>(f32(image, at + delta)); };
    const std::function<double(std::size_t)> variable = [&](std::size_t which) {
        const std::size_t row = turing_variable_at(which);
        const double value = image[row] == 5   ? variable(image[row + 9]) * variable(image[row + 10])
                             : image[row] == 3 ? celsius
                             : image[row] == 2 ? uv
                                               : speedo;
        return std::min(std::max(value, static_cast<double>(f32(image, row + 1))), static_cast<double>(f32(image, row + 5)));
    };
    const auto other = [&](std::size_t delta) { return turing_clock(image, speedo, celsius, uv, image[at + delta]); };
    const double x = variable(image[at + 1]);
    const double value = image[at] == 1   ? real(11) + real(15) * x + real(19) * x * x
                         : image[at] == 2 ? std::min(other(11), other(12))
                         : x >= real(11)  ? other(15)
                                          : other(16);
    return std::min(std::max(value, real(3)), real(7)) +
           (image[at + 2] == 0xFF ? 0 : turing_clock(image, speedo, celsius, uv, image[at + 2]));
}

TEST(bios_rtx_20_core_clock_without_temperature) {
    const Json on{{kBoostLock, true}};
    const Bytes image = turing_bios();
    CHECK(editable(image, kBoostLock));
    const Json offered = field(image, kBoostLock);
    CHECK(offered["current"] == false && offered[kBoostOnly] == true && offered["crossbar_and_sys"] == true);
    CHECK_EQ(offered["celsius"], 35);
    const Bytes fixed = applied(image, plan_bios_edit(image, on));
    CHECK(field(fixed, kBoostLock, "current") == true && field(fixed, kBoostLock, "capability") == "read-only");
    // At every temperature it is the clock the BIOS gives at 35 degrees, for any chip and voltage.
    for (const double speedo : {1900, 2147, 2400})
        for (const double uv : {480000, 700000, 1000000, 1093750})
            for (const double celsius : {0, 20, 35, 60, 95}) {
                const double got = turing_clock(fixed, speedo, celsius, uv), wanted = turing_clock(image, speedo, 35, uv);
                if (!CHECK(std::abs(got - wanted) < 0.01)) std::printf("  %g instead of %g\n", got, wanted);
                CHECK_EQ(turing_clock(fixed, speedo, celsius, uv, 10), turing_clock(image, speedo, celsius, uv, 10));
            }
    CHECK(turing_clock(image, 2147, 80, 1000000) < turing_clock(fixed, 2147, 80, 1000000) - 50);
    // Nothing outside those four equations changes.
    for (std::size_t at = 0x1000; at < image.size(); ++at) {
        const bool own = (at >= turing_equation_at(5) && at < turing_equation_at(6)) ||
                         (at >= turing_equation_at(7) && at < turing_equation_at(10));
        if (!own && !CHECK(fixed[at] == image[at])) break;
    }

    // Another BIOS has other numbers: its own temperature is taken.
    Bytes other = image;
    quadratic(other, 9, {1, 0xFF, -40, 0, {-40, 2, 0}});
    CHECK_EQ(field(other, kBoostLock, "celsius"), 20);
    quadratic(other, 9, {0, 0xFF, 0, 0, {0, 0, 0}});  // no correction for a cold chip: the lowest one
    CHECK_EQ(field(other, kBoostLock, "celsius"), 0);
    put_f32(other, turing_variable_at(1) + 1, 10);
    CHECK_EQ(field(other, kBoostLock, "celsius"), 10);

    // The crossbar and SYS clocks come along only where the BIOS makes them a share of the core clock.
    other = image;
    other[turing_program_at(0) + 13 + 3] = 0xFF;
    CHECK(editable(other, kBoostLock));
    CHECK_EQ(field(other, kBoostLock, "crossbar_and_sys"), false);

    // What is not understood is not offered.
    const auto refused = [](const Bytes& bytes, const char* why) {
        const Json report = inspect_bios(bytes);
        CHECK(field_of(report, kBoostLock).is_null());
        if (!CHECK(report["diagnostics"].dump().find(why) != std::string::npos))
            std::printf("  %s\n", report["diagnostics"].dump().c_str());
    };
    other = image;
    other[turing_program_at(1) + 19] = 5;  // the memory starts from a part of the core clock
    refused(other, "another clock or a voltage limit");
    other = image;
    other[kTuringRail + 5 + 9] = 9;  // or the lowest voltage does
    refused(other, "another clock or a voltage limit");
    other = image;
    other[turing_equation_at(11) + 2] = 8;  // or an equation that no known table names
    refused(other, "another clock or a voltage limit");
    other = image;
    put_f32(other, turing_variable_at(3) + 5, 200000);  // a product with a limit of its own
    refused(other, "not understood");
    other = image;
    other[turing_equation_at(0) + 1] = 1;  // the temperature decides between two curves
    put_f32(other, turing_equation_at(0) + 11, 50);
    refused(other, "not understood");
    other = image;
    other[turing_variable_at(3) + 9] = 3;
    refused(other, "refers to itself");
    other = image;
    other[kClocks + 9 + 11 * 2 + 1] = 0;
    refused(other, "shares the programming");
    other = image;
    other[kVfe + 4] = 25;
    refused(other, "unrecognized voltage equation layout");
    other = image;
    other[kClockProgramming + 2] = 14;
    refused(other, "clock programming geometry");
    other = image;
    other[kClocks] = 0x40;  // another generation
    CHECK(field(other, kBoostLock).is_null());
}

TEST(bios_crossbar_and_sys_clock_curve_lock) {
    const Json on{{kBoostLock, true}};
    const Bytes image = core_curve_bios(105, FLT_MAX, true);
    CHECK_EQ(field(image, kBoostLock, "crossbar_and_sys"), true);
    const Bytes locked = applied(image, plan_bios_edit(image, on));
    Bytes expected = image;
    for (const std::size_t delta : {1, 5}) put_f32(expected, variable_at(1) + delta, -5);
    for (const int difference : {3, 7}) put_f32(expected, variable_at(difference) + 5, 0);
    // They read the fixed temperature; their own one stays as it is for the memory's voltage.
    expected[term_at(12) + 1] = expected[equation_at(12) + 1] = expected[term_at(16) + 1] = 1;
    for (std::size_t at = 0x1000; at < image.size(); ++at)
        if (!CHECK(locked[at] == expected[at])) break;
    CHECK_EQ(field(locked, kBoostLock, "current"), true);
    CHECK_EQ(field(locked, kBoostLock, "capability"), "read-only");

    // The version that fixed only the core clock: the rest is still offered.
    Bytes partly = image;
    for (const std::size_t delta : {1, 5}) put_f32(partly, variable_at(1) + delta, 30);
    put_f32(partly, variable_at(3) + 5, 0);
    CHECK_EQ(field(partly, kBoostLock, "current"), false);
    CHECK(applied(partly, plan_bios_edit(partly, on)) == applied(image, plan_bios_edit(image, on)));

    // The temperature is one that the ranges of all three clocks allow.
    Bytes warmer = image;
    variable(warmer, 6, 3, 10, 105);
    CHECK_EQ(field(warmer, kBoostLock, "crossbar_and_sys"), true);
    const Bytes at_ten = applied(warmer, plan_bios_edit(warmer, on));
    CHECK_EQ(BiosImage(at_ten).real(variable_at(1) + 5), 10.0f);
    CHECK_EQ(field(at_ten, kBoostLock, "current"), true);

    // What is not understood about them leaves the core clock's lock alone.
    const auto core_only = [&](const Bytes& other) {
        CHECK(editable(other, kBoostLock));
        CHECK_EQ(field(other, kBoostLock, "crossbar_and_sys"), false);
        CHECK(field(other, kBoostLock, "moved_inputs").empty());
        const Bytes result = applied(other, plan_bios_edit(other, on));
        for (const std::size_t at : {term_at(12) + 1, equation_at(12) + 1, term_at(16) + 1, variable_at(7) + 7})
            CHECK_EQ(result[at], other[at]);
        CHECK_EQ(field(result, kBoostLock, "current"), true);
    };
    Bytes other = image;
    put16(other, kClocks + 13 + 15 + 9, 0x85);  // another name in the crossbar's row
    core_only(other);
    other = image;
    other[term_at(12) + 1] = 7;  // the difference enters the value
    core_only(other);
    other = image;
    put16(other, programming_at(4) + 3, 10);  // the memory's voltage uses an equation of the crossbar clock
    core_only(other);
    other = image;
    other[term_at(20) + 1] = 7;  // or their difference
    core_only(other);
    other = image;
    variable(other, 6, 3, 40, 105);
    core_only(other);

    // The crossbar clock may read the core's temperature itself, but nothing else may.
    other = image;
    other[term_at(12) + 1] = 1;
    CHECK_EQ(field(other, kBoostLock, "crossbar_and_sys"), true);
    other[term_at(20) + 1] = 1;
    CHECK(field(other, kBoostLock).is_null());
}
