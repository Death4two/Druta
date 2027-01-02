// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The editor window in headless ImGui frames: what it shows, and that no
// button reaches the backend at the wrong moment.
#include "overrides/editor_view.h"

#include <algorithm>

#include <imgui.h>
#include <imgui_internal.h>

#include "classic_layout.h"
#include "overrides/core_curve.h"
#include "overrides/limits.h"
#include "test.h"

using namespace druta::ui;
using namespace druta::ui::overrides;

namespace {

constexpr const char *kRead = "Read current fields", *kPreview = "Preview changes", *kApply = "Apply and restart GPU",
                     *kRestore = "Restore previous registry settings", *kRestoreNow = "Restore and restart GPU",
                     *kApplyTitle = "Apply and restart the GPU?", *kRestoreTitle = "Restore and restart the GPU?";

Json policy(int index) {
    const std::string number = std::to_string(index);
    return {{"key", "power." + number + ".maximum"}, {"label", "Policy " + number + " maximum"},
            {"group", "Power / current"}, {"units", "mW"}, {"current", 450000}, {"raw", 450000}, {"minimum", 0},
            {"maximum", 4294967295u}, {"encoding", "I"}, {"scale", 1}, {"mask", nullptr}, {"capability", "editable"},
            {"reason", ""}};
}
// One read of a GPU with this many power policies.
EditorData read_result(int policies) {
    EditorData data;
    data.slot = "0000:01:00.0";
    data.fields_read = true;
    data.inspection = {{"sha256", "image"}, {"fields", Json::array()}, {"diagnostics", Json::array()}};
    Json& fields = data.inspection["fields"];
    for (int i = 0; i < policies; ++i) fields.push_back(policy(i));
    fields.push_back({{"key", "lpwr.difr.0.entry"}, {"label", "DIFR entry 0"}, {"group", "Idle power management"},
                      {"units", "bool"}, {"current", true}, {"mask", 1}, {"capability", "editable"}, {"reason", ""}});
    Json locked = policy(policies);
    locked["key"] = "voltage.0.MAX.maximum";
    locked["label"] = "NVVDD unclassified rail equation ceiling";
    locked["group"] = "Voltage";
    locked["capability"] = "read-only";
    locked["reason"] = "runtime role of rail selector 33 is unverified";
    fields.push_back(locked);
    return data;
}

class Window {
public:
    Window() : context_(ImGui::CreateContext()), language_(ui_language()), classic_(classic_fonts.classic) {
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DeltaTime = 1.0f / 60;
        io.DisplaySize = ImVec2(1280, 900);
        unsigned char* pixels;
        int width, height;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
        actions.refresh = [this] { calls.push_back("refresh"); };
        actions.prepare = [this](Json edit) { calls.push_back("prepare " + edit.dump()); };
        actions.apply = [this](Json receipt) { calls.push_back("apply " + receipt.at("id").get<std::string>()); };
        actions.restore = [this](Json receipt) { calls.push_back("restore " + receipt.at("id").get<std::string>()); };
        actions.choose_bios = [this] { calls.push_back("choose"); };
        actions.administrator = actions.unlocked = true;
    }
    ~Window() {
        ImGui::DestroyContext(context_);
        set_ui_language(language_);
        classic_fonts.classic = classic_;
    }
    // One frame, with a button of the window or of one of its dialogs pressed.
    void frame(const char* press = nullptr, const char* dialog = nullptr) {
        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2(wide, 850));
        ImGui::Begin("editor-test");
        ImGui::PushID(limits ? "bios-limits" : "registry-overrides");
        ImGuiWindow* window = dialog ? ImGui::FindWindowByName(tr_label(dialog)) : ImGui::GetCurrentWindow();
        if (press && CHECK(window)) {
            ImGuiContext& g = *context_;
            g.NavActivateId = g.NavActivateDownId = g.NavActivatePressedId = window->GetID(tr_label(press));
        }
        ImGui::PopID();
        ImGui::LogToBuffer();
        if (limits) draw_bios_limits(editor, actions, compact, boost_only);
        else draw_editor(editor, actions);
        text = context_->LogBuffer.c_str();
        ImGui::LogFinish();
        ImGui::End();
        ImGui::Render();
    }
    bool shows(const std::string& part) const { return text.find(part) != std::string::npos; }
    bool open(const char* dialog) const {
        const ImGuiWindow* window = ImGui::FindWindowByName(tr_label(dialog));
        return window && window->Active;
    }
    void draft() {
        EditorField* field = editor.find("power.0.maximum");
        if (CHECK(field)) editor.set_text(*field, "500");
    }
    void preview() {
        draft();
        editor.begin(Editor::State::preparing);
        editor.set_prepared({{"id", "new"}, {"path", "undo.json"}, {"target", {{"slot", "0000:01:00.0"}}},
                             {"before_image_sha256", "image"}, {"changes", {{"power.0.maximum", 500000}}}});
        CHECK(editor.can_apply());
    }

