// Task queues and XAsync (xasync.cpp): the task-queue provider's methods, and the async
// machinery other providers (user, ...) build their asynchronous calls on.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace xgr {

using HRESULT = int32_t;

// XAsyncBlock and XAsyncProviderData (public GDK headers XAsync.h / XAsyncProvider.h).
struct AsyncBlock {
    void* queue;
    void* context;
    void (*callback)(AsyncBlock*);
    uintptr_t internal[4]; // ours: state, status, required result size, flags
};
static_assert(sizeof(AsyncBlock) == 56);
struct AsyncProviderData {
    AsyncBlock* async;
    size_t buffer_size;
    void* buffer;
    void* context;
};
// XAsyncOp
enum : uint32_t { kOpBegin = 0, kOpDoWork = 1, kOpGetResult = 2, kOpCancel = 3, kOpCleanup = 4 };
using AsyncProvider = HRESULT (*)(uint32_t op, const AsyncProviderData* data);

inline constexpr HRESULT kPending = static_cast<HRESULT>(0x8000000A);      // E_PENDING
inline constexpr HRESULT kAbort = static_cast<HRESULT>(0x80004004);        // E_ABORT
inline constexpr HRESULT kNoTaskQueue = static_cast<HRESULT>(0x800701AB);  // E_NO_TASK_QUEUE

// Fills the task-queue provider's slots.
void setup_task_queue(void** vt);

// The XAsyncProvider.h contract, for this DLL's own providers.
HRESULT async_begin(AsyncBlock* block, void* context, const void* identity, const char* name,
                    AsyncProvider provider);
HRESULT async_schedule(AsyncBlock* block, uint32_t delay_ms);
void async_complete(AsyncBlock* block, HRESULT result, size_t required);
HRESULT async_get_result(AsyncBlock* block, const void* identity, size_t size, void* buffer,
                         size_t* used);

} // namespace xgr
