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
// Host interface: XMemHostWritePhysicalPages (XCRDAPI.dll's physical-page destinations).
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
__declspec(dllimport) BOOL VirtualProtect(void*, size_t, DWORD, DWORD*);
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
__declspec(dllimport) int QueryPerformanceCounter(int64_t*);
__declspec(dllimport) int QueryPerformanceFrequency(int64_t*);
__declspec(dllimport) DWORD GetEnvironmentVariableA(const char*, char*, DWORD);
__declspec(dllimport) void* AddVectoredExceptionHandler(uint32_t, long (*)(void*));
__declspec(dllimport) void Sleep(DWORD);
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

// XMEM_PROFILE=1 (diagnostic): time spent in each host primitive of the map path, summarized
// every 4096 map calls (note_map_cost).
enum Prim { kPrimQuery, kPrimSplit, kPrimMap, kPrimUnmap, kPrimCount };
constinit int64_t g_prim_ticks[kPrimCount] = {};
constinit uint64_t g_prim_calls[kPrimCount] = {};
bool profiling() {
    static constinit int state = 0;
    if (state == 0) {
        char v[4] = {};
        state = GetEnvironmentVariableA("XMEM_PROFILE", v, sizeof v) == 1 && v[0] == '1' ? 2 : 1;
    }
    return state == 2;
}
struct PrimTimer {
    Prim p;
    int64_t t0 = 0;
    explicit PrimTimer(Prim which) : p(which) {
        if (profiling())
            QueryPerformanceCounter(&t0);
    }
    ~PrimTimer() {
        if (t0 != 0) {
            int64_t t1 = 0;
            QueryPerformanceCounter(&t1);
            g_prim_ticks[p] += t1 - t0;
            ++g_prim_calls[p];
        }
    }
};

// ---- Page owner hints --------------------------------------------------------------------
//
// VirtualQuery of a placeholder costs ~130 us under Proton 10 (Wine sizes the free region page by
// page; XMEM_PROFILE, scratch benchmark of 20000 single-page maps), and the map path asked it twice
// per call: the title's tile heap makes ~55000 single-page map calls during boot, 43 s in all,
// which pushed one boot frame past the title's 30 s watchdog (boots s16-save/-peek/-mapcost).
// So xmem remembers what it made, per 64 KiB page of [0, 2^40):
//   0                     unknown: ask the host (VirtualQuery), as before
//   kOwnerPlaceholder     a placeholder xmem made (XMemVirtualAlloc) or left (a view it unmapped)
//   view base | 1         inside that view of ours (also in g_views)
//   view base | 3         inside that view, but hidden: the title unmapped the page and the view
//                         shows it PAGE_NOACCESS (see "Hidden pages" below)
// The entries are hints: the title may release a reservation with VirtualFree behind xmem's back.
// Every fast decision is checked by the host operation it leads to (g_views lookup, unmap, split,
// MapViewOfFile3); when one fails, the page goes back to the VirtualQuery path, which decides as
// before. XMEM_OWNER_HINTS=0 turns the hints off (A/B control).
constexpr uint64_t kOwnerPages = uint64_t{1} << 24;
constexpr uint64_t kOwnerPlaceholder = 2;
constexpr uint64_t kOwnerBaseMask = ~uint64_t{3};
bool owner_is_view(uint64_t e) { return (e & 1) != 0; }
bool owner_is_hidden(uint64_t e) { return (e & 3) == 3; }
constinit uint64_t* g_owner = nullptr; // 128 MiB of table, committed lazily by the host

bool owner_ready() {
    static constinit int state = 0; // 0 unknown, 1 off, 2 on
    if (state == 0) {
        char v[4] = {};
        const bool off = GetEnvironmentVariableA("XMEM_OWNER_HINTS", v, sizeof v) == 1 && v[0] == '0';
        if (!off)
            g_owner = static_cast<uint64_t*>(VirtualAlloc(nullptr, kOwnerPages * sizeof(uint64_t), 0x3000, kPageReadWrite));
        state = g_owner != nullptr ? 2 : 1;
        Line().str("xmem: page owner hints ").str(state == 2 ? "on" : "OFF (every map asks VirtualQuery)").emit();
    }
    return state == 2;
}
uint64_t owner_get(const char* p) {
    const uint64_t i = reinterpret_cast<uint64_t>(p) / kPage;
    return g_owner != nullptr && i < kOwnerPages ? g_owner[i] : 0;
}
void owner_set(const char* p, uint64_t pages, uint64_t value) {
    if (g_owner == nullptr)
        return;
    for (uint64_t i = reinterpret_cast<uint64_t>(p) / kPage, n = 0; n < pages && i < kOwnerPages; ++i, ++n)
        g_owner[i] = value;
}

