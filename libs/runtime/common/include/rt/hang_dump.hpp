// In-process stack dump of every thread, for diagnosing hangs (a thread waiting forever shows up
// from the Linux side only as a Wine syscall, without its PE frames).
//
// start_hang_dump() reads RT_HANG_DUMP_SECONDS; when set to N > 0 it starts a thread that waits
// N seconds, then suspends each other thread of the process in turn, reads its context and walks
// its stack with the PE unwind tables (RtlLookupFunctionEntry / RtlVirtualUnwind; frames without
// unwind data are treated as leaf frames), prints up to 24 frames as `module_base+offset`, and
// resumes it. One dump per process. Diagnostic only: the output goes to stderr through rt::Line.
#pragma once

#include <rt/diag.hpp>

extern "C" {
__declspec(dllimport) rt::DWORD GetEnvironmentVariableA(const char*, char*, rt::DWORD);
__declspec(dllimport) rt::HANDLE CreateToolhelp32Snapshot(rt::DWORD, rt::DWORD);
__declspec(dllimport) rt::BOOL Thread32First(rt::HANDLE, void*);
__declspec(dllimport) rt::BOOL Thread32Next(rt::HANDLE, void*);
__declspec(dllimport) rt::HANDLE OpenThread(rt::DWORD, rt::BOOL, rt::DWORD);
__declspec(dllimport) rt::DWORD SuspendThread(rt::HANDLE);
__declspec(dllimport) rt::DWORD ResumeThread(rt::HANDLE);
__declspec(dllimport) rt::BOOL GetThreadContext(rt::HANDLE, void*);
__declspec(dllimport) rt::DWORD GetCurrentProcessId();
__declspec(dllimport) rt::DWORD GetCurrentThreadId();
__declspec(dllimport) void Sleep(rt::DWORD);
__declspec(dllimport) rt::HANDLE CreateThread(void*, size_t, rt::DWORD (*)(void*), void*, rt::DWORD,
                                              rt::DWORD*);
__declspec(dllimport) void* RtlLookupFunctionEntry(uint64_t, uint64_t*, void*);
__declspec(dllimport) void* RtlVirtualUnwind(rt::DWORD, uint64_t, uint64_t, void*, void*, void**,
                                             uint64_t*, void*);
__declspec(dllimport) rt::BOOL CloseHandle(rt::HANDLE);
}

namespace rt {

namespace hang_dump_detail {

// THREADENTRY32 (28 bytes).
struct ThreadEntry {
    DWORD size, usage, thread_id, owner_process_id;
    long base_priority, delta_priority;
    DWORD flags;
};

// AMD64 CONTEXT: 1232 bytes, 16-byte aligned. Offsets from winnt.h.
struct alignas(16) Context {
    unsigned char bytes[1232];
};
constexpr unsigned kContextFlags = 0x30, kRsp = 0x98, kRip = 0xf8;
constexpr DWORD kContextControlInteger = 0x00100003; // CONTEXT_AMD64 | CONTROL | INTEGER

inline uint64_t& reg(Context& c, unsigned at) {
    return *reinterpret_cast<uint64_t*>(c.bytes + at);
}

inline void dump_thread(DWORD tid) {
    HANDLE t = OpenThread(0x0002 | 0x0008 | 0x0010 /* SUSPEND_RESUME | GET_CONTEXT | QUERY */, 0,
                          tid);
    if (t == nullptr)
        return;
    static Context ctx; // one dump at a time (single dumping thread)
    for (auto& b : ctx.bytes)
        b = 0;
    *reinterpret_cast<DWORD*>(ctx.bytes + kContextFlags) = kContextControlInteger;
    if (SuspendThread(t) == static_cast<DWORD>(-1)) {
        CloseHandle(t);
        return;
    }
    Line l;
    l.str("hang-dump: thread ").hex(tid);
    if (GetThreadContext(t, &ctx)) {
        for (int frame = 0; frame < 24; ++frame) {
            const uint64_t rip = reg(ctx, kRip);
            if (rip == 0)
                break;
            uint64_t base = 0;
            void* fn = RtlLookupFunctionEntry(rip, &base, nullptr);
            l.str(frame == 0 ? " frames=" : ",");
            if (base != 0)
                l.hex(base).str("+").hex(rip - base);
            else
                l.hex(rip);
            if (fn != nullptr) {
                void* handler_data = nullptr;
                uint64_t establisher = 0;
                RtlVirtualUnwind(0, base, rip, fn, &ctx, &handler_data, &establisher, nullptr);
            } else {
                // Leaf frame: the return address is at the stack pointer.
                uint64_t& rsp = reg(ctx, kRsp);
                if (rsp == 0)
                    break;
                reg(ctx, kRip) = *reinterpret_cast<const uint64_t*>(rsp);
                rsp += 8;
            }
        }
    } else {
        l.str(" (no context)");
    }
    ResumeThread(t);
    CloseHandle(t);
    l.emit();
}

inline DWORD dump_main(void* seconds) {
    Sleep(static_cast<DWORD>(reinterpret_cast<uintptr_t>(seconds)) * 1000);
    const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(0x4 /* TH32CS_SNAPTHREAD */, 0);
    if (snap == reinterpret_cast<HANDLE>(-1))
        return 0;
    Line().str("hang-dump: begin").emit();
    ThreadEntry e{};
    e.size = sizeof e;
    for (BOOL ok = Thread32First(snap, &e); ok; ok = Thread32Next(snap, &e))
        if (e.owner_process_id == pid && e.thread_id != self)
            dump_thread(e.thread_id);
    CloseHandle(snap);
    Line().str("hang-dump: end").emit();
    return 0;
}

} // namespace hang_dump_detail

inline void start_hang_dump() {
    static constinit bool started = false;
    if (started)
        return;
    started = true;
    char value[16];
    const DWORD n = GetEnvironmentVariableA("RT_HANG_DUMP_SECONDS", value, sizeof value);
    if (n == 0 || n >= sizeof value)
        return;
    uintptr_t seconds = 0;
    for (DWORD i = 0; i < n && value[i] >= '0' && value[i] <= '9'; ++i)
        seconds = seconds * 10 + static_cast<uintptr_t>(value[i] - '0');
    if (seconds == 0)
        return;
    Line().str("hang-dump: armed").kv("seconds", seconds).emit();
    CreateThread(nullptr, 0, &hang_dump_detail::dump_main, reinterpret_cast<void*>(seconds), 0, nullptr);
}

} // namespace rt
