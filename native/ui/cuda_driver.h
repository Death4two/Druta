// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#ifdef _WIN32
#define DRUTA_CUDA_CALL __stdcall
#else
#define DRUTA_CUDA_CALL
#endif
namespace druta::ui {
struct CudaDriverApi {
    using Device=int;using Context=void*;using Pointer=uint64_t;
    int(DRUTA_CUDA_CALL *init)(unsigned)=nullptr;
    int(DRUTA_CUDA_CALL *device_by_bus)(Device*,const char*)=nullptr;
    int(DRUTA_CUDA_CALL *device_bus)(char*,int,Device)=nullptr;
    int(DRUTA_CUDA_CALL *ctx_create)(Context*,unsigned,Device)=nullptr;
    int(DRUTA_CUDA_CALL *ctx_destroy)(Context)=nullptr;
    int(DRUTA_CUDA_CALL *ctx_sync)()=nullptr;
    int(DRUTA_CUDA_CALL *mem_info)(size_t*,size_t*)=nullptr;
    int(DRUTA_CUDA_CALL *mem_alloc)(Pointer*,size_t)=nullptr;
    int(DRUTA_CUDA_CALL *mem_free)(Pointer)=nullptr;
    int(DRUTA_CUDA_CALL *copy)(Pointer,Pointer,size_t)=nullptr;
};
bool complete_cuda_driver(const CudaDriverApi&);
class CudaDriverLibrary {
    void* module_=nullptr;
public:
    CudaDriverLibrary()=default;~CudaDriverLibrary();
    CudaDriverLibrary(const CudaDriverLibrary&)=delete;CudaDriverLibrary& operator=(const CudaDriverLibrary&)=delete;
    bool open(CudaDriverApi&,std::string& error);
};
}
#undef DRUTA_CUDA_CALL
