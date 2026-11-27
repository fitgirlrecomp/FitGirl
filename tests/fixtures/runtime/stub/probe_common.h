/* Shared by the stub probes (own programs, no CRT). */
typedef void* HANDLE;
typedef unsigned long DWORD;
typedef int BOOL;
__declspec(dllimport) HANDLE GetStdHandle(DWORD);
__declspec(dllimport) BOOL WriteFile(HANDLE, const void*, DWORD, DWORD*, void*);
__declspec(dllimport) __attribute__((noreturn)) void ExitProcess(unsigned);

static void say(const char* s) {
    DWORD n = 0, done = 0;
    while (s[n]) ++n;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &done, 0);
}
