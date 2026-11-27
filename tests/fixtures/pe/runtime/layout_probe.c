/* Windows x64 reference probe, linked only against the test DLL and system libraries. */
#include <stddef.h>
#include <stdint.h>

typedef struct {
    void* base;
    void* allocation_base;
    unsigned allocation_protect;
    unsigned short partition_id;
    size_t region_size;
    unsigned state, protect, type;
} memory_basic_information;

_Static_assert(sizeof(memory_basic_information) == 48, "Windows x64 MEMORY_BASIC_INFORMATION");
_Static_assert(offsetof(memory_basic_information, protect) == 36, "Windows x64 Protect");

__declspec(dllimport) size_t VirtualQuery(const void*, memory_basic_information*, size_t);
__declspec(dllimport) void* GetModuleHandleW(const unsigned short*);
__declspec(dllimport) int printf(const char*, ...);
__declspec(dllimport) __declspec(noreturn) void exit(int);

__declspec(dllimport) extern int fixture_data;
__declspec(dllimport) extern int* const fixture_pointer;
__declspec(dllimport) extern unsigned char fixture_zero[8192];
__declspec(dllimport) int fixture_read(void);

enum {
    page_readonly = 0x02,
    page_readwrite = 0x04,
    page_writecopy = 0x08,
    page_execute_read = 0x20,
    mem_commit = 0x1000,
    mem_image = 0x1000000,
};

static int page_matches(const char* name, const void* address, void* module, unsigned expected) {
    memory_basic_information region;
    if (VirtualQuery(address, &region, sizeof(region)) != sizeof(region)) {
        printf("VirtualQuery failed for %s\n", name);
        return 0;
    }
    printf("%s protect=0x%x type=0x%x state=0x%x\n", name, region.protect, region.type,
           region.state);
    /* Windows can expose a writable private image page as copy-on-write. */
    return region.allocation_base == module && region.state == mem_commit &&
           region.type == mem_image &&
           (region.protect == expected ||
            (expected == page_readwrite && region.protect == page_writecopy));
}

static int run(void) {
    void* exe = GetModuleHandleW(NULL);
    void* dll = GetModuleHandleW(L"layout-fixture.dll");
    /* The fixed EXE occupies the DLL's preferred base before its imports are loaded. */
    printf("preferred=%p exe=%p dll=%p\n", (void*)(uintptr_t)FIXTURE_BASE, exe, dll);
    if ((uintptr_t)exe != FIXTURE_BASE || dll == NULL || dll == exe) {
        return 1;
    }
    if (!page_matches("headers", dll, dll, page_readonly) ||
        !page_matches("code", (const void*)&fixture_read, dll, page_execute_read) ||
        !page_matches("constant pointer", &fixture_pointer, dll, page_readonly) ||
        !page_matches("data", &fixture_data, dll, page_readwrite) ||
        !page_matches("zero tail", &fixture_zero[8191], dll, page_readwrite)) {
        return 2;
    }
    printf("relocated pointer=%p imported data=%p\n", (void*)fixture_pointer, (void*)&fixture_data);
    if (fixture_pointer != &fixture_data || fixture_read() != 18) {
        return 3;
    }
    for (size_t i = 0; i < sizeof(fixture_zero); ++i) {
        if (fixture_zero[i] != 0) {
            printf("zero tail mismatch at %zu\n", i);
            return 4;
        }
    }
    *fixture_pointer = 29;
    return fixture_read() == 29 ? 0 : 5;
}

void start(void) { exit(run()); }
