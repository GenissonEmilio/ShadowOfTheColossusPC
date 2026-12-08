#include "vk_desktop_loader.h"

#include <bit>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace native_renderer::vulkan
{
#define SOTC_VK_CORE(name) PFN_##name name = nullptr;
#define SOTC_VK_WSI(name) SOTC_VK_CORE(name)
#include "vk_desktop_functions.inc"
#undef SOTC_VK_WSI
#undef SOTC_VK_CORE

    namespace
    {
#if defined(_WIN32)
        using Library = HMODULE;
#if defined(SOTC_VULKAN_TEST_MISSING_LOADER)
        constexpr wchar_t kLoaderName[] = L"sotc-vulkan-missing-loader-test.dll";
#else
        constexpr wchar_t kLoaderName[] = L"vulkan-1.dll";
#endif

        Library openLoader()
        {
            auto module = LoadLibraryExW(kLoaderName, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
#if defined(SOTC_VULKAN_TEST_LOCAL_LOADER)
            if (!module)
                // The lab's app-local loader still imports Windows system DLLs.
                module = LoadLibraryExW(kLoaderName, nullptr,
                                        LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
#endif
            return module;
        }

        FARPROC symbol(Library library, const char *name) { return GetProcAddress(library, name); }
#else
        using Library = void *;
#if defined(SOTC_VULKAN_TEST_MISSING_LOADER)
        constexpr char kLoaderName[] = "libsotc-vulkan-missing-loader-test.so";
#else
        constexpr char kLoaderName[] = "libvulkan.so.1";
#endif

        Library openLoader() { return dlopen(kLoaderName, RTLD_LOCAL | RTLD_NOW); }
        void *symbol(Library library, const char *name) { return dlsym(library, name); }
#endif

        struct LoaderStatus
        {
            const char *coreError = nullptr;
            const char *surfaceError = nullptr;
        };

        template <typename Function>
        void loadFunction(Library library, Function &function, const char *name,
                          const char *&firstFailure, const char *message)
        {
            function = std::bit_cast<Function>(symbol(library, name));
            if (!function && !firstFailure)
                firstFailure = message;
        }

        LoaderStatus initialize()
        {
            // Keep the module loaded for the process lifetime, including the
            // destruction of Vulkan resources owned by other static objects.
            const auto library = openLoader();
            if (!library)
                return {"Vulkan system loader is unavailable", nullptr};

            LoaderStatus status;
#define SOTC_VK_CORE(name) loadFunction(library, name, #name, status.coreError, "Vulkan loader entry point is missing: " #name);
#define SOTC_VK_WSI(name) loadFunction(library, name, #name, status.surfaceError, "Vulkan loader entry point is missing: " #name);
#include "vk_desktop_functions.inc"
#undef SOTC_VK_WSI
#undef SOTC_VK_CORE
            return status;
        }
    }

    bool initializeDesktopVulkanLoader(bool needsSurface, std::string &error)
    {
        // The exported trampolines dispatch by Vulkan handle. They remain
        // usable when different instances or devices are active concurrently.
        static const auto status = initialize();
        const char *failure = status.coreError;
        if (!failure && needsSurface)
            failure = status.surfaceError;
        if (failure)
        {
            error = failure;
            return false;
        }
        return true;
    }
}
