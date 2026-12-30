// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
// Requests of a driver whose parameter layouts are smaller than the ones Druta is written for.
#include "older_layouts.h"
#include "test.h"

#include <functional>

using namespace fake;

namespace {

constexpr u32 kEquations = 0x2080A0B6, kSetEquations = 0x2080E0B7, kClockVf = 0x2080901B, kSetClockVf = 0x2080D01C;

// A driver as a map of parameters. It accepts exactly their sizes; a SET stores what it is sent.
struct Rig {
    Card card;
    Transport wire{card};
    std::map<u32, Params> held;
    std::map<u32, u32> status;
    std::vector<std::pair<u32, std::size_t>> asked;
    std::vector<Params> sent;  // by SETs
    dc_gpu* gpu = nullptr;

    Rig() {
        wire.escape = [this](u32* words, std::size_t count, const auto&) -> long {
            const bool set = words[14] == kSetEquations || words[14] == kSetClockVf;
            asked.emplace_back(words[14], words[15]);
            const auto found = held.find(words[14] == kSetEquations ? kEquations : words[14] == kSetClockVf ? kClockVf : words[14]);
            words[11] = 1;
            if (found == held.end() || found->second.size() != words[15] || count != 17 + words[15] / 4) {
                words[16] = 0x1F;
                return 0;
            }
            if (const auto refused = status.find(words[14]); refused != status.end()) {
                words[16] = refused->second;
                return 0;
            }
            auto* params = reinterpret_cast<std::uint8_t*>(words + 17);
            if (set) {
                sent.emplace_back(params, params + words[15]);
                found->second = sent.back();
            } else {
                // No clock domain is asked for here: the driver leaves their rows alone.
                std::memcpy(params, found->second.data(), words[14] == kClockVf ? 60 : found->second.size());
            }
            return 0;
        };
        gpu = card.open();
    }
    struct Reply {
        dc_status result;
        u32 rm, size;
        Params params;
    };
    Reply request(u32 command, Params params) {
        std::vector<u32> words(17 + params.size() / 4);
        const u32 header[] = {0x4E564441, 0x10002, static_cast<u32>(words.size() * 4), 0x4E562A2A, 0x0500002B};
        std::copy(std::begin(header), std::end(header), words.begin());
        words[14] = command;
        words[15] = static_cast<u32>(params.size());
        std::memcpy(&words[17], params.data(), params.size());
        const dc_escape_fields fields{987, 0, 0, 8, 0};
        int32_t nt = 0;
        auto error = sized<dc_error>();
        const dc_status result = dc_rm_escape_request(gpu, reinterpret_cast<std::uint8_t*>(words.data()),
                                                      words.size() * 4, &fields, &nt, &error);
        CHECK_EQ(words[2], static_cast<u32>(words.size() * 4));
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(&words[17]);
        return {result, words[16], words[15], Params(bytes, bytes + params.size())};
    }
    std::size_t times(u32 command) const {
        std::size_t count = 0;
        for (const auto& one : asked) count += one.first == command;
        return count;
    }
};

void put(Params& params, std::size_t at, const std::vector<int>& bytes) {
    for (const int byte : bytes) params[at++] = static_cast<std::uint8_t>(byte);
}
std::vector<int> bytes(const Params& params, std::size_t at, std::size_t count) {
    return {params.begin() + static_cast<std::ptrdiff_t>(at), params.begin() + static_cast<std::ptrdiff_t>(at + count)};
}
using Row = std::vector<int>;

// Equation 9: a constant with bytes in it that nothing understands. 3: a polynomial. 2047: an unknown type.
Params older_equations() {
    Params params(262408);
    params[0] = 0xFF;
    put(params, 4, {1 << 3, 1 << 1});
    params[4 + 2047 / 8] = 1 << 7;
    const std::size_t constant = 264 + 9 * 128, polynomial = 264 + 3 * 128, last = 264 + 2047 * 128;
    params[constant] = 3;
    put(params, constant + 4, {1, 2, 3, 4, 5, 6, 7, 8});
    put(params, constant + 16, {11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22});
    params[constant + 50] = 0x77;
    params[polynomial] = 6;
    params[polynomial + 40] = 1;    // variables
    params[polynomial + 44] = 0xC0;  // first coefficient
    params[polynomial + 123] = 0xC9;  // last byte of the tenth
    params[polynomial + 124] = 3;   // coefficients
    params[last] = 9;
    params[last + 16] = 0x55;
    return params;
}
Params selection(const Params& from, std::size_t size) {  // a request for the rows `from` lists
    Params params(size);
    std::copy(from.begin() + 4, from.begin() + 4 + 256, params.begin() + 4);
    return params;
}

}  // namespace

