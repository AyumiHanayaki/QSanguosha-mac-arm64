# CMake build for QSanguosha (Qt 6).
# Replaces the qmake build (QSanguosha.pro is kept unchanged for reference).
cmake_minimum_required(VERSION 3.21)

project(QSanguosha LANGUAGES C CXX)

option(QSGS_AUDIO "Enable audio (Qt Multimedia backend, replaces FMOD Ex)" ON)
# Bug-hunting only: adds the headless "-sim" AI-vs-AI mode (src/sim). Off for
# the shipped game.
option(QSGS_SIM_HARNESS "Build the headless simulation harness (-sim)" OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Match qmake's release flags (-O2, no NDEBUG; Qt asserts are controlled by QT_NO_DEBUG)
set(CMAKE_C_FLAGS_RELEASE "-O2" CACHE STRING "" FORCE)
set(CMAKE_CXX_FLAGS_RELEASE "-O2" CACHE STRING "" FORCE)

find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Widgets Network)
if(QSGS_AUDIO)
    find_package(Qt6 6.4 REQUIRED COMPONENTS Multimedia)
endif()
find_package(Freetype REQUIRED)
find_package(SWIG 4.0 REQUIRED)

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/sources.cmake)

# ---------------------------------------------------------------------------
# SWIG: regenerate the Lua binding (was: swig -c++ -lua swig/sanguosha.i)
# ---------------------------------------------------------------------------
file(GLOB QSGS_SWIG_INTERFACES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/swig/*.i)
set(QSGS_SWIG_WRAP ${CMAKE_CURRENT_BINARY_DIR}/swig/sanguosha_wrap.cxx)
add_custom_command(
    OUTPUT ${QSGS_SWIG_WRAP}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/swig
    COMMAND ${SWIG_EXECUTABLE} -c++ -lua -o ${QSGS_SWIG_WRAP}
            ${CMAKE_CURRENT_SOURCE_DIR}/swig/sanguosha.i
    DEPENDS ${QSGS_SWIG_INTERFACES}
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/swig
    COMMENT "SWIG: generating Lua binding"
    VERBATIM)

# ---------------------------------------------------------------------------
# Embedded Lua 5.2 (src/lua) -- built as C, same as the qmake build
# ---------------------------------------------------------------------------
add_library(qsgs_lua STATIC ${QSGS_LUA_SOURCES})
target_include_directories(qsgs_lua PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/lua)
# No LUA_USE_* platform macro: the qmake build did not set one either.
if(UNIX AND NOT APPLE)
    target_link_libraries(qsgs_lua PRIVATE m)
endif()

# ---------------------------------------------------------------------------
# Main executable
# ---------------------------------------------------------------------------
set(QSGS_ALL_SOURCES ${QSGS_SOURCES} ${QSGS_HEADERS} ${QSGS_FORMS} ${QSGS_SWIG_WRAP})
if(QSGS_AUDIO)
    list(APPEND QSGS_ALL_SOURCES src/core/audio.cpp)
endif()
if(QSGS_SIM_HARNESS)
    list(APPEND QSGS_ALL_SOURCES src/sim/simharness.cpp src/sim/simharness.h)
endif()

if(APPLE)
    set(MACOSX_BUNDLE_ICON_FILE sgs.icns)
    set(QSGS_ICON ${CMAKE_CURRENT_SOURCE_DIR}/resource/icon/sgs.icns)
    set_source_files_properties(${QSGS_ICON} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    list(APPEND QSGS_ALL_SOURCES ${QSGS_ICON})
endif()

add_executable(QSanguosha ${QSGS_ALL_SOURCES})
if(APPLE)
    if(CMAKE_OSX_DEPLOYMENT_TARGET)
        set(QSGS_MACOS_MIN_VERSION ${CMAKE_OSX_DEPLOYMENT_TARGET})
    else()
        set(QSGS_MACOS_MIN_VERSION 13.0)
    endif()
    # Version = Engine::getVersionNumber()
    set_target_properties(QSanguosha PROPERTIES
        MACOSX_BUNDLE ON
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/cmake/MacOSXBundleInfo.plist.in
        MACOSX_BUNDLE_BUNDLE_NAME QSanguosha
        MACOSX_BUNDLE_GUI_IDENTIFIER org.qsanguosha.QSanguosha
        MACOSX_BUNDLE_SHORT_VERSION_STRING 20150926
        MACOSX_BUNDLE_BUNDLE_VERSION 20150926)
endif()

set_property(TARGET QSanguosha PROPERTY AUTOUIC_SEARCH_PATHS ${CMAKE_CURRENT_SOURCE_DIR}/src/dialog)

target_include_directories(QSanguosha PRIVATE
    .
    src
    src/client
    src/core
    src/dialog
    src/package
    src/scenario
    src/server
    src/ui
    src/util
    src/lua
    swig
    ${FREETYPE_INCLUDE_DIRS})

# Same precompiled header as the qmake build; much of the code relies on it
# for its Qt includes.
target_precompile_headers(QSanguosha PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:${CMAKE_CURRENT_SOURCE_DIR}/src/pch.h>)
target_compile_definitions(QSanguosha PRIVATE USING_PCH)

# TODO(pending decision, see PHASE1-REPORT.md): the full-screen skill
# animation (ui-script/animation.qml) uses QtQuick 1 / QDeclarative, which
# does not exist in Qt 6. Until a replacement is chosen it is compiled out,
# exactly as upstream's own WinRT build did.
target_compile_definitions(QSanguosha PRIVATE QSGS_NO_QTQUICK1)
if(QSGS_SIM_HARNESS)
    target_compile_definitions(QSanguosha PRIVATE QSGS_SIM_HARNESS)
endif()

if(APPLE)
    target_compile_definitions(QSanguosha PRIVATE MAC)
elseif(UNIX)
    target_compile_definitions(QSanguosha PRIVATE LINUX)
endif()

target_link_libraries(QSanguosha PRIVATE
    qsgs_lua
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network
    Freetype::Freetype)

if(QSGS_AUDIO)
    target_compile_definitions(QSanguosha PRIVATE AUDIO_SUPPORT)
    target_link_libraries(QSanguosha PRIVATE Qt6::Multimedia)
endif()

# ---------------------------------------------------------------------------
# Translation: builds/sanguosha.ts -> sanguosha.qm in the source tree
# (the qmake build ran lrelease the same way at configure time)
# ---------------------------------------------------------------------------
find_program(QSGS_LRELEASE NAMES lrelease lrelease-qt6
    HINTS ${QT6_INSTALL_PREFIX}/bin /usr/lib/qt6/bin)
if(QSGS_LRELEASE)
    add_custom_command(
        OUTPUT ${CMAKE_CURRENT_SOURCE_DIR}/sanguosha.qm
        COMMAND ${QSGS_LRELEASE} ${CMAKE_CURRENT_SOURCE_DIR}/builds/sanguosha.ts
                -qm ${CMAKE_CURRENT_SOURCE_DIR}/sanguosha.qm
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/builds/sanguosha.ts
        COMMENT "lrelease: sanguosha.qm")
    add_custom_target(qsgs_translations ALL DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/sanguosha.qm)
else()
    message(WARNING "lrelease not found: sanguosha.qm will not be generated (UI text falls back to English source strings)")
endif()
