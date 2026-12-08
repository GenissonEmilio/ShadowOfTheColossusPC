#include "vk_context.h"

#include <algorithm>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <utility>

namespace native_renderer::vulkan
{
    namespace
    {
        template <typename T, typename Enumerate>
        VkResult enumerate(std::vector<T> &values, Enumerate query)
        {
            // The list can change between the count and data calls.
            for (int attempt = 0; attempt < 4; ++attempt)
            {
                uint32_t count = 0;
                VkResult result = query(&count, nullptr);
                if (result != VK_SUCCESS)
                    return result;
                values.resize(count);
                if (count == 0)
                    return VK_SUCCESS;
                result = query(&count, values.data());
                if (result == VK_INCOMPLETE)
                    continue;
                if (result == VK_SUCCESS)
                    values.resize(count);
                return result;
            }
            return VK_INCOMPLETE;
        }

        bool hasExtension(const std::vector<VkExtensionProperties> &available, const char *name)
        {
            return std::any_of(available.begin(), available.end(), [name](const VkExtensionProperties &extension) {
                return std::strcmp(extension.extensionName, name) == 0;
            });
        }

        void addExtension(std::vector<const char *> &extensions, const char *name)
        {
            if (std::none_of(extensions.begin(), extensions.end(), [name](const char *extension) {
                    return std::strcmp(extension, name) == 0;
                }))
                extensions.push_back(name);
        }

        std::string resultError(const char *operation, VkResult result)
        {
            return std::string(operation) + " returned VkResult " + std::to_string(result);
        }

        bool supportsDeviceFormat(VkPhysicalDevice device, VkFormat format, VkImageTiling tiling,
                            VkFormatFeatureFlags required)
        {
            VkFormatProperties properties{};
            vkGetPhysicalDeviceFormatProperties(device, format, &properties);
            if (tiling == VK_IMAGE_TILING_OPTIMAL)
                return (properties.optimalTilingFeatures & required) == required;
            if (tiling == VK_IMAGE_TILING_LINEAR)
                return (properties.linearTilingFeatures & required) == required;
            return false;
        }

        struct Candidate
        {
            VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
            VkPhysicalDeviceProperties properties{};
            uint32_t graphicsFamily = UINT32_MAX;
            uint32_t presentFamily = UINT32_MAX;
            int rank = 0;
        };

