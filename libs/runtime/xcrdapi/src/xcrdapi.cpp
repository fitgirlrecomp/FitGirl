// XCRDAPI.dll: the console's DirectStorage. The title imports DStorageGetFactory from it.
// This is our own implementation (MIT), PE32+ with no CRT.
//
// DStorageGetFactory(REFIID riid, void** ppv) returns the factory object for the interface id
// the title asks for: {62959d11-d45f-4884-a0a3-f7862ea243ae}, a constant in the title (boot
// boot-20261127T114602Z-gi1). The factory's slots, as the title calls them (layout studied in
// VIctory, GPL-3, not copied; each slot is confirmed when the title reaches it):
//    4 open a file               5 create a status array
//    8 SetStagingBufferSize      10 create a request queue
// Others are diagnostic slots (rt/com.hpp): they log their index and arguments and exit with 86.
//
// Status:
//   - 8 SetStagingBufferSize(uint32_t bytes): the size is kept for the request queues that
//     will use it. The title passes 0x2000000 (32 MiB) right after creating the factory,
//     whatever the result.
//   - 4 OpenFile(const wchar_t* path, REFIID riid, void** file): the title asks for the file
//     interface {43704f9f-27c6-4a9f-8815-d16527894df4}. The path goes to CreateFileW as given
//     (the console drives, such as G: for the package, are Wine dosdevices mapped by
//     scripts/wine-xbox-drives.sh), opened read-only and shared for reading. Failure returns
//     HRESULT_FROM_WIN32 of the host error. The file object counts references; its last
//     Release closes the handle. Close and GetHandle are also supported.
//   - Queue operations and status markers are in queue.cpp.

#include <stdint.h>

#include <rt/diag.hpp>
#include <rt/guid.hpp>

#include "storage.hpp"

extern "C" {
__declspec(dllimport) void* CreateFileW(const wchar_t*, rt::DWORD, rt::DWORD, void*, rt::DWORD,
                                        rt::DWORD, void*);
__declspec(dllimport) rt::BOOL CloseHandle(void*);
__declspec(dllimport) rt::DWORD GetLastError();
__declspec(dllimport) void* GetCurrentProcess();
__declspec(dllimport) rt::BOOL DuplicateHandle(void*, void*, void*, void**, rt::DWORD, rt::BOOL,
                                               rt::DWORD);
__declspec(dllimport) void SetLastError(rt::DWORD);
}

using rt::DWORD;
using rt::Line;
using namespace rt::com;

