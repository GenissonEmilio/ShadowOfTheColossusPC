function(sotc_add_desktop_vulkan_loader target)
    # Keep these build-time headers separate from the host's runtime loader.
    find_path(PS2X_VULKAN_INCLUDE_DIR NAMES vulkan/vulkan_core.h
        HINTS "${Vulkan_INCLUDE_DIR}" "$ENV{VULKAN_SDK}/include"
        REQUIRED)
    target_sources(${target} PRIVATE
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/lib/native/vulkan/vk_desktop_loader.cpp")
    target_include_directories(${target} SYSTEM PUBLIC "${PS2X_VULKAN_INCLUDE_DIR}")
    target_compile_definitions(${target} PUBLIC PS2X_VULKAN_OPTIONAL_LOADER=1 VK_NO_PROTOTYPES)
    target_link_libraries(${target} PUBLIC ${CMAKE_DL_LIBS})
endfunction()
