// Game saves (XGameSave.h by the reference study; signatures from the public GDK header): the
// runtime's game-save area. Our own implementation (MIT); VIctory (GPL-3) was studied for the
// slot order only.
//
// Storage: a host folder given by the launcher, XGR_GAMESAVE_ROOT (a Windows path such as U:\,
// a drive mapped to a writable host folder). A provider is the folder <root>\<xuid in 16 hex
// digits>\<configurationId>\; containers and blobs will be files under it. This layer never
// syncs with a cloud: syncOnDemand is recorded only. Without XGR_GAMESAVE_ROOT the
// initialization stops with a diagnostic (no storage is configured; answering an error the
// title may not expect would hide that).
//
// Implemented, each confirmed at the title's call site (boot s13):
//   [4] XGameSaveInitializeProviderAsync(user, configurationId, syncOnDemand, XAsyncBlock*): the
//       folders are created by the call's DoWork on the block's queue.
// Following the public signature until the title calls them:
//   [5] XGameSaveInitializeProviderResult(XAsyncBlock*, XGameSaveProviderHandle*)
//   [6] XGameSaveCloseProvider(provider)
// Every other slot is a diagnostic stop.
#include <rt/com.hpp>
#include <rt/diag.hpp>

#include "providers.hpp"
#include "xasync.hpp"

extern "C" {
__declspec(dllimport) rt::DWORD GetEnvironmentVariableW(const wchar_t*, wchar_t*, rt::DWORD);
__declspec(dllimport) rt::BOOL CreateDirectoryW(const wchar_t*, void*);
__declspec(dllimport) rt::DWORD GetFileAttributesW(const wchar_t*);
__declspec(dllimport) rt::DWORD GetLastError();
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
}

