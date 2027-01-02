// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#define main established_composed_catalog_fixture_entry
#include "core_client_test.cpp"
#undef main
#include "python_full_profile.h"
#include "profile_catalog.h"
#include <map>
#include <thread>
#include <chrono>
namespace {
std::map<uint32_t,uint32_t> nct_regs;int nct_writes=0,nct_fail=0;bool nct_fail_after=false;
dc_status DC_CALL paired_identity(const dc_gpu* gpu,dc_gpu_identity* out){const auto r=identity(gpu,out);out->nvapi_ok=out->nvapi_selected=1;out->nvapi_handle=77;out->nvapi_devid=0x1234;out->nvapi_subsys=0x5566;return r;}
dc_status DC_CALL nct_read(dc_gpu*,uint32_t port,uint32_t addr,uint32_t reg,uint32_t width,uint32_t* out,dc_error*){if(port!=1||addr!=0x15||width!=1||!nct_regs.count(reg))return DC_E_UNAVAILABLE;*out=nct_regs[reg];return DC_OK;}
dc_status DC_CALL nct_block(dc_gpu* gpu,uint32_t port,uint32_t addr,uint32_t reg,uint8_t* out,uint32_t count,dc_error* error){uint32_t value=0;if(count!=1||nct_read(gpu,port,addr,reg,1,&value,error)!=DC_OK)return DC_E_UNAVAILABLE;*out=static_cast<uint8_t>(value);return DC_OK;}
dc_status DC_CALL nct_write(dc_gpu*,uint32_t family,uint32_t port,uint32_t addr,uint32_t reg,const uint8_t* data,uint32_t size,dc_error*){CHECK(family==static_cast<uint32_t>(I2cFamily::nct3933)&&port==1&&addr==0x15&&reg>=1&&reg<=3&&size==1);++nct_writes;if(nct_fail==int(reg)){nct_fail=0;if(nct_fail_after)nct_regs[reg]=*data;return DC_E_FAILED;}nct_regs[reg]=*data;return DC_OK;}
ProfileJson source(){return {{"schema",2},{"device",{{"uuid","GPU-A"},{"slot","0000:02:00.0"}}},{"incomplete",ProfileJson::array()},{"mem_off_units",80},{"mem_off_true_mhz",40},{"mem_off_scale",2},{"i2c",{{"profile","NCT3933U - three current offsets"},{"sha256","34cd0411ab79509259c3675d28213d87cb9ad3f4d8ad14a69dd5103f9683d90e"},{"port",1},{"addr7",21},{"rail","OUT1/OUT2/OUT3"},{"format","i2c.current_dac_control"},{"display_name","NCT3933U - three current offsets"},{"current_dac_control",{{"outputs",ProfileJson::array({128,5,0})},{"configuration",0}}}}}};}
Command profile(const ProfileJson& doc,bool preflight=false){Command c;c.operation=preflight?Command::Operation::preflight_catalog_profile:Command::Operation::apply_catalog_profile;c.catalog_profile=std::make_shared<const ProfileJson>(doc);return c;}
std::vector<std::string> order;bool disturb_noop=false,disturb_memory=false;
dc_status DC_CALL ordered_nct(dc_gpu* gpu,uint32_t family,uint32_t port,uint32_t addr,uint32_t reg,const uint8_t* data,uint32_t count,dc_error* error){order.push_back("i2c");const auto result=nct_write(gpu,family,port,addr,reg,data,count,error);if(disturb_memory){current=42;disturb_memory=false;}return result;}
dc_status DC_CALL ordered_rail(dc_gpu* gpu,double value,int64_t domain,int64_t rail,dc_outcome* out){order.push_back("rail");return rail_set(gpu,value,domain,rail,out);}
dc_status DC_CALL ordered_memory(dc_gpu* gpu,uint32_t type,double value,int32_t preserve,dc_outcome* out){order.push_back("memory");const auto status=setter(gpu,type,value,preserve,out);if(disturb_noop)nct_regs[3]=9;return status;}
#if defined(_MSC_VER)
__declspec(noinline)
#endif
void run_composed(){
 nct_regs={{0x5d,0x39},{0x5e,0x33},{5,0},{1,0},{2,2},{3,0}};nct_writes=writes=0;current=40;mode=0;auto a=api();a.identity=paired_identity;a.lock=lock_gpu;a.unlock=unlock_gpu;a.set_offset=ordered_memory;a.telemetry=memory_telemetry;a.clkdom_ok=dom_ok;a.clkdom_layout=dom_layout;a.clkdom_domains=dom_list;a.clkdom_controls=dom_controls;a.clkdom_offered=dom_offered;a.clkdom_requests=dom_read;a.clkdom_set=dom_set;a.rail_cap=rail_cap;a.rail_read=rail_read;a.rail_set=ordered_rail;a.msvdd_reset=rail_reset;a.clkdom_flags=flags_get;a.clkdom_flags_set=flags_set;a.i2c.identity=paired_identity;a.i2c.lock=lock_gpu;a.i2c.unlock=unlock_gpu;a.i2c.read=nct_read;a.i2c.read_bytes=nct_block;a.i2c.controller_write=ordered_nct;
 a.tuning.clock_status=freq_status;a.frequency.lock=lock_gpu;a.frequency.unlock=unlock_gpu;a.frequency.identity=paired_identity;a.frequency.architecture=freq_arch;a.frequency.export_address=freq_export;a.frequency.lockable_clocks=freq_table;a.frequency.clock_status=freq_status;a.frequency.clocks_lock=freq_set;a.frequency.last_lock=freq_last;a.frequency.clocks_reset=freq_reset;
 auto client=create_core_backend_for_test(a);std::string error;CHECK(client->open("0000:02:00.0",error));auto doc=source();auto i2c=select_python_full_profile(doc,{"i2c:controller"});auto mem=select_python_full_profile(doc,{"clock:memory"});auto combined=compose_profiles({{"I2C",i2c},{"Memory",mem}});Command undo;undo.operation=Command::Operation::undo;
 CHECK(!client->execute(profile(combined)).ok&&nct_writes==0&&writes==0);Command select;select.operation=Command::Operation::i2c_select;select.i2c_family=I2cFamily::nct3933;select.i2c_route=I2cRoute{1,0x15};CHECK(client->execute(select).ok);Command gate;gate.operation=Command::Operation::i2c_gate;gate.enabled=true;CHECK(client->execute(gate).ok);Command verify;verify.operation=Command::Operation::i2c_verify;CHECK(client->execute(verify).ok);
 for(int flip=0;flip<2;++flip){combined=flip?compose_profiles({{"Memory",mem},{"I2C",i2c}}):compose_profiles({{"I2C",i2c},{"Memory",mem}});order.clear();CHECK(client->execute(profile(combined)).ok&&current==80&&nct_regs[1]==128&&nct_regs[2]==5);CHECK(order.size()==3&&order[0]=="i2c"&&order[1]=="i2c"&&order[2]=="memory");order.clear();CHECK(client->execute(undo).ok&&current==40&&nct_regs[1]==0&&nct_regs[2]==2);CHECK(order.size()==3&&order[0]=="i2c"&&order[1]=="i2c"&&order[2]=="memory");}
 order.clear();disturb_memory=true;const auto frozen_writes=writes;auto frozen=client->execute(profile(combined));CHECK(!frozen.ok&&frozen.may_have_changed&&current==42&&writes==frozen_writes&&client->read(false).undo_available);CHECK(client->execute(undo).ok&&nct_regs[1]==0&&nct_regs[2]==2&&current==42);current=40;
 ProfileJson daily={{"format","druta-native-daily"},{"version",2},{"target",{{"uuid","GPU-A"},{"slot","0000:02:00.0"}}},{"controls",{{"memory",{{"value",80},{"unit","MHz eff"},{"scale",2}}}}},{"advanced",ProfileJson::array({{{"kind","nvvdd"},{"domain",0},{"value",12500},{"unit","uV"}}})}};
 auto split=compose_profiles({{"Daily mixed",daily},{"I2C",i2c}});order.clear();CHECK(client->execute(profile(split)).ok&&rail_raw[0]==12500&&current==80);CHECK(order.size()==4&&order[0]=="rail"&&order[1]=="i2c"&&order[2]=="i2c"&&order[3]=="memory");CHECK(client->execute(undo).ok&&rail_raw[0]==0&&current==40);
 auto malformed=doc;malformed["i2c"]["current_dac_control"]["outputs"][0]=256;ProfileJson broken={{"format","druta-python-full-tune-selection"},{"version",1},{"source",malformed},{"targets",ProfileJson::array({"clock:memory"})}};const auto mw=writes,iw=nct_writes;CHECK(!client->execute(profile(broken)).ok&&writes==mw&&nct_writes==iw);
 nct_fail=2;nct_fail_after=true;auto failed=client->execute(profile(combined));CHECK(!failed.ok&&failed.may_have_changed&&client->read(false).undo_available&&current==40);CHECK(client->execute(undo).ok&&current==40&&nct_regs[1]==0&&nct_regs[2]==2);
 CHECK(client->execute(profile(combined)).ok);Command manual;manual.operation=Command::Operation::apply;manual.control=ControlId::memory;manual.value=10;const auto manual_before=writes;CHECK(client->execute(manual).ok&&writes>manual_before&&current==20&&nct_regs[1]==128);CHECK(client->execute(undo).ok&&current==80&&nct_regs[1]==128);
 // Neither does a frequency lock put the controller back.
 Command lock;lock.operation=Command::Operation::frequency_lock_apply;lock.frequency_min_mhz=600;lock.frequency_max_mhz=900;const auto kept=nct_writes;CHECK(client->execute(lock).ok&&freq_locked&&nct_writes==kept&&nct_regs[1]==128);
 lock.operation=Command::Operation::frequency_lock_release;CHECK(client->execute(lock).ok&&!freq_locked&&nct_regs[1]==128);nct_regs[1]=7;const auto before=writes;CHECK(!client->execute(undo).ok&&writes==before&&client->read(false).undo_available);nct_regs[1]=128;
 mode=2;CHECK(!client->execute(undo).ok&&nct_regs[1]==0&&nct_regs[2]==2&&client->read(false).undo_available);const auto after_controller=nct_writes;mode=0;nct_regs[1]=7;const auto before_retry=writes;CHECK(!client->execute(undo).ok&&writes==before_retry&&nct_writes==after_controller&&client->read(false).undo_available);nct_regs[1]=0;CHECK(client->execute(undo).ok&&current==40&&nct_writes==after_controller);
 auto noopdoc=doc;noopdoc["i2c"]["current_dac_control"]["outputs"]=ProfileJson::array({0,2,0});auto noop_i2c=select_python_full_profile(noopdoc,{"i2c:controller"});auto noops=compose_profiles({{"Memory",mem},{"I2C",noop_i2c}});disturb_noop=true;CHECK(!client->execute(profile(noops)).ok&&client->read(false).undo_available);disturb_noop=false;nct_regs[3]=0;CHECK(client->execute(undo).ok&&current==40);
 client->close();
}
}
// The XOC box changes the ranges of a connected controller at once, in both directions, without a write.
std::map<uint32_t,uint8_t> hof_regs;int hof_reads=0;
dc_status DC_CALL hof_identity(const dc_gpu* gpu,dc_gpu_identity* out){const auto r=paired_identity(gpu,out);out->nvapi_devid=0x13c2;out->nvapi_subsys=0xa0161b4c;return r;}
dc_status DC_CALL hof_read(dc_gpu*,uint32_t port,uint32_t addr,uint32_t reg,uint8_t* out,uint32_t count,dc_error*){++hof_reads;if(port!=1||addr!=8||count!=1||!hof_regs.count(reg))return DC_E_UNAVAILABLE;*out=hof_regs[reg];return DC_OK;}
dc_status DC_CALL hof_write(dc_gpu*,uint32_t,uint32_t,uint32_t,uint32_t reg,const uint8_t* data,uint32_t,dc_error*){++nct_writes;hof_regs[reg]=*data;return DC_OK;}
dc_status DC_CALL hof_arch(dc_gpu*,uint32_t* out){*out=3;return DC_OK;}
void run_xoc_ranges(){
 hof_regs={{0x7a,0},{0x6f,7},{0x9a,7},{0x9b,0}};nct_writes=0;auto a=api();a.identity=hof_identity;a.lock=lock_gpu;a.unlock=unlock_gpu;a.clkdom_flags=flags_get;a.clkdom_flags_set=flags_set;
 a.i2c={};a.i2c.identity=hof_identity;a.i2c.lock=lock_gpu;a.i2c.unlock=unlock_gpu;a.i2c.read=nct_read;a.i2c.read_bytes=hof_read;a.i2c.controller_write=hof_write;a.i2c.flags=flags_get;a.i2c.architecture=hof_arch;a.i2c.sleep=[](unsigned){};
 auto client=create_core_backend_for_test(a);std::string error;CHECK(client->open("0000:02:00.0",error));
 const auto top=[&]{const auto state=client->i2c_state();for(const auto& f:state->controller.fields)if(f.key=="memory"&&f.maximum)return *f.maximum;return -1.0;};
 Command mode;mode.operation=Command::Operation::set_xoc;mode.enabled=true;hof_reads=0;CHECK(client->execute(mode).ok&&hof_reads==0); // nothing selected: the bus stays quiet
 mode.enabled=false;CHECK(client->execute(mode).ok);
 Command select;select.operation=Command::Operation::i2c_select;select.i2c_family=I2cFamily::galax_hof;select.i2c_route=I2cRoute{1,8};CHECK(client->execute(select).ok&&top()==100);
 mode.enabled=true;CHECK(client->execute(mode).ok&&top()==400);
 mode.enabled=false;CHECK(client->execute(mode).ok&&top()==100&&client->read(false).i2c.controller.fields.size()==6&&nct_writes==0);
 // The measured voltages follow on ordinary polls while the I2C rail is on, and the bus stays quiet while it is off.
 const auto core=[&](const LiveData& data){const auto& live=data.i2c.controller.live;return live.empty()?-1.0:live[0].mv.value_or(-1);};
 Command gate;gate.operation=Command::Operation::i2c_gate;gate.enabled=true;std::this_thread::sleep_for(std::chrono::milliseconds(950));
 hof_regs[0x9a]=8;hof_reads=0;const auto off=client->read(false);CHECK(hof_reads==0&&core(off)==875);
 CHECK(client->execute(gate).ok);const auto on=client->read(false);CHECK(core(on)==1000&&on.i2c.live_sequence>off.i2c.live_sequence&&nct_writes==0);
 hof_reads=0;CHECK(core(client->read(false))==1000&&hof_reads==0); // at most once a second
 client->close();
}
// The I2C voltage of a saved full tune: up before the clocks, down after them, and back the other way round.
dc_status DC_CALL hof_ordered(dc_gpu*,uint32_t,uint32_t,uint32_t,uint32_t reg,const uint8_t* data,uint32_t,dc_error*){++nct_writes;if(order.empty()||order.back()!="i2c")order.push_back("i2c");hof_regs[reg]=*data;const unsigned raw=hof_regs[0x7a]?unsigned(hof_regs[0x7a]*25.6):2150;hof_regs[0x9a]=uint8_t(raw>>8);hof_regs[0x9b]=uint8_t(raw);return DC_OK;}
dc_status DC_CALL hof1080_identity(const dc_gpu* gpu,dc_gpu_identity* out){const auto r=hof_identity(gpu,out);out->nvapi_devid=0x1b80;out->nvapi_subsys=0x119e1b4c;return r;}
dc_status DC_CALL pascal_arch(dc_gpu*,uint32_t* out){*out=4;return DC_OK;}
void run_board_voltage(){
 using Order=std::vector<std::string>;
 hof_regs={{0x7a,0},{0x6f,8},{0x9a,8},{0x9b,102},{0x9c,87}};nct_writes=writes=0;current=40;::mode=0;auto a=api();a.identity=hof1080_identity;a.lock=lock_gpu;a.unlock=unlock_gpu;a.set_offset=ordered_memory;a.telemetry=memory_telemetry;a.clkdom_flags=flags_get;a.clkdom_flags_set=flags_set;
 a.i2c={};a.i2c.identity=hof1080_identity;a.i2c.lock=lock_gpu;a.i2c.unlock=unlock_gpu;a.i2c.read=nct_read;a.i2c.read_bytes=hof_read;a.i2c.controller_write=hof_ordered;a.i2c.flags=flags_get;a.i2c.architecture=pascal_arch;a.i2c.sleep=[](unsigned){};
 a.reset_all=[](dc_gpu*,dc_cl_confirm_fn,void*,dc_cl_policy_inputs_fn,void*,dc_reset_statics_fn,void*,int32_t,dc_reset_step*,uint32_t,uint32_t* count,dc_rails_setter_writes*,dc_error*)->dc_status{order.push_back("reset");current=40;*count=0;return DC_OK;};
 std::string error;const auto open=[&]{auto c=create_core_backend_for_test(a);CHECK(c->open("0000:02:00.0",error));return c;};
 const auto gate=[](IBackend& c,bool on){Command g;g.operation=Command::Operation::i2c_gate;g.enabled=on;return c.execute(g).ok;};
 const auto tune=[](ProfileJson core,int memory,ProfileJson board_memory=nullptr){auto doc=source();doc["mem_off_units"]=memory;doc["mem_off_true_mhz"]=memory/2;
  doc["i2c"]={{"profile","Galax HOF"},{"port",1},{"addr7",8},{"rail","Board voltages"},{"format","i2c.board_voltage"},{"display_name","Galax HOF"},{"control",{{"kind","board-voltage-v1"},{"layout","galax-hof"},{"values",{{"core",core},{"memory",board_memory}}}}}};return doc;};
 const auto load=[](IBackend& c,const ProfileJson& doc){order.clear();const auto r=c.execute(profile(doc));if(!r.ok)std::fprintf(stderr,"load: %s\n",r.message.c_str());return r;};
 Command undo;undo.operation=Command::Operation::undo;const auto high=tune(1200,80),low=tune(1100,60),stock=tune(nullptr,40);
 {
  auto client=open();
  // I2C off: a profile with a voltage says what it needs and writes nothing; one without loads as before.
  const auto off=client->execute(profile(high));CHECK(!off.ok&&off.message.find("Turn on XOC + Rail + I2C")!=std::string::npos&&nct_writes==0&&writes==0);
  CHECK(load(*client,tune(nullptr,60)).ok&&current==60&&nct_writes==0&&client->execute(undo).ok&&current==40);
  // With I2C on the saved controller is found by itself.
  CHECK(gate(*client,true)&&client->execute(profile(high,true)).ok&&nct_writes==0);
  CHECK(load(*client,high).ok&&order==Order({"i2c","memory"})&&hof_regs[0x7a]==96&&current==80);
  // From one profile to the next and back, each time in the safe order.
  CHECK(load(*client,low).ok&&order==Order({"memory","i2c"})&&hof_regs[0x7a]==88&&current==60);
  CHECK(load(*client,high).ok&&order==Order({"i2c","memory"})&&hof_regs[0x7a]==96&&current==80);
  order.clear();CHECK(client->execute(undo).ok&&order==Order({"memory","i2c"})&&hof_regs[0x7a]==88&&current==60);
  order.clear();CHECK(client->execute(undo).ok&&order==Order({"i2c","memory"})&&hof_regs[0x7a]==96&&current==80);
  // The slider stays usable, and a stock profile gives the rail back after the clocks.
  Command slider;slider.operation=Command::Operation::i2c_apply;slider.i2c_field="core";slider.value=1150;CHECK(client->execute(slider).ok&&hof_regs[0x7a]==92);
  CHECK(load(*client,stock).ok&&order==Order({"memory","i2c"})&&hof_regs[0x7a]==0&&current==40);
  // One voltage up and the other down: around the clocks.
  CHECK(load(*client,tune(1200,40)).ok&&load(*client,tune(1100,80,30)).ok&&order==Order({"i2c","memory","i2c"})&&hof_regs[0x7a]==88&&hof_regs[0x6f]>8&&current==80);
  order.clear();CHECK(client->execute(undo).ok&&order==Order({"i2c","memory","i2c"})&&hof_regs[0x7a]==96&&hof_regs[0x6f]==8&&current==40);
  // A clock that fails keeps the voltage it was raised for, until Undo.
  ::mode=2;const auto failed=client->execute(profile(high));::mode=0;CHECK(!failed.ok&&hof_regs[0x7a]==96);
  // Release first, Undo afterwards: only the clocks are left to restore.
  Command release;release.operation=Command::Operation::i2c_release;CHECK(client->execute(release).ok&&hof_regs[0x7a]==0);
  CHECK(client->execute(undo).ok&&hof_regs[0x7a]==0);
  // Reset controls: the voltage follows the clocks down, a voltage found on connecting goes as well, and closing brings none back.
  Command reset;reset.operation=Command::Operation::reset_controls;
  CHECK(load(*client,high).ok);order.clear();auto all=client->execute(reset);CHECK(all.ok&&order==Order({"reset","i2c"})&&hof_regs[0x7a]==0&&hof_regs[0x6f]==8);
  CHECK(!all.steps.empty()&&all.steps.back().name=="I2C voltages"&&all.steps.back().ok);
  hof_regs[0x7a]=92;order.clear();CHECK(client->execute(reset).ok&&order==Order({"reset","i2c"})&&hof_regs[0x7a]==0);
  hof_regs[0x7a]=92;CHECK(gate(*client,false));all=client->execute(reset);CHECK(!all.ok&&all.message.find("Turn on XOC + Rail + I2C")!=std::string::npos&&hof_regs[0x7a]==92);
  CHECK(gate(*client,true)&&client->execute(reset).ok&&hof_regs[0x7a]==0);current=40;
  const auto range=client->execute(profile(tune(1300,80)));CHECK(!range.ok&&range.message.find("needs XOC")!=std::string::npos&&hof_regs[0x7a]==0);
  client->close();
 }
}
int main(){run_composed();run_xoc_ranges();run_board_voltage();std::printf("Composed I2C catalog: %d checks, %d failures\n",checks,failures);return failures?1:0;}
