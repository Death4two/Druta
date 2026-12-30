// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The registry / BIOS override editor without its window: what one read found,
// the user's drafts, the edit they make for prepare(), and the words that
// describe a prepared receipt.
//
// read_editor() runs on the backend thread. Everything else belongs to the
// rendering thread.
#pragma once

#include <array>

#include "transaction.h"
#include "translations.h"

namespace druta::ui::overrides {

// The parts of one read. A part that fails never hides another one.
enum class Part {
    target, receipt, bios, weights, model_inputs, driver_flags, all_pstates, clock_vf, startup, difr, memory_voltage, count
};

struct EditorData {
    std::string slot;
    bool fields_read = false;  // false: only the saved transaction was looked up
    Json inspection;           // the decoded image, relationship weights checked against the driver
    Json model_inputs, driver_flags, all_pstates, clock_vf;
    Json startup;  // {"observation", "registry": the FixBlackScreenIssue entry or null}
    Json difr;
    Json memory_voltage;  // {"observation", "forced"}
    Json original;     // the BIOS fields by key as they were before Druta's active overrides; null when unknown
    Json rail_limits;  // the driver's rail limits in mV without the live offsets, by rail index and name
    Json receipt;  // the active transaction, which Restore undoes; null when none
    std::array<std::string, static_cast<std::size_t>(Part::count)> errors;

    std::string& error(Part part) { return errors[static_cast<std::size_t>(part)]; }
    const std::string& error(Part part) const { return errors[static_cast<std::size_t>(part)]; }
};
// Both only read. read_recovery() finds the active transaction alone, without BIOS or
// driver settings; call it when a GPU is selected, so Restore is available at once.
EditorData read_editor(dc_gpu* gpu, Host& host);
EditorData read_recovery(dc_gpu* gpu, Host& host);
// The BIOS fields by key before the overrides that are active now: from the image saved with the oldest of
// them that changed the BIOS, null when that is missing.
Json original_fields(Host& host, const Json& receipt, const Json& inspection);

struct EditorField {
    enum class Kind { number, flag, choice };
    struct Choice {
        const char* label;
        Json value;  // null leaves the setting unchanged
    };
    std::string key, label, detail, reason;  // reason: why it is read-only, or a remark on an editable field
    std::string unit;                        // as displayed: W, A, mV and MHz for mW, mA, uV and kHz
    std::string stored;                      // the value read, with its unit
    std::string raw;                         // the stored integer of a relationship weight
    Kind kind = Kind::number;
    double factor = 1;  // record units per displayed unit
    bool editable = false;
    bool explicit_selection = false;  // sent only when selected, and then even when unchanged
    std::vector<Choice> choices;
    Json record;  // "current", "minimum", "maximum", "scale", "encoding" and so on

    // The draft.
    std::string initial, text;  // a number as typed
    bool on = false, selected = false;
    std::size_t choice = 0;
    Json value;           // what the edit sends, in record units; null for no change
    std::string problem;  // why this draft cannot be sent, in the current language

    std::string search;  // folded names and key
    float height = 0;    // the row as last drawn, so that hidden rows are only skipped over
};
struct EditorSection {
    std::string name;
    std::vector<EditorField> fields;
    std::vector<std::size_t> shown;  // the fields the filter admits
    std::size_t edited = 0;
};

class Editor {
public:
    enum class State { idle, reading, preparing, prepared, launching, error };

    // ---- results from the backend thread ----
    void begin(State state);  // reading, preparing or launching; the results below end it
    void set_data(EditorData data);
    void set_prepared(Json receipt);
    void set_error(const std::string& message);  // of the operation that was begun

    // ---- drafts; any change drops the preview ----
    void set_text(EditorField& field, const std::string& text);
    void set_flag(EditorField& field, bool on);
    void set_choice(EditorField& field, std::size_t choice);
    void set_selected(EditorField& field, bool selected);  // of an explicit_selection field
    void reset(EditorField& field);
    void take_back(EditorField& field);  // the same after a failed preview, whose message stays
    void set_filter(const std::string& filter);
    // A complete BIOS file to load instead of the one on the card; an empty path takes it back.
    void set_bios_file(const std::string& path);
    void allow_different_bios(bool allow);
    bool read_once();  // true the first time it is called for a GPU whose fields were never read
    void sync_language();  // words the fields and the preview again after the UI language changed

    // The groups of kChangeGroups with a change in them. Throws Error while a draft has a problem.
    Json edit() const;

    State state() const { return state_; }
    bool busy() const { return state_ == State::reading || state_ == State::preparing || state_ == State::launching; }
    std::size_t edited() const { return edited_; }
    std::size_t problems() const { return problems_; }
    bool can_preview() const { return !busy() && edited_ && !problems_; }
    bool can_apply() const { return !busy() && !preview_.is_null(); }
    bool can_restore() const { return !busy() && !data_.receipt.is_null(); }

    const EditorData& data() const { return data_; }
    std::vector<EditorSection>& sections() { return sections_; }
    EditorField* find(const std::string& key);
    const std::string& filter() const { return filter_; }
    bool takes_bios_file() const;  // this card can load one
    const std::string& bios_file() const { return bios_file_; }
    bool different_bios_allowed() const { return different_bios_; }
    const Json& preview() const { return preview_; }
    // The preview: every change, what the restart will check, and where the undo is saved.
    const std::vector<std::string>& summary() const { return summary_; }
    const std::string& status() const { return status_; }
    bool status_ok() const { return status_ok_; }
    // What the parts that are not editable fields have to say: undecoded BIOS tables and similar.
    const std::vector<std::string>& notes() const { return notes_; }
    const std::string& difr_text() const { return difr_text_; }
    // One button that previews its change and asks for the restart right away: the question comes
    // with the preview, and answering it with no takes the change back.
    enum class Direct { none, preparing, asking } direct = Direct::none;

private:
    void say(std::string text, bool ok = true);
    void changed(EditorField& field);
    void draft_changed();
    void count();
    void build();
    std::vector<std::string> describe(const Json& receipt) const;

    State state_ = State::idle;
    Language language_ = ui_language();
    EditorData data_;
    std::vector<EditorSection> sections_;
    std::vector<std::string> notes_, summary_;
    std::string filter_, difr_text_, status_, bios_file_;
    bool status_ok_ = true, different_bios_ = false, read_once_ = false;
    Json preview_;
    std::size_t edited_ = 0, problems_ = 0;
};

// What the user must know about a prepared receipt besides its values: what is checked after the
// restart, what is not, and which other settings the change moves.
std::vector<std::string> receipt_notes(const Json& receipt);

}  // namespace druta::ui::overrides
