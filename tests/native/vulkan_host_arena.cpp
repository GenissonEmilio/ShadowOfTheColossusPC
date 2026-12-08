#include "vulkan/vk_geometry_resources.h"

#include <cstdio>
#include <cstdlib>

using namespace native_renderer::vulkan;

static void require(bool condition, const char *message)
{
    if (!condition)
    {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

int main()
{
    Context context;
    std::string error;
    if (!context.initialize({}, error))
    {
        std::fprintf(stderr, "SKIP: %s\n", error.c_str());
        return 77;
    }

    constexpr VkDeviceSize pageSize = 4u * 1024u * 1024u;
    HostArena arena(context, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    arena.keepRetiredPages();
    BufferSlice first, second, third, recycled;
    require(arena.allocate(pageSize, first) == VK_SUCCESS, "cannot allocate first staging page");
    require(arena.allocate(pageSize, second) == VK_SUCCESS, "cannot allocate second staging page");
    require(arena.allocate(pageSize, third) == VK_SUCCESS, "cannot allocate while two pages are in use");
    require(first.storage != second.storage && first.storage != third.storage && second.storage != third.storage,
            "live slices must never share a recycled page");

    const std::weak_ptr<HostBuffer> retired = first.storage;
    first = {};
    require(!retired.expired(), "arena did not retain the old standard page");
    require(arena.allocate(pageSize, recycled) == VK_SUCCESS, "cannot allocate from retired pages");
    require(recycled.storage == retired.lock() && recycled.offset == 0, "arena did not recycle the released page");

    BufferSlice oversized;
    require(arena.allocate(pageSize + 1, oversized) == VK_SUCCESS, "cannot allocate an oversized page");
    const std::weak_ptr<HostBuffer> oversizedPage = oversized.storage;
    BufferSlice afterOversized;
    require(arena.allocate(pageSize, afterOversized) == VK_SUCCESS, "cannot advance past oversized page");
    oversized = {};
    require(oversizedPage.expired(), "arena retained an oversized page");

    recycled = {};
    arena.reset();
    require(retired.expired(), "arena reset retained a released page");
    require(third.storage && third.storage->data, "arena reset invalidated an outstanding slice");
}
