cmake_minimum_required(VERSION 3.18)
project(SotcVulkanLab LANGUAGES C CXX)
find_package(Threads REQUIRED)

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
target_link_libraries(sotc_vulkan PRIVATE Threads::Threads)
if(WIN32 OR (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID))
    set(desktop_optional_loader TRUE)
    include("${runtime}/cmake/DesktopVulkanLoader.cmake")
    sotc_add_desktop_vulkan_loader(sotc_vulkan)
    if(WIN32)
        target_compile_definitions(sotc_vulkan PRIVATE SOTC_VULKAN_TEST_LOCAL_LOADER)
    endif()
else()
    find_package(Vulkan REQUIRED)
    target_link_libraries(sotc_vulkan PUBLIC Vulkan::Vulkan)
    if(ANDROID)
        target_sources(sotc_vulkan PRIVATE "${vulkan}/vk_surface_android.cpp")
        target_link_libraries(sotc_vulkan PUBLIC android)
    endif()
endif()

include(CTest)
if(BUILD_TESTING)
    if(desktop_optional_loader)
        add_executable(sotc_vulkan_missing_loader
            "${fixtures}/vulkan_missing_loader.cpp"
            "${vulkan}/vk_context.cpp")
        target_include_directories(sotc_vulkan_missing_loader PRIVATE "${native}")
        sotc_add_desktop_vulkan_loader(sotc_vulkan_missing_loader)
        target_compile_definitions(sotc_vulkan_missing_loader PRIVATE SOTC_VULKAN_TEST_MISSING_LOADER)
        add_test(NAME vulkan_missing_loader COMMAND sotc_vulkan_missing_loader)

        add_executable(sotc_vulkan_desktop_worker "${fixtures}/vulkan_desktop_render_worker.cpp")
        target_include_directories(sotc_vulkan_desktop_worker PRIVATE "${native}" "${runtime}/include")
        target_link_libraries(sotc_vulkan_desktop_worker PRIVATE Threads::Threads)
        add_test(NAME vulkan_desktop_worker COMMAND sotc_vulkan_desktop_worker)
        set_tests_properties(vulkan_desktop_worker PROPERTIES TIMEOUT 30)

        add_executable(sotc_vulkan_present_pacing "${fixtures}/vulkan_present_pacing.cpp")
        target_link_libraries(sotc_vulkan_present_pacing PRIVATE sotc_vulkan)
        add_test(NAME vulkan_present_pacing COMMAND sotc_vulkan_present_pacing)
    endif()
    add_executable(sotc_vulkan_alpha_depth_ranges "${fixtures}/vulkan_alpha_depth_ranges.cpp")
    target_include_directories(sotc_vulkan_alpha_depth_ranges PRIVATE "${native}" "${runtime}/include")
    add_test(NAME vulkan_alpha_depth_ranges COMMAND sotc_vulkan_alpha_depth_ranges)

    add_executable(sotc_vulkan_host_arena "${fixtures}/vulkan_host_arena.cpp")
    target_link_libraries(sotc_vulkan_host_arena PRIVATE sotc_vulkan)
    add_test(NAME vulkan_host_arena COMMAND sotc_vulkan_host_arena)
    set_tests_properties(vulkan_host_arena PROPERTIES SKIP_RETURN_CODE 77)

    add_executable(sotc_vulkan_smoke "${fixtures}/vulkan_smoke.cpp")
    target_link_libraries(sotc_vulkan_smoke PRIVATE sotc_vulkan)
    add_test(NAME vulkan_geometry COMMAND sotc_vulkan_smoke)
    set_tests_properties(vulkan_geometry PROPERTIES SKIP_RETURN_CODE 77)
    if(desktop_optional_loader)
        add_test(NAME vulkan_alpha_pair_geometry COMMAND sotc_vulkan_smoke)
        set_tests_properties(vulkan_alpha_pair_geometry PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT "SOTC_VULKAN_ALPHA_PAIR=1")
        add_test(NAME vulkan_alpha_group_geometry COMMAND sotc_vulkan_smoke)
        set_tests_properties(vulkan_alpha_group_geometry PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT "SOTC_VULKAN_ALPHA_GROUPS=1")
        add_test(NAME vulkan_texture_set_cache_geometry COMMAND sotc_vulkan_smoke)
        set_tests_properties(vulkan_texture_set_cache_geometry PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT "SOTC_VULKAN_TEXTURE_SET_CACHE=1")
        add_test(NAME vulkan_cached_bindings_geometry COMMAND sotc_vulkan_smoke)
        set_tests_properties(vulkan_cached_bindings_geometry PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
            "SOTC_VULKAN_BIND_CACHE=1;SOTC_VULKAN_ALPHA_GROUPS=1;SOTC_VULKAN_TEXTURE_SET_CACHE=1;SOTC_VULKAN_DRAW_ORDER=1")
        add_test(NAME vulkan_batched_upload_geometry COMMAND sotc_vulkan_smoke)
        set_tests_properties(vulkan_batched_upload_geometry PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
            "SOTC_VULKAN_REUSE_PAGES=1;SOTC_VULKAN_UPLOAD_BATCH=1")
        add_test(NAME vulkan_cached_mesh_geometry COMMAND sotc_vulkan_smoke)
        set_tests_properties(vulkan_cached_mesh_geometry PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
            "SOTC_VULKAN_CACHED_MESH_MEMORY=1;SOTC_VULKAN_ALPHA_GROUPS=1;SOTC_VULKAN_DRAW_PREP_PROFILE=1")
        add_test(NAME vulkan_vertex_page_geometry COMMAND sotc_vulkan_smoke)
        set_tests_properties(vulkan_vertex_page_geometry PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
            "SOTC_VULKAN_VERTEX_PAGES=1;SOTC_VULKAN_ALPHA_GROUPS=1;SOTC_VULKAN_GEOMETRY_TIMESTAMPS=1")
        add_test(NAME vulkan_vertex_page_cached_geometry COMMAND sotc_vulkan_smoke)
        set_tests_properties(vulkan_vertex_page_cached_geometry PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
            "SOTC_VULKAN_VERTEX_PAGES=1;SOTC_VULKAN_BIND_CACHE=1;SOTC_VULKAN_ALPHA_GROUPS=1;SOTC_VULKAN_CACHED_MESH_MEMORY=1")
        add_test(NAME vulkan_strip_alpha_geometry COMMAND sotc_vulkan_smoke)
        set_tests_properties(vulkan_strip_alpha_geometry PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
            "SOTC_VULKAN_ALPHA_STRIPS=1;SOTC_VULKAN_VERTEX_PAGES=1;SOTC_VULKAN_CACHED_MESH_MEMORY=1")
        add_test(NAME vulkan_shared_edge_alpha_geometry COMMAND sotc_vulkan_smoke)
        set_tests_properties(vulkan_shared_edge_alpha_geometry PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
            "SOTC_VULKAN_ALPHA_SHARED_EDGES=1;SOTC_VULKAN_VERTEX_PAGES=1;SOTC_VULKAN_CACHED_MESH_MEMORY=1")
        if(WIN32)
            add_test(NAME vulkan_nontransient_command_pool COMMAND sotc_vulkan_smoke)
            set_tests_properties(vulkan_nontransient_command_pool PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
                "SOTC_VULKAN_RETAIN_COMMAND_STORAGE=1")
        endif()
    endif()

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
    if(NOT ANDROID)
        add_test(NAME vulkan_hard_shadows COMMAND sotc_vulkan_screen_effects)
        set_tests_properties(vulkan_hard_shadows PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT "SOTC_SHADOW_HARD=1")
    endif()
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
        add_test(NAME vulkan_paced_swapchain COMMAND sotc_vulkan_present_smoke --pace)
        set_tests_properties(vulkan_paced_swapchain PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
    endif()
endif()
