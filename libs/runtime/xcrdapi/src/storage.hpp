// Private ABI and ownership shared by XCRDAPI's heap-backed COM objects.
#pragma once

#include <rt/com.hpp>

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
__declspec(dllimport) void AcquireSRWLockExclusive(void**);
__declspec(dllimport) void ReleaseSRWLockExclusive(void**);
__declspec(dllimport) rt::BOOL SleepConditionVariableSRW(void**, void**, rt::DWORD, rt::DWORD);
__declspec(dllimport) void WakeAllConditionVariable(void**);
}

namespace ds {
using namespace rt::com;

template <class T>
uint32_t add_ref(T* obj) {
    return __atomic_add_fetch(&obj->refs, 1, __ATOMIC_RELAXED);
}

template <class T>
HRESULT query(T* obj, const void* iid, void** out) {
    if (!out)
        return kPointer;
    *out = nullptr;
    if (!iid || !(rt::same(iid, rt::kIUnknown) || rt::same(iid, *obj->header.iid)))
        return kNoInterface;
    add_ref(obj);
    *out = obj;
    return kOk;
}

struct File {
    Object header;
    void* handle;
    uint32_t refs;
    void* lock;
    void* drained;
    uint32_t outstanding;
    bool closing;
};
bool begin_file_io(File* file);
void end_file_io(File* file);
uint32_t file_release(File* file);

HRESULT from_win32(rt::DWORD error);
extern void* g_vt_file[kSlots];
extern uint32_t g_staging_bytes;
bool register_storage_object(bool needs_staging);
void unregister_storage_object();
void setup_queues(void** factory);

struct Request {
    uint64_t options;
    void* destination;
    uint64_t destination_page_offset;
    uint32_t destination_size;
    void* source;
    uint64_t offset;
    uint32_t source_size;
    uint32_t intermediate_size;
    uint64_t tag;
    const char* name;
};
static_assert(sizeof(Request) == 72 && offsetof(Request, source) == 32 &&
              offsetof(Request, tag) == 56);

constexpr uint64_t kMemory = 1ull << 22;
// Destination is a list of physical pages: `destination` points to the page numbers (xmem's,
// 4 KiB frame numbers of 64 KiB pages), the low 16 bits of destination_page_offset are the byte
// offset into the first page. The title's read planner (exe+0x144ffd6bc) sets it when the
// destination address lies in its resource heap: it passes &pageTable[(address - heap) >> 16]
// and address & 0xffff (exe+0x144ffd8c0, table filled by exe+0x1455aa6a0).
constexpr uint64_t kDestinationPages = 1ull << 21;
constexpr uint64_t kZlib = 1;
constexpr uint64_t kBlockCodecMask = 0xfull << 1; // BcpackMode: 1 BC1 .. 7 BC7 (the chunks' codec value)

// Block codec (BCPack) decode, block_codec.cpp: `mode` from options bits 1..4, exactly src_size
// bytes in, exactly dst_size bytes of BCn blocks out (in the order of the destination's bytes).
HRESULT block_decode(unsigned mode, const void* src, size_t src_size, void* dst, size_t dst_size);
bool block_decode_supported(unsigned mode, size_t src_size, size_t dst_size);
constexpr HRESULT kUnsupported = static_cast<HRESULT>(0x80070032);
HRESULT execute(const Request& request, bool memory_queue);

// Opt-in diagnostics (title_diag.cpp): XCRDAPI_INT3_DUMP and XCRDAPI_TRACE.
void setup_title_diag();
bool trace_hit(const Request& request);
// XCRDAPI_TRACE_FILE=<n> (diagnostic): also trace every request reading the file of OpenFile #n.
void trace_note_open(uint64_t open_index, const void* file);
void trace_request(const char* what, const Request& request, const void* queue, HRESULT hr);

} // namespace ds