TEST(rm_layout_equations_read_the_same_from_the_older_one) {
    Rig rig;
    rig.held[kEquations] = older_equations();
    for (const std::size_t calls : {2u, 3u}) {  // the size that was taken is tried first from then on
        const auto got = rig.request(kEquations, selection(rig.held[kEquations], 1049608));
        CHECK_EQ(rig.asked.size(), calls);
        CHECK(got.result == DC_OK && got.rm == 0 && got.size == 1049608);
        CHECK(bytes(got.params, 0, 6) == Row({0xFF, 0, 0, 0, 1 << 3, 1 << 1}));
        CHECK(bytes(got.params, 260, 772) == Row(772));  // no rows past the older capacity
        const std::size_t constant = 1032 + 9 * 128, polynomial = 1032 + 3 * 128, last = 1032 + 2047 * 128;
        CHECK_EQ(int{got.params[constant]}, 3);
        CHECK_EQ(int{got.params[constant + 0x7C]}, 3);
        CHECK(bytes(got.params, constant + 4, 8) == Row({1, 2, 3, 4, 5, 6, 7, 8}));
        CHECK(bytes(got.params, constant + 16, 12) == Row({11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22}));
        CHECK_EQ(int{got.params[constant + 50]}, 0);
        CHECK(bytes(got.params, polynomial + 0x78, 5) == Row({1, 3, 0, 0, 6}));
        CHECK_EQ(int{got.params[polynomial + 0x28]}, 0xC0);
        CHECK_EQ(int{got.params[polynomial + 0x77]}, 0xC9);
        // An unknown type keeps its type, but never the repetition that marks an understood row.
        CHECK_EQ(int{got.params[last]}, 9);
        CHECK(got.params[last + 0x7C] != 9);
        CHECK_EQ(int{got.params[last + 16]}, 0);
    }
}

TEST(rm_layout_equation_set_keeps_what_is_not_understood) {
    Rig rig;
    const Params before = older_equations();
    rig.held[kEquations] = before;
    Params wanted = rig.request(kEquations, selection(before, 1049608)).params;
    std::fill(wanted.begin() + 4, wanted.begin() + 1028, std::uint8_t{0});
    wanted[5] = 1 << 1;  // equation 9 alone
    const std::size_t row = 1032 + 9 * 128, older = 264 + 9 * 128;
    for (const std::size_t at : {4, 8, 16}) put(wanted, row + at, {91, 92, 93, 94});
    const auto got = rig.request(kSetEquations, wanted);
    CHECK(got.result == DC_OK && got.rm == 0 && got.params == wanted);
    CHECK_EQ(rig.times(kSetEquations), 1u);
    CHECK_EQ(rig.asked.back().second, 262408u);
    Params expected(before.begin() + static_cast<std::ptrdiff_t>(older),
                    before.begin() + static_cast<std::ptrdiff_t>(older + 128));
    for (const std::size_t at : {4, 8, 16}) put(expected, at, {91, 92, 93, 94});
    CHECK(bytes(rig.sent[0], older, 128) == Row(expected.begin(), expected.end()));
    CHECK(bytes(rig.sent[0], 4, 3) == Row({0, 1 << 1, 0}));

    // What the older row has no known place for is not sent at all.
    Params other = wanted;
    other[row + 0x40] = 1;
    CHECK(rig.request(kSetEquations, other).result == DC_E_UNAVAILABLE);
    other = wanted;
    other[4 + 3000 / 8] = 1;  // an equation the older layout does not have
    CHECK(rig.request(kSetEquations, other).result == DC_E_UNAVAILABLE);
    rig.status[kEquations] = 0x65;  // the read before the change fails
    CHECK(rig.request(kSetEquations, wanted).result == DC_E_UNAVAILABLE);
    CHECK_EQ(rig.times(kSetEquations), 1u);
}

TEST(rm_layout_clock_vf_header_and_set) {
    Rig rig;
    Params held(1980, 0xA5);
    put(held, 0, {0xFF});
    put(held, 4, {0, 0, 0, 0, 1, 0, 1, 1, 0, 0});
    held[0x38] = 1;
    rig.held[kClockVf] = held;
    Params request(2108, 0xA5);
    put(request, 4, {0, 0, 0, 0});
    auto got = rig.request(kClockVf, request);
    CHECK(got.rm == 0 && bytes(got.params, 0, 60) == bytes(held, 0, 60));
    CHECK(bytes(got.params, 60, 2048) == Row(2048, 0xA5));  // no domain was asked for
    got.params[0xA] = 0;
    const auto set = rig.request(kSetClockVf, got.params);
    CHECK(set.result == DC_OK && set.rm == 0 && set.params == got.params);
    held[0xA] = 0;
    CHECK_EQ(rig.sent.size(), 1u);
    CHECK(bytes(rig.sent[0], 0, 60) == bytes(held, 0, 60));
}

TEST(rm_layout_current_driver_is_asked_once) {
    Rig rig;
    rig.held[kEquations] = Params(1049608, 0x11);
    rig.held[kClockVf] = Params(2108, 0x22);
    CHECK(rig.request(kEquations, Params(1049608)).params == rig.held[kEquations]);
    CHECK(rig.request(kClockVf, Params(2108, 0x22)).params == rig.held[kClockVf]);
    CHECK_EQ(rig.asked.size(), 2u);
    const Params wanted(1049608, 0x33);
    CHECK(rig.request(kSetEquations, wanted).rm == 0);
    CHECK_EQ(rig.asked.size(), 3u);
    CHECK(rig.sent[0] == wanted);
}

