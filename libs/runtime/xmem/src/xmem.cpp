// xmem.dll for the Xbox Series title under Wine. This is our own implementation (MIT).
// Background and sources: docs/research/xmem-virtualalloc-estudo.md.
//
// It is a PE32+ DLL with no CRT and no standard library (x86_64-pc-windows-msvc,
// -ffreestanding). It has no static constructors, because nothing would run them: every
// global is constant-initialized.
//
// Implemented:   XMemVirtualAlloc, XMemIsToolsMemAvailable, XMemAllocatePhysicalPages,
//                XMemFreePhysicalPages, XMemMapPhysicalPages, XMemMapPhysicalPagesScatter,
//                XMemAllocDefault, XMemFreeDefault.
// Diagnostic stubs (they log "harness-stub: ... called (unimplemented)" and exit with 86,
// the same contract as cmake/StubDll.cmake): XMemAlloc, XMemFree,
// XMemGetWorkingSetStatistics, XMemTransferMemory, XMemVirtualQuery.
//
// XMemAllocDefault(size, attributes) / XMemFreeDefault(address, attributes): the system
// allocator a title's XMem hook falls back to (this title's hook chain ends there, e.g. its
// render-target budget asks for its 64 MiB block with attributes 0x808000). The attribute bits
// are not decoded (their layout is not verified): every allocation is zeroed and 64 KiB aligned
// (VirtualAlloc) from 64 KiB up, process-heap memory (16-byte aligned) below. Free tells the two
// apart by the region: a VirtualAlloc region starts at the address. Larger alignments, memory
// types and page sizes the attributes may ask for are not honoured; the first calls are logged
// with their attributes so that can be checked.
// Their console semantics are not verified yet, so they never return a guessed result.
//
// Physical pages: each XMemAllocatePhysicalPages call creates one pagefile-backed section
// (SEC_COMMIT). Under Wine that is a sparse file, so a page costs nothing until it is
// touched. A mapping is always one 64 KiB view per page, placed into a placeholder. That
// makes unmapping one page exact without any view bookkeeping. The cost (one view per page)
// has not been measured yet.
//
// Not implemented: write watching (MEM_WRITE_WATCH) for a GPU copy path. That choice
// belongs to the GPU memory design (E3a), not to this module.

#include <stddef.h>
#include <stdint.h>

#include <rt/diag.hpp>
#include <xmem/page_table.hpp>
#include <xmem/translate.hpp>

using rt::BOOL;
using rt::DWORD;
using rt::HANDLE;
using rt::Line;
using rt::bump;
using rt::should_log;

namespace {

struct AddressRequirements {
    void* lowest;
    void* highest;
    uint64_t alignment;
};
struct ExtendedParameter {
    uint64_t type; // low 8 bits: MemExtendedParameterAddressRequirements = 1
    void* pointer;
};
struct BasicInformation {
    void* base;
    void* allocation_base;
    DWORD allocation_protect;
    unsigned short partition;
    uint64_t region_size;
    DWORD state, protect, type;
};
struct SrwLock {
    void* p;
};

} // namespace

extern "C" {
__declspec(dllimport) DWORD GetLastError();
__declspec(dllimport) void SetLastError(DWORD);
__declspec(dllimport) void* VirtualAlloc(void*, size_t, DWORD, DWORD);
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, DWORD, size_t);
__declspec(dllimport) BOOL HeapFree(void*, DWORD, void*);
__declspec(dllimport) BOOL VirtualFree(void*, size_t, DWORD);
__declspec(dllimport) size_t VirtualQuery(const void*, BasicInformation*, size_t);
__declspec(dllimport) HANDLE CreateFileMappingW(HANDLE, void*, DWORD, DWORD, DWORD, const wchar_t*);
__declspec(dllimport) BOOL CloseHandle(HANDLE);
__declspec(dllimport) void AcquireSRWLockExclusive(SrwLock*);
__declspec(dllimport) void ReleaseSRWLockExclusive(SrwLock*);
// kernelbase.dll (Windows 10 1803+, Wine >= 7): verified under Proton 10.0 by
// tests/fixtures/runtime/xmem/placeholder_test.c.
__declspec(dllimport) void* VirtualAlloc2(HANDLE, void*, size_t, DWORD, DWORD, ExtendedParameter*,
                                          DWORD);
