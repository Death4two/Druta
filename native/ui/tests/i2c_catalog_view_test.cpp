/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
// Headless: this exercises command intents, never a GPU or bus transport.
#include "../i2c_view.h"
#include "../i2c_catalog.h"
#include "../ui_view.h"
#include "../session.h"
#include "../translations.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <cmath>
#include <cstdio>
using namespace druta::ui;
namespace {
int failures=0;
void check(bool ok,const char* message) { if(!ok) { ++failures; std::printf("FAIL: %s\n",message); } }
std::string frame(ViewState& state) {
    ImGui::GetIO().DisplaySize={1300,1000}; ImGui::NewFrame();
    ImGui::SetNextWindowPos({0,0}); ImGui::SetNextWindowSize({1300,1000});
    ImGui::Begin("I2C test",nullptr,ImGuiWindowFlags_NoSavedSettings);
    ImGui::LogToBuffer(); draw_i2c_gate(state); draw_i2c_panel(state);
    std::string text=ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish(); ImGui::End(); ImGui::Render(); return text;
}
ImGuiID button(const char* label) {
    auto* w=ImGui::FindWindowByName("I2C test");
    return ImHashStr(label,0,ImHashStr("i2c-controller",0,w->ID));
}
ImGuiID row_button(const char* field,const char* label) {
    const auto table=ImHashStr("i2c-knobs",0,button(""));
    return ImHashStr(label,0,ImHashStr(field,0,table));
}
void activate(ViewState& state,ImGuiID id) { ImGui::ActivateItemByID(id); frame(state); }
void bound(const Command& c,const I2cViewData& data,const char* message) {
    check(c.i2c_route && c.i2c_route->port==data.selected->port && c.i2c_route->addr7==data.selected->addr7 &&
        c.i2c_family==data.family && c.i2c_selection_revision==data.selection_revision,message);
}
}
int main() {
    IMGUI_CHECKVERSION(); ImGui::CreateContext(); auto& io=ImGui::GetIO(); io.IniFilename=nullptr;
    unsigned char* pixels; int width,height; io.Fonts->GetTexDataAsRGBA32(&pixels,&width,&height);
    ViewState state; state.presentation = Presentation::focused; auto live=std::make_shared<SessionSnapshot>(); state.live=live;
    live->generation=4; live->data.connected=true; auto& data=live->data.i2c; data.available=true;
    frame(state);
    activate(state,ImGui::FindWindowByName("I2C test")->GetID("I2C rail"));
    check(state.commands.size()==1 && state.commands.back().operation==Command::Operation::i2c_gate && state.commands.back().enabled,
        "gate can be enabled before selecting any route");
    state.commands.clear(); state.i2c_scan_scope=2; frame(state);
    activate(state,button("Connect / Scan"));
    check(state.commands.size()==1 && state.commands.back().i2c_family==I2cFamily::ncp4206 && !state.commands.back().i2c_full_scan,
        "Connect preserves the requested family scope");
    state.commands.clear(); activate(state,button("Full scan"));
    check(state.commands.size()==1 && state.commands.back().i2c_full_scan,"Full scan is a distinct explicit command");
    data.gate=true; data.selected=I2cRoute{3,0x29}; data.selection_revision=9; data.family=I2cFamily::icx;
    data.controller.capable=true; data.controller.verified=true; data.controller.needs_verification=false;
    I2cField nv; nv.key="nvvdd"; nv.label="NVVDD request"; nv.unit="mV"; nv.value=950; nv.minimum=750; nv.maximum=1150; nv.step=5; nv.writable=true; nv.resettable=true; nv.reset_label="Auto";
    auto fb=nv; fb.key="fbvdd"; fb.label="FBVDD request"; fb.value=1300; fb.minimum=1250; fb.maximum=1450; fb.resettable=false;
    data.controller.fields={nv,fb}; data.captured_preset=true; data.pending_preset=true; data.preset_preview="NVVDD frequency: 600 kHz";
    state.commands.clear(); auto text=frame(state);
    check(text.find("Check iCX identity")!=std::string::npos && text.find("Read settings")!=std::string::npos && text.find(data.preset_preview)!=std::string::npos,
        "iCX identity/read actions and separate preset preview are visible");
    check(state.commands.empty(),"drawing controller fields and presets never probes or applies");
    activate(state,row_button("nvvdd","Apply"));
    check(state.commands.empty(),"iCX Apply requires an explicitly staged row rather than an initial slider value");
    state.i2c_field_drafts[0].second.value=975; state.i2c_field_drafts[0].second.dirty=true;
    activate(state,row_button("nvvdd","Apply"));
    check(state.commands.size()==1 && state.commands.back().i2c_field=="nvvdd" && state.commands.back().value==975,
        "NVVDD Apply emits only that row's staged request");
    if(!state.commands.empty()) bound(state.commands.back(),data,"field command binds route, family and selection revision");
    state.commands.clear(); data.controller.fields={fb}; frame(state);
    check(state.i2c_field_cache.size()==2 && state.i2c_field_drafts[0].second.value==975,
        "partial read retains omitted field and staged edit");
    data.controller.fields.clear(); data.controller.stale=true; frame(state);
    check(state.i2c_field_cache.size()==2 && state.i2c_field_drafts[0].second.value==975,
        "failed read retains rows and staged values");
    activate(state,button("Save current iCX preset"));
    check(state.i2c_save_profile_requested && state.commands.empty(),"Save requests a real file dialog without applying settings");
    activate(state,button("Load iCX preset"));
    check(state.i2c_load_profile_requested && state.commands.empty(),"Load requests a real file dialog without applying settings");
    activate(state,button("Restore captured iCX settings"));
    check(state.commands.size()==1 && state.commands.back().operation==Command::Operation::i2c_stage_captured,
        "Restore captured settings stages the connection capture");
    state.commands.clear(); activate(state,button("Apply iCX preset"));
    check(state.commands.size()==1 && state.commands.back().operation==Command::Operation::i2c_apply_profile,
        "preset Apply is a separate explicit action");
    state.commands.clear(); state.controls_unlocked=false; activate(state,button("Check iCX identity"));
    check(state.commands.size()==1 && state.commands.back().operation==Command::Operation::i2c_verify && !state.commands.back().enabled,
        "read-only iCX identity check never enables the write gate");
    state.commands.clear(); live->data.connected=false; data.available=false; data.controller.owned=true; frame(state);
    activate(state,button("Release / restore captured state"));
    check(state.commands.size()==1 && state.commands.back().operation==Command::Operation::i2c_release,
        "Release remains reachable when locked and disconnected");
    state.commands.clear(); data.controller.owned=false; data.available=true; live->data.connected=true;
    ++data.selection_revision; data.controller.stale=false; data.controller.fields={nv}; frame(state);
    check(state.i2c_field_cache.size()==1 && state.i2c_field_drafts.size()==1 && state.i2c_field_drafts[0].second.value==950 && !state.i2c_field_drafts[0].second.dirty,
        "new selection revision clears previous route's staged edits");
    check(state.commands.empty(),"selection observation does not emit a command");
    {   // XOC switched off under an edit: the slider follows the smaller range; a lower edit is never raised.
        auto offset=nv; offset.key="core"; offset.value=0; offset.minimum=-50; offset.maximum=800;
        data.family=I2cFamily::galax_hof; ++data.selection_revision; data.controller.fields={offset}; frame(state);
        auto& draft=state.i2c_field_drafts[0].second; draft.value=300; draft.dirty=true; frame(state);
        check(draft.value==300,"an edit inside the XOC range stays");
        data.controller.fields[0].maximum=100; frame(state);
        check(draft.value==100 && state.i2c_field_cache[0].maximum==100,"the smaller range lowers the edit");
        draft.value=-50; draft.dirty=true; data.controller.fields[0].minimum=0; frame(state);
        check(draft.value==-50 && state.commands.empty(),"no edit is raised and nothing is sent");
    }
    {   // The board maker preselects the scan; the user's choice stays until another card is shown.
        auto& id=live->data.identity; id.nvapi_ok=1; id.nvapi_devid=0x13c2; id.nvapi_subsys=0x11161b4c; state.i2c_scan_scope=0; frame(state);
        check(state.i2c_scan_scope==int(I2cFamily::galax_hof),"a Galax board preselects the HOF family");
        state.commands.clear(); activate(state,button("Connect / Scan"));
        check(state.commands.size()==1 && state.commands[0].i2c_family==I2cFamily::galax_hof && state.commands[0].i2c_scope_suggested,"the scan knows the family is a guess");
        state.commands.clear(); activate(state,button("IC to scan"));
        { const int index=2; const auto* popup=ImGui::GetCurrentContext()->OpenPopupStack.back().Window;
          activate(state,ImHashStr(i2c_family_names[2],0,ImHashData(&index,sizeof(index),popup->ID))); }
        frame(state); activate(state,button("Connect / Scan"));
        check(state.commands.size()==1 && state.commands[0].i2c_family==I2cFamily::ncp4206 && !state.commands[0].i2c_scope_suggested,"the user's choice replaces the guess");
        id.nvapi_subsys=0x00001043; frame(state); check(state.i2c_scan_scope==int(I2cFamily::asus_rog),"another card gets its own suggestion");
        id.nvapi_subsys=0x115110de; frame(state); check(state.i2c_scan_scope==0,"no known maker returns to the full scan");
        id.nvapi_ok=0; state.commands.clear();
    }
    state.controls_unlocked=true; data.family=I2cFamily::mp2888; ++data.selection_revision;
    data.control_profile="mp2888a-offset";
    data.control_profiles={{"mp2888a-offset","MP2888A (ASUS Turing)","",true,6.25,{}},
        {"mp2888a-pmbus","MP2888A (ASUS Ampere)","",true,6.25,{}}};
    data.controller.fields.clear(); frame(state); activate(state,button("Control recipe"));
    auto* context=ImGui::GetCurrentContext();
    check(!context->OpenPopupStack.empty(),"MP2888A exposes both selectable legacy recipes");
    if(!context->OpenPopupStack.empty() && context->OpenPopupStack.back().Window) {
        auto* popup=context->OpenPopupStack.back().Window;
        activate(state,popup->GetID("MP2888A (ASUS Ampere)"));
        check(state.commands.size()==1 && state.commands.back().operation==Command::Operation::i2c_recipe &&
            state.commands.back().i2c_recipe=="mp2888a-pmbus","choosing the Ampere recipe emits its recipe ID without selecting another route");
        if(!state.commands.empty()) bound(state.commands.back(),data,"recipe command binds route, family and revision");
    }
    state.commands.clear(); data.candidates={{{2,0x2a},0,"",uint32_t(I2cFamily::up9512r)}};
    frame(state); activate(state,button("##controller-candidate"));
    if(!context->OpenPopupStack.empty() && context->OpenPopupStack.back().Window) {
        auto* popup=context->OpenPopupStack.back().Window;
        activate(state,popup->GetID("1: uPI uP9512R - port 2, 0x2A (unverified candidate)"));
        check(state.commands.size()==1 && state.commands.back().operation==Command::Operation::i2c_select &&
            state.commands.back().i2c_family==I2cFamily::up9512r && state.commands.back().i2c_route
            && state.commands.back().i2c_route->port==2 && state.commands.back().i2c_route->addr7==0x2a,
            "candidate selection carries that candidate's family and route");
    } else check(false,"candidate list opens for explicit selection");
    state.commands.clear(); frame(state); activate(state,button("IC to scan"));
    text=frame(state);
    for(const auto* family : i2c_family_names) check(text.find(family)!=std::string::npos,"scan list contains every catalog family name");
    check(state.commands.empty(),"opening the family selector does not scan");
    // A board display is an explicit presentation choice, never a new DAC contract.
    if(!context->OpenPopupStack.empty() && context->OpenPopupStack.back().Window)
        { const int index=0; const auto* popup=context->OpenPopupStack.back().Window;
          activate(state,ImHashStr(i2c_family_names[0],0,ImHashData(&index,sizeof(index),popup->ID))); }
    data.family=I2cFamily::nct3933; ++data.selection_revision; data.controller.needs_verification=false;
    I2cField out; out.key="out1"; out.label="OUT1"; out.unit="\xc2\xb5" "A"; out.value=-20;
    out.minimum=-1270; out.maximum=1270; out.step=10; out.writable=true; out.resettable=true; out.reset_label="Zero";
    auto out2=out; out2.key="out2"; out2.label="OUT2"; out2.step=20; out2.minimum=-2540; out2.maximum=2540;
    auto out3=out; out3.key="out3"; out3.label="OUT3"; data.controller.fields={out,out2,out3};
    state.commands.clear(); text=frame(state);
    check(state.i2c_nct_mapping==0 && text.find("Raw outputs")!=std::string::npos && text.find("Memory offset")==std::string::npos,
        "an alternate controller starts with raw nominal currents");
    activate(state,button("Zero all outputs"));
    check(state.commands.size()==1 && state.commands.back().operation==Command::Operation::i2c_zero_nct_outputs,
        "NCT zero all queues one batch intent");
    if(!state.commands.empty()) bound(state.commands.back(),data,"zero-all intent binds controller route and revision");
    state.commands.clear(); data.controller.recovery=true; activate(state,button("Zero all outputs"));
    check(state.commands.empty(),"recovery blocks zero all"); data.controller.recovery=false;
    data.gate=false; activate(state,button("Zero all outputs"));
    check(state.commands.empty(),"I2C gate blocks zero all"); data.gate=true;
    activate(state,button("Output mapping"));
    if(!context->OpenPopupStack.empty() && context->OpenPopupStack.back().Window)
        { const int index=1; const auto* popup=context->OpenPopupStack.back().Window;
          activate(state,ImHashStr("GPU / memory / PEX-PLL (mV)",0,ImHashData(&index,sizeof(index),popup->ID))); }
    text=frame(state);
    check(state.i2c_nct_mapping==1 && text.find("GPU offset (OUT3)")!=std::string::npos &&
        text.find("Memory offset (OUT1)")!=std::string::npos && text.find("PEX-PLL offset (OUT2)")!=std::string::npos &&
        text.find("132.00 mV")!=std::string::npos && text.find("Step 132 mV")!=std::string::npos,
        "explicit board mapping uses the documented sign/gain and the adapter's live 20 uA step");
    check(state.commands.empty(),"changing output units never reads or writes the bus");
    for(auto& field:data.controller.fields) field.value=0;
    text=frame(state);
    check(text.find("0.00 mV")!=std::string::npos && text.find("-0.00")==std::string::npos,"an output at zero has no sign in mV");
    for(auto& field:data.controller.fields) field.value=-20;
    text=frame(state);
    activate(state,row_button("out2","##number"));
    io.AddInputCharactersUTF8("264"); frame(state);
    io.AddKeyEvent(ImGuiKey_Enter,true); frame(state); io.AddKeyEvent(ImGuiKey_Enter,false); frame(state);
    activate(state,row_button("out2","Apply"));
    check(state.commands.size()==1 && state.commands.back().i2c_field=="out2" && std::abs(state.commands.back().value+40)<1e-8,
        "typing a mapped 264 mV request converts back to -40 nominal uA for the selected output");
    {   // The row keeps an unanswered request, then follows the register again once it reads back.
        auto& fields=data.controller.fields; const auto entry=[&]()->const ControlDraft& { for (const auto& e : state.i2c_field_drafts) if (e.first=="out2") return e.second; std::abort(); };
        frame(state); check(entry().dirty,"an unanswered request stays an edit");
        fields[1].value=-40; frame(state); fields[1].value=0; frame(state);
        check(!entry().dirty && entry().value==0,"a zero after an applied request reaches the row");
        activate(state,row_button("out2","##number")); io.AddInputCharactersUTF8("264"); frame(state);
        io.AddKeyEvent(ImGuiKey_Enter,true); frame(state); io.AddKeyEvent(ImGuiKey_Enter,false); frame(state);
        check(entry().dirty,"typing starts an edit"); activate(state,button("Zero all outputs")); frame(state);
        check(!entry().dirty && entry().value==0,"Zero all outputs drops typed offsets");
        fields[1].value=-20; frame(state);
    }
    state.commands.clear(); data.gate=false; frame(state);
    const auto table_id=ImHashStr("i2c-knobs",0,button(""));
    auto* table=ImGui::TableFindByID(table_id);
    check(table!=nullptr,"knob table provides its actual item geometry");
    if(table) {
        const ImVec2 point(table->Columns[4].WorkMinX+12,table->RowPosY1+ImGui::GetFrameHeight()*0.5f);
        io.AddMousePosEvent(point.x,point.y); frame(state);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left,true); frame(state);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left,false); frame(state);
        check(state.commands.empty() && state.i2c_gate_flash_until>ImGui::GetTime(),
            "clicking a grey gated Apply flashes the checkbox without issuing a command");
        const auto deadline=state.i2c_gate_flash_until;
        for(int n=0;n<60;++n) frame(state);
        check(ImGui::GetTime()>deadline && state.i2c_gate_flash_until==deadline,
            "gate flash expires after a finite interval without background work");
    }
    data.controller.fields.clear(); data.controller.stale=true; frame(state);
    activate(state,button("Output mapping"));
    check(context->OpenPopupStack.empty() && state.i2c_nct_mapping==1,"a failed read preserves mapped units and cannot relabel stale input");
    ++data.selection_revision; data.controller.fields={out,out2,out3}; data.controller.stale=false; frame(state);
    check(state.i2c_nct_mapping==0,"a new controller selection returns to raw current without applying or persisting the mapping");
    // On Auto the slider covers the whole range but starts at the GPU's own limit, also after a lower fixed value.
    I2cField core; core.key="core"; core.label="Core voltage (NVVDD)"; core.unit="mV"; core.minimum=800; core.maximum=1312.5; core.step=12.5; core.start=1212.5; core.writable=core.resettable=true;
    data.family=I2cFamily::galax_hof; ++data.selection_revision; state.i2c_field_drafts.clear(); data.controller.fields={core}; frame(state);
    const auto staged=[&]{ for (const auto& entry : state.i2c_field_drafts) if (entry.first=="core") return entry.second.value; return 0.0; };
    check(staged()==1212.5,"Auto starts at the most the GPU may ask for");
    data.controller.fields[0].value=800; data.controller.fields[0].start.reset(); frame(state); const double fixed=staged();
    data.controller.fields={core}; frame(state); check(fixed==800 && staged()==1212.5,"giving the rail back does not leave the low value staged");
    // Zero and Release drop a value that was staged but never reached the card.
    I2cField offset; offset.key="memory"; offset.label="Memory offset (FBVDD)"; offset.unit="mV"; offset.reset_label="Zero"; offset.minimum=0; offset.maximum=100; offset.step=10; offset.value=30; offset.writable=offset.resettable=true;
    data.family=I2cFamily::asus_rog; ++data.selection_revision; data.gate=true; data.controller.recovery=false; data.controller.owned=true; state.i2c_field_drafts.clear(); data.controller.fields={offset}; frame(state);
    for (const auto& press : {row_button("memory","Zero"),button("Release / restore captured state")}) {
        auto& draft=state.i2c_field_drafts[0].second; draft.value=40; draft.dirty=true; frame(state); check(draft.dirty,"a staged value stays");
        state.commands.clear(); activate(state,press); check(state.commands.size()==1,"the button sends its request");
        data.controller.fields[0].value=0; frame(state);
        check(!state.i2c_field_drafts[0].second.dirty && state.i2c_field_drafts[0].second.value==0,"the slider follows the card after Zero or Release"); data.controller.fields[0].value=30; frame(state);
    }
    data.controller.owned=false;
    // Live voltages: a tile per measured rail with its lowest and highest value, for the selected controller only.
    data.family=I2cFamily::galax_hof; ++data.selection_revision; data.gate=true; data.controller.recovery=false; data.controller.readings.clear();
    I2cField ovp; ovp.key="ovp"; ovp.label="Over-voltage protection (OVP)"; ovp.value=1; ovp.minimum=0; ovp.maximum=1; ovp.choices={{"Off",0},{"On",1}}; ovp.writable=true;
    data.controller.fields={ovp}; data.controller.live={{"core","Core (NVVDD)",1208.008,0.488,false},{"memory","Memory (FBVDD)",1562.5,15.625,false}};
    data.live_sequence=1; text=frame(state);
    check(text.find("1208.0 mV")!=std::string::npos && text.find("1562 mV")!=std::string::npos && text.find("On")!=std::string::npos && text.find("1.00")==std::string::npos,
        "measured voltages and named settings are shown");
    data.controller.live[0].mv=874; data.live_sequence=2; frame(state); frame(state);
    data.controller.live[1].stale=true; data.controller.live[1].mv=900; data.live_sequence=3; frame(state);
    check(state.i2c_live_history.size()==2 && std::abs(state.i2c_live_history[0].low-874)<0.1f && std::abs(state.i2c_live_history[0].high-1208.008)<0.1f &&
        state.i2c_live_history[0].recent.size()==3 && state.i2c_live_history[1].recent.size()==2 && state.i2c_live_history[1].low>1500,"each new reading counts once and a missed one does not");
    set_ui_language(Language::portuguese); const auto translated=frame(state); set_ui_language(Language::english);
    check(translated.find("m\xC3\xADn. 874   m\xC3\xA1x. 1208")!=std::string::npos,"the lowest and highest values are translated");
    { // another card counts its selections from the start as well
        auto other=std::make_shared<SessionSnapshot>(*state.live); ++other->generation; const auto kept=state.live; state.live=other; frame(state);
        check(state.i2c_live_history.size()==1 && state.i2c_live_history[0].recent.size()==1,"another card starts its own lowest and highest values"); state.live=kept; frame(state);
    }
    check(text.find("measured by the board, once a second")!=std::string::npos,"live voltages name their source");
    { // nothing is measured while Monitoring is off
        auto paused=std::make_shared<SessionSnapshot>(*state.live); paused->paused=true; const auto kept=state.live; state.live=paused; const auto off=frame(state);
        check(off.find("measured by the board")==std::string::npos && off.find("Monitoring is off")!=std::string::npos,"voltages are not called live while Monitoring is off"); state.live=kept; frame(state);
    }
    data.controller.live[1].mv.reset(); data.controller.live[1].note="Register 0x9C holds 0x00, not a valid voltage"; ++data.selection_revision; data.live_sequence=4;
    frame(state); text=frame(state); check(text.find("Memory (FBVDD)")!=std::string::npos && text.find("0x9C holds 0x00")!=std::string::npos,"a rail without a voltage keeps its tile and says why");
    ++data.selection_revision; data.controller.live.clear(); frame(state); text=frame(state);
    check(text.find("Live voltages")==std::string::npos,"a controller without measurements shows no tiles");
    {   // Auto connect asks once per opened card, and again when it is ticked again.
        data=I2cViewData{}; data.available=true; state.commands.clear(); state.preview=false;
        auto& id=live->data.identity; id.nvapi_ok=1; id.nvapi_devid=0x13c2; id.nvapi_subsys=0x11161b4c;
        const auto asks=[&]{ request_i2c_auto_connect(state); return state.i2c_auto_command.has_value(); };
        frame(state); check(!asks(),"Auto connect is off by default");
        activate(state,button("Auto connect"));
        check(state.appearance.i2c_auto_connect && state.appearance.changed && state.commands.empty(),"ticking it saves the choice");
        check(asks() && state.i2c_auto_command->operation==Command::Operation::i2c_scan && state.i2c_auto_command->i2c_auto_connect
            && state.i2c_auto_command->i2c_family==I2cFamily::galax_hof && !state.i2c_auto_command->i2c_full_scan,"it looks for the board maker's controller");
        live->busy=true; check(!asks(),"it waits for a running action"); live->busy=false;
        state.i2c_auto_generation=live->generation; check(!asks(),"one try per opened card");
        ++live->generation; check(asks(),"another card or a reconnect gets its own try");
        data.selected=I2cRoute{1,0x2c}; check(!asks(),"a connected controller is left alone"); data.selected.reset();
        state.i2c_auto_generation=live->generation; frame(state); activate(state,button("Auto connect")); check(!asks(),"unticked, it does nothing");
        activate(state,button("Auto connect")); check(asks(),"ticked again, it tries again");
    }
    for (const auto family : {I2cFamily::up9512r,I2cFamily::ncp4206,I2cFamily::mp2888}) { // Back to automatic needs no Verify where the driver asks for none.
        data=I2cViewData{}; data.available=data.gate=true; data.selected=I2cRoute{2,0x25}; data.family=family; data.selection_revision=100+unsigned(family);
        data.controller.readable=data.controller.capable=true; data.controller.needs_verification=true; state.controls_unlocked=true;
        I2cField f; f.key="offset"; f.label="Offset"; f.unit="mV"; f.value=30; f.minimum=0; f.maximum=50; f.step=10; f.resettable=true; f.reset_label="Zero"; f.writable=family==I2cFamily::up9512r;
        data.controller.fields={f}; frame(state); state.commands.clear(); activate(state,row_button("offset","Zero"));
        const bool sent=state.commands.size()==1 && state.commands[0].operation==Command::Operation::i2c_reset;
        check(sent==(family!=I2cFamily::mp2888),"Reset works before Verify where the driver allows it");
        state.commands.clear(); activate(state,row_button("offset","Apply")); check(state.commands.empty(),"Apply still waits for Verify");
    }
    {   // A coarser step below zero: the row shows what the chip gets.
        I2cField f; f.minimum=-100; f.maximum=100; f.step=10; f.step_below=50;
        for (const auto& [chosen,taken] : {std::pair{-30.0,-50.0},{-10.0,0.0},{-90.0,-100.0},{33.0,30.0}}) { double value=chosen; snap_i2c_value(value,f); check(value==taken,"below zero a row moves in the chip's own steps"); }
    }
    for (const auto look : {Presentation::focused,Presentation::classic}) { // A manual mode from an earlier session can be ended, also with unreadable limits.
        data=I2cViewData{}; data.available=data.gate=true; data.selected=I2cRoute{3,0x20}; data.family=I2cFamily::mp2888; data.control_profile="mp2888a-pmbus"; data.selection_revision=look==Presentation::classic?202:201;
        data.status.readable=data.status.enabled=true; state.presentation=look; text=frame(state); state.commands.clear();
        check(text.find("not from this session")!=std::string::npos,"a leftover manual mode is explained");
        data.status.owned=true; text=frame(state); check(text.find("not from this session")==std::string::npos,"Druta's own request is not called a leftover");
    }
    ImGui::DestroyContext(); std::printf("I2C catalog view: %d failures\n",failures); return failures?1:0;
}
