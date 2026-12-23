cmake_minimum_required(VERSION 3.24)
project(TetherXDR VERSION 0.1.0 LANGUAGES CXX RC)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../release-version.json" TETHERXDR_VERSION_JSON)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../release-version.json")
string(JSON TETHERXDR_VERSION_TAG GET "${TETHERXDR_VERSION_JSON}" versionTag)
string(JSON TETHERXDR_DISPLAY_VERSION GET "${TETHERXDR_VERSION_JSON}" displayVersion)
string(JSON TETHERXDR_BUILD_NUMBER GET "${TETHERXDR_VERSION_JSON}" buildNumber)
# A local Windows rebuild may revise the PE build field independently of the paired release.
if(DEFINED TETHERXDR_WINDOWS_BUILD)
    if(NOT TETHERXDR_WINDOWS_BUILD MATCHES "^[1-9][0-9]*$" OR TETHERXDR_WINDOWS_BUILD GREATER 65535)
        message(FATAL_ERROR "TETHERXDR_WINDOWS_BUILD must be an integer in [1, 65535]")
    endif()
    set(TETHERXDR_BUILD_NUMBER "${TETHERXDR_WINDOWS_BUILD}")
endif()
string(JSON TETHERXDR_VERSION_MAJOR GET "${TETHERXDR_VERSION_JSON}" major)
string(JSON TETHERXDR_VERSION_MINOR GET "${TETHERXDR_VERSION_JSON}" minor)
string(JSON TETHERXDR_VERSION_PATCH GET "${TETHERXDR_VERSION_JSON}" patch)
configure_file(resources/version.rc.in "${CMAKE_CURRENT_BINARY_DIR}/generated_version.rc" @ONLY)
configure_file(ui/index.html "${CMAKE_CURRENT_BINARY_DIR}/generated_ui/index.html" @ONLY)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W3 /EHsc /utf-8 /MP /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DUNICODE /D_UNICODE)
endif()

