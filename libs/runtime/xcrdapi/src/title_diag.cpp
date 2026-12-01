// Opt-in diagnostics for the title's streaming code (nothing here changes a request's result).
//
//   XCRDAPI_INT3_DUMP=1     on the first title int3 (an assert in the main image), log the raw
//                           stack (XCRDAPI_INT3_DUMP_QWORDS, default 80 qwords from rsp) and the
//                           first 8 qwords behind every stack slot that points to readable
//                           memory. The title's file-read planner asserts on a partial read of a
//                           compressed archive chunk (boots s16-advance/-window/-again); its
//                           callers keep the streaming entry and the request's tagged state only
//                           in saved registers, which this dump recovers.
//   XCRDAPI_TRACE=lo:hi     log every request whose file offset range or destination range
//                           meets [lo, hi) (hex), at enqueue and at completion.
#include <rt/diag.hpp>

#include "storage.hpp"

extern "C" {
__declspec(dllimport) rt::DWORD GetEnvironmentVariableA(const char*, char*, rt::DWORD);
__declspec(dllimport) void* AddVectoredExceptionHandler(rt::DWORD, long (*)(void*));
__declspec(dllimport) rt::DWORD GetCurrentThreadId();
struct XcrdDiagMemInfo {
    void* base;
    void* allocation_base;
    rt::DWORD allocation_protect;
    uint16_t partition;
    size_t region_size;
    rt::DWORD state, protect, type;
};
__declspec(dllimport) size_t VirtualQuery(const void*, XcrdDiagMemInfo*, size_t);
}

