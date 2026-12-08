cmake_minimum_required(VERSION 3.21)
project(
    papo_tui
    VERSION 1.0.3
    LANGUAGES C)
# Pre-release label of this version (alpha.N, beta.N or rc.N); empty for a final release, such as
# 1.0.0. With a label, the version reads 1.0.0-beta.3 and package managers order it before the final
# release.
set(PAPO_VERSION_PRERELEASE "")
set(PAPO_PACKAGE_VERSION "${PROJECT_VERSION}")
if(PAPO_VERSION_PRERELEASE)
    string(APPEND PAPO_PACKAGE_VERSION "-${PAPO_VERSION_PRERELEASE}")
endif()
set(PAPO_PACKAGE_VERSION
    "${PAPO_PACKAGE_VERSION}"
    CACHE INTERNAL "Version in package names and --version")
include(GNUInstallDirs)
if(APPLE)
    # The screen capture lists displays with AppKit, which only Objective-C reaches.
    enable_language(OBJC)
    # dyld has no $ORIGIN: @loader_path is the folder of the file that holds the reference.
    set(CMAKE_INSTALL_RPATH
        "@loader_path/../${CMAKE_INSTALL_LIBDIR}/papo-tui;@loader_path/../../${CMAKE_INSTALL_LIBDIR}/papo-tui"
    )
    # The macOS headers hide everything beyond POSIX once a source selects _POSIX_C_SOURCE.
    add_compile_definitions(_DARWIN_C_SOURCE)
elseif(UNIX)
    set(CMAKE_INSTALL_RPATH
        "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}/papo-tui;$ORIGIN/../../${CMAKE_INSTALL_LIBDIR}/papo-tui"
    )
endif()

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
option(PAPO_SANITIZERS "Enable address and undefined behavior sanitizers" OFF)

option(PAPO_RELEASE_BUILD "Build an official version without a development suffix" OFF)
option(PAPO_COVERAGE "Instrument application and tests for gcovr" OFF)
option(PAPO_NATIVE_FILE_DIALOGS "Try native system dialogs before the terminal file picker" ON)
if(PAPO_RELEASE_BUILD)
    set(PAPO_DISPLAY_VERSION "${PAPO_PACKAGE_VERSION}")
else()
    set(PAPO_DISPLAY_VERSION "${PAPO_PACKAGE_VERSION}-dev")
endif()
add_compile_definitions(PAPO_VERSION="${PAPO_DISPLAY_VERSION}")
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(PAPO_COVERAGE)
    if(NOT CMAKE_C_COMPILER_ID STREQUAL "GNU" OR WIN32)
        message(FATAL_ERROR "Coverage requires GCC on Linux")
    endif()
    add_compile_options(--coverage -O0 -g)
    add_link_options(--coverage)
endif()
include(cmake/Dependencies.cmake)
include(cmake/Targets.cmake)
include(cmake/Tests.cmake)
include(cmake/Packaging.cmake)
