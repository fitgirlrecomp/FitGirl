// Diagnostic vtables for the runtime DLLs' COM-style objects (see rt/com.hpp).
#include <rt/com.hpp>

namespace rt::com {
namespace {

#ifndef RT_DLL_NAME
#error "RT_DLL_NAME must name the DLL (set by harness_runtime_dll)"
#endif

[[noreturn]] void missing_slot(const Object* self, unsigned slot, void* caller, uint64_t a,
                               uint64_t b, uint64_t c) {
    // `this` is the title's first argument: it is not always one of our objects (a method may
    // be called with another pointer), so the object's fields are read only after the magic
    // matches. The DLL name is a compile-time constant.
    const bool ours = self != nullptr && self->magic == kObjectMagic;
    // For a `this` that is not ours, record its first words (vtable pointer and fields) so the
    // object's provenance can be identified from the log. The title's pointer may be unmapped,
    // so this is only done for pointers in the user address range and guarded by the stub
    // running in a process that already faulted on nothing; it is best effort diagnostics.
    uint64_t w0 = 0, w1 = 0, w2 = 0;
    const char* vt_name = nullptr;
    if (!ours && self != nullptr && reinterpret_cast<uint64_t>(self) >= 0x10000 &&
        reinterpret_cast<uint64_t>(self) < 0x7ffffffe0000) {
        const auto* q = reinterpret_cast<const uint64_t*>(self);
        w0 = q[0];
        w1 = q[1];
        w2 = q[2];
        vt_name = vtable_name(reinterpret_cast<const void*>(w0));
    }
    rt::Line()
        .str("harness-stub: " RT_DLL_NAME "!")
        .str(ours ? self->name
                   : vt_name != nullptr ? vt_name
                                        : "(this is not one of our objects)")
        .str("[slot ")
        .dec(slot)
        .str(" offset ")
        .hex(slot * 8)
        .str("] called (unimplemented), return address ")
        .hex(reinterpret_cast<uint64_t>(caller))
        .str(", this=")
        .hex(reinterpret_cast<uint64_t>(self))
        .str(" rdx=")
        .hex(a)
        .str(" r8=")
        .hex(b)
        .str(" r9=")
        .hex(c)
        .str(" this[0..2]=")
        .hex(w0)
        .str(",")
        .hex(w1)
        .str(",")
        .hex(w2)
        .emit();
    ExitProcess(rt::kStubExitCode);
}

template <unsigned Slot>
uint64_t missing(const Object* self, uint64_t a, uint64_t b, uint64_t c) {
    missing_slot(self, Slot, __builtin_return_address(0), a, b, c);
}

using Fn = uint64_t (*)(const Object*, uint64_t, uint64_t, uint64_t);
template <class T, T... I>
struct Table {
    static constexpr Fn fns[] = {&missing<I>...};
};
using Missing = __make_integer_seq<Table, unsigned, kSlots>;

HRESULT query_interface(const Object* self, const void* iid, void** out) {
    if (out == nullptr)
        return kPointer;
    *out = nullptr;
    const bool known =
        iid != nullptr && (same(iid, kIUnknown) || (self->iid != nullptr && same(iid, *self->iid)));
    rt::Line l;
    l.str(self->dll).str(": ").str(self->name).str(".QueryInterface iid=").guid(iid);
    l.str(known ? " -> self" : " -> E_NOINTERFACE").emit();
    if (!known)
        return kNoInterface;
    // A successful query hands out a reference (COM rule): through the object's own AddRef, so
    // heap objects with real counts (their slot 1) stay alive until the queried pointer is
    // released too; static objects keep the counting-free add_ref below. Regression:
    // tests/fixtures/runtime/xg/xg_test.c x3 (Release(original) returned 0 and freed the object).
    using AddRef = uint32_t (*)(Object*);
    reinterpret_cast<AddRef>(self->vtable[1])(const_cast<Object*>(self));
    *out = const_cast<Object*>(self);
    return kOk;
}

// The objects are static: AddRef and Release do not count.
uint32_t add_ref(const Object*) {
    return 1;
}

} // namespace

namespace {
constexpr unsigned kMaxNamedVtables = 32;
struct NamedVtable {
    const void* vt;
    const char* name;
};
constinit NamedVtable g_named[kMaxNamedVtables] = {};
constinit uint32_t g_named_count = 0;
} // namespace

const char* vtable_name(const void* vt) {
    const uint32_t n = __atomic_load_n(&g_named_count, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n && i < kMaxNamedVtables; ++i)
        if (g_named[i].vt == vt)
            return g_named[i].name;
    return nullptr;
}

void init_vtable(void** vt, const char* name) {
    if (name != nullptr) {
        const uint32_t i = __atomic_fetch_add(&g_named_count, 1, __ATOMIC_RELAXED);
        if (i < kMaxNamedVtables) {
            g_named[i] = NamedVtable{vt, name};
            __atomic_thread_fence(__ATOMIC_RELEASE);
        }
    }
    for (unsigned i = 0; i < kSlots; ++i)
        vt[i] = reinterpret_cast<void*>(Missing::fns[i]);
    vt[0] = reinterpret_cast<void*>(&query_interface);
    vt[1] = reinterpret_cast<void*>(&add_ref);
    vt[2] = reinterpret_cast<void*>(&add_ref);
}

void log_call(const Object* self, unsigned slot, const char* method, uint64_t* counter,
              void* caller, uint64_t a, uint64_t b, uint64_t c) {
    const uint64_t n = rt::bump(counter);
    if (!rt::should_log(n, 32))
        return;
    rt::Line()
        .str(self->dll)
        .str(": ")
        .str(self->name)
        .str("[")
        .dec(slot)
        .str("] ")
        .str(method)
        .str(" #")
        .dec(n)
        .kv("a", a)
        .kv("b", b)
        .kv("c", c)
        .kv("caller", reinterpret_cast<uint64_t>(caller))
        .emit();
}

} // namespace rt::com