TEST(rm_layout_refusals_stay_refusals) {
    Rig rig;  // neither size is right
    auto got = rig.request(kEquations, Params(1049608));
    CHECK(got.result == DC_OK && got.rm == 0x1F && got.size == 1049608);
    CHECK_EQ(rig.asked.size(), 2u);
    // Before any GET told the layout, a SET goes out as it is, once.
    CHECK_EQ(rig.request(kSetEquations, Params(1049608)).rm, 0x1Fu);
    CHECK_EQ(rig.times(kSetEquations), 1u);
    // Another status than a refused size is no reason to try the other one.
    rig.held[kEquations] = Params(1049608);
    rig.status[kEquations] = 0x65;
    rig.asked.clear();
    CHECK_EQ(rig.request(kEquations, Params(1049608)).rm, 0x65u);
    CHECK_EQ(rig.asked.size(), 1u);
    // The driver was replaced meanwhile.
    rig.status.clear();
    rig.held[kEquations] = older_equations();
    CHECK_EQ(rig.request(kEquations, Params(1049608)).rm, 0u);
    rig.held[kEquations] = Params(1049608, 0x44);
    CHECK(rig.request(kEquations, Params(1049608)).params == rig.held[kEquations]);
}

TEST(rm_layout_fan_policy_info_follows_its_control) {
    constexpr u32 kInfo = 0x20808532, kControl = 0x20808534;
    Params info(336);
    info[4] = 1;
    put(info, 16, {2, 7, 0, 0, 1, 0, 0, 0, 1, 2, 3, 4, 0, 1, 1, 1, 90, 0, 4, 0});
    for (const bool older : {true, false}) {
        Rig rig;
        rig.held[kInfo] = info;
        rig.held[kControl] = Params(older ? 1488 : 1556);
        const auto got = rig.request(kInfo, Params(336));
        const Row expected = older ? Row{2, 7, 0, 0, 0, 1, 0, 0, 1, 2, 3, 4} : bytes(info, 16, 12);
        CHECK(got.rm == 0 && bytes(got.params, 16, 12) == expected);
        CHECK(bytes(got.params, 28, 8) == bytes(info, 28, 8));
    }
}

TEST(rm_layout_coolers_between_the_oldest_and_the_current_one) {
    constexpr u32 kInfo = 0x2080852E;
    Rig rig;
    Params held(596);
    held[4] = held[12] = 1 << 1;
    Row row(34);
    for (std::size_t i = 0; i < row.size(); ++i)
        held[0x14 + 0x24 + i] = static_cast<std::uint8_t>(row[i] = static_cast<Row::value_type>(i + 1));
    rig.held[kInfo] = held;
    for (int pass = 0; pass < 2; ++pass) {
        const auto got = rig.request(kInfo, Params(1432));
        CHECK_EQ(got.rm, 0u);
        CHECK(got.params[4] == 2 && got.params[12] == 2);
        CHECK(bytes(got.params, 0x18 + 0x58, row.size()) == row);
    }
}

TEST(rm_layout_limits_and_policies_by_offset) {
    Rig rig;
    Params limits(45948);
    limits[0] = 0x21;
    limits[4 + 31] = 1 << 6;  // the last one, 254
    put(limits, 0x24, {8, 0, 0, 0, 0, 0, 0, 0, 1, 0});
    put(limits, 48 + 254 * 180, {6});
    limits[45947] = 0x7E;
    rig.held[0x2080A024] = limits;
    Params request(92240);
    request[4 + 31] = 1 << 6;
    auto got = rig.request(0x2080A024, request).params;
    CHECK_EQ(int{got[0x44]}, 8);
    CHECK(bytes(got, 0x4C, 2) == Row({1, 0}));
    CHECK_EQ(int{got[80 + 254 * 180]}, 6);
    CHECK_EQ(int{got[80 + 254 * 180 + 179]}, 0x7E);

    Params policies(548);
    policies[4] = 1;
    put(policies, 0x14, {3, 0, 0, 0, 4, 0});
    put(policies, 0x20, {5, 0});
    put(policies, 0x24, {0, 1, 2, 7});
    rig.held[0x2080A0CC] = policies;
    got = rig.request(0x2080A0CC, Params(560)).params;
    CHECK(bytes(got, 0x14, 6) == Row({3, 0, 0, 0, 4, 0}));
    CHECK(bytes(got, 0x20, 4) == Row({5, 0, 0, 0}));
    CHECK(bytes(got, 0x24, 10) == Row(10, 0xFF));  // roles it does not have name no policy
    CHECK(bytes(got, 0x30, 4) == Row({0, 1, 2, 7}));
}
