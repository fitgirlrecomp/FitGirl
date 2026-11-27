__declspec(dllexport) int aux_value(void) { return 3; }
int _DllMainCRTStartup(void* module, unsigned reason, void* reserved) {
    (void)module;
    (void)reason;
    (void)reserved;
    return 1;
}
