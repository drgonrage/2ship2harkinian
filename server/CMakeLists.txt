cmake_minimum_required(VERSION 3.16)

project(MMOnlineServer VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type" FORCE)
endif()

file(GLOB_RECURSE SERVER_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")

# The socket wrapper is the same file the game client uses.
set(SHARED_NETWORK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../mm/2s2h/Network")

add_executable(MMOnlineServer ${SERVER_SOURCES} "${SHARED_NETWORK_DIR}/sox.cpp")

target_include_directories(MMOnlineServer PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${SHARED_NETWORK_DIR}")

# The default clock file lives in the server folder, not in the build folder,
# so a clean rebuild does not reset the clock.
# A server built for download (MMONLINE_PORTABLE=ON) keeps it in the folder it
# is started from instead, since the source folder only exists on the build machine.
option(MMONLINE_PORTABLE "Keep the clock file in the folder the server is started from" OFF)
if(NOT MMONLINE_PORTABLE)
    target_compile_definitions(MMOnlineServer PRIVATE MMONLINE_SERVER_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
endif()

if(MSVC)
    target_compile_options(MMOnlineServer PRIVATE /W4 /utf-8)
    target_compile_definitions(MMOnlineServer PRIVATE _WINSOCKAPI_ WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(MMOnlineServer PRIVATE ws2_32)
    # Build the C++ runtime into the exe, so it runs without the Visual C++ Redistributable.
    set_property(TARGET MMOnlineServer PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
    target_compile_options(MMOnlineServer PRIVATE -Wall -Wextra)
endif()

find_package(Threads REQUIRED)
target_link_libraries(MMOnlineServer PRIVATE Threads::Threads)

target_compile_features(MMOnlineServer PRIVATE cxx_std_20)

set_target_properties(MMOnlineServer PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}"
)
