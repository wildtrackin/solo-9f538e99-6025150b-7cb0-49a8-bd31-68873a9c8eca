# Optional CMake build (the Makefile is the primary, dependency-free path).
#   cmake -S . -B build-cmake && cmake --build build-cmake -j
cmake_minimum_required(VERSION 3.10)
project(cap_probe CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra)

include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include
                    ${CMAKE_CURRENT_SOURCE_DIR}/src)

add_library(cap_probe STATIC src/cap_core.cpp src/c_api.cpp)
set_target_properties(cap_probe PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(cap_probe_shared SHARED src/cap_core.cpp src/c_api.cpp)
set_target_properties(cap_probe_shared PROPERTIES OUTPUT_NAME cap_probe)

add_executable(cap_probe_bench bench/bench.cpp)
target_link_libraries(cap_probe_bench PRIVATE cap_probe pthread)

add_executable(cap_probe_service service/main.cpp)
target_link_libraries(cap_probe_service PRIVATE cap_probe pthread)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_options(cap_probe_service PRIVATE -static-libstdc++ -static-libgcc)
endif()

add_executable(link_check examples/link_check.c)
target_link_libraries(link_check PRIVATE cap_probe_shared)
set_target_properties(link_check PROPERTIES
    BUILD_RPATH "$<TARGET_FILE_DIR:cap_probe_shared>"
    INSTALL_RPATH "$ORIGIN")
