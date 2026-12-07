cmake_minimum_required(VERSION 3.18)
project(SotcAndroidVulkanWsi LANGUAGES C CXX)

if(NOT ANDROID)
    message(FATAL_ERROR "Configure with the Android NDK toolchain")
endif()

set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(BUILD_TESTING OFF)
add_subdirectory(../../../PS2Recomp/vulkan-lab vulkan-lab)

set(glue "${CMAKE_ANDROID_NDK}/sources/android/native_app_glue")
add_library(sotc_android_vulkan_wsi SHARED main.cpp "${glue}/android_native_app_glue.c")
target_compile_features(sotc_android_vulkan_wsi PRIVATE cxx_std_20)
target_include_directories(sotc_android_vulkan_wsi PRIVATE "${glue}")
target_link_libraries(sotc_android_vulkan_wsi PRIVATE sotc_vulkan log)
target_link_options(sotc_android_vulkan_wsi PRIVATE "-Wl,--no-undefined")