    Editor editor;
    EditorActions actions;
    std::vector<std::string> calls;
    std::string text;
    bool limits = false;  // the short table instead of the full list
    bool compact = false;  // as on Focused's Daily page
    bool boost_only = false;  // as for an RTX 20 card
    float wide = 1200;

private:
    ImGuiContext* context_;
    Language language_;
    bool classic_;
};
using Calls = std::vector<std::string>;

}  // namespace

TEST(editor_view_draws_without_data) {
    Window window;
    for (const bool classic : {false, true}) {
        classic_fonts.classic = classic;
        window.frame();
        CHECK(window.shows("Read fields to inspect this adapter."));
        CHECK(!window.shows("Filter fields by name"));
        for (const char* button : {kPreview, kApply, kRestore}) window.frame(button);
        CHECK(window.calls.empty());
    }
    window.frame(kRead);
    CHECK_EQ(window.calls, Calls{"refresh"});
    CHECK(window.editor.state() == Editor::State::reading);
}

TEST(editor_view_draws_only_what_can_be_seen) {
    Window window;
    window.editor.set_data(read_result(600));
    window.frame();
    CHECK(window.shows("Power / current (600)"));
    CHECK(!window.shows("Policy 0 maximum"));  // the sections start closed

    window.editor.set_filter("maximum");  // the sections a filter finds are open
    for (int i = 0; i < 3; ++i) window.frame();
    CHECK(window.shows("Policy 0 maximum"));
    CHECK(!window.shows("Policy 599 maximum"));
    window.editor.set_filter("policy 599");
    window.frame();
    window.frame();
    CHECK(window.shows("Policy 599 maximum") && window.shows("450 W") && !window.shows("Policy 0 maximum"));
    // A mistake is announced even while the filter hides its field.
    window.editor.set_text(*window.editor.find("power.7.maximum"), "words");
    window.editor.set_filter("nothing has this name");
    window.frame();
    CHECK(window.shows("Correct the marked values first: 1."));
    CHECK(window.shows("No field matches the filter."));
}

TEST(editor_view_explains_fields_in_every_language) {
    Window window;
    window.actions.last_recovery = "Rolled back";
    EditorData data = read_result(300);
    data.receipt = {{"id", "old"}, {"state", "active"}};
    window.editor.set_data(data);
    window.editor.set_filter("r");
    window.preview();
    std::string english;
    for (const bool classic : {false, true})
        for (const LanguageOption& language : languages) {
            set_ui_language(language.id);
            classic_fonts.classic = classic;
            for (int i = 0; i < 2; ++i) window.frame();
            if (language.id == Language::english) english = window.text;
            else CHECK(window.text != english);
            for (const char* words :
                 {kRead, kPreview, kApply, kRestore, "GPU restart required. Undo saved before applying.",
                  "Change BIOS defaults, ranges, and driver model inputs used when the GPU starts."}) {
                CHECK(window.shows(tr(words)));
                CHECK(language.id == Language::english || tr(words) != std::string(words));
            }
            // Recovery without Druta's window is explained while there is something to restore.
            CHECK(window.shows("--registry-recover 0000:01:00.0"));
            CHECK(window.shows("Rolled back"));
            CHECK(window.shows("450 -> 500 W"));
        }
    set_ui_language(Language::english);
    window.editor.set_filter("rail equation");
    window.frame();
    window.frame();
    CHECK(window.shows("runtime role of rail selector 33 is unverified"));
    window.editor.set_filter("difr");
    window.frame();
    window.frame();
    CHECK(window.shows("Physical residency and power savings are unmeasured."));
}

