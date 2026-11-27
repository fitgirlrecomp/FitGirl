// Provider table of QueryApiImpl (providers.cpp).
#pragma once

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

} // namespace xgr
