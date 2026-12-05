cmake_minimum_required(VERSION 3.21)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if ("${CMAKE_SYSTEM_NAME}" STREQUAL "iOS" OR IOS)
    set(CMAKE_OSX_ARCHITECTURES "arm64")
else()
    set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64")
endif()
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(MacroCircles VERSION 0.2.0)

# core/ is plain C++ (macros, map generator, judge, tablet maths) and is unit tested on its own
file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS src/*.cpp)
add_library(${PROJECT_NAME} SHARED ${SOURCES})

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "Unable to find Geode SDK! Please define GEODE_SDK environment variable to point to Geode")
else()
    message(STATUS "Found Geode: $ENV{GEODE_SDK}")
endif()

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)

# GD 2.2081 on iOS: its bindings don't #import FMOD's and kazmath's headers the way 2.2091's do,
# so the generated bindings source doesn't compile there. Include them ourselves.
if (GEODE_TARGET_PLATFORM STREQUAL "iOS" AND GEODE_COMP_GD_VERSION LESS 22090 AND TARGET GeodeBindings)
    target_compile_options(GeodeBindings PRIVATE
        "SHELL:-include Geode/fmod/fmod.hpp"
        "SHELL:-include Geode/cocos/kazmath/include/kazmath/kazmath.h")
endif()

setup_geode_mod(${PROJECT_NAME})

# Eclipse is an optional dependency, so a missing header would only drop the Eclipse tab. CI
# fetches it with the other dependencies, so there it has to be found (src/mod/Eclipse.cpp).
if (DEFINED ENV{GITHUB_ACTIONS})
    target_compile_definitions(${PROJECT_NAME} PRIVATE MC_REQUIRE_ECLIPSE=1)
endif()
