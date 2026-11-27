// Private ABI and ownership shared by XCRDAPI's heap-backed COM objects.
#pragma once

#include <rt/com.hpp>

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
__declspec(dllimport) void AcquireSRWLockExclusive(void**);
__declspec(dllimport) void ReleaseSRWLockExclusive(void**);
}

namespace ds {
using namespace rt::com;

template <class T>
uint32_t add_ref(T* obj) {
    return __atomic_add_fetch(&obj->refs, 1, __ATOMIC_RELAXED);
}

template <class T>
HRESULT query(T* obj, const void* iid, void** out) {
    if (!out)
        return kPointer;
    *out = nullptr;
    if (!iid || !(rt::same(iid, rt::kIUnknown) || rt::same(iid, *obj->header.iid)))
        return kNoInterface;
    add_ref(obj);
    *out = obj;
    return kOk;
}

struct File {
    Object header;
    void* handle;
    uint32_t refs;
    void* lock;
};
uint32_t file_release(File* file);

} // namespace ds
