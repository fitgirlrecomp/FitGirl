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
//                XMemAlloc, XMemFree.
// Diagnostic stubs (they log "harness-stub: ... called (unimplemented)" and exit with 86,
// the same contract as cmake/StubDll.cmake): XMemGetWorkingSetStatistics,
// XMemTransferMemory, XMemVirtualQuery.
//
// XMemAlloc(size, attributes) / XMemFree(address, attributes): the allocation entry points that
// dispatch to the title's allocation hooks when it exports __XMemAllocationHooks__ ({alloc,
// free, ...}; this title does, d3d12_xs uses the same hooks), else to XMemAllocDefault /
// XMemFreeDefault. A hook that calls back into XMemAlloc / XMemFree on the same thread gets the
// default allocator instead of recursing (per-thread re-entry flag). The title's own call (boot
// s12, after the audio set-up) is XMemAlloc(0x60000, 0xf0814000).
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
// touched. Mappings are views over placeholders, one view per run of consecutive pages of one
// section (see "Views" below; one view per page was measured at 92 s for the title's 6.5 GB
// mapping, past its 30 s watchdog).
//
// Not implemented: write watching (MEM_WRITE_WATCH) for a GPU copy path. That choice
// belongs to the GPU memory design (E3a), not to this module.

#include <stddef.h>
#include <stdint.h>