namespace ds {

constexpr rt::Guid kFactoryIid = rt::guid("62959d11-d45f-4884-a0a3-f7862ea243ae");
constexpr rt::Guid kFileIid = rt::guid("43704f9f-27c6-4a9f-8815-d16527894df4");

constinit void* g_vt_factory[kSlots] = {};
constinit Object g_factory{g_vt_factory, "XCRDAPI.dll", "dstorage-factory", &kFactoryIid};

// Default staging budget for file decompression.
constinit uint32_t g_staging_bytes = 32 * 1024 * 1024;

static constinit void* config_lock = nullptr;
static constinit size_t live_objects = 0;

bool register_storage_object(bool needs_staging) {
    AcquireSRWLockExclusive(&config_lock);
    const bool allowed = !needs_staging || g_staging_bytes != 0;
    if (allowed)
        ++live_objects;
    ReleaseSRWLockExclusive(&config_lock);
    return allowed;
}

void unregister_storage_object() {
    AcquireSRWLockExclusive(&config_lock);
    --live_objects;
    ReleaseSRWLockExclusive(&config_lock);
}

HRESULT set_staging_buffer_size(const Object* self, uint32_t bytes) {
    static constinit uint64_t calls = 0;
    log_call(self, 8, "SetStagingBufferSize", &calls, __builtin_return_address(0), bytes);
    AcquireSRWLockExclusive(&config_lock);
    const HRESULT hr = live_objects ? static_cast<HRESULT>(0x800700aa) : kOk; // ERROR_BUSY
    if (hr == kOk)
        g_staging_bytes = bytes;
    ReleaseSRWLockExclusive(&config_lock);
    return hr;
}

// ---- Files --------------------------------------------------------------------------------

constinit void* g_vt_file[kSlots] = {};

HRESULT from_win32(DWORD error) {
    return error == 0 ? kOk : static_cast<HRESULT>((error & 0xffff) | 0x80070000);
}

bool begin_file_io(File* f) {
    AcquireSRWLockExclusive(&f->lock);
    const bool open = !f->closing;
    if (open)
        ++f->outstanding;
    ReleaseSRWLockExclusive(&f->lock);
    return open;
}

void end_file_io(File* f) {
    AcquireSRWLockExclusive(&f->lock);
    if (!--f->outstanding)
        WakeAllConditionVariable(&f->drained);
    ReleaseSRWLockExclusive(&f->lock);
}

void file_close(File* f) {
    AcquireSRWLockExclusive(&f->lock);
    f->closing = true;
    while (f->outstanding)
        SleepConditionVariableSRW(&f->drained, &f->lock, 0xffffffff, 0);
    if (f->handle) {
        CloseHandle(f->handle);
        f->handle = nullptr;
    }
    ReleaseSRWLockExclusive(&f->lock);
}

void* file_get_handle(File* f) {
    void* copy = nullptr;
    DWORD error = 6; // ERROR_INVALID_HANDLE
    AcquireSRWLockExclusive(&f->lock);
    void* process = GetCurrentProcess();
    if (!f->closing &&
        !DuplicateHandle(process, f->handle, process, &copy, 0, 0, 2 /* SAME_ACCESS */))
        error = GetLastError();
    ReleaseSRWLockExclusive(&f->lock);
    if (!copy) {
        SetLastError(error);
        return reinterpret_cast<void*>(static_cast<intptr_t>(-1));
    }
    return copy;
}

uint32_t file_release(File* f) {
    const uint32_t left = __atomic_sub_fetch(&f->refs, 1, __ATOMIC_ACQ_REL);
    if (left == 0) {
        file_close(f);
        unregister_storage_object();
        HeapFree(GetProcessHeap(), 0, f);
    }
    return left;
}

HRESULT open_file(const Object* self, const wchar_t* path, const void* iid, void** out) {
    (void)self;
    static constinit uint64_t calls = 0;
    const uint64_t n = rt::bump(&calls);
    void* caller = __builtin_return_address(0);
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (path == nullptr)
        return kInvalidArg;
    if (iid == nullptr || !rt::same(iid, kFileIid)) {
        Line()
            .str("XCRDAPI.dll: OpenFile path=\"")
            .wstr(path)
            .str("\" iid=")
            .guid(iid)
            .str(" -> unknown file interface, stopping")
            .emit();
        rt::stub("XCRDAPI.dll", "dstorage-factory.OpenFile", caller,
                 reinterpret_cast<uint64_t>(path), reinterpret_cast<uint64_t>(iid),
                 reinterpret_cast<uint64_t>(out), 0);
    }
    void* h = CreateFileW(path, 0x80000000 /* GENERIC_READ */, 1 /* FILE_SHARE_READ */, nullptr,
                          3 /* OPEN_EXISTING */, 0x80 /* FILE_ATTRIBUTE_NORMAL */, nullptr);
    if (h == reinterpret_cast<void*>(static_cast<intptr_t>(-1))) {
        const DWORD error = GetLastError();
        Line()
            .str("XCRDAPI.dll: OpenFile #")
            .dec(n)
            .str(" path=\"")
            .wstr(path)
            .str("\"")
            .kv("error", error)
            .emit();
        return from_win32(error);
    }
    auto* f = static_cast<File*>(HeapAlloc(GetProcessHeap(), 0, sizeof(File)));
    if (f == nullptr) {
        CloseHandle(h);
        return kOutOfMemory;
    }
    *f = File{
        {g_vt_file, "XCRDAPI.dll", "dstorage-file", &kFileIid}, h, 1, nullptr, nullptr, 0, false};
    register_storage_object(false);
    ds::trace_note_open(n, f);
    if (rt::should_log(n, 64))
        Line()
            .str("XCRDAPI.dll: OpenFile #")
            .dec(n)
            .str(" path=\"")
            .wstr(path)
            .str("\"")
            .kv("file", reinterpret_cast<uint64_t>(f))
            .kv("caller", reinterpret_cast<uint64_t>(caller))
            .emit();
    *out = f;
    return kOk;
}

void setup() {
    setup_title_diag();
    init_vtable(g_vt_factory);
    setup_queues(g_vt_factory);
    g_vt_factory[4] = reinterpret_cast<void*>(&open_file);
    g_vt_factory[8] = reinterpret_cast<void*>(&set_staging_buffer_size);
    init_vtable(g_vt_file);
    g_vt_file[0] = reinterpret_cast<void*>(&query<File>);
    g_vt_file[1] = reinterpret_cast<void*>(&add_ref<File>);
    g_vt_file[2] = reinterpret_cast<void*>(&file_release);
    g_vt_file[3] = reinterpret_cast<void*>(&file_close);
    g_vt_file[4] = reinterpret_cast<void*>(&file_get_handle);
}

} // namespace ds

using namespace ds;

extern "C" {

rt::BOOL __stdcall _DllMainCRTStartup(void*, DWORD reason, void*) {
    if (reason == 1) // DLL_PROCESS_ATTACH
        setup();
    return 1;
}

HRESULT DStorageGetFactory(const void* iid, void** out) {
    const bool known = iid != nullptr && rt::same(iid, kFactoryIid);
    Line l;
    l.str("XCRDAPI.dll: DStorageGetFactory iid=").guid(iid);
    l.kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)));
    if (out == nullptr) {
        l.str(" -> E_POINTER").emit();
        return kPointer;
    }
    *out = nullptr;
    if (!known) {
        // An interface we do not know: stop, so the boot shows it (never a guessed object).
        l.str(" -> unknown interface, stopping").emit();
        rt::stub("XCRDAPI.dll", "DStorageGetFactory", __builtin_return_address(0),
                 reinterpret_cast<uint64_t>(iid), reinterpret_cast<uint64_t>(out), 0, 0);
    }
    l.str(" -> factory").emit();
    *out = &g_factory;
    return kOk;
}

} // extern "C"
