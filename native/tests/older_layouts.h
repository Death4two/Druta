// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A driver with the older, smaller parameter layouts of some RM requests, in front of a rig that
// answers in the current ones. It refuses every other size, as the resource manager does.
#pragma once

#include "fake_driver.h"

#include <cstring>
#include <map>
#include <vector>

namespace fake {

using Params = std::vector<std::uint8_t>;

struct Field {
    std::size_t older, current, bytes;
};
struct OlderLayout {
    std::size_t older_size, current_size;
    std::vector<Field> header;  // beside the group byte and the row mask at 4
    std::size_t rows, older_first, older_stride, first, stride;
    std::vector<Field> row;
};
// Written down from the older driver's own code, apart from the table in src/backend/rm_layouts.cpp.
inline const std::map<u32, OlderLayout>& older_layouts() {
    static const std::map<u32, OlderLayout> all{
        // Voltage equations: definitions, then values (older_reply has their rows).
        {0x2080A0B5, {28936, 918536, {}, 2048, 262, 14, 1032, 112, {{0, 0, 1}, {2, 109, 1}, {4, 2, 2}, {6, 110, 1}}}},
        {0x2080A0B6, {262408, 1049608, {}, 2048, 264, 128, 1032, 128, {}}},
        {0x2080A0B1, {51040, 50020, {}, 255, 40, 200, 40, 196, {{0, 0, 1}}}},
        {0x2080A022, {15632, 31372, {}, 255, 328, 60, 648, 60, {{0, 0, 60}}}},
        {0x2080A024, {45948, 92240, {{44, 76, 1}, {45, 77, 1}}, 255, 48, 180, 80, 180, {{0, 0, 180}}}},
        {0x2080901B, {1980, 2108, {{0, 0, 60}}, 32, 60, 60, 60, 64, {{0, 0, 60}}}},
        {0x20809019, {10800, 12336, {}, 32, 48, 336, 48, 384, {{0, 0, 2}, {2, 2, 2}, {4, 4, 4}, {8, 8, 4}, {38, 38, 4}}}},
        {0x2080A0A7, {14988, 17676, {{8, 8, 1}}, 32, 12, 468, 12, 552, {{0, 0, 16}}}},
        {0x2080B201, {2188, 2444, {}, 32, 12, 68, 12, 76, {{0, 0, 68}}}},
        {0x2080852E, {528, 1432, {{8, 12, 4}, {12, 16, 4}}, 16, 16, 32, 24, 88,
                      {{0, 0, 1}, {4, 8, 4}, {8, 12, 4}, {16, 20, 4}, {20, 24, 4}, {24, 28, 4}, {28, 32, 2}}}},
        {0x20808530, {912, 980, {{8, 12, 4}, {12, 16, 1}}, 16, 16, 56, 20, 60, {{0, 0, 1}, {4, 8, 52}}}},
        {0x20808532, {336, 336, {{8, 8, 8}}, 16, 16, 20, 16, 20, {{0, 0, 4}, {4, 5, 2}, {8, 8, 12}}}},
        {0x20808534, {1488, 1556, {{8, 12, 4}, {12, 16, 1}}, 16, 16, 92, 20, 96, {{0, 0, 1}, {4, 8, 88}}}},
        {0x20808547, {264, 332, {}, 16, 8, 16, 12, 20, {{0, 0, 16}}}},
    };
    return all;
}

inline bool listed(const Params& params, std::size_t row) { return params[4 + row / 8] >> (row % 8) & 1; }

// What the older driver answers for the state that `current` describes.
inline Params older_reply(u32 command, const Params& current) {
    const OlderLayout& layout = older_layouts().at(command);
    Params out(layout.older_size);
    out[0] = current[0];
    std::memcpy(&out[4], &current[4], (layout.rows + 31) / 32 * 4);
    for (const Field& field : layout.header) std::memcpy(&out[field.older], &current[field.current], field.bytes);
    for (std::size_t row = 0; row < layout.rows; ++row) {
        if (!listed(current, row)) continue;
        std::uint8_t* to = &out[layout.older_first + row * layout.older_stride];
        const std::uint8_t* from = &current[layout.first + row * layout.stride];
        for (const Field& field : layout.row) std::memcpy(to + field.older, from + field.current, field.bytes);
        if ((command == 0x2080852E || command == 0x20808530) && (to[0] == 2 || to[0] == 3)) --to[0];
        if (command != 0x2080A0B6) continue;
        std::memcpy(to, from, 40);  // type, range, and a constant's coefficients or a polynomial's variables
        if (from[0] == 1) {
            to[13] = from[20];
            to[14] = from[21];
        } else if (from[0] == 6) {
            to[40] = from[120];
            std::memcpy(to + 44, from + 40, 80);
            to[124] = from[121];
        }
    }
    return out;
}

struct OlderDriver {
    std::vector<std::pair<u32, std::size_t>> asked;  // every listed command with its parameter size
    explicit OlderDriver(Transport& transport) {
        transport.escape = [this, inner = transport.escape](u32* words, std::size_t count,
                                                            const druta::win::D3DKMT_ESCAPE& request) -> long {
            const auto found = older_layouts().find(words[14]);
            if (found == older_layouts().end()) return inner(words, count, request);
            const OlderLayout& layout = found->second;
            asked.emplace_back(words[14], words[15]);
            if (words[15] != layout.older_size || count != 17 + layout.older_size / 4) {
                words[11] = 1;
                words[16] = 0x1F;
                return 0;
            }
            std::vector<u32> whole(17 + layout.current_size / 4);
            std::copy(words, words + 17, whole.begin());
            whole[2] = static_cast<u32>(whole.size() * 4);
            whole[15] = static_cast<u32>(layout.current_size);
            std::memcpy(&whole[18], words + 18, (layout.rows + 31) / 32 * 4);
            const long status = inner(whole.data(), whole.size(), request);
            for (const int word : {5, 11, 16}) words[word] = whole[static_cast<std::size_t>(word)];
            if (status || words[16]) return status;
            const auto* bytes = reinterpret_cast<const std::uint8_t*>(whole.data() + 17);
            Params current(bytes, bytes + layout.current_size);
            if (words[14] == 0x2080901B && !words[18]) {  // the group header alone
                std::memcpy(words + 17, current.data(), 60);
                return 0;
            }
            const Params reply = older_reply(words[14], current);
            std::memcpy(words + 17, reply.data(), reply.size());
            return 0;
        };
    }
};

}  // namespace fake
