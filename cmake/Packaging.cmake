include(InstallRequiredSystemLibraries)
set(PAPO_PLATFORM_DATA_PREFIX
    ""
    CACHE PATH "Platform prefix containing Windows runtime data")
if(WIN32 AND PAPO_PLATFORM_DATA_PREFIX)
    # GIO uses these helpers to create redirected subprocess pipes on Windows.
    install(PROGRAMS "${PAPO_PLATFORM_DATA_PREFIX}/bin/gspawn-win64-helper.exe"
                     "${PAPO_PLATFORM_DATA_PREFIX}/bin/gspawn-win64-helper-console.exe"
            DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(DIRECTORY "${PAPO_PLATFORM_DATA_PREFIX}/share/terminfo"
            DESTINATION ${CMAKE_INSTALL_DATADIR})
    install(DIRECTORY "${PAPO_PLATFORM_DATA_PREFIX}/etc/fonts" DESTINATION etc)
endif()
set(PAPO_DEPENDENCY_LICENSE_DIR
    ""
    CACHE PATH "Licenses from the locked dependency prefix")
if(IS_DIRECTORY "${PAPO_DEPENDENCY_LICENSE_DIR}")
    install(DIRECTORY "${PAPO_DEPENDENCY_LICENSE_DIR}/"
            DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/papo-tui/dependencies)
endif()
install(TARGETS papo-tui RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(
    TARGETS papo_image_codec papo_video_player papo_sound_player papo-media-worker
    LIBRARY DESTINATION ${CMAKE_INSTALL_BINDIR}/papo-backends
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}/papo-backends)
install(FILES LICENSE THIRD_PARTY_NOTICES.md DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/papo-tui)
install(
    FILES data/emoji/LICENSE
    DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/papo-tui
    RENAME Unicode-LICENSE)
install(FILES README.md BUILD.md DESTINATION ${CMAKE_INSTALL_DOCDIR})
install(FILES docs/usage.md docs/installation.md docs/builds.md
        DESTINATION ${CMAKE_INSTALL_DOCDIR}/docs)
install(
    DIRECTORY docs/usage
    DESTINATION ${CMAKE_INSTALL_DOCDIR}/docs
    FILES_MATCHING
    PATTERN "*.md")
if(UNIX AND NOT APPLE)
    install(FILES dist/io.github.prodesert22.PapoTUI.desktop
            DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES dist/io.github.prodesert22.PapoTUI.metainfo.xml
            DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
    install(FILES dist/io.github.prodesert22.PapoTUI.svg
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
endif()
set(PAPO_RESOURCE_DIR
    "${PROJECT_SOURCE_DIR}/build/resources"
    CACHE PATH "Verified release font resources")
if(EXISTS "${PAPO_RESOURCE_DIR}/NotoColorEmoji.ttf")
    install(FILES "${PAPO_RESOURCE_DIR}/NotoColorEmoji.ttf"
            DESTINATION ${CMAKE_INSTALL_DATADIR}/fonts/papo-tui)
    install(
        FILES "${PAPO_RESOURCE_DIR}/fonts/LICENSE"
        DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/papo-tui
        RENAME Noto-OFL.txt)
endif()
option(PAPO_BUNDLE_RUNTIME "Include non-system runtime libraries in the installation" OFF)
if(PAPO_BUNDLE_RUNTIME AND APPLE)
    message(
        FATAL_ERROR
            "The runtime bundle does not support macOS yet (Mach-O install names and code signing); "
            "configure with -DPAPO_BUNDLE_RUNTIME=OFF")
endif()
if(PAPO_BUNDLE_RUNTIME AND PAPO_VOICE)
    pkg_get_variable(PAPO_GST_PLUGIN_DIR gstreamer-1.0 pluginsdir)
    set(voice_plugins
        coreelements
        audioconvert
        audioresample
        audiomixer
        volume
        opus
        level
        rtp
        rtpmanager
        dtls
        srtp
        sctp
        webrtc
        nice
        autodetect
        webrtcdsp
        app
        videoconvertscale
        videorate
        vpx
        openh264
        videoparsersbad)
    if(WIN32)
        list(APPEND voice_plugins wasapi2 winscreencap)
    else()
        list(APPEND voice_plugins alsa pulseaudio ximagesrc)
    endif()
    set(PAPO_VOICE_PLUGINS "")
    foreach(plugin IN LISTS voice_plugins)
        find_file(
            voice_plugin_${plugin}
            NAMES "${CMAKE_SHARED_MODULE_PREFIX}gst${plugin}${CMAKE_SHARED_MODULE_SUFFIX}"
            PATHS "${PAPO_GST_PLUGIN_DIR}"
            NO_DEFAULT_PATH REQUIRED)
        list(APPEND PAPO_VOICE_PLUGINS "${voice_plugin_${plugin}}")
    endforeach()
    # The plugins that work on a graphics card go in a directory of their own: the program loads
    # them the first time a card may be used for a screen, not with the others.
    set(PAPO_HARDWARE_PLUGINS "")
    set(PAPO_HOST_LIBRARIES "")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        find_file(
            voice_plugin_va
            NAMES "${CMAKE_SHARED_MODULE_PREFIX}gstva${CMAKE_SHARED_MODULE_SUFFIX}"
            PATHS "${PAPO_GST_PLUGIN_DIR}"
            NO_DEFAULT_PATH REQUIRED)
        list(APPEND PAPO_HARDWARE_PLUGINS "${voice_plugin_va}")
        # VA-API's library loads the graphics driver of the system it runs on, and a driver names
        # the library version it was built for: only the system's own library opens the system's
        # drivers. The package uses that one and keeps the build's as a fallback for a system
        # without it, where the processor decodes.
        foreach(name va va-drm)
            find_library(papo_host_${name} NAMES "lib${name}.so.2" REQUIRED)
            list(APPEND PAPO_HOST_LIBRARIES "${papo_host_${name}}")
        endforeach()
        # libva.so.2.2000.0 is libva 2.20.0: the minor version times a hundred, plus the patch.
        get_filename_component(papo_libva "${papo_host_va}" REALPATH)
        if(NOT papo_libva MATCHES "libva\\.so\\.2\\.([0-9]+)([0-9])([0-9])\\.[0-9]+$")
            message(FATAL_ERROR "Cannot read the VA-API library version from ${papo_libva}")
        endif()
        set(papo_libva_minor "${CMAKE_MATCH_1}")
        math(EXPR papo_libva_patch "${CMAKE_MATCH_2} * 10 + ${CMAKE_MATCH_3}")
        set(PAPO_LIBVA_VERSION "2.${papo_libva_minor}.${papo_libva_patch}")
    endif()
    if(WIN32)
        # Native C:\ paths would be read as escapes in the generated install script.
        file(TO_CMAKE_PATH "${PAPO_RUNTIME_SEARCH_DIRS}" PAPO_RUNTIME_SEARCH_DIRS)
    endif()
    if(UNIX)
        # A soname shipped by the private prefix must not also be taken from the host: resolving one
        # dependency to two paths aborts the installation. Keep this a ready-to-paste argument list:
        # the generated install script must see quoted patterns separated by spaces, not a list
        # expansion.
        set(PAPO_RUNTIME_EXCLUDE_REGEXES "")
        set(PAPO_RUNTIME_EXCLUDED_NAMES "")
        if(PAPO_HOST_LIBRARIES)
            string(APPEND PAPO_RUNTIME_EXCLUDE_REGEXES " \"/libva(-drm)?\\.so\\.2[^/]*$\"")
        endif()
        foreach(directory IN LISTS CMAKE_PREFIX_PATH)
            file(GLOB private_libraries "${directory}/lib/*.so*" "${directory}/lib64/*.so*")
            foreach(library IN LISTS private_libraries)
                get_filename_component(name "${library}" NAME)
                if(name IN_LIST PAPO_RUNTIME_EXCLUDED_NAMES)
                    continue()
                endif()
                list(APPEND PAPO_RUNTIME_EXCLUDED_NAMES "${name}")
                string(REPLACE "." "\\." pattern "${name}")
                string(REPLACE "+" "\\+" pattern "${pattern}")
                # Also match Debian multiarch directories (/lib/x86_64-linux-gnu).
                string(APPEND PAPO_RUNTIME_EXCLUDE_REGEXES
                       " \"^/(usr/)?lib[^/]*/([^/]+-linux-[^/]+/)?${pattern}$\"")
            endforeach()
        endforeach()
    endif()
    configure_file(${PROJECT_SOURCE_DIR}/cmake/BundleRuntime.cmake.in
                   ${PROJECT_BINARY_DIR}/BundleRuntime.in @ONLY)
    file(
        GENERATE
        OUTPUT ${PROJECT_BINARY_DIR}/BundleRuntime.cmake
        INPUT ${PROJECT_BINARY_DIR}/BundleRuntime.in)
    install(SCRIPT ${PROJECT_BINARY_DIR}/BundleRuntime.cmake)
endif()
set(CPACK_PACKAGE_NAME papo-tui)
set(CPACK_PACKAGE_VENDOR "Papo TUI contributors")
set(CPACK_PACKAGE_CONTACT "Papo TUI contributors")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Cliente de conversas para terminal")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
if(PAPO_VERSION_PRERELEASE)
    # A tilde sorts before the final release in both dpkg and RPM.
    set(CPACK_DEBIAN_PACKAGE_VERSION "${PROJECT_VERSION}~${PAPO_VERSION_PRERELEASE}")
    set(CPACK_RPM_PACKAGE_VERSION "${PROJECT_VERSION}~${PAPO_VERSION_PRERELEASE}")
endif()
set(CPACK_RESOURCE_FILE_LICENSE "${PROJECT_SOURCE_DIR}/LICENSE")
set(CPACK_PACKAGE_DIRECTORY "${PROJECT_BINARY_DIR}/packages")
set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_SECTION net)
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "fonts-noto-color-emoji")
set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
set(CPACK_RPM_PACKAGE_LICENSE MIT)
set(CPACK_RPM_PACKAGE_GROUP "Applications/Internet")
set(CPACK_RPM_PACKAGE_AUTOREQPROV ON)
set(CPACK_RPM_PACKAGE_RECOMMENDS "google-noto-color-emoji-fonts")
if(PAPO_BUNDLE_RUNTIME
   AND UNIX
   AND NOT APPLE)
    execute_process(
        COMMAND getconf GNU_LIBC_VERSION
        OUTPUT_VARIABLE PAPO_GLIBC
        OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    string(REGEX REPLACE "^glibc " "" PAPO_GLIBC "${PAPO_GLIBC}")
    # Private copies must not advertise system-wide shared-library providers.
    # GET_RUNTIME_DEPENDENCIES verifies the complete non-glibc closure.
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS OFF)
    set(CPACK_DEBIAN_PACKAGE_DEPENDS
        "libc6 (>= ${PAPO_GLIBC}), ca-certificates, ncurses-base, fontconfig-config, libasound2-data"
    )
    set(CPACK_RPM_PACKAGE_AUTOREQPROV OFF)
    set(CPACK_RPM_PACKAGE_REQUIRES
        "glibc >= ${PAPO_GLIBC}, ca-certificates, ncurses-base, fontconfig, alsa-lib")
    if(PAPO_HOST_LIBRARIES)
        # The one library taken from the system (PAPO_HOST_LIBRARIES above).
        string(APPEND CPACK_DEBIAN_PACKAGE_DEPENDS
               ", libva2 (>= ${PAPO_LIBVA_VERSION}), libva-drm2 (>= ${PAPO_LIBVA_VERSION})")
        string(APPEND CPACK_RPM_PACKAGE_REQUIRES ", libva >= ${PAPO_LIBVA_VERSION}")
    endif()
endif()
set(CPACK_SOURCE_GENERATOR TGZ)
set(CPACK_SOURCE_IGNORE_FILES
    "/build/;/[.]git/;/[.]worktrees/;/[.]roadmap/;__pycache__;[.]env($|[.]);[.]cookiejar$")
include(CPack)
