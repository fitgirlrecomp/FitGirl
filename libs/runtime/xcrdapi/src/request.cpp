// CPU execution for virtual-address destinations and file or memory sources.
//
// Compressed requests (option bit 0: zlib streams) use zlib1.dll's uncompress2 when the DLL is
// beside the title or in system32, else the built-in decoder (inflate.hpp, own code): the boot
// has no zlib1.dll, and without a decoder every shaders.rpf read failed with
// ERROR_NOT_SUPPORTED (boot2-20261128T021816Z-ds2), leaving the graphics pipelines' code
// unloaded.
//
// Physical-page destinations (option kDestinationPages): the bytes go to xmem's physical pages by
// number (XMemHostWritePhysicalPages, xmem.dll's host interface), wherever those pages are mapped.
#include "inflate.hpp"
#include "storage.hpp"

extern "C" {
__declspec(dllimport) rt::BOOL ReadFile(void*, void*, rt::DWORD, rt::DWORD*, void*);
__declspec(dllimport) rt::DWORD GetLastError();
__declspec(dllimport) void* LoadLibraryExW(const wchar_t*, void*, rt::DWORD);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
__declspec(dllimport) void RtlMoveMemory(void*, const void*, size_t);
__declspec(dllimport) void* GetModuleHandleW(const wchar_t*);
}