#include <rt/debug_output.hpp>
#include <rt/diag.hpp>
#include <xmem/page_table.hpp>
#include <xmem/translate.hpp>
#include <xmem/view_table.hpp>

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
__declspec(dllimport) void* GetModuleHandleW(const wchar_t*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
__declspec(dllimport) DWORD TlsAlloc();
__declspec(dllimport) void* TlsGetValue(DWORD);
__declspec(dllimport) BOOL TlsSetValue(DWORD, void*);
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

// ---- Views ------------------------------------------------------------------------------
//
// One view shows a run of pages that are consecutive in one section (one XMemAllocatePhysical-
// Pages call), so mapping a large range costs one view instead of one per page: mapping the
// title's 0x185c0 pages one view each took 92 s under Proton 10 (its watchdog kills the process
// after about 30 s); as one run it is a single placeholder split and MapViewOfFile3. Replacing
// part of a view unmaps the whole view (keeping its placeholder) and maps the parts outside the
// replaced range again from the offsets recorded in g_views.

constexpr uint64_t kPage = xmem::kPhysicalPageSize;

// Sections stay open while a view of ours shows them: XMemFreePhysicalPages may free every page
// of an allocation while views remain (they keep the memory visible), and replacing part of such
// a view maps its outer parts again from the section. Closing the handle at free time would
// leave g_views holding a dead handle value, which Wine may hand out again for another section
// (regression test x17). A section is closed when it is both released and unused by views.
struct SectionUse {
    uintptr_t section;
    uint32_t views;
    bool released;
};
constinit SectionUse g_sections[kMaxPhysicalAllocations] = {};

SectionUse* section_use(uintptr_t section) {
    for (auto& s : g_sections)
        if (s.section == section)
            return &s;
    return nullptr;
}
void section_add(uintptr_t section) {
    for (auto& s : g_sections)
        if (s.section == 0) {
            s = SectionUse{section, 0, false};
            return;
        }
}
void section_close_if_unused(SectionUse* s) {
    if (s != nullptr && s->released && s->views == 0) {
        CloseHandle(reinterpret_cast<HANDLE>(s->section));
        *s = SectionUse{};
    }
}
void section_view_added(uintptr_t section) {
    if (SectionUse* s = section_use(section))
        ++s->views;
}
void section_view_removed(uintptr_t section) {
    SectionUse* s = section_use(section);
    if (s != nullptr && s->views != 0)
        --s->views;
    section_close_if_unused(s);
}
void section_release(uintptr_t section) {
    SectionUse* s = section_use(section);
    if (s == nullptr) {
        CloseHandle(reinterpret_cast<HANDLE>(section));
        return;
    }
    s->released = true;
    section_close_if_unused(s);
}
constexpr uint64_t kViewSlots = uint64_t{1} << 20; // 32 MiB of table, committed lazily by the host
constinit xmem::ViewTable g_views{};

bool views_ready() {
    static constinit bool ready = false;
    if (!ready) {
        void* storage = VirtualAlloc(nullptr, kViewSlots * sizeof(xmem::View), 0x3000, kPageReadWrite);
        if (storage == nullptr)
            return false;
        g_views.init(static_cast<xmem::View*>(storage), kViewSlots);
        ready = true;
    }
    return true;
}

// Maps `pages` pages of `section` from page `index` at `at`, which lies in a placeholder: the
// placeholder is first split to exactly this range (VirtualFree with MEM_PRESERVE_PLACEHOLDER
// fails, harmlessly, when it already is exactly this range).
bool map_view(char* at, uintptr_t section, uint64_t index, uint64_t pages) {
    VirtualFree(at, pages * kPage, kMemRelease | kMemPreservePlaceholder);
    void* view = MapViewOfFile3(reinterpret_cast<HANDLE>(section), kSelf, at, index * kPage, pages * kPage,
                                xmem::kMemReplacePlaceholder, kPageReadWrite, nullptr, 0);
    if (view != at)
        return false;
    // An entry for this base can only be stale (its view went away with its region, e.g. by
    // VirtualFree of the reservation, and the address was reused): drop it.
    xmem::View old{};
    if (g_views.find(reinterpret_cast<uint64_t>(at), old)) {
        g_views.erase(old.base);
        section_view_removed(old.section);
    }
    if (!g_views.insert(xmem::View{reinterpret_cast<uint64_t>(at), section, index, pages})) {
        UnmapViewOfFile2(kSelf, at, kMemPreservePlaceholder);
        SetLastError(kErrorNotEnoughMemory);
        return false;
    }
    section_view_added(section);
    return true;
}

// Leaves [a, b) as placeholders: our views inside are unmapped; views reaching outside are
// unmapped and their outside parts mapped again. Anything that is neither a view of ours nor a
// placeholder (reserved region) fails with ERROR_INVALID_PARAMETER.
bool clear_range(char* a, char* b) {
    for (char* cur = a; cur < b;) {
        BasicInformation info{};
        if (VirtualQuery(cur, &info, sizeof info) == 0)
            return false;
        char* region_end = static_cast<char*>(info.base) + info.region_size;
        if (info.type == kMemMapped) {
            char* vbase = static_cast<char*>(info.allocation_base);
            xmem::View v{};
            if (!g_views.find(reinterpret_cast<uint64_t>(vbase), v)) {
                SetLastError(kErrorInvalidParameter);
                return false;
            }
            char* vend = vbase + v.pages * kPage;
            if (!UnmapViewOfFile2(kSelf, vbase, kMemPreservePlaceholder))
                return false;
            g_views.erase(v.base);
            // The outer parts are mapped again before the old view's use of the section is
            // dropped, so a released section stays open for them.
            const bool left =
                vbase >= a || map_view(vbase, v.section, v.index, (a - vbase) / kPage);
            const bool right =
                left && (vend <= b ||
                         map_view(b, v.section, v.index + (b - vbase) / kPage, (vend - b) / kPage));
            section_view_removed(v.section);
            if (!right)
                return false;
            cur = vend < b ? vend : b;
        } else if (info.state == kMemReserveState) {
            cur = region_end < b ? region_end : b;
        } else {
            SetLastError(kErrorInvalidParameter);
            return false;
        }
    }
    return true;
}

// Maps numbers[0..n) at `at` (after clear_range), one view per run of pages that are
// consecutive in one section and lie in one placeholder. A number of 0 leaves its page unmapped.
bool map_run(char* at, size_t n, const uint64_t* numbers) {
    size_t i = 0;
    while (i < n) {
        if (numbers[i] == 0) {
            ++i;
            continue;
        }
        uintptr_t section = 0;
        uint64_t index = 0;
        if (!g_pages.lookup(numbers[i], section, index)) {
            SetLastError(kErrorInvalidParameter);
            return false;
        }
        char* page = at + i * kPage;
        BasicInformation info{};
        if (VirtualQuery(page, &info, sizeof info) == 0 || info.state != kMemReserveState) {
            SetLastError(kErrorInvalidParameter);
            return false;
        }
        char* placeholder_end = static_cast<char*>(info.base) + info.region_size;
        size_t run = 1;
        while (i + run < n && page + run * kPage < placeholder_end) {
            uintptr_t s2 = 0;
            uint64_t i2 = 0;
            if (numbers[i + run] == 0 || !g_pages.lookup(numbers[i + run], s2, i2) || s2 != section ||
                i2 != index + run)
                break;
            ++run;
        }
        if (!map_view(page, section, index, run))
            return false;
        i += run;
    }
    return true;
}

// Maps (null `numbers`: unmaps) n pages at `at`; logs failures. Caller holds g_lock.
bool place(char* at, size_t n, const uint64_t* numbers) {
    static constinit uint64_t failures = 0;
    const DWORD before = GetLastError();
    bool ok = views_ready() && clear_range(at, at + n * kPage) && (numbers == nullptr || map_run(at, n, numbers));
    if (!ok) {
        const DWORD error = GetLastError();
        if (should_log(bump(&failures), 16))
            Line()
                .str("xmem: physical page placement failed")
                .kv("at", reinterpret_cast<uint64_t>(at))
                .kv("pages", n)
                .kv("page0", numbers != nullptr ? numbers[0] : 0)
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

BOOL __stdcall _DllMainCRTStartup(void*, DWORD reason, void*) {
    if (reason == 1) // DLL_PROCESS_ATTACH: xmem loads first; log the title's debug strings
        rt::install_debug_output_log();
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
        if (first != 0)
            section_add(reinterpret_cast<uintptr_t>(section));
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
            section_release(r.close_section);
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
    Guard g;
    return place(static_cast<char*>(address), n, pages) ? address : nullptr;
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
        if (!place(static_cast<char*>(addresses[i]), 1, pages == nullptr ? nullptr : &pages[i]))
            return 0;
    return 1;
}

void* XMemAllocDefault(size_t size, uint64_t attributes);
void XMemFreeDefault(void* address, uint64_t attributes);

namespace {
struct Hooks {
    void* (*alloc)(size_t, uint64_t);
    void (*free)(void*, uint64_t);
};
constinit const Hooks* g_hooks = nullptr;
constinit int g_hooks_state = 0; // 0 not looked, 1 looking, 2 done
constinit DWORD g_reentry_slot = 0xffffffff;

const Hooks* title_hooks() {
    if (__atomic_load_n(&g_hooks_state, __ATOMIC_ACQUIRE) != 2) {
        int expected = 0;
        if (__atomic_compare_exchange_n(&g_hooks_state, &expected, 1, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            g_reentry_slot = TlsAlloc();
            const auto* h = static_cast<const Hooks*>(
                GetProcAddress(GetModuleHandleW(nullptr), "__XMemAllocationHooks__"));
            g_hooks = h != nullptr && h->alloc != nullptr && h->free != nullptr ? h : nullptr;
            Line()
                .str("xmem: title allocation hooks ")
                .str(g_hooks != nullptr ? "found" : "absent (XMemAllocDefault)")
                .kv("at", reinterpret_cast<uint64_t>(h))
                .emit();
            __atomic_store_n(&g_hooks_state, 2, __ATOMIC_RELEASE);
        } else {
            while (__atomic_load_n(&g_hooks_state, __ATOMIC_ACQUIRE) != 2)
                __builtin_ia32_pause();
        }
    }
    return g_hooks;
}

// True when this thread is already inside a hook called from XMemAlloc / XMemFree.
bool reentered() {
    return g_reentry_slot != 0xffffffff && TlsGetValue(g_reentry_slot) != nullptr;
}
void set_reentered(bool on) {
    if (g_reentry_slot != 0xffffffff)
        TlsSetValue(g_reentry_slot, on ? reinterpret_cast<void*>(1) : nullptr);
}
} // namespace

void* XMemAlloc(size_t size, uint64_t attributes) {
    static constinit uint64_t calls = 0;
    const Hooks* h = title_hooks();
    const bool through_hook = h != nullptr && !reentered();
    void* p;
    if (through_hook) {
        set_reentered(true);
        p = h->alloc(size, attributes);
        set_reentered(false);
    } else {
        p = XMemAllocDefault(size, attributes);
    }
    const uint64_t n = bump(&calls);
    if (should_log(n, 32) || p == nullptr)
        Line()
            .str("xmem: XMemAlloc #")
            .dec(n)
            .kv("size", size)
            .kv("attributes", attributes)
            .str(through_hook ? " (title hook)" : " (default)")
            .kv("result", reinterpret_cast<uint64_t>(p))
            .kv("caller", reinterpret_cast<uint64_t>(__builtin_return_address(0)))
            .emit();
    return p;
}

void XMemFree(void* address, uint64_t attributes) {
    const Hooks* h = title_hooks();
    if (h != nullptr && !reentered()) {
        set_reentered(true);
        h->free(address, attributes);
        set_reentered(false);
        return;
    }
    XMemFreeDefault(address, attributes);
}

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
