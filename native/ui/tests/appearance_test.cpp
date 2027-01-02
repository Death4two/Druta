// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "../appearance.h"
#include "../profile_io.h"
#include <windows.h>
#include <cstdio>
#include <string>

using namespace druta::ui;
namespace fs = std::filesystem;

int wmain(int argc, wchar_t** argv) {
    int failures = 0;
    const auto expect = [&](bool ok, const char* what) {
        if (!ok) { ++failures; std::fprintf(stderr, "FAIL: %s\n", what); }
    };
    if (argc != 2) return 1;
    const auto base = fs::temp_directory_path() / (L"Druta-prefs-" + std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directory(base)) return 1;
    const auto file = base / L"appearance.json";
    const auto theme = base / L"绿色 森林.druta-theme";
    fs::copy_file(argv[1], theme);
    Appearance prefs;
    prefs.restore(file);
    expect(prefs.language == Language::english && prefs.skin.name.empty(), "defaults without a settings file");
    expect(prefs.load(theme), "load a skin with a Unicode path");
    expect(!prefs.load(base / L"missing") && prefs.skin_path == theme && prefs.skin.name == "Forest",
        "failed replacement keeps the active path and palette");
    write_profile(file.wstring(), {{"other", 23}});
    for (auto option : languages) {
        prefs.language = option.id;
        prefs.save(file);
        Appearance loaded;
        loaded.restore(file);
        expect(loaded.skin.name == "Forest" && loaded.skin_path == theme && loaded.language == option.id,
               "appearance round trip");
        expect(read_profile(file.wstring()).at("other") == 23, "unrelated preferences survive a save");
        set_ui_language(loaded.language);
        expect(std::string(tr("XBAR")) == "XBAR" && std::string(tr("SYS")) == "SYS", "domain names unchanged");
        expect(std::string(tr("An unmapped message")) == "An unmapped message", "unknown text falls back");
        expect(std::string(tr_label("Monitor###page")) == std::string(tr("Monitor")) + "###page",
               "explicit window identity survives translation");
        expect(std::string(tr_label("Apply##a")) != tr_label("Apply##b"), "different apply actions remain distinct");
    }
    expect(!prefs.focused && !read_profile(file.wstring()).contains("layout"), "the layout stays the default until one is chosen");
    for (const bool focused : {true, false}) {
        prefs.focused = focused;
        prefs.save(file);
        Appearance loaded;
        loaded.restore(file);
        expect(loaded.focused == focused, "layout round trip");
    }
    expect(!prefs.i2c_auto_connect && !read_profile(file.wstring()).contains("i2c_auto_connect"), "Auto connect stays off until it is ticked");
    for (const bool on : {true, false}) {
        prefs.i2c_auto_connect = on;
        prefs.save(file);
        Appearance loaded;
        loaded.restore(file);
        expect(loaded.i2c_auto_connect == on, "Auto connect round trip");
        expect(!loaded.radeon_direct_access, "direct access is off until the user turns it on");
        for (const bool direct : {true, false}) {
            loaded.radeon_direct_access = direct; loaded.save(file);
            Appearance next; next.restore(file);
            expect(next.radeon_direct_access == direct, "direct access round trip");
            expect(!next.startup_follow_last, "the sign-in profile stays the chosen one until the user wants the last slot");
            next.startup_follow_last = true; next.save(file);
            Appearance last; last.restore(file);
            expect(last.startup_follow_last && last.radeon_direct_access == direct, "last slot round trip");
            last.startup_follow_last = false; last.save(file);
        }
    }
    using Limits = Appearance::Limits;
    expect(prefs.limits == Limits::unasked && !read_profile(file.wstring()).contains("xoc_rail_i2c"), "nothing is saved before the user agrees");
    for (const auto choice : {Limits::on, Limits::off}) {
        prefs.limits = choice;
        prefs.save(file);
        Appearance loaded;
        loaded.restore(file);
        expect(loaded.limits == choice, "the answer is kept, also when the switch is off");
    }
    {
        Appearance first, second;
        first.restore(file); second.restore(file);
        first.language = Language::simplified; first.save(file);
        second.focused = true; second.save(file);
        Appearance next;
        next.restore(file);
        expect(next.language == Language::simplified && next.focused == true, "each window writes only what was changed in it");
        next.language = Language::traditional; next.save(file);
    }
    {
        Appearance chosen;
        chosen.restore(file);
        chosen.use_neon(); chosen.save(file);
        Appearance next;
        next.restore(file);
        expect(next.neon && next.skin.name == "Neon" && next.skin_path.empty() && next.error.empty(), "the built-in theme round trip");
        expect(!next.load(base / L"missing") && next.neon, "a skin that does not load keeps the built-in theme");
        expect(next.load(theme) && !next.neon && next.skin.name == "Forest", "a skin file replaces the built-in theme");
        next.save(file);
        Appearance last;
        last.restore(file);
        expect(!last.neon && last.skin_path == theme, "and is what the next start loads");
        last.use_neon(); last.use_default();
        expect(!last.neon && last.skin.colors.empty() && last.skin_path.empty(), "the default colours end either");
    }
    Appearance no_font;
    no_font.chinese_font = false;
    no_font.restore(file);
    expect(no_font.language == Language::english && !no_font.error.empty(), "missing Chinese font remains readable");
    fs::remove(theme);
    Appearance missing;
    missing.restore(file);
    expect(missing.skin.name.empty() && !missing.error.empty() && missing.language == Language::traditional,
           "missing skin falls back independently of language");
    write_profile(file.wstring(), {{"language", "unsupported"}});
    Appearance unknown;
    unknown.restore(file);
    expect(unknown.language == Language::english, "unsupported language falls back to English");
    fs::remove(file);
    fs::remove(base);
    return failures ? 1 : 0;
}
