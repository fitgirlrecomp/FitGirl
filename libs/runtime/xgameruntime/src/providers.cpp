// The providers QueryApiImpl serves, and the methods implemented so far.
//
// Provider and interface ids are those the title asked for at boot (QueryApiImpl log of
// boot-20261127T104310Z-xgr2-refuse). Area names come from studying VIctory (GPL-3, not copied):
// they are hypotheses until each area's methods are confirmed at the title's call sites.
//
// Implemented:
//   task queue and XAsync: xasync.cpp (dispatch modes, XAsync state machine).
//   user       [7]  XUserAddAsync(options, XAsyncBlock*), [8] XUserAddResult(block, XUserHandle*):
//                   confirmed at the call sites (boot s13); one local user, signed in, offline.
//   task queue [12] XTaskQueueCreate: confirmed at the title's call site (its queue wrapper
//                   keeps the work and completion modes and passes &handle as the third
//                   argument). The queue cannot run anything yet: every other task-queue
//                   method is a diagnostic slot.
//   networking [15] XNetworkingGetConnectivityHint: one out pointer (confirmed at the title's
//                   call site; layout of XNetworkingConnectivityHint from the public GDK header).
//                   Answers the truth for this layer: networking initialized, no connectivity.
//   user       [33] XUserRegisterForChangeEvent(queue, context, callback, &token): four
//                   arguments, the token pointer on the stack (confirmed at the call site).
//                   The registration is kept; no user change event happens in this layer yet,
//                   so the callback never runs.
//   title      [3]  XGameGetXboxTitleId(uint32_t*): one out pointer. The id is read once from
//                   <TitleId> in MicrosoftGame.Config beside the executable, as the package
//                   declares it; no title data is built into this DLL.
//   system     [4]  XSystemGetXboxLiveSandboxId(size, char* buffer, size_t* used): "RETAIL",
//                   the sandbox of a retail package (this layer runs no development sandbox).
//   package    [4]  XPackageIsPackagedProcess() -> bool (the thunk returns the result byte):
//                   true, the title runs from its package layout (mounted as G:).
//   package    [3]  XPackageGetCurrentProcessPackageIdentifier(size, char* buffer): the title
//                   passes 33 bytes. The identifier is opaque to the title (it hands it back to
//                   the other package APIs); the console's own format is unknown, so this layer
//                   defines it as the title id in 8 hex digits (from MicrosoftGame.Config) and
//                   must accept it wherever a package identifier comes back.
//   package    [5]  XPackageCreateInstallationMonitor(id, selectorCount, selectors, intervalMs,
//                   queue, &monitor) (argument order confirmed at the call site): only our
//                   own identifier is accepted.
//   package    [6]  XPackageCloseInstallationMonitorHandle(monitor).
//   package    [7]  XPackageGetInstallationProgress(monitor, progress*): the package is fully
//                   installed (everything is on disk), with the real byte count of the files
//                   in the executable's directory (the package drive), counted once.
//   package    [9]  XPackageRegisterInstallationProgressChanged(monitor, context, callback,
//                   &token): kept with a token; the installation is complete, so progress never
//                   changes and the callback never runs.
//   package    [10] XPackageUnregisterInstallationProgressChanged(monitor, token, wait) -> bool.
//   package    [39] XPackageEnumeratePackages(kind, scope, context, callback) (four arguments,
//                   confirmed at the call site): for XPackageKind Content (1) there is no
//                   content package besides the title's own, so the callback is not called.
//                   Kind Game would need XPackageDetails for the title's package: it stops with
//                   a diagnostic instead of guessing.
//   persistent-storage [3] XPersistentLocalStorageGetPathSize(size_t*), [4]
//                   XPersistentLocalStorageGetPath(size, char* path, size_t* used): the folder is
//                   launcher configuration, the Windows path in XGR_PERSISTENT_LOCAL_STORAGE
//                   (for example S:\, a drive mapped to a writable host folder). Without it the
//                   answer is HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED): no storage is configured.
//   display-hdr [4] XDisplayTryEnableHdrMode(preference, XDisplayHdrModeInfo*) ->
//                   XDisplayHdrModeResult: Disabled (2). This layer presents SDR only, so it
//                   does not fill the HDR info.
//   system     [3]  XSystemGetConsoleId(size, char* buffer, size_t* used): two of its three call
//                   sites pass 39 bytes (38 characters + NUL). This machine has no console id,
//                   so the layer defines one: XGR_CONSOLE_ID when set (38 characters), else
//                   38 digits "000...001". It is stable across runs.
//   analytics  [3]  XSystemGetAnalyticsInfo() -> XSystemAnalyticsInfo by value (0x90 bytes: two
//                   XVersion, family[64], form[64]; public header), so the hidden result pointer
//                   comes in rdx and is returned. Layer-defined values: family "Xbox", form
//                   "Xbox Series X" (the console profile this layer emulates), OS 10.0.25398.0
//                   (the build the title passes to InitializeApiImplEx2).
//   accessibility [9] XSpeechSynthesizerCreate(XSpeechSynthesizerHandle*): one out pointer to a
//                   title global (confirmed at the call site, boot s12). This layer has no
//                   speech engine: the synthesizer exists but has no voice, so narration is
//                   silent (the other speech methods are diagnostic slots until called).
//   accessibility [8] XSpeechSynthesizerEnumerateInstalledVoices(context, callback): a title
//                   global and a title function (confirmed at the call site): no voice is
//                   installed, so the callback is not called.
//   task queue [25] XTaskQueueGetCurrentProcessTaskQueue(XTaskQueueHandle*) -> bool: one out
//                   pointer, bool result (the title's thunk returns the byte; when it is false
//                   and no queue was passed, its async code fails with E_NO_TASK_QUEUE
//                   0x800701ab, the public XAsync contract). A process has a default queue
//                   (public XTaskQueue.h: ThreadPool work and completion), created on first use;
//                   each call returns a new reference to it. Like every queue here, it cannot
//                   run work yet.
//   task queue [14] XTaskQueueGetPort(queue, XTaskQueuePort, XTaskQueuePortHandle*): (queue, 0 =
//                   Work, out pointer) at the call site (boot s12). Each queue owns a Work and a
//                   Completion port object; the handle lives as long as its queue.
//   task queue [13] XTaskQueueCreateComposite(workPort, completionPort, XTaskQueueHandle*): the
//                   title passes one queue's Work port twice (boot s12). The composite has no
//                   dispatch of its own: its work and completions go to those ports.
//   task queue [17] XTaskQueueCloseHandle(queue): one argument, no result (call site, boot s12).
//   task queue [15] XTaskQueueDuplicateHandle(queue, XTaskQueueHandle* duplicated): the queue the
//                   title just created and an out pointer (confirmed at the call site, boot s12);
//                   a new reference to the same queue.
//   task queue [29] the runtime's debug check that the calling thread is not time-critical,
//                   made at the start of every runtime API. There is nothing to check here,
//                   so it does nothing (hypothesis from the reference study: no arguments,
//                   and the title ignores the result).
#include "providers.hpp"
#include "xasync.hpp"

