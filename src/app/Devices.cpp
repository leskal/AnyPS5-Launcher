#include "app/Devices.hpp"

#include <algorithm>
#include <cstdint>

#include <SDL3/SDL.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

namespace app {

std::vector<std::string> GraphicsCards() {
    std::vector<std::string> names;
#ifdef _WIN32
    SDL_SharedObject* library = SDL_LoadObject("vulkan-1.dll");
#else
    SDL_SharedObject* library = SDL_LoadObject("libvulkan.so.1");
#endif
    if (library == nullptr) return names;
    const auto load = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_LoadFunction(library, "vkGetInstanceProcAddr"));
    const auto create = load != nullptr ? reinterpret_cast<PFN_vkCreateInstance>(load(VK_NULL_HANDLE, "vkCreateInstance")) : nullptr;
    VkApplicationInfo application{};
    application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    application.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &application;
    VkInstance instance = VK_NULL_HANDLE;
    if (create != nullptr && create(&info, nullptr, &instance) == VK_SUCCESS) {
        const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(load(instance, "vkEnumeratePhysicalDevices"));
        const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(load(instance, "vkGetPhysicalDeviceProperties"));
        const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(load(instance, "vkDestroyInstance"));
        std::uint32_t count = 0;
        if (enumerate != nullptr && properties != nullptr && enumerate(instance, &count, nullptr) == VK_SUCCESS && count > 0) {
            std::vector<VkPhysicalDevice> devices(count);
            const auto result = enumerate(instance, &count, devices.data());
            if (result == VK_SUCCESS || result == VK_INCOMPLETE) {
                for (std::uint32_t i = 0; i < count; ++i) {
                    VkPhysicalDeviceProperties found{};
                    properties(devices[i], &found);
                    // AnyPS5 needs Vulkan 1.1.
                    if (found.apiVersion < VK_API_VERSION_1_1 || found.deviceName[0] == 0) continue;
                    if (std::find(names.begin(), names.end(), found.deviceName) == names.end()) names.emplace_back(found.deviceName);
                }
            }
        }
        if (destroy != nullptr) destroy(instance, nullptr);
    }
    SDL_UnloadObject(library);
    return names;
}

std::vector<std::string> Microphones() {
    std::vector<std::string> names;
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) return names;
    int count = 0;
    if (SDL_AudioDeviceID* devices = SDL_GetAudioRecordingDevices(&count)) {
        for (int i = 0; i < count; ++i) {
            if (const char* name = SDL_GetAudioDeviceName(devices[i]); name != nullptr && *name != '\0') names.emplace_back(name);
        }
        SDL_free(devices);
    }
    std::sort(names.begin(), names.end());
    std::vector<std::string> once;
    for (const auto& name : names) {
        if (std::count(names.begin(), names.end(), name) == 1) once.push_back(name);
    }
    return once;
}

}  // namespace app
