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
//   [14]..[29] containers, blobs and updates: see the section before setup_gamesave.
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
__declspec(dllimport) void* CreateFileW(const wchar_t*, rt::DWORD, rt::DWORD, void*, rt::DWORD, rt::DWORD, void*);
__declspec(dllimport) rt::BOOL ReadFile(void*, void*, rt::DWORD, rt::DWORD*, void*);
__declspec(dllimport) rt::BOOL WriteFile(void*, const void*, rt::DWORD, rt::DWORD*, void*);
__declspec(dllimport) rt::BOOL CloseHandle(void*);
__declspec(dllimport) rt::BOOL DeleteFileW(const wchar_t*);
__declspec(dllimport) rt::BOOL MoveFileExW(const wchar_t*, const wchar_t*, rt::DWORD);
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

// Blob names are kept as the title gives them (it writes "Save Game Header", exe .rdata
// 0x14677e1da, into its "Player" container once the legal terms are confirmed, boot t9-terms).
// Refused with E_INVALIDARG (never a stop): empty, longer than kMaxBlobName, a control
// character, a path separator, "." or "..".
constexpr uint32_t kMaxBlobName = 255;
// Longest host file name of a blob: the temporary "<name>%tmp" still fits a 255-char component.
constexpr uint32_t kMaxBlobFile = 251;

bool valid_blob_name(const char* n) {
    uint32_t len = 0;
    for (; n[len] != 0; ++len) {
        const auto c = static_cast<unsigned char>(n[len]);
        if (c < 0x20 || c == 0x7f || c == '/' || c == '\\' || len >= kMaxBlobName)
            return false;
    }
    return len != 0 && !(n[0] == '.' && (len == 1 || (len == 2 && n[1] == '.')));
}

// A blob is the file whose name is the blob name with every byte outside letters, digits,
// . _ - and space, every '%', and a leading or trailing space or dot (Windows drops those from
// file names) written as %XX (upper-case hex). The mapping is reversible and leaves names of
// that set unchanged ("Save Game Header" stays the file "Save Game Header"). False when the file
// name would exceed kMaxBlobFile.
bool blob_file_name(const char* n, char* out) {
    uint32_t len = 0, at = 0;
    while (n[len] != 0)
        ++len;
    for (uint32_t i = 0; i < len; ++i) {
        const auto c = static_cast<unsigned char>(n[i]);
        const bool edge = (i == 0 || i + 1 == len) && (c == ' ' || c == '.');
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                           c == '.' || c == '_' || c == '-' || c == ' ';
        if (at + (plain && !edge ? 1 : 3) > kMaxBlobFile)
            return false;
        if (plain && !edge) {
            out[at++] = static_cast<char>(c);
        } else {
            out[at++] = '%';
            out[at++] = "0123456789ABCDEF"[c >> 4];
            out[at++] = "0123456789ABCDEF"[c & 15];
        }
    }
    out[at] = 0;
    return true;
}

