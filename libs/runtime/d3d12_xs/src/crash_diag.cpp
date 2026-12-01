// Crash diagnostics: a vectored exception handler that logs the first access violations with the
// registers and the first 8 qwords behind each register that points to readable memory, and
// says when such a pointer is one of our live resources or a released one (tombstone mode). It
// only logs: the exception goes on to the title's and Wine's handlers unchanged.
#include <rt/diag.hpp>

#include "objects.hpp"
#include "vk_backend.hpp"

extern "C" {
struct MemInfo {
    void* base;
    void* allocation_base;
    rt::DWORD allocation_protect;
    uint16_t partition;
    size_t region_size;
    rt::DWORD state, protect, type;
};
__declspec(dllimport) size_t VirtualQuery(const void*, MemInfo*, size_t);
__declspec(dllimport) void* AddVectoredExceptionHandler(uint32_t, long (*)(void*));
__declspec(dllimport) rt::BOOL VirtualProtect(void*, size_t, rt::DWORD, rt::DWORD*);
__declspec(dllimport) rt::DWORD GetEnvironmentVariableA(const char*, char*, rt::DWORD);
__declspec(dllimport) rt::DWORD GetCurrentThreadId();
__declspec(dllimport) rt::DWORD GetCurrentProcessId();
__declspec(dllimport) void* CreateToolhelp32Snapshot(rt::DWORD, rt::DWORD);
__declspec(dllimport) rt::BOOL Thread32First(void*, void*);
__declspec(dllimport) rt::BOOL Thread32Next(void*, void*);
__declspec(dllimport) void* OpenThread(rt::DWORD, rt::BOOL, rt::DWORD);
__declspec(dllimport) rt::DWORD SuspendThread(void*);
__declspec(dllimport) rt::DWORD ResumeThread(void*);
__declspec(dllimport) rt::BOOL GetThreadContext(void*, void*);
__declspec(dllimport) rt::BOOL CloseHandle(void*);
__declspec(dllimport) void Sleep(rt::DWORD);
__declspec(dllimport) rt::BOOL GetModuleHandleExA(rt::DWORD, const void*, void**);
__declspec(dllimport) rt::DWORD GetModuleFileNameA(void*, char*, rt::DWORD);
__declspec(dllimport) int QueryPerformanceCounter(int64_t*);
__declspec(dllimport) int QueryPerformanceFrequency(int64_t*);
__declspec(dllimport) void* CreateThread(void*, size_t, rt::DWORD (*)(void*), void*, rt::DWORD, rt::DWORD*);
}

extern "C" char __ImageBase; // this module's load address (lld-link)

