# MMSteamLink: plays MM Online over the Steam relay (see README-Steam.md).
#   cmake -S steam -B steam/build && cmake --build steam/build
# It builds on Linux and Windows (MSVC or MinGW).
cmake_minimum_required(VERSION 3.16)
project(MMSteamLink VERSION 1.0.0 LANGUAGES C)

if(NOT CMAKE_SYSTEM_NAME MATCHES "^(Linux|Windows)$")
    message(FATAL_ERROR "MMSteamLink runs on Linux and Windows")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# The Steam library (libsteam_api.so, steam_api64.dll) is loaded at run time,
# so the Steamworks SDK is not needed to build.
add_executable(MMSteamLink MMSteamLink.c)
if(MSVC)
    target_compile_options(MMSteamLink PRIVATE /W3)
    # One exe that needs no Visual C++ Redistributable.
    set_property(TARGET MMSteamLink PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
    target_compile_options(MMSteamLink PRIVATE -Wall -Wextra -Wno-format-truncation)
endif()
if(WIN32)
    target_link_libraries(MMSteamLink PRIVATE ws2_32 user32 advapi32)
else()
    target_link_libraries(MMSteamLink PRIVATE ${CMAKE_DL_LIBS})
endif()

# A stand-in for libsteam_api.so, only for test/steam_link_test.py. The test
# builds the Windows one itself, with winegcc (see the test).
if(NOT WIN32)
    add_library(mock_steam_api SHARED test/mock_steam_api.c)
    target_compile_options(mock_steam_api PRIVATE -Wall -Wextra -Wno-format-truncation -fvisibility=hidden)
    set_target_properties(mock_steam_api PROPERTIES OUTPUT_NAME steam_api_mock)
endif()