// Maps `pages` pages of `section` from page `index` at `at`, which lies in a placeholder: the
// placeholder is first split to exactly this range (VirtualFree with MEM_PRESERVE_PLACEHOLDER
// fails, harmlessly, when it already is exactly this range).
bool map_view(char* at, uintptr_t section, uint64_t index, uint64_t pages) {
    {
        PrimTimer t(kPrimSplit);
        VirtualFree(at, pages * kPage, kMemRelease | kMemPreservePlaceholder);
    }
    void* view;
    {
        PrimTimer t(kPrimMap);
        view = MapViewOfFile3(reinterpret_cast<HANDLE>(section), kSelf, at, index * kPage, pages * kPage,
                              xmem::kMemReplacePlaceholder, kPageReadWrite, nullptr, 0);
    }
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
    owner_set(at, pages, reinterpret_cast<uint64_t>(at) | 1);
    return true;
}

// ---- Remap window ------------------------------------------------------------------------
//
// A host view cannot be unmapped in part: changing one page of a multi-page view unmaps the
// whole view and maps its other pages again (drop_view). On the console a remap is atomic for
// the pages it does not touch, so other threads may read those pages meanwhile; here they would
// fault in that window (boot s16-pool: the title read a live object at 0x5a7a1b848 while a
// scatter split the view around it; the page was mapped again by the time the fault was
// handled). xmem publishes the range it is re-placing; a vectored handler makes an access
// violation inside it wait for the window to close and then retries the instruction when the
// page is accessible again. A fault outside a window, or on a page still not accessible after
// it, goes on to the other handlers as before.
// The handler may see a fault well after its window closed: other vectored handlers run first
// (d3d12_xs's crash diagnostics log every register) and a scatter places run after run, so later
// windows follow (boot n1: five threads faulted on live objects at 0x5a7a0b000-0x5a7a1c000 that
// were mapped again moments later; only one matched the last window, the title died). So a fault
// belongs to xmem when a window covers it now, or one of the last kRecentWindows did, or the owner
// hints say the page is in one of our views; fixture xmem_window_late.c.
constinit volatile uint64_t g_window_lo = 0, g_window_hi = 0;
constexpr uint32_t kRecentWindows = 1024;
struct WindowRecord {
    volatile uint64_t lo, hi;
};
constinit WindowRecord g_recent[kRecentWindows] = {};
constinit uint32_t g_recent_next = 0;
constinit uint64_t g_window_retries = 0;

