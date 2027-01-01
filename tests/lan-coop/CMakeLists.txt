cmake_minimum_required(VERSION 3.20)
project(sotc_lan_qa LANGUAGES CXX)

include(CTest)

add_library(sotc_lan_session STATIC lan_coop.cpp lan_protocol.cpp)
target_include_directories(sotc_lan_session PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(sotc_lan_session PUBLIC cxx_std_17)
set_target_properties(sotc_lan_session PROPERTIES CXX_EXTENSIONS OFF)
if(WIN32)
    target_link_libraries(sotc_lan_session PRIVATE ws2_32)
endif()

add_executable(sotc-lan-probe probe.cpp)
target_link_libraries(sotc-lan-probe PRIVATE sotc_lan_session)

if(BUILD_TESTING)
    add_executable(sotc-lan-tests ../native/lan_coop.cpp)
    target_link_libraries(sotc-lan-tests PRIVATE sotc_lan_session)
    add_test(NAME sotc-lan-transport COMMAND sotc-lan-tests)
    set_tests_properties(sotc-lan-transport PROPERTIES TIMEOUT 30)
endif()