namespace ds {
namespace {

bool parse_hex(const char*& s, uint64_t* out) {
    uint64_t v = 0;
    const char* start = s;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        s += 2;
    for (;; ++s) {
        const char c = *s;
        const int d = c >= '0' && c <= '9'   ? c - '0'
                      : c >= 'a' && c <= 'f' ? c - 'a' + 10
                      : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                             : -1;
        if (d < 0)
            break;
        v = v << 4 | static_cast<uint64_t>(d);
    }
    *out = v;
    return s != start;
}

bool readable(uint64_t p, size_t bytes) {
    XcrdDiagMemInfo m{};
    if (p < 0x10000 || p >= 0x800000000000ull ||
        VirtualQuery(reinterpret_cast<void*>(p), &m, sizeof m) != sizeof m)
        return false;
    const rt::DWORD prot = m.protect & 0xff;
    const bool ok_prot = prot == 0x02 || prot == 0x04 || prot == 0x08 || prot == 0x20 ||
                         prot == 0x40 || prot == 0x80;
    return m.state == 0x1000 && ok_prot && (m.protect & 0x100) == 0 &&
           p + bytes <= reinterpret_cast<uint64_t>(m.base) + m.region_size;
}

constinit uint32_t g_dumped = 0;
constinit unsigned g_qwords = 80;

long int3_handler(void* pointers) {
    auto* const* ep = static_cast<void* const*>(pointers);
    const auto* rec = static_cast<const uint8_t*>(ep[0]);
    const auto* ctx = static_cast<const uint8_t*>(ep[1]);
    auto reg = [&](unsigned off) { return *reinterpret_cast<const uint64_t*>(ctx + off); };
    uint64_t base = 0, end = 0;
    rt::main_image(base, end);
    const uint32_t code = *reinterpret_cast<const uint32_t*>(rec);
    const uint64_t rip = reg(0xf8), rsp = reg(0x98);
    if (code != 0x80000003u || rip < base || rip >= end ||
        __atomic_exchange_n(&g_dumped, 1, __ATOMIC_RELAXED) != 0)
        return 0; // EXCEPTION_CONTINUE_SEARCH
    rt::Line().str("XCRDAPI.dll: int3-dump title int3").kv("rip", rip).kv("exe_base", base)
        .kv("rsp", rsp).kv("thread", GetCurrentThreadId()).kv("qwords", g_qwords).emit();
    if (!readable(rsp, g_qwords * 8))
        return 0;
    const auto* stack = reinterpret_cast<const uint64_t*>(rsp);
    for (unsigned i = 0; i < g_qwords; i += 4) {
        rt::Line l;
        l.str("XCRDAPI.dll: int3-dump stack+").hex_digits(i * 8, 4).str(":");
        for (unsigned k = i; k < i + 4 && k < g_qwords; ++k)
            l.str(" ").hex(stack[k]);
        l.emit();
    }
    for (unsigned i = 0; i < g_qwords; ++i) {
        // Tagged pointers (bits 61-63 and 0-2 used as tags by the streamer) are also followed.
        const uint64_t raw = stack[i];
        const uint64_t untagged = raw & 0x1ffffffffffffff8ull;
        const uint64_t p = readable(raw, 64) ? raw : readable(untagged, 64) ? untagged : 0;
        if (p == 0)
            continue;
        rt::Line l;
        l.str("XCRDAPI.dll: int3-dump [stack+").hex_digits(i * 8, 4).str("]=").hex(p).str(" ->");
        const auto* q = reinterpret_cast<const uint64_t*>(p);
        for (unsigned k = 0; k < 8; ++k)
            l.str(" ").hex(q[k]);
        l.emit();
    }
    return 0;
}

constinit bool g_trace = false;
constinit uint64_t g_trace_lo = 0, g_trace_hi = 0;

} // namespace

void setup_title_diag() {
    char v[64] = {};
    const rt::DWORD n = GetEnvironmentVariableA("XCRDAPI_INT3_DUMP", v, sizeof v);
    if (n == 1 && v[0] == '1') {
        char q[16] = {};
        const rt::DWORD qn = GetEnvironmentVariableA("XCRDAPI_INT3_DUMP_QWORDS", q, sizeof q);
        uint64_t count = 0;
        const char* s = q;
        if (qn > 0 && qn < sizeof q && parse_hex(s, &count) && count >= 4 && count <= 1024)
            g_qwords = static_cast<unsigned>(count);
        AddVectoredExceptionHandler(1, int3_handler);
        rt::Line().str("XCRDAPI.dll: int3-dump armed").kv("qwords", g_qwords).emit();
    }
    char t[64] = {};
    const rt::DWORD tn = GetEnvironmentVariableA("XCRDAPI_TRACE", t, sizeof t);
    const char* s = t;
    uint64_t lo = 0, hi = 0;
    if (tn > 0 && tn < sizeof t && parse_hex(s, &lo) && *s++ == ':' && parse_hex(s, &hi) && lo < hi) {
        g_trace_lo = lo;
        g_trace_hi = hi;
        g_trace = true;
        rt::Line().str("XCRDAPI.dll: trace armed").kv("lo", lo).kv("hi", hi).emit();
    }
}

constinit const void* g_trace_file = nullptr;
void trace_note_open(uint64_t open_index, const void* file) {
    char t[24] = {};
    const rt::DWORD tn = GetEnvironmentVariableA("XCRDAPI_TRACE_FILE", t, sizeof t);
    uint64_t want = 0;
    for (rt::DWORD i = 0; i < tn && t[i] >= '0' && t[i] <= '9'; ++i)
        want = want * 10 + static_cast<uint64_t>(t[i] - '0');
    if (tn != 0 && want == open_index) {
        g_trace_file = file;
        rt::Line().str("XCRDAPI.dll: trace armed for file").kv("open", open_index)
            .kv("file", reinterpret_cast<uint64_t>(file)).emit();
    }
}

bool trace_hit(const Request& r) {
    if (g_trace_file != nullptr && r.source == g_trace_file && !(r.options & kMemory))
        return true;
    if (!g_trace)
        return false;
    auto meets = [](uint64_t a, uint64_t bytes) {
        return bytes != 0 && a < g_trace_hi && a + bytes > g_trace_lo;
    };
    const auto dest = reinterpret_cast<uint64_t>(r.destination);
    return meets(r.offset, r.source_size) || meets(dest, r.destination_size);
}

void trace_request(const char* what, const Request& r, const void* queue, HRESULT hr) {
    rt::Line ln;
    ln.str("XCRDAPI.dll: trace ").str(what)
        .kv("queue", reinterpret_cast<uint64_t>(queue))
        .kv("thread", GetCurrentThreadId())
        .kv("source", reinterpret_cast<uint64_t>(r.source))
        .kv("offset", r.offset)
        .kv("source_size", r.source_size)
        .kv("destination", reinterpret_cast<uint64_t>(r.destination))
        .kv("destination_size", r.destination_size)
        .kv("options", r.options)
        .kv("tag", r.tag)
        .kv("hr", static_cast<uint32_t>(hr));
    // At completion of a traced read: the first destination bytes (memory destinations only).
    if (what[0] == 'd' && r.destination != nullptr && !(r.options & kDestinationPages) && r.destination_size >= 16) {
        const auto* b = static_cast<const uint32_t*>(r.destination);
        ln.str(" data:");
        for (unsigned i = 0; i < 4; ++i)
            ln.str(" ").hex_digits(b[i], 8);
    }
    ln.emit();
}

} // namespace ds
