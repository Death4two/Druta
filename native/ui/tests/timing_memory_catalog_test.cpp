// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
// The core client with timing registers held in memory. It never loads a driver or opens a GPU.
#define main established_core_fixture_entry
#include "core_client_test.cpp"
#undef main
#include "profile_catalog.h"
#include "timing_profile.h"
#include "timing_model.h"
#include "timing_fixture.h"
#include <string>
namespace {
TimingFixture card;
std::string event_text;
bool bad_band=false,corrupt_timing=false,change_card=false,fail_memory=false,ignore_memory=false;
bool race_memory=false,race_domain=false,boost_changes_memory=false;
int reads_after_commit=0;
uint32_t rc(){return card.word("CONFIG0")&255u;}
void set_rc(uint32_t value){card.set("CONFIG0",(card.word("CONFIG0")&~255u)|value);}
void event(char value){event_text+=value;}
std::string events(){return event_text;}
void clear_events(){event_text.clear();}
void reset(){current=40;domain_raw[2]=0;mode=0;writes=advanced_writes=0;changed_id=false;layout_version=4;advanced_refuse=false;xoc_flag=1;range_fail=advanced_fail_reads=0;boost_value=10;
    bad_band=corrupt_timing=change_card=fail_memory=ignore_memory=race_memory=race_domain=boost_changes_memory=false;reads_after_commit=0;event_text.clear();card={};card.words={{"CONFIG0",0xA5A50014}};card.after_write=[]{event('T');};}
dc_status DC_CALL tm_telemetry(dc_gpu*,dc_telemetry* out){out->present=DC_T_MEM|DC_T_MEM_OFF|DC_T_PSTATE;out->mem=bad_band?405u:static_cast<uint32_t>(7000+current/2+domain_raw[2]/1000);out->mem_off=current;out->pstate=bad_band?8u:0u;return DC_OK;}
dc_status DC_CALL tm_caps(dc_gpu*,dc_capabilities* out){out->mem_clock_count=1;out->mem_clocks[0]=7000;return DC_OK;}
dc_status DC_CALL tm_range(dc_gpu* gpu,uint32_t type,dc_offset_range* out){if(type==2&&race_memory&&!card.writes.empty()&&++reads_after_commit==2){current=120;race_memory=false;}return range(gpu,type,out);}
dc_status DC_CALL tm_domains(dc_gpu* gpu,dc_clkdom_requests* out){if(race_domain&&!card.writes.empty()&&++reads_after_commit==2){domain_raw[2]=20000;race_domain=false;}return dom_read(gpu,out);}
void after_memory(){if(corrupt_timing)set_rc(77);if(change_card)card.boot0=0x134000A1;}
dc_status DC_CALL tm_memory(dc_gpu*,uint32_t type,double value,int32_t preserve,dc_outcome* out){CHECK(type==2&&preserve==1);++writes;event('M');if(!ignore_memory)current=static_cast<int>(value*2);out->ok=!fail_memory;after_memory();return DC_OK;}
dc_status DC_CALL tm_domain(dc_gpu*,int64_t which,double value,dc_outcome* out){CHECK(which==2);++advanced_writes;event('D');if(!ignore_memory)domain_raw[2]=static_cast<int>(value*1000);out->ok=!fail_memory;after_memory();return DC_OK;}
dc_status DC_CALL tm_boost(dc_gpu* gpu,int64_t value,dc_outcome* out){const auto status=boost_set(gpu,value,out);if(boost_changes_memory)current=120;return status;}
CoreApi test_api(){auto a=api();a.lock=lock_gpu;a.unlock=unlock_gpu;a.telemetry=tm_telemetry;a.capabilities=tm_caps;a.range=tm_range;a.set_offset=tm_memory;a.boost_set=tm_boost;
    a.clkdom_ok=dom_ok;a.clkdom_layout=dom_layout;a.clkdom_domains=dom_list;a.clkdom_controls=dom_controls;a.clkdom_offered=dom_offered;a.clkdom_requests=tm_domains;a.clkdom_set=tm_domain;a.clkdom_flags=flags_get;with_effect_fixture(a);a.telemetry=tm_telemetry;a.timing_device=[](const dc_gpu_identity&){return card.device();};return a;}
Command catalog(const ProfileJson& document,bool preview=false){Command c;c.operation=preview?Command::Operation::preflight_catalog_profile:Command::Operation::apply_catalog_profile;c.catalog_profile=std::make_shared<const ProfileJson>(document);return c;}
ProfileJson memory_document(bool additional,int value){ProfileJson p={{"format","druta-native-daily"},{"version",additional?2:1},{"target",{{"uuid","GPU-A"},{"slot","0000:02:00.0"}}},{"controls",ProfileJson::object()}};
    if(additional)p["advanced"]=ProfileJson::array({{{"kind","clock_domain"},{"domain",2},{"value",value},{"unit","kHz"}}});
    else p["controls"]["memory"]={{"value",value},{"unit","MHz eff"},{"scale",2}};return p;}
std::unique_ptr<IBackend> client(){auto b=create_core_backend_for_test(test_api());std::string why;CHECK(b->open("0000:02:00.0",why));confirm_offset(*b,2);clear_events();Command c;c.operation=Command::Operation::timings_read;const auto read=b->execute(c);if(!read.ok)std::fprintf(stderr,"read: %s\n",read.message.c_str());CHECK(read.ok);return b;}
ProfileJson timing_document(IBackend& b,bool legacy=false){if(legacy)return {{"fields",{{"RC",25}}}};const auto data=b.read(false);CHECK(data.timings&&data.timings->snapshot.ok);dc_gpu_identity id{};id.size=sizeof(id);identity(handle,&id);return capture_timing_profile(id,data.timings->snapshot,{{"RC",25}});}
Command undo(){Command c;c.operation=Command::Operation::undo;return c;}
void result_ok(const ActionResult& r,const char* label){if(!r.ok)std::fprintf(stderr,"%s: %s\n",label,r.message.c_str());CHECK(r.ok);}
Command timing_command(Command::Operation op,uint32_t value=0){Command c;c.operation=op;
    auto staged=std::make_shared<TimingEditorRequest>();staged->fields={{"RC",value}};c.timing_editor=staged;return c;}
ActionResult edit(IBackend& b,uint32_t value){return b.execute(timing_command(Command::Operation::timings_apply,value));}
const TimingViewData& shown(IBackend& b){static LiveData data;data=b.read(false);CHECK(data.timings);return *data.timings;}
void timing_undo_cases(){using O=Command::Operation;
    const auto undo_ready=[](IBackend& b){return shown(b).undo_available;};
    // Several edits, one Undo back to the first original, also after the memory offset moved.
    {reset();auto b=client();result_ok(edit(*b,25),"first edit");result_ok(edit(*b,30),"second edit");CHECK(events()=="TT"&&rc()==30);
        current=120;result_ok(b->execute(timing_command(O::timings_undo)),"Undo of all edits");CHECK(card.word("CONFIG0")==0xA5A50014&&!undo_ready(*b));CHECK(!b->execute(timing_command(O::timings_undo)).ok);b->close();}
    // Restore stock works with an Undo waiting and replaces it.
    {reset();auto b=client();result_ok(edit(*b,25),"edit");result_ok(edit(*b,30),"next edit");current=120;
        result_ok(b->execute(timing_command(O::timings_restore_initial)),"Restore stock");CHECK(card.word("CONFIG0")==0xA5A50014&&undo_ready(*b));
        result_ok(b->execute(timing_command(O::timings_undo)),"Undo of the restore");CHECK(rc()==30&&!undo_ready(*b));b->close();}
    // An edit that never starts leaves the earlier Undo alone.
    {reset();auto b=client();result_ok(edit(*b,25),"edit");clear_events();
        const auto refused=edit(*b,256);CHECK(!refused.ok&&!refused.may_have_changed&&events().empty()&&undo_ready(*b));
        bad_band=true;CHECK(!edit(*b,14).ok&&events().empty()&&undo_ready(*b));bad_band=false;
        result_ok(b->execute(timing_command(O::timings_undo)),"Undo of the edit");CHECK(events()=="T"&&card.word("CONFIG0")==0xA5A50014);b->close();}
    // A write the card ignored says so and offers no false success.
    {reset();auto b=client();card.ignore_writes=true;const auto r=edit(*b,25);CHECK(!r.ok&&r.may_have_changed&&r.message.find("ignored")!=std::string::npos&&rc()==20);card.ignore_writes=false;b->close();}
    // A profile loads while an Undo waits. Either Undo then still works.
    for(bool page_first:{false,true}){reset();auto b=client();auto t=timing_document(*b);t["fields"][0]["value"]=40;result_ok(edit(*b,25),"edit before a profile");result_ok(b->execute(catalog(t)),"profile load over an edit");CHECK(rc()==40&&undo_ready(*b));
        if(page_first){result_ok(b->execute(timing_command(O::timings_undo)),"page Undo first");CHECK(rc()==20);result_ok(b->execute(undo()),"profile Undo second");CHECK(rc()==25);}
        else{result_ok(b->execute(undo()),"profile Undo first");CHECK(rc()==25);result_ok(b->execute(timing_command(O::timings_undo)),"page Undo second");CHECK(rc()==20);}b->close();}
}
void timing_page_cases(){using O=Command::Operation;
    // The page follows the card: another program's change, a P-state change, a failed read.
    {reset();auto b=client();CHECK(shown(*b).snapshot.top_band&&timing_value(shown(*b).snapshot,"RC")==20u);
        set_rc(33);CHECK(timing_value(shown(*b).snapshot,"RC")==33u);
        bad_band=true;CHECK(!shown(*b).snapshot.top_band&&shown(*b).snapshot.ok);bad_band=false;CHECK(shown(*b).snapshot.top_band);
        card.read_error="gone for a moment";CHECK(shown(*b).snapshot.ok&&shown(*b).read_error=="gone for a moment"&&timing_value(shown(*b).snapshot,"RC")==33u);
        card.read_error.clear();CHECK(shown(*b).read_error.empty()&&shown(*b).initial.size()>1&&shown(*b).initial[0].value==20);
        CHECK(events().empty());b->close();}
    // The card reaches P0 in the middle of a read: the next one counts, although nothing differs from the page.
    {reset();auto b=client();auto keep=timing_command(O::timings_keep);keep.enabled=true;result_ok(b->execute(keep),"keep on");result_ok(edit(*b,25),"edit");
        bad_band=true;set_rc(20);CHECK(!shown(*b).snapshot.top_band);
        int reads=0;set_rc(21);card.before_read=[&]{if(++reads==2){bad_band=false;set_rc(20);}};CHECK(!shown(*b).snapshot.top_band&&reads>=2);card.before_read={};
        const auto after=shown(*b);CHECK(after.snapshot.top_band&&rc()==25);b->close();}
    // Keep applying writes the user's own values again, only at P0, and only after an Apply.
    {reset();auto b=client();auto keep=timing_command(O::timings_keep);keep.enabled=true;result_ok(b->execute(keep),"keep on");
        set_rc(21);(void)shown(*b);CHECK(events().empty());set_rc(20);
        result_ok(edit(*b,25),"edit");CHECK(events()=="T");set_rc(20);bad_band=true;(void)shown(*b);CHECK(events()=="T"&&rc()==20);
        bad_band=false;CHECK(timing_value(shown(*b).snapshot,"RC")==25u&&events()=="TT"&&shown(*b).message_ok);
        // The page Undo still knows the first original.
        result_ok(b->execute(timing_command(O::timings_undo)),"Undo after a reapply");CHECK(rc()==20);(void)shown(*b);CHECK(rc()==20&&events()=="TTT");
        // Three failures in a row turn it off instead of fighting the card.
        result_ok(edit(*b,26),"edit again");clear_events();card.ignore_writes=true;set_rc(20);
        for(int i=0;i<5;++i)(void)shown(*b);CHECK(events()=="TTT"&&!shown(*b).keep_applying&&!shown(*b).message_ok);b->close();}
    // Reset controls ends it too.
    {reset();auto b=client();auto keep=timing_command(O::timings_keep);keep.enabled=true;result_ok(b->execute(keep),"keep on");result_ok(edit(*b,25),"edit");
        Command c;c.operation=O::reset_controls;(void)b->execute(c);CHECK(!shown(*b).keep_applying);b->close();}
    // Without a driver the page says why, and Start is passed on with its file.
    {reset();auto a=test_api();std::wstring started=L"-";bool running=false;
        a.timing_driver_info=[&]{return running?TimingDriverInfo{TimingDriverStatus::ready,{}}:TimingDriverInfo{TimingDriverStatus::stopped,"not running"};};
        a.timing_driver_start=[&](const std::wstring& file){started=file;running=true;card.read_error.clear();return TimingDriverStart{true,"started"};};
        card.read_error="no driver";auto b=create_core_backend_for_test(a);std::string why;CHECK(b->open("0000:02:00.0",why));
        CHECK(!shown(*b).snapshot.ok&&shown(*b).driver.status==TimingDriverStatus::stopped&&shown(*b).driver.message=="not running"&&started==L"-");
        Command c;c.operation=O::timings_start_driver;c.timing_driver_path=L"C:\\x\\nvtunedrv.sys";result_ok(b->execute(c),"start");
        CHECK(started==L"C:\\x\\nvtunedrv.sys"&&shown(*b).snapshot.ok&&shown(*b).driver.status==TimingDriverStatus::ready);b->close();}
    // A card without a register device: the page says so, and no request reaches it.
    {reset();auto a=test_api();a.timing_device=[](const dc_gpu_identity&){return std::unique_ptr<TimingDevice>{};};
        a.timing_driver_start=[](const std::wstring&){return TimingDriverStart{true,"started"};};
        auto b=create_core_backend_for_test(a);std::string why;CHECK(b->open("0000:02:00.0",why)&&!shown(*b).available&&!shown(*b).read_error.empty());
        for(const auto o:{O::timings_start_driver,O::timings_read,O::timings_undo,O::timings_restore_initial,O::timings_keep})(void)b->execute(timing_command(o));
        CHECK(!edit(*b,25).ok&&!shown(*b).available&&events().empty());b->close();}
    // Volta and newer: values, and no write.
    {reset();card.boot0=0x162000A1;auto b=client();CHECK(!shown(*b).snapshot.writable&&timing_value(shown(*b).snapshot,"RC")==20u);
        const auto r=edit(*b,25);CHECK(!r.ok&&!r.may_have_changed&&events().empty());b->close();}
}
void run_cases(){
    for(bool additional:{false,true})for(bool reverse:{false,true})for(bool legacy:{false,true}){reset();auto b=client();auto t=timing_document(*b,legacy),m=memory_document(additional,additional?10000:80);
        auto combined=compose_profiles(reverse?std::vector<ProfileComponent>{{"Memory",m},{"Timing",t}}:std::vector<ProfileComponent>{{"Timing",t},{"Memory",m}});
        result_ok(b->execute(catalog(combined,true)),"whole preview");CHECK(events().empty());result_ok(b->execute(catalog(combined)),"mixed Apply");CHECK(events()==(additional?"TD":"TM")&&rc()==25);
        result_ok(b->execute(undo()),"memory-first Undo");CHECK(events()==(additional?"TDDT":"TMMT")&&current==40&&domain_raw[2]==0&&card.word("CONFIG0")==0xA5A50014&&!b->read(false).undo_available);b->close();}
    for(bool additional:{false,true}){reset();auto b=client();const auto t=timing_document(*b);const auto combined=compose_profiles({{"Memory",memory_document(additional,additional?10000:80)},{"Timing",t}});
        fail_memory=true;const auto failed=b->execute(catalog(combined));CHECK(!failed.ok&&failed.may_have_changed&&events()==(additional?"TD":"TM")&&b->read(false).undo_available);fail_memory=false;result_ok(b->execute(undo()),"possibly-dispatched memory recovery");CHECK(current==40&&domain_raw[2]==0&&card.word("CONFIG0")==0xA5A50014);
        result_ok(b->execute(catalog(combined)),"second mixed Apply");clear_events();ignore_memory=true;CHECK(!b->execute(undo()).ok&&events()==(additional?"D":"M")&&rc()==25&&b->read(false).undo_available);ignore_memory=false;result_ok(b->execute(undo()),"retry preserves timing receipt");CHECK(events()==(additional?"DDT":"MMT")&&card.word("CONFIG0")==0xA5A50014);
        result_ok(b->execute(catalog(combined)),"foreign request fixture");clear_events();if(additional)domain_raw[2]=20000;else current=120;CHECK(!b->execute(undo()).ok&&events().empty()&&b->read(false).undo_available);
        if(additional)domain_raw[2]=10000;else current=80;result_ok(b->execute(undo()),"foreign request resolved");b->close();}
    {reset();auto b=client();auto memory=memory_document(true,10000);memory["controls"]["memory"]={{"value",80},{"unit","MHz eff"},{"scale",2}};
        const auto p=compose_profiles({{"Both memory APIs",memory},{"Timing",timing_document(*b)}});result_ok(b->execute(catalog(p,true)),"same-document memory preview");CHECK(events().empty());
        result_ok(b->execute(catalog(p)),"same-document memory Apply");CHECK(events()=="TMD"&&current==80&&domain_raw[2]==10000);clear_events();
        result_ok(b->execute(undo()),"same-document memory-first Undo");const auto restored=events();CHECK(restored.size()==3&&restored.back()=='T'&&restored.find('M')<2&&restored.find('D')<2&&current==40&&domain_raw[2]==0&&card.word("CONFIG0")==0xA5A50014&&!b->read(false).undo_available);b->close();}
    {reset();auto b=client();auto t=timing_document(*b);t["band"]["memory_offset"]=42;const auto p=compose_profiles({{"Memory",memory_document(false,80)},{"Wrong band",t}});CHECK(!b->execute(catalog(p)).ok&&events().empty());
        t=timing_document(*b);t["fields"][0]["value"]=256;bool rejected=false;try{(void)compose_profiles({{"Timing",t},{"Memory",memory_document(false,80)}});}catch(const std::exception&){rejected=true;}CHECK(rejected&&events().empty());b->close();}
    for(bool additional:{false,true}){reset();auto b=client();const auto p=compose_profiles({{"Timing",timing_document(*b)},{"Memory",memory_document(additional,additional?10000:80)}});
        race_memory=!additional;race_domain=additional;const auto r=b->execute(catalog(p));CHECK(!r.ok&&r.may_have_changed&&events()=="T"&&b->read(false).undo_available);CHECK(additional?domain_raw[2]==20000:current==120);
        current=40;domain_raw[2]=0;result_ok(b->execute(undo()),"whole-preflight memory baseline retained");CHECK(events()=="TT");b->close();}
    {reset();auto b=client();const auto p=compose_profiles({{"Timing",timing_document(*b)},{"Memory no-op",memory_document(false,40)}});result_ok(b->execute(catalog(p)),"selected memory no-op");CHECK(events()=="T");result_ok(b->execute(undo()),"no-op memory Undo");CHECK(events()=="TT");b->close();}
    {reset();auto b=client();auto boost=memory_document(false,40);boost["controls"]={{"boost",{{"value",30},{"unit","%"}}}};
        const auto p=compose_profiles({{"Timing",timing_document(*b)},{"Memory no-op",memory_document(false,40)},{"Boost",boost}});boost_changes_memory=true;const auto r=b->execute(catalog(p));CHECK(!r.ok&&r.may_have_changed&&current==120&&events().empty());boost_changes_memory=false;current=40;result_ok(b->execute(undo()),"selected no-op interference recovery");b->close();}
    {reset();auto b=client();const auto p=compose_profiles({{"Timing",timing_document(*b)},{"Memory",memory_document(false,80)}});corrupt_timing=true;CHECK(!b->execute(catalog(p)).ok&&b->read(false).undo_available);corrupt_timing=false;clear_events();CHECK(!b->execute(undo()).ok&&current==40&&rc()==77&&events()=="M");
        CHECK(!b->execute(undo()).ok&&events()=="M");set_rc(25);result_ok(b->execute(undo()),"completed memory does not replay during timing retry");CHECK(events()=="MT");b->close();}
    {reset();auto b=client();const auto p=compose_profiles({{"Timing",timing_document(*b)},{"Memory",memory_document(false,80)}});change_card=true;CHECK(!b->execute(catalog(p)).ok&&b->read(false).undo_available);change_card=false;
        CHECK(!b->execute(undo()).ok&&current==40);card.boot0=0x132000A1;result_ok(b->execute(undo()),"the original card answers again");b->close();}
}
}
int main(){run_cases();timing_undo_cases();timing_page_cases();std::printf("Timing/memory catalog: %d checks, %d failures\n",checks,failures);return failures?1:0;}
