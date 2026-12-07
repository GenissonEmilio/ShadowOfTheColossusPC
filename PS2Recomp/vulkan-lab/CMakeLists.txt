cmake_minimum_required(VERSION 3.18)
project(SotcVulkanLab LANGUAGES C CXX)

find_package(Vulkan REQUIRED)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(runtime "${CMAKE_CURRENT_SOURCE_DIR}/../ps2xRuntime")
set(native "${runtime}/src/lib/native")
set(vulkan "${native}/vulkan")
set(fixtures "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/native")

add_library(sotc_vulkan STATIC
    "${vulkan}/vk_context.cpp"
    "${vulkan}/vk_backend.cpp"
    "${vulkan}/vk_fullscreen_effects.cpp"
    "${vulkan}/vk_presenter.cpp"
)
target_include_directories(sotc_vulkan PUBLIC "${native}" "${runtime}/include" "${runtime}/../ps2xIOP/include")
target_link_libraries(sotc_vulkan PUBLIC Vulkan::Vulkan)
if(ANDROID)
    target_sources(sotc_vulkan PRIVATE "${vulkan}/vk_surface_android.cpp")
    target_link_libraries(sotc_vulkan PUBLIC android)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(sotc_vulkan_alpha_depth_ranges "${fixtures}/vulkan_alpha_depth_ranges.cpp")
    target_include_directories(sotc_vulkan_alpha_depth_ranges PRIVATE "${native}" "${runtime}/include")
    add_test(NAME vulkan_alpha_depth_ranges COMMAND sotc_vulkan_alpha_depth_ranges)

    add_executable(sotc_vulkan_smoke "${fixtures}/vulkan_smoke.cpp")
    target_link_libraries(sotc_vulkan_smoke PRIVATE sotc_vulkan)
    add_test(NAME vulkan_geometry COMMAND sotc_vulkan_smoke)
    set_tests_properties(vulkan_geometry PROPERTIES SKIP_RETURN_CODE 77)

    add_test(NAME vulkan_legacy_bloom COMMAND sotc_vulkan_smoke)
    set_tests_properties(vulkan_legacy_bloom PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT "SOTC_BLOOM_OLD=1")

    add_executable(sotc_vulkan_temporal_history "${fixtures}/vulkan_temporal_history.cpp")
    target_link_libraries(sotc_vulkan_temporal_history PRIVATE sotc_vulkan)
    add_test(NAME vulkan_temporal_history COMMAND sotc_vulkan_temporal_history)
    set_tests_properties(vulkan_temporal_history PROPERTIES SKIP_RETURN_CODE 77)

    add_executable(sotc_vulkan_screen_effects "${fixtures}/vulkan_screen_effects.cpp")
    target_link_libraries(sotc_vulkan_screen_effects PRIVATE sotc_vulkan)
    add_test(NAME vulkan_screen_effects COMMAND sotc_vulkan_screen_effects)
    set_tests_properties(vulkan_screen_effects PROPERTIES SKIP_RETURN_CODE 77)
endif()

option(SOTC_VULKAN_LAB_PRESENT "Build the desktop swapchain smoke test" OFF)
set(SOTC_VULKAN_LAB_GLFW_SOURCE "" CACHE PATH "Optional local GLFW source directory")
if(SOTC_VULKAN_LAB_PRESENT AND NOT ANDROID)
    if(SOTC_VULKAN_LAB_GLFW_SOURCE)
        set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
        set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
        add_subdirectory("${SOTC_VULKAN_LAB_GLFW_SOURCE}" glfw)
    else()
        find_package(glfw3 CONFIG REQUIRED)
    endif()

    add_executable(sotc_vulkan_present_smoke
        "${fixtures}/vulkan_present_smoke.cpp"
        "${vulkan}/vk_surface_desktop.cpp"
    )
    target_link_libraries(sotc_vulkan_present_smoke PRIVATE sotc_vulkan glfw)
    if(BUILD_TESTING)
        add_test(NAME vulkan_swapchain COMMAND sotc_vulkan_present_smoke)
        set_tests_properties(vulkan_swapchain PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endif()