__declspec(dllimport) void* MapViewOfFile3(HANDLE, HANDLE, void*, uint64_t, size_t, DWORD, DWORD,
                                           ExtendedParameter*, DWORD);
__declspec(dllimport) BOOL UnmapViewOfFile2(HANDLE, void*, DWORD);
}

namespace {

constexpr DWORD kMemRelease = 0x8000;
constexpr DWORD kMemPreservePlaceholder = 0x2;
constexpr DWORD kMemMapped = 0x40000;
constexpr DWORD kMemReserveState = 0x2000;
constexpr DWORD kPageReadWrite = 0x04;
constexpr DWORD kSecCommit = 0x8000000;
constexpr DWORD kErrorInvalidParameter = 87;
constexpr DWORD kErrorNotEnoughMemory = 8;
HANDLE const kSelf = reinterpret_cast<HANDLE>(static_cast<intptr_t>(-1));
HANDLE const kInvalidHandle = reinterpret_cast<HANDLE>(static_cast<intptr_t>(-1));

// ---- Physical pages ---------------------------------------------------------------------

constexpr size_t kMaxPhysicalAllocations = 4096;
constinit SrwLock g_lock{};
constinit xmem::PageTable<kMaxPhysicalAllocations> g_pages{};

struct Guard {
    Guard() { AcquireSRWLockExclusive(&g_lock); }
    ~Guard() { ReleaseSRWLockExclusive(&g_lock); }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;
};

// Returns the page at `at` to a placeholder if a view of ours shows it. Our views are
// always exactly one page, so the view starts at `at`.
bool unmap_page(char* at) {
    BasicInformation info{};
    if (VirtualQuery(at, &info, sizeof info) == 0)
        return false;
    if (info.type != kMemMapped)
        return info.state == kMemReserveState;
    return UnmapViewOfFile2(kSelf, at, kMemPreservePlaceholder) != 0;
}

bool map_page(char* at, uint64_t number) {
    uintptr_t section = 0;
    uint64_t index = 0;
    if (!g_pages.lookup(number, section, index)) {
        SetLastError(kErrorInvalidParameter);
        return false;
    }
    // Carve this page out of a larger placeholder. It fails, harmlessly, when the page is
    // already a placeholder of its own.
    VirtualFree(at, xmem::kPhysicalPageSize, kMemRelease | kMemPreservePlaceholder);
    void* view = MapViewOfFile3(reinterpret_cast<HANDLE>(section), kSelf, at,
                                index * xmem::kPhysicalPageSize, xmem::kPhysicalPageSize,
                                xmem::kMemReplacePlaceholder, kPageReadWrite, nullptr, 0);
    return view == at;
}

// Maps (or, with number 0, unmaps) one page; logs failures. Caller holds g_lock.
bool place(char* at, uint64_t number) {
    static constinit uint64_t failures = 0;
    const DWORD before = GetLastError();
    bool ok = unmap_page(at) && (number == 0 || map_page(at, number));
    if (!ok) {
        const DWORD error = GetLastError();
        if (should_log(bump(&failures), 16))
            Line()
                .str("xmem: physical page placement failed")
                .kv("at", reinterpret_cast<uint64_t>(at))
                .kv("page", number)
                .kv("error", error)
                .emit();
        SetLastError(error);
    } else {
        SetLastError(before);
    }
    return ok;
}

} // namespace

// ---- Exports ----------------------------------------------------------------------------

