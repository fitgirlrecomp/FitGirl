/* Test of our XCRDAPI.dll under Wine (own code, no CRT).
 *   ds_test.exe:                 exit 0, stdout = expected-ds-pass.txt
 *   ds_unknown.exe (-DDS_UNKNOWN): an unknown interface id must log and exit with 86
 */
#include "../tls/common.h"

__declspec(dllimport) void* LoadLibraryW(const unsigned short*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);

typedef struct object { void** vtable; } object;
typedef int (*get_factory_fn)(const void*, void**);
typedef int (*staging_fn)(object*, unsigned);
typedef int (*open_fn)(object*, const unsigned short*, const void*, void**);
typedef int (*qi_fn)(object*, const void*, void**);
typedef void* (*handle_fn)(object*);
typedef void (*close_fn)(object*);
__declspec(dllimport) BOOL GetFileSizeEx(HANDLE, long long*);
typedef unsigned (*refcount_fn)(object*);
__declspec(dllimport) DWORD GetModuleFileNameW(void*, unsigned short*, DWORD);

/* {43704f9f-27c6-4a9f-8815-d16527894df4} in memory order. */
static const unsigned char file_iid[16] = {0x9f, 0x4f, 0x70, 0x43, 0xc6, 0x27, 0x9f, 0x4a,
                                           0x88, 0x15, 0xd1, 0x65, 0x27, 0x89, 0x4d, 0xf4};

/* {62959d11-d45f-4884-a0a3-f7862ea243ae} in memory order. */
static const unsigned char factory_iid[16] = {0x11, 0x9d, 0x95, 0x62, 0x5f, 0xd4, 0x84, 0x48,
                                              0xa0, 0xa3, 0xf7, 0x86, 0x2e, 0xa2, 0x43, 0xae};
static const unsigned char other_iid[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

static int ok(const char* label, int condition) { return check(label, condition != 0, 1); }

void start(void) {
    static const unsigned short name[] = {'X', 'C', 'R', 'D', 'A', 'P', 'I', '.', 'd', 'l', 'l', 0};
    void* dll = LoadLibraryW(name);
    get_factory_fn get = dll ? (get_factory_fn)GetProcAddress(dll, "DStorageGetFactory") : 0;
    int pass = ok("d1 XCRDAPI.dll loaded, DStorageGetFactory resolved", get != 0);
    if (!get) finish(1, 0);
#ifdef DS_UNKNOWN
    put("asking for an unknown interface\n");
    flush();
    void* x = 0;
    get(other_iid, &x);
    put("returned\n");
    finish(1, 0);
#endif
    object* f = 0;
    pass &= ok("d2 factory for the title's interface id", get(factory_iid, (void**)&f) == 0 && f != 0);
    pass &= ok("d2 null out pointer is E_POINTER", get(factory_iid, 0) == (int)0x80004003);
    if (!f) finish(1, 0);
    pass &= ok("d3 zero staging for memory queues", ((staging_fn)f->vtable[8])(f, 0) == 0);
    pass &= ok("d3 SetStagingBufferSize(32 MiB)", ((staging_fn)f->vtable[8])(f, 0x2000000) == 0);
    /* Open this program's own file: it exists, and the test needs no fixture data. */
    unsigned short self_path[520];
    DWORD len = GetModuleFileNameW(0, self_path, 520);
    open_fn open = (open_fn)f->vtable[4];
    object* file = 0;
    pass &= ok("d4 OpenFile(own executable)", len != 0 && open(f, self_path, file_iid, (void**)&file) == 0 && file != 0);
    if (file) {
        pass &= ok("d4 live file prevents staging reconfiguration", ((staging_fn)f->vtable[8])(f, 0) < 0);
        pass &= ok("d4 AddRef -> 2", ((refcount_fn)file->vtable[1])(file) == 2);
        pass &= ok("d4 Release -> 1", ((refcount_fn)file->vtable[2])(file) == 1);
        object* alias = (object*)1;
        qi_fn query = (qi_fn)file->vtable[0];
        pass &= ok("d4 unknown file interface clears output", query(file, other_iid, (void**)&alias) == (int)0x80004002 && !alias);
        pass &= ok("d4 query file interface", query(file, file_iid, (void**)&alias) == 0 && alias == file);
        unsigned refs = ((refcount_fn)file->vtable[2])(file);
        pass &= ok("d4 queried reference survives original release", refs == 1);
        if (refs == 1 && alias) {
            handle_fn get_handle = (handle_fn)alias->vtable[4];
            close_fn close = (close_fn)alias->vtable[3];
            HANDLE h = get_handle(alias);
            long long size = 0;
            pass &= ok("d4 caller can close returned handle", GetFileSizeEx(h, &size) && size > 0 && CloseHandle(h));
            h = get_handle(alias);
            close(alias);
            close(alias);
            pass &= ok("d4 closed file refuses new handle", get_handle(alias) == (HANDLE)-1);
            pass &= ok("d4 released file object", ((refcount_fn)alias->vtable[2])(alias) == 0);
            pass &= ok("d4 independent handle survives close and release", GetFileSizeEx(h, &size) && size > 0 && CloseHandle(h));
        }
    }
    static const unsigned short missing[] = {'n', 'o', '-', 's', 'u', 'c', 'h', '.', 'r', 'p', 'f', 0};
    object* none = (object*)1;
    pass &= ok("d5 OpenFile(missing) is HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)",
               open(f, missing, file_iid, (void**)&none) == (int)0x80070002 && none == 0);
    finish(1, pass);
}