namespace xgr {
namespace {

using namespace rt::com;
using rt::Line;

constexpr uint32_t kPath = 260;
constexpr uint32_t kProviderMagic = 0x56534753; // "SGSV"
struct SaveProvider {
    uint32_t magic;
    bool sync_on_demand;
    uint64_t xuid;
    wchar_t path[kPath]; // ends with a backslash
};

// Appends ASCII `s` to `p` at `*at`; false when it does not fit or is not plain ASCII.
bool append(wchar_t* p, uint32_t* at, const char* s, bool path_safe) {
    for (; *s != 0; ++s) {
        const unsigned char c = static_cast<unsigned char>(*s);
        if (c < 0x20 || c > 0x7e || (path_safe && (c == '\\' || c == '/' || c == ':' || c == '*' ||
                                                   c == '?' || c == '"' || c == '<' || c == '>' ||
                                                   c == '|')))
            return false;
        if (*at + 1 >= kPath)
            return false;
        p[(*at)++] = static_cast<wchar_t>(c);
    }
    p[*at] = 0;
    return true;
}

bool make_dir(const wchar_t* p) {
    if (CreateDirectoryW(p, nullptr))
        return true;
    return GetLastError() == 183 /* ERROR_ALREADY_EXISTS */ &&
           (GetFileAttributesW(p) & 0x10 /* FILE_ATTRIBUTE_DIRECTORY */) != 0;
}

struct InitCall {
    SaveProvider* provider;
};

HRESULT init_provider(uint32_t op, const AsyncProviderData* d) {
    auto* call = static_cast<InitCall*>(d->context);
    switch (op) {
    case kOpBegin:
        return async_schedule(d->async, 0);
    case kOpDoWork: {
        SaveProvider* p = call->provider;
        // Create <root>\<xuid>\ then <root>\<xuid>\<config>\ (the root itself must exist).
        uint32_t n = 0;
        while (p->path[n] != 0)
            ++n;
        bool ok = true;
        for (uint32_t i = 3; ok && i < n; ++i) // skip "X:\"
            if (p->path[i] == L'\\') {
                p->path[i] = 0;
                ok = make_dir(p->path);
                p->path[i] = L'\\';
            }
        Line l;
        l.str("xgameruntime: game-save provider folder ").str(ok ? "ready" : "NOT CREATED");
        l.kv("xuid", p->xuid).kv("error", ok ? 0 : GetLastError());
        l.emit();
        async_complete(d->async, ok ? kOk : static_cast<HRESULT>(0x80070005) /* access denied */,
                       sizeof(SaveProvider*));
        return kOk;
    }
    case kOpGetResult:
        *static_cast<SaveProvider**>(d->buffer) = call->provider;
        call->provider = nullptr; // handed to the title
        return kOk;
    case kOpCleanup:
        if (call->provider != nullptr)
            HeapFree(GetProcessHeap(), 0, call->provider);
        HeapFree(GetProcessHeap(), 0, call);
        return kOk;
    default:
        return kOk;
    }
}

HRESULT initialize_async(const Object* self, const void* user, const char* config, bool sync,
                         AsyncBlock* block) {
    void* caller = __builtin_return_address(0);
    static constinit uint64_t calls = 0;
    log_call(self, 4, "XGameSaveInitializeProviderAsync", &calls, caller,
             reinterpret_cast<uint64_t>(user), reinterpret_cast<uint64_t>(config), sync);
    if (!is_local_user(user) || config == nullptr || block == nullptr)
        return kInvalidArg;
    wchar_t root[kPath] = {};
    const rt::DWORD rn = GetEnvironmentVariableW(L"XGR_GAMESAVE_ROOT", root, kPath);
    if (rn == 0 || rn >= kPath - 1)
        rt::stub("xgameruntime.dll",
                 "XGameSaveInitializeProviderAsync (no game-save storage: XGR_GAMESAVE_ROOT unset)",
                 caller, reinterpret_cast<uint64_t>(user), reinterpret_cast<uint64_t>(config), sync, 0);
    auto* p = static_cast<SaveProvider*>(HeapAlloc(GetProcessHeap(), 0x8, sizeof(SaveProvider)));
    auto* call = static_cast<InitCall*>(HeapAlloc(GetProcessHeap(), 0x8, sizeof(InitCall)));
    if (p == nullptr || call == nullptr)
        return kOutOfMemory;
    p->magic = kProviderMagic;
    p->sync_on_demand = sync;
    p->xuid = local_user_xuid();
    uint32_t at = 0;
    for (; root[at] != 0; ++at)
        p->path[at] = root[at];
    if (at == 0 || p->path[at - 1] != L'\\')
        p->path[at++] = L'\\';
    char xuid[17] = {};
    for (int i = 0; i < 16; ++i)
        xuid[i] = "0123456789abcdef"[(p->xuid >> (60 - 4 * i)) & 0xf];
    const bool ok = append(p->path, &at, xuid, true) && append(p->path, &at, "\\", false) &&
                    append(p->path, &at, config, true) && append(p->path, &at, "\\", false);
    Line l;
    l.str("xgameruntime: XGameSaveInitializeProviderAsync config=\"");
    char shown[65] = {};
    for (uint32_t i = 0; i < 64 && config[i] != 0; ++i)
        shown[i] = config[i] >= 0x20 && config[i] < 0x7f ? config[i] : '?';
    l.str(shown);
    l.str("\"").kv("sync_on_demand", sync).str(ok ? "" : " REFUSED (path)").emit();
    if (!ok) {
        HeapFree(GetProcessHeap(), 0, p);
        HeapFree(GetProcessHeap(), 0, call);
        return kInvalidArg;
    }
    call->provider = p;
    return async_begin(block, call, reinterpret_cast<const void*>(&initialize_async),
                       "XGameSaveInitializeProviderAsync", &init_provider);
}

HRESULT initialize_result(const Object* self, AsyncBlock* block, SaveProvider** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 5, "XGameSaveInitializeProviderResult", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(block), reinterpret_cast<uint64_t>(out));
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    return async_get_result(block, reinterpret_cast<const void*>(&initialize_async),
                            sizeof(SaveProvider*), out, nullptr);
}

void close_provider(const Object* self, SaveProvider* p) {
    static constinit uint64_t calls = 0;
    log_call(self, 6, "XGameSaveCloseProvider", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(p));
    if (p == nullptr || p->magic != kProviderMagic)
        rt::stub("xgameruntime.dll", "XGameSaveCloseProvider (not a provider)",
                 __builtin_return_address(0), reinterpret_cast<uint64_t>(p), 0, 0, 0);
    p->magic = 0;
    HeapFree(GetProcessHeap(), 0, p);
}

} // namespace

void setup_gamesave(void** vt) {
    vt[4] = reinterpret_cast<void*>(&initialize_async);
    vt[5] = reinterpret_cast<void*>(&initialize_result);
    vt[6] = reinterpret_cast<void*>(&close_provider);
}

} // namespace xgr