// The blob name of file name `f`; false when `f` is not the file name of a valid blob name (a
// temporary "%tmp" file, a non-canonical escape, a file put there by something else).
bool blob_name_of_file(const char* f, char* out) {
    uint32_t at = 0;
    const auto hex = [](char c) {
        return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    };
    for (uint32_t i = 0; f[i] != 0; ++i) {
        if (at >= kMaxBlobName)
            return false;
        if (f[i] != '%') {
            out[at++] = f[i];
            continue;
        }
        const int hi = hex(f[i + 1]), lo = hi < 0 ? -1 : hex(f[i + 2]);
        if (lo < 0)
            return false;
        out[at++] = static_cast<char>(hi * 16 + lo);
        i += 2;
    }
    out[at] = 0;
    char again[kMaxBlobFile + 1];
    if (!valid_blob_name(out) || !blob_file_name(out, again))
        return false;
    for (uint32_t i = 0;; ++i) {
        if (again[i] != f[i])
            return false;
        if (f[i] == 0)
            return true;
    }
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

// ---- containers, blobs and updates ------------------------------------------------------------
//
// [14] XGameSaveEnumerateContainerInfo(provider, context, callback)
// [15] XGameSaveEnumerateContainerInfoByName(provider, prefix, context, callback)
// [16] XGameSaveCreateContainer(provider, name, XGameSaveContainerHandle*)
// [17] XGameSaveCloseContainer(container)
// [18] XGameSaveEnumerateBlobInfo(container, context, callback)
// [19] XGameSaveEnumerateBlobInfoByName(container, prefix, context, callback)
// [20] XGameSaveReadBlobData(container, const char** names, uint32_t* count, size_t size,
//      XGameSaveBlob* blobs)
// [21] XGameSaveReadBlobDataAsync(container, const char** names, uint32_t count, XAsyncBlock*)
// [22] XGameSaveReadBlobDataResult(XAsyncBlock*, size_t size, XGameSaveBlob* blobs, uint32_t* count)
// [23] XGameSaveCreateUpdate(container, displayName, XGameSaveUpdateHandle*)
// [24] XGameSaveCloseUpdate(update)
// [25] XGameSaveSubmitBlobWrite(update, name, const uint8_t* data, size_t size)
// [26] XGameSaveSubmitBlobDelete(update, name)
// [27] XGameSaveSubmitUpdate(update)   [28] ...Async(update, XAsyncBlock*)   [29] ...Result(block)
// Slot order from the public XGameSave.h function order (VIctory's table agrees; studied for the
// order only). Storage: a container is the folder <provider>\<name>\, created when its first update
// is submitted (as the console creates it on submit); a blob is a file in it. A submitted update
// writes each blob to <file>%tmp and moves it over the blob, then deletes the deleted blobs: one
// blob is replaced atomically, the update as a whole is not (LIMITATION). Blob names map to file
// names reversibly (blob_file_name); container names outside letters, digits and . _ - stop with
// a diagnostic (the console's mapping is unknown).

constexpr uint32_t kContainerMagic = 0x4e544347; // "GCTN"
constexpr uint32_t kUpdateMagic = 0x44505547;    // "GUPD"
constexpr HRESULT kBlobNotFound = static_cast<HRESULT>(0x80830008);  // E_GS_BLOB_NOT_FOUND
constexpr HRESULT kBufferTooSmall = static_cast<HRESULT>(0x8007007A); // HRESULT_FROM_WIN32(122)
constexpr HRESULT kFail = static_cast<HRESULT>(0x80004005);

struct SaveContainer {
    uint32_t magic;
    const SaveProvider* provider;
    char name[256];
    wchar_t path[kPath]; // <provider>\<name>\ (ends with a backslash)
};

struct BlobInfo { // XGameSaveBlobInfo
    const char* name;
    uint32_t size;
};
struct Blob { // XGameSaveBlob
    BlobInfo info;
    uint8_t* data;
};
static_assert(sizeof(Blob) == 24);
using BlobCallback = bool (*)(const BlobInfo*, void*);

struct UpdateOp {
    char name[256];
    uint8_t* data; // null: delete
    size_t size;
};
constexpr uint32_t kMaxOps = 64;
struct SaveUpdate {
    uint32_t magic;
    SaveContainer* container;
    uint32_t count;
    bool overflow;
    UpdateOp ops[kMaxOps];
};

bool valid_container(const SaveContainer* c) {
    return c != nullptr && c->magic == kContainerMagic;
}
bool valid_update(const SaveUpdate* u) {
    return u != nullptr && u->magic == kUpdateMagic;
}

// ASCII name from a UTF-16 file name; false when it is not plain ASCII of the container set.
bool narrow_name(const wchar_t* w, char* out, uint32_t cap) {
    uint32_t i = 0;
    for (; w[i] != 0; ++i) {
        if (i + 1 >= cap || w[i] > 0x7e)
            return false;
        out[i] = static_cast<char>(w[i]);
    }
    out[i] = 0;
    return valid_container_name(out);
}

// Blob name from a UTF-16 file name of a container folder; false when it is not one of ours.
bool blob_name_of_wide(const wchar_t* w, char* out) {
    char f[kMaxBlobFile + 1];
    uint32_t i = 0;
    for (; w[i] != 0; ++i) {
        if (i >= kMaxBlobFile || w[i] > 0x7e)
            return false;
        f[i] = static_cast<char>(w[i]);
    }
    f[i] = 0;
    return blob_name_of_file(f, out);
}

bool starts_with(const char* s, const char* prefix) {
    if (prefix == nullptr)
        return true;
    for (; *prefix != 0; ++prefix, ++s)
        if (*s != *prefix)
            return false;
    return true;
}

// Path of <dir><name><suffix>.
bool path_of(const wchar_t* dir, const char* name, const char* suffix, wchar_t* out) {
    uint32_t at = 0;
    for (; dir[at] != 0; ++at) {
        if (at + 1 >= kPath)
            return false;
        out[at] = dir[at];
    }
    out[at] = 0;
    return append(out, &at, name, true) && (suffix == nullptr || append(out, &at, suffix, false));
}

// The FindFirstFileW pattern <dir>* (the wildcard is not a name: it skips the name check).
bool pattern_of(const wchar_t* dir, wchar_t* out) {
    uint32_t at = 0;
    for (; dir[at] != 0; ++at) {
        if (at + 1 >= kPath)
            return false;
        out[at] = dir[at];
    }
    out[at] = 0;
    return append(out, &at, "*", false);
}

// Counts the blobs (files) of the container folder `dir` (ends with a backslash).
void container_stats(const wchar_t* dir, ContainerInfo* info) {
    wchar_t pattern[kPath] = {};
    if (!pattern_of(dir, pattern))
        return;
    FindData fd{};
    void* find = FindFirstFileW(pattern, &fd);
    if (find == reinterpret_cast<void*>(-1))
        return;
    do {
        if ((fd.attributes & 0x10) != 0)
            continue;
        ++info->blob_count;
        info->total_size += (uint64_t{fd.size_high} << 32) | fd.size_low;
        const int64_t t = to_time_t(fd.written[0], fd.written[1]);
        if (t > info->last_modified)
            info->last_modified = t;
    } while (FindNextFileW(find, &fd));
    FindClose(find);
}

HRESULT enumerate_containers(const SaveProvider* p, const char* prefix, void* context,
                             ContainerCallback callback, const char* what, void* caller) {
    if (p == nullptr || p->magic != kProviderMagic || callback == nullptr)
        return kInvalidArg;
    wchar_t pattern[kPath] = {};
    if (!pattern_of(p->path, pattern))
        return kInvalidArg;
    FindData fd{};
    void* find = FindFirstFileW(pattern, &fd);
    uint32_t reported = 0, skipped = 0;
    if (find != reinterpret_cast<void*>(-1)) {
        do {
            if ((fd.attributes & 0x10) == 0 || fd.name[0] == L'.')
                continue;
            char name[256];
            if (!narrow_name(fd.name, name, sizeof name)) {
                ++skipped; // not made by this layer
                continue;
            }
            if (!starts_with(name, prefix))
                continue;
            wchar_t dir[kPath] = {};
            if (!path_of(p->path, name, "\\", dir))
                continue;
            ContainerInfo info{name, name, 0, 0, 0, false};
            container_stats(dir, &info);
            ++reported;
            if (!callback(&info, context))
                break;
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    Line().str("xgameruntime: ").str(what).str(": ").dec(reported).str(" container(s) reported")
        .kv("skipped", skipped).kv("caller", reinterpret_cast<uint64_t>(caller)).emit();
    return kOk;
}

HRESULT enumerate_container_info(const Object* self, const SaveProvider* p, void* context,
                                 ContainerCallback callback) {
    static constinit uint64_t calls = 0;
    void* caller = __builtin_return_address(0);
    log_call(self, 14, "XGameSaveEnumerateContainerInfo", &calls, caller,
             reinterpret_cast<uint64_t>(p), reinterpret_cast<uint64_t>(context),
             reinterpret_cast<uint64_t>(callback));
    return enumerate_containers(p, nullptr, context, callback, "XGameSaveEnumerateContainerInfo", caller);
}

HRESULT enumerate_container_info_by_name(const Object* self, const SaveProvider* p,
                                         const char* prefix, void* context,
                                         ContainerCallback callback) {
    static constinit uint64_t calls = 0;
    void* caller = __builtin_return_address(0);
    log_call(self, 15, "XGameSaveEnumerateContainerInfoByName", &calls, caller,
             reinterpret_cast<uint64_t>(p), reinterpret_cast<uint64_t>(prefix),
             reinterpret_cast<uint64_t>(callback));
    return enumerate_containers(p, prefix, context, callback, "XGameSaveEnumerateContainerInfoByName", caller);
}

HRESULT create_container(const Object* self, const SaveProvider* p, const char* name,
                         SaveContainer** out) {
    static constinit uint64_t calls = 0;
    void* caller = __builtin_return_address(0);
    log_call(self, 16, "XGameSaveCreateContainer", &calls, caller, reinterpret_cast<uint64_t>(p),
             reinterpret_cast<uint64_t>(name), reinterpret_cast<uint64_t>(out));
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (p == nullptr || p->magic != kProviderMagic || name == nullptr)
        return kInvalidArg;
    if (!valid_container_name(name))
        rt::stub("xgameruntime.dll", "XGameSaveCreateContainer (container name outside the safe set)",
                 caller, reinterpret_cast<uint64_t>(name), 0, 0, 0);
    auto* c = static_cast<SaveContainer*>(HeapAlloc(GetProcessHeap(), 0x8, sizeof(SaveContainer)));
    if (c == nullptr)
        return kOutOfMemory;
    c->magic = kContainerMagic;
    c->provider = p;
    for (uint32_t i = 0; name[i] != 0; ++i)
        c->name[i] = name[i];
    if (!path_of(p->path, name, "\\", c->path)) {
        HeapFree(GetProcessHeap(), 0, c);
        return kInvalidArg;
    }
    Line().str("xgameruntime: XGameSaveCreateContainer name=\"").str(name).str("\"").emit();
    *out = c;
    return kOk;
}

void close_container(const Object* self, SaveContainer* c) {
    static constinit uint64_t calls = 0;
    log_call(self, 17, "XGameSaveCloseContainer", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(c));
    if (!valid_container(c))
        rt::stub("xgameruntime.dll", "XGameSaveCloseContainer (not a container)",
                 __builtin_return_address(0), reinterpret_cast<uint64_t>(c), 0, 0, 0);
    c->magic = 0;
    HeapFree(GetProcessHeap(), 0, c);
}

HRESULT enumerate_blobs(const SaveContainer* c, const char* prefix, void* context,
                        BlobCallback callback, const char* what, void* caller) {
    if (!valid_container(c) || callback == nullptr)
        return kInvalidArg;
    wchar_t pattern[kPath] = {};
    if (!pattern_of(c->path, pattern))
        return kInvalidArg;
    FindData fd{};
    void* find = FindFirstFileW(pattern, &fd);
    uint32_t reported = 0;
    if (find != reinterpret_cast<void*>(-1)) {
        do {
            char name[kMaxBlobName + 1];
            // An interrupted write ("<file>%tmp") is not a blob file name: skipped.
            if ((fd.attributes & 0x10) != 0 || !blob_name_of_wide(fd.name, name))
                continue;
            if (!starts_with(name, prefix))
                continue;
            BlobInfo info{name, fd.size_low};
            ++reported;
            if (!callback(&info, context))
                break;
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    Line().str("xgameruntime: ").str(what).str(" container=\"").str(c->name).str("\": ")
        .dec(reported).str(" blob(s) reported").kv("caller", reinterpret_cast<uint64_t>(caller)).emit();
    return kOk;
}

HRESULT enumerate_blob_info(const Object* self, const SaveContainer* c, void* context,
                            BlobCallback callback) {
    static constinit uint64_t calls = 0;
    void* caller = __builtin_return_address(0);
    log_call(self, 18, "XGameSaveEnumerateBlobInfo", &calls, caller, reinterpret_cast<uint64_t>(c),
             reinterpret_cast<uint64_t>(context), reinterpret_cast<uint64_t>(callback));
    return enumerate_blobs(c, nullptr, context, callback, "XGameSaveEnumerateBlobInfo", caller);
}

HRESULT enumerate_blob_info_by_name(const Object* self, const SaveContainer* c, const char* prefix,
                                    void* context, BlobCallback callback) {
    static constinit uint64_t calls = 0;
    void* caller = __builtin_return_address(0);
    log_call(self, 19, "XGameSaveEnumerateBlobInfoByName", &calls, caller,
             reinterpret_cast<uint64_t>(c), reinterpret_cast<uint64_t>(prefix),
             reinterpret_cast<uint64_t>(callback));
    return enumerate_blobs(c, prefix, context, callback, "XGameSaveEnumerateBlobInfoByName", caller);
}

// Opens blob `name` of `c` for reading; its size in *size. Null when it does not exist.
void* open_blob(const SaveContainer* c, const char* name, uint32_t* size) {
    wchar_t path[kPath] = {};
    char file[kMaxBlobFile + 1];
    if (!blob_file_name(name, file) || !path_of(c->path, file, nullptr, path))
        return nullptr;
    FindData fd{};
    void* find = FindFirstFileW(path, &fd);
    if (find == reinterpret_cast<void*>(-1))
        return nullptr;
    FindClose(find);
    if ((fd.attributes & 0x10) != 0 || fd.size_high != 0)
        return nullptr;
    void* h = CreateFileW(path, 0x80000000u, 1, nullptr, 3, 0, nullptr);
    if (h == reinterpret_cast<void*>(-1))
        return nullptr;
    *size = fd.size_low;
    return h;
}

// Reads the named blobs into `buffer` laid out as `count` XGameSaveBlob records, then each
// blob's name and data. With buffer == null, only measures: *needed is the size that holds them.
// A missing blob is E_GS_BLOB_NOT_FOUND (the read fails as a whole).
HRESULT read_blobs(const SaveContainer* c, const char* const* names, uint32_t count, size_t size,
                   Blob* buffer, size_t* needed) {
    if (!valid_container(c) || names == nullptr || count == 0)
        return kInvalidArg;
    size_t at = sizeof(Blob) * count;
    for (uint32_t i = 0; i < count; ++i) {
        if (names[i] == nullptr || !valid_blob_name(names[i]))
            return kInvalidArg;
        uint32_t bytes = 0;
        void* h = open_blob(c, names[i], &bytes);
        if (h == nullptr)
            return kBlobNotFound;
        uint32_t n = 0;
        while (names[i][n] != 0)
            ++n;
        const size_t name_at = at;
        const size_t data_at = (name_at + n + 1 + 7) & ~size_t{7};
        at = data_at + bytes;
        if (buffer != nullptr) {
            if (at > size) {
                CloseHandle(h);
                return kBufferTooSmall;
            }
            auto* base = reinterpret_cast<uint8_t*>(buffer);
            char* nm = reinterpret_cast<char*>(base + name_at);
            for (uint32_t k = 0; k <= n; ++k)
                nm[k] = names[i][k];
            rt::DWORD got = 0;
            const bool ok = bytes == 0 || (ReadFile(h, base + data_at, bytes, &got, nullptr) && got == bytes);
            buffer[i] = Blob{BlobInfo{nm, bytes}, base + data_at};
            if (!ok) {
                CloseHandle(h);
                return kFail;
            }
        }
        CloseHandle(h);
    }
    if (needed != nullptr)
        *needed = at;
    return kOk;
}

HRESULT read_blob_data(const Object* self, const SaveContainer* c, const char* const* names,
                       uint32_t* count, size_t size, Blob* blobs) {
    static constinit uint64_t calls = 0;
    log_call(self, 20, "XGameSaveReadBlobData", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(c), count != nullptr ? *count : 0, size);
    if (count == nullptr || blobs == nullptr)
        return kPointer;
    size_t needed = 0;
    const HRESULT hr = read_blobs(c, names, *count, size, blobs, &needed);
    Line().str("xgameruntime: XGameSaveReadBlobData").kv("blobs", *count).kv("bytes", needed)
        .kv("hr", static_cast<uint32_t>(hr)).emit();
    return hr;
}

struct ReadCall {
    const SaveContainer* container;
    uint32_t count;
    char** names; // copies: the title's array need not outlive the call
    size_t needed;
};

void free_read_call(ReadCall* r) {
    if (r->names != nullptr) {
        for (uint32_t i = 0; i < r->count; ++i)
            if (r->names[i] != nullptr)
                HeapFree(GetProcessHeap(), 0, r->names[i]);
        HeapFree(GetProcessHeap(), 0, r->names);
    }
    HeapFree(GetProcessHeap(), 0, r);
}

HRESULT read_provider(uint32_t op, const AsyncProviderData* d) {
    auto* r = static_cast<ReadCall*>(d->context);
    switch (op) {
    case kOpBegin:
        return async_schedule(d->async, 0);
    case kOpDoWork: {
        const HRESULT hr = read_blobs(r->container, r->names, r->count, 0, nullptr, &r->needed);
        Line().str("xgameruntime: XGameSaveReadBlobDataAsync DoWork").kv("blobs", r->count)
            .kv("bytes", r->needed).kv("hr", static_cast<uint32_t>(hr)).emit();
        async_complete(d->async, hr, hr == kOk ? r->needed : 0);
        return kOk;
    }
    case kOpGetResult:
        return read_blobs(r->container, r->names, r->count, d->buffer_size,
                          static_cast<Blob*>(d->buffer), nullptr);
    case kOpCleanup:
        free_read_call(r);
        return kOk;
    default:
        return kOk;
    }
}

HRESULT read_blob_data_async(const Object* self, const SaveContainer* c, const char* const* names,
                             uint32_t count, AsyncBlock* block) {
    static constinit uint64_t calls = 0;
    log_call(self, 21, "XGameSaveReadBlobDataAsync", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(c), count, reinterpret_cast<uint64_t>(block));
    if (!valid_container(c) || names == nullptr || count == 0 || block == nullptr)
        return kInvalidArg;
    auto* r = static_cast<ReadCall*>(HeapAlloc(GetProcessHeap(), 0x8, sizeof(ReadCall)));
    if (r == nullptr)
        return kOutOfMemory;
    r->container = c;
    r->count = count;
    r->names = static_cast<char**>(HeapAlloc(GetProcessHeap(), 0x8, sizeof(char*) * count));
    if (r->names == nullptr) {
        free_read_call(r);
        return kOutOfMemory;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (names[i] == nullptr) {
            free_read_call(r);
            return kInvalidArg;
        }
        uint32_t n = 0;
        while (names[i][n] != 0)
            ++n;
        r->names[i] = static_cast<char*>(HeapAlloc(GetProcessHeap(), 0, n + 1));
        if (r->names[i] == nullptr) {
            free_read_call(r);
            return kOutOfMemory;
        }
        for (uint32_t k = 0; k <= n; ++k)
            r->names[i][k] = names[i][k];
    }
    return async_begin(block, r, reinterpret_cast<const void*>(&read_blob_data_async),
                       "XGameSaveReadBlobDataAsync", &read_provider);
}

HRESULT read_blob_data_result(const Object* self, AsyncBlock* block, size_t size, Blob* blobs,
                              uint32_t* count) {
    static constinit uint64_t calls = 0;
    log_call(self, 22, "XGameSaveReadBlobDataResult", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(block), size, reinterpret_cast<uint64_t>(blobs));
    if (blobs == nullptr || count == nullptr)
        return kPointer;
    size_t used = 0;
    const HRESULT hr = async_get_result(block, reinterpret_cast<const void*>(&read_blob_data_async),
                                       size, blobs, &used);
    if (hr == kOk) {
        // read_blobs lays the records out first and the first name right after the last record,
        // so the record count is that name's offset over the record size.
        const auto* base = reinterpret_cast<const uint8_t*>(blobs);
        *count = static_cast<uint32_t>((reinterpret_cast<const uint8_t*>(blobs[0].info.name) - base) /
                                       sizeof(Blob));
    }
    return hr;
}

HRESULT create_update(const Object* self, SaveContainer* c, const char* display_name,
                      SaveUpdate** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 23, "XGameSaveCreateUpdate", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(c), reinterpret_cast<uint64_t>(display_name),
             reinterpret_cast<uint64_t>(out));
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (!valid_container(c))
        return kInvalidArg;
    auto* u = static_cast<SaveUpdate*>(HeapAlloc(GetProcessHeap(), 0x8, sizeof(SaveUpdate)));
    if (u == nullptr)
        return kOutOfMemory;
    u->magic = kUpdateMagic;
    u->container = c;
    *out = u;
    return kOk;
}

void release_ops(SaveUpdate* u) {
    for (uint32_t i = 0; i < u->count; ++i)
        if (u->ops[i].data != nullptr)
            HeapFree(GetProcessHeap(), 0, u->ops[i].data);
    u->count = 0;
}

void close_update(const Object* self, SaveUpdate* u) {
    static constinit uint64_t calls = 0;
    log_call(self, 24, "XGameSaveCloseUpdate", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(u));
    if (!valid_update(u))
        rt::stub("xgameruntime.dll", "XGameSaveCloseUpdate (not an update)",
                 __builtin_return_address(0), reinterpret_cast<uint64_t>(u), 0, 0, 0);
    release_ops(u);
    u->magic = 0;
    HeapFree(GetProcessHeap(), 0, u);
}

HRESULT add_op(SaveUpdate* u, const char* name, const uint8_t* data, size_t size, bool remove,
               void* caller) {
    if (!valid_update(u) || name == nullptr || (!remove && data == nullptr && size != 0))
        return kInvalidArg;
    char file[kMaxBlobFile + 1];
    if (!valid_blob_name(name) || !blob_file_name(name, file)) {
        Line().str("xgameruntime: game-save blob name refused (E_INVALIDARG): empty, too long, ")
            .str("a control character, a path separator, \".\" or \"..\"")
            .kv("name", reinterpret_cast<uint64_t>(name)).kv("caller", reinterpret_cast<uint64_t>(caller))
            .emit();
        return kInvalidArg;
    }
    if (u->count == kMaxOps || size > 0xffffffffu) {
        u->overflow = true;
        return kOutOfMemory;
    }
    UpdateOp& op = u->ops[u->count];
    for (uint32_t i = 0; i <= kMaxBlobFile; ++i) { // the op keeps the blob's file name
        op.name[i] = file[i];
        if (file[i] == 0)
            break;
    }
    op.size = remove ? 0 : size;
    op.data = nullptr;
    if (!remove) {
        // A zero-length blob still needs a non-null marker.
        op.data = static_cast<uint8_t*>(HeapAlloc(GetProcessHeap(), 0, size != 0 ? size : 1));
        if (op.data == nullptr)
            return kOutOfMemory;
        for (size_t i = 0; i < size; ++i)
            op.data[i] = data[i];
    }
    ++u->count;
    return kOk;
}

HRESULT submit_blob_write(const Object* self, SaveUpdate* u, const char* name, const uint8_t* data,
                          size_t size) {
    static constinit uint64_t calls = 0;
    log_call(self, 25, "XGameSaveSubmitBlobWrite", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(u), reinterpret_cast<uint64_t>(name), size);
    return add_op(u, name, data, size, false, __builtin_return_address(0));
}

HRESULT submit_blob_delete(const Object* self, SaveUpdate* u, const char* name) {
    static constinit uint64_t calls = 0;
    log_call(self, 26, "XGameSaveSubmitBlobDelete", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(u), reinterpret_cast<uint64_t>(name));
    return add_op(u, name, nullptr, 0, true, __builtin_return_address(0));
}

// Applies the update's operations to the container folder (created when missing).
HRESULT apply_update(SaveUpdate* u) {
    if (!valid_update(u) || !valid_container(u->container))
        return kInvalidArg;
    if (u->overflow)
        return kOutOfMemory;
    SaveContainer* c = u->container;
    uint32_t n = 0;
    while (c->path[n] != 0)
        ++n;
    c->path[n - 1] = 0; // without the trailing backslash
    const bool dir = make_dir(c->path);
    c->path[n - 1] = L'\\';
    if (!dir)
        return static_cast<HRESULT>(0x80070000u | (GetLastError() & 0xffff));
    uint64_t written = 0;
    for (uint32_t i = 0; i < u->count; ++i) {
        const UpdateOp& op = u->ops[i];
        wchar_t path[kPath] = {}, tmp[kPath] = {};
        if (!path_of(c->path, op.name, nullptr, path) || !path_of(c->path, op.name, "%tmp", tmp))
            return kInvalidArg;
        if (op.data == nullptr) {
            if (!DeleteFileW(path) && GetLastError() != 2 /* ERROR_FILE_NOT_FOUND */)
                return static_cast<HRESULT>(0x80070000u | (GetLastError() & 0xffff));
            continue;
        }
        void* h = CreateFileW(tmp, 0x40000000u, 0, nullptr, 2 /* CREATE_ALWAYS */, 0x80, nullptr);
        if (h == reinterpret_cast<void*>(-1))
            return static_cast<HRESULT>(0x80070000u | (GetLastError() & 0xffff));
        rt::DWORD put = 0;
        const bool ok = op.size == 0 ||
                        (WriteFile(h, op.data, static_cast<rt::DWORD>(op.size), &put, nullptr) && put == op.size);
        CloseHandle(h);
        if (!ok || !MoveFileExW(tmp, path, 1 /* MOVEFILE_REPLACE_EXISTING */))
            return static_cast<HRESULT>(0x80070000u | (GetLastError() & 0xffff));
        written += op.size;
    }
    Line().str("xgameruntime: game-save update submitted container=\"").str(c->name).str("\"")
        .kv("operations", u->count).kv("bytes", written).emit();
    release_ops(u);
    return kOk;
}

HRESULT submit_update(const Object* self, SaveUpdate* u) {
    static constinit uint64_t calls = 0;
    log_call(self, 27, "XGameSaveSubmitUpdate", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(u));
    return apply_update(u);
}

HRESULT submit_provider(uint32_t op, const AsyncProviderData* d) {
    switch (op) {
    case kOpBegin:
        return async_schedule(d->async, 0);
    case kOpDoWork:
        async_complete(d->async, apply_update(static_cast<SaveUpdate*>(d->context)), 0);
        return kOk;
    default:
        return kOk;
    }
}

HRESULT submit_update_async(const Object* self, SaveUpdate* u, AsyncBlock* block) {
    static constinit uint64_t calls = 0;
    log_call(self, 28, "XGameSaveSubmitUpdateAsync", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(u), reinterpret_cast<uint64_t>(block));
    if (!valid_update(u) || block == nullptr)
        return kInvalidArg;
    return async_begin(block, u, reinterpret_cast<const void*>(&submit_update_async),
                       "XGameSaveSubmitUpdateAsync", &submit_provider);
}

HRESULT submit_update_result(const Object* self, AsyncBlock* block) {
    static constinit uint64_t calls = 0;
    log_call(self, 29, "XGameSaveSubmitUpdateResult", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(block));
    return async_get_result(block, reinterpret_cast<const void*>(&submit_update_async), 0, nullptr,
                            nullptr);
}

} // namespace

void setup_gamesave(void** vt) {
    vt[14] = reinterpret_cast<void*>(&enumerate_container_info);
    vt[15] = reinterpret_cast<void*>(&enumerate_container_info_by_name);
    vt[16] = reinterpret_cast<void*>(&create_container);
    vt[17] = reinterpret_cast<void*>(&close_container);
    vt[18] = reinterpret_cast<void*>(&enumerate_blob_info);
    vt[19] = reinterpret_cast<void*>(&enumerate_blob_info_by_name);
    vt[20] = reinterpret_cast<void*>(&read_blob_data);
    vt[21] = reinterpret_cast<void*>(&read_blob_data_async);
    vt[22] = reinterpret_cast<void*>(&read_blob_data_result);
    vt[23] = reinterpret_cast<void*>(&create_update);
    vt[24] = reinterpret_cast<void*>(&close_update);
    vt[25] = reinterpret_cast<void*>(&submit_blob_write);
    vt[26] = reinterpret_cast<void*>(&submit_blob_delete);
    vt[27] = reinterpret_cast<void*>(&submit_update);
    vt[28] = reinterpret_cast<void*>(&submit_update_async);
    vt[29] = reinterpret_cast<void*>(&submit_update_result);
    vt[13] = reinterpret_cast<void*>(&get_container_info);
    vt[4] = reinterpret_cast<void*>(&initialize_async);
    vt[5] = reinterpret_cast<void*>(&initialize_result);
    vt[6] = reinterpret_cast<void*>(&close_provider);
}

} // namespace xgr
