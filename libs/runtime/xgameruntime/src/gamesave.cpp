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
//   [13] XGameSaveGetContainerInfo(provider, containerName, context, callback): (our provider, a
//       name, a context, a callback) at the call site (boot s13). A container is a folder under
//       the provider folder (its blobs will be files in it); the callback runs only for one that
//       exists, with XGameSaveContainerInfo (public header) counted from its files; none needs a
//       sync. A name outside letters, digits and . _ - (up to 255 characters) stops with a
//       diagnostic rather than guess how the console maps it to storage.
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
__declspec(dllimport) void* FindFirstFileW(const wchar_t*, void*);
__declspec(dllimport) rt::BOOL FindNextFileW(void*, void*);
__declspec(dllimport) rt::BOOL FindClose(void*);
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

struct FindData { // WIN32_FIND_DATAW (FILETIMEs are pairs of DWORDs: 4-byte aligned)
    rt::DWORD attributes;
    rt::DWORD created[2], accessed[2], written[2];
    rt::DWORD size_high, size_low, reserved0, reserved1;
    wchar_t name[260];
    wchar_t alt[14];
};
static_assert(sizeof(FindData) == 592);

struct ContainerInfo { // XGameSaveContainerInfo
    const char* name;
    const char* display_name;
    uint32_t blob_count;
    uint64_t total_size;
    int64_t last_modified; // time_t
    bool needs_sync;
};
using ContainerCallback = bool (*)(const ContainerInfo*, void*);

bool valid_container_name(const char* n) {
    uint32_t len = 0;
    for (; n[len] != 0; ++len) {
        const char c = n[len];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '.' || c == '_' || c == '-';
        if (!ok || len >= 255)
            return false;
    }
    return len != 0 && !(len <= 2 && n[0] == '.'); // not "." or ".."
}

// FILETIME (100 ns since 1601) to time_t.
int64_t to_time_t(uint32_t low, uint32_t high) {
    const uint64_t ft = (uint64_t{high} << 32) | low;
    return ft < 116444736000000000ull ? 0 : static_cast<int64_t>((ft - 116444736000000000ull) / 10000000ull);
}

HRESULT get_container_info(const Object* self, const SaveProvider* p, const char* name,
                           void* context, ContainerCallback callback) {
    void* caller = __builtin_return_address(0);
    static constinit uint64_t calls = 0;
    log_call(self, 13, "XGameSaveGetContainerInfo", &calls, caller, reinterpret_cast<uint64_t>(p),
             reinterpret_cast<uint64_t>(name), reinterpret_cast<uint64_t>(callback));
    if (p == nullptr || p->magic != kProviderMagic || name == nullptr || callback == nullptr)
        return kInvalidArg;
    if (!valid_container_name(name))
        rt::stub("xgameruntime.dll", "XGameSaveGetContainerInfo (container name outside the safe set)",
                 caller, reinterpret_cast<uint64_t>(name), 0, 0, 0);
    wchar_t pattern[kPath] = {};
    uint32_t at = 0;
    for (; p->path[at] != 0; ++at)
        pattern[at] = p->path[at];
    if (!append(pattern, &at, name, true) || !append(pattern, &at, "\\*", false))
        return kInvalidArg;
    FindData fd{};
    void* find = FindFirstFileW(pattern, &fd);
    Line().str("xgameruntime: XGameSaveGetContainerInfo name=\"").str(name).str("\" ")
        .str(find == reinterpret_cast<void*>(-1) ? "(no such container: callback not called)" : "(exists)").emit();
    if (find == reinterpret_cast<void*>(-1))
        return kOk;
    ContainerInfo info{name, name, 0, 0, 0, false};
    do {
        if ((fd.attributes & 0x10) != 0) // folders ("." and "..")
            continue;
        ++info.blob_count;
        info.total_size += (uint64_t{fd.size_high} << 32) | fd.size_low;
        const int64_t t = to_time_t(fd.written[0], fd.written[1]);
        if (t > info.last_modified)
            info.last_modified = t;
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    callback(&info, context);
    return kOk;
}

} // namespace

void setup_gamesave(void** vt) {
    vt[13] = reinterpret_cast<void*>(&get_container_info);
    vt[4] = reinterpret_cast<void*>(&initialize_async);
    vt[5] = reinterpret_cast<void*>(&initialize_result);
    vt[6] = reinterpret_cast<void*>(&close_provider);
}

} // namespace xgr
