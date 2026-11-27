// COM-style objects served by the runtime DLLs (xgameruntime QueryApiImpl, GameInputCreate, ...),
// with a diagnostic vtable.
//
// Each object is static and has a vtable of kSlots entries:
//   - slot 0 QueryInterface, slot 1 AddRef and slot 2 Release are implemented. The object is
//     static, so the reference count is not tracked.
//   - Every slot without an implementation logs
//     "harness-stub: <dll>!<object>[slot N] called (unimplemented)" with the caller
//     and the arguments, and ends the process with exit code 86. It never returns a guessed
//     value.
//   - An implementation replaces a slot in the object's setup function, which runs from
//     DllMain (process attach), before the title can call QueryApiImpl.
#pragma once

#include <stdint.h>

#include <rt/diag.hpp>
#include <rt/guid.hpp>

namespace rt::com {

using HRESULT = int32_t;
inline constexpr HRESULT kOk = 0;
inline constexpr HRESULT kNoInterface = static_cast<HRESULT>(0x80004002);
inline constexpr HRESULT kPointer = static_cast<HRESULT>(0x80004003);
inline constexpr HRESULT kInvalidArg = static_cast<HRESULT>(0x80070057);
inline constexpr HRESULT kOutOfMemory = static_cast<HRESULT>(0x8007000E);

inline constexpr unsigned kSlots = 256; // enough for ID3D12Device and its console extensions

inline constexpr uint64_t kObjectMagic = 0x4a424f2d4c525448; // "HTRL-OBJ"

struct Object {
    void** vtable;    // first member: the title reads it as a COM object
    const char* dll;  // for the log: the DLL that serves the object
    const char* name; // for the log
    const Guid* iid;  // the interface id this object answers besides IUnknown (may be null)
    uint64_t magic = kObjectMagic; // lets a diagnostic slot tell our objects from other `this`
};

// Fills `vt` with the diagnostic slots and the three IUnknown methods.
void init_vtable(void** vt);

// Logs a call of an implemented method (first calls in full, then powers of two).
void log_call(const Object* self, unsigned slot, const char* method, uint64_t* counter,
              void* caller, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0);

} // namespace rt::com
