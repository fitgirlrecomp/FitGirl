// Provider table of QueryApiImpl (providers.cpp).
#pragma once

#include <stdint.h>

namespace rt::com {
struct Object;
}

namespace xgr {

using rt::com::Object;

struct Lookup {
    bool provider_known; // the provider id is in the table
    Object* object;      // non-null when the interface id matches too
    const char* name;
};

// Builds every object's vtable. Called once, from DllMain (process attach).
void setup_providers();

Lookup find_provider(const void* provider, const void* iid);

// The one local user (providers.cpp), for other areas.
bool is_local_user(const void* user);
uint64_t local_user_xuid();

// Game saves (gamesave.cpp).
void setup_gamesave(void** vt);

} // namespace xgr
