// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "classic_layout.h"
#include <imgui_internal.h>
#include <algorithm>
#include <string>
#include <string_view>

// What the built-in Neon theme changes beyond a colour file: the tones that views set themselves, the shape of
// cards, switches and buttons, and icons. With any other colours each helper draws what the layout always drew.
namespace druta::ui {
struct Tones {
    bool neon = false;
    ImVec4 accent{0.38f, 0.71f, 1.0f, 1.0f};
    ImVec4 secondary{0.56f, 0.63f, 0.72f, 1.0f};
    ImVec4 muted{0.43f, 0.50f, 0.60f, 1.0f};
    ImVec4 teal{0.29f, 0.81f, 0.70f, 1.0f};
    ImVec4 classic_accent{74.0f / 255, 163.0f / 255, 1, 1};
};
inline const Tones default_tones;
inline const Tones neon_tones{true, {0.71f, 0.50f, 1.0f, 1}, {0.61f, 0.66f, 0.72f, 1}, {0.47f, 0.53f, 0.58f, 1},
                              {0.37f, 0.94f, 1.0f, 1}, {0.71f, 0.50f, 1.0f, 1}};
// Set by draw() for the frame.
inline Tones tones;
// From the Windows folder; null where that Windows does not have them.
inline ImFont* icon_font = nullptr;
// icon_font is Segoe UI Symbol, the icon font of Windows 8 and 8.1, which has its icons at other places.
inline bool symbol_icons = false;
inline ImFont* figure_font = nullptr;

// Glyphs of Segoe Fluent Icons that Segoe MDL2 Assets has at the same place.
namespace glyph {
inline constexpr const char* sliders = "\xEE\xA7\xA9";     // E9E9
inline constexpr const char* bolt = "\xEE\xA5\x85";        // E945
inline constexpr const char* chip = "\xEE\xA5\x90";        // E950
inline constexpr const char* tools = "\xEE\xB1\xBA";       // EC7A
inline constexpr const char* pulse = "\xEE\xA7\x99";       // E9D9
inline constexpr const char* stopwatch = "\xEE\xA4\x96";   // E916
inline constexpr const char* gauge = "\xEE\xB1\x8A";       // EC4A
inline constexpr const char* thermometer = "\xEE\xA7\x8A"; // E9CA
inline constexpr const char* power = "\xEE\x9F\xA8";       // E7E8
inline constexpr const char* chart = "\xEE\xA7\x92";       // E9D2
inline constexpr const char* memory = "\xEE\xA5\xA4";      // E964
inline constexpr const char* arrows = "\xEE\xA2\xAB";      // E8AB
inline constexpr const char* info = "\xEE\xA5\x86";        // E946
inline constexpr float drop = 0.09f; // of its size: from the middle of a line to the middle of its letters
inline constexpr const char* star = "\xEE\x9C\xB4";        // E734

struct SymbolIcon { const char* name; ImWchar symbol; const char* text; };
inline constexpr SymbolIcon symbols[] = {
    {sliders, 0xE115, "\xEE\x84\x95"}, {bolt, 0x26A1, "\xE2\x9A\xA1"}, {chip, 0xE191, "\xEE\x86\x91"},
    {tools, 0xE15E, "\xEE\x85\x9E"}, {pulse, 0xE1E4, "\xEE\x87\xA4"}, {stopwatch, 0xE121, "\xEE\x84\xA1"},
    {gauge, 0xE18B, "\xEE\x86\x8B"}, {thermometer, 0x2103, "\xE2\x84\x83"}, {power, 0x26A1, "\xE2\x9A\xA1"},
    {chart, 0xE1E9, "\xEE\x87\xA9"}, {memory, 0xE1E1, "\xEE\x87\xA1"}, {arrows, 0xE13C, "\xEE\x84\xBC"},
    {info, 0x2139, "\xE2\x84\xB9"}, {star, 0xE1CE, "\xEE\x87\x8E"}};
// What to draw for an icon with the font this Windows has.
inline const char* text(const char* name) {
    if (symbol_icons)
        for (const auto& icon : symbols) if (std::string_view(icon.name) == name) return icon.text;
    return name;
}
}

inline bool icons_shown() { return tones.neon && icon_font; }
// A glyph on the current text line, with the text after it on the same line. Draws nothing without icons.
inline void icon(const char* name, const ImVec4& color, float scale = 1.0f) {
    if (!icons_shown() || !name) return;
    name = glyph::text(name);
    const float size = ImGui::GetFontSize() * scale;
    const auto extent = icon_font->CalcTextSizeA(size, FLT_MAX, 0, name);
    const float line = ImGui::GetCurrentWindow()->DC.CurrLineTextBaseOffset;
    const auto at = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddText(icon_font, size,
        {at.x, at.y + line + (ImGui::GetFontSize() - extent.y) / 2 + size * glyph::drop}, ImGui::GetColorU32(color), name);
    ImGui::Dummy({extent.x, ImGui::GetFontSize()});
    ImGui::SameLine(0, ImGui::GetFontSize() * 0.45f);
}

// A number in the bold figure face, its unit small beside it, or below where the tile is too narrow.
inline void neon_figure(const char* number, const char* unit, const ImVec4& color, const ImVec4& unit_color) {
    const float large = ImGui::GetFontSize();
    ImGui::PushFont(figure_font, 0);
    ImGui::TextColored(color, "%s", number);
    ImGui::PopFont();
    if (!*unit) return;
    ImGui::PushFont(nullptr, std::max(13.0f, ImGui::GetStyle().FontSizeBase * 0.68f));
    const float gap = std::round(ImGui::GetFontSize() * 0.35f);
    if (ImGui::GetItemRectMax().x + gap + ImGui::CalcTextSize(unit).x <= ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x) {
        ImGui::SameLine(0, gap);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (large - ImGui::GetFontSize()) * 0.75f);
    }
    ImGui::PushStyleColor(ImGuiCol_Text, unit_color);
    ImGui::TextWrapped("%s", unit);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

// The one main action of a group. Neon runs its purple to cyan gradient over the button's own frame.
inline bool primary_button(const char* label, ImVec2 size = {0, 0}, bool primary = true) {
    if (!tones.neon || !primary) return ImGui::Button(label, size);
    // The frame is drawn in a colour that nothing else here has, then its vertices take the gradient.
    constexpr ImU32 frame = IM_COL32(255, 255, 254, 255), rgb = ~IM_COL32_A_MASK;
    for (const auto slot : {ImGuiCol_Button, ImGuiCol_ButtonHovered, ImGuiCol_ButtonActive}) ImGui::PushStyleColor(slot, frame);
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(6, 10, 18, 255));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0);
    auto* list = ImGui::GetWindowDrawList();
    const int first = list->VtxBuffer.Size;
    const bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);
    const auto low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
    const float light = ImGui::IsItemActive() ? 0.82f : ImGui::IsItemHovered() ? 1.0f : 0.92f;
    const auto from = ImVec4(0.71f, 0.50f, 1.0f, 1), to = ImVec4(0.37f, 0.96f, 1.0f, 1);
    for (int i = first; i < list->VtxBuffer.Size; ++i) {
        auto& vertex = list->VtxBuffer[i];
        if ((vertex.col & rgb) != (frame & rgb)) continue;
        const float t = ImSaturate((vertex.pos.x - low.x) / std::max(1.0f, high.x - low.x));
        const auto mixed = ImLerp(from, to, t);
        vertex.col = (vertex.col & IM_COL32_A_MASK)
            | (ImGui::ColorConvertFloat4ToU32({mixed.x * light, mixed.y * light, mixed.z * light, 1}) & rgb);
    }
    return clicked;
}