extern "C" {

BOOL __stdcall _DllMainCRTStartup(void*, DWORD, void*) {
    return 1;
}

void* XMemVirtualAlloc(void* base, size_t size, DWORD kind, uint64_t flags, DWORD protect) {
    static constinit uint64_t calls = 0;
    const uint64_t n = bump(&calls);
#ifdef XMEM_FAULT_NO_PLACEHOLDER
    // Negative-control build only (cmake/RuntimeFixtures.cmake): plain reservations instead
    // of placeholders, which tests/fixtures/runtime/xmem/xmem_test.c must detect.
    xmem::HostRequest r = xmem::translate(base == nullptr, kind, flags, protect);
    r.host_kind &= ~xmem::kMemReservePlaceholder;
#else
    const xmem::HostRequest r = xmem::translate(base == nullptr, kind, flags, protect);
#endif
    void* at = base;
    DWORD error = 0;
    if (r.action == xmem::Action::kAllocate) {
        AddressRequirements req{reinterpret_cast<void*>(r.lowest),
                                reinterpret_cast<void*>(r.highest), r.alignment};
        ExtendedParameter param{1, &req};
        at = VirtualAlloc2(kSelf, base, size, r.host_kind, r.host_protect,
                           r.constrained ? &param : nullptr, r.constrained ? 1 : 0);
        error = at == nullptr ? GetLastError() : 0;
    }
    if (at == nullptr || should_log(n, 256)) {
        Line l;
        l.str("xmem: XMemVirtualAlloc #")
            .dec(n)
            .kv("base", reinterpret_cast<uint64_t>(base))
            .kv("size", size)
            .kv("kind", kind)
            .kv("flags", flags)
            .kv("protect", protect)
            .str(" ->")
            .kv("host_kind", r.host_kind)
            .kv("host_protect", r.host_protect);
        if (r.constrained)
            l.kv("lowest", r.lowest).kv("highest", r.highest).kv("align", r.alignment);
        if (r.action == xmem::Action::kKeepPlaceholder)
            l.str(" keep-placeholder");
        if (r.unknown_flags != 0)
            l.kv("unknown_flags", r.unknown_flags);
        l.kv("at", reinterpret_cast<uint64_t>(at));
        if (at == nullptr)
            l.kv("error", error);
        l.emit();
    }
    if (at == nullptr)
        SetLastError(error);
    return at;
}

// A retail console has no tools memory.
BOOL XMemIsToolsMemAvailable() {
    return 0;
}

// `count` is in/out: pages wanted, pages given. All or nothing.
BOOL XMemAllocatePhysicalPages(uint64_t flags, size_t* count, uint64_t* pages) {
    if (count == nullptr || pages == nullptr || *count == 0) {
        SetLastError(kErrorInvalidParameter);
        return 0;
    }
    const uint64_t n = *count;
    if (n > xmem::kPageNumberLimit / xmem::kFramesPerPage) {
        *count = 0;
        SetLastError(kErrorNotEnoughMemory);
        return 0;
    }
    const uint64_t bytes = n * xmem::kPhysicalPageSize;
    HANDLE section =
        CreateFileMappingW(kInvalidHandle, nullptr, kPageReadWrite | kSecCommit,
                           static_cast<DWORD>(bytes >> 32), static_cast<DWORD>(bytes), nullptr);
    auto* bits = static_cast<uint64_t*>(
        VirtualAlloc(nullptr, xmem::bitmap_words(n) * sizeof(uint64_t), 0x3000, kPageReadWrite));
    uint64_t first = 0;
    if (section != nullptr && bits != nullptr) {
        Guard g;
        first = g_pages.add(n, reinterpret_cast<uintptr_t>(section), bits);
    }
    const DWORD error = GetLastError();
    Line()
        .str("xmem: XMemAllocatePhysicalPages")
        .kv("flags", flags)
        .kv("count", n)
        .kv("first", first)
        .kv("error", first == 0 ? error : 0)
        .emit();
    if (first == 0) {
        if (section != nullptr)
            CloseHandle(section);
        if (bits != nullptr)
            VirtualFree(bits, 0, kMemRelease);
        *count = 0;
        SetLastError(error != 0 ? error : kErrorNotEnoughMemory);
        return 0;
    }
    for (uint64_t i = 0; i < n; ++i)
        pages[i] = first + i * xmem::kFramesPerPage;
    return 1;
}

// Pages still mapped stay readable through their views until they are unmapped.
BOOL XMemFreePhysicalPages(size_t n, const uint64_t* pages) {
    if (pages == nullptr && n != 0) {
        SetLastError(kErrorInvalidParameter);
        return 0;
    }
    BOOL all_known = 1;
    Guard g;
    for (size_t i = 0; i < n; ++i) {
        const auto r = g_pages.release(pages[i]);
        all_known &= r.known ? 1 : 0;
        if (r.close_section != 0) {
            CloseHandle(reinterpret_cast<HANDLE>(r.close_section));
            VirtualFree(r.free_bits, 0, kMemRelease);
        }
    }
    if (!all_known) {
        Line().str("xmem: XMemFreePhysicalPages: unknown page number").kv("n", n).emit();
        SetLastError(kErrorInvalidParameter);
    }
    return all_known;
}

// Maps `n` pages at `address` in place of what is shown there. Null `pages` unmaps.
// Returns `address`, or null on failure. (The return type is a hypothesis: the console
// headers are not available.)
void* XMemMapPhysicalPages(void* address, size_t n, const uint64_t* pages) {
    static constinit uint64_t calls = 0;
    if (should_log(bump(&calls), 32))
        Line()
            .str("xmem: XMemMapPhysicalPages")
            .kv("address", reinterpret_cast<uint64_t>(address))
            .kv("n", n)
            .kv("pages", reinterpret_cast<uint64_t>(pages))
            .kv("page0", pages != nullptr && n != 0 ? pages[0] : 0)
            .emit();
    auto* at = static_cast<char*>(address);
    Guard g;
    for (size_t i = 0; i < n; ++i)
        if (!place(at + i * xmem::kPhysicalPageSize, pages == nullptr ? 0 : pages[i]))
            return nullptr;
    return address;
}

// One page at each address. With null `pages`, or a page number of 0, the page is unmapped.
BOOL XMemMapPhysicalPagesScatter(void* const* addresses, size_t n, const uint64_t* pages) {
    static constinit uint64_t calls = 0;
    if (should_log(bump(&calls), 32))
        Line()
            .str("xmem: XMemMapPhysicalPagesScatter")
            .kv("n", n)
            .kv("address0",
                addresses != nullptr && n != 0 ? reinterpret_cast<uint64_t>(addresses[0]) : 0)
            .kv("page0", pages != nullptr && n != 0 ? pages[0] : 0)
            .emit();
    if (addresses == nullptr) {
        SetLastError(kErrorInvalidParameter);
        return 0;
    }
    Guard g;
    for (size_t i = 0; i < n; ++i)
        if (!place(static_cast<char*>(addresses[i]), pages == nullptr ? 0 : pages[i]))
            return 0;
    return 1;
}

RT_STUB("xmem.dll", XMemAlloc)
RT_STUB("xmem.dll", XMemFree)
void* XMemAllocDefault(size_t size, uint64_t attributes) {
    static constinit uint64_t calls = 0;
    const uint64_t n = bump(&calls);
    void* p = size >= (64 << 10)
                  ? VirtualAlloc(nullptr, size, 0x3000 /* MEM_COMMIT | MEM_RESERVE */, 0x04)
                  : HeapAlloc(GetProcessHeap(), 0x8 /* HEAP_ZERO_MEMORY */, size == 0 ? 1 : size);
    if (should_log(n, 32) || p == nullptr)
        Line()
            .str("xmem: XMemAllocDefault #")
            .dec(n)
            .kv("size", size)
            .kv("attributes", attributes)
            .kv("result", reinterpret_cast<uint64_t>(p))
            .emit();
    return p;
}

void XMemFreeDefault(void* address, uint64_t attributes) {
    if (address == nullptr)
        return;
    BasicInformation info{};
    const bool region = VirtualQuery(address, &info, sizeof info) == sizeof info &&
                        info.allocation_base == address;
    const BOOL ok = region ? VirtualFree(address, 0, 0x8000 /* MEM_RELEASE */)
                           : HeapFree(GetProcessHeap(), 0, address);
    if (!ok)
        Line()
            .str("xmem: XMemFreeDefault failed")
            .kv("address", reinterpret_cast<uint64_t>(address))
            .kv("attributes", attributes)
            .kv("error", GetLastError())
            .emit();
}

RT_STUB("xmem.dll", XMemGetWorkingSetStatistics)
RT_STUB("xmem.dll", XMemTransferMemory)
RT_STUB("xmem.dll", XMemVirtualQuery)

} // extern "C"