        std::string selectQueues(Candidate &candidate, VkSurfaceKHR surface)
        {
            uint32_t count = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(candidate.physicalDevice, &count, nullptr);
            if (count == 0)
                return "no queue families";
            std::vector<VkQueueFamilyProperties> families(count);
            vkGetPhysicalDeviceQueueFamilyProperties(candidate.physicalDevice, &count, families.data());
            for (uint32_t i = 0; i < count; ++i)
            {
                const auto &family = families[i];
                if (family.queueCount == 0)
                    continue;
                const bool graphics = (family.queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
                VkBool32 present = VK_FALSE;
                if (surface)
                {
                    const VkResult result = vkGetPhysicalDeviceSurfaceSupportKHR(candidate.physicalDevice, i, surface, &present);
                    if (result != VK_SUCCESS)
                        return resultError("vkGetPhysicalDeviceSurfaceSupportKHR", result);
                }
                if (graphics && present)
                {
                    candidate.graphicsFamily = candidate.presentFamily = i;
                    return {};
                }
                if (graphics && candidate.graphicsFamily == UINT32_MAX)
                    candidate.graphicsFamily = i;
                if (present && candidate.presentFamily == UINT32_MAX)
                    candidate.presentFamily = i;
            }
            if (candidate.graphicsFamily == UINT32_MAX)
                return "no graphics queue";
            if (surface && candidate.presentFamily == UINT32_MAX)
                return "no presentation queue for the surface";
            return {};
        }

        std::string checkSurface(VkPhysicalDevice device, VkSurfaceKHR surface)
        {
            std::vector<VkExtensionProperties> available;
            VkResult result = enumerate(available, [device](uint32_t *count, VkExtensionProperties *extensions) {
                return vkEnumerateDeviceExtensionProperties(device, nullptr, count, extensions);
            });
            if (result != VK_SUCCESS)
                return resultError("vkEnumerateDeviceExtensionProperties", result);
            if (!hasExtension(available, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
                return "VK_KHR_swapchain unavailable";

            VkSurfaceCapabilitiesKHR capabilities{};
            result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(device, surface, &capabilities);
            if (result != VK_SUCCESS)
                return resultError("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", result);
            if (!(capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
                return "surface does not support transfer to swapchain images";

            uint32_t count = 0;
            result = vkGetPhysicalDeviceSurfaceFormatsKHR(device, surface, &count, nullptr);
            if (result != VK_SUCCESS)
                return resultError("vkGetPhysicalDeviceSurfaceFormatsKHR", result);
            if (count == 0)
                return "no surface formats";

            result = vkGetPhysicalDeviceSurfacePresentModesKHR(device, surface, &count, nullptr);
            if (result != VK_SUCCESS)
                return resultError("vkGetPhysicalDeviceSurfacePresentModesKHR", result);
            if (count == 0)
                return "no surface presentation modes";
            return {};
        }

        std::string inspectCandidate(Candidate &candidate, VkSurfaceKHR surface)
        {
            if (candidate.properties.apiVersion < VK_API_VERSION_1_0)
                return "Vulkan 1.0 unavailable";

            std::string error = selectQueues(candidate, surface);
            if (!error.empty())
                return error;

            constexpr VkFormatFeatureFlags colorFeatures = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
            constexpr VkFormatFeatureFlags depthFeatures = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
            const auto device = candidate.physicalDevice;
            if (!supportsDeviceFormat(device, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TILING_OPTIMAL, colorFeatures))
                return "RGBA8 color attachment, blending or filtered sampling unavailable";
            if (!supportsDeviceFormat(device, VK_FORMAT_D32_SFLOAT, VK_IMAGE_TILING_OPTIMAL, depthFeatures) &&
                !supportsDeviceFormat(device, VK_FORMAT_D16_UNORM, VK_IMAGE_TILING_OPTIMAL, depthFeatures))
                return "D32 and D16 depth attachments unavailable";

            if (surface)
            {
                error = checkSurface(device, surface);
                if (!error.empty())
                    return error;
            }

            switch (candidate.properties.deviceType)
            {
            case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: candidate.rank = 8; break;
            case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: candidate.rank = 6; break;
            case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: candidate.rank = 4; break;
            case VK_PHYSICAL_DEVICE_TYPE_CPU: candidate.rank = 0; break;
            default: candidate.rank = 2; break;
            }
            if (candidate.presentFamily == candidate.graphicsFamily)
                ++candidate.rank;
            return {};
        }

        VkResult createDevice(const Candidate &candidate, bool needsPresent, VkDevice &device)
        {
            const float priority = 1.0f;
            std::array<VkDeviceQueueCreateInfo, 2> queues{};
            queues[0].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
            queues[0].queueFamilyIndex = candidate.graphicsFamily;
            queues[0].queueCount = 1;
            queues[0].pQueuePriorities = &priority;

            uint32_t queueCount = 1;
            if (needsPresent && candidate.presentFamily != candidate.graphicsFamily)
            {
                queues[1] = queues[0];
                queues[1].queueFamilyIndex = candidate.presentFamily;
                ++queueCount;
            }

            const char *extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
            VkDeviceCreateInfo createInfo{};
            createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
            createInfo.queueCreateInfoCount = queueCount;
            createInfo.pQueueCreateInfos = queues.data();
#if !defined(__ANDROID__)
            VkPhysicalDeviceFeatures supported{};
            vkGetPhysicalDeviceFeatures(candidate.physicalDevice, &supported);
            VkPhysicalDeviceFeatures enabled{};
            enabled.depthClamp = supported.depthClamp;
            createInfo.pEnabledFeatures = &enabled;
#endif
            if (needsPresent)
            {
                createInfo.enabledExtensionCount = 1;
                createInfo.ppEnabledExtensionNames = &extension;
            }
            return vkCreateDevice(candidate.physicalDevice, &createInfo, nullptr, &device);
        }
    }

    Context::~Context()
    {
        shutdown();
    }

    bool Context::initialize(const ContextOptions &options, std::string &error)
    {
        shutdown();
        error.clear();
        const auto fail = [this, &error](std::string reason) {
            shutdown();
            error = std::move(reason);
            return false;
        };

#if defined(PS2X_VULKAN_OPTIONAL_LOADER)
        if (!initializeDesktopVulkanLoader(bool(options.createSurface), error))
            return false;
#endif

        uint32_t loaderVersion = VK_API_VERSION_1_0;
        const auto enumerateVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
            vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
        if (enumerateVersion)
        {
            const VkResult result = enumerateVersion(&loaderVersion);
            if (result != VK_SUCCESS)
                return fail(resultError("vkEnumerateInstanceVersion", result));
        }
        uint32_t instanceVersion = loaderVersion >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0;

        std::vector<const char *> enabledExtensions;
        for (const char *name : options.instanceExtensions)
        {
            if (!name || !*name)
                return fail("empty Vulkan instance extension name");
            addExtension(enabledExtensions, name);
        }
        if (options.createSurface)
            addExtension(enabledExtensions, VK_KHR_SURFACE_EXTENSION_NAME);

        if (!enabledExtensions.empty())
        {
            std::vector<VkExtensionProperties> available;
            const VkResult result = enumerate(available, [](uint32_t *count, VkExtensionProperties *extensions) {
                return vkEnumerateInstanceExtensionProperties(nullptr, count, extensions);
            });
            if (result != VK_SUCCESS)
                return fail(resultError("vkEnumerateInstanceExtensionProperties", result));
            for (const char *name : enabledExtensions)
                if (!hasExtension(available, name))
                    return fail(std::string("required Vulkan instance extension unavailable: ") + name);
        }

        VkApplicationInfo application{};
        application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        application.pApplicationName = "Shadow of the Colossus";
        application.pEngineName = "PS2RetroX";
        application.apiVersion = instanceVersion;

        VkInstanceCreateInfo instanceInfo{};
        instanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        instanceInfo.pApplicationInfo = &application;
        instanceInfo.enabledExtensionCount = static_cast<uint32_t>(enabledExtensions.size());
        instanceInfo.ppEnabledExtensionNames = enabledExtensions.data();
        VkInstance createdInstance = VK_NULL_HANDLE;
        VkResult result = vkCreateInstance(&instanceInfo, nullptr, &createdInstance);
        if (result == VK_ERROR_INCOMPATIBLE_DRIVER && instanceVersion != VK_API_VERSION_1_0)
        {
            instanceVersion = VK_API_VERSION_1_0;
            application.apiVersion = instanceVersion;
            result = vkCreateInstance(&instanceInfo, nullptr, &createdInstance);
        }
        if (result != VK_SUCCESS)
            return fail(resultError("vkCreateInstance", result));
        instance = createdInstance;

        if (options.createSurface)
        {
            VkSurfaceKHR createdSurface = VK_NULL_HANDLE;
            result = options.createSurface(instance, &createdSurface);
            if (result != VK_SUCCESS)
                return fail(resultError("Vulkan surface creation", result));
            if (!createdSurface)
                return fail("Vulkan surface creation returned an empty surface");
            surface = createdSurface;
        }

        std::vector<VkPhysicalDevice> physicalDevices;
        result = enumerate(physicalDevices, [this](uint32_t *count, VkPhysicalDevice *devices) {
            return vkEnumeratePhysicalDevices(instance, count, devices);
        });
        if (result != VK_SUCCESS)
            return fail(resultError("vkEnumeratePhysicalDevices", result));
        if (physicalDevices.empty())
            return fail("no Vulkan physical devices found");

        std::vector<Candidate> candidates;
        std::string rejected;
        const auto reject = [&rejected](const Candidate &candidate, const std::string &reason) {
            if (!rejected.empty())
                rejected += " | ";
            rejected += candidate.properties.deviceName;
            rejected += ": " + reason;
        };
        for (VkPhysicalDevice handle : physicalDevices)
        {
            Candidate candidate;
            candidate.physicalDevice = handle;
            vkGetPhysicalDeviceProperties(handle, &candidate.properties);
            const auto reason = inspectCandidate(candidate, surface);
            if (reason.empty())
                candidates.push_back(candidate);
            else
                reject(candidate, reason);
        }

        std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) {
            return a.rank > b.rank;
        });
        for (const auto &candidate : candidates)
        {
            VkDevice createdDevice = VK_NULL_HANDLE;
            result = createDevice(candidate, surface != VK_NULL_HANDLE, createdDevice);
            if (result != VK_SUCCESS)
            {
                reject(candidate, resultError("vkCreateDevice", result));
                continue;
            }
            device = createdDevice;
            physicalDevice = candidate.physicalDevice;
            properties = candidate.properties;
            apiVersion = std::min(instanceVersion, properties.apiVersion);
            graphicsQueueFamily = candidate.graphicsFamily;
            presentQueueFamily = candidate.presentFamily;
            break;
        }
        if (!device)
            return fail("no suitable Vulkan device: " + rejected);

        vkGetDeviceQueue(device, graphicsQueueFamily, 0, &graphicsQueue);
        if (surface)
            vkGetDeviceQueue(device, presentQueueFamily, 0, &presentQueue);
        vkGetPhysicalDeviceFeatures(physicalDevice, &features);
        vkGetPhysicalDeviceMemoryProperties(physicalDevice, &memoryProperties);

        if (apiVersion >= VK_API_VERSION_1_1)
        {
            const auto getProperties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
                vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties2"));
            if (getProperties2)
            {
                VkPhysicalDeviceIDProperties ids{};
                ids.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
                VkPhysicalDeviceProperties2 properties2{};
                properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
                properties2.pNext = &ids;
                getProperties2(physicalDevice, &properties2);
                std::copy_n(ids.deviceUUID, VK_UUID_SIZE, m_deviceUuid.begin());
                m_hasDeviceUuid = true;
            }
        }
        return true;
    }

    void Context::shutdown()
    {
        if (device)
        {
            waitIdle();
            vkDestroyDevice(device, nullptr);
        }
        replaceSurface(VK_NULL_HANDLE);
        if (instance)
            vkDestroyInstance(instance, nullptr);

        device = VK_NULL_HANDLE;
        surface = VK_NULL_HANDLE;
        instance = VK_NULL_HANDLE;
        physicalDevice = VK_NULL_HANDLE;
        graphicsQueue = VK_NULL_HANDLE;
        presentQueue = VK_NULL_HANDLE;
        graphicsQueueFamily = UINT32_MAX;
        presentQueueFamily = UINT32_MAX;
        apiVersion = 0;
        properties = {};
        features = {};
        memoryProperties = {};
        m_deviceUuid = {};
        m_hasDeviceUuid = false;
    }

    void Context::replaceSurface(VkSurfaceKHR replacement)
    {
        if (surface == replacement)
            return;
        if (surface)
            vkDestroySurfaceKHR(instance, surface, nullptr);
        surface = replacement;
    }

    VkResult Context::waitIdle() const
    {
        const std::lock_guard lock(queueMutex);
        return device ? vkDeviceWaitIdle(device) : VK_SUCCESS;
    }

    bool Context::findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags required, uint32_t &index,
                                 VkMemoryPropertyFlags preferred) const
    {
        uint32_t compatible = UINT32_MAX;
        for (uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i)
        {
            const auto flags = memoryProperties.memoryTypes[i].propertyFlags;
            if (!(typeBits & (uint32_t{1} << i)) || (flags & required) != required)
                continue;
            if ((flags & preferred) == preferred)
            {
                index = i;
                return true;
            }
            if (compatible == UINT32_MAX)
                compatible = i;
        }
        if (compatible == UINT32_MAX)
            return false;
        index = compatible;
        return true;
    }

    bool Context::supportsFormat(VkFormat format, VkImageTiling tiling, VkFormatFeatureFlags required) const
    {
        return physicalDevice && supportsDeviceFormat(physicalDevice, format, tiling, required);
    }

    std::string Context::deviceDescription() const
    {
        if (!physicalDevice)
            return {};

        std::ostringstream description;
        description << properties.deviceName
                    << " (Vulkan " << VK_VERSION_MAJOR(properties.apiVersion)
                    << '.' << VK_VERSION_MINOR(properties.apiVersion)
                    << '.' << VK_VERSION_PATCH(properties.apiVersion)
                    << ", vendor 0x" << std::hex << std::setfill('0') << std::setw(4) << properties.vendorID
                    << ", device 0x" << std::setw(4) << properties.deviceID
                    << ", driver 0x" << std::setw(8) << properties.driverVersion;
        if (m_hasDeviceUuid)
        {
            description << ", UUID ";
            for (uint8_t byte : m_deviceUuid)
                description << std::setw(2) << static_cast<unsigned>(byte);
        }
        description << ')';
        return description.str();
    }
}