// A button whose colour is a warning. Neon keeps the colour in the text and the border, on a dark fill.
inline void push_outlined_button(const ImVec4& color) {
    const auto fill = [&](float amount) { return ImVec4(color.x * amount, color.y * amount, color.z * amount, 1); };
    ImGui::PushStyleColor(ImGuiCol_Button, fill(0.13f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, fill(0.24f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, fill(0.34f));
    ImGui::PushStyleColor(ImGuiCol_Border, fill(0.50f));
    ImGui::PushStyleColor(ImGuiCol_Text, color);
}
inline void pop_outlined_button() { ImGui::PopStyleColor(5); }

// A checkbox that Neon draws as a switch. It has the checkbox's ID, line height and result.
inline float gate_switch_width() { return ImGui::GetFrameHeight() * (tones.neon ? 1.6f : 1.0f); }
inline bool gate_switch(const char* label, bool* on) {
    if (!tones.neon) return ImGui::Checkbox(label, on);
    auto* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    const auto& style = ImGui::GetStyle();
    const auto id = window->GetID(label);
    const auto text = ImGui::CalcTextSize(label, nullptr, true);
    const float height = ImGui::GetFrameHeight(), width = gate_switch_width();
    const ImVec2 at = window->DC.CursorPos;
    const ImRect box(at, {at.x + width + (text.x > 0 ? style.ItemInnerSpacing.x + text.x : 0), at.y + height});
    ImGui::ItemSize(box, style.FramePadding.y);
    if (!ImGui::ItemAdd(box, id)) return false;
    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(box, id, &hovered, &held);
    if (pressed) { *on = !*on; ImGui::MarkItemEdited(id); }
    ImGui::RenderNavCursor(box, id);
    const float inset = std::round(height * 0.16f), radius = height / 2 - inset;
    const ImVec2 low(at.x, at.y + inset), high(at.x + width, at.y + height - inset);
    auto* list = window->DrawList;
    list->AddRectFilled(low, high, ImGui::GetColorU32(*on ? ImGuiCol_CheckMark : hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), radius);
    if (!*on) list->AddRect(low, high, ImGui::GetColorU32(ImVec4(0.29f, 0.35f, 0.40f, 1)), radius);
    const float knob = radius * 0.68f;
    list->AddCircleFilled({*on ? high.x - radius : low.x + radius, at.y + height / 2}, knob,
        ImGui::GetColorU32(*on ? ImVec4(0.02f, 0.04f, 0.07f, 1) : ImVec4(0.61f, 0.66f, 0.72f, 1)));
    const ImVec2 caption(at.x + width + style.ItemInnerSpacing.x, at.y + style.FramePadding.y);
    if (GImGui->LogEnabled) ImGui::LogRenderedText(&caption, *on ? "[x]" : "[ ]");
    if (text.x > 0) ImGui::RenderText(caption, label);
    return pressed;
}

// Rounded cards behind the cells of a table. A row's height is known after its last cell, so a card has the
// height of the frame before; the first frame has none.
class TableTile {
public:
    explicit TableTile(const ImVec4& fill) {
        if (!tones.neon) return;
        auto* storage = ImGui::GetStateStorage();
        const auto* table = ImGui::GetCurrentTable();
        const int row[2] = {static_cast<int>(table->ID), ImGui::TableGetRowIndex()};
        measured_ = ImHashStr("tile", 0, ImHashData(row, sizeof(row)));
        shown_ = ImHashStr("shown", 0, measured_);
        if (ImGui::TableGetColumnIndex() == 0) {
            storage->SetFloat(shown_, storage->GetFloat(measured_));
            storage->SetFloat(measured_, 0);
        }
        top_ = ImGui::GetCursorScreenPos().y;
        const float height = storage->GetFloat(shown_);
        if (height <= 0) return;
        const auto pad = ImGui::GetStyle().CellPadding;
        const auto cell = ImGui::TableGetCellBgRect(table, ImGui::TableGetColumnIndex());
        const float gap = std::round(ImGui::GetFontSize() / 6);
        const ImVec2 low(cell.Min.x + gap, top_ - pad.y + gap), high(cell.Max.x - gap, top_ + height + pad.y - gap);
        const float rounding = ImGui::GetStyle().FrameRounding;
        ImGui::GetWindowDrawList()->AddRectFilled(low, high, ImGui::GetColorU32(fill), rounding);
        ImGui::GetWindowDrawList()->AddRect(low, high, ImGui::GetColorU32(ImGuiCol_Border), rounding);
    }
    ~TableTile() {
        if (!tones.neon) return;
        auto* storage = ImGui::GetStateStorage();
        const float height = ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y - top_;
        storage->SetFloat(measured_, std::max(height, storage->GetFloat(measured_)));
    }
    TableTile(const TableTile&) = delete;
    TableTile& operator=(const TableTile&) = delete;

private:
    ImGuiID measured_ = 0, shown_ = 0;
    float top_ = 0;
};
}
