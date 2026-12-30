/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "timing_profile.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <regex>
#include <set>
#include <stdexcept>

namespace druta::ui {
namespace {
[[noreturn]] void fail(const char* reason) { throw std::runtime_error(reason); }
void keys(const ProfileJson& obj,std::initializer_list<const char*> fields) {
    if (!obj.is_object() || obj.size()!=fields.size()) fail("Invalid timing profile fields");
    for (const char* field:fields) if (!obj.contains(field)) fail("Missing timing profile field");
}
int64_t integer(const ProfileJson& j) {
    if (j.is_number_unsigned()) { const auto x=j.get<uint64_t>(); if(x>INT64_MAX) fail("Timing integer out of range"); return static_cast<int64_t>(x); }
    if (!j.is_number_integer()) fail("Timing value must be an integer"); return j.get<int64_t>();
}
uint32_t unsigned_value(const ProfileJson& j) {
    const auto x=integer(j); if(x<0 || x>UINT32_MAX)fail("Timing integer out of range"); return static_cast<uint32_t>(x);
}
std::string string_value(const ProfileJson& j) {
    if(!j.is_string())fail("Timing profile string required"); auto s=j.get<std::string>(); if(s.empty() || s.find('\0')!=std::string::npos)fail("Empty or invalid timing profile string"); return s;
}
template<size_t N> std::string id_string(const char (&value)[N]) {
    const auto end=std::find(value,value+N,'\0'); if(end==value || end==value+N)fail("GPU identity unavailable"); return std::string(value,end);
}
bool same_slot(const std::string& a,const std::string& b) {
    static const std::regex re("^([0-9A-Fa-f]{4}|[0-9A-Fa-f]{8}):([0-9A-Fa-f]{2}):([0-9A-Fa-f]{2})\\.([0-7])$");
    std::smatch x,y; if(!std::regex_match(a,x,re)||!std::regex_match(b,y,re))return false;
    for(size_t i=1;i<5;++i) if(std::stoul(x[i],nullptr,16)!=std::stoul(y[i],nullptr,16))return false; return true;
}
void validate_snapshot(const dc_gpu_identity& id,const TimingSnapshot& s) {
    const auto slot=id_string(id.slot); (void)id_string(id.uuid);
    if ((!id.nvapi_ok && !id.nvml_ok) || id.pairing_error[0] || !same_slot(slot,s.slot)) fail("The card for these timings could not be identified");
    if(!s.ok) fail(s.message.empty()?"The timings could not be read":s.message.c_str());
    if(!s.top_band || !s.memory_clock_stable || !s.memory_before_mhz || !s.pstate_before || !s.pstate_after) fail("The card must be at P0 for its timings to be saved or loaded");
    if(s.codename.empty()) fail("The chip of this card could not be identified");
    std::set<std::string> names, regs; std::set<uint32_t> offsets;
    for(const auto& w:s.broadcast) if(w.name.empty() || w.offset%4 || !regs.insert(w.name).second || !offsets.insert(w.offset).second)
        fail("Ambiguous timing register geometry");
    for(const auto& f:s.fields) {
        if(f.name.empty() || f.reg.empty() || !names.insert(f.name).second || f.hi>=32 || f.lo>f.hi) fail("Ambiguous timing field geometry");
        if(f.maximum!=(uint64_t{1} << (f.hi-f.lo+1))-1)fail("Invalid timing field width");
    }
}
struct Binding { const TimingField* field; const TimingWord* word; };
Binding bind(const TimingSnapshot& s,const TimingProfileRequest& r) {
    const auto* f=timing_field(s,r.field);
    if(!f || f->structural) fail((r.field+" is not a timing of this card").c_str());
    if(r.value>f->maximum) fail((r.field+" must be 0 to "+std::to_string(f->maximum)).c_str());
    for(const auto& other:s.fields) if(&other!=f && other.reg==f->reg && other.lo<=f->hi && f->lo<=other.hi)
        fail("Timing field overlaps another field");
    const auto w=std::find_if(s.broadcast.begin(),s.broadcast.end(),[&](const auto& x){return x.name==f->reg;});
    if(w==s.broadcast.end())fail("Timing register unavailable");
    return {f,&*w};
}
ProfileJson band(const TimingSnapshot& s) {
    // Cards before Pascal may not report a memory offset.
    return {{"memory_mhz",*s.memory_before_mhz},{"pstate_before",*s.pstate_before},{"pstate_after",*s.pstate_after},
        {"memory_offset",s.offset_before?ProfileJson(*s.offset_before):ProfileJson()}};
}
// The clock a profile was saved at. A value either side does not know is no difference.
void require_band(const TimingSnapshot& s,const ProfileJson* memory,const ProfileJson* pstate,const ProfileJson* offset) {
    // Reported clocks may wander by a rounding step, as in TimingsService.
    if(memory && !memory->is_null()) { const int64_t saved=unsigned_value(*memory),now=*s.memory_before_mhz; if(saved-now>5 || now-saved>5)fail("Timing profile memory clock changed"); }
    if(pstate && !pstate->is_null() && unsigned_value(*pstate)!=*s.pstate_before)fail("Timing profile P-state changed");
    if(offset && !offset->is_null() && s.offset_before && integer(*offset)!=*s.offset_before)fail("Timing profile memory offset changed");
}
const ProfileJson* member(const ProfileJson& j,const char* key) { return j.contains(key)?&j[key]:nullptr; }
}
ProfileJson capture_timing_profile(const dc_gpu_identity& id,const TimingSnapshot& snapshot,const std::vector<TimingProfileRequest>& requests) {
    validate_snapshot(id,snapshot); if(requests.empty())fail("Timing profile requires at least one field");
    std::set<std::string> seen; ProfileJson fields=ProfileJson::array();
    for(const auto& r:requests) {
        if(!seen.insert(r.field).second)fail("Duplicate timing field"); const auto b=bind(snapshot,r);
        fields.push_back({{"field",r.field},{"value",r.value},{"register",b.field->reg},{"offset",b.word->offset},
            {"lo",b.field->lo},{"hi",b.field->hi},{"maximum",b.field->maximum}});
    }
    return {{"format","druta-native-timing"},{"version",1},{"target",{{"uuid",id_string(id.uuid)},{"slot",id_string(id.slot)}}},
        {"codename",snapshot.codename},{"band",band(snapshot)},{"fields",std::move(fields)}};
}
static std::vector<TimingProfileRequest> validate_native_timing_profile(const ProfileJson& p,const dc_gpu_identity& id,const TimingSnapshot& s) {
    validate_snapshot(id,s); keys(p,{"format","version","target","codename","band","fields"});
    if(string_value(p["format"])!="druta-native-timing" || integer(p["version"])!=1)fail("Unsupported timing profile format");
    const auto& target=p["target"]; keys(target,{"uuid","slot"});
    if(string_value(target["uuid"])!=id_string(id.uuid) || !same_slot(string_value(target["slot"]),id_string(id.slot)) ||
       string_value(p["codename"])!=s.codename) fail("Timing profile target or layout changed");
    const auto& b=p["band"]; keys(b,{"memory_mhz","pstate_before","pstate_after","memory_offset"});
    require_band(s,&b["memory_mhz"],&b["pstate_before"],&b["memory_offset"]);
    const auto& fields=p["fields"]; if(!fields.is_array() || fields.empty() || fields.size()>s.fields.size())fail("Invalid timing profile field list");
    std::set<std::string> seen; std::vector<TimingProfileRequest> result; result.reserve(fields.size());
    for(const auto& item:fields) {
        keys(item,{"field","value","register","offset","lo","hi","maximum"});
        TimingProfileRequest request{string_value(item["field"]),unsigned_value(item["value"])};
        if(!seen.insert(request.field).second)fail("Duplicate timing field"); const auto binding=bind(s,request);
        if(string_value(item["register"])!=binding.field->reg || unsigned_value(item["offset"])!=binding.word->offset ||
           unsigned_value(item["lo"])!=binding.field->lo || unsigned_value(item["hi"])!=binding.field->hi ||
           unsigned_value(item["maximum"])!=binding.field->maximum) fail("Timing field geometry changed");
        result.push_back(std::move(request));
    }
    return result;
}
bool is_legacy_timing_profile(const ProfileJson& p){
 auto only=[](const ProfileJson& value,std::initializer_list<const char*> allowed){
  if(!value.is_object())return false;for(auto it=value.begin();it!=value.end();++it)
   if(std::find(allowed.begin(),allowed.end(),it.key())==allowed.end())return false;return true;
 };
 // Only released format markers and informational metadata are recognized.
 // A scope or additional tuning field must never be silently discarded.
 if(!only(p,{"fields","_format","schema","version","name","description","applies_to","slot","uuid","codename","pci_id","target","capture"}) ||
    !p.contains("fields") || !p["fields"].is_object())return false;
 if(p.contains("target")&&!only(p["target"],{"slot","uuid","codename","pci_id"}))return false;
 if(p.contains("capture")){
  const auto& c=p["capture"];if(!only(c,{"source","gpu","band","pending_modifications","slot","uuid","codename","pci_id"}))return false;
  if(c.contains("gpu")&&!only(c["gpu"],{"slot","uuid","codename","pci_id","boot0","chipset","aperture"}))return false;
  if(c.contains("band")&&!only(c["band"],{"memory_mhz_reported","performance_band","pstate","matched_memory_state_mhz","memory_offset"}))return false;
 }
 if(p.contains("_format")){
  if(!p["_format"].is_string()||p["_format"]!="nvtune-profile-1")return false;
  if(p.contains("schema")&&(!p["schema"].is_string()||p["schema"]!="nvtune-profile-1"))return false;
  return true;
 }
 if(p.contains("schema"))return p["schema"].is_string()&&p["schema"]=="druta.timing-profile";
 // A version marker without a schema is not a plain fields exchange.
 return !p.contains("version");
}
ProfileJson normalize_timing_profile(const ProfileJson& p,const dc_gpu_identity& id,const TimingSnapshot& s){
 if(p.is_object()&&p.contains("format")&&p["format"]=="druta-native-timing"){(void)validate_native_timing_profile(p,id,s);return p;}
 validate_snapshot(id,s);if(!is_legacy_timing_profile(p))fail("Unsupported timing profile or raw/partition snapshot");
 const bool upstream=p.contains("_format");
 if(upstream){if(!p.contains("name"))fail("nvtune profile name required");(void)string_value(p["name"]);if(!p.contains("slot"))fail("nvtune profile slot required");}
 if(p.contains("schema")){
  const auto schema=string_value(p["schema"]);if((upstream&&schema!="nvtune-profile-1")||(!upstream&&schema!="druta.timing-profile"))fail("Conflicting timing profile schema");
  if(!p.contains("version")||integer(p["version"])!=1||!p.contains("capture")||!p["capture"].is_object())fail("Invalid Python timing profile metadata");}
 auto identity_fields=[&](const ProfileJson& o){if(!o.is_object())fail("Invalid timing target metadata");
  if(o.contains("slot")&&!same_slot(string_value(o["slot"]),id_string(id.slot)))fail("Timing profile slot changed");
  if(o.contains("uuid")&&string_value(o["uuid"])!=id_string(id.uuid))fail("Timing profile GPU UUID changed");
  if(o.contains("codename")&&string_value(o["codename"])!=s.codename)fail("Timing profile layout changed");
  if(o.contains("pci_id")&&!o["pci_id"].is_null()){const auto value=string_value(o["pci_id"]);static const std::regex re("^[1][0][dD][eE]:([0-9a-fA-F]{4})$");std::smatch m;
    if(!std::regex_match(value,m,re)||!id.nvapi_selected||!id.nvapi_devid||std::stoul(m[1],nullptr,16)!=id.nvapi_devid)fail("Timing profile PCI identity unavailable or changed");}
 };
 identity_fields(p);if(p.contains("target"))identity_fields(p["target"]);
 if(p.contains("capture")){const auto& c=p["capture"];if(!c.is_object())fail("Invalid timing capture metadata");identity_fields(c);if(c.contains("gpu"))identity_fields(c["gpu"]);
  if(c.contains("band")){const auto& b=c["band"];if(!b.is_object())fail("Invalid timing band metadata");
   if(b.contains("performance_band")&&(!b["performance_band"].is_boolean()||!b["performance_band"].get<bool>()))fail("Saved timing capture was not in a verified performance band");
   require_band(s,member(b,"memory_mhz_reported"),member(b,"pstate"),member(b,"memory_offset"));
  }
 }
 const auto& values=p["fields"];if(values.empty()||values.size()>s.fields.size())fail("Invalid timing profile field list");
 std::vector<TimingRequest> requests;
 for(auto it=values.begin();it!=values.end();++it){const auto name=it.key();if(name.empty())fail("Empty timing field name");
  if(upstream&&std::any_of(name.begin(),name.end(),[](unsigned char c){return std::islower(c)!=0;}))fail("nvtune profile fields must be uppercase");
  TimingRequest request{name,unsigned_value(it.value())};(void)bind(s,request);requests.push_back(std::move(request));
 }
 return capture_timing_profile(id,s,requests);
}
std::vector<TimingProfileRequest> validate_timing_profile(const ProfileJson& profile,const dc_gpu_identity& id,const TimingSnapshot& s){
 return validate_native_timing_profile(normalize_timing_profile(profile,id,s),id,s);
}
ProfileJson capture_timing_editor_profile(const dc_gpu_identity& id,const TimingSnapshot& s,const std::vector<TimingRequest>& staged){
    validate_snapshot(id,s);std::vector<TimingRequest> values;
    for(const auto& f:s.fields)if(!f.structural)if(const auto value=timing_value(s,f.name))values.push_back({f.name,*value});
    std::set<std::string> seen;for(const auto& request:staged){
        if(!seen.insert(request.field).second)fail("Duplicate staged timing field");
        (void)bind(s,request);const auto found=std::find_if(values.begin(),values.end(),[&](const auto& r){return r.field==request.field;});
        if(found==values.end())fail("Staged field has no qualified captured value");found->value=request.value;
    }
    std::sort(values.begin(),values.end(),[](const auto& a,const auto& b){return a.field<b.field;});
    return capture_timing_profile(id,s,values);
}
std::optional<uint32_t> timing_profile_memory(const ProfileJson& p){
    const auto of=[](const ProfileJson& o,const char* key)->std::optional<uint32_t>{
        if(!o.is_object()||!o.contains("band")||!o["band"].is_object())return {};
        const auto* clock=member(o["band"],key);
        if(!clock||!clock->is_number_integer()||*clock<0||*clock>UINT32_MAX)return {};
        return clock->get<uint32_t>();};
    if(!p.is_object())return {};
    if(const auto native=of(p,"memory_mhz"))return native;
    return p.contains("capture")?of(p["capture"],"memory_mhz_reported"):std::nullopt;
}
std::vector<TimingRequest> timing_profile_values(const ProfileJson& p,const TimingSnapshot& s){
    if(!s.ok)fail("The timings of this card have not been read yet");
    const bool native=p.is_object()&&p.contains("format")&&p["format"]=="druta-native-timing";
    if(!native&&!is_legacy_timing_profile(p))fail("This file is not a timing profile");
    const auto same_chip=[&](const ProfileJson& o){
        if(o.is_object()&&o.contains("codename")&&string_value(o["codename"])!=s.codename)
            fail(("These timings were saved on a "+string_value(o["codename"])+" card; this one is a "+s.codename).c_str());};
    same_chip(p);if(p.contains("target"))same_chip(p["target"]);
    if(p.contains("capture")){same_chip(p["capture"]);if(p["capture"].is_object()&&p["capture"].contains("gpu"))same_chip(p["capture"]["gpu"]);}
    std::vector<TimingRequest> values;std::set<std::string> seen;
    const auto add=[&](const std::string& name,const ProfileJson& value){
        if(!seen.insert(name).second)fail("Duplicate timing field");
        // nvtune files list the internal fields as well; those stay as the card has them.
        if(const auto* field=timing_field(s,name);field&&field->structural)return;
        TimingRequest request{name,unsigned_value(value)};(void)bind(s,request);values.push_back(std::move(request));};
    if(native){
        if(!p.contains("fields")||!p["fields"].is_array())fail("Invalid timing profile field list");
        for(const auto& item:p["fields"]){
            if(!item.is_object()||!item.contains("field")||!item.contains("value"))fail("Invalid timing profile fields");
            add(string_value(item["field"]),item["value"]);}
    }else for(auto it=p["fields"].begin();it!=p["fields"].end();++it)add(it.key(),it.value());
    if(values.empty())fail("This timing profile is empty");
    return values;
}
}