namespace d3d {
namespace {

using rt::Line;

bool readable(uint64_t p, size_t bytes) {
    MemInfo m{};
    if (p < 0x10000 || VirtualQuery(reinterpret_cast<void*>(p), &m, sizeof m) != sizeof m)
        return false;
    const rt::DWORD prot = m.protect & 0xff;
    const bool ok_prot = prot == 0x02 || prot == 0x04 || prot == 0x08 || prot == 0x20 ||
                         prot == 0x40 || prot == 0x80;
    return m.state == 0x1000 && ok_prot && (m.protect & 0x100) == 0 &&
           p + bytes <= reinterpret_cast<uint64_t>(m.base) + m.region_size;
}

constinit uint32_t g_reported = 0;

// D3D12XS_RESOURCE_WATCH=1 (with D3D12XS_RESOURCE_POOL=1): resource pages are read-only; a write
// into an object's header (the first 40 bytes: vtable, names, iid, magic, which nothing writes
// after creation) is logged with the writer; then the page is made writable for one instruction
// (trap flag) and read-only again. Writes elsewhere in the object pass silently the same way.
constinit int g_watch = 0;
constinit void* g_unprotected = nullptr; // the page to protect again after the single step
constinit rt::DWORD g_unprotected_thread = 0;
constinit uint32_t g_header_writes = 0;

long watch(const uint8_t* rec, uint8_t* ctx) {
    const uint32_t code = *reinterpret_cast<const uint32_t*>(rec);
    auto& rip = *reinterpret_cast<uint64_t*>(ctx + 0xf8);
    auto& eflags = *reinterpret_cast<uint32_t*>(ctx + 0x44);
    if (code == 0x80000004u && g_unprotected != nullptr &&
        g_unprotected_thread == GetCurrentThreadId()) { // single step after the write
        rt::DWORD old = 0;
        VirtualProtect(g_unprotected, 0x1000, 0x02, &old);
        g_unprotected = nullptr;
        eflags &= ~0x100u;
        return -1; // EXCEPTION_CONTINUE_EXECUTION
    }
    if (code != 0xc0000005u)
        return 0;
    const auto* info = reinterpret_cast<const uint64_t*>(rec + 0x20);
    const uint64_t page = info[1] & ~uint64_t{0xfff};
    if (info[0] != 1 || !resource_is_live(reinterpret_cast<const void*>(page)))
        return 0;
    if (info[1] - page < 40 && __atomic_fetch_add(&g_header_writes, 1, __ATOMIC_RELAXED) < 8) {
        const auto* sp = reinterpret_cast<const uint64_t*>(*reinterpret_cast<const uint64_t*>(ctx + 0x98));
        Line l;
        l.str("d3d12_xs.dll: resource-watch WRITE INTO A RESOURCE HEADER")
            .kv("resource", page).kv("offset", info[1] - page).kv("writer_rip", rip)
            .kv("thread", GetCurrentThreadId()).str(" stack:");
        for (unsigned i = 0; i < 12; ++i)
            l.str(" ").hex(sp[i]);
        l.emit();
    }
    rt::DWORD old = 0;
    VirtualProtect(reinterpret_cast<void*>(page), 0x1000, 0x04, &old);
    g_unprotected = reinterpret_cast<void*>(page);
    g_unprotected_thread = GetCurrentThreadId();
    eflags |= 0x100u; // trap after this one instruction
    return -1;
}

// Every other thread of the process: its rip and the code-like addresses on its stack (the title's
// image 0x140000000..0x14b000000, or a DLL above 0x6fff00000000). Logged when the title's hang
// watchdog writes to address 0 (exe+0x142215c35): where the stalled threads wait.
struct ThreadEntry { // THREADENTRY32
    rt::DWORD size, usage, thread, process;
    long base_priority, delta_priority;
    rt::DWORD flags;
};
void dump_threads() {
    void* snap = CreateToolhelp32Snapshot(0x4 /* TH32CS_SNAPTHREAD */, 0);
    if (snap == reinterpret_cast<void*>(-1))
        return;
    const rt::DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    ThreadEntry e{};
    e.size = sizeof e;
    alignas(16) static uint8_t ctx[1232];
    for (bool ok = Thread32First(snap, &e); ok; ok = Thread32Next(snap, &e)) {
        if (e.process != pid || e.thread == self)
            continue;
        void* t = OpenThread(0x1fffff /* THREAD_ALL_ACCESS */, 0, e.thread);
        if (t == nullptr)
            continue;
        if (SuspendThread(t) != 0xffffffffu) {
            __builtin_memset(ctx, 0, sizeof ctx);
            *reinterpret_cast<uint32_t*>(ctx + 0x30) = 0x100003; // CONTEXT_AMD64 | CONTROL | INTEGER
            if (GetThreadContext(t, ctx)) {
                const uint64_t rip = *reinterpret_cast<uint64_t*>(ctx + 0xf8);
                const uint64_t rsp = *reinterpret_cast<uint64_t*>(ctx + 0x98);
                Line l;
                l.str("d3d12_xs.dll: hang-dump thread").kv("tid", e.thread).kv("rip", rip).str(" stack:");
                unsigned shown = 0;
                // Our DLLs load below 0x6fffff100000 here (ntdll / kernel32 / wine above), the title
                // at 0x140000000: those frames say where the thread waits.
                for (unsigned i = 0; i < 2048 && shown < 24 && readable(rsp + 8 * i, 8); ++i) {
                    const uint64_t v = reinterpret_cast<const uint64_t*>(rsp)[i];
                    if ((v >= 0x140000000ull && v < 0x14b000000ull) || (v >= 0x6ffffe000000ull && v < 0x6fffff100000ull)) {
                        l.str(" ").hex(v);
                        ++shown;
                    }
                }
                l.emit();
            }
            ResumeThread(t);
        }
        CloseHandle(t);
    }
    CloseHandle(snap);
}

long handler(void* pointers) {
    auto* const* ep = static_cast<void* const*>(pointers);
    const auto* rec = static_cast<const uint8_t*>(ep[0]);
    auto* ctx = static_cast<uint8_t*>(ep[1]);
    if (g_watch == 2) {
        const long w = watch(rec, ctx);
        if (w != 0)
            return w;
    }
    const uint32_t code = *reinterpret_cast<const uint32_t*>(rec);
    const auto* info = reinterpret_cast<const uint64_t*>(rec + 0x20);
    auto reg = [&](unsigned off) { return *reinterpret_cast<const uint64_t*>(ctx + off); };
    // A title int3 (its asserts: boot s16-window, exe+0x144ffd879, a partial read of a compressed
    // archive chunk) gets the same register dump, every register, and a stack hint.
    const bool title_break = code == 0x80000003u && reg(0xf8) >= 0x140000000ull && reg(0xf8) < 0x14b000000ull;
    if ((code != 0xc0000005u && !title_break) || __atomic_fetch_add(&g_reported, 1, __ATOMIC_RELAXED) >= 4)
        return 0; // EXCEPTION_CONTINUE_SEARCH
    if (title_break) {
        Line l;
        l.str("d3d12_xs.dll: crash-diag title breakpoint").kv("rip", reg(0xf8)).kv("rsp", reg(0x98))
            .kv("rbp", reg(0xa0)).kv("r10", reg(0xc8)).kv("r11", reg(0xd0)).kv("r12", reg(0xd8))
            .kv("r15", reg(0xf0));
        rt::stack_hint(l, reinterpret_cast<const void*>(reg(0x98)), 96);
        l.emit();
        static const struct { const char* name; unsigned off; } more[] = {
            {"rbp", 0xa0}, {"r12", 0xd8}, {"r15", 0xf0}};
        for (const auto& r : more) {
            const uint64_t v = reg(r.off);
            if (!readable(v, 64))
                continue;
            Line m;
            m.str("d3d12_xs.dll: crash-diag ").str(r.name).kv("value", v).str(" ->");
            const auto* q = reinterpret_cast<const uint64_t*>(v);
            for (unsigned i = 0; i < 8; ++i)
                m.str(" ").hex(q[i]);
            m.emit();
        }
    }
    if (reg(0xf8) == 0x142215c35ull && info[1] == 0) {
        Line().str("d3d12_xs.dll: the title's hang watchdog fired (exe+0x142215c35): threads now")
            .kv("import_lock_owner", import_lock_owner()).kv("queue_lock_owner", vkb::queue_lock_owner())
            .kv("d3d12_xs_base", reinterpret_cast<uint64_t>(&__ImageBase)) // symbolize: PDB at 0x180000000
            .str(" present stage: ").str(present_stage() ? present_stage() : "(not presenting)")
            .emit();
        {
            uint32_t tid = 0;
            const char* stage = create_stage(&tid);
            Line().str("d3d12_xs.dll: placed-resource creation stage: ").str(stage ? stage : "(none)")
                .kv("thread", tid).emit();
        }
        dump_threads();
        srv_census_dump(); // a run ended by the watchdog still reports what it created
    }
    if (!title_break)
        Line().str("d3d12_xs.dll: crash-diag access violation")
            .kv("rip", reg(0xf8)).kv("kind", info[0]).kv("address", info[1]).emit();
    static const struct { const char* name; unsigned off; } regs[] = {
        {"rax", 0x78}, {"rcx", 0x80}, {"rdx", 0x88}, {"rbx", 0x90}, {"rsi", 0xa8}, {"rdi", 0xb0},
        {"r8", 0xb8},  {"r9", 0xc0},  {"r13", 0xe0}, {"r14", 0xe8}};
    for (const auto& r : regs) {
        const uint64_t v = reg(r.off);
        Line l;
        l.str("d3d12_xs.dll: crash-diag ").str(r.name).kv("value", v);
        if (resource_is_live(reinterpret_cast<const void*>(v)))
            l.str(" (a live ID3D12Resource of ours)");
        if (readable(v, 64)) {
            l.str(" ->");
            const auto* q = reinterpret_cast<const uint64_t*>(v);
            for (unsigned i = 0; i < 8; ++i)
                l.str(" ").hex(q[i]);
            const uint64_t vt = q[0];
            if (readable(vt, 8 * 12))
                l.str(" | [0][11]=").hex(reinterpret_cast<const uint64_t*>(vt)[11]);
        }
        l.emit();
        if (resource_is_live(reinterpret_cast<const void*>(v)) && readable(v - 128, 128)) {
            Line b;
            b.str("d3d12_xs.dll: crash-diag   128 bytes before it:");
            const auto* q = reinterpret_cast<const uint64_t*>(v - 128);
            for (unsigned i = 0; i < 16; ++i)
                b.str(" ").hex(q[i]);
            b.emit();
        }
    }
    return 0;
}

// Frame-stall sampler (diagnostic, D3D12XS_STALL_SAMPLER=1): when no present happened for 5 s,
// samples every thread's rip once a second and logs the threads that are not in a wait (rip
// outside the system-call stubs), so the code a long frame spends its time in can be found. The
// title has a frame watchdog (exe+0x142215c35 after about 30 s); boot s15 measured a 29 s frame.
constinit volatile int64_t g_last_present = 0;
constinit int64_t g_qpc_freq = 0;

// D3D12XS_STALL_PEEK=addr:len[,addr:len...] (hex, diagnostic, with the sampler): at each stall
// sample, the qwords of each range of the title's memory are logged; a qword that points at
// printable ASCII in committed memory is shown as that string too (stage tables often hold
// names). Reads only committed, readable pages.
struct PeekRange {
    uint64_t address;
    uint32_t bytes;
    bool deref;      // "@ptr+off:len": the qword at `address`, plus `offset`
    uint64_t offset;
};
constinit PeekRange g_peek[8] = {};
constinit uint32_t g_peek_count = 0;

void parse_peek() {
    char v[256] = {};
    const rt::DWORD n = GetEnvironmentVariableA("D3D12XS_STALL_PEEK", v, sizeof v);
    uint64_t cur = 0, addr = 0, off = 0;
    bool have_addr = false, deref = false, in_off = false;
    for (rt::DWORD i = 0; i <= n && i < sizeof v; ++i) {
        const char c = i < n ? v[i] : ',';
        if (c == 'x' || c == 'X') {
            cur = 0; // "0x" prefix
        } else if (c == '@') {
            deref = true;
        } else if (c == '+') {
            addr = cur;
            in_off = true;
            cur = 0;
        } else if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
            cur = cur * 16 + static_cast<uint64_t>(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
        } else if (c == ':') {
            if (in_off)
                off = cur;
            else
                addr = cur;
            have_addr = true;
            cur = 0;
        } else if (c == ',') {
            if (have_addr && cur != 0 && g_peek_count < 8)
                g_peek[g_peek_count++] =
                    PeekRange{addr, static_cast<uint32_t>(cur > 0x400 ? 0x400 : cur), deref, off};
            have_addr = deref = in_off = false;
            cur = off = 0;
        }
    }
}

void peek_ranges() {
    for (uint32_t r = 0; r < g_peek_count; ++r) {
        const PeekRange& pr = g_peek[r];
        uint64_t start = pr.address;
        if (pr.deref) {
            if (!readable(pr.address, 8)) {
                Line().str("d3d12_xs.dll: stall peek").kv("pointer_at", pr.address).str(" (not readable)").emit();
                continue;
            }
            start = *reinterpret_cast<const uint64_t*>(pr.address) + pr.offset;
            Line().str("d3d12_xs.dll: stall peek").kv("pointer_at", pr.address).kv("plus", pr.offset)
                .kv("start", start).emit();
        }
        for (uint32_t off = 0; off < pr.bytes; off += 32) {
            const uint64_t at = start + off;
            if (!readable(at, 32)) {
                Line().str("d3d12_xs.dll: stall peek").kv("at", at).str(" (not readable)").emit();
                break;
            }
            const auto* q = reinterpret_cast<const uint64_t*>(at);
            Line l;
            l.str("d3d12_xs.dll: stall peek").kv("at", at).str(":");
            for (unsigned i = 0; i < 4; ++i) {
                l.str(" ").hex_digits(q[i], 16);
                if (q[i] >= 0x140000000ull && readable(q[i], 24)) {
                    const auto* c = reinterpret_cast<const unsigned char*>(q[i]);
                    unsigned k = 0;
                    while (k < 24 && c[k] >= 0x20 && c[k] < 0x7f)
                        ++k;
                    if (k >= 4 && (k == 24 || c[k] == 0)) {
                        char s[25] = {};
                        for (unsigned j = 0; j < k; ++j)
                            s[j] = static_cast<char>(c[j]);
                        l.str("(\"").str(s).str("\")");
                    }
                }
            }
            l.emit();
        }
    }
}
// D3D12XS_THREAD_SAMPLE_MS=N (diagnostic): every N ms (at least 1000) all threads are dumped
// (dump_threads), presents or not: for a state where frames keep coming but the title does not
// move on (boot s16-readahead: black frames after the legal notices).
constinit int64_t g_sample_ms = 0;
rt::DWORD __stdcall stall_sampler(void*) {
    int64_t last_sample = 0;
    for (;;) {
        Sleep(1000);
        int64_t now = 0;
        QueryPerformanceCounter(&now);
        if (g_sample_ms != 0 && (now - last_sample) * 1000 / g_qpc_freq >= g_sample_ms) {
            last_sample = now;
            Line().str("d3d12_xs.dll: periodic thread sample").emit();
            dump_threads();
            peek_ranges();
        }
        const int64_t last = g_last_present;
        if (last == 0)
            continue;
        const int64_t ms = (now - last) * 1000 / g_qpc_freq;
        if (ms < 5000)
            continue;
        static constinit int64_t dumped_for = 0;
        if (ms >= 10000 && dumped_for != last) { // one full dump per stall
            dumped_for = last;
            Line().str("d3d12_xs.dll: stall dump").kv("ms_since_present", static_cast<uint64_t>(ms)).emit();
            dump_threads();
            continue;
        }
        if (ms % 5000 >= 1000) // a busy-thread sample every 5 s
            continue;
        peek_ranges();
        void* snap = CreateToolhelp32Snapshot(0x4 /* TH32CS_SNAPTHREAD */, 0);
        if (snap == reinterpret_cast<void*>(-1))
            continue;
        const rt::DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
        ThreadEntry e{};
        e.size = sizeof e;
        alignas(16) static uint8_t ctx[1232];
        Line l;
        l.str("d3d12_xs.dll: stall sample").kv("ms_since_present", static_cast<uint64_t>(ms)).str(" busy:");
        for (bool ok = Thread32First(snap, &e); ok; ok = Thread32Next(snap, &e)) {
            if (e.process != pid || e.thread == self)
                continue;
            void* t = OpenThread(0x1fffff, 0, e.thread);
            if (t == nullptr)
                continue;
            if (SuspendThread(t) != 0xffffffffu) {
                __builtin_memset(ctx, 0, sizeof ctx);
                *reinterpret_cast<uint32_t*>(ctx + 0x30) = 0x100003;
                if (GetThreadContext(t, ctx)) {
                    const uint64_t rip = *reinterpret_cast<uint64_t*>(ctx + 0xf8);
                    if (rip < 0x6ffffff40000ull || rip >= 0x6ffffff60000ull) { // not a syscall stub
                        l.str(" ").hex(e.thread).str(":").hex(rip);
                        void* module = nullptr;
                        char name[260] = {};
                        if (GetModuleHandleExA(6 /* FROM_ADDRESS | UNCHANGED_REFCOUNT */,
                                               reinterpret_cast<const void*>(rip), &module) &&
                            GetModuleFileNameA(module, name, sizeof name) != 0) {
                            const char* base = name;
                            for (const char* q = name; *q != 0; ++q)
                                if (*q == '\\' || *q == '/')
                                    base = q + 1;
                            l.str("(").str(base).str("+").hex(rip - reinterpret_cast<uint64_t>(module)).str(")");
                        }
                    }
                }
                ResumeThread(t);
            }
            CloseHandle(t);
        }
        CloseHandle(snap);
        l.emit();
    }
}

} // namespace

void note_present() {
    int64_t now = 0;
    QueryPerformanceCounter(&now);
    g_last_present = now;
}

void crash_diag_setup() {
    char v[4] = {};
    g_watch = GetEnvironmentVariableA("D3D12XS_RESOURCE_WATCH", v, sizeof v) == 1 && v[0] == '1' ? 2 : 1;
    AddVectoredExceptionHandler(1, &handler);
    char w[4] = {};
    char ms[12] = {};
    const rt::DWORD msn = GetEnvironmentVariableA("D3D12XS_THREAD_SAMPLE_MS", ms, sizeof ms);
    for (rt::DWORD i = 0; i < msn && ms[i] >= '0' && ms[i] <= '9'; ++i)
        g_sample_ms = g_sample_ms * 10 + (ms[i] - '0');
    if (g_sample_ms != 0 && g_sample_ms < 1000)
        g_sample_ms = 1000;
    if ((GetEnvironmentVariableA("D3D12XS_STALL_SAMPLER", w, sizeof w) == 1 && w[0] == '1') || g_sample_ms != 0) {
        QueryPerformanceFrequency(&g_qpc_freq);
        parse_peek();
        CreateThread(nullptr, 0, &stall_sampler, nullptr, 0, nullptr);
    }
}

void resource_watch_protect(void* page) {
    if (g_watch != 2)
        return;
    rt::DWORD old = 0;
    VirtualProtect(page, 0x1000, 0x02 /* PAGE_READONLY */, &old);
}

} // namespace d3d