TEST(editor_view_applies_only_a_confirmed_preview) {
    Window window;
    window.editor.set_data(read_result(2));
    window.frame(kPreview);
    window.frame(kApply);
    CHECK(!window.open(kApplyTitle));
    window.draft();
    window.frame(kApply);
    CHECK(!window.open(kApplyTitle) && window.calls.empty());
    window.frame(kPreview);
    CHECK_EQ(window.calls, Calls{R"(prepare {"changes":{"power.0.maximum":500000}})"});

    window.preview();
    window.frame(kApply);
    window.frame();
    CHECK(window.open(kApplyTitle));
    for (const char* fact : {"Druta closes and the selected GPU restarts.", "The screen may go black for some seconds.",
                             "Windows is not restarted.", "A failed change is undone automatically.",
                             "--registry-recover 0000:01:00.0"})
        CHECK(window.shows(fact));
    CHECK_EQ(window.calls.size(), 1u);
    window.frame("Cancel", kApplyTitle);
    window.frame();
    CHECK(!window.open(kApplyTitle));
    CHECK_EQ(window.calls.size(), 1u);

    window.frame(kApply);
    window.frame();
    window.frame(kApply, kApplyTitle);
    CHECK_EQ(window.calls.back(), "apply new");
    CHECK(window.editor.state() == Editor::State::launching);
    window.frame();
    window.frame(kApply);
    CHECK_EQ(window.calls.size(), 2u);
}

TEST(editor_view_closes_the_question_when_its_preview_is_gone) {
    Window window;
    window.editor.set_data(read_result(2));
    window.preview();
    window.frame(kApply);
    window.frame();
    CHECK(window.open(kApplyTitle));
    window.editor.set_text(*window.editor.find("power.1.maximum"), "400");
    window.frame(kApply, kApplyTitle);
    window.frame();
    CHECK(!window.open(kApplyTitle) && window.calls.empty());
}

TEST(editor_view_offers_a_bios_file_to_cards_that_load_one) {
    Window window;
    window.editor.set_data(read_result(2));
    window.frame();
    CHECK(!window.shows("BIOS file (experimental)"));
    EditorData data = read_result(2);
    data.inspection["family"] = "blackwell";
    window.editor.set_data(data);
    window.frame("BIOS file (experimental)##overrides");
    window.frame();
    CHECK(window.shows("The card is not flashed") && !window.shows("card.rom"));
    window.editor.set_bios_file("C:/card.rom");
    window.frame();
    CHECK(window.shows("C:/card.rom") && window.editor.can_preview());
}

TEST(editor_view_shows_the_short_table_over_the_same_edit) {
    EditorData data = read_result(3);
    Json& fields = data.inspection["fields"];
    for (const int i : {7, 8}) {
        Json one = policy(i);
        one["label"] = "Policy " + std::to_string(i) + " (board power) maximum";
        fields.push_back(one);
        one["key"] = "power." + std::to_string(i) + ".default";
        fields.push_back(one);
    }
    Window window;
    window.limits = true;
    window.frame();  // it reads by itself, once
    window.frame();
    CHECK_EQ(window.calls, Calls{"refresh"});
    window.editor.set_error("no driver");
    window.frame();
    CHECK_EQ(window.calls.size(), 1u);
    CHECK(window.shows("no driver"));

    window.editor.set_data(data);
    for (const int look : {0, 1, 2}) {
        classic_fonts.classic = look == 1;
        window.compact = look == 2;
        window.frame();
        window.frame();
        CHECK(window.shows("Power limit") && window.shows("450") && !window.shows("Policy"));
    }
    // A change of the full list is applied with it and must not be a surprise.
    window.draft();
    window.frame();
    CHECK(window.shows("1 more changes from the full list"));
    window.calls.clear();
    window.frame(kPreview);
    CHECK_EQ(window.calls, Calls{R"(prepare {"changes":{"power.0.maximum":500000}})"});
}