# Locate bundled third-party headers/libs
file(GLOB NV_HEADER_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/nv-codec-headers/*/include")
set(WV2_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/webview2/build/native/include")
set(WV2_LIB_FILE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/webview2/build/native/x64/WebView2LoaderStatic.lib")
set(TETHERXDR_TRANSPORT_SOURCES src/transport/usbmux_client.cpp src/transport/wired_transport.cpp
    src/transport/wireless_acceptor.cpp src/transport/wireless_crypto.cpp)

option(TETHERXDR_ENABLE_WEBRTC "Build the native WebRTC remote display prototype" OFF)
if(TETHERXDR_ENABLE_WEBRTC)
    include(FetchContent)
    set(BUILD_SHARED_LIBS OFF)
    set(NO_WEBSOCKET ON)
    set(NO_EXAMPLES ON)
    set(NO_TESTS ON)
    FetchContent_Declare(libdatachannel
        GIT_REPOSITORY https://github.com/paullouisageneau/libdatachannel.git
        GIT_TAG af4d275e6a61ba3da7ed83dec8d2edb63f51a2bc # v0.25.0
        GIT_SUBMODULES deps/libjuice deps/libsrtp deps/plog deps/usrsctp)
    FetchContent_MakeAvailable(libdatachannel)
    # Compile the Windows poll workaround from the build tree. Never edit a
    # fetched checkout or a caller-supplied dependency directory.
    set(juice_poll "${libdatachannel_SOURCE_DIR}/deps/libjuice/src/conn_poll.c")
    file(READ "${juice_poll}" juice_poll_source)
    # The pinned libjuice does not delete TURN allocations on socket close.
    # Apply this only to its poll backend (the one used by our host).
    set(turn_cleanup_anchor "void conn_poll_cleanup(juice_agent_t *agent) {")
    string(FIND "${juice_poll_source}" "${turn_cleanup_anchor}" turn_cleanup_index)
    if(turn_cleanup_index EQUAL -1)
        message(FATAL_ERROR "Review TURN cleanup for this libjuice version.")
    endif()
    set(turn_cleanup_file "${CMAKE_CURRENT_SOURCE_DIR}/src/transport/turn_release.inc")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${turn_cleanup_file}" "${juice_poll}")
    file(READ "${turn_cleanup_file}" turn_cleanup)
    string(REPLACE "${turn_cleanup_anchor}" "${turn_cleanup}\n${turn_cleanup_anchor}\n\ttxdr_release_turn(agent);"
           juice_poll_source "${juice_poll_source}")
    set(juice_poll_anchor "int ret = poll(pfds.pfds, pfds.size, (int)timediff);")
    if(NOT juice_poll_source MATCHES "timediff = timediff > 100")
        string(FIND "${juice_poll_source}" "${juice_poll_anchor}" juice_poll_offset)
        if(juice_poll_offset EQUAL -1)
            message(FATAL_ERROR "Review the Windows poll fix for this libjuice version.")
        endif()
        string(REPLACE "${juice_poll_anchor}"
            "#ifdef _WIN32\n\t\ttimediff = timediff > 100 ? 100 : timediff;\n#endif\n\t\t${juice_poll_anchor}"
            juice_poll_source "${juice_poll_source}")
    endif()
    set(patched_poll "${CMAKE_CURRENT_BINARY_DIR}/conn_poll.c")
    file(WRITE "${patched_poll}" "${juice_poll_source}")
    foreach(juice_target juice juice-static)
        if(TARGET ${juice_target})
            get_target_property(juice_sources ${juice_target} SOURCES)
            list(FIND juice_sources "${juice_poll}" juice_index)
            if(juice_index EQUAL -1)
                message(FATAL_ERROR "Cannot locate libjuice poll source on ${juice_target}")
            endif()
            list(REMOVE_AT juice_sources ${juice_index})
            list(APPEND juice_sources "${patched_poll}")
            set_property(TARGET ${juice_target} PROPERTY SOURCES "${juice_sources}")
            target_include_directories(${juice_target} PRIVATE "${libdatachannel_SOURCE_DIR}/deps/libjuice/src")
        endif()
    endforeach()
    add_library(tetherxdr_webrtc STATIC src/transport/webrtc_host.cpp)
    target_include_directories(tetherxdr_webrtc PRIVATE src ../protocol)
    target_compile_definitions(tetherxdr_webrtc PUBLIC TETHERXDR_ENABLE_WEBRTC)
    target_link_libraries(tetherxdr_webrtc PRIVATE LibDataChannel::LibDataChannel winhttp ws2_32)
endif()

set(TETHERXDR_SOURCES
    src/main.cpp
    src/core/engine.cpp
    src/core/webrtc_settings_store.cpp
    src/core/usb_link_diagnostic.cpp
    src/vdd/vdd_manager.cpp
    src/capture/dxgi_capture.cpp
    src/capture/cursor_compositor.cpp
    src/encode/nvenc_encoder.cpp
    src/encode/adaptive_rate_control.cpp
    ${TETHERXDR_TRANSPORT_SOURCES}
    src/input/input_injector.cpp
    src/input/virtual_keyboard.cpp
    src/audio/wasapi_capture.cpp
    src/ui/webview_window.cpp
    src/files/usb_files.cpp
)

add_executable(TetherXDR WIN32 ${TETHERXDR_SOURCES} "${CMAKE_CURRENT_BINARY_DIR}/generated_version.rc")
target_compile_definitions(TetherXDR PRIVATE TETHERXDR_VERSION_TAG="${TETHERXDR_VERSION_TAG}")

target_include_directories(TetherXDR PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/../protocol"
    ${NV_HEADER_DIRS}
    "${WV2_INCLUDE_DIR}"
)

target_link_libraries(TetherXDR PRIVATE
    "${WV2_LIB_FILE}"
    d3d11
    dxgi
    d3dcompiler
    windowsapp
    ws2_32
    bcrypt
    iphlpapi
    ole32
    oleaut32
    shlwapi
    shell32
    user32
    gdi32
    avrt
    mmdevapi
    winmm
    dwmapi
    advapi32
    crypt32
    cfgmgr32
)
if(TETHERXDR_ENABLE_WEBRTC)
    target_link_libraries(TetherXDR PRIVATE tetherxdr_webrtc)
endif()

option(TETHERXDR_BUILD_TESTS "Build local hardware verification tools" OFF)
option(TETHERXDR_BUILD_USB_LINK_DIAGNOSTIC "Build the read-only USB link speed diagnostic" OFF)
if(TETHERXDR_BUILD_USB_LINK_DIAGNOSTIC)
    add_executable(tetherxdr_usb_link_speed tests/usb_link_speed.cpp)
    target_link_libraries(tetherxdr_usb_link_speed PRIVATE cfgmgr32 setupapi uuid)
endif()

if(TETHERXDR_BUILD_TESTS)
    add_executable(tetherxdr_webrtc_settings_store_smoke tests/webrtc_settings_store_smoke.cpp src/core/webrtc_settings_store.cpp)
    target_include_directories(tetherxdr_webrtc_settings_store_smoke PRIVATE src ../protocol)
    target_link_libraries(tetherxdr_webrtc_settings_store_smoke PRIVATE advapi32 crypt32)
    add_executable(tetherxdr_monitor_layout_query tests/monitor_layout_query.cpp src/vdd/vdd_manager.cpp)
    target_include_directories(tetherxdr_monitor_layout_query PRIVATE src ../protocol)
    target_link_libraries(tetherxdr_monitor_layout_query PRIVATE setupapi user32 advapi32 cfgmgr32)
    add_executable(tetherxdr_input_injector_mock tests/input_injector_mock.cpp)
    target_include_directories(tetherxdr_input_injector_mock PRIVATE src ../protocol)
    add_executable(tetherxdr_output_verdict_smoke tests/output_verdict_smoke.cpp)
    target_include_directories(tetherxdr_output_verdict_smoke PRIVATE ../protocol)
    add_executable(tetherxdr_vdd_smoke tests/vdd_smoke.cpp src/vdd/vdd_manager.cpp)
    target_include_directories(tetherxdr_vdd_smoke PRIVATE src ../protocol)
    target_link_libraries(tetherxdr_vdd_smoke PRIVATE setupapi user32 advapi32 cfgmgr32)
    add_executable(tetherxdr_vdd_capture_smoke tests/vdd_capture_smoke.cpp src/vdd/vdd_manager.cpp
        src/capture/dxgi_capture.cpp src/capture/cursor_compositor.cpp src/encode/nvenc_encoder.cpp)
    target_include_directories(tetherxdr_vdd_capture_smoke PRIVATE src ../protocol ${NV_HEADER_DIRS})
    target_link_libraries(tetherxdr_vdd_capture_smoke PRIVATE d3d11 dxgi d3dcompiler setupapi user32 gdi32 advapi32 dwmapi cfgmgr32 ole32 windowsapp)
    add_executable(tetherxdr_nvenc_rate_smoke tests/nvenc_rate_smoke.cpp src/encode/nvenc_encoder.cpp)
    target_include_directories(tetherxdr_nvenc_rate_smoke PRIVATE src ../protocol ${NV_HEADER_DIRS})
    target_link_libraries(tetherxdr_nvenc_rate_smoke PRIVATE d3d11 dxgi)
    add_executable(tetherxdr_gpu_smoke tests/gpu_smoke.cpp src/encode/nvenc_encoder.cpp)
    target_include_directories(tetherxdr_gpu_smoke PRIVATE src ../protocol ${NV_HEADER_DIRS})
    target_link_libraries(tetherxdr_gpu_smoke PRIVATE d3d11 dxgi)
    add_executable(tetherxdr_transport_loopback tests/transport_loopback.cpp ${TETHERXDR_TRANSPORT_SOURCES})
    target_include_directories(tetherxdr_transport_loopback PRIVATE src ../protocol)
    target_link_libraries(tetherxdr_transport_loopback PRIVATE ws2_32 iphlpapi bcrypt crypt32)
    # The recovery fixture supplies a fake usbmux client over loopback.
    add_executable(tetherxdr_usb_recovery_loopback tests/usb_recovery_loopback.cpp
        src/transport/wired_transport.cpp src/transport/wireless_acceptor.cpp src/transport/wireless_crypto.cpp)
    target_include_directories(tetherxdr_usb_recovery_loopback PRIVATE src ../protocol)
    target_link_libraries(tetherxdr_usb_recovery_loopback PRIVATE ws2_32 iphlpapi bcrypt crypt32)
    if(TETHERXDR_ENABLE_WEBRTC)
        target_link_libraries(tetherxdr_transport_loopback PRIVATE tetherxdr_webrtc)
        target_link_libraries(tetherxdr_usb_recovery_loopback PRIVATE tetherxdr_webrtc)
    endif()
    add_executable(tetherxdr_usb_device_smoke tests/usb_device_smoke.cpp src/transport/usbmux_client.cpp)
    target_include_directories(tetherxdr_usb_device_smoke PRIVATE src)
    target_link_libraries(tetherxdr_usb_device_smoke PRIVATE ws2_32)
    add_executable(tetherxdr_host_stream_smoke tests/host_stream_smoke.cpp
        src/core/engine.cpp src/core/webrtc_settings_store.cpp src/core/usb_link_diagnostic.cpp src/vdd/vdd_manager.cpp src/capture/dxgi_capture.cpp src/capture/cursor_compositor.cpp
        src/encode/nvenc_encoder.cpp src/encode/adaptive_rate_control.cpp ${TETHERXDR_TRANSPORT_SOURCES} src/input/input_injector.cpp src/input/virtual_keyboard.cpp
        src/audio/wasapi_capture.cpp)
    target_include_directories(tetherxdr_host_stream_smoke PRIVATE src ../protocol ${NV_HEADER_DIRS})
    target_link_libraries(tetherxdr_host_stream_smoke PRIVATE
        d3d11 dxgi d3dcompiler ws2_32 iphlpapi bcrypt crypt32 setupapi user32 gdi32 dwmapi advapi32 avrt mmdevapi winmm ole32 cfgmgr32 windowsapp)
    if(TETHERXDR_ENABLE_WEBRTC)
        target_link_libraries(tetherxdr_host_stream_smoke PRIVATE tetherxdr_webrtc)
    endif()
    add_executable(tetherxdr_cursor_compositor_smoke tests/cursor_compositor_smoke.cpp src/capture/cursor_compositor.cpp)
    target_include_directories(tetherxdr_cursor_compositor_smoke PRIVATE src)
    target_link_libraries(tetherxdr_cursor_compositor_smoke PRIVATE d3d11 d3dcompiler)
    add_executable(tetherxdr_virtual_keyboard_mock tests/virtual_keyboard_mock.cpp)
    target_include_directories(tetherxdr_virtual_keyboard_mock PRIVATE src ../protocol)
    add_executable(tetherxdr_adaptive_rate_control_smoke tests/adaptive_rate_control_smoke.cpp src/encode/adaptive_rate_control.cpp)
    target_include_directories(tetherxdr_adaptive_rate_control_smoke PRIVATE src ../protocol)
    add_executable(tetherxdr_frame_wait_smoke tests/frame_wait_smoke.cpp)
    target_include_directories(tetherxdr_frame_wait_smoke PRIVATE src)
    add_executable(tetherxdr_rtc_motion_smoke tests/rtc_motion_smoke.cpp src/encode/adaptive_rate_control.cpp)
    target_include_directories(tetherxdr_rtc_motion_smoke PRIVATE src ../protocol)
    add_executable(tetherxdr_wired_port_candidates tests/wired_port_candidates.cpp)
    target_include_directories(tetherxdr_wired_port_candidates PRIVATE src)
    add_executable(tetherxdr_wired_port_rendezvous_loopback tests/wired_port_rendezvous_loopback.cpp)
    target_include_directories(tetherxdr_wired_port_rendezvous_loopback PRIVATE src)
    target_link_libraries(tetherxdr_wired_port_rendezvous_loopback PRIVATE ws2_32)
    enable_testing()
    add_executable(tetherxdr_bitrate_protocol tests/bitrate_protocol.cpp)
    target_include_directories(tetherxdr_bitrate_protocol PRIVATE ../protocol)
    add_test(NAME bitrate_protocol COMMAND tetherxdr_bitrate_protocol)
    # Test programs use assert for checks. Keep assertions enabled in Release.
    get_property(test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(test_target IN LISTS test_targets)
        if(test_target MATCHES "^tetherxdr_")
            if(MSVC)
                target_compile_options(${test_target} PRIVATE /UNDEBUG)
            else()
                target_compile_options(${test_target} PRIVATE -UNDEBUG)
            endif()
        endif()
    endforeach()
    add_executable(tetherxdr_wired_decode_recovery tests/wired_decode_recovery.cpp)
    target_include_directories(tetherxdr_wired_decode_recovery PRIVATE src)
    add_test(NAME wired_decode_recovery COMMAND tetherxdr_wired_decode_recovery)
    add_executable(tetherxdr_usb_files_mock tests/usb_files_mock.cpp src/transport/usbmux_client.cpp src/core/usb_link_diagnostic.cpp)
    target_include_directories(tetherxdr_usb_files_mock PRIVATE src ../protocol)
    target_link_libraries(tetherxdr_usb_files_mock PRIVATE ws2_32 bcrypt advapi32 ole32 shell32 windowsapp cfgmgr32 setupapi uuid iphlpapi)
    add_test(NAME usb_files_mock COMMAND tetherxdr_usb_files_mock)
    add_test(NAME virtual_keyboard_mock COMMAND tetherxdr_virtual_keyboard_mock)
    add_test(NAME webrtc_settings_store_smoke COMMAND tetherxdr_webrtc_settings_store_smoke)
    add_test(NAME adaptive_rate_control_smoke COMMAND tetherxdr_adaptive_rate_control_smoke)
    add_test(NAME frame_wait_smoke COMMAND tetherxdr_frame_wait_smoke)
    foreach(test IN ITEMS webrtc_path_fallback_smoke rtc_still_smoke)
        add_executable(tetherxdr_${test} tests/${test}.cpp src/encode/adaptive_rate_control.cpp)
        target_include_directories(tetherxdr_${test} PRIVATE src ../protocol)
        add_test(NAME ${test} COMMAND tetherxdr_${test})
    endforeach()
    add_test(NAME rtc_motion_smoke COMMAND tetherxdr_rtc_motion_smoke)
    if(TETHERXDR_ENABLE_WEBRTC AND TARGET juice AND NOT NO_SERVER)
        add_executable(tetherxdr_turn_release_smoke tests/turn_release_smoke.cpp)
        target_link_libraries(tetherxdr_turn_release_smoke PRIVATE juice)
        add_test(NAME turn_release_smoke COMMAND tetherxdr_turn_release_smoke)
        set_tests_properties(turn_release_smoke PROPERTIES TIMEOUT 35)
    endif()
    add_test(NAME usb_recovery_loopback COMMAND tetherxdr_usb_recovery_loopback)
    set_tests_properties(usb_recovery_loopback PROPERTIES TIMEOUT 40)
    add_test(NAME wired_port_candidates COMMAND tetherxdr_wired_port_candidates)
    add_test(NAME wired_port_rendezvous_loopback COMMAND tetherxdr_wired_port_rendezvous_loopback)
    add_test(NAME transport_loopback COMMAND tetherxdr_transport_loopback)
    add_test(NAME output_verdict_smoke COMMAND tetherxdr_output_verdict_smoke)
    add_test(NAME input_injector_mock COMMAND tetherxdr_input_injector_mock)
    add_test(NAME monitor_layout_query COMMAND tetherxdr_monitor_layout_query)
    set_tests_properties(transport_loopback PROPERTIES TIMEOUT 30)
    # Device queries require an attached device and remain an explicit manual opt-in.
    add_test(NAME cursor_compositor_smoke COMMAND tetherxdr_cursor_compositor_smoke)
    set_tests_properties(cursor_compositor_smoke PROPERTIES TIMEOUT 15)
endif()

# Keep the portable runtime assets up to date on an HTML-only build as well.
add_custom_target(tetherxdr_assets
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:TetherXDR>/ui"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_BINARY_DIR}/generated_ui/index.html" "$<TARGET_FILE_DIR:TetherXDR>/ui/index.html"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/../docs" "$<TARGET_FILE_DIR:TetherXDR>/docs"
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:TetherXDR>/relay"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/../relay/relay.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/../relay/webrtc_signaling.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/../relay/README.md" "$<TARGET_FILE_DIR:TetherXDR>/relay"
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:TetherXDR>/vdd"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/vdd/install_vdd.ps1"
        "${CMAKE_CURRENT_SOURCE_DIR}/vdd/vdd_settings_tetherxdr.xml" "$<TARGET_FILE_DIR:TetherXDR>/vdd"
    VERBATIM)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vdd/downloaded/25.7.23/VirtualDisplayDriver/MttVDD.inf")
    add_custom_command(TARGET tetherxdr_assets POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/vdd/downloaded/25.7.23/VirtualDisplayDriver"
            "$<TARGET_FILE_DIR:TetherXDR>/vdd/downloaded/25.7.23/VirtualDisplayDriver" VERBATIM)
endif()
add_dependencies(TetherXDR tetherxdr_assets)