namespace ds {
namespace {

constexpr uint32_t kMaxTransfer = 32 * 1024 * 1024; // ordinary 4 KiB pages
constexpr HRESULT kInvalidData = static_cast<HRESULT>(0x8007000d);
constexpr HRESULT kEof = static_cast<HRESULT>(0x80070026);
constexpr HRESULT kInvalidAddress = static_cast<HRESULT>(0x800701E7);

struct Overlapped {
    uintptr_t internal, count;
    uint32_t offset_low, offset_high;
    void* event;
};
static_assert(sizeof(Overlapped) == 32);

HRESULT read_file(const Request& r, void* out) {
    if (r.offset > INT64_MAX - uint64_t{r.source_size})
        return kInvalidArg;
    auto* file = static_cast<File*>(r.source);
    Overlapped at{0, 0, static_cast<uint32_t>(r.offset), static_cast<uint32_t>(r.offset >> 32),
                  nullptr};
    rt::DWORD count = 0;
    AcquireSRWLockExclusive(&file->lock);
    HRESULT hr = static_cast<HRESULT>(0x80070006); // ERROR_INVALID_HANDLE
    if (file->handle) {
        // Explicit offset on a synchronous file handle. A caller's duplicate may share the cursor.
        if (!ReadFile(file->handle, out, r.source_size, &count, &at))
            hr = from_win32(GetLastError());
        else
            hr = count == r.source_size ? kOk : kEof;
    }
    ReleaseSRWLockExclusive(&file->lock);
    return hr;
}

using Uncompress = int (*)(void*, unsigned long*, const void*, unsigned long*);
Uncompress codec() {
    static constinit void* lock = nullptr;
    static constinit bool checked = false;
    static constinit Uncompress decode = nullptr;
    AcquireSRWLockExclusive(&lock);
    if (!checked) {
        // Keep the module loaded as long as its function pointer is cached.
        void* dll = LoadLibraryExW(L"zlib1.dll", nullptr, 0xa00 /* APPLICATION_DIR | SYSTEM32 */);
        if (dll)
            decode = reinterpret_cast<Uncompress>(GetProcAddress(dll, "uncompress2"));
        checked = true;
    }
    ReleaseSRWLockExclusive(&lock);
    return decode;
}

using WritePages = rt::BOOL (*)(const uint64_t*, uint64_t, const void*, size_t);
WritePages write_pages() {
    static constinit WritePages fn = nullptr;
    if (fn == nullptr) {
        void* xmem = GetModuleHandleW(L"xmem.dll");
        fn = xmem ? reinterpret_cast<WritePages>(GetProcAddress(xmem, "XMemHostWritePhysicalPages")) : nullptr;
    }
    return fn;
}

// Puts a request's output (`n` bytes, its destination_size) where the request says.
HRESULT deliver(const Request& r, const void* data, size_t n) {
    if (!(r.options & kDestinationPages)) {
        RtlMoveMemory(r.destination, data, n);
        return kOk;
    }
    const WritePages fn = write_pages();
    if (fn == nullptr) {
        rt::Line().str("XCRDAPI.dll: physical-page destination without xmem.dll's XMemHostWritePhysicalPages").emit();
        return kUnsupported;
    }
    // The title stores the offset as 16 bits (exe+0x144ffd6c5); the rest of the field is not used.
    return fn(static_cast<const uint64_t*>(r.destination), r.destination_page_offset & 0xffff, data, n)
               ? kOk
               : kInvalidAddress;
}

HRESULT inflate(const Request& r, const void* source) {
    auto decode = codec();
    static constinit uint32_t logged = 0;
    if (__atomic_exchange_n(&logged, 1, __ATOMIC_RELAXED) == 0)
        rt::Line()
            .str("XCRDAPI.dll: zlib decoder: ")
            .str(decode ? "zlib1.dll uncompress2" : "built-in (inflate.hpp)")
            .emit();
    // Separate output also supports overlapping source and destination and avoids publishing
    // partial bytes on a corrupt trailer or declared size mismatch.
    void* output = HeapAlloc(GetProcessHeap(), 0, r.destination_size);
    if (!output)
        return kOutOfMemory;
    unsigned long consumed = r.source_size, produced = r.destination_size;
    int rc = 0;
    if (decode) {
        rc = decode(output, &produced, source, &consumed);
    } else {
        const auto z = zinflate::zlib_decompress(static_cast<const uint8_t*>(source), r.source_size,
                                                 static_cast<uint8_t*>(output), r.destination_size);
        rc = z.status == zinflate::Status::ok ? 0 : -3 /* Z_DATA_ERROR */;
        produced = static_cast<unsigned long>(z.produced);
        consumed = static_cast<unsigned long>(z.consumed);
    }
    const bool valid = rc == 0 && consumed == r.source_size && produced == r.destination_size;
    const HRESULT hr = valid ? deliver(r, output, produced) : rc == -4 /* Z_MEM_ERROR */ ? kOutOfMemory : kInvalidData;
    HeapFree(GetProcessHeap(), 0, output);
    return hr;
}
} // namespace

HRESULT execute(const Request& r, bool memory_queue) {
    if (r.options & ~(kMemory | kDestinationPages | 1)) {
        rt::Line()
            .str("XCRDAPI.dll: request options not supported")
            .kv("options", r.options)
            .emit();
        return kUnsupported;
    }
    if (!r.source || !r.destination || bool(r.options & kMemory) != memory_queue ||
        r.intermediate_size || !r.source_size)
        return kInvalidArg;
    if (r.source_size > kMaxTransfer || r.destination_size > kMaxTransfer)
        return kUnsupported;
    if (!(r.options & 1)) {
        if (r.source_size != r.destination_size)
            return kInvalidArg;
        if (memory_queue)
            return deliver(r, r.source, r.source_size);
        if (!(r.options & kDestinationPages))
            return read_file(r, r.destination);
        // Stored data for physical pages: read, then write the pages.
        auto* data = HeapAlloc(GetProcessHeap(), 0, r.source_size);
        if (!data)
            return kOutOfMemory;
        HRESULT hr = read_file(r, data);
        if (hr == kOk)
            hr = deliver(r, data, r.source_size);
        HeapFree(GetProcessHeap(), 0, data);
        return hr;
    }
    if (r.destination_size <= r.source_size || (!memory_queue && (r.offset & 15)))
        return kInvalidArg;
    if (memory_queue)
        return inflate(r, r.source);

    // At most kStagingSlots file stagings at once across queues (bounds the compressed input
    // allocated at a time to kStagingSlots * g_staging_bytes). One at a time made the queue's
    // pool run serially (boot s16-drain: 2.3 s queue waits).
    constexpr unsigned kStagingSlots = 4;
    static constinit void* staging_lock = nullptr;
    static constinit void* staging_free = nullptr;
    static constinit unsigned staging_used = 0;
    AcquireSRWLockExclusive(&staging_lock);
    while (staging_used >= kStagingSlots)
        SleepConditionVariableSRW(&staging_free, &staging_lock, 0xffffffffu, 0);
    ++staging_used;
    ReleaseSRWLockExclusive(&staging_lock);
    HRESULT hr = kOutOfMemory;
    if (r.source_size <= g_staging_bytes) {
        if (auto* input = HeapAlloc(GetProcessHeap(), 0, r.source_size)) {
            hr = read_file(r, input);
            if (hr == kOk)
                hr = inflate(r, input);
            HeapFree(GetProcessHeap(), 0, input);
        }
    }
    AcquireSRWLockExclusive(&staging_lock);
    --staging_used;
    WakeAllConditionVariable(&staging_free);
    ReleaseSRWLockExclusive(&staging_lock);
    return hr;
}
} // namespace ds