void window_open(const char* lo, const char* hi) {
    __atomic_store_n(&g_window_hi, reinterpret_cast<uint64_t>(hi), __ATOMIC_RELEASE);
    __atomic_store_n(&g_window_lo, reinterpret_cast<uint64_t>(lo), __ATOMIC_RELEASE);
}
void window_extend(const char* lo, const char* hi) {
    const uint64_t l = reinterpret_cast<uint64_t>(lo), h = reinterpret_cast<uint64_t>(hi);
    if (h > __atomic_load_n(&g_window_hi, __ATOMIC_ACQUIRE))
        __atomic_store_n(&g_window_hi, h, __ATOMIC_RELEASE);
    if (l < __atomic_load_n(&g_window_lo, __ATOMIC_ACQUIRE))
        __atomic_store_n(&g_window_lo, l, __ATOMIC_RELEASE);
}
void window_close() {
    // Only the placing thread (under g_lock) writes the ring; readers tolerate a torn record
    // (it only decides whether to look again, never what a page holds).
    WindowRecord& r = g_recent[g_recent_next++ % kRecentWindows];
    __atomic_store_n(&r.lo, uint64_t{0}, __ATOMIC_RELEASE);
    __atomic_store_n(&r.hi, __atomic_load_n(&g_window_hi, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
    __atomic_store_n(&r.lo, __atomic_load_n(&g_window_lo, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
    __atomic_store_n(&g_window_lo, uint64_t{0}, __ATOMIC_RELEASE);
    __atomic_store_n(&g_window_hi, uint64_t{0}, __ATOMIC_RELEASE);
}

bool accessible(uint64_t p, bool write) {
    BasicInformation info{};
    if (VirtualQuery(reinterpret_cast<const void*>(p), &info, sizeof info) == 0 || info.state != 0x1000)
        return false;
    const DWORD prot = info.protect & 0xff;
    if ((info.protect & 0x100) != 0 || prot == 0x01)
        return false;
    return !write || prot == 0x04 || prot == 0x08 || prot == 0x40 || prot == 0x80;
}

long window_handler(void* pointers) {
    auto** pp = static_cast<void**>(pointers);
    const auto* rec = static_cast<const uint8_t*>(pp[0]);
    if (*reinterpret_cast<const uint32_t*>(rec) != 0xC0000005u)
        return 0; // EXCEPTION_CONTINUE_SEARCH
    const uint64_t kind = *reinterpret_cast<const uint64_t*>(rec + 32);
    const uint64_t addr = *reinterpret_cast<const uint64_t*>(rec + 40);
    auto in_window = [&] {
        const uint64_t lo = __atomic_load_n(&g_window_lo, __ATOMIC_ACQUIRE);
        const uint64_t hi = __atomic_load_n(&g_window_hi, __ATOMIC_ACQUIRE);
        return addr >= lo && addr < hi;
    };
    // The fault belongs to a window when one covers the address now, or a recent one did (it may
    // have closed, and others followed, between the fault and this handler), or the page is in one
    // of our views now.
    auto recent = [&] {
        for (const WindowRecord& r : g_recent) {
            const uint64_t lo = __atomic_load_n(&r.lo, __ATOMIC_ACQUIRE);
            if (lo != 0 && addr >= lo && addr < __atomic_load_n(&r.hi, __ATOMIC_ACQUIRE))
                return true;
        }
        return false;
    };
    const uint64_t owner = owner_get(reinterpret_cast<const char*>(addr));
    if (!in_window() && !recent() && !(owner_is_view(owner) && !owner_is_hidden(owner)))
        return 0;
    // Wait until no window covers the address and the page is accessible; windows may follow
    // each other (a scatter places run after run), so one closing is not enough.
    // Without an open window the page should be back already: a short wait only (a page that
    // stays unmapped is a real fault and goes on to the other handlers).
    uint32_t idle = 0;
    for (uint32_t spins = 0; spins < 4000000 && idle < 2000; ++spins) {
        const bool open = in_window();
        idle = open ? 0 : idle + 1;
        if (!open && accessible(addr, kind == 1)) {
            const uint64_t n = __atomic_add_fetch(&g_window_retries, 1, __ATOMIC_RELAXED);
            if (should_log(n, 8))
                Line().str("xmem: access inside a remap window retried").kv("address", addr)
                    .kv("write", kind).kv("retries", n).emit();
            return -1; // EXCEPTION_CONTINUE_EXECUTION
        }
        if (spins < 64)
            __builtin_ia32_pause();
        else
            Sleep(0);
    }
    return 0; // still not accessible: a real fault (the page stays unmapped)
}

// Unmaps our view at `vbase` (keeping its placeholder) and maps again its parts outside [a, b).
// *unmap_failed tells a refused unmap (nothing changed) from a failed remap.
// Hidden pages (below) of the parts of a view that are mapped again: shown PAGE_NOACCESS again.
struct HiddenRun {
    char* at;
    uint64_t pages;
};
constexpr size_t kMaxHiddenRuns = 8192;
constinit HiddenRun g_hidden_runs[kMaxHiddenRuns] = {}; // under g_lock
constinit uint64_t g_exposed_splits = 0, g_exposed_pages = 0;

bool hide(char* at, uint64_t pages, bool hidden) {
    DWORD old = 0;
    if (!VirtualProtect(at, pages * kPage, hidden ? 0x01 /* PAGE_NOACCESS */ : kPageReadWrite, &old))
        return false;
    for (uint64_t k = 0; k < pages; ++k) {
        const uint64_t e = owner_get(at + k * kPage);
        owner_set(at + k * kPage, 1, hidden ? (e | 3) : ((e & kOwnerBaseMask) | 1));
    }
    return true;
}

bool drop_view(char* vbase, const xmem::View& v, char* a, char* b, bool* unmap_failed) {
    char* vend = vbase + v.pages * kPage;
    // The parts outside [a, b) are mapped again: on this host a page being mapped is readable as
    // zeros for a moment (Wine opens the placeholder before the section is mapped over it;
    // scratch host_window.c), so another thread reading a live object there reads zeros or
    // faults. Counted (diagnostic): XMEM splits that expose pages the title still shows.
    size_t hidden_runs = 0;
    uint64_t exposed = 0;
    for (char* p = vbase; p < vend; p += kPage) {
        if (p >= a && p < b)
            continue;
        const uint64_t e = owner_get(p);
        if (!owner_is_hidden(e)) {
            ++exposed;
            continue;
        }
        if (hidden_runs != 0 && g_hidden_runs[hidden_runs - 1].at + g_hidden_runs[hidden_runs - 1].pages * kPage == p)
            ++g_hidden_runs[hidden_runs - 1].pages;
        else if (hidden_runs < kMaxHiddenRuns)
            g_hidden_runs[hidden_runs++] = HiddenRun{p, 1};
    }
    if (exposed != 0) {
        const uint64_t n = ++g_exposed_splits;
        g_exposed_pages += exposed;
        if (should_log(n, 16))
            Line().str("xmem: split maps shown pages again").kv("view", reinterpret_cast<uint64_t>(vbase))
                .kv("view_pages", v.pages).kv("exposed", exposed).kv("splits", n)
                .kv("exposed_total", g_exposed_pages).emit();
    }
    window_extend(vbase, vend);
    BOOL unmapped;
    {
        PrimTimer t(kPrimUnmap);
        unmapped = UnmapViewOfFile2(kSelf, vbase, kMemPreservePlaceholder);
    }
    *unmap_failed = !unmapped;
    if (!unmapped)
        return false;
    g_views.erase(v.base);
    owner_set(vbase, v.pages, kOwnerPlaceholder);
    // The outer parts are mapped again before the old view's use of the section is
    // dropped, so a released section stays open for them.
    const bool left = vbase >= a || map_view(vbase, v.section, v.index, (a - vbase) / kPage);
    const bool right =
        left && (vend <= b || map_view(b, v.section, v.index + (b - vbase) / kPage, (vend - b) / kPage));
    section_view_removed(v.section);
    for (size_t r = 0; right && r < hidden_runs; ++r)
        hide(g_hidden_runs[r].at, g_hidden_runs[r].pages, true);
    return right;
}

// ---- Hidden pages --------------------------------------------------------------------------
//
// Unmapping pages inside a view of ours used to split the view: unmap it all, map the other
// pages again. The title keeps live objects in those other pages (boot n1: a scatter mapped
// 0x100 pages as one view, a later one unmapped 0xe0 of them, and five threads reading objects
// in the 0x20 that stayed faulted). Now such pages are only hidden: the view stays, the pages
// become PAGE_NOACCESS (an access faults, as on the console), the others are not touched. Showing
// the same page in that slot again makes it PAGE_READWRITE. Only a different page in the slot
// still splits the view (drop_view, which hides the hidden pages it maps again).
// Returns false (nothing changed) unless every page of [at, at + n) lies in a view of ours and
// gets either no page or the page that view already holds there.
bool hiding_enabled() {
    static constinit int state = 0; // XMEM_HIDE=0: always split (A/B control)
    if (state == 0) {
        char v[4] = {};
        state = GetEnvironmentVariableA("XMEM_HIDE", v, sizeof v) == 1 && v[0] == '0' ? 1 : 2;
        Line().str("xmem: hidden pages ").str(state == 2 ? "on" : "OFF (unmaps inside a view split it)").emit();
    }
    return state == 2;
}

bool place_in_views(char* at, size_t n, const uint64_t* numbers) {
    if (!owner_ready() || !hiding_enabled())
        return false;
    for (size_t i = 0; i < n; ++i) {
        char* page = at + i * kPage;
        const uint64_t e = owner_get(page);
        if (!owner_is_view(e))
            return false;
        xmem::View v{};
        if (!g_views.find(e & kOwnerBaseMask, v) || page >= reinterpret_cast<char*>(v.base) + v.pages * kPage)
            return false;
        const uint64_t want = numbers == nullptr ? 0 : numbers[i];
        if (want == 0)
            continue;
        uintptr_t section = 0;
        uint64_t index = 0;
        if (!g_pages.lookup(want, section, index) || section != v.section ||
            index != v.index + (reinterpret_cast<uint64_t>(page) - v.base) / kPage)
            return false;
    }
    // A view wholly unmapped is released as before (no survivors to protect).
    {
        const uint64_t e = owner_get(at);
        xmem::View v{};
        if (numbers == nullptr && g_views.find(e & kOwnerBaseMask, v) && reinterpret_cast<char*>(v.base) == at &&
            v.pages == n)
            return false;
    }
    for (size_t i = 0; i < n;) {
        const bool hidden = numbers == nullptr || numbers[i] == 0;
        size_t run = 1;
        while (i + run < n && (numbers == nullptr || numbers[i + run] == 0) == hidden)
            ++run;
        // Only pages whose state changes; a failure here leaves the earlier runs changed, which is
        // the result the title asked for in those pages.
        if (!hide(at + i * kPage, run, hidden))
            return false;
        i += run;
    }
    return true;
}

// Leaves [a, b) as placeholders: our views inside are unmapped; views reaching outside are
// unmapped and their outside parts mapped again. Anything that is neither a view of ours nor a
// placeholder (reserved region) fails with ERROR_INVALID_PARAMETER.
bool clear_range(char* a, char* b) {
    for (char* cur = a; cur < b;) {
        // Fast path: the owner hints.
        const uint64_t e = owner_get(cur);
        if (e == kOwnerPlaceholder) {
            cur += kPage;
            continue;
        }
        if ((e & 1) != 0) {
            char* vbase = reinterpret_cast<char*>(e & kOwnerBaseMask);
            xmem::View v{};
            if (g_views.find(reinterpret_cast<uint64_t>(vbase), v) && cur < vbase + v.pages * kPage) {
                bool unmap_failed = false;
                if (drop_view(vbase, v, a, b, &unmap_failed)) {
                    char* vend = vbase + v.pages * kPage;
                    cur = vend < b ? vend : b;
                    continue;
                }
                if (!unmap_failed)
                    return false; // a remap of an outer part failed: as the slow path would
            }
            owner_set(cur, 1, 0); // stale hint: ask the host about this page
        }
        // Slow path: the host's view of the page.
        BasicInformation info{};
        size_t got;
        {
            PrimTimer t(kPrimQuery);
            got = VirtualQuery(cur, &info, sizeof info);
        }
        if (got == 0)
            return false;
        char* region_end = static_cast<char*>(info.base) + info.region_size;
        if (info.type == kMemMapped) {
            char* vbase = static_cast<char*>(info.allocation_base);
            xmem::View v{};
            if (!g_views.find(reinterpret_cast<uint64_t>(vbase), v)) {
                SetLastError(kErrorInvalidParameter);
                return false;
            }
            bool unmap_failed = false;
            if (!drop_view(vbase, v, a, b, &unmap_failed))
                return false;
            char* vend = vbase + v.pages * kPage;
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

// XMEM_VIEW_PAGES=N (experiment): no view of more than N pages (default: unlimited). With 1 no
// view is ever split, so no page the title still shows is mapped again (see drop_view: on this
// host such a page reads as zeros for a moment), at the cost of one host view per page.
uint64_t max_view_pages() {
    static constinit uint64_t cap = 0;
    if (cap == 0) {
        char v[12] = {};
        const DWORD len = GetEnvironmentVariableA("XMEM_VIEW_PAGES", v, sizeof v);
        uint64_t n = 0;
        for (DWORD i = 0; i < len && v[i] >= '0' && v[i] <= '9'; ++i)
            n = n * 10 + static_cast<uint64_t>(v[i] - '0');
        cap = n != 0 ? n : ~uint64_t{0};
        if (n != 0)
            Line().str("xmem: views capped").kv("pages", n).emit();
    }
    return cap;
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
        // Pages that follow in one section, up to `end` (the placeholder's end, when known).
        auto run_to = [&](const char* end) {
            size_t run = 1;
            while (i + run < n && page + run * kPage < end && run < max_view_pages()) {
                uintptr_t s2 = 0;
                uint64_t i2 = 0;
                if (numbers[i + run] == 0 || !g_pages.lookup(numbers[i + run], s2, i2) || s2 != section ||
                    i2 != index + run)
                    break;
                ++run;
            }
            return run;
        };
        // Fast path: the owner hints say placeholder; the split and the map check it.
        if (owner_get(page) == kOwnerPlaceholder) {
            char* end = page + kPage;
            while (end < at + n * kPage && owner_get(end) == kOwnerPlaceholder)
                end += kPage;
            const size_t run = run_to(end);
            if (map_view(page, section, index, run)) {
                i += run;
                continue;
            }
            owner_set(page, 1, 0); // the hint was wrong or the run crossed placeholders: ask the host
        }
        BasicInformation info{};
        size_t got;
        {
            PrimTimer t(kPrimQuery);
            got = VirtualQuery(page, &info, sizeof info);
        }
        if (got == 0 || info.state != kMemReserveState) {
            SetLastError(kErrorInvalidParameter);
            return false;
        }
        const size_t run = run_to(static_cast<char*>(info.base) + info.region_size);
        if (!map_view(page, section, index, run))
            return false;
        i += run;
    }
    return true;
}

// Maps (null `numbers`: unmaps) n pages at `at`; logs failures. Caller holds g_lock.
constinit uint64_t g_hidden_places = 0;
bool place(char* at, size_t n, const uint64_t* numbers) {
    static constinit uint64_t failures = 0;
    const DWORD before = GetLastError();
    if (views_ready() && place_in_views(at, n, numbers)) {
        ++g_hidden_places;
        SetLastError(before);
        return true;
    }
    window_open(at, at + n * kPage);
    bool ok = views_ready() && clear_range(at, at + n * kPage) && (numbers == nullptr || map_run(at, n, numbers));
    window_close();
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
    if (reason == 1) { // DLL_PROCESS_ATTACH: xmem loads first; log the title's debug strings
        rt::install_debug_output_log();
        char v[4] = {};
        // XMEM_REMAP_WINDOW=0: no handler (negative control of the window fixture).
        if (!(GetEnvironmentVariableA("XMEM_REMAP_WINDOW", v, sizeof v) == 1 && v[0] == '0'))
            AddVectoredExceptionHandler(1, &window_handler);
    }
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
        if (at != nullptr && (r.host_kind & xmem::kMemReservePlaceholder) != 0) {
            Guard g;
            if (owner_ready())
                owner_set(static_cast<char*>(at), (size + kPage - 1) / kPage, kOwnerPlaceholder);
        }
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

// Shape of the single-page map calls (diagnostic, in the "map cost so far" line): what the page
// held before (placeholder / a view of ours / the same page already), whether it unmaps, and
// whether it continues the previous call (next address and next page of the same section).
struct MapShape {
    uint64_t fresh, remap, same, unmap, adjacent;
    char* last_at;
    uintptr_t last_section;
    uint64_t last_index;
};
constinit MapShape g_shape{};
bool note_shape(char* at, size_t n, const uint64_t* pages) {
    if (n != 1)
        return false;
    if (pages == nullptr || pages[0] == 0) {
        ++g_shape.unmap;
        return false;
    }
    uintptr_t section = 0;
    uint64_t index = 0;
    if (!g_pages.lookup(pages[0], section, index))
        return false;
    const uint64_t e = owner_get(at);
    xmem::View v{};
    if ((e & 1) != 0 && g_views.find(e & kOwnerBaseMask, v)) {
        const uint64_t off = (reinterpret_cast<uint64_t>(at) - v.base) / kPage;
        if (v.section == section && v.index + off == index)
            ++g_shape.same;
        else
            ++g_shape.remap;
    } else {
        ++g_shape.fresh;
    }
    const bool adjacent =
        at == g_shape.last_at + kPage && section == g_shape.last_section && index == g_shape.last_index + 1;
    if (adjacent)
        ++g_shape.adjacent;
    g_shape.last_at = at;
    g_shape.last_section = section;
    g_shape.last_index = index;
    return adjacent;
}

// ---- Single-page fast paths --------------------------------------------------------------
//
// (a) Exact repeat: mapping the page a slot already shows is a no-op (no host call).
// (b) Read-ahead (XMEM_PREFETCH=0 turns it off): the title's tile heap maps consecutive pages
//     of one allocation at consecutive addresses, one page per call (~99.6 % of ~55000 boot
//     calls, s16-advance), and each call is a host view whose cost grows with the number of
//     views. When a single-page map continues such a run, the following pages of the same
//     allocation (live, up to kReadAhead) are mapped in the same view wherever the owner hints
//     say placeholder; the title's next calls then hit (a). DEVIATION from the console: those
//     pages are visible before the title maps them (an access there would fault on hardware).
//     A different page or an unmap at such a slot goes through the normal path, which splits
//     the view. Tested against a model (scratch xmem_model.c: random scatter / single maps).
constexpr uint64_t kReadAhead = 64;
struct FastCounters {
    uint64_t repeats, prefetched, prefetch_views;
};
constinit FastCounters g_fast{};
bool prefetch_enabled() {
    static constinit int state = 0;
    if (state == 0) {
        char v[4] = {};
        state = GetEnvironmentVariableA("XMEM_PREFETCH", v, sizeof v) == 1 && v[0] == '0' ? 1 : 2;
        Line().str("xmem: single-page read-ahead ").str(state == 2 ? "on" : "OFF").emit();
    }
    return state == 2;
}

// True when the slot at `at` already shows page `number` through a view of ours.
bool shows_page(const char* at, uint64_t number) {
    const uint64_t e = owner_get(at);
    if (!owner_is_view(e) || owner_is_hidden(e))
        return false;
    xmem::View v{};
    uintptr_t section = 0;
    uint64_t index = 0;
    if (!g_views.find(e & kOwnerBaseMask, v) || !g_pages.lookup(number, section, index))
        return false;
    const uint64_t off = (reinterpret_cast<uint64_t>(at) - v.base) / kPage;
    return off < v.pages && v.section == section && v.index + off == index;
}

// Pages to map at `at` for a single-page request continuing a run: the request plus the live
// pages that follow it in its allocation, while the slots are hinted placeholders.
size_t read_ahead(const char* at, uint64_t number, uint64_t* out) {
    uintptr_t section = 0;
    uint64_t index = 0;
    if (!g_pages.lookup(number, section, index))
        return 0;
    size_t k = 1;
    out[0] = number;
    while (k < kReadAhead && k < max_view_pages()) {
        const uint64_t next = number + k * xmem::kFramesPerPage;
        uintptr_t s2 = 0;
        uint64_t i2 = 0;
        if (owner_get(at + k * kPage) != kOwnerPlaceholder || !g_pages.lookup(next, s2, i2) ||
            s2 != section || i2 != index + k || !g_pages.is_live(next))
            break;
        out[k++] = next;
    }
    return k;
}

// Cost of the map calls (diagnostic, always on): the boot's long frame (~30 s, near the title's
// watchdog) was sampled inside NtMapViewOfSectionEx (boot s16-peek). Each extra second of
// cumulative map time logs a summary; a single call over 50 ms logs itself.
struct MapCost {
    uint64_t calls, pages, ticks, next_report_ms = 1000;
};
constinit MapCost g_map_cost{};
constinit uint64_t g_scatter_runs = 0; // runs of the last scatter call (for the slow-call line)
int64_t qpc() {
    int64_t t = 0;
    QueryPerformanceCounter(&t);
    return t;
}
void note_map_cost(const char* what, int64_t t0, uint64_t pages) {
    static constinit int64_t freq = 0;
    if (freq == 0)
        QueryPerformanceFrequency(&freq);
    const int64_t ticks = qpc() - t0;
    const uint64_t ms = static_cast<uint64_t>(ticks * 1000 / freq);
    MapCost& c = g_map_cost; // under g_lock (callers hold the Guard)
    ++c.calls;
    c.pages += pages;
    c.ticks += static_cast<uint64_t>(ticks);
    const uint64_t total_ms = c.ticks * 1000 / static_cast<uint64_t>(freq);
    if (ms > 50)
        Line().str("xmem: slow ").str(what).kv("ms", ms).kv("pages", pages)
            .kv("runs", what[19] == 'S' ? g_scatter_runs : 1).emit();
    if (profiling() && (c.calls & 4095) == 0) {
        auto us = [&](Prim p) { return static_cast<uint64_t>(g_prim_ticks[p] * 1000000 / freq); };
        Line().str("xmem: profile").kv("calls", c.calls).kv("total_us", c.ticks * 1000000 / static_cast<uint64_t>(freq))
            .kv("query_us", us(kPrimQuery)).kv("query_n", g_prim_calls[kPrimQuery])
            .kv("split_us", us(kPrimSplit)).kv("map_us", us(kPrimMap))
            .kv("unmap_us", us(kPrimUnmap)).kv("unmap_n", g_prim_calls[kPrimUnmap]).emit();
    }
    if (total_ms >= c.next_report_ms) {
        c.next_report_ms = total_ms + 1000;
        Line().str("xmem: map cost so far").kv("calls", c.calls).kv("pages", c.pages)
            .kv("ms", total_ms).kv("fresh", g_shape.fresh).kv("remap", g_shape.remap)
            .kv("same", g_shape.same).kv("unmap", g_shape.unmap).kv("adjacent", g_shape.adjacent)
            .kv("repeats", g_fast.repeats).kv("prefetched", g_fast.prefetched).emit();
    }
}

// Maps `n` pages at `address` in place of what is shown there. Null `pages` unmaps.
// Returns `address`, or null on failure. (The return type is a hypothesis: the console
// headers are not available.)
void* XMemMapPhysicalPages(void* address, size_t n, const uint64_t* pages) {
    static constinit uint64_t calls = 0;
    if (should_log(bump(&calls), 32) || n >= 8)
        Line()
            .str("xmem: XMemMapPhysicalPages")
            .kv("address", reinterpret_cast<uint64_t>(address))
            .kv("n", n)
            .kv("pages", reinterpret_cast<uint64_t>(pages))
            .kv("page0", pages != nullptr && n != 0 ? pages[0] : 0)
            .emit();
    Guard g;
    char* at = static_cast<char*>(address);
    const bool adjacent = note_shape(at, n, pages);
    const int64_t t0 = qpc();
    bool ok;
    if (n == 1 && pages != nullptr && pages[0] != 0 && shows_page(at, pages[0])) {
        ++g_fast.repeats; // (a)
        ok = true;
    } else if (n == 1 && adjacent && pages[0] != 0 && prefetch_enabled() && owner_get(at) == kOwnerPlaceholder) {
        uint64_t run[kReadAhead];
        const size_t k = read_ahead(at, pages[0], run); // (b)
        ok = k != 0 && place(at, k, run);
        if (ok && k > 1) {
            g_fast.prefetched += k - 1;
            ++g_fast.prefetch_views;
        } else if (!ok) {
            ok = place(at, 1, pages); // as without read-ahead
        }
    } else {
        ok = place(at, n, pages);
    }
    note_map_cost("XMemMapPhysicalPages", t0, n);
    return ok ? address : nullptr;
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
    if (n >= 8) { // the tile streamer's batches (few per second): every one, with its span
        uint64_t lo = ~uint64_t{0}, hi = 0, zeros = 0;
        for (size_t i = 0; i < n; ++i) {
            const uint64_t a = reinterpret_cast<uint64_t>(addresses[i]);
            lo = a < lo ? a : lo;
            hi = a > hi ? a : hi;
            zeros += (pages == nullptr || pages[i] == 0) ? 1 : 0;
        }
        Line().str("xmem: scatter batch").kv("n", n).kv("lo", lo).kv("hi_end", hi + kPage)
            .kv("unmaps", zeros).kv("page0", pages != nullptr ? pages[0] : 0).emit();
    }
    Guard g;
    const int64_t t0 = qpc();
    // Entries whose addresses follow each other page by page are placed as one range: place()
    // clears the range once and maps pages that are also consecutive in one section as one view
    // (the per-page form cost ~0.45 ms a page: one 6720-page call took 3 s at boot, s16-mapcost).
    // The result is the same as placing each page alone: page number 0 (or null `pages`) still
    // leaves its page unmapped, and pages from different sections still get their own views.
    BOOL ok = 1;
    uint64_t runs = 0;
    for (size_t i = 0; i < n && ok;) {
        size_t run = 1;
        while (i + run < n &&
               static_cast<char*>(addresses[i + run]) == static_cast<char*>(addresses[i]) + run * kPage)
            ++run;
        if (!place(static_cast<char*>(addresses[i]), run, pages == nullptr ? nullptr : &pages[i]))
            ok = 0;
        i += run;
        ++runs;
    }
    g_scatter_runs = runs;
    note_map_cost("XMemMapPhysicalPagesScatter", t0, n);
    return ok;
}

// Host interface, not a console function: writes `size` bytes from `src` into physical pages by
// number, from byte `offset` of pages[0] on (pages[offset / 64 KiB] gets the first byte), as the
// console's DirectStorage writes a request whose destination is a list of physical pages
// (XCRDAPI.dll, option bit 21). Independent of where (or whether) the pages are mapped: each page
// is written through a view of its own section. Fails (ERROR_INVALID_PARAMETER, nothing more
// written) at the first page number that is not an allocated page.
BOOL XMemHostWritePhysicalPages(const uint64_t* pages, uint64_t offset, const void* src, size_t size) {
    if (pages == nullptr || (src == nullptr && size != 0)) {
        SetLastError(kErrorInvalidParameter);
        return 0;
    }
    const auto* s = static_cast<const char*>(src);
    for (uint64_t k = offset / kPage, at = offset % kPage; size != 0; ++k, at = 0) {
        const size_t n = size < kPage - at ? size : static_cast<size_t>(kPage - at);
        void* view = nullptr;
        {
            Guard g; // a page being freed meanwhile is the caller's error, as on the console
            uintptr_t section = 0;
            uint64_t index = 0;
            if (!g_pages.is_live(pages[k]) || !g_pages.lookup(pages[k], section, index)) {
                Line().str("xmem: XMemHostWritePhysicalPages: not an allocated page").kv("k", k)
                    .kv("page", pages[k]).emit();
                SetLastError(kErrorInvalidParameter);
                return 0;
            }
            // The view keeps the section alive until it is unmapped, whatever happens to the handle.
            view = MapViewOfFile3(reinterpret_cast<HANDLE>(section), kSelf, nullptr, index * kPage, kPage, 0,
                                  kPageReadWrite, nullptr, 0);
        }
        if (view == nullptr)
            return 0;
        __builtin_memcpy(static_cast<char*>(view) + at, s, n);
        UnmapViewOfFile2(kSelf, view, 0);
        s += n;
        size -= n;
    }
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