// The rows stand beside each other where they fit; none is lost or doubled.
TEST(editor_view_compact_table_has_every_row) {
    EditorData data = read_result(0);
    Json& fields = data.inspection["fields"];
    for (const int i : {5, 6, 7, 8, 9}) {
        Json one = policy(i);
        one["label"] = "Policy " + std::to_string(i) + (i == 7 ? " (board power) maximum" : " maximum");
        fields.push_back(one);
        one["key"] = "power." + std::to_string(i) + ".default";
        fields.push_back(one);
    }
    Window window;
    window.limits = true;
    window.editor.set_data(data);
    const auto rows = limit_rows(window.editor);
    CHECK(!rows.empty());
    for (const float width : {600.0f, 1200.0f, 2400.0f}) {
        window.wide = width;
        window.compact = true;
        window.frame();
        window.frame();
        for (const LimitRow& row : rows) {
            const std::size_t first = window.text.find(row.label);
            CHECK(first != std::string::npos && window.text.find(row.label, first + 1) == std::string::npos);
        }
        // They fill the width, and no value is cut off.
        window.frame();
        const ImGuiWindow* page = ImGui::FindWindowByName("editor-test");
        ImGuiContext& g = *ImGui::GetCurrentContext();
        float right = 0;
        for (int i = 0; i < g.Tables.GetMapSize(); ++i)
            if (const ImGuiTable* table = g.Tables.TryGetMapData(i); table && table->LastFrameActive == g.FrameCount) {
                right = std::max(right, table->OuterRect.Max.x);
                for (const ImGuiTableColumn& column : table->Columns) CHECK(column.WidthGiven + 1 >= column.WidthAuto);
            }
        CHECK(std::abs(right - page->WorkRect.Max.x) < 5);
    }
}

TEST(editor_view_quiet_only_for_its_own_read) {
    Window window;
    window.limits = true;
    std::vector<bool> quiet;
    window.actions.refresh = [&] { quiet.push_back(window.actions.quiet); };
    window.frame();
    window.editor.set_data(read_result(1));
    window.frame(kRead);
    CHECK_EQ(quiet, (std::vector<bool>{true, false}));
}

TEST(editor_view_rtx_20_offers_temp_boost_alone) {
    const auto card = [](bool on, Json receipt = nullptr) {
        EditorData data = read_result(2);
        data.inspection["fields"].push_back(
            {{"key", kBoostLock}, {"label", "Temp Boost"}, {"group", "Core clock curve"}, {"units", "enabled"},
             {"current", on}, {"mask", 1}, {"capability", on ? "read-only" : "editable"}, {"reason", ""}, {kBoostOnly, true}});
        data.receipt = std::move(receipt);
        return data;
    };
    for (const bool compact : {false, true}) {
        Window window;
        window.limits = window.boost_only = true;
        window.compact = compact;
        window.actions.lock_max = [] {};
        window.editor.set_data(read_result(2));
        window.frame();
        CHECK(window.shows("so Temp Boost is not available") && !window.shows("[ Temp Boost"));
        window.editor.set_data(card(false));
        window.frame();
        CHECK(window.shows("[ Temp Boost") && !window.shows("Boost Lock+") && !window.shows("Warning: this messes"));
        CHECK(!window.shows("Highest possible") && !window.shows("not available"));  // no table of limits
        window.frame("Temp Boost");
        CHECK_EQ(window.calls, Calls{R"(prepare {"changes":{"core_curve.boost_lock":true},"temperature_only":true})"});
        window.editor.set_data(card(true, {{"id", "temp"}, {"state", "active"}, {kOneStart, true}, {kTemperatureOnly, true},
                                           {"changes", {{kBoostLock, true}}}}));
        window.frame();
        CHECK(window.shows("Turn off Temp Boost") && !window.shows("Lock maximum clock") && !window.shows("Keep clock steady"));
        window.frame("Turn off Temp Boost");
        window.frame();
        CHECK(window.open(kRestoreTitle));
    }
}