#include <rt/com.hpp>
#include <rt/guid.hpp>

extern "C" {
__declspec(dllimport) void AcquireSRWLockExclusive(void**);
__declspec(dllimport) void ReleaseSRWLockExclusive(void**);
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
__declspec(dllimport) rt::DWORD GetModuleFileNameW(void*, wchar_t*, rt::DWORD);
__declspec(dllimport) void* CreateFileW(const wchar_t*, rt::DWORD, rt::DWORD, void*, rt::DWORD,
                                        rt::DWORD, void*);
__declspec(dllimport) rt::BOOL ReadFile(void*, void*, rt::DWORD, rt::DWORD*, void*);
__declspec(dllimport) rt::BOOL CloseHandle(void*);
__declspec(dllimport) void* FindFirstFileW(const wchar_t*, void*);
__declspec(dllimport) rt::BOOL FindNextFileW(void*, void*);
__declspec(dllimport) rt::BOOL FindClose(void*);
__declspec(dllimport) rt::DWORD GetEnvironmentVariableA(const char*, char*, rt::DWORD);
}

namespace xgr {

using namespace rt::com;
using rt::Guid;
using rt::guid;
using rt::same;

namespace {

// Ids as the title asks for them (boot log of boot-20261127T104310Z-xgr2-refuse).
constexpr Guid kTaskQueue = guid("073b7dcb-1fcf-4030-94be-e3c9eb623428");
constexpr Guid kNetworking = guid("37e56907-2f10-41e8-b72f-36edb185331a");
constexpr Guid kNetworkingIid = guid("bf2346b2-39af-4658-b5ea-44713c7e83b3");
constexpr Guid kUser = guid("01acd177-91f9-4763-a38e-ccbb55ce32e0");
constexpr Guid kTitle = guid("973a344e-24bf-4d0f-8457-56c534892b29");
constexpr Guid kTitleIid = guid("2549f142-6419-4a06-97b5-931aab7c2f34");
constexpr Guid kSystem = guid("e349bd1a-fc20-4e40-b99c-4178cc6b409f");
constexpr Guid kSystemIid = guid("1861cf2e-e18b-4834-a9f5-b4a4e6efb4cf");
// Asked for after the title opens G:\appdata0.rpf (boot2-20261127T122139Z-dsfile1).
constexpr Guid kPackage = guid("af406016-e850-4aa8-a88d-2f3dcb9dac7e");
constexpr Guid kPackageIid = guid("0b9d556e-ab70-43f4-baa0-9999ac4cb040");
// Asked for after the title opens its .rpf files (boot2-20261127T122525Z-enum1).
constexpr Guid kStorage = guid("f4faf4d4-2d04-4fce-b3e0-474a713a3e84");
constexpr Guid kStorageIid = guid("41a4e10c-5a7e-41d9-8c37-37bde62a07d6");
// Asked for after the persistent storage path (boot2-20261127T122634Z-pls2).
constexpr Guid kHdr = guid("03f0fe74-fdd9-4e5c-b630-f9339c47acc5");
constexpr Guid kHdrIid = guid("35f07670-706e-4bfb-9476-090798c5ebf3");
// Asked for after the device is created (boot2-20261127T124701Z-cid1); provider == iid.
constexpr Guid kAnalytics = guid("b884675d-b738-4a9c-815d-9a9a1e0c6c9b");
// Accessibility (closed captions, high contrast, speech to text, speech synthesis): the area
// name is a hypothesis from the reference study; asked for by the title after the HDR query
// (boot s11). Every method is a diagnostic slot until the title's call sites confirm one.
// Game saves (XGameSave.h by the reference study), asked for after the user (boot s13).
constexpr Guid kGameSave = guid("704c3f58-e629-4cc2-b197-30511b996fe2");
constexpr Guid kGameSaveIid = guid("1bfff3af-f14a-40a3-8e35-9ada906593f9");
// The user provider's second interface (gamertags, by the reference study; asked for in boot s13).
constexpr Guid kUserGamertagIid = guid("cef4fac0-7676-4a94-a119-4c43f9eb5b74");
constexpr Guid kAccessibility = guid("3e241977-6237-41e9-8559-102c2d9983f1");
constexpr Guid kAccessibilityIid = guid("d722b373-8c4d-4692-9e51-d6ad9b37aa7d");

constinit void* g_vt_queue[kSlots] = {};
constinit void* g_vt_networking[kSlots] = {};
constinit void* g_vt_user[kSlots] = {};
constinit void* g_vt_title[kSlots] = {};
constinit void* g_vt_system[kSlots] = {};
constinit void* g_vt_package[kSlots] = {};
constinit void* g_vt_storage[kSlots] = {};
constinit void* g_vt_hdr[kSlots] = {};
constinit void* g_vt_analytics[kSlots] = {};
constinit void* g_vt_accessibility[kSlots] = {};
constinit void* g_vt_gamesave[kSlots] = {};
constinit void* g_vt_user_gamertag[kSlots] = {};

constinit Object g_queue{g_vt_queue, "xgameruntime.dll", "task-queue", &kTaskQueue};
constinit Object g_networking{g_vt_networking, "xgameruntime.dll", "networking", &kNetworkingIid};
constinit Object g_user{g_vt_user, "xgameruntime.dll", "user", &kUser};
constinit Object g_title{g_vt_title, "xgameruntime.dll", "title", &kTitleIid};
constinit Object g_system{g_vt_system, "xgameruntime.dll", "system", &kSystemIid};
constinit Object g_package{g_vt_package, "xgameruntime.dll", "package", &kPackageIid};
constinit Object g_analytics{g_vt_analytics, "xgameruntime.dll", "analytics", &kAnalytics};
constinit Object g_hdr{g_vt_hdr, "xgameruntime.dll", "display-hdr", &kHdrIid};
constinit Object g_storage{g_vt_storage, "xgameruntime.dll", "persistent-storage", &kStorageIid};
constinit Object g_user_gamertag{g_vt_user_gamertag, "xgameruntime.dll", "user-gamertag", &kUserGamertagIid};
constinit Object g_gamesave{g_vt_gamesave, "xgameruntime.dll", "game-save", &kGameSaveIid};
constinit Object g_accessibility{g_vt_accessibility, "xgameruntime.dll", "accessibility",
                                 &kAccessibilityIid};

struct Entry {
    const Guid* provider;
    const Guid* iid;
    Object* object;
};
constinit Entry g_entries[] = {
    {&kTaskQueue, &kTaskQueue, &g_queue},
    {&kNetworking, &kNetworkingIid, &g_networking},
    {&kUser, &kUser, &g_user},
    {&kTitle, &kTitleIid, &g_title},
    {&kSystem, &kSystemIid, &g_system},
    {&kPackage, &kPackageIid, &g_package},
    {&kStorage, &kStorageIid, &g_storage},
    {&kHdr, &kHdrIid, &g_hdr},
    {&kAnalytics, &kAnalytics, &g_analytics},
    {&kAccessibility, &kAccessibilityIid, &g_accessibility},
    {&kGameSave, &kGameSaveIid, &g_gamesave},
    {&kUser, &kUserGamertagIid, &g_user_gamertag},
};

// ---- Networking ---------------------------------------------------------------------------

// XNetworkingConnectivityHint (public GDK header XNetworking.h), 16 bytes.
struct ConnectivityHint {
    uint32_t
        level;     // XNetworkingConnectivityLevelHint: 0 Unknown, 1 None, 2 LocalAccess, 3 Internet
    uint32_t cost; // XNetworkingConnectivityCostHint: 0 Unknown
    uint32_t iana_interface_type;
    bool network_initialized;
    bool approaching_data_limit;
    bool over_data_limit;
    bool roaming;
};
static_assert(sizeof(ConnectivityHint) == 16);

HRESULT connectivity_hint(const Object* self, ConnectivityHint* out) {
    static constinit uint64_t calls = 0;
    log_call(self, 15, "XNetworkingGetConnectivityHint -> initialized, no connectivity", &calls,
             __builtin_return_address(0), reinterpret_cast<uint64_t>(out));
    if (out == nullptr)
        return kPointer;
    *out = ConnectivityHint{1, 0, 0, true, false, false, false};
    return kOk;
}

// ---- User ---------------------------------------------------------------------------------

struct Registration {
    uint64_t token; // 0: free
    void* queue;
    void* context;
    void* callback;
};
constexpr unsigned kMaxRegistrations = 64;
constinit Registration g_user_changes[kMaxRegistrations] = {};
constinit uint64_t g_next_token = 0;

// XUserAddAsync(XUserAddOptions, XAsyncBlock*) [7] and XUserAddResult(XAsyncBlock*,
// XUserHandle*) [8]: this layer has one local user, signed in and offline; adding the default
// user (options 1 = AddDefaultUserSilently, 2 = AddDefaultUserAllowingUI, public XUser.h) gives
// that user, without UI. The call completes inside Begin; the result is the handle.
struct User {
    uint32_t magic;
    uint32_t refs;
};
constexpr uint32_t kUserMagic = 0x52535558; // "XUSR"
constinit User g_local_user{kUserMagic, 1};

HRESULT user_add_provider(uint32_t op, const AsyncProviderData* d) {
    if (op == kOpBegin) {
        async_complete(d->async, kOk, sizeof(User*));
        return kOk;
    }
    if (op == kOpGetResult) {
        __atomic_add_fetch(&g_local_user.refs, 1, __ATOMIC_RELAXED);
        *static_cast<User**>(d->buffer) = &g_local_user;
    }
    return kOk;
}

HRESULT user_add_async(const Object* self, uint32_t options, AsyncBlock* block) {
    static constinit uint64_t calls = 0;
    log_call(self, 7, "XUserAddAsync", &calls, __builtin_return_address(0), options,
             reinterpret_cast<uint64_t>(block));
    if (options != 1 && options != 2)
        rt::stub("xgameruntime.dll", "XUserAddAsync (options not examined)",
                 __builtin_return_address(0), options, reinterpret_cast<uint64_t>(block), 0, 0);
    return async_begin(block, nullptr, reinterpret_cast<const void*>(&user_add_async),
                       "XUserAddAsync", &user_add_provider);
}

HRESULT user_add_result(const Object* self, AsyncBlock* block, User** user) {
    static constinit uint64_t calls = 0;
    log_call(self, 8, "XUserAddResult", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(block), reinterpret_cast<uint64_t>(user));
    if (user == nullptr)
        return kPointer;
    *user = nullptr;
    return async_get_result(block, reinterpret_cast<const void*>(&user_add_async), sizeof(User*),
                            user, nullptr);
}

bool is_user(const User* u) {
    return u != nullptr && u->magic == kUserMagic;
}

// [11] XUserGetId(XUserHandle, uint64_t* userId): (our handle, out pointer) at the call site (boot
// s13). This machine has no Xbox account: the layer defines the local user's id, 0x0009000000000001
// (the 0x0009 prefix of retail user ids, then 1), or XGR_USER_XUID (hex) when set. Stable across runs.
uint64_t user_xuid() {
    static constinit uint64_t xuid = 0;
    if (xuid == 0) {
        char v[24] = {};
        const rt::DWORD n = GetEnvironmentVariableA("XGR_USER_XUID", v, sizeof v);
        uint64_t x = 0;
        bool ok = n > 0 && n <= 16;
        for (rt::DWORD i = 0; ok && i < n; ++i) {
            const char c = v[i];
            const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            ok = d >= 0;
            x = x << 4 | static_cast<uint64_t>(d < 0 ? 0 : d);
        }
        xuid = ok && x != 0 ? x : 0x0009000000000001ull;
    }
    return xuid;
}

HRESULT user_get_id(const Object* self, const User* user, uint64_t* id) {
    static constinit uint64_t calls = 0;
    log_call(self, 11, "XUserGetId", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(user), reinterpret_cast<uint64_t>(id));
    if (id == nullptr)
        return kPointer;
    if (!is_user(user))
        return kInvalidArg;
    *id = user_xuid();
    return kOk;
}

// [9] XUserGetLocalId(XUserHandle, XUserLocalId*): same shape at the call site (boot s13). The
// local id is opaque to the title; the one local user is 1.
constexpr uint64_t kLocalUserId = 1;
HRESULT user_get_local_id(const Object* self, const User* user, uint64_t* id) {
    static constinit uint64_t calls = 0;
    log_call(self, 9, "XUserGetLocalId", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(user), reinterpret_cast<uint64_t>(id));
    if (id == nullptr)
        return kPointer;
    if (!is_user(user))
        return kInvalidArg;
    *id = kLocalUserId;
    return kOk;
}

// [3] XUserDuplicateHandle(XUserHandle, XUserHandle*): (our handle, out pointer) at the call site
// (boot s13). The one user object is static; references are counted for the log only.
HRESULT user_duplicate(const Object* self, User* user, User** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 3, "XUserDuplicateHandle", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(user), reinterpret_cast<uint64_t>(out));
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (!is_user(user))
        return kInvalidArg;
    __atomic_add_fetch(&user->refs, 1, __ATOMIC_RELAXED);
    *out = user;
    return kOk;
}

// [4] XUserCloseHandle(XUserHandle): one argument (boot s13; r8 is not an argument). A handle
// that is not ours stops with a diagnostic.
void user_close(const Object* self, User* user) {
    static constinit uint64_t calls = 0;
    log_call(self, 4, "XUserCloseHandle", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(user));
    if (!is_user(user))
        rt::stub("xgameruntime.dll", "XUserCloseHandle (not a user handle)",
                 __builtin_return_address(0), reinterpret_cast<uint64_t>(user), 0, 0, 0);
    __atomic_sub_fetch(&user->refs, 1, __ATOMIC_RELAXED);
}

// user-gamertag [3] XUserGetGamertag(user, XUserGamertagComponent, size_t bufferSize, char* buffer,
// size_t* bufferUsed): (our handle, 0 = Classic, 16, ...) at the call site (boot s13). The
// gamertag is layer-defined: XGR_USER_GAMERTAG (printable ASCII, at most 15 characters) or
// "Player". Every component (Classic, Modern, ModernSuffix, UniqueModern; public XUser.h) gives
// it; the suffix is empty. bufferUsed counts the NUL.
HRESULT user_get_gamertag(const Object* self, const User* user, uint32_t component, size_t size,
                          char* buffer, size_t* used) {
    static constinit uint64_t calls = 0;
    log_call(self, 3, "XUserGetGamertag", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(user), component, size);
    if (!is_user(user) || component > 3)
        return kInvalidArg;
    char tag[16] = "Player";
    char env[32] = {};
    const rt::DWORD n = GetEnvironmentVariableA("XGR_USER_GAMERTAG", env, sizeof env);
    bool ok = n > 0 && n <= 15;
    for (rt::DWORD i = 0; ok && i < n; ++i)
        ok = env[i] >= 0x20 && env[i] < 0x7f;
    if (ok)
        for (rt::DWORD i = 0; i <= n; ++i)
            tag[i] = env[i];
    if (component == 2)
        tag[0] = 0;
    size_t len = 0;
    while (tag[len] != 0)
        ++len;
    if (used != nullptr)
        *used = len + 1;
    if (buffer == nullptr || size < len + 1)
        return static_cast<HRESULT>(0x8007007A); // E_NOT_SUFFICIENT_BUFFER
    for (size_t i = 0; i <= len; ++i)
        buffer[i] = tag[i];
    return kOk;
}

// [13] XUserGetIsGuest(user, bool*): (our handle, a byte pointer) at the call site (boot s13). The
// local user is not a guest.
HRESULT user_get_is_guest(const Object* self, const User* user, bool* guest) {
    static constinit uint64_t calls = 0;
    log_call(self, 13, "XUserGetIsGuest", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(user), reinterpret_cast<uint64_t>(guest));
    if (guest == nullptr)
        return kPointer;
    if (!is_user(user))
        return kInvalidArg;
    *guest = false;
    return kOk;
}

// [19] XUserGetAgeGroup(user, XUserAgeGroup*): (our handle, out pointer) at the call site (boot
// s13). Layer-defined: Adult (3; public XUser.h: Unknown 0, Child 1, Teen 2, Adult 3).
HRESULT user_get_age_group(const Object* self, const User* user, uint32_t* group) {
    static constinit uint64_t calls = 0;
    log_call(self, 19, "XUserGetAgeGroup", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(user), reinterpret_cast<uint64_t>(group));
    if (group == nullptr)
        return kPointer;
    if (!is_user(user))
        return kInvalidArg;
    *group = 3;
    return kOk;
}

// [20] XUserCheckPrivilege(user, XUserPrivilegeOptions, XUserPrivilege, bool* hasPrivilege,
// XUserPrivilegeDenyReason* reason): (our handle, 0, 185 = CrossPlay, ...) at the call site (boot
// s13). Layer decision: there is no account policy here, so every privilege is granted (reason
// None); online features then fail where they really do, at the network (no connectivity).
HRESULT user_check_privilege(const Object* self, const User* user, uint32_t options,
                             uint32_t privilege, bool* has, uint32_t* reason) {
    static constinit uint64_t calls = 0;
    log_call(self, 20, "XUserCheckPrivilege (granted: no account policy)", &calls,
             __builtin_return_address(0), reinterpret_cast<uint64_t>(user), options, privilege);
    if (has == nullptr)
        return kPointer;
    if (!is_user(user))
        return kInvalidArg;
    *has = true;
    if (reason != nullptr)
        *reason = 0;
    return kOk;
}

HRESULT user_register_change(const Object* self, void* queue, void* context, void* callback,
                             uint64_t* token) {
    static constinit uint64_t calls = 0;
    log_call(self, 33, "XUserRegisterForChangeEvent", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(queue), reinterpret_cast<uint64_t>(context),
             reinterpret_cast<uint64_t>(callback));
    if (token == nullptr || callback == nullptr)
        return kPointer;
    for (Registration& r : g_user_changes) {
        uint64_t expected = 0;
        const uint64_t mine = rt::bump(&g_next_token);
        if (__atomic_compare_exchange_n(&r.token, &expected, mine, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_RELAXED)) {
            r.queue = queue;
            r.context = context;
            r.callback = callback;
            *token = mine;
            return kOk;
        }
    }
    return kOutOfMemory;
}

// ---- Title --------------------------------------------------------------------------------

constexpr HRESULT kNotFound =
    static_cast<HRESULT>(0x80070490); // HRESULT_FROM_WIN32(ERROR_NOT_FOUND)
constexpr uint32_t kConfigMax = 1u << 20;

// Reads <TitleId>XXXXXXXX</TitleId> from MicrosoftGame.Config in the executable's directory.
bool read_title_id(uint32_t& id) {
    wchar_t path[600];
    rt::DWORD n = GetModuleFileNameW(nullptr, path, 520);
    if (n == 0 || n >= 520)
        return false;
    while (n > 0 && path[n - 1] != L'\\' && path[n - 1] != L'/')
        --n;
    const wchar_t name[] = L"MicrosoftGame.Config";
    for (unsigned i = 0; i < sizeof name / sizeof name[0]; ++i)
        path[n + i] = name[i];
    void* f = CreateFileW(path, 0x80000000 /* GENERIC_READ */, 1 /* FILE_SHARE_READ */, nullptr,
                          3 /* OPEN_EXISTING */, 0x80 /* FILE_ATTRIBUTE_NORMAL */, nullptr);
    if (f == reinterpret_cast<void*>(static_cast<intptr_t>(-1)))
        return false;
    auto* buf = static_cast<char*>(HeapAlloc(GetProcessHeap(), 0, kConfigMax + 1));
    rt::DWORD got = 0, total = 0;
    while (buf != nullptr && total < kConfigMax &&
           ReadFile(f, buf + total, kConfigMax - total, &got, nullptr) && got != 0)
        total += got;
    CloseHandle(f);
    if (buf == nullptr)
        return false;
    buf[total] = 0;
    const char tag[] = "<TitleId>";
    bool found = false;
    for (rt::DWORD i = 0; !found && i + sizeof tag - 1 < total; ++i) {
        rt::DWORD k = 0;
        while (k < sizeof tag - 1 && buf[i + k] == tag[k])
            ++k;
        if (k != sizeof tag - 1)
            continue;
        uint32_t v = 0;
        int digits = 0;
        for (const char* p = buf + i + k; digits < 9; ++p, ++digits) {
            const char c = *p;
            const int d = c >= '0' && c <= '9'   ? c - '0'
                          : c >= 'a' && c <= 'f' ? c - 'a' + 10
                          : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                 : -1;
            if (d < 0) {
                found = digits == 8 && c == '<';
                break;
            }
            v = v << 4 | static_cast<uint32_t>(d);
        }
        if (found)
            id = v;
    }
    HeapFree(GetProcessHeap(), 0, buf);
    return found;
}

// The title id from MicrosoftGame.Config, read once.
bool cached_title_id(uint32_t& out) {
    static constinit int state = 0; // 0 unread, 1 found, 2 missing
    static constinit uint32_t id = 0;
    if (__atomic_load_n(&state, __ATOMIC_ACQUIRE) == 0) {
        uint32_t v = 0;
        const bool ok = read_title_id(v);
        id = v;
        __atomic_store_n(&state, ok ? 1 : 2, __ATOMIC_RELEASE);
        rt::Line l;
        l.str("xgameruntime: title id from MicrosoftGame.Config");
        if (ok)
            l.kv("id", v);
        else
            l.str(" not found -> HRESULT_FROM_WIN32(ERROR_NOT_FOUND)");
        l.emit();
    }
    if (__atomic_load_n(&state, __ATOMIC_ACQUIRE) != 1)
        return false;
    out = id;
    return true;
}

HRESULT title_id(const Object* self, uint32_t* out) {
    static constinit uint64_t calls = 0;
    log_call(self, 3, "XGameGetXboxTitleId", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(out));
    if (out == nullptr)
        return kPointer;
    uint32_t id = 0;
    if (!cached_title_id(id))
        return kNotFound;
    *out = id;
    return kOk;
}

// ---- System -------------------------------------------------------------------------------

constexpr HRESULT kNotSufficientBuffer = static_cast<HRESULT>(0x8007007A);

// Copies a NUL-terminated string into a caller buffer, GDK style: `used` (optional) gets the
// bytes written, including the NUL; a buffer that is too small gets nothing.
HRESULT put_string(const char* value, size_t size, char* buffer, size_t* used) {
    size_t len = 0;
    while (value[len] != 0)
        ++len;
    if (buffer == nullptr)
        return kPointer;
    if (size < len + 1)
        return kNotSufficientBuffer;
    for (size_t i = 0; i <= len; ++i)
        buffer[i] = value[i];
    if (used != nullptr)
        *used = len + 1;
    return kOk;
}

HRESULT console_id(const Object* self, size_t size, char* buffer, size_t* used) {
    static constinit uint64_t calls = 0;
    log_call(self, 3, "XSystemGetConsoleId", &calls, __builtin_return_address(0), size,
             reinterpret_cast<uint64_t>(buffer), reinterpret_cast<uint64_t>(used));
    static constinit char id[64] = {};
    static constinit int state = 0;
    if (__atomic_load_n(&state, __ATOMIC_ACQUIRE) == 0) {
        const rt::DWORD n = GetEnvironmentVariableA("XGR_CONSOLE_ID", id, sizeof id);
        if (n != 38) {
            for (int i = 0; i < 37; ++i)
                id[i] = '0';
            id[37] = '1';
            id[38] = 0;
        }
        __atomic_store_n(&state, 1, __ATOMIC_RELEASE);
        rt::Line()
            .str("xgameruntime: console id \"")
            .str(id)
            .str(n == 38 ? "\" (XGR_CONSOLE_ID)" : "\" (default)")
            .emit();
    }
    return put_string(id, size, buffer, used);
}

struct XVersion {
    uint16_t major, minor, build, revision;
};
struct AnalyticsInfo {
    XVersion os;
    XVersion hosting_os;
    char family[64];
    char form[64];
};
static_assert(sizeof(AnalyticsInfo) == 0x90);

AnalyticsInfo* analytics_info(const Object* self, AnalyticsInfo* out) {
    static constinit uint64_t calls = 0;
    log_call(self, 3, "XSystemGetAnalyticsInfo", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(out));
    if (out == nullptr)
        return out;
    *out = AnalyticsInfo{};
    out->os = out->hosting_os = XVersion{10, 0, 25398, 0};
    const char family[] = "Xbox";
    const char form[] = "Xbox Series X";
    for (unsigned i = 0; i < sizeof family; ++i)
        out->family[i] = family[i];
    for (unsigned i = 0; i < sizeof form; ++i)
        out->form[i] = form[i];
    return out;
}

HRESULT sandbox_id(const Object* self, size_t size, char* buffer, size_t* used) {
    static constinit uint64_t calls = 0;
    log_call(self, 4, "XSystemGetXboxLiveSandboxId -> RETAIL", &calls, __builtin_return_address(0),
             size, reinterpret_cast<uint64_t>(buffer), reinterpret_cast<uint64_t>(used));
    return put_string("RETAIL", size, buffer, used);
}

// Slot 5: XSystemGetAppSpecificDeviceId(size, buffer, used), by the GDK's XSystem order (3 console
// id, 4 sandbox id, 5 app-specific device id) and the call: boot m1e, 74 s after the legal terms,
// the title's flat wrapper exe+0x1455dd1d0 forwarded (0x2d, buffer, &used) to slot 5. 0x2d = 45 is
// XSystemAppSpecificDeviceIdBytes (HYPOTHESIS: 44 base64 characters of a 32-byte id + NUL). A
// stable value (XGR_APP_DEVICE_ID, else 32 bytes 00..01 in base64): one device, one title.
HRESULT app_device_id(const Object* self, size_t size, char* buffer, size_t* used) {
    static constinit uint64_t calls = 0;
    log_call(self, 5, "XSystemGetAppSpecificDeviceId", &calls, __builtin_return_address(0), size,
             reinterpret_cast<uint64_t>(buffer), reinterpret_cast<uint64_t>(used));
    static constinit char id[64] = {};
    static constinit int state = 0;
    if (__atomic_load_n(&state, __ATOMIC_ACQUIRE) == 0) {
        const rt::DWORD n = GetEnvironmentVariableA("XGR_APP_DEVICE_ID", id, sizeof id);
        if (n != 44) {
            for (int i = 0; i < 40; ++i)
                id[i] = 'A';
            id[40] = 'A';
            id[41] = 'A';
            id[42] = 'E';
            id[43] = '=';
            id[44] = 0;
        }
        __atomic_store_n(&state, 1, __ATOMIC_RELEASE);
        rt::Line()
            .str("xgameruntime: app-specific device id \"")
            .str(id)
            .str(n == 44 ? "\" (XGR_APP_DEVICE_ID)" : "\" (default)")
            .emit();
    }
    return put_string(id, size, buffer, used);
}

// ---- Package ------------------------------------------------------------------------------

HRESULT put_string(const char* value, size_t size, char* buffer, size_t* used);

HRESULT package_identifier(const Object* self, size_t size, char* buffer) {
    static constinit uint64_t calls = 0;
    log_call(self, 3, "XPackageGetCurrentProcessPackageIdentifier", &calls,
             __builtin_return_address(0), size, reinterpret_cast<uint64_t>(buffer));
    uint32_t id = 0;
    if (!cached_title_id(id))
        return kNotFound;
    char text[9];
    for (int i = 7; i >= 0; --i) {
        text[i] = "0123456789ABCDEF"[id & 0xf];
        id >>= 4;
    }
    text[8] = 0;
    return put_string(text, size, buffer, nullptr);
}

// XPackageInstallationProgress (public GDK header XPackage.h).
struct InstallationProgress {
    uint64_t total_bytes;
    uint64_t installed_bytes;
    uint64_t launch_bytes;
    bool launched;
    bool completed;
};
static_assert(sizeof(InstallationProgress) == 32);

struct Monitor {
    Monitor* next;
    uint32_t interval_ms;
};

constinit Monitor* g_monitors = nullptr;
constinit void* g_monitor_lock = nullptr;
constinit Registration g_progress_changes[kMaxRegistrations] = {};

struct MonitorGuard {
    MonitorGuard() { AcquireSRWLockExclusive(&g_monitor_lock); }
    ~MonitorGuard() { ReleaseSRWLockExclusive(&g_monitor_lock); }
};

// Only dereference live handles under the lock shared by register, unregister and close.
Monitor** find_monitor(Monitor* monitor) {
    Monitor** link = &g_monitors;
    while (*link && *link != monitor)
        link = &(*link)->next;
    return link;
}

// WIN32_FIND_DATAW, the fields used here.
struct FindData {
    uint32_t attributes;
    uint32_t times[6];
    uint32_t size_high, size_low;
    uint32_t reserved[2];
    wchar_t name[260];
    wchar_t alternate[14];
    uint32_t pad[3];
};

// Bytes of the files under `dir` (a path ending in '\\'), depth-limited, symlinks followed as
// the host reports them.
uint64_t tree_bytes(wchar_t* dir, unsigned len, unsigned depth) {
    if (depth > 16 || len > 480)
        return 0;
    dir[len] = L'*';
    dir[len + 1] = 0;
    FindData fd{};
    void* h = FindFirstFileW(dir, &fd);
    if (h == reinterpret_cast<void*>(static_cast<intptr_t>(-1)))
        return 0;
    uint64_t total = 0;
    do {
        const wchar_t* n = fd.name;
        if (n[0] == L'.' && (n[1] == 0 || (n[1] == L'.' && n[2] == 0)))
            continue;
        if (fd.attributes & 0x10) { // FILE_ATTRIBUTE_DIRECTORY
            unsigned k = 0;
            while (n[k] != 0 && len + k < 500)
                dir[len + k] = n[k], ++k;
            dir[len + k] = L'\\';
            total += tree_bytes(dir, len + k + 1, depth + 1);
        } else {
            total += static_cast<uint64_t>(fd.size_high) << 32 | fd.size_low;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return total;
}

uint64_t package_bytes() {
    static constinit uint64_t bytes = 0;
    static constinit int state = 0;
    if (__atomic_load_n(&state, __ATOMIC_ACQUIRE) == 0) {
        wchar_t path[520];
        rt::DWORD n = GetModuleFileNameW(nullptr, path, 480);
        while (n > 0 && path[n - 1] != L'\\' && path[n - 1] != L'/')
            --n;
        const uint64_t b = n > 0 ? tree_bytes(path, n, 0) : 0;
        bytes = b;
        __atomic_store_n(&state, 1, __ATOMIC_RELEASE);
        rt::Line().str("xgameruntime: package bytes on disk").kv("bytes", b).emit();
    }
    return bytes;
}

bool is_our_identifier(const char* id) {
    uint32_t v = 0;
    if (id == nullptr || !cached_title_id(v))
        return false;
    for (int i = 7; i >= 0; --i) {
        if (id[i] != "0123456789ABCDEF"[v & 0xf])
            return false;
        v >>= 4;
    }
    return id[8] == 0;
}

HRESULT create_monitor(const Object* self, const char* id, uint32_t selector_count,
                       const void* selectors, uint32_t interval_ms, void* queue, void** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 5, "XPackageCreateInstallationMonitor", &calls, __builtin_return_address(0),
             selector_count, reinterpret_cast<uint64_t>(selectors), interval_ms);
    (void)queue;
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (!is_our_identifier(id)) {
        rt::Line()
            .str("xgameruntime: installation monitor for an unknown package id=\"")
            .str(id != nullptr ? id : "(null)")
            .str("\" -> not found")
            .emit();
        return kNotFound;
    }
    auto* m = static_cast<Monitor*>(HeapAlloc(GetProcessHeap(), 0, sizeof(Monitor)));
    if (m == nullptr)
        return kOutOfMemory;
    MonitorGuard guard;
    *m = Monitor{g_monitors, interval_ms};
    g_monitors = m;
    *out = m;
    return kOk;
}

void close_monitor(const Object* self, Monitor* m) {
    static constinit uint64_t calls = 0;
    log_call(self, 6, "XPackageCloseInstallationMonitorHandle", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(m));
    MonitorGuard guard;
    Monitor** link = find_monitor(m);
    if (!*link)
        return;
    *link = m->next;
    for (Registration& entry : g_progress_changes) {
        if (entry.queue == m)
            entry = {};
    }
    HeapFree(GetProcessHeap(), 0, m);
}

void installation_progress(const Object* self, const Monitor* m, InstallationProgress* out) {
    static constinit uint64_t calls = 0;
    log_call(self, 7, "XPackageGetInstallationProgress -> complete", &calls,
             __builtin_return_address(0), reinterpret_cast<uint64_t>(m),
             reinterpret_cast<uint64_t>(out));
    if (out == nullptr)
        return;
    const uint64_t b = package_bytes();
    *out = InstallationProgress{b, b, b, true, true};
}

HRESULT register_progress(const Object* self, Monitor* m, void* context, void* callback,
                          uint64_t* token) {
    static constinit uint64_t calls = 0;
    log_call(self, 9, "XPackageRegisterInstallationProgressChanged", &calls,
             __builtin_return_address(0), reinterpret_cast<uint64_t>(m),
             reinterpret_cast<uint64_t>(context), reinterpret_cast<uint64_t>(callback));
    if (token == nullptr || callback == nullptr)
        return kPointer;
    *token = 0;
    MonitorGuard guard;
    if (!*find_monitor(m))
        return kInvalidArg;
    for (Registration& entry : g_progress_changes) {
        if (!entry.token) {
            entry = {rt::bump(&g_next_token), m, context, callback};
            *token = entry.token;
            return kOk;
        }
    }
    return kOutOfMemory;
}

bool unregister_progress(const Object* self, Monitor* m, uint64_t token, bool wait) {
    static constinit uint64_t calls = 0;
    log_call(self, 10, "XPackageUnregisterInstallationProgressChanged", &calls,
             __builtin_return_address(0), reinterpret_cast<uint64_t>(m), token, wait);
    MonitorGuard guard;
    for (Registration& entry : g_progress_changes) {
        if (token && entry.token == token && entry.queue == m) {
            entry = {};
            return true;
        }
    }
    return false;
}

HRESULT enumerate_packages(const Object* self, uint32_t kind, uint32_t scope, void* context,
                           void* callback) {
    static constinit uint64_t calls = 0;
    void* caller = __builtin_return_address(0);
    log_call(self, 39, "XPackageEnumeratePackages", &calls, caller, kind, scope,
             reinterpret_cast<uint64_t>(context));
    if (callback == nullptr)
        return kPointer;
    constexpr uint32_t kContent = 1;
    if (kind != kContent) {
        rt::Line()
            .str("xgameruntime: XPackageEnumeratePackages kind")
            .kv("kind", kind)
            .str(" needs the title's own XPackageDetails, not implemented")
            .emit();
        rt::stub("xgameruntime.dll", "package.XPackageEnumeratePackages(kind != Content)", caller,
                 kind, scope, reinterpret_cast<uint64_t>(context),
                 reinterpret_cast<uint64_t>(callback));
    }
    return kOk; // no content package installed: nothing to enumerate
}

// ---- Persistent local storage ---------------------------------------------------------------

constexpr HRESULT kNotSupported = static_cast<HRESULT>(0x80070032); // ERROR_NOT_SUPPORTED

// The configured folder (read once), or null when XGR_PERSISTENT_LOCAL_STORAGE is not set.
const char* storage_folder() {
    static constinit char path[260] = {};
    static constinit int state = 0; // 0 unread, 1 set, 2 unset
    if (__atomic_load_n(&state, __ATOMIC_ACQUIRE) == 0) {
        const rt::DWORD n =
            GetEnvironmentVariableA("XGR_PERSISTENT_LOCAL_STORAGE", path, sizeof path);
        const bool ok = n > 0 && n < sizeof path;
        __atomic_store_n(&state, ok ? 1 : 2, __ATOMIC_RELEASE);
        rt::Line l;
        l.str("xgameruntime: persistent local storage ");
        if (ok)
            l.str("folder=\"").str(path).str("\"");
        else
            l.str("not configured (XGR_PERSISTENT_LOCAL_STORAGE unset)");
        l.emit();
    }
    return __atomic_load_n(&state, __ATOMIC_ACQUIRE) == 1 ? path : nullptr;
}

HRESULT storage_path_size(const Object* self, size_t* out) {
    static constinit uint64_t calls = 0;
    log_call(self, 3, "XPersistentLocalStorageGetPathSize", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(out));
    if (out == nullptr)
        return kPointer;
    const char* p = storage_folder();
    if (p == nullptr)
        return kNotSupported;
    size_t n = 0;
    while (p[n] != 0)
        ++n;
    *out = n + 1;
    return kOk;
}

HRESULT storage_path(const Object* self, size_t size, char* buffer, size_t* used) {
    static constinit uint64_t calls = 0;
    log_call(self, 4, "XPersistentLocalStorageGetPath", &calls, __builtin_return_address(0), size,
             reinterpret_cast<uint64_t>(buffer), reinterpret_cast<uint64_t>(used));
    const char* p = storage_folder();
    if (p == nullptr)
        return kNotSupported;
    return put_string(p, size, buffer, used);
}

// ---- Display -------------------------------------------------------------------------------

uint32_t try_enable_hdr(const Object* self, uint32_t preference, void* info) {
    static constinit uint64_t calls = 0;
    log_call(self, 4, "XDisplayTryEnableHdrMode -> Disabled (SDR only)", &calls,
             __builtin_return_address(0), preference, reinterpret_cast<uint64_t>(info));
    constexpr uint32_t kDisabled = 2; // XDisplayHdrModeResult
    return kDisabled;
}

bool is_packaged(const Object* self) {
    static constinit uint64_t calls = 0;
    log_call(self, 4, "XPackageIsPackagedProcess -> true", &calls, __builtin_return_address(0));
    return true;
}

// ---- Accessibility ------------------------------------------------------------------------

constexpr uint32_t kSynthesizerMagic = 0x48545953; // "SYTH"
struct Synthesizer {
    uint32_t magic;
    uint32_t refs;
};

HRESULT speech_create(const Object* self, Synthesizer** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 9, "XSpeechSynthesizerCreate (no voice installed: silent)", &calls,
             __builtin_return_address(0), reinterpret_cast<uint64_t>(out));
    if (out == nullptr)
        return kPointer;
    auto* s = static_cast<Synthesizer*>(HeapAlloc(GetProcessHeap(), 0, sizeof(Synthesizer)));
    if (s == nullptr)
        return kOutOfMemory;
    *s = Synthesizer{kSynthesizerMagic, 1};
    *out = s;
    return kOk;
}

HRESULT speech_enumerate_voices(const Object* self, void* context, const void* callback) {
    static constinit uint64_t calls = 0;
    log_call(self, 8, "XSpeechSynthesizerEnumerateInstalledVoices (none installed)", &calls,
             __builtin_return_address(0), reinterpret_cast<uint64_t>(context),
             reinterpret_cast<uint64_t>(callback));
    return callback == nullptr ? kInvalidArg : kOk;
}

// [11] XSpeechSynthesizerSetDefaultVoice(synthesizer): one argument at the call site (boot s14).
// No voice is installed: the default stays "none" (speech from it would be silent).
HRESULT speech_set_default_voice(const Object* self, Synthesizer* s) {
    static constinit uint64_t calls = 0;
    log_call(self, 11, "XSpeechSynthesizerSetDefaultVoice (no voice installed)", &calls,
             __builtin_return_address(0), reinterpret_cast<uint64_t>(s));
    return s != nullptr && s->magic == kSynthesizerMagic ? kOk : kInvalidArg;
}

// [21] XSpeechSynthesizerCreateStreamFromSsml(synthesizer, const char* ssml, stream*): (our
// synthesizer, a text, an out pointer) at the call site (boot s14). No voice: the stream is a
// valid WAVE file with no samples (16 kHz mono 16-bit PCM header, empty data chunk), so the
// narration is silent. The text is logged (first 120 characters).
constexpr uint32_t kStreamMagic = 0x4d525453; // "STRM"
struct SpeechStream {
    uint32_t magic;
    uint32_t bytes;
    uint8_t wave[44];
};
HRESULT speech_stream_from_ssml(const Object* self, Synthesizer* s, const char* ssml,
                                SpeechStream** out) {
    static constinit uint64_t calls = 0;
    log_call(self, 21, "XSpeechSynthesizerCreateStreamFromSsml (no voice: silent)", &calls,
             __builtin_return_address(0), reinterpret_cast<uint64_t>(s),
             reinterpret_cast<uint64_t>(ssml));
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    if (s == nullptr || s->magic != kSynthesizerMagic || ssml == nullptr)
        return kInvalidArg;
    char shown[121] = {};
    for (uint32_t i = 0; i < 120 && ssml[i] != 0; ++i)
        shown[i] = ssml[i] >= 0x20 && ssml[i] < 0x7f ? ssml[i] : '?';
    rt::Line().str("xgameruntime: speech (silent): \"").str(shown).str("\"").emit();
    auto* st = static_cast<SpeechStream*>(HeapAlloc(GetProcessHeap(), 0, sizeof(SpeechStream)));
    if (st == nullptr)
        return kOutOfMemory;
    static constexpr uint8_t kWave[44] = {'R', 'I', 'F', 'F', 36, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ',
                                          16, 0, 0, 0, 1, 0, 1, 0, 0x80, 0x3e, 0, 0, 0, 0x7d, 0, 0,
                                          2, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0, 0, 0};
    st->magic = kStreamMagic;
    st->bytes = sizeof kWave;
    for (uint32_t i = 0; i < sizeof kWave; ++i)
        st->wave[i] = kWave[i];
    *out = st;
    return kOk;
}

// [15] XSpeechSynthesizerGetStreamDataSize(stream, size_t*): (our stream, an out pointer) at the
// call site (boot s14).
HRESULT speech_stream_size(const Object* self, const SpeechStream* st, size_t* size) {
    static constinit uint64_t calls = 0;
    log_call(self, 15, "XSpeechSynthesizerGetStreamDataSize", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(st), reinterpret_cast<uint64_t>(size));
    if (size == nullptr)
        return kPointer;
    if (st == nullptr || st->magic != kStreamMagic)
        return kInvalidArg;
    *size = st->bytes;
    return kOk;
}

// [16] XSpeechSynthesizerGetStreamData(stream, size_t size, void* buffer, size_t* used): (our
// stream, 0x2c = the size [15] gave, a title buffer, ...) at the call site (boot s14).
HRESULT speech_stream_data(const Object* self, const SpeechStream* st, size_t size, void* buffer,
                           size_t* used) {
    static constinit uint64_t calls = 0;
    log_call(self, 16, "XSpeechSynthesizerGetStreamData", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(st), size, reinterpret_cast<uint64_t>(buffer));
    if (st == nullptr || st->magic != kStreamMagic)
        return kInvalidArg;
    if (buffer == nullptr || size < st->bytes)
        return static_cast<HRESULT>(0x8007007A); // E_NOT_SUFFICIENT_BUFFER
    for (uint32_t i = 0; i < st->bytes; ++i)
        static_cast<uint8_t*>(buffer)[i] = st->wave[i];
    if (used != nullptr)
        *used = st->bytes;
    return kOk;
}

// [14] XSpeechSynthesizerCloseStreamHandle(stream): one argument at the call site (boot s14).
HRESULT speech_stream_close(const Object* self, SpeechStream* st) {
    static constinit uint64_t calls = 0;
    log_call(self, 14, "XSpeechSynthesizerCloseStreamHandle", &calls, __builtin_return_address(0),
             reinterpret_cast<uint64_t>(st));
    if (st == nullptr || st->magic != kStreamMagic)
        return kInvalidArg;
    st->magic = 0;
    HeapFree(GetProcessHeap(), 0, st);
    return kOk;
}

} // namespace

