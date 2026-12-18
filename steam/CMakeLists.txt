# MMSteamLink: plays MM Online over the Steam relay (see README.md).
#   cmake -S steam -B steam/build && cmake --build steam/build
cmake_minimum_required(VERSION 3.16)
project(MMSteamLink VERSION 1.0.0 LANGUAGES C)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "MMSteamLink runs on Linux only for now")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# libsteam_api.so is loaded at run time (dlopen), so the Steamworks SDK is not
# needed to build.
add_executable(MMSteamLink MMSteamLink.c)
target_compile_options(MMSteamLink PRIVATE -Wall -Wextra -Wno-format-truncation)
target_link_libraries(MMSteamLink PRIVATE ${CMAKE_DL_LIBS})

# A stand-in for libsteam_api.so, only for test/steam_link_test.py.
add_library(mock_steam_api SHARED test/mock_steam_api.c)
target_compile_options(mock_steam_api PRIVATE -Wall -Wextra -Wno-format-truncation -fvisibility=hidden)
set_target_properties(mock_steam_api PROPERTIES OUTPUT_NAME steam_api_mock)