TEST(editor_view_boost_lock_is_one_button) {
    constexpr const char *kLock = "Boost Lock+", *kUnlock = "Turn off Boost Lock+",
                         *kWarn = "Warning: this messes with temperature readings and makes them inaccurate.";
    const auto card = [&](bool on, Json receipt = nullptr) {
        EditorData data = read_result(2);
        Json lock{{"key", kBoostLock}, {"label", kLock}, {"group", "Core clock curve"}, {"units", "enabled"},
                  {"current", on}, {"mask", 1}, {"capability", on ? "read-only" : "editable"}, {"reason", ""}};
        data.inspection["fields"].push_back(lock);
        data.receipt = std::move(receipt);
        return data;
    };
    const auto prepared = [](Window& window) {
        window.editor.set_prepared({{"id", "lock"}, {"path", "undo.json"}, {"target", {{"slot", "0000:01:00.0"}}},
                                    {"before_image_sha256", "image"}, {"changes", {{kBoostLock, true}}}});
    };
    Window window;
    window.limits = true;
    window.editor.set_data(read_result(2));
    window.frame();
    CHECK(!window.shows(kWarn) && !window.shows(kLock));  // a card without it

    window.editor.set_data(card(false));
    window.frame();
    const std::size_t warning = window.text.find(kWarn), button = window.text.find(std::string("[ ") + kLock);
    CHECK(warning != std::string::npos && button != std::string::npos && warning < button);
    CHECK(!window.shows("only the core clock"));
    EditorData partly = card(false);
    partly.inspection["fields"].back()["crossbar_and_sys"] = false;
    window.editor.set_data(partly);
    window.frame();
    CHECK(window.shows("only the core clock"));
    window.editor.set_data(card(false));
    window.frame();

    // One press prepares it and asks; nothing is applied before the answer.
    window.frame(kLock);
    CHECK_EQ(window.calls, Calls{R"(prepare {"changes":{"core_curve.boost_lock":true}})"});
    window.frame(kLock);
    CHECK_EQ(window.calls.size(), 1u);
    prepared(window);
    window.frame();
    window.frame();
    CHECK(window.open(kApplyTitle));
    window.frame("Cancel", kApplyTitle);
    window.frame();
    window.frame();
    CHECK(!window.open(kApplyTitle) && window.editor.edited() == 0 && window.calls.size() == 1);
    window.frame(kLock);
    prepared(window);
    window.frame();
    window.frame();
    window.frame(kApply, kApplyTitle);
    CHECK_EQ(window.calls.back(), "apply lock");

    // Temp Boost beside it prepares the same change, marked as the one without the hold.
    window.editor.set_data(card(false));
    window.calls.clear();
    window.frame();
    CHECK(window.shows("[ Temp Boost"));
    window.frame("Temp Boost");
    CHECK_EQ(window.calls, Calls{R"(prepare {"changes":{"core_curve.boost_lock":true},"temperature_only":true})"});
    window.editor.set_data(card(true, {{"id", "temp"}, {"state", "active"}, {kOneStart, true}, {kTemperatureOnly, true},
                                       {"changes", {{kBoostLock, true}}}}));
    window.actions.set_steady = [](bool) {};
    window.frame();
    CHECK(window.shows("Turn off Temp Boost") && !window.shows(kUnlock) && !window.shows("Keep clock steady"));
    CHECK(window.shows("Lock maximum clock") && !window.shows("--registry-recover"));
    window.actions.set_steady = nullptr;

    // A preview that failed says why and leaves the button usable.
    window.editor.set_data(card(false));
    window.calls.clear();
    window.frame(kLock);
    window.editor.set_error("no driver");
    window.frame();
    CHECK(window.shows("no driver") && !window.open(kApplyTitle));
    window.frame(kLock);
    CHECK_EQ(window.calls.size(), 2u);

    // Other drafts come along: one restart loads both. After a failed preview only the other draft is left.
    window.editor.set_data(card(false));
    window.calls.clear();
    window.draft();
    window.frame(kLock);
    CHECK(window.calls.size() == 1 && window.calls[0].find(kBoostLock) != std::string::npos &&
          window.calls[0].find("power.0.maximum") != std::string::npos);
    window.editor.set_error("no driver");
    window.frame();
    CHECK(window.shows("no driver") && window.editor.edited() == 1 && window.editor.find(kBoostLock)->value.is_null());

    // It needs the same permissions as the other changes.
    window.calls.clear();
    window.editor.set_data(card(false));
    for (bool EditorActions::* permission : {&EditorActions::administrator, &EditorActions::unlocked}) {
        window.actions.*permission = false;
        window.frame(kLock);
        window.actions.*permission = true;
    }
    window.actions.busy = true;
    window.frame(kLock);
    window.actions.busy = false;
    CHECK(window.calls.empty());

    // On: the same place turns it off, as long as nothing newer lies on top.
    window.editor.set_data(card(true, {{"id", "newer"}, {"state", "active"}, {"changes", {{"power.0.maximum", 1}}}}));
    window.frame(kUnlock);
    window.frame();
    CHECK(window.shows(kWarn) && !window.open(kRestoreTitle));
    window.editor.set_data(card(true, {{"id", "old"}, {"state", "active"}, {"changes", {{kBoostLock, true}}}}));
    window.frame(kUnlock);
    window.frame();
    CHECK(window.open(kRestoreTitle) && window.calls.empty());
    window.frame("Cancel", kRestoreTitle);
    window.frame();

    // Beside it the hold at the highest point, or the button that takes it again.
    window.actions.lock_max = [&window] { window.calls.push_back("lock"); };
    window.actions.held_max = HeldMaximum{3127, 1075};
    window.frame();
    CHECK(window.shows("Core clock held at its highest point, about 3127 MHz at 1075 mV."));
    CHECK(!window.shows("Keep clock steady"));
    window.actions.set_steady = [&window](bool on) { window.calls.push_back(on ? "steady" : "not steady"); };
    window.frame("Keep clock steady");
    window.actions.keep_steady = true;
    window.actions.held_max = HeldMaximum{3090, 1075, true};
    window.frame("Keep clock steady");
    CHECK(window.shows("Core clock kept steady at about 3090 MHz, held at 1075 mV."));
    window.actions.unlocked = false;
    window.frame("Keep clock steady");
    window.actions.unlocked = true;
    CHECK_EQ(window.calls, (Calls{"steady", "not steady"}));
    window.calls.clear();
    // The hold comes and goes with many writes. Nothing moves with it.
    const auto length = [&window] {
        for (int i = 0; i < 3; ++i) window.frame();
        return ImGui::FindWindowByName("editor-test")->ContentSize.y;
    };
    const float held = length();
    window.actions.held_max.reset();
    CHECK_EQ(length(), held);
    window.frame("Lock maximum clock");
    CHECK_EQ(window.calls, Calls{"lock"});
    window.frame(kUnlock);
    window.frame();
    window.frame(kRestoreNow, kRestoreTitle);
    CHECK_EQ(window.calls.back(), "restore old");
}

