# Portable declarations are shared; OS adapters register their own additional scenarios.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
if(PAPO_VOICE)
    add_executable(voice-test tests/unit/test_voice.c)
    target_link_libraries(voice-test PRIVATE papo_auth)
    target_compile_options(voice-test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic -Werror)
    papo_add_test(NAME voice-state-unit COMMAND voice-test LABELS voice)
    # A plugin no installation has, in a directory inside another, as a package keeps the plugins of
    # a graphics card inside its plugin directory.
    add_library(gstpapotest MODULE tests/support/voice_test_plugin.c)
    target_link_libraries(gstpapotest PRIVATE PkgConfig::GSTREAMER)
    set_target_properties(
        gstpapotest
        PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-plugins/hardware"
                   RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-plugins/hardware")
    add_executable(voice-codec-test tests/unit/test_voice_codec.c)
    target_link_libraries(voice-codec-test PRIVATE papo_auth)
    target_compile_options(voice-codec-test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic -Werror)
    add_dependencies(voice-codec-test gstpapotest)
    papo_add_test(
        NAME
        voice-codec-unit
        COMMAND
        voice-codec-test
        "${CMAKE_CURRENT_BINARY_DIR}/test-plugins"
        LABELS
        voice
        media)
    add_executable(voice-standins-test tests/unit/test_voice_standins.c
                                       tests/support/voice_standins.c)
    target_include_directories(voice-standins-test PRIVATE tests/support)
    target_link_libraries(voice-standins-test PRIVATE papo_auth)
    target_compile_options(voice-standins-test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic -Werror)
    papo_add_test(
        NAME
        voice-standins-unit
        COMMAND
        voice-standins-test
        LABELS
        voice
        media)
    papo_set_tests_properties(voice-standins-unit PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(voice-audio-test tests/integration/test_voice_audio.c
                                    tests/support/voice_devices.c)
    target_include_directories(voice-audio-test PRIVATE tests/support)
    target_link_libraries(voice-audio-test PRIVATE papo_auth)
    target_compile_options(voice-audio-test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic -Werror)
    papo_add_test(
        NAME
        voice-audio-integration
        COMMAND
        voice-audio-test
        LABELS
        voice
        audio)
    papo_set_tests_properties(voice-audio-integration PROPERTIES TIMEOUT 25)
    add_executable(voice-video-test tests/integration/test_voice_video.c
                                    tests/support/voice_devices.c tests/support/voice_peer.c)
    target_include_directories(voice-video-test PRIVATE tests/support)
    target_link_libraries(voice-video-test PRIVATE papo_auth)
    target_compile_options(voice-video-test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic -Werror)
    papo_add_test(
        NAME
        voice-video-integration
        COMMAND
        voice-video-test
        LABELS
        voice
        media)
    papo_set_tests_properties(voice-video-integration PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
    papo_add_test(
        NAME
        voice-video-h264-integration
        COMMAND
        voice-video-test
        H264
        LABELS
        voice
        media)
    papo_set_tests_properties(voice-video-h264-integration PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE
                              77)
    add_executable(
        voice-hardware-receive-test
        tests/integration/test_voice_hardware_receive.c tests/support/voice_devices.c
        tests/support/voice_peer.c tests/support/voice_standins.c)
    target_include_directories(voice-hardware-receive-test PRIVATE tests/support)
    target_link_libraries(voice-hardware-receive-test PRIVATE papo_auth)
    target_compile_options(voice-hardware-receive-test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic
                                                               -Werror)
    papo_add_test(
        NAME
        voice-hardware-receive-card
        COMMAND
        voice-hardware-receive-test
        card
        LABELS
        voice
        media)
    papo_add_test(
        NAME
        voice-hardware-receive-off
        COMMAND
        voice-hardware-receive-test
        off
        LABELS
        voice
        media)
    papo_add_test(
        NAME
        voice-hardware-receive-breaks
        COMMAND
        voice-hardware-receive-test
        breaks
        LABELS
        voice
        media)
    papo_add_test(
        NAME
        voice-hardware-receive-silent
        COMMAND
        voice-hardware-receive-test
        silent
        LABELS
        voice
        media)
    papo_add_test(
        NAME
        voice-hardware-receive-refuses
        COMMAND
        voice-hardware-receive-test
        refuses
        LABELS
        voice
        media)
    papo_set_tests_properties(
        voice-hardware-receive-card
        voice-hardware-receive-off
        voice-hardware-receive-breaks
        voice-hardware-receive-silent
        voice-hardware-receive-refuses
        PROPERTIES
        TIMEOUT
        40
        SKIP_RETURN_CODE
        77
        RESOURCE_LOCK
        voice-media)
    add_executable(voice-screen-audio-test tests/integration/test_voice_screen_audio.c
                                           tests/support/voice_devices.c tests/support/voice_peer.c)
    target_include_directories(voice-screen-audio-test PRIVATE tests/support)
    target_link_libraries(voice-screen-audio-test PRIVATE papo_auth)
    target_compile_options(voice-screen-audio-test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic
                                                           -Werror)
    papo_add_test(
        NAME
        voice-screen-audio-integration
        COMMAND
        voice-screen-audio-test
        LABELS
        voice
        audio)
    papo_set_tests_properties(voice-screen-audio-integration PROPERTIES TIMEOUT 30)
    add_executable(voice-share-test tests/integration/test_voice_share.c
                                    tests/support/voice_devices.c tests/support/voice_peer.c)
    target_include_directories(voice-share-test PRIVATE tests/support)
    target_link_libraries(voice-share-test PRIVATE papo_auth)
    target_compile_options(voice-share-test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic -Werror)
    papo_add_test(
        NAME
        voice-share-integration
        COMMAND
        voice-share-test
        LABELS
        voice
        media)
    papo_set_tests_properties(voice-share-integration PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE 77)
    papo_add_test(
        NAME
        voice-share-h264-integration
        COMMAND
        voice-share-test
        H264
        LABELS
        voice
        media)
    papo_set_tests_properties(voice-share-h264-integration PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE
                              77)
    add_executable(voice-share-sound-test tests/integration/test_voice_share_sound.c
                                          tests/support/voice_devices.c tests/support/voice_peer.c)
    target_include_directories(voice-share-sound-test PRIVATE tests/support)
    target_link_libraries(voice-share-sound-test PRIVATE papo_auth)
    target_compile_options(voice-share-sound-test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic -Werror)
    papo_add_test(
        NAME
        voice-share-sound-integration
        COMMAND
        voice-share-sound-test
        LABELS
        voice
        media)
    papo_set_tests_properties(voice-share-sound-integration PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE
                              77)
    add_executable(
        voice-hardware-share-test
        tests/integration/test_voice_hardware_share.c tests/support/voice_devices.c
        tests/support/voice_peer.c tests/support/voice_standins.c)
    target_include_directories(voice-hardware-share-test PRIVATE tests/support)
    target_link_libraries(voice-hardware-share-test PRIVATE papo_auth)
    target_compile_options(voice-hardware-share-test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic
                                                             -Werror)
    # Each scenario is a whole call in a process of its own.
    foreach(
        scenario
        card
        ratio
        off
        refuses
        silent
        breaks
        sizing)
        papo_add_test(
            NAME
            voice-hardware-share-${scenario}
            COMMAND
            voice-hardware-share-test
            ${scenario}
            LABELS
            voice
            media)
        papo_set_tests_properties(
            voice-hardware-share-${scenario}
            PROPERTIES
            TIMEOUT
            40
            SKIP_RETURN_CODE
            77
            RESOURCE_LOCK
            voice-media)
    endforeach()
    # Each of these runs a WebRTC call in real time, with pauses that prove something stopped: side
    # by side on a runner's four CPUs they slow each other past their limits. The unit tests are in
    # the same line: the first GStreamer programs after a toolchain is installed load every plugin
    # for the first time, and three doing it at once on Windows took 23 to 31 s each, past the limit
    # of a call test.
    papo_set_tests_properties(
        voice-codec-unit
        voice-standins-unit
        voice-audio-integration
        voice-video-integration
        voice-video-h264-integration
        voice-screen-audio-integration
        voice-share-integration
        voice-share-h264-integration
        voice-share-sound-integration
        PROPERTIES
        RESOURCE_LOCK
        voice-media)
endif()
add_executable(call-grid-test tests/unit/test_call_grid.c src/ui/components/call_grid.c)
target_include_directories(call-grid-test PRIVATE src)
target_compile_options(call-grid-test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic -Werror)
papo_add_test(
    NAME
    call-grid-unit
    COMMAND
    call-grid-test
    LABELS
    voice
    ui)
add_executable(screen-capture-test tests/unit/test_screen_capture.c ${PAPO_SCREEN_CAPTURE_SOURCE})
target_include_directories(screen-capture-test PRIVATE src)
target_link_libraries(screen-capture-test PRIVATE PkgConfig::GLIB PkgConfig::GMODULE
                                                  ${PAPO_SCREEN_CAPTURE_LIBRARIES})
if(GIO_UNIX_FOUND)
    target_link_libraries(screen-capture-test PRIVATE PkgConfig::GIO PkgConfig::GIO_UNIX)
endif()
target_compile_options(screen-capture-test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic -Werror)
papo_add_test(
    NAME
    screen-capture-unit
    COMMAND
    screen-capture-test
    LABELS
    voice
    platform)
add_executable(channel-mutes-test tests/unit/test_channel_mutes.c)
target_link_libraries(channel-mutes-test PRIVATE papo_auth)
papo_add_test(NAME channel-mutes-unit COMMAND channel-mutes-test LABELS notifications)
add_executable(channel-notifications-test tests/unit/test_channel_notifications.c)
target_link_libraries(channel-notifications-test PRIVATE papo_auth)
papo_add_test(NAME channel-notifications-unit COMMAND channel-notifications-test LABELS
              notifications)
papo_add_test(
    NAME
    terminal-windows-lifecycle
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/unit/test_terminal_windows.py
    LABELS
    platform
    harness)
add_executable(user-config-test tests/unit/test_user_config.c)
target_link_libraries(user-config-test PRIVATE papo_auth)
target_compile_options(user-config-test PRIVATE -Wall -Wextra -Wpedantic -Werror)
papo_add_test(NAME user-config-unit COMMAND user-config-test LABELS settings)
add_executable(sound-test tests/unit/test_sound.c)
target_link_libraries(sound-test PRIVATE papo_send_editor)
target_compile_options(sound-test PRIVATE -Wall -Wextra -Wpedantic -Werror)
add_dependencies(sound-test papo_sound_player)
papo_add_test(NAME sound-playback COMMAND sound-test LABELS audio)
add_executable(theme-background-test tests/unit/test_theme_background.c)
target_link_libraries(theme-background-test PRIVATE papo_send_editor)
target_compile_options(theme-background-test PRIVATE -Wall -Wextra -Wpedantic -Werror)
papo_add_test(
    NAME
    theme-background-unit
    COMMAND
    theme-background-test
    LABELS
    settings
    ui)
papo_add_test(
    NAME
    sound-assets
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tools/sound_assets.py
    --check
    LABELS
    audio)
papo_add_test(
    NAME
    translations-catalogue
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tools/translations.py
    --check
    LABELS
    language)
add_executable(translation-test tests/unit/test_translation.c)
target_link_libraries(translation-test PRIVATE papo_platform)
papo_add_test(NAME translation-unit COMMAND translation-test LABELS language)
add_executable(gif-search-test tests/unit/test_gif_search.c)
target_link_libraries(gif-search-test PRIVATE papo_auth)
papo_add_test(
    NAME
    gif-search-unit
    COMMAND
    gif-search-test
    LABELS
    media
    network)
add_executable(media-wire-test tests/unit/test_media_wire.c)
target_link_libraries(media-wire-test PRIVATE papo_media)
papo_add_test(NAME media-wire-boundaries COMMAND media-wire-test LABELS media)
add_executable(media-stream-test tests/unit/test_media_stream.c)
target_link_libraries(media-stream-test PRIVATE papo_media)
papo_add_test(NAME media-stream-boundaries COMMAND media-stream-test LABELS media)
papo_set_tests_properties(media-stream-boundaries PROPERTIES TIMEOUT 60)
add_executable(media-service-test tests/integration/test_media_service.c)
target_link_libraries(media-service-test PRIVATE papo_media)
papo_add_test(NAME media-service-integration COMMAND media-service-test LABELS media)
add_executable(permissions-test tests/unit/test_permissions.c)
target_link_libraries(permissions-test PRIVATE papo_auth)
papo_add_test(NAME permissions-unit COMMAND permissions-test LABELS permissions)
add_executable(rate-limit-test tests/unit/test_rate_limit.c)
target_link_libraries(rate-limit-test PRIVATE papo_auth)
papo_add_test(NAME request-rate-limit COMMAND rate-limit-test LABELS network)
add_executable(version-test tests/unit/test_version.c)
target_link_libraries(version-test PRIVATE papo_auth)
papo_add_test(NAME version-unit COMMAND version-test LABELS packaging)
add_executable(install-test tests/unit/test_install.c)
target_link_libraries(install-test PRIVATE papo_auth)
papo_add_test(
    NAME
    install-channel-unit
    COMMAND
    install-test
    ${PROJECT_SOURCE_DIR}/tests/fixtures/update/github_releases_observed.json
    LABELS
    packaging
    platform)
add_executable(signature-test tests/unit/test_signature.c)
target_link_libraries(signature-test PRIVATE papo_auth)
papo_add_test(
    NAME
    release-signature-unit
    COMMAND
    signature-test
    ${PROJECT_SOURCE_DIR}/tests/fixtures/update/sha256sums_observed.txt
    ${PROJECT_SOURCE_DIR}/tests/fixtures/update/sha256sums_observed.asc
    ${PROJECT_SOURCE_DIR}/tests/fixtures/update/github_releases_observed.json
    LABELS
    packaging
    network)
add_executable(update-test tests/unit/test_update.c)
target_link_libraries(update-test PRIVATE papo_auth)
papo_add_test(
    NAME
    update-releases-unit
    COMMAND
    update-test
    ${PROJECT_SOURCE_DIR}/tests/fixtures/update/github_releases_observed.json
    ${PROJECT_SOURCE_DIR}/tests/fixtures/update/github_latest_observed.json
    LABELS
    packaging
    network)
add_executable(session-time-test tests/unit/test_session_time.c)
target_link_libraries(session-time-test PRIVATE papo_auth)
papo_add_test(NAME session-expiry COMMAND session-time-test LABELS auth)
add_executable(keymap-test tests/unit/test_keymap.c)
target_link_libraries(keymap-test PRIVATE papo_send_editor)
target_compile_options(keymap-test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic -Werror)
papo_add_test(
    NAME
    keymap-unit
    COMMAND
    keymap-test
    LABELS
    input
    settings)
add_executable(status-bar-test tests/unit/test_status_bar.c)
target_link_libraries(status-bar-test PRIVATE papo_send_editor)
papo_add_test(NAME status-bar-unit COMMAND status-bar-test LABELS ui)
add_executable(unicode-portability-test tests/unit/test_unicode_portability.c)
target_link_libraries(unicode-portability-test PRIVATE papo_send_editor)
papo_add_test(
    NAME
    unicode-portability
    COMMAND
    unicode-portability-test
    LABELS
    text
    platform)
add_executable(runtime-test tests/unit/test_runtime.c)
target_link_libraries(runtime-test PRIVATE papo_platform)
papo_add_test(NAME platform-runtime COMMAND runtime-test LABELS platform)
add_executable(emoji-completion-test tests/unit/test_emoji_completion.c)
target_link_libraries(emoji-completion-test PRIVATE papo_media)
papo_add_test(
    NAME
    emoji-completion
    COMMAND
    emoji-completion-test
    LABELS
    emoji
    text)
add_executable(auth-probe tests/probes/auth_probe.c)
target_link_libraries(auth-probe PRIVATE papo_auth)
papo_add_test(
    NAME
    auth-integration
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/integration/test_auth.py
    $<TARGET_FILE:auth-probe>
    LABELS
    auth
    network)
add_executable(session-probe tests/probes/session_probe.c)
target_link_libraries(session-probe PRIVATE papo_auth)
papo_add_test(
    NAME
    session-integration
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/integration/test_session.py
    $<TARGET_FILE:session-probe>
    LABELS
    auth
    network)
add_executable(send-probe tests/probes/send_probe.c)
target_link_libraries(send-probe PRIVATE papo_outbox)
papo_add_test(
    NAME
    message-send-integration
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/integration/test_send.py
    $<TARGET_FILE:send-probe>
    LABELS
    send)
add_executable(history-probe tests/probes/history_probe.c)
target_link_libraries(history-probe PRIVATE papo_auth)
papo_add_test(
    NAME
    history-integration
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/integration/test_history.py
    $<TARGET_FILE:history-probe>
    LABELS
    history)
add_executable(permissions-probe tests/probes/permissions_probe.c)
target_link_libraries(permissions-probe PRIVATE papo_outbox)
papo_add_test(
    NAME
    permissions-integration
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/integration/test_permissions.py
    $<TARGET_FILE:permissions-probe>
    LABELS
    permissions)
papo_add_test(
    NAME
    release-cli
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/integration/test_release.py
    $<TARGET_FILE:papo-tui>
    ${PAPO_DISPLAY_VERSION}
    LABELS
    packaging)
papo_add_test(
    NAME
    terminal-title
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/terminal/test_terminal_title.py
    $<TARGET_FILE:${PAPO_TERMINAL_PROGRAM}>
    LABELS
    ui
    notifications)
papo_add_test(
    NAME
    mark-read-terminal
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/terminal/test_mark_read_terminal.py
    $<TARGET_FILE:${PAPO_TERMINAL_PROGRAM}>
    LABELS
    notifications
    dms)
papo_add_test(
    NAME
    message-interactions-terminal
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/terminal/test_message_interactions.py
    $<TARGET_FILE:${PAPO_TERMINAL_PROGRAM}>
    LABELS
    interactions)
papo_add_test(
    NAME
    message-discovery-terminal
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/terminal/test_discovery_terminal.py
    $<TARGET_FILE:${PAPO_TERMINAL_PROGRAM}>
    LABELS
    search)
papo_add_test(
    NAME
    permissions-terminal
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/terminal/test_permissions.py
    $<TARGET_FILE:${PAPO_TERMINAL_PROGRAM}>
    LABELS
    permissions)
papo_add_test(
    NAME
    members-terminal
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/terminal/test_members.py
    $<TARGET_FILE:${PAPO_TERMINAL_PROGRAM}>
    LABELS
    members)
papo_add_test(
    NAME
    profile-edit-terminal
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/terminal/test_profile_edit.py
    $<TARGET_FILE:${PAPO_TERMINAL_PROGRAM}>
    LABELS
    profiles)
papo_add_test(
    NAME
    password-terminal
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/terminal/test_password_terminal.py
    $<TARGET_FILE:${PAPO_TERMINAL_PROGRAM}>
    LABELS
    auth)
papo_add_test(
    NAME
    user-settings-terminal
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/terminal/test_user_settings_terminal.py
    $<TARGET_FILE:${PAPO_TERMINAL_PROGRAM}>
    LABELS
    settings)
papo_add_test(
    NAME
    server-settings-terminal
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/terminal/test_server_settings.py
    $<TARGET_FILE:${PAPO_TERMINAL_PROGRAM}>
    LABELS
    admin)

papo_add_test(
    NAME
    terminal-stream-unit
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/unit/test_terminal_stream.py
    LABELS
    harness)

papo_add_test(
    NAME
    terminal-sync-unit
    COMMAND
    ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tests/unit/test_terminal_sync.py
    LABELS
    harness)
