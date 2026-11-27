/* Exports are defined by fixlib.def (name, NONAME ordinal, forwarder). */
int _fltused = 0;
int add(int a, int b) { return a + b; }
double scale(double x) { return x * 2.5; }
int by_ordinal(void) { return 42; }
int _DllMainCRTStartup(void* module, unsigned reason, void* reserved) {
    (void)module;
    (void)reason;
    (void)reserved;
    return 1;
}
