// Own-program control: no compatibility runtime, shaders, allocations or submissions.
// Identical Vulkan calls under Wine and the native loader, toggling explicit device cleanup.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#ifdef PROBE_NATIVE
#include <dlfcn.h>

#include <cstdio>
#include <cstdlib>
static void put(const char* s) {
    std::fputs(s, stdout);
}
[[noreturn]] static void finish(int api, int pass) {
    put(api ? (pass ? "result PASS\n" : "result FAIL\n") : "result ERROR\n");
    std::fflush(stdout);
    std::exit(api ? (pass ? 0 : 1) : 2);
}
static void* library() {
    return dlopen("libvulkan.so.1", RTLD_NOW);
}
static void* symbol(void* h, const char* n) {
    return dlsym(h, n);
}
#else
extern "C" {
#include "../../fixtures/runtime/tls/common.h"
__declspec(dllimport) void* LoadLibraryW(const wchar_t*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
}
extern "C" {
int _fltused;
}
static void* library() {
    return LoadLibraryW(L"vulkan-1.dll");
}
static void* symbol(void* h, const char* n) {
    return GetProcAddress(h, n);
}
#endif
extern "C" void start() {
    void* lib = library();
    auto gip =
        lib ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(symbol(lib, "vkGetInstanceProcAddr"))
            : nullptr;
    if (!gip)
        finish(0, 0);
    auto create = reinterpret_cast<PFN_vkCreateInstance>(gip(VK_NULL_HANDLE, "vkCreateInstance"));
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &app;
    VkInstance instance{};
    if (!create || create(&ci, nullptr, &instance) != VK_SUCCESS)
        finish(0, 0);
#define IP(type, name)                                                                             \
    auto name = reinterpret_cast<PFN_##type>(gip(instance, #type));                                \
    if (!name)                                                                                     \
    finish(0, 0)
    IP(vkEnumeratePhysicalDevices, enumerate);
    IP(vkGetPhysicalDeviceQueueFamilyProperties, families);
    IP(vkCreateDevice, create_device);
    IP(vkGetDeviceProcAddr, gdp);
    IP(vkDestroyInstance, destroy_instance);
    uint32_t count = 8;
    VkPhysicalDevice physical[8]{};
    if (enumerate(instance, &count, physical) != VK_SUCCESS || !count)
        finish(0, 0);
    VkQueueFamilyProperties qs[32]{};
    count = 32;
    families(physical[0], &count, qs);
    uint32_t family = 0;
    for (; family < count && !(qs[family].queueFlags & VK_QUEUE_GRAPHICS_BIT); ++family) {
    }
    if (family == count)
        finish(0, 0);
    float priority = 1;
    VkDeviceQueueCreateInfo queue{};
    queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue.queueFamilyIndex = family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo dc{};
    dc.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dc.queueCreateInfoCount = 1;
    dc.pQueueCreateInfos = &queue;
    VkDevice device{};
    if (create_device(physical[0], &dc, nullptr, &device) != VK_SUCCESS)
        finish(0, 0);
#ifndef PROBE_LEAK
    auto destroy_device = reinterpret_cast<PFN_vkDestroyDevice>(gdp(device, "vkDestroyDevice"));
    if (!destroy_device)
        finish(0, 0);
    destroy_device(device, nullptr);
    destroy_instance(instance, nullptr);
    put("explicit cleanup complete\n");
#else
    put("device deliberately left live for shutdown control\n");
#endif
    finish(1, 1);
}
#ifdef PROBE_NATIVE
int main() {
    start();
}
#endif