TEST(editor_view_asks_about_bios_changes_after_a_reset) {
    constexpr const char *kTitle = "Undo the BIOS changes too?", *kUndo = "Undo all and restart GPU", *kKeep = "Keep them";
    Window window;
    Json receipt;
    std::vector<std::string> undone;
    const auto frame = [&](const char* press = nullptr, bool ready = true, bool administrator = true) {
        ImGui::NewFrame();
        if (ImGuiWindow* dialog = ImGui::FindWindowByName(tr_label(kTitle)); press && CHECK(dialog)) {
            ImGuiContext& g = *ImGui::GetCurrentContext();
            g.NavActivateId = g.NavActivateDownId = g.NavActivatePressedId = dialog->GetID(tr_label(press));
        }
        draw_reset_question(receipt, ready, administrator, [&](Json given) { undone.push_back(given.at("id")); });
        ImGui::Render();
    };
    frame();
    CHECK(!window.open(kTitle));  // nothing to undo, no question
    receipt = {{"id", "newest"}};
    bool other = true;  // a question that is already open is answered first
    const auto behind = [&] {
        ImGui::NewFrame();
        if (other && !ImGui::IsPopupOpen("other")) ImGui::OpenPopup("other");
        if (ImGui::BeginPopupModal("other")) {
            if (!other) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        draw_reset_question(receipt, true, true, {});
        ImGui::Render();
    };
    behind();
    behind();
    CHECK(window.open("other") && !window.open(kTitle) && !receipt.is_null());
    other = false;
    behind();
    frame();
    frame();
    CHECK(window.open(kTitle) && undone.empty());
    frame(kUndo, false);
    frame(kUndo, true, false);
    CHECK(undone.empty() && !receipt.is_null());
    frame(kUndo);
    CHECK_EQ(undone, std::vector<std::string>{"newest"});
    CHECK(receipt.is_null());
    frame();
    CHECK(!window.open(kTitle));
    receipt = {{"id", "newest"}};
    frame();
    frame();
    frame(kKeep);
    frame();
    CHECK(receipt.is_null() && !window.open(kTitle) && undone.size() == 1);
}

TEST(editor_view_says_when_the_short_table_is_empty) {
    Window empty;
    empty.limits = true;
    empty.editor.set_data(read_result(1));
    empty.frame();
    empty.frame();
    CHECK(empty.calls.empty() && empty.shows("does not know these limits"));
}

TEST(editor_view_restores_the_saved_transaction) {
    Window window;
    EditorData data;
    data.slot = "0000:01:00.0";
    window.editor.set_data(data);
    window.frame(kRestore);
    CHECK(!window.open(kRestoreTitle));
    data.receipt = {{"id", "old"}, {"state", "recovery-required"}};
    window.editor.set_data(data);
    window.frame(kRestore);
    window.frame();
    CHECK(window.open(kRestoreTitle) && window.calls.empty());
    window.frame(kRestoreNow, kRestoreTitle);
    CHECK_EQ(window.calls, Calls{"restore old"});
}

TEST(editor_view_calls_nothing_while_busy_or_not_allowed) {
    const auto press_all = [](Window& window) {
        for (const char* button : {kRead, kPreview, kApply, kRestore}) {
            window.frame(button);
            window.frame();
            CHECK(!window.open(kApplyTitle) && !window.open(kRestoreTitle));
        }
    };
    const auto ready = [](Window& window) {
        EditorData data = read_result(2);
        data.receipt = {{"id", "old"}, {"state", "active"}};
        window.editor.set_data(data);
        window.preview();
    };
    for (const Editor::State state : {Editor::State::reading, Editor::State::preparing, Editor::State::launching}) {
        Window window;
        ready(window);
        window.editor.begin(state);
        press_all(window);
        CHECK(window.calls.empty());
    }
    {
        Window window;
        ready(window);
        window.actions.busy = true;
        press_all(window);
        CHECK(window.calls.empty());
    }
    {
        Window window;
        ready(window);
        window.actions.unlocked = false;
        press_all(window);
        CHECK_EQ(window.calls, Calls{"refresh"});
    }
    Window window;
    ready(window);
    window.actions.administrator = false;
    for (const char* button : {kApply, kRestore}) {
        window.frame(button);
        window.frame();
    }
    CHECK(window.calls.empty() && !window.open(kApplyTitle) && !window.open(kRestoreTitle));
    CHECK(window.shows("Administrator rights are required to change GPU registry settings."));
}
