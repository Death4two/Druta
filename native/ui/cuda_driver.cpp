// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuda_driver.h"
#include <type_traits>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
namespace druta::ui {
bool complete_cuda_driver(const CudaDriverApi& a){return a.init&&a.device_by_bus&&a.device_bus&&a.ctx_create&&a.ctx_destroy&&a.ctx_sync&&a.mem_info&&a.mem_alloc&&a.mem_free&&a.copy;}
CudaDriverLibrary::~CudaDriverLibrary(){
#ifdef _WIN32
 if(module_)FreeLibrary(static_cast<HMODULE>(module_));
#endif
}
bool CudaDriverLibrary::open(CudaDriverApi& api,std::string& error){api={};
#ifdef _WIN32
 if(!module_){wchar_t path[MAX_PATH]{};const auto n=GetSystemDirectoryW(path,MAX_PATH);if(!n||n>=MAX_PATH-12){error="CUDA system-directory path unavailable";return false;}std::wstring full(path,n);full+=L"\\nvcuda.dll";module_=LoadLibraryW(full.c_str());}
 if(!module_){error="CUDA driver DLL unavailable";return false;}
 const auto get=[&](auto& fn,const char* name){fn=reinterpret_cast<std::remove_reference_t<decltype(fn)>>(GetProcAddress(static_cast<HMODULE>(module_),name));if(!fn)error=std::string("CUDA driver export unavailable: ")+name;return fn!=nullptr;};
 return get(api.init,"cuInit")&&get(api.device_by_bus,"cuDeviceGetByPCIBusId")&&get(api.device_bus,"cuDeviceGetPCIBusId")&&get(api.ctx_create,"cuCtxCreate_v2")&&get(api.ctx_destroy,"cuCtxDestroy_v2")&&get(api.ctx_sync,"cuCtxSynchronize")&&get(api.mem_info,"cuMemGetInfo_v2")&&get(api.mem_alloc,"cuMemAlloc_v2")&&get(api.mem_free,"cuMemFree_v2")&&get(api.copy,"cuMemcpyDtoD_v2");
#else
 error="CUDA driver loading unavailable on this platform";return false;
#endif
}
}
