/* Original data for the OS loader test. The pointer initializer requires a DIR64 fixup. */
__declspec(dllexport) int fixture_data = 17;
__declspec(dllexport) int* const fixture_pointer = &fixture_data;
__declspec(dllexport) unsigned char fixture_zero[8192];

__declspec(dllexport) int fixture_read(void) { return fixture_data; }

int _DllMainCRTStartup(void* module, unsigned reason, void* reserved) {
    (void)module;
    (void)reserved;
    if (reason == 1) { /* DLL_PROCESS_ATTACH */
        fixture_data += 1;
    }
    return 1;
}