bool is_local_user(const void* user) {
    return is_user(static_cast<const User*>(user));
}
uint64_t local_user_xuid() {
    return user_xuid();
}

void setup_providers() {
    for (Entry& e : g_entries)
        init_vtable(e.object->vtable);
    setup_task_queue(g_vt_queue);
    setup_gamesave(g_vt_gamesave);
    g_vt_networking[15] = reinterpret_cast<void*>(&connectivity_hint);
    g_vt_user[33] = reinterpret_cast<void*>(&user_register_change);
    g_vt_user[7] = reinterpret_cast<void*>(&user_add_async);
    g_vt_user[8] = reinterpret_cast<void*>(&user_add_result);
    g_vt_user[11] = reinterpret_cast<void*>(&user_get_id);
    g_vt_user[9] = reinterpret_cast<void*>(&user_get_local_id);
    g_vt_user[3] = reinterpret_cast<void*>(&user_duplicate);
    g_vt_user[4] = reinterpret_cast<void*>(&user_close);
    g_vt_user[13] = reinterpret_cast<void*>(&user_get_is_guest);
    g_vt_user[19] = reinterpret_cast<void*>(&user_get_age_group);
    g_vt_user[20] = reinterpret_cast<void*>(&user_check_privilege);
    g_vt_user_gamertag[3] = reinterpret_cast<void*>(&user_get_gamertag);
    g_vt_title[3] = reinterpret_cast<void*>(&title_id);
    g_vt_system[3] = reinterpret_cast<void*>(&console_id);
    g_vt_analytics[3] = reinterpret_cast<void*>(&analytics_info);
    g_vt_system[4] = reinterpret_cast<void*>(&sandbox_id);
    g_vt_system[5] = reinterpret_cast<void*>(&app_device_id);
    g_vt_package[3] = reinterpret_cast<void*>(&package_identifier);
    g_vt_package[4] = reinterpret_cast<void*>(&is_packaged);
    g_vt_package[5] = reinterpret_cast<void*>(&create_monitor);
    g_vt_package[6] = reinterpret_cast<void*>(&close_monitor);
    g_vt_package[7] = reinterpret_cast<void*>(&installation_progress);
    g_vt_package[9] = reinterpret_cast<void*>(&register_progress);
    g_vt_package[10] = reinterpret_cast<void*>(&unregister_progress);
    g_vt_package[39] = reinterpret_cast<void*>(&enumerate_packages);
    g_vt_storage[3] = reinterpret_cast<void*>(&storage_path_size);
    g_vt_storage[4] = reinterpret_cast<void*>(&storage_path);
    g_vt_hdr[4] = reinterpret_cast<void*>(&try_enable_hdr);
    g_vt_accessibility[8] = reinterpret_cast<void*>(&speech_enumerate_voices);
    g_vt_accessibility[9] = reinterpret_cast<void*>(&speech_create);
    g_vt_accessibility[11] = reinterpret_cast<void*>(&speech_set_default_voice);
    g_vt_accessibility[21] = reinterpret_cast<void*>(&speech_stream_from_ssml);
    g_vt_accessibility[15] = reinterpret_cast<void*>(&speech_stream_size);
    g_vt_accessibility[16] = reinterpret_cast<void*>(&speech_stream_data);
    g_vt_accessibility[14] = reinterpret_cast<void*>(&speech_stream_close);
}

// A provider may serve several interfaces (user: the main one and the gamertag one).
Lookup find_provider(const void* provider, const void* iid) {
    const char* known = nullptr;
    for (const Entry& e : g_entries) {
        if (!same(provider, *e.provider))
            continue;
        if (same(iid, *e.iid))
            return {true, e.object, e.object->name};
        known = e.object->name;
    }
    return {known != nullptr, nullptr, known};
}

} // namespace xgr
