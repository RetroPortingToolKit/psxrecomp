cmake_minimum_required(VERSION 3.20)
project(psxrecomp-runtime C CXX)
include(CTest)

set(CMAKE_C_STANDARD 99)
set(CMAKE_CXX_STANDARD 17)

# ---- Native/oracle runtime targets ----

get_filename_component(PSXRECOMP_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
include("${CMAKE_SOURCE_DIR}/runtime.cmake")

psxrecomp_add_runtime_target(psx-runtime
    DEBUG_PORT 4370
    WINDOW_TITLE "psxrecomp - BIOS"
    DEFAULT_BIOS_PATH "${PSXRECOMP_ROOT}/bios/SCPH1001.BIN"
    EXE_NAME "PSXRecomp"
)

# With -DPSX_PGXP_VARIANT=ON, psxrecomp_add_runtime_target auto-clones a
# psx-runtime-pgxp sibling (PSXRecomp_pgxp.exe) compiled with -DPSX_PGXP=1 —
# the framework-dev validation surface for the PGXP value-propagation engine
# (docs/ENHANCEMENTS.md G1.10). Titles get their <exe>_pgxp the same way.

if(BUILD_TESTING)
    add_executable(netplay_host_startup_test tests/test_netplay_host_startup.cpp
        src/netplay_host_profile.c src/psx_sha256.c)
    target_include_directories(netplay_host_startup_test PRIVATE include)
    add_test(NAME netplay_host_startup_test COMMAND netplay_host_startup_test)
    add_executable(host_fp_environment_test tests/test_host_fp_environment.c
        src/host_fp_environment.c)
    target_include_directories(host_fp_environment_test PRIVATE include)
    if(MSVC)
        target_compile_options(host_fp_environment_test PRIVATE /fp:strict)
    else()
        target_compile_options(host_fp_environment_test PRIVATE -frounding-math)
        if(NOT WIN32)
            target_link_libraries(host_fp_environment_test PRIVATE m)
        endif()
    endif()
    add_test(NAME host_fp_environment_test COMMAND host_fp_environment_test)
    add_executable(host_executable_identity_test tests/test_host_executable_identity.cpp
        src/host_executable_identity.cpp src/psx_sha256_file.cpp src/psx_sha256.c)
    target_include_directories(host_executable_identity_test PRIVATE include)
    if(WIN32)
        target_link_libraries(host_executable_identity_test PRIVATE bcrypt)
    endif()
    add_test(NAME host_executable_identity_test COMMAND host_executable_identity_test
        "$<TARGET_FILE:host_executable_identity_test>")
    add_executable(host_session_nonce_test tests/test_host_session_nonce.c src/host_session_nonce.c)
    target_include_directories(host_session_nonce_test PRIVATE include)
    if(WIN32)
        target_link_libraries(host_session_nonce_test PRIVATE bcrypt)
    endif()
    add_test(NAME host_session_nonce_test COMMAND host_session_nonce_test)
    add_executable(netplay_host_gate_test tests/test_netplay_host_gate.c
        src/netplay_host_gate.c src/netplay_host_profile.c src/psx_sha256.c)
    target_include_directories(netplay_host_gate_test PRIVATE include)
    add_test(NAME netplay_host_gate_test COMMAND netplay_host_gate_test)
    add_executable(netplay_host_profile_test tests/test_netplay_host_profile.c
        src/netplay_host_profile.c src/psx_sha256.c)
    target_include_directories(netplay_host_profile_test PRIVATE include)
    add_test(NAME netplay_host_profile_test COMMAND netplay_host_profile_test)
    if(TARGET SDL3::SDL3)
        add_executable(netplay_host_cpu_sdl3_test tests/test_netplay_host_cpu_sdl3.c
            src/netplay_host_cpu_sdl3.c src/netplay_host_profile.c src/psx_sha256.c)
        target_include_directories(netplay_host_cpu_sdl3_test PRIVATE include)
        target_compile_definitions(netplay_host_cpu_sdl3_test PRIVATE PSX_SDL3=1)
        target_link_libraries(netplay_host_cpu_sdl3_test PRIVATE SDL3::SDL3)
        add_test(NAME netplay_host_cpu_sdl3_test COMMAND netplay_host_cpu_sdl3_test)
    endif()
    add_executable(netplay_host_cpu_unknown_test tests/test_netplay_host_cpu_sdl3.c
        src/netplay_host_cpu_sdl3.c src/netplay_host_profile.c src/psx_sha256.c)
    target_include_directories(netplay_host_cpu_unknown_test PRIVATE include)
    add_test(NAME netplay_host_cpu_unknown_test COMMAND netplay_host_cpu_unknown_test)
    add_executable(pgxp_player_preferences_test tests/test_pgxp_player_preferences.c)
    target_include_directories(pgxp_player_preferences_test PRIVATE include)
    add_test(NAME pgxp_player_preferences_test COMMAND pgxp_player_preferences_test)
    # The in-game menu's look rows as player settings (psxrecomp#1063).
    add_executable(menu_look_choices_test tests/test_menu_look_choices.cpp)
    target_include_directories(menu_look_choices_test PRIVATE include ../recompiler/src)
    add_test(NAME menu_look_choices_test COMMAND menu_look_choices_test)
    add_executable(player_settings_store_test tests/test_player_settings_store.cpp
        ../recompiler/src/config_loader.cpp ../recompiler/src/ps1_exe_parser.cpp)
    target_include_directories(player_settings_store_test PRIVATE include ../recompiler/src
        ../recompiler/include ../recompiler/lib/fmt/include ../recompiler/lib/toml11)
    target_compile_definitions(player_settings_store_test PRIVATE FMT_HEADER_ONLY=1)
    add_test(NAME player_settings_store_test COMMAND player_settings_store_test)
    if(PSX_RECOMP_UI AND EXISTS "${RECOMP_UI_ROOT}/src/recomp_launcher.h")
        add_executable(player_settings_provider_test tests/test_player_settings_provider.cpp
            ../recompiler/src/config_loader.cpp ../recompiler/src/ps1_exe_parser.cpp)
        target_include_directories(player_settings_provider_test PRIVATE include ../recompiler/src
            ../recompiler/include ../recompiler/lib/fmt/include ../recompiler/lib/toml11 "${RECOMP_UI_ROOT}/src")
        target_compile_definitions(player_settings_provider_test PRIVATE RECOMP_LAUNCHER FMT_HEADER_ONLY=1)
        target_compile_options(player_settings_provider_test PRIVATE
            $<$<CXX_COMPILER_ID:GNU,Clang>:-UNDEBUG> $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>)
        add_test(NAME player_settings_provider_test COMMAND player_settings_provider_test)
        add_executable(legacy_player_settings_test tests/test_legacy_player_settings.cpp
            src/legacy_player_settings.cpp src/host_enhancements.c
            src/mod_packages.cpp src/mod_media.cpp src/iso_reader.cpp src/cue_sheet.cpp
            src/crc32.c src/psx_sha256.c
            ../recompiler/src/config_loader.cpp ../recompiler/src/ps1_exe_parser.cpp)
        target_include_directories(legacy_player_settings_test PRIVATE include ../recompiler/src
            ../recompiler/include ../recompiler/lib/fmt/include ../recompiler/lib/toml11 "${RECOMP_UI_ROOT}/src")
        target_compile_definitions(legacy_player_settings_test PRIVATE RECOMP_LAUNCHER FMT_HEADER_ONLY=1)
        target_compile_options(legacy_player_settings_test PRIVATE
            $<$<CXX_COMPILER_ID:GNU,Clang>:-UNDEBUG> $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>)
        target_link_libraries(legacy_player_settings_test PRIVATE chdr-static)
        add_test(NAME legacy_player_settings_test COMMAND legacy_player_settings_test)
        if(EXISTS "${RECOMP_UI_ROOT}/tests/psx_settings_draw_test.cpp")
            # The runtime target included this inside its function scope.
            # Initialize UI source/asset variables in this fixture's scope too.
            set(RECOMP_UI_SDL3 ${PSX_SDL3})
            include("${RECOMP_UI_ROOT}/recomp_ui.cmake")
            add_executable(player_settings_presets_test tests/test_player_settings_presets.cpp
                ../recompiler/src/config_loader.cpp ../recompiler/src/ps1_exe_parser.cpp
                src/mod_packages.cpp src/mod_media.cpp src/iso_reader.cpp src/cue_sheet.cpp
                src/crc32.c src/psx_sha256.c)
            target_include_directories(player_settings_presets_test PRIVATE include tests
                ../recompiler/src ../recompiler/include ../recompiler/lib/fmt/include
                ../recompiler/lib/toml11 "${RECOMP_UI_ROOT}/tests")
            target_compile_definitions(player_settings_presets_test PRIVATE FMT_HEADER_ONLY=1
                PSX_SETTINGS_UI_ROOT="${RECOMP_UI_ROOT}")
            target_compile_options(player_settings_presets_test PRIVATE
                $<$<CXX_COMPILER_ID:GNU,Clang>:-UNDEBUG> $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>)
            target_link_libraries(player_settings_presets_test PRIVATE chdr-static ${PSX_SDL_LIBRARIES})
            recomp_target_launcher_ui(player_settings_presets_test CONSOLE psx)
            get_target_property(_preset_sources player_settings_presets_test SOURCES)
            list(FILTER _preset_sources EXCLUDE REGEX "common/backends/imgui/launcher_imgui.cpp$")
            set_property(TARGET player_settings_presets_test PROPERTY SOURCES "${_preset_sources}")
            if(WIN32 AND TARGET SDL3::SDL3-shared)
                include("${CMAKE_CURRENT_LIST_DIR}/../external/shared-cores/recomp-platform-core/windows/Runtime.cmake")
                recomp_copy_runtime_files(player_settings_presets_test "$<TARGET_FILE:SDL3::SDL3-shared>")
            endif()
            add_test(NAME player_settings_presets_test COMMAND player_settings_presets_test
                "${CMAKE_CURRENT_BINARY_DIR}/player-preset-fixture" "${PSXRECOMP_ROOT}")
        else()
            message(STATUS "Preset render integration test unavailable: paired UI draw fixture is absent")
        endif()
    endif()
    add_executable(timers_test tests/test_timers.c src/timers.c src/psx_video_timing.c)
    target_include_directories(timers_test PRIVATE include)
    target_compile_definitions(timers_test PRIVATE PSX_ENABLE_BLOCK_CYCLES=1)
    add_test(NAME timers_test COMMAND timers_test)
    add_executable(interp_report_test tests/test_interp_report.c src/interp_report.c)
    target_include_directories(interp_report_test PRIVATE include)
    add_test(NAME interp_report_test COMMAND interp_report_test)
    add_executable(bios_phase_report_test tests/test_bios_phase_report.c src/bios_phase_report.c)
    target_include_directories(bios_phase_report_test PRIVATE include)
    add_test(NAME bios_phase_report_test COMMAND bios_phase_report_test)
    add_executable(digital_pad_snapshot_test tests/test_digital_pad_snapshot.c)
    target_include_directories(digital_pad_snapshot_test PRIVATE include)
    if(MSVC)
        target_compile_options(digital_pad_snapshot_test PRIVATE /UNDEBUG)
    else()
        target_compile_options(digital_pad_snapshot_test PRIVATE -UNDEBUG)
    endif()
    add_test(NAME digital_pad_snapshot_test COMMAND digital_pad_snapshot_test)
    add_executable(break_vector_enter_test tests/test_break_vector_enter.c)
    target_include_directories(break_vector_enter_test PRIVATE include)
    add_test(NAME break_vector_enter_test COMMAND break_vector_enter_test)
    # Fast Loading engage/hold gate.
    add_executable(turbo_loads_gate_test tests/test_turbo_loads_gate.c src/turbo_loads_gate.c)
    target_include_directories(turbo_loads_gate_test PRIVATE include)
    add_test(NAME turbo_loads_gate_test COMMAND turbo_loads_gate_test)
    foreach(_native IN ITEMS 0 1)
        add_executable(host_deadline_${_native}_test tests/test_host_deadline.c)
        target_include_directories(host_deadline_${_native}_test PRIVATE include)
        target_compile_definitions(host_deadline_${_native}_test PRIVATE PSX_NATIVE_HOST_PACING=${_native})
        if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(host_deadline_${_native}_test PRIVATE -UNDEBUG)
        elseif(MSVC)
            target_compile_options(host_deadline_${_native}_test PRIVATE /UNDEBUG)
        endif()
        add_test(NAME host_deadline_${_native}_test COMMAND host_deadline_${_native}_test)
    endforeach()
    foreach(_span_mode native reference)
        add_executable(psx_${_span_mode}_span_test tests/test_psx_native_span.c)
        target_include_directories(psx_${_span_mode}_span_test PRIVATE include)
        target_compile_definitions(psx_${_span_mode}_span_test PRIVATE PSX_ENABLE_BLOCK_CYCLES=1)
        if(_span_mode STREQUAL "native")
            target_compile_definitions(psx_${_span_mode}_span_test PRIVATE PSX_NATIVE_CPU_SPANS=1)
        endif()
        add_test(NAME psx_${_span_mode}_span_test COMMAND psx_${_span_mode}_span_test)
    endforeach()
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        find_package(Python3 COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            add_test(NAME spu_word_mmio
                COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_spu_word_mmio.py
                    --cc ${CMAKE_C_COMPILER})
            add_test(NAME direct_guest_memory
                COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_direct_guest_memory.py
                    --cc ${CMAKE_C_COMPILER})
            add_test(NAME lowram_game_handoff
                COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_lowram_game_handoff.py
                    --cc ${CMAKE_C_COMPILER})
        endif()
    endif()
    add_executable(audio_sync_target_test tests/test_audio_sync_target.c src/audio_sync.c)
    target_include_directories(audio_sync_target_test PRIVATE include)
    add_test(NAME audio_sync_target_test COMMAND audio_sync_target_test)
    add_executable(gpu_fmv_hd_test tests/test_gpu_fmv_hd.cpp src/gpu_fmv_hd.c)
    target_include_directories(gpu_fmv_hd_test PRIVATE include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(gpu_fmv_hd_test PRIVATE SDL_MAIN_HANDLED PSX_FMV_HD_TESTING=1
        $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(gpu_fmv_hd_test PRIVATE ${PSX_SDL_LIBRARIES})
    add_test(NAME gpu_fmv_hd_test COMMAND gpu_fmv_hd_test)
    set_tests_properties(gpu_fmv_hd_test PROPERTIES TIMEOUT 0)
    add_executable(postfx_publication_test tests/test_postfx_publication.cpp)
    target_include_directories(postfx_publication_test PRIVATE include)
    add_test(NAME postfx_publication_test COMMAND postfx_publication_test)
    # Windows UTF-8 text boundary (issue #371): the helpers legacy Windows
    # relies on, and — with the shipped manifest — a UTF-8 process code page.
    if(WIN32)
        add_executable(host_time_threads_test tests/test_host_time_threads.c src/host_time.c)
        target_include_directories(host_time_threads_test PRIVATE include)
        add_test(NAME host_time_threads_test COMMAND host_time_threads_test)
        set_tests_properties(host_time_threads_test PROPERTIES TIMEOUT 0)
        add_executable(win_utf8_helpers_test tests/test_win_utf8.cpp)
        target_include_directories(win_utf8_helpers_test PRIVATE include)
        add_test(NAME win_utf8_helpers_test COMMAND win_utf8_helpers_test)
        add_executable(win_utf8_manifest_test tests/test_win_utf8.cpp)
        target_include_directories(win_utf8_manifest_test PRIVATE include)
        psxrecomp_windows_manifest(win_utf8_manifest_test)
        add_test(NAME win_utf8_manifest_test
                 COMMAND win_utf8_manifest_test --expect-utf8-acp)
    endif()

    add_executable(debug_socket_shutdown_test tests/test_debug_socket_shutdown.cpp)
    target_include_directories(debug_socket_shutdown_test PRIVATE src)
    find_package(Threads REQUIRED)
    target_link_libraries(debug_socket_shutdown_test PRIVATE Threads::Threads)
    if(WIN32)
        target_link_libraries(debug_socket_shutdown_test PRIVATE ws2_32)
    endif()
    add_test(NAME debug_socket_shutdown_test COMMAND debug_socket_shutdown_test)

    add_executable(atomic_file_write_test tests/test_atomic_file_write.cpp)
    target_include_directories(atomic_file_write_test PRIVATE include)
    target_compile_features(atomic_file_write_test PRIVATE cxx_std_20)
    target_compile_features(atomic_file_write_test PRIVATE cxx_std_17)
    add_test(NAME atomic_file_write_test COMMAND atomic_file_write_test)

    add_executable(host_data_dir_test tests/test_host_data_dir.cpp)
    target_include_directories(host_data_dir_test PRIVATE include)
    target_compile_features(host_data_dir_test PRIVATE cxx_std_17)
    add_test(NAME host_data_dir_test COMMAND host_data_dir_test)

    add_executable(openxr_ready_state_test tests/test_openxr_ready_state.c)
    target_include_directories(openxr_ready_state_test PRIVATE include)
    add_test(NAME openxr_ready_state_test COMMAND openxr_ready_state_test)

    add_executable(overlay_memory_address_test tests/test_overlay_memory_address.c)
    target_include_directories(overlay_memory_address_test PRIVATE include)
    add_test(NAME overlay_memory_address_test COMMAND overlay_memory_address_test)
    add_executable(mod_snapshot_test tests/test_mod_snapshot.c src/mod_snapshot.c)
    target_include_directories(mod_snapshot_test PRIVATE include)
    target_compile_options(mod_snapshot_test PRIVATE
        $<IF:$<C_COMPILER_ID:MSVC>,/UNDEBUG,-UNDEBUG>)
    add_test(NAME mod_snapshot_test COMMAND mod_snapshot_test)
    add_executable(mod_netplay_test tests/test_mod_netplay.c
        src/mod_netplay.c src/netplay_state_digest.c src/crc32.c src/psx_sha256.c)
    target_include_directories(mod_netplay_test PRIVATE include)
    add_test(NAME mod_netplay_test COMMAND mod_netplay_test)
    add_test(NAME mod_netplay_wide_test COMMAND mod_netplay_test --wide)
    add_test(NAME mod_netplay_optional_bank_test COMMAND mod_netplay_test --no-banks)
    add_test(NAME mod_netplay_options_policy_test COMMAND mod_netplay_test --options)
    add_test(NAME mod_netplay_loading_policy_test COMMAND mod_netplay_test --loading)
    add_executable(savestate_title_policy_test tests/test_savestate_title_policy.c
        src/mod_netplay.c src/psx_sha256.c src/memcard.c)
    target_include_directories(savestate_title_policy_test PRIVATE include)
    add_test(NAME savestate_title_policy_test COMMAND savestate_title_policy_test)
    # A state of another disc of the set: its slot shows it, and a load mounts
    # that disc first with no lid event, or is refused with disc 1 still in.
    add_executable(savestate_disc_scope_test tests/test_savestate_disc_scope.c
        src/mod_netplay.c src/psx_sha256.c src/memcard.c)
    target_include_directories(savestate_disc_scope_test PRIVATE include)
    add_test(NAME savestate_disc_scope_test
             COMMAND savestate_disc_scope_test ${CMAKE_CURRENT_BINARY_DIR})
    add_executable(mod_capcom_bg2d_test tests/test_mod_capcom_bg2d.c)
    target_include_directories(mod_capcom_bg2d_test PRIVATE include)
    add_test(NAME mod_capcom_bg2d_test COMMAND mod_capcom_bg2d_test)
    # White-box failure injection checks restart after partial native hashing.
    foreach(_hash_variant native portable)
        add_executable(sha256_file_${_hash_variant}_test
            tests/test_psx_sha256_file.cpp src/psx_sha256.c)
        target_include_directories(sha256_file_${_hash_variant}_test PRIVATE include)
        if(_hash_variant STREQUAL "portable")
            target_compile_definitions(sha256_file_${_hash_variant}_test PRIVATE
                PSX_SHA256_FILE_PORTABLE=1)
        elseif(WIN32)
            target_link_libraries(sha256_file_${_hash_variant}_test PRIVATE bcrypt)
        elseif(TARGET OpenSSL::Crypto)
            target_compile_definitions(sha256_file_${_hash_variant}_test PRIVATE
                PSX_SHA256_FILE_OPENSSL=1)
            target_link_libraries(sha256_file_${_hash_variant}_test PRIVATE OpenSSL::Crypto)
        endif()
        add_test(NAME sha256_file_${_hash_variant}_test
            COMMAND sha256_file_${_hash_variant}_test)
    endforeach()
    add_executable(debug_server_policy_test tests/test_debug_server_policy.c src/debug_server_policy.c)
    target_include_directories(debug_server_policy_test PRIVATE include)
    target_compile_definitions(debug_server_policy_test PRIVATE PSX_NO_DEBUG_TOOLS=1)
    add_test(NAME debug_server_policy_test COMMAND debug_server_policy_test)
    # Development/opted-in player (rings=1) and default player (rings=0) builds.
    foreach(_rings 1 0)
        add_executable(diagnostic_rings_policy_${_rings}_test tests/test_diagnostic_rings_policy.c
            src/device_trace.c src/parity_trace.c src/guest_tty.c)
        target_include_directories(diagnostic_rings_policy_${_rings}_test PRIVATE include)
        target_compile_definitions(diagnostic_rings_policy_${_rings}_test PRIVATE
            PSX_HAS_DIAGNOSTIC_RINGS=${_rings})
        add_test(NAME diagnostic_rings_policy_${_rings}_test
            COMMAND diagnostic_rings_policy_${_rings}_test)
    endforeach()
    add_executable(debug_bulk_write_test tests/test_debug_bulk_write.c src/debug_bulk_write.c)
    target_include_directories(debug_bulk_write_test PRIVATE include)
    add_test(NAME debug_bulk_write_test COMMAND debug_bulk_write_test)
    # Run the real production executable, including persisted mod activation.
    # A static Windows player can be copied to a disposable profile without
    # inheriting the developer's settings, DLL lookup paths or native saves.
    if(WIN32 AND PSX_STATIC_RUNTIME AND "OpenBIOS" IN_LIST _psxrt_bios_linked)
        find_package(Python3 QUIET COMPONENTS Interpreter)
        get_target_property(_debug_step_defs psx-runtime COMPILE_DEFINITIONS)
        if(Python3_FOUND AND "PSX_HAS_TCP_DEBUG=1" IN_LIST _debug_step_defs)
            add_test(NAME debug_step_test
                COMMAND "${Python3_EXECUTABLE}" -I -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_debug_step.py"
                    --runtime "$<TARGET_FILE:psx-runtime>"
                    --bios "${PSXRECOMP_ROOT}/bios/OpenBIOS.BIN"
                    --scratch "${CMAKE_CURRENT_BINARY_DIR}")
        endif()
    endif()
    if(NOT PSX_DEBUG_TOOLS AND WIN32 AND PSX_STATIC_RUNTIME
       AND "OpenBIOS" IN_LIST _psxrt_bios_linked)
        find_package(Python3 QUIET COMPONENTS Interpreter)
        if(Python3_FOUND)
            get_target_property(_debug_opt_in_defs psx-runtime COMPILE_DEFINITIONS)
            if("PSX_HAS_TCP_DEBUG=1" IN_LIST _debug_opt_in_defs)
                add_test(NAME debug_server_opt_in_test
                COMMAND "${Python3_EXECUTABLE}" -I -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_debug_server_opt_in.py"
                    --listener-compiled-in
                    --runtime "$<TARGET_FILE:psx-runtime>"
                    --bios "${PSXRECOMP_ROOT}/bios/OpenBIOS.BIN"
                    --manifest "${PSXRECOMP_ROOT}/mods/builtin/packages/psx.integration.debug-server/1.0.0/manifest.toml"
                    --scratch "${CMAKE_CURRENT_BINARY_DIR}")
            else()
                add_test(NAME debug_server_opt_in_test
                    COMMAND "${CMAKE_COMMAND}" -E echo
                        "SKIP: this runtime was built without the TCP listener")
                set_tests_properties(debug_server_opt_in_test PROPERTIES
                    SKIP_REGULAR_EXPRESSION "^SKIP:")
            endif()
            set_tests_properties(debug_server_opt_in_test PROPERTIES TIMEOUT 0)
        endif()
    endif()
    # TCP turbo exists only with the debug tools. Copied like the check above.
    if(PSX_DEBUG_TOOLS AND WIN32 AND PSX_STATIC_RUNTIME
       AND "OpenBIOS" IN_LIST _psxrt_bios_linked)
        find_package(Python3 QUIET COMPONENTS Interpreter)
        if(Python3_FOUND)
            add_test(NAME present_shot_turbo_test
                COMMAND "${Python3_EXECUTABLE}" -I -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_present_shot_turbo.py"
                    --runtime "$<TARGET_FILE:psx-runtime>"
                    --bios "${PSXRECOMP_ROOT}/bios/OpenBIOS.BIN"
                    --scratch "${CMAKE_CURRENT_BINARY_DIR}")
        endif()
    endif()
    find_package(Threads REQUIRED)
    add_executable(host_launch_timing_test
        tests/test_host_launch_timing.cpp tests/host_launch_timing_helper.cpp)
    target_include_directories(host_launch_timing_test PRIVATE include)
    target_link_libraries(host_launch_timing_test PRIVATE Threads::Threads)
    add_test(NAME host_launch_timing_test COMMAND host_launch_timing_test)
    add_executable(disasm_test tests/test_disasm.cpp src/disasm_shim.cpp
        ../recompiler/src/mips_decoder.cpp)
    target_include_directories(disasm_test PRIVATE include ../recompiler/include)
    target_link_libraries(disasm_test PRIVATE mips-recomp-core::core)
    add_test(NAME disasm_test COMMAND disasm_test)
    add_executable(local_mouse_policy_test
        tests/test_local_mouse_policy.cpp src/local_mouse_policy.cpp)
    target_include_directories(local_mouse_policy_test PRIVATE include src)
    add_test(NAME local_mouse_policy_test COMMAND local_mouse_policy_test)
    # Netplay: which BIOS a match boots, and its wire helpers.
    add_executable(netplay_bios_settle_test
        tests/test_netplay_bios_settle.c
        src/netplay_bios_settle.c)
    target_include_directories(netplay_bios_settle_test PRIVATE include)
    add_test(NAME netplay_bios_settle_test COMMAND netplay_bios_settle_test)
    # Netplay: why a match ended, and when a boot-digest mismatch is final.
    add_executable(netplay_exit_reason_test
        tests/test_netplay_exit_reason.c
        src/netplay_exit_reason.c)
    target_include_directories(netplay_exit_reason_test PRIVATE include)
    add_test(NAME netplay_exit_reason_test COMMAND netplay_exit_reason_test)
    # A LAN / Direct IP host refuses a guest on another build or game.
    add_executable(netplay_lan_version_test
        tests/test_netplay_lan_version.c
        src/netplay_lan_version.c)
    target_include_directories(netplay_lan_version_test PRIVATE include)
    add_test(NAME netplay_lan_version_test COMMAND netplay_lan_version_test)
    add_executable(netplay_sim_pad_cache_test tests/test_netplay_sim_pad_cache.c)
    target_include_directories(netplay_sim_pad_cache_test PRIVATE include)
    target_compile_definitions(netplay_sim_pad_cache_test PRIVATE PSX_MAX_PLAYERS=4)
    add_test(NAME netplay_sim_pad_cache_test COMMAND netplay_sim_pad_cache_test)
    add_executable(lobby_launch_transport_test tests/test_lobby_launch_transport.c)
    target_include_directories(lobby_launch_transport_test PRIVATE include)
    add_test(NAME lobby_launch_transport_test COMMAND lobby_launch_transport_test)
    add_executable(netplay_lan_rtt_test tests/test_netplay_lan_rtt.c)
    target_include_directories(netplay_lan_rtt_test PRIVATE include)
    add_test(NAME netplay_lan_rtt_test COMMAND netplay_lan_rtt_test)
    add_executable(netplay_fmv_confirm_test tests/test_netplay_fmv_confirm.c)
    target_include_directories(netplay_fmv_confirm_test PRIVATE include)
    add_test(NAME netplay_fmv_confirm_test COMMAND netplay_fmv_confirm_test)
    add_executable(netplay_local_view_test tests/test_netplay_local_view.c)
    target_include_directories(netplay_local_view_test PRIVATE include)
    add_test(NAME netplay_local_view_test COMMAND netplay_local_view_test)
    # Host relay over ICE: transport choice + lobby seat -> session slot map.
    add_executable(netplay_ice_hub_test
        tests/test_netplay_ice_hub.c
        src/netplay_ice_hub.c)
    target_include_directories(netplay_ice_hub_test PRIVATE include)
    add_test(NAME netplay_ice_hub_test COMMAND netplay_ice_hub_test)
    add_executable(ws_mixed_world_test tests/test_ws_mixed_world.c)
    target_include_directories(ws_mixed_world_test PRIVATE include)
    add_test(NAME ws_mixed_world COMMAND ws_mixed_world_test)
    # Why a start ended before the first frame, for the run report.
    add_executable(start_refusal_test
        tests/test_start_refusal.c
        src/start_refusal.c)
    target_include_directories(start_refusal_test PRIVATE include)
    add_test(NAME start_refusal_test COMMAND start_refusal_test)
    # The missing-SBI warning in the run report.
    add_executable(missing_sbi_report_test
        ${PSXRECOMP_ROOT}/tools/tests/test_missing_sbi_report.cpp
        src/start_refusal.c)
    target_include_directories(missing_sbi_report_test PRIVATE include)
    target_link_libraries(missing_sbi_report_test PRIVATE recomp-mod-core::hash)
    add_test(NAME missing_sbi_report_test COMMAND missing_sbi_report_test)
    add_executable(mod_function_replacements_test tests/test_mod_function_replacements.c src/mod_function_replacements.c)
    target_include_directories(mod_function_replacements_test PRIVATE include)
    add_test(NAME mod_function_replacements_test COMMAND mod_function_replacements_test)
    add_executable(ws_scene_hold_test tests/test_ws_scene_hold.c)
    target_include_directories(ws_scene_hold_test PRIVATE include)
    add_test(NAME ws_scene_hold_test COMMAND ws_scene_hold_test)
    add_executable(ws_backdrop_extent_test tests/test_ws_backdrop_extent.c)
    target_include_directories(ws_backdrop_extent_test PRIVATE include)
    add_test(NAME ws_backdrop_extent_test COMMAND ws_backdrop_extent_test)
    add_executable(mdec_snapshot_activity_test tests/test_mdec_snapshot_activity.c)
    target_include_directories(mdec_snapshot_activity_test PRIVATE include src)
    add_test(NAME mdec_snapshot_activity_test COMMAND mdec_snapshot_activity_test)
    add_executable(mdec_snapshot_capacity_test tests/test_mdec_snapshot_capacity.c)
    target_include_directories(mdec_snapshot_capacity_test PRIVATE include src)
    add_test(NAME mdec_snapshot_capacity_test COMMAND mdec_snapshot_capacity_test)
    add_executable(mdec_mono_packing_test tests/test_mdec_mono_packing.c src/mdec.c)
    target_include_directories(mdec_mono_packing_test PRIVATE include)
    add_test(NAME mdec_mono_packing_test COMMAND mdec_mono_packing_test)
    add_executable(mod_texture_banks_test tests/test_mod_texture_banks.c src/mod_texture_banks.c)
    target_include_directories(mod_texture_banks_test PRIVATE include)
    add_test(NAME mod_texture_banks_test COMMAND mod_texture_banks_test)
    # First-call capture / later-call restore behind main.cpp's
    # reset_mod_owned_presentation() (header-only, no runtime link).
    add_executable(mod_session_baseline_test tests/test_mod_session_baseline.c)
    target_include_directories(mod_session_baseline_test PRIVATE include)
    add_test(NAME mod_session_baseline_test COMMAND mod_session_baseline_test)
    add_executable(spu_shadow_normalization_test tests/test_spu_shadow_normalization.c
        src/spu_shadow.c src/audio_shadow.c)
    target_include_directories(spu_shadow_normalization_test PRIVATE include)
    if(NOT WIN32)
        target_link_libraries(spu_shadow_normalization_test PRIVATE m)
    endif()
    add_test(NAME spu_shadow_normalization_test COMMAND spu_shadow_normalization_test)
    # Netplay: libjuice resolves from third_party/ with the network sealed,
    # and a recomp-net pinning another libjuice stops the configure.
    foreach(_psx_juice_case same other)
        add_test(NAME netplay_libjuice_offline_${_psx_juice_case}
            COMMAND ${CMAKE_COMMAND}
                -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/netplay_libjuice_offline"
                -B "${CMAKE_CURRENT_BINARY_DIR}/netplay_libjuice_offline_${_psx_juice_case}"
                -G "${CMAKE_GENERATOR}"
                "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
                -DPSX_DEPS_OFFLINE=ON
                "-DFAKE_RECOMP_NET=${CMAKE_CURRENT_SOURCE_DIR}/tests/netplay_libjuice_offline/recomp-net-${_psx_juice_case}")
        set_tests_properties(netplay_libjuice_offline_${_psx_juice_case} PROPERTIES
            ENVIRONMENT "HTTP_PROXY=http://127.0.0.1:9;HTTPS_PROXY=http://127.0.0.1:9;ALL_PROXY=http://127.0.0.1:9;NO_PROXY=")
    endforeach()
    set_tests_properties(netplay_libjuice_offline_other PROPERTIES
        PASS_REGULAR_EXPRESSION "recomp-net pins libjuice SHA256")
    if(NOT MSVC)
        add_executable(host_snapshot_guard_test tests/test_host_snapshot_guard.c)
        add_executable(fntrace_restore_handoff_test
            tests/test_fntrace_restore_handoff.c src/fntrace.c)
        foreach(test_target host_snapshot_guard_test fntrace_restore_handoff_test)
            target_include_directories(${test_target} PRIVATE include src)
            target_compile_options(${test_target} PRIVATE -O2 -flto -ffunction-sections -fdata-sections)
            target_link_options(${test_target} PRIVATE -flto -Wl,--gc-sections)
            add_test(NAME ${test_target} COMMAND ${test_target})
        endforeach()
        add_executable(ws_world_scene_test tests/test_ws_world_scene.c
            src/psx_video_timing.c)
        target_include_directories(ws_world_scene_test PRIVATE include src)
        target_compile_options(ws_world_scene_test PRIVATE -O2 -flto -ffunction-sections -fdata-sections)
        target_link_options(ws_world_scene_test PRIVATE -flto -Wl,--gc-sections)
        add_test(NAME ws_world_scene_test COMMAND ws_world_scene_test)
        add_executable(ws_scene_memo_test tests/test_ws_scene_memo.c
            src/psx_video_timing.c)
        target_include_directories(ws_scene_memo_test PRIVATE include src)
        target_compile_options(ws_scene_memo_test PRIVATE -O2 -flto -ffunction-sections -fdata-sections)
        target_link_options(ws_scene_memo_test PRIVATE -flto -Wl,--gc-sections)
        add_test(NAME ws_scene_memo_test COMMAND ws_scene_memo_test)
        add_executable(ws_backdrop_scene_test tests/test_ws_backdrop_scene.c
            src/psx_video_timing.c)
        target_include_directories(ws_backdrop_scene_test PRIVATE include src)
        target_compile_options(ws_backdrop_scene_test PRIVATE -O2 -flto -ffunction-sections -fdata-sections)
        target_link_options(ws_backdrop_scene_test PRIVATE -flto -Wl,--gc-sections)
        add_test(NAME ws_backdrop_scene_test COMMAND ws_backdrop_scene_test)
        add_executable(boot_state_handoff_test tests/test_boot_state_handoff.c src/mod_snapshot.c)
        target_include_directories(boot_state_handoff_test PRIVATE include src)
        target_compile_definitions(boot_state_handoff_test PRIVATE PSX_COSIM=1)
        target_compile_options(boot_state_handoff_test PRIVATE -O2 -flto -ffunction-sections -fdata-sections -UNDEBUG)
        target_link_options(boot_state_handoff_test PRIVATE -flto -Wl,--gc-sections)
        target_link_libraries(boot_state_handoff_test PRIVATE ZLIB::ZLIB)
        add_test(NAME boot_state_handoff_test COMMAND boot_state_handoff_test)
        add_executable(boot_state_resume_sections_test tests/test_boot_state_resume_sections.c src/mod_snapshot.c)
        target_include_directories(boot_state_resume_sections_test PRIVATE include src)
        target_compile_definitions(boot_state_resume_sections_test PRIVATE PSX_COSIM=1)
        target_compile_options(boot_state_resume_sections_test PRIVATE -O2 -flto -ffunction-sections -fdata-sections -UNDEBUG)
        target_link_options(boot_state_resume_sections_test PRIVATE -flto -Wl,--gc-sections)
        target_link_libraries(boot_state_resume_sections_test PRIVATE ZLIB::ZLIB)
        add_test(NAME boot_state_resume_sections_test COMMAND boot_state_resume_sections_test)
        add_executable(boot_state_resume_sections_nodebug_test tests/test_boot_state_resume_sections.c src/mod_snapshot.c)
        target_include_directories(boot_state_resume_sections_nodebug_test PRIVATE include src)
        target_compile_definitions(boot_state_resume_sections_nodebug_test PRIVATE PSX_COSIM=1 PSX_NO_DEBUG_TOOLS=1)
        target_compile_options(boot_state_resume_sections_nodebug_test PRIVATE -O2 -flto -ffunction-sections -fdata-sections -UNDEBUG)
        target_link_options(boot_state_resume_sections_nodebug_test PRIVATE -flto -Wl,--gc-sections)
        target_link_libraries(boot_state_resume_sections_nodebug_test PRIVATE ZLIB::ZLIB)
        add_test(NAME boot_state_resume_sections_nodebug_test COMMAND boot_state_resume_sections_nodebug_test)
        add_executable(tas_checkpoint_roundtrip_test tests/test_tas_checkpoint_roundtrip.c src/mod_snapshot.c
            src/tas_checkpoint.c src/source_stateio_identity.c src/psx_sha256.c)
        target_include_directories(tas_checkpoint_roundtrip_test PRIVATE include src)
        target_compile_definitions(tas_checkpoint_roundtrip_test PRIVATE PSX_COSIM=1)
        target_compile_options(tas_checkpoint_roundtrip_test PRIVATE -O2 -flto -ffunction-sections -fdata-sections -UNDEBUG)
        target_link_options(tas_checkpoint_roundtrip_test PRIVATE -flto -Wl,--gc-sections)
        target_link_libraries(tas_checkpoint_roundtrip_test PRIVATE ZLIB::ZLIB)
        add_test(NAME tas_checkpoint_roundtrip_test COMMAND tas_checkpoint_roundtrip_test)
        add_executable(tas_checkpoint_roundtrip_nodebug_test tests/test_tas_checkpoint_roundtrip.c src/mod_snapshot.c
            src/tas_checkpoint.c src/source_stateio_identity.c src/psx_sha256.c)
        target_include_directories(tas_checkpoint_roundtrip_nodebug_test PRIVATE include src)
        target_compile_definitions(tas_checkpoint_roundtrip_nodebug_test PRIVATE PSX_COSIM=1 PSX_NO_DEBUG_TOOLS=1)
        target_compile_options(tas_checkpoint_roundtrip_nodebug_test PRIVATE -O2 -flto -ffunction-sections -fdata-sections -UNDEBUG)
        target_link_options(tas_checkpoint_roundtrip_nodebug_test PRIVATE -flto -Wl,--gc-sections)
        target_link_libraries(tas_checkpoint_roundtrip_nodebug_test PRIVATE ZLIB::ZLIB)
        add_test(NAME tas_checkpoint_roundtrip_nodebug_test COMMAND tas_checkpoint_roundtrip_nodebug_test)
        add_executable(replay_file_test tests/test_replay_file.c src/replay_file.c src/replay_checkpoint.cpp
            src/replay_identity.c src/psx_sha256.c)
        target_include_directories(replay_file_test PRIVATE include)
        target_compile_options(replay_file_test PRIVATE -UNDEBUG)
        add_test(NAME replay_file_test COMMAND replay_file_test)
        add_executable(replay_session_test tests/test_replay_session.c src/replay_session.c src/replay_frontend.cpp
            src/replay_file.c src/replay_checkpoint.cpp src/replay_identity.c src/psx_sha256.c)
        target_include_directories(replay_session_test PRIVATE include)
        target_compile_definitions(replay_session_test PRIVATE REPLAY_FRONTEND_TEST=1)
        target_compile_options(replay_session_test PRIVATE -UNDEBUG)
        add_test(NAME replay_session_test COMMAND replay_session_test)
        add_executable(boot_state_native_capture_test tests/test_capture_writer.c src/mod_snapshot.c)
        target_include_directories(boot_state_native_capture_test PRIVATE include src)
        target_compile_definitions(boot_state_native_capture_test PRIVATE PSX_COSIM=1 PSX_NATIVE_CAPTURE_JOBS=1)
        target_compile_options(boot_state_native_capture_test PRIVATE -O2 -flto -ffunction-sections -fdata-sections -UNDEBUG)
        target_link_options(boot_state_native_capture_test PRIVATE -flto -Wl,--gc-sections)
        target_link_libraries(boot_state_native_capture_test PRIVATE ZLIB::ZLIB)
        add_test(NAME boot_state_native_capture_test COMMAND boot_state_native_capture_test)
        add_executable(boot_state_reference_capture_test tests/test_capture_writer.c src/mod_snapshot.c)
        target_include_directories(boot_state_reference_capture_test PRIVATE include src)
        target_compile_definitions(boot_state_reference_capture_test PRIVATE PSX_COSIM=1 PSX_NATIVE_CAPTURE_JOBS=0)
        target_compile_options(boot_state_reference_capture_test PRIVATE -O2 -flto -ffunction-sections -fdata-sections -UNDEBUG)
        target_link_options(boot_state_reference_capture_test PRIVATE -flto -Wl,--gc-sections)
        target_link_libraries(boot_state_reference_capture_test PRIVATE ZLIB::ZLIB)
        add_test(NAME boot_state_reference_capture_test COMMAND boot_state_reference_capture_test)
        foreach(_native IN ITEMS 0 1)
            set(_capture_test "boot_state_capture_o0_${_native}_test")
            add_executable(${_capture_test} tests/test_capture_writer.c src/mod_snapshot.c)
            target_include_directories(${_capture_test} PRIVATE include src)
            target_compile_definitions(${_capture_test} PRIVATE PSX_COSIM=1 PSX_NATIVE_CAPTURE_JOBS=${_native})
            target_compile_options(${_capture_test} PRIVATE -O0 -ffunction-sections -fdata-sections -UNDEBUG)
            target_link_options(${_capture_test} PRIVATE -Wl,--gc-sections)
            target_link_libraries(${_capture_test} PRIVATE ZLIB::ZLIB)
            add_test(NAME ${_capture_test} COMMAND ${_capture_test})
        endforeach()
        if(EXISTS "${RECOMP_RBENGINE_ROOT}/src/snap/rbe_snap_ring.c")
            file(READ "${RECOMP_RBENGINE_ROOT}/include/retcomm_rbengine/snap_ring.h" _capture_ring_header)
            foreach(_native IN ITEMS 0 1)
                if(_native AND NOT _capture_ring_header MATCHES "RBE_SNAP_CAPTURE_API_VERSION")
                    continue() # Old dependency remains a supported reference build.
                endif()
                set(_ring_test "netplay_capture_ring_${_native}_test")
                add_executable(${_ring_test} tests/test_netplay_capture_ring.c
                    src/mod_snapshot.c
                    src/netplay_snap_ring.c
                    "${RECOMP_RBENGINE_ROOT}/src/snap/rbe_snap_ring.c")
                if(_native)
                    target_sources(${_ring_test} PRIVATE src/capture_ring.c)
                endif()
                target_include_directories(${_ring_test} PRIVATE include src
                    "${RECOMP_RBENGINE_ROOT}/include")
                target_compile_definitions(${_ring_test} PRIVATE PSX_COSIM=1
                    PSX_HAS_RECOMP_NET=1 PSX_NATIVE_CAPTURE_JOBS=${_native})
                target_compile_options(${_ring_test} PRIVATE -O2 -ffunction-sections -fdata-sections -UNDEBUG)
                target_link_options(${_ring_test} PRIVATE -Wl,--gc-sections)
                target_link_libraries(${_ring_test} PRIVATE ZLIB::ZLIB)
                add_test(NAME ${_ring_test} COMMAND ${_ring_test})
            endforeach()
        endif()
        add_executable(mod_snapshot_boot_state_test
            tests/test_mod_snapshot_boot_state.c src/mod_snapshot.c)
        target_include_directories(mod_snapshot_boot_state_test PRIVATE include src)
        target_compile_definitions(mod_snapshot_boot_state_test PRIVATE
            PSX_COSIM=1 PSX_NATIVE_CAPTURE_JOBS=1)
        target_compile_options(mod_snapshot_boot_state_test PRIVATE
            -O2 -flto -ffunction-sections -fdata-sections -UNDEBUG)
        target_link_options(mod_snapshot_boot_state_test PRIVATE -flto -Wl,--gc-sections)
        target_link_libraries(mod_snapshot_boot_state_test PRIVATE ZLIB::ZLIB)
        add_test(NAME mod_snapshot_boot_state_test COMMAND mod_snapshot_boot_state_test)
        foreach(_board IN ITEMS 0 1)
            set(_portable portable_save_states_test)
            if(_board)
                set(_portable portable_save_states_board_test)
            endif()
            add_executable(${_portable} tests/test_portable_save_states.c src/mod_snapshot.c)
            target_include_directories(${_portable} PRIVATE include src)
            target_compile_definitions(${_portable} PRIVATE PSX_COSIM=1 PSX_BOARD_EXTERNAL=${_board})
            target_compile_options(${_portable} PRIVATE
                -O2 -flto -ffunction-sections -fdata-sections -UNDEBUG)
            target_link_options(${_portable} PRIVATE -flto -Wl,--gc-sections)
            target_link_libraries(${_portable} PRIVATE ZLIB::ZLIB)
            add_test(NAME ${_portable} COMMAND ${_portable})
        endforeach()
        add_executable(boot_state_impl_tag_test tests/test_boot_state_handoff.c src/mod_snapshot.c)
        target_include_directories(boot_state_impl_tag_test PRIVATE include src)
        target_compile_definitions(boot_state_impl_tag_test PRIVATE PSX_COSIM=1 PSX_SAVESTATE_IMPL_TAG=0x54474801u)
        target_compile_options(boot_state_impl_tag_test PRIVATE -O2 -flto -ffunction-sections -fdata-sections -UNDEBUG)
        target_link_options(boot_state_impl_tag_test PRIVATE -flto -Wl,--gc-sections)
        target_link_libraries(boot_state_impl_tag_test PRIVATE ZLIB::ZLIB)
        add_test(NAME boot_state_impl_tag_test COMMAND boot_state_impl_tag_test)

        add_executable(boot_state_execution_test tests/test_boot_state_handoff.c src/mod_snapshot.c)
        target_include_directories(boot_state_execution_test PRIVATE include src)
        target_compile_definitions(boot_state_execution_test PRIVATE PSX_COSIM=1)
        target_compile_options(boot_state_execution_test PRIVATE -O2 -flto -ffunction-sections -fdata-sections -UNDEBUG)
        target_link_options(boot_state_execution_test PRIVATE -flto -Wl,--gc-sections)
        target_link_libraries(boot_state_execution_test PRIVATE ZLIB::ZLIB)
        psxrecomp_execution_profile(boot_state_execution_test PROFILE ENHANCED)
        add_test(NAME boot_state_execution_test COMMAND boot_state_execution_test)

        add_executable(crc32_test tests/test_crc32.c src/crc32.c)
        target_include_directories(crc32_test PRIVATE include)
        target_compile_options(crc32_test PRIVATE -O2 -UNDEBUG)
        add_test(NAME crc32_test COMMAND crc32_test)

        add_executable(static_match_cache_test tests/test_static_match_cache.c
            src/overlay_loader.c src/host_span_ring.c src/crc32.c)
        target_include_directories(static_match_cache_test PRIVATE include)
        target_compile_definitions(static_match_cache_test PRIVATE
            PSX_HAS_OVERLAY_DISPATCH PSX_NO_DEBUG_TOOLS)
        target_compile_options(static_match_cache_test PRIVATE -O2 -flto -ffunction-sections -fdata-sections -UNDEBUG)
        target_link_options(static_match_cache_test PRIVATE -flto -Wl,--gc-sections)
        add_test(NAME static_match_cache_test COMMAND static_match_cache_test)

        add_executable(overlay_unit_local_test tests/test_overlay_unit_local.c
            src/overlay_loader.c src/host_span_ring.c src/crc32.c)
        target_include_directories(overlay_unit_local_test PRIVATE include)
        target_compile_definitions(overlay_unit_local_test PRIVATE
            PSX_HAS_OVERLAY_DISPATCH PSX_NO_DEBUG_TOOLS)
        target_compile_options(overlay_unit_local_test PRIVATE -O2 -flto -ffunction-sections -fdata-sections -UNDEBUG)
        target_link_options(overlay_unit_local_test PRIVATE -flto -Wl,--gc-sections)
        add_test(NAME overlay_unit_local_test COMMAND overlay_unit_local_test)

        add_executable(mod_memory_snapshot_test tests/test_mod_memory_snapshot.c
            src/psx_ram_geometry.c)
        target_include_directories(mod_memory_snapshot_test PRIVATE include src)
        target_compile_options(mod_memory_snapshot_test PRIVATE -O2 -flto -ffunction-sections -fdata-sections)
        target_link_options(mod_memory_snapshot_test PRIVATE -flto -Wl,--gc-sections)
        add_test(NAME mod_memory_snapshot_test COMMAND mod_memory_snapshot_test)
    endif()
    add_executable(sio1_latch_test tests/test_sio1_latch.c)
    target_include_directories(sio1_latch_test PRIVATE include)
    add_test(NAME sio1_latch_test COMMAND sio1_latch_test)
add_executable(sio_dualshock_p2_p3_test tests/test_sio_dualshock_p2_p3.c)
target_include_directories(sio_dualshock_p2_p3_test PRIVATE include)
add_test(NAME sio_dualshock_p2_p3_test COMMAND sio_dualshock_p2_p3_test)
add_executable(sio_dualshock_config_replies_test tests/test_sio_dualshock_config_replies.c)
target_include_directories(sio_dualshock_config_replies_test PRIVATE include)
add_test(NAME sio_dualshock_config_replies_test COMMAND sio_dualshock_config_replies_test)
    add_executable(sio_card_irq_integrity_test tests/test_sio_card_irq_integrity.c)
    target_include_directories(sio_card_irq_integrity_test PRIVATE include)
    foreach(scenario absent deselect pending coarse)
        add_test(NAME sio_card_irq_integrity_${scenario}
                 COMMAND sio_card_irq_integrity_test ${scenario})
        # The retired environment variable must not reactivate the workaround.
        set_tests_properties(sio_card_irq_integrity_${scenario} PROPERTIES
            ENVIRONMENT "PSX_APE_CARD_UNSTICK=1")
    endforeach()
    # Optional real-hardware regression. Configure its dependencies explicitly;
    # absence must remain visible, never counted as a passing GPU test.
    set(PSX_GL_READBACK_SDL_ROOT "" CACHE PATH "SDL3 static build root for GL readback test")
    get_filename_component(_gl_test_default_bin "${CMAKE_C_COMPILER}" DIRECTORY)
    set(PSX_GL_READBACK_COMPILER_BIN "${_gl_test_default_bin}" CACHE PATH "GCC/MinGW bin for GL fixture")
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        # A changed save state format has a new number, so that a later build
        # refuses the old states.
        add_test(NAME save_state_format_test COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_save_state_format.py")
        # Every writer of guest RAM that bypasses psx_write_* tells the
        # kernel-bless table (psx_kernel_bless_note_range) next to the write.
        add_test(NAME raw_ram_writers_test COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_raw_ram_writers.py"
            --src "${CMAKE_CURRENT_SOURCE_DIR}/src"
            --include "${CMAKE_CURRENT_SOURCE_DIR}/include")
        # Each generated BIOS profile's kernel-bless table fits the runtime;
        # a larger one runs with bless off for the whole run.
        add_test(NAME kbless_table_capacity_test COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_kbless_table_capacity.py"
            --generated "${PSXRECOMP_BIOS_GENERATED_DIR}"
            --memory-c "${CMAKE_CURRENT_SOURCE_DIR}/src/memory.c")
        set_tests_properties(kbless_table_capacity_test PROPERTIES SKIP_RETURN_CODE 77)
        if(PSX_RECOMP_UI AND EXISTS "${RECOMP_UI_ROOT}/src/recomp_launcher.h")
            add_test(NAME player_settings_composition COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_player_settings_composition.py"
                --compiler "${CMAKE_CXX_COMPILER}" --ui "${RECOMP_UI_ROOT}"
                --work "${CMAKE_CURRENT_BINARY_DIR}/player-settings-composition")
        endif()
        if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
            # Production fixtures test_static_code_validity.c and test_static_native_entry.c.
            add_test(NAME static_code_validity_test COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_static_code_validity.py --cc ${CMAKE_C_COMPILER})
            # test_headroom_counters.c compiles production history and RPC.
            add_test(NAME headroom_counters_test COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_headroom_counters.py --cc ${CMAKE_C_COMPILER})
            # test_display_history.c is built by the production-adapter runner.
            add_test(NAME display_history_test COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_display_history.py --cc ${CMAKE_C_COMPILER})
            add_test(NAME rfe_host_reads_test COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_rfe_host_reads.py --cc ${CMAKE_C_COMPILER})
            add_test(NAME rfe_irq_context_test COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_rfe_irq_context.py --cc ${CMAKE_C_COMPILER})
            add_test(NAME rfe_syscall_depth_test COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_rfe_syscall_depth.py --cc ${CMAKE_C_COMPILER})
            add_test(NAME changethread_in_handler_test COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_changethread_in_handler.py --cc ${CMAKE_C_COMPILER})
            add_test(NAME load_delay_irq_test COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_load_delay_irq.py --cc ${CMAKE_C_COMPILER})
            add_test(NAME deferred_switch_interp_spin_test COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_deferred_switch_interp_spin.py --cc ${CMAKE_C_COMPILER})
            add_test(NAME break_guest_vector_interp_test COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_break_guest_vector_interp.py --cc ${CMAKE_C_COMPILER})
        endif()
        if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND NOT CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
            find_path(_vk_sync_test_include vulkan/vulkan.h
                HINTS ${Vulkan_INCLUDE_DIRS} "$ENV{VULKAN_SDK}/Include" "$ENV{VULKAN_SDK}/include")
            if(_vk_sync_test_include)
                add_test(NAME vk_present_semaphore_lifetime_test COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_vk_present_semaphore_lifetime.py"
                    --cc "${CMAKE_C_COMPILER}" --vulkan-include "${_vk_sync_test_include}"
                    --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_vk_present_semaphore_lifetime.c")
                add_test(NAME vk_window_resize_test COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_vk_window_resize.py"
                    --cc "${CMAKE_C_COMPILER}" --vulkan-include "${_vk_sync_test_include}")
            endif()
            add_test(NAME display_ring_capture_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_display_ring_capture.py"
                --cc "${CMAKE_C_COMPILER}" --work-dir "${CMAKE_CURRENT_BINARY_DIR}/display-ring-fixture")
            set_tests_properties(display_ring_capture_test PROPERTIES RUN_SERIAL TRUE)
        endif()
        if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
            add_test(NAME kseg2_inline_load_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_kseg2_inline_load.py"
                --cc "${CMAKE_C_COMPILER}")
        endif()
        # A disc of a multi-disc set can carry the program with a per-disc
        # code byte. The page where the loaded executable differs from the
        # generated-from image is refused native dispatch by the real
        # memory.c guard, so its code runs from RAM.
        if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
            add_test(NAME text_source_guard_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_text_source_guard.py"
                --cc "${CMAKE_C_COMPILER}")
        endif()
        if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
            add_test(NAME dma_mdec_jobs_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_dma_mdec_jobs.py"
                --cc "${CMAKE_C_COMPILER}")
            set_tests_properties(dma_mdec_jobs_test PROPERTIES RUN_SERIAL TRUE)
        endif()
        # msvcrt (MSYS2 MINGW64) rejects the fopen exclusive-create flag "x".
        # The driver builds test_file_create_new.c at O0/O2 against
        # psx_file_create_new.h and fails when a runtime or recompiler source
        # opens a stream with that flag.
        if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND NOT CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
            add_test(NAME file_create_new_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_file_create_new.py"
                --cc "${CMAKE_C_COMPILER}")
        endif()
        if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
            add_test(NAME dma_otc_start_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_dma_otc_start.py"
                --cc "${CMAKE_C_COMPILER}")
        endif()
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
            add_test(NAME menu_exit_teardown_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_menu_exit_teardown.py"
                --cc "${CMAKE_C_COMPILER}" --cxx "${CMAKE_CXX_COMPILER}")
            add_test(NAME resolved_pad_guard_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_resolved_pad_guard.py"
                --cxx "${CMAKE_CXX_COMPILER}")
        endif()
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            add_test(NAME menu_video_snapshot_test COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_menu_video_snapshot.py
                --cxx ${CMAKE_CXX_COMPILER})
            add_test(NAME menu_launcher_callbacks_test COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_menu_launcher_callbacks.py)
            add_test(NAME host_pause_first_present_test COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_pause_first_present.py
                --cxx ${CMAKE_CXX_COMPILER})
            add_test(NAME pause_loop_pad_release_test COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_pause_loop_pad_release.py
                --cxx ${CMAKE_CXX_COMPILER})
        endif()
        add_test(NAME guest_implementation_binding_test COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_guest_implementation.py"
            --cmake "${CMAKE_COMMAND}" --compiler "${CMAKE_C_COMPILER}"
            --generator "${CMAKE_GENERATOR}"
            --work-root "${CMAKE_CURRENT_BINARY_DIR}/hle-binding-fixtures")
        find_program(PSX_PROFILE_TEST_NINJA NAMES ninja ninja.exe)
        if(PSX_PROFILE_TEST_NINJA)
            add_test(NAME present_image_selection_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_present_image_selection.py"
                --cmake "${CMAKE_COMMAND}" --cc "${CMAKE_C_COMPILER}"
                --ninja "${PSX_PROFILE_TEST_NINJA}")
            set_tests_properties(present_image_selection_test PROPERTIES RUN_SERIAL TRUE)
            add_test(NAME execution_profile_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_execution_profile.py"
                --cmake "${CMAKE_COMMAND}" --cc "${CMAKE_C_COMPILER}"
                --ninja "${PSX_PROFILE_TEST_NINJA}")
            set_tests_properties(execution_profile_test PROPERTIES RUN_SERIAL TRUE)
            add_test(NAME capture_policy_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_capture_policy.py"
                --cmake "${CMAKE_COMMAND}" --cc "${CMAKE_C_COMPILER}"
                --ninja "${PSX_PROFILE_TEST_NINJA}")
            set_tests_properties(capture_policy_test PROPERTIES RUN_SERIAL TRUE)
            add_test(NAME native_idle_wait_policy_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_idle_wait.py"
                --cmake "${CMAKE_COMMAND}" --cc "${CMAKE_C_COMPILER}"
                --ninja "${PSX_PROFILE_TEST_NINJA}")
            set_tests_properties(native_idle_wait_policy_test PROPERTIES RUN_SERIAL TRUE)
            add_test(NAME native_cpu_spans_policy_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_cpu_spans.py"
                --cmake "${CMAKE_COMMAND}" --cc "${CMAKE_C_COMPILER}"
                --ninja "${PSX_PROFILE_TEST_NINJA}")
            set_tests_properties(native_cpu_spans_policy_test PROPERTIES RUN_SERIAL TRUE)
            add_test(NAME openbios_read_selection_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_openbios_read_selection.py"
                --cmake "${CMAKE_COMMAND}" --cc "${CMAKE_C_COMPILER}"
                --ninja "${PSX_PROFILE_TEST_NINJA}"
                --output "${CMAKE_CURRENT_BINARY_DIR}/openbios-read-selection")
            set_tests_properties(openbios_read_selection_test PROPERTIES RUN_SERIAL TRUE)
            add_test(NAME media_jobs_policy_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_media_jobs_policy.py"
                --cmake "${CMAKE_COMMAND}" --cc "${CMAKE_C_COMPILER}"
                --ninja "${PSX_PROFILE_TEST_NINJA}")
            set_tests_properties(media_jobs_policy_test PROPERTIES RUN_SERIAL TRUE)
        endif()
        if(NOT MSVC AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND
           EXISTS "${PSXRECOMP_BIOS_GENERATED_DIR}/OpenBIOS_full.c")
            add_test(NAME openbios_read_contract_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_openbios_read_job.py"
                --generated "${PSXRECOMP_BIOS_GENERATED_DIR}/OpenBIOS_full.c"
                --output "${CMAKE_CURRENT_BINARY_DIR}/openbios-read-contract"
                --cc "${CMAKE_C_COMPILER}" --cxx "${CMAKE_CXX_COMPILER}")
            set_tests_properties(openbios_read_contract_test PROPERTIES RUN_SERIAL TRUE)
        endif()
        add_test(NAME host_launch_timings_protocol_test COMMAND ${CMAKE_COMMAND} -E env
            "CC=${CMAKE_C_COMPILER}" "CXX=${CMAKE_CXX_COMPILER}" "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_launch_timings_protocol.py")
        set_tests_properties(host_launch_timings_protocol_test PROPERTIES SKIP_RETURN_CODE 77)
        # The bundled image refuses NULL copies and answers _get_error itself.
        add_test(NAME openbios_retail_calls_test COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_openbios_retail_calls.py")
        add_test(NAME tcp_command_index_check COMMAND "${Python3_EXECUTABLE}"
            "${PSXRECOMP_ROOT}/tools/gen_tcp_commands.py" --check)
        add_test(NAME wtrace_dump_test COMMAND ${CMAKE_COMMAND} -E env
            "CC=${CMAKE_C_COMPILER}" "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wtrace_dump.py")
        set_tests_properties(wtrace_dump_test PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME counted_mips_relocations_test COMMAND "${Python3_EXECUTABLE}"
            "${PSXRECOMP_ROOT}/tools/tests/test_counted_mips_relocations.py")
        add_test(NAME interp_mod_entry_guards_test COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_interp_mod_entry_guards.py")
        add_test(NAME interp_mod_immediate_guards_test COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_interp_mod_immediate_guards.py")
        add_test(NAME mirror_pc_preserved_guards_test COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mirror_pc_preserved_guards.py")
        add_test(NAME segment_miss_wiring_test COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_segment_miss_wiring.py")
        add_test(NAME overlay_unit_defer_wiring_test COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_overlay_unit_defer_wiring.py")
        if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
            add_test(NAME ws_screen_tags_exec_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ws_screen_tags_exec.py"
                --compiler "${CMAKE_C_COMPILER}")
            add_test(NAME ws_activation_bias_exec_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ws_activation_bias_exec.py" "${CMAKE_C_COMPILER}")
        endif()
        add_test(NAME gpu_textured_dot_nw_shift_test COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gpu_textured_dot_nw_shift.py")
        add_test(NAME gl_readback_runner_test COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_readback_runner.py")
        if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
            add_test(NAME depth24_upload_span_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_depth24_upload_span.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/.."
                --compiler "${CMAKE_C_COMPILER}"
                --output "${CMAKE_CURRENT_BINARY_DIR}/depth24-upload-span")
        endif()
        if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
            add_test(NAME depth24_transition_test COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_depth24_transition.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/.."
                --compiler "${CMAKE_C_COMPILER}"
                --output "${CMAKE_CURRENT_BINARY_DIR}/depth24-transition")
        endif()
    endif()
    if(MINGW AND PSX_GL_READBACK_SDL_ROOT
            AND EXISTS "${PSX_GL_READBACK_COMPILER_BIN}/gcc.exe"
            AND EXISTS "${PSX_GL_READBACK_COMPILER_BIN}/g++.exe"
            AND IS_DIRECTORY "${PSX_GL_READBACK_SDL_ROOT}/sdl3-src/include"
            AND EXISTS "${PSX_GL_READBACK_SDL_ROOT}/sdl3-build/libSDL3.a")
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        add_test(NAME gl_readback_region_test
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gl_readback_region.py"
                --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_readback_region.c"
                --compiler-bin "${PSX_GL_READBACK_COMPILER_BIN}"
                --sdl-root "${PSX_GL_READBACK_SDL_ROOT}"
                --output "${CMAKE_CURRENT_BINARY_DIR}/gl-readback-results")
        set_tests_properties(gl_readback_region_test PROPERTIES LABELS "gpu;opengl;hardware" TIMEOUT 0)
        add_test(NAME gl_display_history_test
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gl_readback_region.py"
                --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_display_history.c"
                --compiler-bin "${PSX_GL_READBACK_COMPILER_BIN}"
                --sdl-root "${PSX_GL_READBACK_SDL_ROOT}"
                --output "${CMAKE_CURRENT_BINARY_DIR}/gl-display-history-results")
        set_tests_properties(gl_display_history_test PROPERTIES LABELS "gpu;opengl;hardware" TIMEOUT 0)
    else()
        message(STATUS "gl_readback_region_test: not registered (requires MinGW, SDL3 headers/static library in PSX_GL_READBACK_SDL_ROOT and gcc.exe/g++.exe in PSX_GL_READBACK_COMPILER_BIN)")
    endif()
    # Real-GL internal-resolution invariance (macOS, Linux and Windows/MinGW,
    # hidden window): the guest-visible VRAM is identical at every scale, lines
    # stay one native pixel thick, and an over-limit request clamps inside GL.
    # Needs the SDL3 this tree fetched and a GPU session; labelled hardware like
    # the readback test above. A host with no window/GL 3.3 context (headless,
    # or Windows over SSH) exits 77 and is reported as skipped.
    if((NOT WIN32 OR MINGW) AND Python3_Interpreter_FOUND AND TARGET SDL3::SDL3)
        if(DEFINED sdl3_SOURCE_DIR)
            set(_gl_scale_sdl_inc "${sdl3_SOURCE_DIR}/include")
        else()
            set(_gl_scale_sdl_inc "$<TARGET_PROPERTY:SDL3::Headers,INTERFACE_INCLUDE_DIRECTORIES>")
        endif()
        add_test(NAME gl_scale_invariance_test
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gl_scale_invariance.py"
                --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_scale_invariance.c"
                --cc "${CMAKE_C_COMPILER}"
                --sdl-include "${_gl_scale_sdl_inc}"
                --sdl-library "$<TARGET_FILE:SDL3::SDL3>"
                --output "${CMAKE_CURRENT_BINARY_DIR}/gl-scale-results")
        set_tests_properties(gl_scale_invariance_test PROPERTIES
            LABELS "gpu;opengl;hardware" TIMEOUT 0 SKIP_RETURN_CODE 77)
        # Render thread ([video] render_thread) on vs off: the values the
        # guest reads back, native VRAM, the frame at S and the native-wide
        # surface are identical for a scripted stream with readbacks, mask
        # bits, uploads, ring wraps and per-primitive widescreen tags. A host
        # with no window/GL 3.3 context (headless, Windows over SSH) exits 77:
        # reported as skipped.
        add_test(NAME gl_render_thread_test
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gl_render_thread.py"
                --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_render_thread.c"
                --cc "${CMAKE_C_COMPILER}"
                --sdl-include "${_gl_scale_sdl_inc}"
                --sdl-library "$<TARGET_FILE:SDL3::SDL3>"
                --output "${CMAKE_CURRENT_BINARY_DIR}/gl-render-thread-results")
        set_tests_properties(gl_render_thread_test PROPERTIES
            LABELS "gpu;opengl;hardware" TIMEOUT 0 SKIP_RETURN_CODE 77)
        # [video] texture_lod / anisotropic_filtering: off and untracked/
        # magnified prims are unchanged; minified world textures average
        # inside their UV bounds; render thread and PGXP depth agree.
        add_test(NAME gl_texture_lod_test
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gl_render_thread.py" --single
                --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_texture_lod.c"
                --cc "${CMAKE_C_COMPILER}"
                --sdl-include "${_gl_scale_sdl_inc}"
                --sdl-library "$<TARGET_FILE:SDL3::SDL3>"
                --output "${CMAKE_CURRENT_BINARY_DIR}/gl-texture-lod-results")
        set_tests_properties(gl_texture_lod_test PROPERTIES
            LABELS "gpu;opengl;hardware" TIMEOUT 0 SKIP_RETURN_CODE 77)
        # PS1 semi-transparency modes and mask bit at 4x with PGXP depth and
        # the render thread, against the formulas and the software reference
        # ([video] accurate_blending on; off is measured and printed).
        add_test(NAME gl_blend_accuracy_test
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gl_render_thread.py" --single
                --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_blend_accuracy.c"
                --cc "${CMAKE_C_COMPILER}"
                --sdl-include "${_gl_scale_sdl_inc}"
                --sdl-library "$<TARGET_FILE:SDL3::SDL3>"
                --output "${CMAKE_CURRENT_BINARY_DIR}/gl-blend-accuracy-results")
        set_tests_properties(gl_blend_accuracy_test PROPERTIES
            LABELS "gpu;opengl;hardware" TIMEOUT 0 SKIP_RETURN_CODE 77)
        # texture_filtering = "xbr": diagonals lose the staircase, straight
        # edges, flat areas, cutouts and 1:1 draws stay nearest; RT agrees.
        add_test(NAME gl_xbr_filter_test
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gl_render_thread.py" --single
                --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_xbr.c"
                --cc "${CMAKE_C_COMPILER}"
                --sdl-include "${_gl_scale_sdl_inc}"
                --sdl-library "$<TARGET_FILE:SDL3::SDL3>"
                --output "${CMAKE_CURRENT_BINARY_DIR}/gl-xbr-results")
        set_tests_properties(gl_xbr_filter_test PROPERTIES
            LABELS "gpu;opengl;hardware" TIMEOUT 0 SKIP_RETURN_CODE 77)
        # [video] dithering: off ignores the guest's dither bit (byte-identical
        # true colour); on/scaled add the PS1 pattern to shaded/modulated draws
        # only, through the facade, the render thread, PGXP depth and wide.
        add_test(NAME gl_dithering_test
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gl_render_thread.py" --single
                --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_dithering.c"
                --cc "${CMAKE_C_COMPILER}"
                --sdl-include "${_gl_scale_sdl_inc}"
                --sdl-library "$<TARGET_FILE:SDL3::SDL3>"
                --output "${CMAKE_CURRENT_BINARY_DIR}/gl-dithering-results")
        set_tests_properties(gl_dithering_test PROPERTIES
            LABELS "gpu;opengl;hardware" TIMEOUT 0 SKIP_RETURN_CODE 77)
        unset(_gl_scale_sdl_inc)
    else()
        message(STATUS "gl_scale_invariance_test: not registered (needs macOS, Linux or MinGW, Python 3 and SDL3)")
    endif()
    if(Python3_Interpreter_FOUND AND TARGET SDL3::SDL3-static)
        find_program(_vk_depth24_glslc NAMES glslc
            HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")
        if(_vk_sync_test_include AND _vk_depth24_glslc AND NOT APPLE
                AND (NOT WIN32 OR MINGW))
            add_test(NAME vk_depth24_authority_test
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_vk_depth24_authority.py"
                    --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_vk_depth24_authority.c"
                    --cc "${CMAKE_C_COMPILER}"
                    --sdl-include "$<TARGET_PROPERTY:SDL3::Headers,INTERFACE_INCLUDE_DIRECTORIES>"
                    --sdl-library "$<TARGET_FILE:SDL3::SDL3-static>"
                    --vulkan-include "${_vk_sync_test_include}"
                    --glslc "${_vk_depth24_glslc}"
                    --output "${CMAKE_CURRENT_BINARY_DIR}/vk-depth24-results")
            set_tests_properties(vk_depth24_authority_test PROPERTIES
                LABELS "gpu;vulkan;hardware" TIMEOUT 0 SKIP_RETURN_CODE 77)
        endif()
        foreach(_depth_window 0 1)
            add_test(NAME gl_depth_clear_${_depth_window}_test
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gl_texture_filter.py"
                    --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_depth_clear.c"
                    --cc "${CMAKE_C_COMPILER}"
                    --sdl-include "$<TARGET_PROPERTY:SDL3::Headers,INTERFACE_INCLUDE_DIRECTORIES>"
                    --sdl-library "$<TARGET_FILE:SDL3::SDL3-static>"
                    --output "${CMAKE_CURRENT_BINARY_DIR}/gl-depth-clear-${_depth_window}")
            set_tests_properties(gl_depth_clear_${_depth_window}_test PROPERTIES
                LABELS "gpu;opengl;hardware"
                ENVIRONMENT "PSX_GL_HIRES_WINDOW=${_depth_window}")
        endforeach()
        add_test(NAME gl_texture_filter_test
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gl_texture_filter.py"
                --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_texture_filter.c"
                --cc "${CMAKE_C_COMPILER}"
                --sdl-include "$<TARGET_PROPERTY:SDL3::Headers,INTERFACE_INCLUDE_DIRECTORIES>"
                --sdl-library "$<TARGET_FILE:SDL3::SDL3-static>"
                --output "${CMAKE_CURRENT_BINARY_DIR}/gl-filter-results")
        set_tests_properties(gl_texture_filter_test PROPERTIES LABELS "gpu;opengl;hardware" TIMEOUT 0)
        add_test(NAME gl_post_aa_test
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gl_texture_filter.py"
                --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_post_aa.c"
                --cc "${CMAKE_C_COMPILER}"
                --sdl-include "$<TARGET_PROPERTY:SDL3::Headers,INTERFACE_INCLUDE_DIRECTORIES>"
                --sdl-library "$<TARGET_FILE:SDL3::SDL3-static>"
                --output "${CMAKE_CURRENT_BINARY_DIR}/gl-post-aa-results")
        set_tests_properties(gl_post_aa_test PROPERTIES
            LABELS "gpu;opengl;hardware" TIMEOUT 0 SKIP_RETURN_CODE 77)
        add_test(NAME gl_bloom_test
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gl_texture_filter.py"
                --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_bloom.c"
                --cc "${CMAKE_C_COMPILER}"
                --sdl-include "$<TARGET_PROPERTY:SDL3::Headers,INTERFACE_INCLUDE_DIRECTORIES>"
                --sdl-library "$<TARGET_FILE:SDL3::SDL3-static>"
                --output "${CMAKE_CURRENT_BINARY_DIR}/gl-bloom-results")
        set_tests_properties(gl_bloom_test PROPERTIES
            LABELS "gpu;opengl;hardware" TIMEOUT 0 SKIP_RETURN_CODE 77)
        # FSR 1 ([video] upscaler): EASU on an upscaling present plus RCAS,
        # flat colours exact, off byte-identical, no EASU at 1:1.
        add_test(NAME gl_fsr_test
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gl_texture_filter.py"
                --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_fsr.c"
                --cc "${CMAKE_C_COMPILER}"
                --sdl-include "$<TARGET_PROPERTY:SDL3::Headers,INTERFACE_INCLUDE_DIRECTORIES>"
                --sdl-library "$<TARGET_FILE:SDL3::SDL3-static>"
                --output "${CMAKE_CURRENT_BINARY_DIR}/gl-fsr-results")
        set_tests_properties(gl_fsr_test PROPERTIES
            LABELS "gpu;opengl;hardware" TIMEOUT 0 SKIP_RETURN_CODE 77)
        set(_hd_lz4_args "")
        if(TARGET psx_texture_lz4)
            list(APPEND _hd_lz4_args
                --lz4-include "$<TARGET_PROPERTY:psx_texture_lz4,INTERFACE_INCLUDE_DIRECTORIES>"
                --lz4-library "$<TARGET_FILE:psx_texture_lz4>")
        endif()
        add_test(NAME gl_hd_texture_pack_test
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gl_texture_filter.py"
                --hd-pack --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_hd_texture_pack.c"
                --cc "${CMAKE_C_COMPILER}" --cxx "${CMAKE_CXX_COMPILER}"
                --webp-include "$<TARGET_PROPERTY:psx_texture_image_decode,PSX_WEBP_INCLUDE_DIR>"
                --webp-decoder "$<TARGET_FILE:webpdecoder>" ${_hd_lz4_args}
                --sdl-include "$<TARGET_PROPERTY:SDL3::Headers,INTERFACE_INCLUDE_DIRECTORIES>"
                --sdl-library "$<TARGET_FILE:SDL3::SDL3-static>"
                --output "${CMAKE_CURRENT_BINARY_DIR}/gl-hd-texture-results")
        set_tests_properties(gl_hd_texture_pack_test PROPERTIES LABELS "gpu;opengl;hardware" TIMEOUT 0)
        # [video] fmv_chroma_smoothing: 24-bit presents lose their 2x2 chroma
        # blocks, luma kept; 15-bit presents and off are byte-identical.
        add_test(NAME gl_fmv_chroma_test
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gl_texture_filter.py"
                --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_fmv_chroma.c"
                --cc "${CMAKE_C_COMPILER}"
                --sdl-include "$<TARGET_PROPERTY:SDL3::Headers,INTERFACE_INCLUDE_DIRECTORIES>"
                --sdl-library "$<TARGET_FILE:SDL3::SDL3-static>"
                --output "${CMAKE_CURRENT_BINARY_DIR}/gl-fmv-chroma-results")
        set_tests_properties(gl_fmv_chroma_test PROPERTIES
            LABELS "gpu;opengl;hardware" TIMEOUT 0 SKIP_RETURN_CODE 77)
        # Debug present ring: GL names do not outlive a renderer restart.
        add_test(NAME gl_present_ring_restart_test
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gl_texture_filter.py"
                --debug-tools
                --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_present_ring_restart.c"
                --cc "${CMAKE_C_COMPILER}"
                --sdl-include "$<TARGET_PROPERTY:SDL3::Headers,INTERFACE_INCLUDE_DIRECTORIES>"
                --sdl-library "$<TARGET_FILE:SDL3::SDL3-static>"
                --output "${CMAKE_CURRENT_BINARY_DIR}/gl-present-ring-restart-results")
        set_tests_properties(gl_present_ring_restart_test PROPERTIES
            LABELS "gpu;opengl;hardware" TIMEOUT 0 SKIP_RETURN_CODE 77)
    endif()
    add_executable(renderer_choices_test tests/test_renderer_choices.cpp)
    target_include_directories(renderer_choices_test PRIVATE include)
    add_test(NAME renderer_choices_test COMMAND renderer_choices_test)

    add_executable(launcher_device_roundtrip_test
        tests/test_launcher_device_roundtrip.cpp)
    target_include_directories(launcher_device_roundtrip_test PRIVATE include)
    add_test(NAME launcher_device_roundtrip_test
             COMMAND launcher_device_roundtrip_test)

    # Pad-mode resolution at the launcher exit seam: a lock_mode title must
    # boot the pad type its game.toml declared whatever the launcher hands
    # back, an active mod controller-mode override must outrank the lock, and
    # neither may let an unsupported mode reach settings.toml. Header-only, so
    # it needs nothing but runtime/include.
    add_executable(launcher_pad_mode_resolve_test
        tests/test_launcher_pad_mode_resolve.cpp)
    target_include_directories(launcher_pad_mode_resolve_test PRIVATE include)
    add_test(NAME launcher_pad_mode_resolve_test
             COMMAND launcher_pad_mode_resolve_test)

    # Presentation-only mod input must not be sourced from disconnected,
    # peer-synchronized, or rollback-replayed pad state.
    add_executable(mod_local_input_scope_test
        tests/test_mod_local_input_scope.c)
    target_include_directories(mod_local_input_scope_test PRIVATE src)
    add_test(NAME mod_local_input_scope_test
             COMMAND mod_local_input_scope_test)

    # COP0.CAUSE IP2 must mirror the INTC line combinationally, never latch.
    add_executable(cause_ip2_combinational_test
        tests/test_cause_ip2_combinational.c)
    add_test(NAME cause_ip2_combinational_test
             COMMAND cause_ip2_combinational_test)

    add_executable(psx_cyc_batch_test tests/test_psx_cyc_batch.c)
    target_include_directories(psx_cyc_batch_test PRIVATE include)
    target_compile_definitions(psx_cyc_batch_test PRIVATE
        PSX_ENABLE_BLOCK_CYCLES=1)
    add_test(NAME psx_cyc_batch_test COMMAND psx_cyc_batch_test)

    # [timing] guest_cycle_scale divides instruction charges only (1 = faithful).
    add_executable(psx_guest_cycle_scale_test tests/test_psx_guest_cycle_scale.c)
    target_include_directories(psx_guest_cycle_scale_test PRIVATE include)
    target_compile_definitions(psx_guest_cycle_scale_test PRIVATE
        PSX_ENABLE_BLOCK_CYCLES=1)
    add_test(NAME psx_guest_cycle_scale_test COMMAND psx_guest_cycle_scale_test)

    # One CPU charge for every tier, the declarative RAM gate and the mod gate,
    # and rollback re-simulation, against the real psx_cycles.c.
    add_executable(psx_guest_cycle_scale_gate_test
        tests/test_psx_guest_cycle_scale_gate.c
        src/psx_cycles.c)
    target_include_directories(psx_guest_cycle_scale_gate_test PRIVATE include)
    target_compile_definitions(psx_guest_cycle_scale_gate_test PRIVATE
        PSX_ENABLE_BLOCK_CYCLES=1)
    add_test(NAME psx_guest_cycle_scale_gate_test COMMAND psx_guest_cycle_scale_gate_test)

    # Segment misses in static game code (docs/SEGMENT_AWARE_CODE.md §5.5):
    # classification against the dispatch rows, the ring and the per-PC
    # summary the TCP command and the exit report read.
    add_executable(psx_segment_miss_test
        tests/test_psx_segment_miss.c
        src/psx_segment_miss.c
    )
    target_include_directories(psx_segment_miss_test PRIVATE include)
    add_test(NAME psx_segment_miss_test COMMAND psx_segment_miss_test)

    add_executable(psx_icache_fastpath_test
        tests/test_psx_icache_fastpath.c
        src/psx_icache.c
    )
    target_include_directories(psx_icache_fastpath_test PRIVATE include)
    # PSX_OVERLAY_DLL_BUILD is the seam psx_cycles.h already provides for a TU
    # that supplies its own psx_advance_cycles (overlay DLLs forward it through
    # a callback shim). Without it the header inlines the production definition
    # and this test's counting stub is a redefinition — the whole runtime test
    # suite stopped building at "redefinition of 'psx_advance_cycles'", which
    # also blocked every test registered after it.
    target_compile_definitions(psx_icache_fastpath_test PRIVATE
        PSX_ENABLE_BLOCK_CYCLES=1
        PSX_OVERLAY_DLL_BUILD=1)
    add_test(NAME psx_icache_fastpath_test COMMAND psx_icache_fastpath_test)

    add_executable(psx_icache_elision_guard_test
        tests/test_psx_icache_elision_guard.c src/psx_icache.c)
    target_include_directories(psx_icache_elision_guard_test PRIVATE include)
    target_compile_definitions(psx_icache_elision_guard_test PRIVATE
        PSX_ENABLE_BLOCK_CYCLES=1 PSX_OVERLAY_DLL_BUILD=1)
    add_test(NAME psx_icache_elision_guard_test COMMAND psx_icache_elision_guard_test)

    foreach(_ram_geometry IN ITEMS retail expanded)
        add_executable(psx_memory_geometry_${_ram_geometry}_test
            tests/test_psx_memory_geometry.c)
        target_include_directories(psx_memory_geometry_${_ram_geometry}_test
            PRIVATE include)
        if(_ram_geometry STREQUAL "expanded")
            target_compile_definitions(psx_memory_geometry_${_ram_geometry}_test
                PRIVATE PSX_MEMORY_GEOMETRY_TEST_EXPANDED=1)
        endif()
        add_test(NAME psx_memory_geometry_${_ram_geometry}_test
                 COMMAND psx_memory_geometry_${_ram_geometry}_test)
    endforeach()

    # Live 2/8 MiB geometry end to end through the REAL memory.c accessors,
    # dma.c channel execution and boot_state.c save/load (including the
    # refuse-before-mutation contract). Section GC, as for
    # mod_memory_snapshot_test, drops the hardware routing the test never
    # reaches; psx_ram_runtime_map_stubs.c doubles the rest.
    if(NOT MSVC)
        add_executable(psx_ram_runtime_map_test
            tests/test_psx_ram_runtime_map.c
            tests/psx_ram_runtime_map_stubs.c
            src/memory.c
            src/text_source_guard.c
            src/crc32.c
            src/dma.c
            src/gpu_timeline.c
            src/boot_state.c
            src/mod_snapshot.c
            src/psx_ram_geometry.c)
        target_include_directories(psx_ram_runtime_map_test PRIVATE include src)
        target_compile_options(psx_ram_runtime_map_test PRIVATE
            -O2 -flto -ffunction-sections -fdata-sections -Wno-lto-type-mismatch)
        target_link_options(psx_ram_runtime_map_test PRIVATE
            -flto -Wl,--gc-sections -Wno-lto-type-mismatch)
        target_link_libraries(psx_ram_runtime_map_test PRIVATE ZLIB::ZLIB)
        add_test(NAME psx_ram_runtime_map_test COMMAND psx_ram_runtime_map_test)

        # Cache-isolated (SR.IsC) CPU stores through the REAL memory.c store
        # paths and the REAL psx_icache.c tag model, against Beetle's
        # WriteMemory IsC branch: FlushCache invalidation, tag-test valid bits,
        # the D-cache scratchpad write, the BIU and DMA exclusions. Same link
        # doubles as psx_ram_runtime_map_test, minus the I-cache ones.
        add_executable(isc_store_test
            tests/test_isc_store.c
            tests/psx_ram_runtime_map_stubs.c
            src/memory.c
            src/text_source_guard.c
            src/crc32.c
            src/dma.c
            src/gpu_timeline.c
            src/boot_state.c
            src/mod_snapshot.c
            src/psx_icache.c
            src/psx_ram_geometry.c)
        target_include_directories(isc_store_test PRIVATE include src)
        target_compile_definitions(isc_store_test PRIVATE
            PSX_ENABLE_BLOCK_CYCLES=1 PSX_STUBS_REAL_ICACHE=1)
        target_compile_options(isc_store_test PRIVATE
            -O2 -flto -ffunction-sections -fdata-sections -Wno-lto-type-mismatch)
        target_link_options(isc_store_test PRIVATE -flto -Wno-lto-type-mismatch
            $<IF:$<PLATFORM_ID:Darwin>,-Wl$<COMMA>-dead_strip,-Wl$<COMMA>--gc-sections>)
        target_link_libraries(isc_store_test PRIVATE ZLIB::ZLIB)
        add_test(NAME isc_store_test COMMAND isc_store_test)

        # DMA and host stores drop the PGXP shadow of the words they touch
        # (an identical word is not proof of the same projection): the REAL
        # memory.c store paths against the REAL pgxp.cpp engine. Same link
        # doubles as isc_store_test, minus the PGXP one.
        add_executable(pgxp_untracked_store_test
            tests/test_pgxp_untracked_store.c
            tests/psx_ram_runtime_map_stubs.c
            src/memory.c
            src/text_source_guard.c
            src/crc32.c
            src/dma.c
            src/gpu_timeline.c
            src/boot_state.c
            src/mod_snapshot.c
            src/pgxp.cpp
            src/psx_ram_geometry.c)
        target_include_directories(pgxp_untracked_store_test PRIVATE include src)
        target_compile_definitions(pgxp_untracked_store_test PRIVATE
            PSX_STUBS_REAL_PGXP=1)
        target_compile_options(pgxp_untracked_store_test PRIVATE
            -O2 -flto -ffunction-sections -fdata-sections -Wno-lto-type-mismatch)
        target_link_options(pgxp_untracked_store_test PRIVATE -flto -Wno-lto-type-mismatch
            $<IF:$<PLATFORM_ID:Darwin>,-Wl$<COMMA>-dead_strip,-Wl$<COMMA>--gc-sections>)
        target_link_libraries(pgxp_untracked_store_test PRIVATE ZLIB::ZLIB)
        add_test(NAME pgxp_untracked_store_test COMMAND pgxp_untracked_store_test)
        add_executable(pgxp_write_owned_store_test
            tests/test_pgxp_untracked_store.c
            tests/psx_ram_runtime_map_stubs.c
            src/memory.c
            src/dma.c
            src/gpu_timeline.c
            src/boot_state.c
            src/mod_snapshot.c
            src/pgxp.cpp
            src/psx_icache.c
            src/psx_ram_geometry.c)
        target_include_directories(pgxp_write_owned_store_test PRIVATE include src)
        target_compile_definitions(pgxp_write_owned_store_test PRIVATE
            PSX_STUBS_REAL_PGXP=1 PSX_STUBS_REAL_ICACHE=1 PSX_PGXP_DEMAND_REGIONS=1)
        target_compile_options(pgxp_write_owned_store_test PRIVATE
            -O2 -flto -ffunction-sections -fdata-sections -Wno-lto-type-mismatch)
        target_link_options(pgxp_write_owned_store_test PRIVATE -flto -Wno-lto-type-mismatch
            $<IF:$<PLATFORM_ID:Darwin>,-Wl$<COMMA>-dead_strip,-Wl$<COMMA>--gc-sections>)
        target_link_libraries(pgxp_write_owned_store_test PRIVATE ZLIB::ZLIB)
        add_test(NAME pgxp_write_owned_store_test COMMAND pgxp_write_owned_store_test)
    endif()

    if(EXISTS "${RECOMP_UI_ROOT}/src/recomp_runtime_ui.h")
        add_executable(runtime_disc_menu_test
            tests/test_runtime_disc_menu.c src/psx_runtime_menu.c src/psx_disc_tray.c
            "${RECOMP_UI_ROOT}/src/common/recomp_runtime_ui.c"
            "${RECOMP_UI_ROOT}/src/common/launcher_theme_overrides.c")
        target_include_directories(runtime_disc_menu_test PRIVATE
            include "${RECOMP_UI_ROOT}/src")
        target_compile_definitions(runtime_disc_menu_test PRIVATE RECOMP_LAUNCHER=1)
        # Assertions are the test oracle even in a Release validation build.
        if(MSVC)
            target_compile_options(runtime_disc_menu_test PRIVATE /UNDEBUG)
        else()
            target_compile_options(runtime_disc_menu_test PRIVATE -UNDEBUG)
        endif()
        add_test(NAME runtime_disc_menu_test COMMAND runtime_disc_menu_test)

        add_executable(runtime_menu_settings_test
            tests/test_runtime_menu_settings.c src/psx_runtime_menu.c src/psx_disc_tray.c
            "${RECOMP_UI_ROOT}/src/common/recomp_runtime_ui.c"
            "${RECOMP_UI_ROOT}/src/common/launcher_theme_overrides.c")
        target_include_directories(runtime_menu_settings_test PRIVATE
            include "${RECOMP_UI_ROOT}/src")
        target_compile_definitions(runtime_menu_settings_test PRIVATE RECOMP_LAUNCHER=1)
        if(MSVC)
            target_compile_options(runtime_menu_settings_test PRIVATE /UNDEBUG)
        else()
            target_compile_options(runtime_menu_settings_test PRIVATE -UNDEBUG)
        endif()
        add_test(NAME runtime_menu_settings_test COMMAND runtime_menu_settings_test)
    endif()

    add_executable(host_keymap_test
        tests/test_host_keymap.c
        src/host_keymap.c)
    target_include_directories(host_keymap_test PRIVATE
        include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(host_keymap_test PRIVATE
        SDL_MAIN_HANDLED
        $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(host_keymap_test PRIVATE ${PSX_SDL_LIBRARIES})

    # One set of controller settings, applied before either launch path starts
    # SDL's gamepads.
    function(add_host_controller_hints_test target raw correlate env_raw)
        add_executable(${target} tests/test_host_controller_hints.c)
        target_include_directories(${target} PRIVATE include ${PSX_SDL_INCLUDE_DIRS})
        target_compile_definitions(${target} PRIVATE SDL_MAIN_HANDLED
            $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
        target_link_libraries(${target} PRIVATE ${PSX_SDL_LIBRARIES})

        # Pass the expected values independently of the feature definition.
        set(env ${CMAKE_COMMAND} -E env
            --unset=SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS --unset=SDL_JOYSTICK_HIDAPI
            --unset=SDL_JOYSTICK_HIDAPI_XBOX --unset=SDL_JOYSTICK_HIDAPI_STEAM)
        add_test(NAME ${target} COMMAND ${env}
            --unset=SDL_JOYSTICK_RAWINPUT --unset=SDL_JOYSTICK_RAWINPUT_CORRELATE_XINPUT
            $<TARGET_FILE:${target}> ${raw} ${correlate})
        add_test(NAME ${target}_env COMMAND ${env}
            SDL_JOYSTICK_RAWINPUT=${env_raw} SDL_JOYSTICK_RAWINPUT_CORRELATE_XINPUT=1
            $<TARGET_FILE:${target}> ${env_raw} 1)
    endfunction()
    add_host_controller_hints_test(host_controller_hints_test 0 "" 1)
    if(WIN32 AND PSX_SDL3)
        add_host_controller_hints_test(host_controller_hints_raw_test 1 0 0)
        target_compile_definitions(host_controller_hints_raw_test PRIVATE PSX_WINDOWS_RAW_MULTITAP=1)
    endif()
    if(Python3_Interpreter_FOUND)
        add_test(NAME host_controller_hints_order
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_controller_hints_order.py)
    endif()
    add_test(NAME host_keymap_test COMMAND host_keymap_test)

    add_executable(host_osd_wrap_test tests/test_host_osd_wrap.c)
    target_include_directories(host_osd_wrap_test PRIVATE include)
    add_test(NAME host_osd_wrap_test COMMAND host_osd_wrap_test)

    add_executable(host_osd_diagnostics_test
        tests/test_host_osd_diagnostics.c src/host_osd.c)
    target_include_directories(host_osd_diagnostics_test PRIVATE
        include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(host_osd_diagnostics_test PRIVATE
        SDL_MAIN_HANDLED RECOMP_LAUNCHER=1 PSX_SDL_NO_RENDER=1
        $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(host_osd_diagnostics_test PRIVATE ${PSX_SDL_LIBRARIES})
    add_test(NAME host_osd_diagnostics_test COMMAND host_osd_diagnostics_test)
    # The same messages without the launcher (PSX_HOST_OSD=ON).
    add_executable(host_osd_no_launcher_test
        tests/test_host_osd_diagnostics.c src/host_osd.c)
    target_include_directories(host_osd_no_launcher_test PRIVATE
        include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(host_osd_no_launcher_test PRIVATE
        SDL_MAIN_HANDLED PSX_HOST_OSD=1 PSX_SDL_NO_RENDER=1
        $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(host_osd_no_launcher_test PRIVATE ${PSX_SDL_LIBRARIES})
    add_test(NAME host_osd_no_launcher_test COMMAND host_osd_no_launcher_test)

    add_executable(keyboard_pad_chord_test
        tests/test_keyboard_pad_chord.c
        src/psx_keybinds.c src/host_keymap.c)
    target_include_directories(keyboard_pad_chord_test PRIVATE
        include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(keyboard_pad_chord_test PRIVATE
        SDL_MAIN_HANDLED
        $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(keyboard_pad_chord_test PRIVATE ${PSX_SDL_LIBRARIES})
    add_test(NAME keyboard_pad_chord_test COMMAND keyboard_pad_chord_test)

    add_executable(controller_binding_snapshot_test tests/test_controller_binding_snapshot.cpp)
    target_include_directories(controller_binding_snapshot_test PRIVATE include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(controller_binding_snapshot_test PRIVATE SDL_MAIN_HANDLED $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(controller_binding_snapshot_test PRIVATE ${PSX_SDL_LIBRARIES} recomp-input::core)
    add_test(NAME controller_binding_snapshot_test COMMAND controller_binding_snapshot_test)

    if(WIN32 AND PSX_SDL3)
        foreach(mode default raw)
            set(t controller_input_hints_${mode}_test)
            add_executable(${t} tests/test_controller_input_hints.cpp)
            target_include_directories(${t} PRIVATE include ${PSX_SDL_INCLUDE_DIRS})
            target_compile_definitions(${t} PRIVATE SDL_MAIN_HANDLED PSX_SDL3=1)
            if(mode STREQUAL "raw")
                target_compile_definitions(${t} PRIVATE PSX_WINDOWS_RAW_MULTITAP=1)
            endif()
            target_link_libraries(${t} PRIVATE ${PSX_SDL_LIBRARIES})
            add_test(NAME ${t} COMMAND ${CMAKE_COMMAND} -E env
                --unset=SDL_JOYSTICK_RAWINPUT --unset=SDL_JOYSTICK_RAWINPUT_CORRELATE_XINPUT
                $<TARGET_FILE:${t}>)
        endforeach()
    endif()

    add_executable(mouse_binding_suppression_test tests/test_mouse_binding_suppression.c)
    target_include_directories(mouse_binding_suppression_test PRIVATE include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(mouse_binding_suppression_test PRIVATE
        SDL_MAIN_HANDLED $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(mouse_binding_suppression_test PRIVATE ${PSX_SDL_LIBRARIES})
    add_test(NAME mouse_binding_suppression_test COMMAND mouse_binding_suppression_test)

    # Generic external replacement-pack core. The renderer integration is a
    # separate consumer; this target pins pack discovery, deterministic keying,
    # VRAM residency, portable tracking state, and bounded asynchronous decode.
    add_executable(hd_texture_pack_test
        tests/test_hd_texture_pack.cpp
        src/hd_texture_pack.cpp
        src/crc32.c)
    target_include_directories(hd_texture_pack_test PRIVATE include)
    find_package(Threads REQUIRED)
    target_link_libraries(hd_texture_pack_test PRIVATE psx_texture_preload Threads::Threads)
    add_test(NAME hd_texture_pack_test COMMAND hd_texture_pack_test)
    add_executable(hashed_texture_pack_test
        tests/test_hashed_texture_pack.cpp
        src/hashed_texture_pack.cpp)
    target_include_directories(hashed_texture_pack_test PRIVATE include)
    target_link_libraries(hashed_texture_pack_test PRIVATE psx_texture_preload Threads::Threads)
    target_link_libraries(hashed_texture_pack_test PRIVATE psx_texture_image_decode)
    add_test(NAME hashed_texture_pack_test COMMAND hashed_texture_pack_test)
    # Exercise real discovery/decode (including its Unicode directory) with
    # char8_t enabled, as in newer default consumer compiler dialects (#823).
    add_executable(hashed_texture_pack_cpp20_test
        tests/test_hashed_texture_pack.cpp
        src/hashed_texture_pack.cpp)
    target_include_directories(hashed_texture_pack_cpp20_test PRIVATE include)
    set_target_properties(hashed_texture_pack_cpp20_test PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    target_link_libraries(hashed_texture_pack_cpp20_test PRIVATE
        Threads::Threads psx_texture_image_decode psx_texture_preload)
    add_test(NAME hashed_texture_pack_cpp20_test COMMAND hashed_texture_pack_cpp20_test)
    add_executable(texture_preload_test
        tests/test_texture_preload.cpp
        src/hd_texture_pack.cpp
        src/hashed_texture_pack.cpp
        src/crc32.c)
    target_link_libraries(texture_preload_test PRIVATE
        psx_texture_preload psx_texture_image_decode Threads::Threads)
    add_test(NAME texture_preload_test COMMAND texture_preload_test)
    add_executable(texture_image_decode_test tests/test_texture_image_decode.cpp)
    target_link_libraries(texture_image_decode_test PRIVATE psx_texture_image_decode)
    add_test(NAME texture_image_decode_test COMMAND texture_image_decode_test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/texture_images")

    # Standalone serial-pad protocol tests use explicit SIO/device stubs; they
    # cover both DualShock rumble and JogCon wire/state behavior.
    add_executable(sio_digital_command_test
        tests/test_sio_digital_command.c
        src/sio.c)
    target_include_directories(sio_digital_command_test PRIVATE include)
    add_test(NAME sio_digital_command_test COMMAND sio_digital_command_test)
    add_executable(sio_digital_command_multitap_test
        tests/test_sio_digital_command.c
        src/sio.c)
    target_include_directories(sio_digital_command_multitap_test PRIVATE include)
    target_compile_definitions(sio_digital_command_multitap_test PRIVATE
        PSX_MAX_PLAYERS=5)
    add_test(NAME sio_digital_command_multitap_test
             COMMAND sio_digital_command_multitap_test)
    add_executable(sio_digital_command_dual_multitap_test
        tests/test_sio_digital_command.c
        src/sio.c)
    target_include_directories(sio_digital_command_dual_multitap_test PRIVATE include)
    target_compile_definitions(sio_digital_command_dual_multitap_test PRIVATE
        PSX_MAX_PLAYERS=8)
    add_test(NAME sio_digital_command_dual_multitap_test
             COMMAND sio_digital_command_dual_multitap_test)
    foreach(players 1 2 5)
        add_executable(sio_port_swap_${players}p_test
            tests/test_sio_port_swap.c
            src/sio.c)
        target_include_directories(sio_port_swap_${players}p_test PRIVATE include)
        target_compile_definitions(sio_port_swap_${players}p_test PRIVATE
            PSX_MAX_PLAYERS=${players})
        add_test(NAME sio_port_swap_${players}p_test
                 COMMAND sio_port_swap_${players}p_test)
    endforeach()
    add_executable(sio_dualshock_rumble_test
        tests/test_sio_dualshock_rumble.c
        src/sio.c)
    target_include_directories(sio_dualshock_rumble_test PRIVATE include)
    add_test(NAME sio_dualshock_rumble_test COMMAND sio_dualshock_rumble_test)
    add_executable(sio_jogcon_protocol_test
        tests/test_sio_jogcon_protocol.c
        src/sio.c)
    target_include_directories(sio_jogcon_protocol_test PRIVATE include)
    add_test(NAME sio_jogcon_protocol_test COMMAND sio_jogcon_protocol_test)
    add_executable(guncon_keybinds_test tests/test_guncon_keybinds.c src/psx_keybinds.c)
    target_include_directories(guncon_keybinds_test PRIVATE include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(guncon_keybinds_test PRIVATE SDL_MAIN_HANDLED $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(guncon_keybinds_test PRIVATE ${PSX_SDL_LIBRARIES})
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/guncon-keybinds-scratch")
    add_test(NAME guncon_keybinds_test COMMAND guncon_keybinds_test "${CMAKE_CURRENT_BINARY_DIR}/guncon-keybinds-scratch")
    if(Python3_Interpreter_FOUND AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        add_test(NAME native_mouse_host_test COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_mouse_host.py
            --cc ${CMAKE_C_COMPILER} --cxx ${CMAKE_CXX_COMPILER})
        add_test(NAME native_guncon_host_test COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_guncon_host.py
            --cc ${CMAKE_C_COMPILER} --cxx ${CMAKE_CXX_COMPILER})
    endif()
    # [video] integer_scaling: the picture in whole steps.
    add_executable(integer_fit_test tests/test_integer_fit.c)
    target_include_directories(integer_fit_test PRIVATE include)
    add_test(NAME integer_fit_test COMMAND integer_fit_test)
    add_executable(guncon_map_test tests/test_guncon_map.c)
    target_include_directories(guncon_map_test PRIVATE include)
    if(NOT MSVC)
        target_link_libraries(guncon_map_test PRIVATE m)
    endif()
    add_test(NAME guncon_map_test COMMAND guncon_map_test)
    foreach(players 2 5)
        add_executable(sio_guncon_p${players}_test tests/test_sio_guncon.c src/sio.c)
        target_include_directories(sio_guncon_p${players}_test PRIVATE include)
        target_compile_definitions(sio_guncon_p${players}_test PRIVATE PSX_MAX_PLAYERS=${players})
        add_test(NAME sio_guncon_p${players}_test COMMAND sio_guncon_p${players}_test)
        add_executable(sio_mouse_p${players}_test tests/test_sio_mouse.c src/sio.c)
        target_include_directories(sio_mouse_p${players}_test PRIVATE include)
        target_compile_definitions(sio_mouse_p${players}_test PRIVATE PSX_MAX_PLAYERS=${players})
        add_test(NAME sio_mouse_p${players}_test COMMAND sio_mouse_p${players}_test)
    endforeach()
    add_executable(sio_negcon_protocol_test
        tests/test_sio_negcon_protocol.c
        src/sio.c)
    target_include_directories(sio_negcon_protocol_test PRIVATE include)
    add_test(NAME sio_negcon_protocol_test COMMAND sio_negcon_protocol_test)
    add_executable(sio_negcon_protocol_multitap_test
        tests/test_sio_negcon_protocol.c
        src/sio.c)
    target_include_directories(sio_negcon_protocol_multitap_test PRIVATE include)
    target_compile_definitions(sio_negcon_protocol_multitap_test PRIVATE
        PSX_MAX_PLAYERS=5)
    add_test(NAME sio_negcon_protocol_multitap_test
             COMMAND sio_negcon_protocol_multitap_test)
    # The shared PsxNetPad -> SIO apply and normalization, over the real SIO.
    add_executable(psx_pad_apply_test
        tests/test_psx_pad_apply.c
        src/psx_pad_apply.c
        src/psx_net_pad.c
        src/sio.c)
    target_include_directories(psx_pad_apply_test PRIVATE include)
    add_test(NAME psx_pad_apply_test COMMAND psx_pad_apply_test)

    # Title-supplied host rumble (psx_mod_set_host_rumble) merge and expiry.
    add_executable(host_rumble_test tests/test_host_rumble.c)
    target_include_directories(host_rumble_test PRIVATE include)
    target_link_libraries(host_rumble_test PRIVATE recomp-input::core)
    add_test(NAME host_rumble_test COMMAND host_rumble_test)
    # JogCon motor byte -> host wheel haptics ([controller] jogcon_force_feedback).
    add_executable(jogcon_ffb_test tests/test_jogcon_ffb.c)
    target_include_directories(jogcon_ffb_test PRIVATE include)
    add_test(NAME jogcon_ffb_test COMMAND jogcon_ffb_test)
    # The SDL haptic backend against an SDL3 virtual wheel (no virtual haptic
    # device exists in SDL; see the test). Skips (77) on SDL2.
    add_executable(jogcon_ffb_sdl_test tests/test_jogcon_ffb_sdl.cpp
                   src/psx_jogcon_ffb_sdl.cpp)
    target_include_directories(jogcon_ffb_sdl_test PRIVATE include)
    target_link_libraries(jogcon_ffb_sdl_test PRIVATE ${PSX_SDL_LIBRARIES})
    target_compile_definitions(jogcon_ffb_sdl_test PRIVATE
        $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    add_test(NAME jogcon_ffb_sdl_test COMMAND jogcon_ffb_sdl_test)
    set_tests_properties(jogcon_ffb_sdl_test PROPERTIES SKIP_RETURN_CODE 77)

    add_executable(controller_type_test tests/test_controller_type.cpp)
    target_include_directories(controller_type_test PRIVATE include)
    add_test(NAME controller_type_test COMMAND controller_type_test)
    add_executable(psx_stick_test tests/test_psx_stick.cpp src/psx_stick.c)
    target_include_directories(psx_stick_test PRIVATE include)
    add_test(NAME psx_stick_test COMMAND psx_stick_test)

    add_executable(openxr_input_test tests/test_openxr_input.c src/psx_openxr.c)
    target_include_directories(openxr_input_test PRIVATE include)
    if(NOT MSVC)
        target_link_libraries(openxr_input_test PRIVATE m)
    endif()
    add_test(NAME openxr_input_test COMMAND openxr_input_test)

    add_executable(openxr_override_release_test
        tests/test_openxr_override_release.c src/psx_openxr.c)
    target_include_directories(openxr_override_release_test PRIVATE include)
    target_compile_definitions(openxr_override_release_test PRIVATE
        PSX_NO_DEBUG_TOOLS=1)
    if(NOT MSVC)
        target_link_libraries(openxr_override_release_test PRIVATE m)
    endif()
    add_test(NAME openxr_override_release_test
             COMMAND openxr_override_release_test)

    add_executable(vr_pose_math_test tests/test_vr_pose_math.c src/vr_pose_math.c)
    target_include_directories(vr_pose_math_test PRIVATE include)
    if(NOT MSVC)
        target_link_libraries(vr_pose_math_test PRIVATE m)
    endif()
    add_test(NAME vr_pose_math_test COMMAND vr_pose_math_test)

    add_executable(vr_geometry_math_test
        tests/test_vr_geometry_math.c
        src/vr_geometry_math.c)
    target_include_directories(vr_geometry_math_test PRIVATE include)
    if(NOT MSVC)
        target_link_libraries(vr_geometry_math_test PRIVATE m)
    endif()
    add_test(NAME vr_geometry_math_test COMMAND vr_geometry_math_test)

    add_executable(projection_scale_config_test
        tests/test_projection_scale_config.cpp src/projection_scale_config.cpp)
    target_include_directories(projection_scale_config_test PRIVATE
        include ../recompiler/lib/toml11)
    add_test(NAME projection_scale_config_test COMMAND projection_scale_config_test)

    add_executable(mod_controller_source_test tests/test_mod_controller_source.c src/mod_controller_source.c)
    target_include_directories(mod_controller_source_test PRIVATE include)
    add_test(NAME mod_controller_source_test COMMAND mod_controller_source_test)

    add_executable(mod_pad_transform_test
        tests/test_mod_pad_transform.c src/mod_pad_transform.c)
    target_include_directories(mod_pad_transform_test PRIVATE include)
    add_test(NAME mod_pad_transform_test COMMAND mod_pad_transform_test)
    add_executable(psx_hotkey_pad_test tests/test_psx_hotkey_pad.c)
    target_include_directories(psx_hotkey_pad_test PRIVATE include)
    add_test(NAME psx_hotkey_pad_test COMMAND psx_hotkey_pad_test)
    add_executable(psx_stick_fold_test tests/test_psx_stick_fold.c)
    target_include_directories(psx_stick_fold_test PRIVATE include)
    add_test(NAME psx_stick_fold_test COMMAND psx_stick_fold_test)
    add_executable(psx_trigger_values_test tests/test_psx_trigger_values.c)
    target_include_directories(psx_trigger_values_test PRIVATE include)
    add_test(NAME psx_trigger_values_test COMMAND psx_trigger_values_test)
    add_executable(pad_external_input_test
        tests/test_pad_external_input.c src/pad_external_input.c)
    target_include_directories(pad_external_input_test PRIVATE include src)
    add_test(NAME pad_external_input_test COMMAND pad_external_input_test)
    add_executable(host_overlay_test tests/test_host_overlay.c src/host_overlay.c)
    target_include_directories(host_overlay_test PRIVATE include src)
    find_package(Threads REQUIRED)
    target_link_libraries(host_overlay_test PRIVATE Threads::Threads)
    if(WIN32)
        target_link_libraries(host_overlay_test PRIVATE shell32)
    endif()
    add_test(NAME host_overlay_test COMMAND host_overlay_test)
    add_executable(psx_menu_host_test tests/test_psx_menu_host.c src/psx_menu_host.c)
    target_include_directories(psx_menu_host_test PRIVATE include src)
    add_test(NAME psx_menu_host_test COMMAND psx_menu_host_test)

    add_executable(gte_register_access_test
        tests/test_gte_register_access.cpp
        src/gte.cpp
        src/pgxp.cpp
        src/psx_ram_geometry.c
    )
    target_include_directories(gte_register_access_test PRIVATE include)
    target_compile_definitions(gte_register_access_test PRIVATE
        PSX_NO_DEBUG_TOOLS=1
        PSX_GTE_REGISTER_TEST=1
        PSX_ENABLE_BLOCK_CYCLES=1)
    add_test(NAME gte_register_access_test COMMAND gte_register_access_test)
    # Same ABI/result corpus for the native operation entry and the reference.
    add_executable(gte_hle_contract_test
        tests/test_gte_register_access.cpp src/gte.cpp src/pgxp.cpp src/psx_ram_geometry.c)
    target_include_directories(gte_hle_contract_test PRIVATE include)
    target_compile_definitions(gte_hle_contract_test PRIVATE
        PSX_NO_DEBUG_TOOLS=1 PSX_GTE_REGISTER_TEST=1 PSX_ENABLE_BLOCK_CYCLES=1)
    psxrecomp_execution_profile(gte_hle_contract_test PROFILE ENHANCED)
    add_test(NAME gte_hle_contract_test COMMAND gte_hle_contract_test)

    # PGXP value-propagation engine (docs/ENHANCEMENTS.md G1.2/G1.3): shadow
    # load/store/COP2 roundtrips, half-word semantics, validate-on-read
    # (foreign overwrite + DMA-overwrite rejection), MOVE/repack arithmetic,
    # suppression bracket, invalidate-all, and GetPreciseVertex safeguards
    # (truncation agreement + tolerance clamp). White-box: includes src/pgxp.cpp
    # and stubs the gte.cpp fallback-cache extern.
    add_executable(pgxp_test tests/test_pgxp.cpp src/pgxp.cpp
        src/psx_ram_geometry.c)
    target_include_directories(pgxp_test PRIVATE include)
    add_test(NAME pgxp_test COMMAND pgxp_test)
    target_compile_definitions(pgxp_test PRIVATE PSX_PGXP=1)


    add_executable(pgxp_word_shadow_test tests/test_pgxp_word_shadow.cpp
        src/pgxp.cpp src/psx_ram_geometry.c)
    target_include_directories(pgxp_word_shadow_test PRIVATE include)
    add_test(NAME pgxp_word_shadow_test COMMAND pgxp_word_shadow_test)

    add_executable(pgxp_demand_receipts_test tests/test_pgxp_word_shadow.cpp
        src/pgxp.cpp src/psx_ram_geometry.c)
    target_include_directories(pgxp_demand_receipts_test PRIVATE include)
    target_compile_definitions(pgxp_demand_receipts_test PRIVATE PSX_PGXP_DEMAND_REGIONS=1)
    add_test(NAME pgxp_demand_receipts_test COMMAND pgxp_demand_receipts_test)

    # PGXP at session start (docs/ENHANCEMENTS.md G1.11): the session arming
    # main.cpp runs (src/pgxp_session.cpp) with the player's PGXP settings, a
    # title mod's request (pgxp_mod_request), netplay, the env overrides and
    # [video] pgxp_mod_only.
    # Run the same session fixture in both real compilation flavors.
    foreach(_pgxp_session_test IN ITEMS pgxp_session_test pgxp_session_hooks_test)
        add_executable(${_pgxp_session_test} tests/test_pgxp_session.cpp
            src/mod_immediate.c src/func_override.c
            src/host_overlay.c src/host_span_ring.c
            src/pgxp_session.cpp src/pgxp.cpp
            src/psx_ram_geometry.c
            src/mod_runtime.cpp src/mod_function_replacements.c
            src/mod_packages.cpp
            src/mod_media.cpp
            src/disc_path.cpp
            src/cue_sheet.cpp
            src/iso_reader.cpp
            src/crc32.c
            src/psx_sha256.c)
        target_include_directories(${_pgxp_session_test} PRIVATE
            include
            ../recompiler/include
            ../recompiler/lib/toml11)
        target_link_libraries(${_pgxp_session_test} PRIVATE chdr-static)
        target_sources(${_pgxp_session_test} PRIVATE src/mod_netplay.c)
        psxrecomp_sha256_file(${_pgxp_session_test})
        if(WIN32)
            if(MSVC)
                target_link_options(${_pgxp_session_test} PRIVATE /STACK:16777216)
            else()
                target_link_options(${_pgxp_session_test} PRIVATE -Wl,--stack,16777216)
            endif()
        endif()
        add_test(NAME ${_pgxp_session_test} COMMAND ${_pgxp_session_test})
        if(_pgxp_session_test STREQUAL "pgxp_session_hooks_test")
            target_compile_definitions(${_pgxp_session_test} PRIVATE PSX_PGXP=1)
        endif()
    endforeach()

    foreach(_pgxp_isolated_test
            gte_register_access_test gte_hle_contract_test pgxp_test pgxp_session_test pgxp_session_hooks_test)
        target_sources(${_pgxp_isolated_test} PRIVATE tests/pgxp_test_mod_memory.cpp)
    endforeach()

    add_executable(psx_instr_cost_test tests/test_psx_instr_cost.cpp)
    target_include_directories(psx_instr_cost_test PRIVATE include)
    add_test(NAME psx_instr_cost_test COMMAND psx_instr_cost_test)

    add_executable(ws_aspect_cone_math_test
        tests/test_ws_aspect_cone_math.c
        src/ws_aspect_cone_math.c)
    target_include_directories(ws_aspect_cone_math_test PRIVATE include)
    if(NOT MSVC)
        target_link_libraries(ws_aspect_cone_math_test PRIVATE m)
    endif()
    add_test(NAME ws_aspect_cone_math_test COMMAND ws_aspect_cone_math_test)

    add_executable(ws_ui_group_test
        tests/test_ws_ui_group.c
        src/ws_ui_group.c)
    target_include_directories(ws_ui_group_test PRIVATE include)
    add_test(NAME ws_ui_group_test COMMAND ws_ui_group_test)

    add_executable(ws_prepass_guard_test
        tests/test_ws_prepass_guard.c)
    target_include_directories(ws_prepass_guard_test PRIVATE include)
    add_test(NAME ws_prepass_guard_test COMMAND ws_prepass_guard_test)

    add_executable(ws_hud_anchor_test
        tests/test_ws_hud_anchor.c)
    target_include_directories(ws_hud_anchor_test PRIVATE include)
    add_test(NAME ws_hud_anchor_test COMMAND ws_hud_anchor_test)

    add_executable(ws_gte_sxy_test
        tests/test_ws_gte_sxy.c)
    target_include_directories(ws_gte_sxy_test PRIVATE include)
    add_test(NAME ws_gte_sxy_test COMMAND ws_gte_sxy_test)

    add_executable(gpu_textured_dot_nw_shift_exec_test
        tests/test_gpu_textured_dot_nw_shift_exec.c
        src/psx_video_timing.c
        src/gpu_timeline.c)
    target_include_directories(gpu_textured_dot_nw_shift_exec_test PRIVATE
        include
        src)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(gpu_textured_dot_nw_shift_exec_test PRIVATE
            -ffunction-sections -fdata-sections)
        # Apple ld has no --gc-sections; -dead_strip is its equivalent (as
        # for isc_store_test above), so the test links and runs on macOS.
        target_link_options(gpu_textured_dot_nw_shift_exec_test PRIVATE
            $<IF:$<PLATFORM_ID:Darwin>,-Wl$<COMMA>-dead_strip,-Wl$<COMMA>--gc-sections>)
    endif()
    add_test(NAME gpu_textured_dot_nw_shift_exec_test
             COMMAND gpu_textured_dot_nw_shift_exec_test)

    # Gouraud vertex colours reach the software rasterizer with 8-bit channels.
    add_executable(gpu_gouraud_colour_exec_test
        tests/test_gpu_gouraud_colour_exec.c
        src/gpu_sw_renderer.c
        src/psx_video_timing.c
        src/gpu_timeline.c)
    target_include_directories(gpu_gouraud_colour_exec_test PRIVATE
        include
        src)
    if(UNIX)
        target_link_libraries(gpu_gouraud_colour_exec_test PRIVATE m)
    endif()
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(gpu_gouraud_colour_exec_test PRIVATE
            -ffunction-sections -fdata-sections)
        target_link_options(gpu_gouraud_colour_exec_test PRIVATE
            $<IF:$<PLATFORM_ID:Darwin>,-Wl$<COMMA>-dead_strip,-Wl$<COMMA>--gc-sections>)
    endif()
    add_test(NAME gpu_gouraud_colour_exec_test
             COMMAND gpu_gouraud_colour_exec_test)

    # The renderer has all drawing settings of the GPU after a state load.
    add_executable(gpu_load_draw_settings_exec_test
        tests/test_gpu_load_draw_settings_exec.c
        src/psx_video_timing.c
        src/gpu_timeline.c)
    target_include_directories(gpu_load_draw_settings_exec_test PRIVATE
        include
        src)
    if(UNIX)
        target_link_libraries(gpu_load_draw_settings_exec_test PRIVATE m)
    endif()
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(gpu_load_draw_settings_exec_test PRIVATE
            -ffunction-sections -fdata-sections)
        target_link_options(gpu_load_draw_settings_exec_test PRIVATE
            $<IF:$<PLATFORM_ID:Darwin>,-Wl$<COMMA>-dead_strip,-Wl$<COMMA>--gc-sections>)
    endif()
    add_test(NAME gpu_load_draw_settings_exec_test
             COMMAND gpu_load_draw_settings_exec_test)

    # auto_ui_squash corrects untextured HUD fills with their textured frames.
    add_executable(ws_auto_ui_untextured_exec_test
        tests/test_ws_auto_ui_untextured_exec.c
        src/ws_ui_group.c
        src/psx_video_timing.c
        src/gpu_timeline.c)
    target_include_directories(ws_auto_ui_untextured_exec_test PRIVATE
        include
        src)
    if(UNIX)
        target_link_libraries(ws_auto_ui_untextured_exec_test PRIVATE m)
    endif()
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(ws_auto_ui_untextured_exec_test PRIVATE
            -ffunction-sections -fdata-sections)
        target_link_options(ws_auto_ui_untextured_exec_test PRIVATE
            -Wl,--gc-sections)
    endif()
    add_test(NAME ws_auto_ui_untextured_exec_test
             COMMAND ws_auto_ui_untextured_exec_test)

    add_executable(gpu_native_ui_submission_test
        tests/test_gpu_native_ui_submission.c
        src/ws_ui_group.c src/psx_video_timing.c src/gpu_timeline.c)
    target_include_directories(gpu_native_ui_submission_test PRIVATE include src)
    if(UNIX)
        target_link_libraries(gpu_native_ui_submission_test PRIVATE m)
    endif()
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(gpu_native_ui_submission_test PRIVATE -ffunction-sections -fdata-sections)
        target_link_options(gpu_native_ui_submission_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME gpu_native_ui_submission_test COMMAND gpu_native_ui_submission_test)

    add_executable(ws_shared_split_ui_exec_test
        tests/test_ws_shared_split_ui_exec.c
        src/ws_ui_group.c
        src/psx_video_timing.c
        src/gpu_timeline.c)
    target_include_directories(ws_shared_split_ui_exec_test PRIVATE include src)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(ws_shared_split_ui_exec_test PRIVATE
            -ffunction-sections -fdata-sections)
        target_link_options(ws_shared_split_ui_exec_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME ws_shared_split_ui_exec_test COMMAND ws_shared_split_ui_exec_test)

    add_executable(ws_local_view_margin_test
        tests/test_ws_local_view_margin.c
        src/ws_ui_group.c
        src/psx_video_timing.c
        src/gpu_timeline.c)
    target_include_directories(ws_local_view_margin_test PRIVATE include src)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(ws_local_view_margin_test PRIVATE
            -ffunction-sections -fdata-sections)
        target_link_options(ws_local_view_margin_test PRIVATE
            $<IF:$<PLATFORM_ID:Darwin>,-Wl$<COMMA>-dead_strip,-Wl$<COMMA>--gc-sections>)
    endif()
    add_test(NAME ws_local_view_margin_test COMMAND ws_local_view_margin_test)

    add_executable(ws_cull_margin_width_test
        tests/test_ws_cull_margin_width.c
        src/psx_video_timing.c
        src/gpu_timeline.c)
    target_include_directories(ws_cull_margin_width_test PRIVATE include src)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(ws_cull_margin_width_test PRIVATE
            -ffunction-sections -fdata-sections)
        target_link_options(ws_cull_margin_width_test PRIVATE
            $<IF:$<PLATFORM_ID:Darwin>,-Wl$<COMMA>-dead_strip,-Wl$<COMMA>--gc-sections>)
    endif()
    add_test(NAME ws_cull_margin_width_test COMMAND ws_cull_margin_width_test)

    # Depth24 GP1(07h) present hold (#636): hold count, upload span and the
    # staged frame agree across windowed/headless/deferred presents, rollback
    # replay and disk loads; stale trailing FMV pixels never reach a frame.
    add_executable(depth24_present_hold_exec_test
        tests/test_depth24_present_hold_exec.c
        src/psx_video_timing.c
        src/gpu_timeline.c)
    target_include_directories(depth24_present_hold_exec_test PRIVATE include src)
    if(MINGW)
        target_compile_options(depth24_present_hold_exec_test PRIVATE -flto)
        target_link_options(depth24_present_hold_exec_test PRIVATE -flto)
    endif()
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(depth24_present_hold_exec_test PRIVATE
            -ffunction-sections -fdata-sections)
        target_link_options(depth24_present_hold_exec_test PRIVATE
            $<IF:$<PLATFORM_ID:Darwin>,-Wl$<COMMA>-dead_strip,-Wl$<COMMA>--gc-sections>)
    endif()
    add_test(NAME depth24_present_hold_exec_test COMMAND depth24_present_hold_exec_test)

    # Depth24 row record: rows not uploaded since the switch to 24-bit present
    # black while MDEC is active; stills, depth changes and save-state
    # loads behave as documented in the test header.
    add_executable(depth24_row_policy_test
        tests/test_depth24_row_policy.c
        src/psx_video_timing.c
        src/gpu_timeline.c)
    target_include_directories(depth24_row_policy_test PRIVATE include src)
    if(MINGW)
        target_compile_options(depth24_row_policy_test PRIVATE -flto)
        target_link_options(depth24_row_policy_test PRIVATE -flto)
    endif()
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(depth24_row_policy_test PRIVATE
            -ffunction-sections -fdata-sections)
        target_link_options(depth24_row_policy_test PRIVATE
            $<IF:$<PLATFORM_ID:Darwin>,-Wl$<COMMA>-dead_strip,-Wl$<COMMA>--gc-sections>)
    endif()
    add_test(NAME depth24_row_policy_test COMMAND depth24_row_policy_test)

    add_executable(ws_view_anchor_test tests/test_ws_view_anchor.c)
    add_executable(ws_view_anchor_gpu_test tests/test_ws_view_anchor_gpu.c
        src/psx_video_timing.c
        src/gpu_timeline.c)
    add_executable(native_wide_projection_test tests/test_native_wide_projection.c
        src/psx_video_timing.c
        src/gpu_timeline.c)
    add_executable(gpu_render_pass_provenance_test tests/test_gpu_render_pass_provenance.c
        src/ws_ui_group.c
        src/psx_video_timing.c
        src/gpu_timeline.c)
    foreach(_anchor_test ws_view_anchor ws_view_anchor_gpu native_wide_projection
                         gpu_render_pass_provenance)
        target_include_directories(${_anchor_test}_test PRIVATE include src)
        if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(${_anchor_test}_test PRIVATE -ffunction-sections -fdata-sections)
            if(NOT APPLE)
                target_link_options(${_anchor_test}_test PRIVATE -Wl,--gc-sections)
            endif()
        endif()
        if(NOT WIN32)
            target_link_libraries(${_anchor_test}_test PRIVATE m)
        endif()
    endforeach()
    add_test(NAME ws_view_anchor_test COMMAND ws_view_anchor_test)
    add_test(NAME ws_view_anchor_gpu_test COMMAND ws_view_anchor_gpu_test)
    add_test(NAME native_wide_projection_test COMMAND native_wide_projection_test)
    add_test(NAME gpu_render_pass_provenance_test COMMAND gpu_render_pass_provenance_test)

    add_executable(ws_repeat_rect_test tests/test_ws_repeat_rect.c)
    target_include_directories(ws_repeat_rect_test PRIVATE include)
    add_test(NAME ws_repeat_rect_test COMMAND ws_repeat_rect_test)
    add_executable(ws_feedback_rect_test tests/test_ws_feedback_rect.c)
    target_include_directories(ws_feedback_rect_test PRIVATE include)
    add_test(NAME ws_feedback_rect_test COMMAND ws_feedback_rect_test)
    add_executable(ws_screen_mask_test tests/test_ws_screen_mask.c)
    target_include_directories(ws_screen_mask_test PRIVATE include)
    if(UNIX)
        target_link_libraries(ws_screen_mask_test PRIVATE m)
    endif()
    add_test(NAME ws_screen_mask_test COMMAND ws_screen_mask_test)
    add_executable(ws_reveal_edge_test tests/test_ws_reveal_edge.c)
    target_include_directories(ws_reveal_edge_test PRIVATE include)
    add_test(NAME ws_reveal_edge_test COMMAND ws_reveal_edge_test)
    # Native-wide side-shutter geometry (pure integer maths).
    add_executable(ws_shutter_test tests/test_ws_shutter.c)
    target_include_directories(ws_shutter_test PRIVATE include)
    add_test(NAME ws_shutter_test COMMAND ws_shutter_test)
    # Reveal-edge quads through the real GP0 flat/textured quad handlers.
    add_executable(ws_reveal_edge_exec_test
        tests/test_ws_reveal_edge_exec.c
        src/psx_video_timing.c
        src/gpu_timeline.c)
    target_include_directories(ws_reveal_edge_exec_test PRIVATE include src)
    if(UNIX)
        target_link_libraries(ws_reveal_edge_exec_test PRIVATE m)
    endif()
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(ws_reveal_edge_exec_test PRIVATE
            -ffunction-sections -fdata-sections)
        target_link_options(ws_reveal_edge_exec_test PRIVATE
            $<IF:$<PLATFORM_ID:Darwin>,-Wl$<COMMA>-dead_strip,-Wl$<COMMA>--gc-sections>)
    endif()
    add_test(NAME ws_reveal_edge_exec_test COMMAND ws_reveal_edge_exec_test)

    add_executable(mod_gpu_dma_aperture_test
        tests/test_mod_gpu_dma_aperture.c
        src/psx_ram_geometry.c)
    target_include_directories(mod_gpu_dma_aperture_test PRIVATE include)
    add_test(NAME mod_gpu_dma_aperture_test
             COMMAND mod_gpu_dma_aperture_test)

    # The real-handler fixture relies on LTO pruning its unused syscall paths.
    # Enable only the toolchain on which that link contract is verified; keep
    # the coverage gap visible in CTest for every other compiler/platform.
    if(WIN32 AND MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 8
       AND CMAKE_C_COMPILER_ID STREQUAL "GNU"
       AND CMAKE_C_COMPILER_VERSION VERSION_EQUAL "16.1.0")
        add_executable(exit_critical_section_test
            tests/test_exit_critical_section.c src/traps.c)
        target_include_directories(exit_critical_section_test PRIVATE include)
        target_compile_definitions(exit_critical_section_test PRIVATE PSX_NO_DEBUG_TOOLS=1)
        target_compile_options(exit_critical_section_test PRIVATE -O3 -flto -ffunction-sections)
        target_link_options(exit_critical_section_test PRIVATE -flto -Wl,--gc-sections)
        add_test(NAME exit_critical_section_test COMMAND exit_critical_section_test)
        add_executable(critical_tcb_state_test tests/test_critical_tcb_state.c)
        target_include_directories(critical_tcb_state_test PRIVATE include)
        target_compile_definitions(critical_tcb_state_test PRIVATE PSX_NO_DEBUG_TOOLS=1)
        target_compile_options(critical_tcb_state_test PRIVATE
            -O3 -flto=1 -fwhole-program -ffunction-sections -fdata-sections)
        target_link_options(critical_tcb_state_test PRIVATE -flto=1 -Wl,--gc-sections)
        add_test(NAME critical_tcb_state_test COMMAND critical_tcb_state_test)
    else()
        add_test(NAME exit_critical_section_test
            COMMAND "${CMAKE_COMMAND}" -E echo
                "SKIP: real-handler LTO fixture is verified only on Windows x64 MinGW GCC 16.1.0; current compiler is ${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION}")
        set_tests_properties(exit_critical_section_test PROPERTIES
            SKIP_REGULAR_EXPRESSION "^SKIP:")
        add_test(NAME critical_tcb_state_test
            COMMAND "${CMAKE_COMMAND}" -E echo
                "SKIP: real-handler LTO fixture is verified only on Windows x64 MinGW GCC 16.1.0; current compiler is ${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION}")
        set_tests_properties(critical_tcb_state_test PROPERTIES
            SKIP_REGULAR_EXPRESSION "^SKIP:")
    endif()

    # #636 / PR #660: restore-vs-live IRQ delivery at the restore edge, over
    # the real scheduler (traps.c) and IRQ delivery (interrupts.c). Compiled
    # game, BIOS ROM, CPS continuation and interpreted resumes; no pending
    # IRQ; I_MASK/SR gating; same-edge dedup; null-PC recovery.
    add_executable(same_thread_rfe_k0_test
        tests/test_same_thread_rfe_k0.c
        tests/restore_edge_irq_stubs.c
        src/traps.c
        src/interrupts.c)
    target_include_directories(same_thread_rfe_k0_test PRIVATE include src)
    foreach(_rfe_mode RANGE 0 3)
        add_test(NAME same_thread_rfe_k0_mode${_rfe_mode}
            COMMAND same_thread_rfe_k0_test ${_rfe_mode})
        set_tests_properties(same_thread_rfe_k0_mode${_rfe_mode} PROPERTIES
            ENVIRONMENT "PSX_SAME_THREAD_RESTORE=${_rfe_mode}" TIMEOUT 0)
    endforeach()
    add_executable(restore_edge_irq_replay_test
        tests/test_restore_edge_irq_replay.c
        tests/restore_edge_irq_stubs.c
        src/traps.c
        src/interrupts.c)
    target_include_directories(restore_edge_irq_replay_test PRIVATE include src)
    add_test(NAME restore_edge_irq_replay_test COMMAND restore_edge_irq_replay_test)
    set_tests_properties(restore_edge_irq_replay_test PROPERTIES TIMEOUT 0)

    add_executable(dma_gpu_linked_list_timing_test
        tests/test_dma_gpu_linked_list_timing.c
        src/dma_gpu_ll.c)
    target_include_directories(dma_gpu_linked_list_timing_test PRIVATE include)
    add_test(NAME dma_gpu_linked_list_timing_test
             COMMAND dma_gpu_linked_list_timing_test)

    # Clean-room SPU DSP fidelity (issue #103): SPU IRQ on every RAM access
    # class, reverb (write gating + work-area wrap + CD-only path), noise
    # generator, volume sweeps / direct decode, capture buffers, and
    # savestate coverage of all the new state. Includes src/spu.c directly
    # (white-box) and stubs its externs.
    # src/crc32.c is linked rather than stubbed: spu.c's capture/shadow paths
    # feed real CRCs that this test checks, so a zero-returning stub would make
    # those assertions vacuous. (This target did not link at all before —
    # crc32_update was undefined on origin/master too.)
    add_executable(spu_fidelity_test tests/test_spu_fidelity.c src/crc32.c)
    target_include_directories(spu_fidelity_test PRIVATE include)
    add_test(NAME spu_fidelity_test COMMAND spu_fidelity_test)
    add_executable(spu_irq_enable_test tests/test_spu_irq_enable.c src/crc32.c)
    target_include_directories(spu_irq_enable_test PRIVATE include)
    add_test(NAME spu_irq_enable_test COMMAND spu_irq_enable_test)
    add_executable(spu_signed_nibble_test tests/test_spu_signed_nibble.c src/crc32.c)
    target_include_directories(spu_signed_nibble_test PRIVATE include)
    add_test(NAME spu_signed_nibble_test COMMAND spu_signed_nibble_test)

    add_executable(overlay_capture_retry_test
        tests/test_overlay_capture_retry.cpp
        src/overlay_capture.c
        src/host_span_ring.c
        src/psx_ram_geometry.c
        src/turbo_loads_gate.c)
    target_include_directories(overlay_capture_retry_test PRIVATE
        include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(overlay_capture_retry_test PRIVATE
        SDL_MAIN_HANDLED PSX_OVERLAY_CAPTURE_TEST=1
        $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(overlay_capture_retry_test PRIVATE ${PSX_SDL_LIBRARIES})
    add_test(NAME overlay_capture_retry_test COMMAND overlay_capture_retry_test)

    # Capture also starts in a session that boots into a save state and reads no disc.
    add_executable(overlay_capture_no_dma_test
        tests/test_overlay_capture_no_dma.cpp
        src/overlay_capture.c
        src/host_span_ring.c
        src/psx_ram_geometry.c
        src/turbo_loads_gate.c)
    target_include_directories(overlay_capture_no_dma_test PRIVATE
        include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(overlay_capture_no_dma_test PRIVATE
        SDL_MAIN_HANDLED PSX_OVERLAY_CAPTURE_TEST=1
        $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(overlay_capture_no_dma_test PRIVATE ${PSX_SDL_LIBRARIES})
    add_test(NAME overlay_capture_no_dma_test COMMAND overlay_capture_no_dma_test)

    # The queue of outgoing snapshots (a 2 MiB RAM copy each) stops at its cap,
    # also when the store cannot be written, and the store holds the same files
    # with the cap as without it. Unbounded, a cold start grew by many GB.
    add_executable(overlay_capture_queue_bound_test
        tests/test_overlay_capture_queue_bound.cpp
        src/overlay_capture.c
        src/host_span_ring.c
        src/psx_ram_geometry.c
        src/turbo_loads_gate.c)
    target_include_directories(overlay_capture_queue_bound_test PRIVATE
        include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(overlay_capture_queue_bound_test PRIVATE
        SDL_MAIN_HANDLED PSX_OVERLAY_CAPTURE_TEST=1
        $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(overlay_capture_queue_bound_test PRIVATE ${PSX_SDL_LIBRARIES})
    add_test(NAME overlay_capture_queue_bound_test COMMAND overlay_capture_queue_bound_test)

    # While a replay records or plays, the DMA snapshots do not replace the
    # capture file the compiler reads (MDK compiled other bytes on playback
    # than in the recording, and the playback stopped).
    add_executable(overlay_capture_replay_latest_test
        tests/test_overlay_capture_replay_latest.cpp
        src/overlay_capture.c
        src/host_span_ring.c
        src/psx_ram_geometry.c
        src/turbo_loads_gate.c)
    target_include_directories(overlay_capture_replay_latest_test PRIVATE
        include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(overlay_capture_replay_latest_test PRIVATE
        SDL_MAIN_HANDLED PSX_OVERLAY_CAPTURE_TEST=1
        $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(overlay_capture_replay_latest_test PRIVATE ${PSX_SDL_LIBRARIES})
    add_test(NAME overlay_capture_replay_latest_test COMMAND overlay_capture_replay_latest_test)

    # At a playback boundary held for a unit, a compiler request the provider
    # refused is retried and counts as work left; a frame-counted retry never
    # came there, and the playback stopped with the unit unmade.
    add_executable(overlay_capture_replay_retry_test
        tests/test_overlay_capture_replay_retry.cpp
        src/overlay_capture.c
        src/host_span_ring.c
        src/psx_ram_geometry.c
        src/turbo_loads_gate.c)
    target_include_directories(overlay_capture_replay_retry_test PRIVATE
        include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(overlay_capture_replay_retry_test PRIVATE
        SDL_MAIN_HANDLED PSX_OVERLAY_CAPTURE_TEST=1
        $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(overlay_capture_replay_retry_test PRIVATE ${PSX_SDL_LIBRARIES})
    add_test(NAME overlay_capture_replay_retry_test COMMAND overlay_capture_replay_retry_test)

    # The durable capture history (overlay_capture_history = true) keeps one
    # whole record per snapshot, with unique sequence numbers in line order,
    # while the emulation thread, the queue's writer and the periodic
    # capture's writer commit at the same time.
    add_executable(overlay_capture_history_test
        tests/test_overlay_capture_history.cpp
        src/overlay_capture.c
        src/host_span_ring.c
        src/psx_ram_geometry.c
        src/turbo_loads_gate.c)
    target_include_directories(overlay_capture_history_test PRIVATE
        include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(overlay_capture_history_test PRIVATE
        SDL_MAIN_HANDLED PSX_OVERLAY_CAPTURE_TEST=1
        $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(overlay_capture_history_test PRIVATE ${PSX_SDL_LIBRARIES})
    add_test(NAME overlay_capture_history_test COMMAND overlay_capture_history_test)

    # PC evidence stays inside the dirty-page run: nothing recorded in the
    # trailing delay-slot guard word (bead beads-eio.3.190).
    add_executable(overlay_capture_guard_word_test
        tests/test_overlay_capture_guard_word.cpp
        src/host_span_ring.c
        src/overlay_capture.c
        src/turbo_loads_gate.c)
    target_include_directories(overlay_capture_guard_word_test PRIVATE
        include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(overlay_capture_guard_word_test PRIVATE
        SDL_MAIN_HANDLED $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(overlay_capture_guard_word_test PRIVATE
        ${PSX_SDL_LIBRARIES})
    add_test(NAME overlay_capture_guard_word_test
             COMMAND overlay_capture_guard_word_test)

    # A periodic capture may fire between the first and last page of a CD
    # read: the read's pages carry no evidence from before it, and code run on
    # a landed page is named. No capture fires while a turbo load runs vblanks
    # faster than real time.
    add_executable(overlay_capture_mid_dma_test
        tests/test_overlay_capture_mid_dma.cpp
        src/overlay_capture.c
        src/host_span_ring.c
        src/psx_ram_geometry.c
        src/turbo_loads_gate.c)
    target_include_directories(overlay_capture_mid_dma_test PRIVATE
        include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(overlay_capture_mid_dma_test PRIVATE
        SDL_MAIN_HANDLED PSX_OVERLAY_CAPTURE_TEST=1
        $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(overlay_capture_mid_dma_test PRIVATE ${PSX_SDL_LIBRARIES})
    add_test(NAME overlay_capture_mid_dma_test COMMAND overlay_capture_mid_dma_test)

    add_executable(overlay_path_canon_test
        tests/test_overlay_path_canon.c
        src/overlay_path_canon.c)
    target_include_directories(overlay_path_canon_test PRIVATE include)
    add_test(NAME overlay_path_canon_test COMMAND overlay_path_canon_test)

    # The kernel-bless verifier must accept a body whose DECLARED patch range
    # the guest has overwritten (Psy-Q's install stubs land inside compiled
    # kernel bodies) and still reject one changed anywhere else. Before this,
    # the whole-body memcmp failed forever on the first install and the BIOS
    # exception handler interpreted for the life of the process.
    add_executable(kernel_patch_ranges_test
        tests/test_kernel_patch_ranges.c
        src/kernel_patch_ranges.c)
    target_include_directories(kernel_patch_ranges_test PRIVATE include)
    add_test(NAME kernel_patch_ranges_test COMMAND kernel_patch_ranges_test)

    # Kernel bless: the verify state of each row follows RAM writes only.
    # Marking a range executable writes no RAM and must not reset the table;
    # the generated BIOS dispatch does it on every RAM-alias dispatch of an
    # exception-handler key. Drives the real memory.c bless code.
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        add_executable(kernel_bless_state_test tests/test_kernel_bless_state.c
            src/kernel_patch_ranges.c src/psx_ram_geometry.c)
        target_include_directories(kernel_bless_state_test PRIVATE include)
        target_compile_options(kernel_bless_state_test PRIVATE
            -O2 -UNDEBUG -flto -fwhole-program -ffunction-sections -fdata-sections)
        target_link_options(kernel_bless_state_test PRIVATE -flto -Wl,--gc-sections)
        add_test(NAME kernel_bless_state_test COMMAND kernel_bless_state_test)
        add_test(NAME kernel_bless_overflow_test
            COMMAND kernel_bless_state_test overflow)
        set_tests_properties(kernel_bless_overflow_test PROPERTIES
            PASS_REGULAR_EXPRESSION "kernel_bless_state: PASS overflow")
        add_test(NAME kernel_bless_paranoid_test
            COMMAND kernel_bless_state_test paranoid)
        set_tests_properties(kernel_bless_paranoid_test PROPERTIES
            PASS_REGULAR_EXPRESSION "kernel_bless_state: PASS paranoid")
    endif()

    # Two programs of one multi-program set share the memory cards, so the
    # second one to start is refused while the first runs.
    add_executable(program_set_lock_test
        tests/test_program_set_lock.c
        src/program_set_lock.c)
    target_include_directories(program_set_lock_test PRIVATE include)
    add_test(NAME program_set_lock_test COMMAND program_set_lock_test)

    # The player-facing "skip the BIOS" flag must resolve to the same boot
    # behaviour on retail SCPH-1001 and on the bundled OpenBIOS, whose
    # kernel-call HLE is (correctly) refused for want of a DeliverEvent anchor.
    add_executable(bios_hle_plan_test
        tests/test_bios_hle_plan.c
        src/bios_hle_plan.c)
    target_include_directories(bios_hle_plan_test PRIVATE include)
    add_test(NAME bios_hle_plan_test COMMAND bios_hle_plan_test)

    # Every func_override failure mode is silent at runtime: a registration
    # that is never consulted, a package override that survives clear-mods
    # (a netplay divergence), a residency guard that corrupts instead of
    # declining. Drives the real g_psx_func_override_hook pointer.
    add_executable(func_override_test
        tests/test_func_override.c
        src/func_override.c)
    target_include_directories(func_override_test PRIVATE include)
    add_test(NAME func_override_test COMMAND func_override_test)

    # A cue, conventional raw image, or Steam .car image is a valid pick; each
    # must mount the same disc and identify off the same data track.
    add_executable(sbi_setup_test tests/test_sbi_setup.cpp src/psx_sha256.c)
    target_include_directories(sbi_setup_test PRIVATE include)
    add_test(NAME sbi_setup_test COMMAND sbi_setup_test ${CMAKE_CURRENT_BINARY_DIR}/sbi-setup-fixture)

    add_executable(disc_path_resolve_test
        tests/test_disc_path_resolve.cpp
        src/disc_path.cpp
        src/cue_sheet.cpp
        src/iso_reader.cpp)
    target_include_directories(disc_path_resolve_test PRIVATE include ${PSXRECOMP_ROOT}/recompiler/include)
    target_link_libraries(disc_path_resolve_test PRIVATE chdr-static)
    add_test(NAME disc_path_resolve_test COMMAND disc_path_resolve_test)

    add_executable(regional_selection_test tests/test_regional_selection.cpp)
    target_compile_features(regional_selection_test PRIVATE cxx_std_17)
    target_include_directories(regional_selection_test PRIVATE include
        ${PSXRECOMP_ROOT}/recompiler/lib/toml11)
    add_test(NAME regional_selection_test COMMAND regional_selection_test
        ${CMAKE_CURRENT_BINARY_DIR}/regional-selection-fixture)

    # Both BIOS filename conventions (bare vs region-qualified) resolve, in
    # both directions, so a config and a dump folder may disagree.
    add_executable(bios_rom_alias_test tests/test_bios_rom_alias.cpp)
    target_include_directories(bios_rom_alias_test PRIVATE
        ${PSXRECOMP_ROOT}/recompiler/include)
    add_test(NAME bios_rom_alias_test COMMAND bios_rom_alias_test)

    # The game window opens at a normal size, not maximised.
    add_executable(window_size_test tests/test_window_size.cpp)
    target_include_directories(window_size_test PRIVATE include)
    add_test(NAME window_size_test COMMAND window_size_test)
    add_executable(fullscreen_toggle_test tests/test_fullscreen_toggle.cpp)
    target_include_directories(fullscreen_toggle_test PRIVATE include ${PSX_SDL_INCLUDE_DIRS})
    target_compile_definitions(fullscreen_toggle_test PRIVATE
        SDL_MAIN_HANDLED $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
    target_link_libraries(fullscreen_toggle_test PRIVATE ${PSX_SDL_LIBRARIES})
    add_test(NAME fullscreen_toggle_test COMMAND fullscreen_toggle_test)
    option(PSX_WINDOW_FULLSCREEN_TEST "Run fullscreen transitions on a real desktop" OFF)
    if(PSX_WINDOW_FULLSCREEN_TEST)
        add_executable(window_fullscreen_test tests/test_window_fullscreen.cpp)
        target_include_directories(window_fullscreen_test PRIVATE include)
        target_compile_definitions(window_fullscreen_test PRIVATE
            SDL_MAIN_HANDLED=1 $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>)
        target_link_libraries(window_fullscreen_test PRIVATE ${PSX_SDL_LIBRARIES})
        add_test(NAME window_fullscreen_test COMMAND window_fullscreen_test)
        set_tests_properties(window_fullscreen_test PROPERTIES LABELS "window;hardware" TIMEOUT 0)
    endif()

    # Multi-file cue TOC mapping (data track + CD-DA in separate bins).
    add_executable(iso_reader_cdda_test
        tests/test_iso_reader_cdda.cpp
        src/iso_reader.cpp
        src/cue_sheet.cpp)
    target_include_directories(iso_reader_cdda_test PRIVATE include ${PSXRECOMP_ROOT}/recompiler/include)
    target_link_libraries(iso_reader_cdda_test PRIVATE chdr-static)
    add_test(NAME iso_reader_cdda_test COMMAND iso_reader_cdda_test)

    # Cue PREGAP/POSTGAP (gaps the dump does not store) shift the disc layout.
    add_executable(iso_reader_pregap_test
        tests/test_iso_reader_pregap.cpp
        src/iso_reader.cpp
        src/cue_sheet.cpp)
    target_include_directories(iso_reader_pregap_test PRIVATE include ${PSXRECOMP_ROOT}/recompiler/include)
    target_link_libraries(iso_reader_pregap_test PRIVATE chdr-static)
    add_test(NAME iso_reader_pregap_test COMMAND iso_reader_pregap_test)

    # Raw vs cooked geometry comes from the cue TRACK mode / sector-0 sync,
    # never from file length.
    add_executable(iso_reader_geometry_test
        tests/test_iso_reader_geometry.cpp
        src/iso_reader.cpp
        src/cue_sheet.cpp)
    target_include_directories(iso_reader_geometry_test PRIVATE include ${PSXRECOMP_ROOT}/recompiler/include)
    target_link_libraries(iso_reader_geometry_test PRIVATE chdr-static)
    add_test(NAME iso_reader_geometry_test COMMAND iso_reader_geometry_test)

    add_executable(iso_reader_sbi_test
        tests/test_iso_reader_sbi.cpp
        src/iso_reader.cpp
        src/cue_sheet.cpp)
    target_include_directories(iso_reader_sbi_test PRIVATE include ${PSXRECOMP_ROOT}/recompiler/include)
    target_link_libraries(iso_reader_sbi_test PRIVATE chdr-static)
    add_test(NAME iso_reader_sbi_test COMMAND iso_reader_sbi_test)

    # The boot executable is read from where SYSTEM.CNF says it is,
    # also in a subdirectory of the disc. The text image guard has no reference
    # image without it, and then no statically compiled game function runs.
    add_executable(disc_boot_image_test
        tests/test_disc_boot_image.cpp
        src/disc_boot_image.cpp
        src/iso_reader.cpp
        src/cue_sheet.cpp)
    target_include_directories(disc_boot_image_test PRIVATE include ${PSXRECOMP_ROOT}/recompiler/include)
    target_link_libraries(disc_boot_image_test PRIVATE recomp-image-core::core)
    add_test(NAME disc_boot_image_test COMMAND disc_boot_image_test
        ${CMAKE_CURRENT_BINARY_DIR})

    add_executable(mod_packages_test
        tests/test_mod_packages.cpp
        src/mod_packages.cpp
        src/mod_media.cpp src/iso_reader.cpp src/cue_sheet.cpp
        src/crc32.c
        src/psx_sha256.c)
    target_include_directories(mod_packages_test PRIVATE
        include
        ../recompiler/include
        ../recompiler/lib/toml11)
    target_link_libraries(mod_packages_test PRIVATE chdr-static)
    add_test(NAME mod_packages_test COMMAND mod_packages_test)
    add_executable(mod_command_startup_test tests/test_mod_command_startup.cpp)
    target_include_directories(mod_command_startup_test PRIVATE include)
    add_test(NAME mod_command_startup_test COMMAND mod_command_startup_test)
    add_executable(mod_binding_options_test
        tests/test_mod_binding_options.cpp src/mod_packages.cpp src/mod_media.cpp
        src/iso_reader.cpp src/cue_sheet.cpp src/crc32.c src/psx_sha256.c)
    target_include_directories(mod_binding_options_test PRIVATE
        include ../recompiler/include ../recompiler/lib/toml11)
    target_link_libraries(mod_binding_options_test PRIVATE chdr-static)
    add_test(NAME mod_binding_options_test COMMAND mod_binding_options_test)

    add_executable(builtin_mod_manifests_test
        tests/test_builtin_mod_manifests.cpp
        src/mod_packages.cpp
        src/mod_media.cpp src/iso_reader.cpp src/cue_sheet.cpp
        src/crc32.c
        src/psx_sha256.c)
    target_include_directories(builtin_mod_manifests_test PRIVATE
        include
        ../recompiler/include
        ../recompiler/lib/toml11)
    target_link_libraries(builtin_mod_manifests_test PRIVATE chdr-static)
    add_test(NAME builtin_mod_manifests_test
             COMMAND builtin_mod_manifests_test
                     "${CMAKE_CURRENT_SOURCE_DIR}/../mods/builtin/packages")

    add_executable(mod_media_test
        tests/test_mod_media.cpp src/mod_media.cpp src/iso_reader.cpp
        src/cue_sheet.cpp src/psx_sha256.c)
    target_include_directories(mod_media_test PRIVATE include ../recompiler/include)
    target_link_libraries(mod_media_test PRIVATE chdr-static)
    add_test(NAME mod_media_test COMMAND mod_media_test)

    add_executable(text_xlate_fix_only_test
        tests/test_text_xlate_fix_only.cpp
        src/text_xlate.cpp
        src/psx_ram_geometry.c)
    target_include_directories(text_xlate_fix_only_test PRIVATE
        include
        ../recompiler/lib/toml11)
    add_test(NAME text_xlate_fix_only_test COMMAND text_xlate_fix_only_test)
    # Translation patches write RAM directly; they must report it to the
    # kernel-bless table.
    add_executable(text_xlate_kernel_bless_test
        tests/test_text_xlate_kernel_bless.cpp
        src/text_xlate.cpp
        src/psx_ram_geometry.c)
    target_include_directories(text_xlate_kernel_bless_test PRIVATE
        include
        ../recompiler/lib/toml11)
    add_test(NAME text_xlate_kernel_bless_test COMMAND text_xlate_kernel_bless_test)
    add_executable(native_text_test tests/test_native_text.cpp
        src/native_text.cpp third_party/json11/json11.cpp)
    target_include_directories(native_text_test PRIVATE include)
    add_test(NAME native_text_test COMMAND native_text_test)

    add_executable(netplay_peer_frontier_test tests/test_netplay_peer_frontier.c)
    target_include_directories(netplay_peer_frontier_test PRIVATE include)
    add_test(NAME netplay_peer_frontier_test COMMAND netplay_peer_frontier_test)

    add_executable(netplay_content_gate_test tests/test_netplay_content_gate.c)
    target_include_directories(netplay_content_gate_test PRIVATE include)
    add_test(NAME netplay_content_gate_test COMMAND netplay_content_gate_test)

    add_executable(mod_runtime_test
        src/replay_recording_policy.c
        src/mod_immediate.c
        src/host_overlay.c
        tests/test_mod_runtime.cpp
        src/func_override.c
        src/iso_reader_c.cpp
        src/host_span_ring.c
        src/mod_runtime.cpp src/mod_function_replacements.c
        src/mod_netplay.c
        src/mod_packages.cpp
        src/mod_media.cpp
        src/disc_path.cpp
        src/cue_sheet.cpp
        src/iso_reader.cpp
        src/crc32.c
        src/psx_sha256.c)
    target_include_directories(mod_runtime_test PRIVATE
        include
        ../recompiler/include
        ../recompiler/lib/toml11)
    if(PSX_RECOMP_UI AND EXISTS "${RECOMP_UI_ROOT}/src/recomp_launcher.h")
        target_compile_definitions(mod_runtime_test PRIVATE RECOMP_LAUNCHER=1)
        target_include_directories(mod_runtime_test PRIVATE "${RECOMP_UI_ROOT}/src")
    endif()
    # __FILE__ is mapped to a relative path (PsxSourcePaths.cmake).
    # Set on the source: mod_runtime_cache_test compiles it too.
    set_source_files_properties(tests/test_mod_runtime.cpp PROPERTIES
        COMPILE_DEFINITIONS "PSX_TEST_FRAMEWORK_ROOT=\"${PSXRECOMP_ROOT}\"")
    target_link_libraries(mod_runtime_test PRIVATE chdr-static)
    psxrecomp_sha256_file(mod_runtime_test)
    # Match the runtime's stack allowance for the remaining disc/mod helpers.
    if(WIN32)
        if(MSVC)
            target_link_options(mod_runtime_test PRIVATE /STACK:16777216)
        else()
            target_link_options(mod_runtime_test PRIVATE -Wl,--stack,16777216)
        endif()
    endif()
    add_test(NAME mod_runtime_test COMMAND mod_runtime_test)
    add_test(NAME mod_commands_test COMMAND mod_runtime_test --commands-only)
    add_test(NAME mod_netplay_missing_plugin_test COMMAND mod_runtime_test --missing-profile)
    add_test(NAME mod_netplay_missing_renderer_test COMMAND mod_runtime_test --missing-renderer)
    add_test(NAME mod_netplay_profile_options_test COMMAND mod_runtime_test --profile-options)
    add_test(NAME mod_netplay_option_renderer_missing_test COMMAND mod_runtime_test --option-renderer-missing)
    add_test(NAME mod_native_loader_bridge_test COMMAND mod_runtime_test --native-loading)
    # Every mode shares fixed temp-directory fixtures (test_mod_runtime.cpp).
    set_tests_properties(mod_runtime_test mod_commands_test mod_netplay_missing_plugin_test
        mod_netplay_missing_renderer_test mod_netplay_profile_options_test
        mod_netplay_option_renderer_missing_test mod_native_loader_bridge_test
        PROPERTIES RESOURCE_LOCK psxrecomp_mod_runtime_temp)

    add_executable(neversoft_helpers_test tests/test_neversoft_helpers.cpp)
    target_include_directories(neversoft_helpers_test PRIVATE include)
    target_compile_features(neversoft_helpers_test PRIVATE cxx_std_17)
    add_test(NAME neversoft_helpers_test COMMAND neversoft_helpers_test)

    add_executable(aligned_archive_test tests/test_aligned_archive.cpp)
    target_include_directories(aligned_archive_test PRIVATE include)
    target_compile_features(aligned_archive_test PRIVATE cxx_std_17)
    add_test(NAME aligned_archive_test COMMAND aligned_archive_test)

    add_executable(resident_sector_test tests/test_resident_sector.cpp)
    target_include_directories(resident_sector_test PRIVATE include)
    target_compile_features(resident_sector_test PRIVATE cxx_std_17)
    add_test(NAME resident_sector_test COMMAND resident_sector_test)
    add_executable(netplay_view_mods_test
        tests/test_netplay_view_mods.cpp
        src/mod_immediate.c src/func_override.c src/host_overlay.c
        src/iso_reader_c.cpp
        src/host_span_ring.c
        src/mod_runtime.cpp src/mod_function_replacements.c
        src/mod_netplay.c
        src/mod_packages.cpp
        src/mod_media.cpp
        src/disc_path.cpp
        src/cue_sheet.cpp
        src/iso_reader.cpp
        src/crc32.c
        src/psx_sha256.c
        src/sio.c)
    target_include_directories(netplay_view_mods_test PRIVATE
        include
        ../recompiler/include
        ../recompiler/lib/toml11)
    target_link_libraries(netplay_view_mods_test PRIVATE chdr-static sio_test_stubs)
    psxrecomp_sha256_file(netplay_view_mods_test)
    if(WIN32)
        if(MSVC)
            target_link_options(netplay_view_mods_test PRIVATE /STACK:16777216)
        else()
            target_link_options(netplay_view_mods_test PRIVATE -Wl,--stack,16777216)
        endif()
    endif()
    add_test(NAME netplay_view_mods_test COMMAND netplay_view_mods_test)

    # Optional Visual Remix adapter (cmake/psx_visual_remix.cmake,
    # docs/VISUAL_REMIX.md). Each test compiles the adapter against one core.
    if(PSX_ENABLE_VISUAL_REMIX)
        find_package(Threads REQUIRED)
        function(psx_visual_remix_test target source core)
            add_executable(${target} tests/${source} src/psx_remix.c src/psx_remix_depth.c
                src/psx_remix_worker.c ${ARGN})
            target_include_directories(${target} PRIVATE include)
            target_compile_features(${target} PRIVATE cxx_std_17)
            target_compile_definitions(${target} PRIVATE PSX_ENABLE_VISUAL_REMIX=1
                "RRMX_TEST_EXAMPLES_DIR=\"${PSX_REMIX_API_ROOT}/examples\"")
            target_link_libraries(${target} PRIVATE ${core} Threads::Threads)
        endfunction()
        # The capture test brings its own recording core.
        psx_visual_remix_test(visual_remix_capture_test test_visual_remix_capture.cpp
            recomp-remix-api::headers)
        add_test(NAME visual_remix_capture_test COMMAND visual_remix_capture_test)
        psx_visual_remix_test(visual_remix_depth_test test_visual_remix_depth.cpp
            recomp-remix-api::headers)
        add_test(NAME visual_remix_depth_test COMMAND visual_remix_depth_test)
        psx_visual_remix_test(visual_remix_beside_test test_visual_remix_beside.cpp
            recomp-remix-api::headers)
        add_test(NAME visual_remix_beside_test COMMAND visual_remix_beside_test)
        psx_visual_remix_test(visual_remix_stub_test test_visual_remix_adapter.cpp
            recomp-remix-api::stub)
        target_compile_definitions(visual_remix_stub_test PRIVATE RRMX_TEST_CORE=0
            "RRMX_TEST_CORE_NAME=\"stub\"")
        add_test(NAME visual_remix_stub_test COMMAND visual_remix_stub_test)
        psx_visual_remix_test(visual_remix_sample_test test_visual_remix_adapter.cpp
            recomp-remix-api::sample_core)
        target_compile_definitions(visual_remix_sample_test PRIVATE RRMX_TEST_CORE=1
            "RRMX_TEST_CORE_NAME=\"sample\"")
        add_test(NAME visual_remix_sample_test COMMAND visual_remix_sample_test)
        if(RECOMP_REMIX_CORE_DIR)
            psx_visual_remix_test(visual_remix_core_test test_visual_remix_adapter.cpp
                recomp-remix-core::core)
            target_compile_definitions(visual_remix_core_test PRIVATE RRMX_TEST_CORE=2
                "RRMX_TEST_CORE_NAME=\"core\"")
            add_test(NAME visual_remix_core_test COMMAND visual_remix_core_test)
        endif()
        # End to end through the real mod runtime: package on disk, the
        # player's switch, commit, activation. The second build has no
        # adapter and must refuse the same enabled package.
        set(_remix_mod_runtime
            src/mod_immediate.c src/func_override.c src/host_overlay.c
            src/iso_reader_c.cpp src/host_span_ring.c
            src/mod_runtime.cpp src/mod_function_replacements.c
            src/mod_netplay.c src/mod_packages.cpp src/mod_media.cpp
            src/disc_path.cpp src/cue_sheet.cpp src/iso_reader.cpp
            src/crc32.c src/psx_sha256.c)
        psx_visual_remix_test(visual_remix_mods_test test_visual_remix_mods.cpp
            recomp-remix-api::sample_core
            src/mod_builtin_visual_remix.c ${_remix_mod_runtime})
        add_executable(visual_remix_mods_absent_test tests/test_visual_remix_mods.cpp
            ${_remix_mod_runtime})
        target_compile_definitions(visual_remix_mods_absent_test PRIVATE
            PSX_REMIX_TEST_ABSENT=1
            "RRMX_TEST_EXAMPLES_DIR=\"${PSX_REMIX_API_ROOT}/examples\"")
        foreach(_remix_test visual_remix_mods_test visual_remix_mods_absent_test)
            target_include_directories(${_remix_test} PRIVATE
                include ../recompiler/include ../recompiler/lib/toml11)
            target_link_libraries(${_remix_test} PRIVATE chdr-static)
            psxrecomp_sha256_file(${_remix_test})
            if(WIN32)
                if(MSVC)
                    target_link_options(${_remix_test} PRIVATE /STACK:16777216)
                else()
                    target_link_options(${_remix_test} PRIVATE -Wl,--stack,16777216)
                endif()
            endif()
            add_test(NAME ${_remix_test} COMMAND ${_remix_test})
        endforeach()
    endif()
    get_target_property(mod_runtime_sources mod_runtime_test SOURCES)
    add_executable(mod_runtime_cache_test ${mod_runtime_sources})
    target_include_directories(mod_runtime_cache_test PRIVATE
        include ../recompiler/include ../recompiler/lib/toml11)
    target_compile_definitions(mod_runtime_cache_test PRIVATE
        PSX_LAUNCHER_MOD_COMMIT_WORKER_SAFE=1)
    target_link_libraries(mod_runtime_cache_test PRIVATE chdr-static)
    psxrecomp_sha256_file(mod_runtime_cache_test)
    if(WIN32)
        if(MSVC)
            target_link_options(mod_runtime_cache_test PRIVATE /STACK:16777216)
        else()
            target_link_options(mod_runtime_cache_test PRIVATE -Wl,--stack,16777216)
        endif()
    endif()
    add_test(NAME mod_runtime_cache_test COMMAND mod_runtime_cache_test)
    set_tests_properties(mod_runtime_cache_test PROPERTIES RESOURCE_LOCK psxrecomp_mod_runtime_temp)

    add_executable(mod_resident_test
        tests/test_mod_resident.cpp
        src/mod_immediate.c
        src/host_overlay.c
        src/func_override.c
        src/mod_resident.cpp
        src/mod_runtime.cpp src/mod_function_replacements.c
        src/mod_netplay.c
        src/mod_packages.cpp
        src/mod_media.cpp
        src/disc_path.cpp
        src/cue_sheet.cpp
        src/iso_reader.cpp
        src/crc32.c
        src/psx_sha256.c)
    target_include_directories(mod_resident_test PRIVATE
        include
        ../recompiler/include
        ../recompiler/lib/toml11)
    target_link_libraries(mod_resident_test PRIVATE chdr-static)
    psxrecomp_sha256_file(mod_resident_test)
    if(WIN32)
        if(MSVC)
            target_link_options(mod_resident_test PRIVATE /STACK:16777216)
        else()
            target_link_options(mod_resident_test PRIVATE -Wl,--stack,16777216)
        endif()
    endif()
    add_test(NAME mod_resident_test COMMAND mod_resident_test)
    # Run the existing real ISO/effective-mod integration against owned blobs.
    target_compile_definitions(mod_resident_test PRIVATE PSX_NATIVE_RESIDENT_PREPARATION=1)
    foreach(_resident_mode 0 1)
        add_executable(resident_preparation_${_resident_mode}_test
            tests/test_resident_preparation.cpp src/psx_sha256.c src/psx_ram_geometry.c)
        target_include_directories(resident_preparation_${_resident_mode}_test PRIVATE include)
        target_compile_features(resident_preparation_${_resident_mode}_test PRIVATE cxx_std_17)
        target_link_libraries(resident_preparation_${_resident_mode}_test PRIVATE recomp-image-core::core)
        target_compile_definitions(resident_preparation_${_resident_mode}_test PRIVATE
            PSX_NATIVE_RESIDENT_PREPARATION=${_resident_mode} PSX_DISABLE_NATIVE_SHA256=1)
    endforeach()
    if(Python3_Interpreter_FOUND)
        add_test(NAME resident_preparation_whole_job COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_resident_preparation.py"
            --reference $<TARGET_FILE:resident_preparation_0_test>
            --native $<TARGET_FILE:resident_preparation_1_test>)
        set_tests_properties(resident_preparation_whole_job PROPERTIES RUN_SERIAL TRUE)
        if(PSX_PROFILE_TEST_NINJA)
            add_test(NAME resident_preparation_policy COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_resident_preparation_policy.py"
                --cmake "${CMAKE_COMMAND}" --cc "${CMAKE_C_COMPILER}"
                --ninja "${PSX_PROFILE_TEST_NINJA}")
            set_tests_properties(resident_preparation_policy PROPERTIES RUN_SERIAL TRUE)
        endif()
    endif()

    add_executable(mod_disc_read_session_test tests/test_mod_disc_read_session.cpp
        src/iso_reader.cpp src/cue_sheet.cpp)
    target_include_directories(mod_disc_read_session_test PRIVATE include ../recompiler/include)
    target_compile_features(mod_disc_read_session_test PRIVATE cxx_std_17)
    target_link_libraries(mod_disc_read_session_test PRIVATE chdr-static)
    add_test(NAME mod_disc_read_session_test COMMAND mod_disc_read_session_test
        "${CMAKE_CURRENT_BINARY_DIR}/disc-read-session-fixture")

    if(WIN32)
        add_executable(autocompile_child_env_test tests/test_autocompile_child_env.c)
        target_include_directories(autocompile_child_env_test PRIVATE src)
        add_test(NAME autocompile_child_env_test COMMAND autocompile_child_env_test)

        add_executable(autocompile_publication_test
            tests/test_autocompile_publication.c
            src/autocompile.c
            src/host_span_ring.c)
        target_include_directories(autocompile_publication_test PRIVATE include)
        target_compile_definitions(autocompile_publication_test PRIVATE
            PSX_AUTOCOMPILE_TEST=1)
        add_test(NAME autocompile_publication_test
                 COMMAND autocompile_publication_test)

        # A misconfigured overlay_autocompile_cmd must be reported on a channel
        # that exists: the stdout warnings reach nobody under -mwindows, so a
        # broken autocompile silently degrades the whole run to the interpreter.
        add_executable(autocompile_degraded_test
            tests/test_autocompile_degraded.c
            src/autocompile.c
            src/host_span_ring.c)
        target_include_directories(autocompile_degraded_test PRIVATE include)
        add_test(NAME autocompile_degraded_test
                 COMMAND autocompile_degraded_test)

        # A toolchain staged from a different emitter writes shards into a cache directory the
        # runtime never reads (LoD playtest 2026-10-12); the runtime must refuse it loudly.
        add_executable(autocompile_toolchain_hash_test
            tests/test_autocompile_toolchain_hash.c
            src/autocompile.c
            src/host_span_ring.c)
        target_include_directories(autocompile_toolchain_hash_test PRIVATE include)
        add_test(NAME autocompile_toolchain_hash_test
                 COMMAND autocompile_toolchain_hash_test)
    endif()

    # The compiler child must inherit its log pipe and nothing else, or an
    # open save, replay or settings file cannot be renamed while a compile
    # runs. The fault is a Windows one (a held file does not block rename()
    # on POSIX), so the test is registered everywhere and reports itself
    # skipped, with the reason, off Windows.
    add_executable(autocompile_handle_inherit_test
        tests/test_autocompile_handle_inherit.c)
    if(WIN32)
        target_sources(autocompile_handle_inherit_test PRIVATE
            src/autocompile.c src/host_span_ring.c)
        target_include_directories(autocompile_handle_inherit_test PRIVATE include)
    endif()
    add_test(NAME autocompile_handle_inherit_test
             COMMAND autocompile_handle_inherit_test)
    set_tests_properties(autocompile_handle_inherit_test PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 0)

    # Always-on wall-time frame/span rings (host_span_ring.h): the hitch-attribution
    # rings every runtime stall probe reads.
    add_executable(host_span_ring_test
        tests/test_host_span_ring.c
        src/host_span_ring.c)
    target_include_directories(host_span_ring_test PRIVATE include)
    if(UNIX)
        find_package(Threads REQUIRED)
        target_link_libraries(host_span_ring_test PRIVATE Threads::Threads)
    endif()
    add_test(NAME host_span_ring_test COMMAND host_span_ring_test)

    # The compile results of a start reach the run report. A driver
    # that prints compile_overlays.py's own lines runs through the real spawn,
    # pipe and parser on every platform.
    add_executable(autocompile_report_test
        tests/test_autocompile_report.c
        src/autocompile.c
        src/host_span_ring.c)
    target_include_directories(autocompile_report_test PRIVATE include)
    if(NOT WIN32)
        find_package(Threads REQUIRED)
        target_link_libraries(autocompile_report_test PRIVATE Threads::Threads)
    endif()
    add_test(NAME autocompile_report_test COMMAND autocompile_report_test)
    set_tests_properties(autocompile_report_test PROPERTIES TIMEOUT 0)

    # ---- previously-unregistered standalone tests -------------------------
    # These 16 existed in runtime/tests/ with no add_test() entry. Their only
    # build instructions were a gcc command line in each file's header comment,
    # which nothing executes — so when the runtime API moved under them they
    # broke silently and stayed broken. Four had already rotted when they were
    # collected here (2026-08-11):
    #
    #   test_netplay_snap_ring.c        duplicate TU in the documented command;
    #                                   no stubs for the VRAM-incremental
    #                                   boot_state queries  (PR #134)
    #   test_psx_cycle_event_boundaries.c
    #                                   psx_cycles_resync_after_restore() grew a
    #                                   CPUState* parameter; psx_cycles.c grew
    #                                   three externs the stub block never did
    #   test_spu_end_without_repeat.c   spu.c grew psx_irq_raise / crc32_update
    #   test_sio_card_protocol.c        repaired below: the harness now walks
    #                                   shift/ACK edges and clears INTC IRQ7
    #
    # Registering them is only half the fix; check_test_registration.cmake at
    # the end of this file is what stops the next one from going unnoticed.
    # Each test's build recipe now lives HERE and nowhere else — the header
    # comments were reduced to a `ctest -R <name>` pointer so there is exactly
    # one description of how a test is built, and it is one the build executes.

    add_executable(disc_roster_test tests/test_disc_roster.cpp)
    target_include_directories(disc_roster_test PRIVATE include)
    target_compile_features(disc_roster_test PRIVATE cxx_std_17)
    add_test(NAME disc_roster_test COMMAND disc_roster_test)

    add_executable(cdrom_xa_resample_test tests/test_cdrom_xa_resample.c)
    target_include_directories(cdrom_xa_resample_test PRIVATE src)
    add_test(NAME cdrom_xa_resample_test COMMAND cdrom_xa_resample_test)

    add_executable(cdrom_irq_mask_test tests/test_cdrom_irq_mask.c)
    target_include_directories(cdrom_irq_mask_test PRIVATE src)
    add_test(NAME cdrom_irq_mask_test COMMAND cdrom_irq_mask_test)

    add_executable(cdrom_sector_fifo_test tests/test_cdrom_sector_fifo.c)
    target_include_directories(cdrom_sector_fifo_test PRIVATE include src)
    add_test(NAME cdrom_sector_fifo_test COMMAND cdrom_sector_fifo_test)

    add_executable(cdrom_held_command_pickup_test tests/test_cdrom_held_command_pickup.c)
    target_include_directories(cdrom_held_command_pickup_test PRIVATE include src)
    add_test(NAME cdrom_held_command_pickup_test COMMAND cdrom_held_command_pickup_test)

    add_executable(cdrom_read_seek_time_test tests/test_cdrom_read_seek_time.c)
    target_include_directories(cdrom_read_seek_time_test PRIVATE include src)
    if(NOT WIN32)
        target_link_libraries(cdrom_read_seek_time_test PRIVATE m)
    endif()
    add_test(NAME cdrom_read_seek_time_test COMMAND cdrom_read_seek_time_test)

    add_executable(cdrom_sync_completion_test tests/test_cdrom_sync_completion.c)
    target_include_directories(cdrom_sync_completion_test PRIVATE include src)
    add_test(NAME cdrom_sync_completion_test COMMAND cdrom_sync_completion_test)

    add_executable(cdrom_read_motor_test tests/test_cdrom_read_motor.c)
    target_include_directories(cdrom_read_motor_test PRIVATE include src)
    add_test(NAME cdrom_read_motor_test COMMAND cdrom_read_motor_test)

    add_executable(cdrom_getlocl_test tests/test_cdrom_getlocl.c)
    target_include_directories(cdrom_getlocl_test PRIVATE include src)
    add_test(NAME cdrom_getlocl_test COMMAND cdrom_getlocl_test)
    add_executable(cdrom_getlocl_no_header_test tests/test_cdrom_getlocl_no_header.c)
    target_include_directories(cdrom_getlocl_no_header_test PRIVATE include src)
    add_test(NAME cdrom_getlocl_no_header_test COMMAND cdrom_getlocl_no_header_test)
    add_executable(cdrom_test_scex_counters_test tests/test_cdrom_test_scex_counters.c)
    target_include_directories(cdrom_test_scex_counters_test PRIVATE include src)
    add_test(NAME cdrom_test_scex_counters_test COMMAND cdrom_test_scex_counters_test)
    add_executable(cdrom_subq_position_test tests/test_cdrom_subq_position.c)
    target_include_directories(cdrom_subq_position_test PRIVATE include src)
    add_test(NAME cdrom_subq_position_test COMMAND cdrom_subq_position_test)

    # GetlocP track, index and relative time from a mounted cue.
    add_executable(cdrom_getlocp_track_test
        tests/test_cdrom_getlocp_track.c
        src/iso_reader_c.cpp
        src/iso_reader.cpp
        src/cue_sheet.cpp)
    target_include_directories(cdrom_getlocp_track_test PRIVATE include src ${PSXRECOMP_ROOT}/recompiler/include)
    target_link_libraries(cdrom_getlocp_track_test PRIVATE chdr-static)
    add_test(NAME cdrom_getlocp_track_test COMMAND cdrom_getlocp_track_test)

    add_executable(cdrom_resident_sector_test tests/test_cdrom_resident_sector.c)
    target_include_directories(cdrom_resident_sector_test PRIVATE include src)
    add_test(NAME cdrom_resident_sector_test COMMAND cdrom_resident_sector_test)

    # Read streams that end before their first sector are counted for the
    # run report (docs/RUN_REPORT_CDROM.md).
    add_executable(cdrom_silent_read_counter_test tests/test_cdrom_silent_read_counter.c)
    target_include_directories(cdrom_silent_read_counter_test PRIVATE include src)
    add_test(NAME cdrom_silent_read_counter_test COMMAND cdrom_silent_read_counter_test)

    add_executable(cdrom_lid_state_test tests/test_cdrom_lid_state.c)
    target_include_directories(cdrom_lid_state_test PRIVATE src)
    add_test(NAME cdrom_lid_state_test COMMAND cdrom_lid_state_test)

    # Cross-device I_STAT ownership: a memory-card ACK IRQ (SIO0) must not
    # clear another device's pending source — pinned on SPU (I_STAT bit 9)
    # staying set across card ACK delivery until the guest acknowledges it.
    # Scratch working dir for the same reason as sio_card_protocol_test: the
    # test self-provisions test_dir/card1.mcd relative to its cwd.
    add_executable(sio_spu_istat_ownership_test
        tests/test_sio_spu_istat_ownership.c
        src/sio.c
        src/memcard.c)
    target_include_directories(sio_spu_istat_ownership_test PRIVATE include src)
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/sio_spu_istat_scratch)
    add_test(NAME sio_spu_istat_ownership_test COMMAND sio_spu_istat_ownership_test
             WORKING_DIRECTORY
                 ${CMAKE_CURRENT_BINARY_DIR}/sio_spu_istat_scratch)

    # Mirrors func_00005A08 (BIOS card READ chain handler) against a mock CPU,
    # so it pins the disassembly reading without linking the recompiled BIOS.
    add_executable(chain_handler_check_test tests/test_chain_handler_check.c)
    target_include_directories(chain_handler_check_test PRIVATE include src)
    add_test(NAME chain_handler_check_test COMMAND chain_handler_check_test)

    # Bug B: the pacing decision must take ONE counter sample, so the unsigned
    # subtraction cannot underflow into a ~24.7-day SDL_Delay.
    add_executable(frame_pacing_test tests/test_frame_pacing.c)
    add_executable(launcher_vsync_vrr_test tests/test_launcher_vsync.c)
    target_include_directories(launcher_vsync_vrr_test PRIVATE include)
    target_compile_definitions(launcher_vsync_vrr_test PRIVATE RECOMP_LAUNCHER_HAS_VSYNC_VRR=1)
    add_test(NAME launcher_vsync_vrr_test COMMAND launcher_vsync_vrr_test)
    add_executable(launcher_vsync_test tests/test_launcher_vsync.c)
    target_include_directories(launcher_vsync_test PRIVATE include)
    add_test(NAME launcher_vsync_test COMMAND launcher_vsync_test)
    add_executable(present_sync_test tests/test_present_sync.c)
    target_include_directories(present_sync_test PRIVATE include)
    add_test(NAME present_sync_test COMMAND present_sync_test)
    target_include_directories(frame_pacing_test PRIVATE include)
    add_test(NAME frame_pacing_test COMMAND frame_pacing_test)
    # Opt-in stereo/OpenXR frame-trace ring (frame_trace.c): disabled-by-default,
    # ring wrap, timestamp monotonicity, missing telemetry, export validity.
    add_executable(frame_trace_test tests/test_frame_trace.c src/frame_trace.c)
    target_include_directories(frame_trace_test PRIVATE include)
    add_test(NAME frame_trace_test COMMAND frame_trace_test)
    # Stereo shedding/recovery policy (docs/STEREO_RENDERING.md): bounded streaks,
    # authoritative probes, hysteresis, pair age separate from the estimate.
    add_executable(stereo_shed_policy_test tests/test_stereo_shed_policy.c
                   src/stereo_shed_policy.c)
    target_include_directories(stereo_shed_policy_test PRIVATE include)
    add_test(NAME stereo_shed_policy_test COMMAND stereo_shed_policy_test)
    # Render thread core ([video] render_thread, docs/RENDER_THREAD.md):
    # ordering across ring wraps, the frame bound, stale-frame detection and
    # the drain + context hand-off sync point, against a fake executor.
    # The fixture itself uses POSIX threads and nanosleep (MinGW has both;
    # the core takes its Win32 path there).
    if(NOT MSVC)
        add_executable(latency_ring_test tests/test_latency_ring.c src/latency_ring.c)
        target_include_directories(latency_ring_test PRIVATE include)
        target_compile_definitions(latency_ring_test PRIVATE PSX_LATENCY_RING_TEST=1)
        add_test(NAME latency_ring_test COMMAND latency_ring_test)
        add_executable(render_thread_test tests/test_render_thread.c src/render_thread.c)
        target_include_directories(render_thread_test PRIVATE include)
        find_package(Threads REQUIRED)
        target_link_libraries(render_thread_test PRIVATE Threads::Threads)
        add_test(NAME render_thread_test COMMAND render_thread_test)
        # Present thread core ([video] present_thread): submission order is
        # presentation order, slots are never composed while queued or on
        # screen, done tokens reach the next composer, stop drains.
        add_executable(present_thread_test tests/test_present_thread.c src/present_thread.c)
        target_include_directories(present_thread_test PRIVATE include)
        target_link_libraries(present_thread_test PRIVATE Threads::Threads)
        add_test(NAME present_thread_test COMMAND present_thread_test)
    endif()

    # Same family of bug as frame_pacing: the starvation watchdog's staleness
    # gap must not wrap when the (cross-thread) heartbeat is newer than the
    # clock sample taken by the emu thread.
    add_executable(starvation_watchdog_test tests/test_starvation_watchdog.c)
    target_include_directories(starvation_watchdog_test PRIVATE include)
    add_test(NAME starvation_watchdog_test COMMAND starvation_watchdog_test)

    add_executable(freeze_dump_policy_test
        tests/test_freeze_dump_policy.c
        src/freeze_dump_policy.c)
    target_include_directories(freeze_dump_policy_test PRIVATE src)
    add_test(NAME freeze_dump_policy_test COMMAND freeze_dump_policy_test)

    # The heartbeat unit itself, one sample per call, with the production
    # dump policy. Each scenario writes psx_freeze_heartbeat.json and its
    # dumps into the working directory, so each has a directory of its own.
    add_executable(freeze_heartbeat_wedge_test
        tests/test_freeze_heartbeat_wedge.c
        src/freeze_dump_policy.c
        src/psx_ram_geometry.c)
    target_include_directories(freeze_heartbeat_wedge_test PRIVATE include src)
    if(WIN32)
        target_link_libraries(freeze_heartbeat_wedge_test PRIVATE dbghelp)
    else()
        find_package(Threads REQUIRED)
        target_link_libraries(freeze_heartbeat_wedge_test PRIVATE
            Threads::Threads ${CMAKE_DL_LIBS})
    endif()
    foreach(_scenario IN ITEMS
            spin-ends-only spin-wait-ends spin-real spin-video
            spin-pause-restarts budget-after-startup dump-at-frame
            dump-at-frame-bad-value)
        file(MAKE_DIRECTORY
            ${CMAKE_CURRENT_BINARY_DIR}/freeze_heartbeat_wedge_scratch/${_scenario})
        add_test(NAME freeze_heartbeat_wedge_${_scenario}
                 COMMAND freeze_heartbeat_wedge_test ${_scenario}
                 WORKING_DIRECTORY
                     ${CMAKE_CURRENT_BINARY_DIR}/freeze_heartbeat_wedge_scratch/${_scenario})
    endforeach()

    add_executable(presentation_scene_test
        tests/test_presentation_scene.c src/presentation_scene.c)
    target_include_directories(presentation_scene_test PRIVATE include)
    if(MSVC)
        target_compile_options(presentation_scene_test PRIVATE /UNDEBUG)
    else()
        target_compile_options(presentation_scene_test PRIVATE -UNDEBUG)
    endif()
    if(NOT MSVC)
        target_link_libraries(presentation_scene_test PRIVATE m)
    endif()
    add_test(NAME presentation_scene_test COMMAND presentation_scene_test)

    add_executable(presentation_draw_test tests/test_presentation_draw.c
        src/presentation_scene.c src/presentation_draw.c)
    target_include_directories(presentation_draw_test PRIVATE include)
    if(MSVC)
        target_compile_options(presentation_draw_test PRIVATE /UNDEBUG)
    else()
        target_compile_options(presentation_draw_test PRIVATE -UNDEBUG)
        target_link_libraries(presentation_draw_test PRIVATE m)
    endif()
    add_test(NAME presentation_draw_test COMMAND presentation_draw_test)

    add_executable(retired_render_pass_test
        tests/test_retired_render_pass.c src/render_pass_frame.c)
    target_include_directories(retired_render_pass_test PRIVATE include)
    if(MSVC)
        target_compile_options(retired_render_pass_test PRIVATE /UNDEBUG)
    else()
        target_compile_options(retired_render_pass_test PRIVATE -UNDEBUG)
    endif()
    add_test(NAME retired_render_pass_test COMMAND retired_render_pass_test)

    add_executable(render_pass_plan_test
        tests/test_render_pass_plan.c
        src/render_pass_plan.c)
    target_include_directories(render_pass_plan_test PRIVATE include)
    if(NOT MSVC)
        target_link_libraries(render_pass_plan_test PRIVATE m)
    endif()
    add_test(NAME render_pass_plan_test COMMAND render_pass_plan_test)

    add_executable(mod_internal_resolution_test
        tests/test_mod_internal_resolution.c
        src/mod_internal_resolution.c)
    target_include_directories(mod_internal_resolution_test PRIVATE include)
    add_test(NAME mod_internal_resolution_test COMMAND mod_internal_resolution_test)

    # The player's host enhancement settings (internal resolution, CRT
    # filter, image filtering, enhanced audio, post-processing, rewind) and
    # the session requests made from them (host_enhancements.h).
    add_executable(host_enhancements_test
        tests/test_host_enhancements.c
        src/host_enhancements.c)
    target_include_directories(host_enhancements_test PRIVATE include)
    if(NOT MSVC)
        target_link_libraries(host_enhancements_test PRIVATE m)
    endif()
    add_test(NAME host_enhancements_test COMMAND host_enhancements_test)

    add_executable(memcard_extensions_test
        tests/test_memcard_extensions.c src/memcard.c)
    target_include_directories(memcard_extensions_test PRIVATE include)
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/memcard_extensions_scratch)
    add_test(NAME memcard_extensions_test COMMAND memcard_extensions_test
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/memcard_extensions_scratch)

    # A card file that cannot be used is never written over (includes memcard.c).
    add_executable(memcard_files_test tests/test_memcard_files.c)
    target_include_directories(memcard_files_test PRIVATE include)
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/memcard_files_scratch)
    add_test(NAME memcard_files_test COMMAND memcard_files_test
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/memcard_files_scratch)

    # Dynamic resolution's controller against synthetic load: step rules,
    # hysteresis, transient spikes, CPU-bound stretches, holds, the floor.
    add_executable(dynamic_resolution_test
        tests/test_dynamic_resolution.c
        src/dynamic_resolution.c)
    target_include_directories(dynamic_resolution_test PRIVATE include)
    if(NOT MSVC)
        target_link_libraries(dynamic_resolution_test PRIVATE m)
    endif()
    add_test(NAME dynamic_resolution_test COMMAND dynamic_resolution_test)
    # Game Mode (Steam Deck / gamescope) detection and precedence.
    add_executable(game_mode_test tests/test_game_mode.c src/game_mode.c)
    target_include_directories(game_mode_test PRIVATE include)
    add_test(NAME game_mode_test COMMAND game_mode_test)
    # The render-thread controller (dynrt_*) against a synthetic pipeline.
    add_executable(dynamic_resolution_rt_test
        tests/test_dynamic_resolution_rt.c
        src/dynamic_resolution.c)
    target_include_directories(dynamic_resolution_rt_test PRIVATE include)
    if(NOT MSVC)
        target_link_libraries(dynamic_resolution_rt_test PRIVATE m)
    endif()
    add_test(NAME dynamic_resolution_rt_test COMMAND dynamic_resolution_rt_test)

    # Post-effect chain presets (postfx_chain.c alone; no GL).
    add_executable(postfx_chain_test tests/test_postfx_chain.c src/postfx_chain.c)
    target_include_directories(postfx_chain_test PRIVATE include)
    add_test(NAME postfx_chain_test COMMAND postfx_chain_test
             WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

    # Render-pass time freeze against mock devices (psx_cycles.c only).
    add_executable(render_pass_freeze_test
        tests/test_render_pass_freeze.c
        src/psx_cycles.c)
    target_include_directories(render_pass_freeze_test PRIVATE include)
    add_test(NAME render_pass_freeze_test COMMAND render_pass_freeze_test)

    # Uncharged guest-time spans (psx_mod_call_guest_uncharged's time layer)
    # against the same mock devices.
    add_executable(uncharged_span_test
        tests/test_uncharged_span.c
        src/psx_cycles.c)
    target_include_directories(uncharged_span_test PRIVATE include)
    add_test(NAME uncharged_span_test COMMAND uncharged_span_test)

    # Render-pass watchdog abort from nested guest frames: the real
    # render_pass.c and psx_cycles.c against mock memory, devices and
    # presenter (the frames use GCC/Clang cleanup handlers, as generated
    # code does).
    if(NOT MSVC)
        add_executable(render_pass_abort_test
            tests/test_render_pass_abort.c
            src/render_pass.c
            src/frame_trace.c
            src/stereo_shed_policy.c
            src/psx_cycles.c)
        target_include_directories(render_pass_abort_test PRIVATE include)
        add_test(NAME render_pass_abort_test COMMAND render_pass_abort_test)
    endif()

    # Render-pass sandbox: the store policy memory.c uses, a real pass
    # (render_pass.c, psx_cycles.c, timers.c) that makes device stores and
    # runs frozen cycles, and the out-of-rect VRAM journal.
    add_executable(render_pass_sandbox_test
        tests/test_render_pass_sandbox.c
        src/render_pass.c
        src/frame_trace.c
        src/stereo_shed_policy.c
        src/render_pass_plan.c
        src/psx_cycles.c
        src/timers.c
        src/psx_video_timing.c)
    target_include_directories(render_pass_sandbox_test PRIVATE include)
    if(NOT MSVC)
        target_link_libraries(render_pass_sandbox_test PRIVATE m)
    endif()
    add_test(NAME render_pass_sandbox_test COMMAND render_pass_sandbox_test)

    foreach(_submit_profile ENHANCED REFERENCE)
        string(TOLOWER "${_submit_profile}" _submit_suffix)
        set(_submit_test "render_pass_gpu_submit_${_submit_suffix}_test")
        add_executable(${_submit_test} ../tests/test_render_pass_gpu_submit.cpp src/dma_gpu_ll.c)
        target_include_directories(${_submit_test} PRIVATE include)
        psxrecomp_execution_profile(${_submit_test} PROFILE ${_submit_profile})
        add_test(NAME ${_submit_test} COMMAND ${_submit_test})
    endforeach()

    add_executable(gpu_primitive_reject_test tests/test_gpu_primitive_reject.c)
    target_include_directories(gpu_primitive_reject_test PRIVATE include)
    add_test(NAME gpu_primitive_reject_test COMMAND gpu_primitive_reject_test)

    add_executable(gpu_sw_edges_test tests/test_gpu_sw_edges.c)
    target_include_directories(gpu_sw_edges_test PRIVATE src)
    add_test(NAME gpu_sw_edges_test COMMAND gpu_sw_edges_test)

    add_executable(gpu_uv_test tests/test_gpu_uv.c)
    target_include_directories(gpu_uv_test PRIVATE src)
    add_test(NAME gpu_uv_test COMMAND gpu_uv_test)

    # Netplay CPU-authoritative VRAM ignores PGXP overrides and texture
    # filtering (sw_set_faithful_authority).
    add_executable(sw_faithful_authority_test tests/test_sw_faithful_authority.c)
    target_include_directories(sw_faithful_authority_test PRIVATE include src)
    if(NOT WIN32)
        target_link_libraries(sw_faithful_authority_test PRIVATE m)
    endif()
    add_test(NAME sw_faithful_authority_test COMMAND sw_faithful_authority_test)

    # Replays renderer recordings (gpu_render_record.h) through the software
    # renderer. It uses the runtime's float flags: clang contracts a*b+c into
    # an FMA by default on arm64, which rounds recorded games' Gouraud and
    # texture interpolation differently from the runtime that recorded them.
    add_executable(gr_replay tests/replay_gr_recording.c src/gpu_sw_renderer.c)
    target_include_directories(gr_replay PRIVATE include)
    if(NOT WIN32)
        target_link_libraries(gr_replay PRIVATE m)
    endif()
    if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(gr_replay PRIVATE -ffp-contract=off)
    endif()
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_FOUND)
        add_test(NAME gr_replay_random_test
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/gen_gr_random.py
                --replay $<TARGET_FILE:gr_replay>
                --out ${CMAKE_CURRENT_BINARY_DIR}/gr_random)
    endif()

    # Bilinear neighbours clamp inside the base texel's 256-texel page.
    add_executable(sw_bilinear_page_edge_test tests/test_sw_bilinear_page_edge.c)
    target_include_directories(sw_bilinear_page_edge_test PRIVATE include src)
    if(NOT WIN32)
        target_link_libraries(sw_bilinear_page_edge_test PRIVATE m)
    endif()
    add_test(NAME sw_bilinear_page_edge_test COMMAND sw_bilinear_page_edge_test)

    # Texture colour modulation uses the full 8-bit vertex colour.
    add_executable(sw_texture_modulation_test tests/test_sw_texture_modulation.c)
    target_include_directories(sw_texture_modulation_test PRIVATE include src)
    if(NOT WIN32)
        target_link_libraries(sw_texture_modulation_test PRIVATE m)
    endif()
    add_test(NAME sw_texture_modulation_test COMMAND sw_texture_modulation_test)

    add_executable(gpu_vk_upload_alignment_test
        tests/test_gpu_vk_upload_alignment.c)
    target_include_directories(gpu_vk_upload_alignment_test PRIVATE src)
    add_test(NAME gpu_vk_upload_alignment_test
             COMMAND gpu_vk_upload_alignment_test)

    # Portable rollback helpers — required for MotK netplay unit tests that use
    # the netplay_* compatibility shims. The peer-facing ones (hash_confirm,
    # input_hist, rb_post) live in recomp-net; the snap ring in retcomm-rbengine.
    set(_RBE_ROOT "${RECOMP_RBENGINE_ROOT}")
    if(NOT _RBE_ROOT)
        set(_RBE_ROOT "${PSXRECOMP_ROOT}/lib/retcomm-rbengine")
    endif()
    set(_RNET_ROOT "${RECOMP_NET_ROOT}")
    if(NOT _RNET_ROOT)
        set(_RNET_ROOT "${PSXRECOMP_ROOT}/lib/recomp-net")
    endif()
    if(EXISTS "${_RBE_ROOT}/CMakeLists.txt" AND EXISTS "${_RNET_ROOT}/CMakeLists.txt")
        if(NOT TARGET recomp_net)
            set(RNET_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
            set(RNET_BUILD_TESTS OFF CACHE BOOL "" FORCE)
            set(RNET_ENABLE_ICE OFF CACHE BOOL "" FORCE)
            add_subdirectory("${_RNET_ROOT}" "${CMAKE_BINARY_DIR}/recomp-net-tests")
        endif()
        if(NOT TARGET retcomm_rbengine)
            set(RBE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
            set(RECOMP_NET_ROOT "${_RNET_ROOT}" CACHE PATH "" FORCE)
            add_subdirectory("${_RBE_ROOT}" "${CMAKE_BINARY_DIR}/retcomm-rbengine-tests")
        endif()
        set(PSXRECOMP_TEST_HAS_RBENGINE TRUE)
    else()
        set(PSXRECOMP_TEST_HAS_RBENGINE FALSE)
        message(STATUS
            "netplay_*_tests: lib/retcomm-rbengine or lib/recomp-net absent - skipped")
    endif()

    add_executable(netplay_load_probe_test
        tests/test_netplay_load_probe.c)
    target_include_directories(netplay_load_probe_test PRIVATE include)
    add_test(NAME netplay_load_probe_test COMMAND netplay_load_probe_test)

    if(PSXRECOMP_TEST_HAS_RBENGINE)
        if(NOT MSVC)
            add_executable(rewind_load_context_test tests/test_rewind_load_context.c)
            target_include_directories(rewind_load_context_test PRIVATE include src)
            target_compile_definitions(rewind_load_context_test PRIVATE PSX_HAS_RBENGINE_SNAP=1)
            target_compile_options(rewind_load_context_test PRIVATE
                -O2 -flto -ffunction-sections -fdata-sections -UNDEBUG)
            target_link_options(rewind_load_context_test PRIVATE -flto -Wl,--gc-sections)
            target_link_libraries(rewind_load_context_test PRIVATE retcomm_rbengine)
            add_test(NAME rewind_load_context_test COMMAND rewind_load_context_test)
        endif()
        add_executable(netplay_hash_confirm_test
            tests/test_netplay_hash_confirm.c)
        target_include_directories(netplay_hash_confirm_test PRIVATE include)
        target_link_libraries(netplay_hash_confirm_test PRIVATE recomp_net)
        add_test(NAME netplay_hash_confirm_test COMMAND netplay_hash_confirm_test)

        # save/load glue #included from the test; ring ops come from rbengine.
        add_executable(netplay_snap_ring_test tests/test_netplay_snap_ring.c)
        target_include_directories(netplay_snap_ring_test PRIVATE include)
        target_compile_definitions(netplay_snap_ring_test PRIVATE
            NETPLAY_SNAP_RING_TEST_STUB_BOOT_STATE
            PSX_HAS_RECOMP_NET=1)
        psxrecomp_ensure_zlib()
        target_link_libraries(netplay_snap_ring_test PRIVATE retcomm_rbengine ZLIB::ZLIB)
        add_test(NAME netplay_snap_ring_test COMMAND netplay_snap_ring_test)

        # Lobby chat ring. #includes psx_lobby_client.c, so it needs the same
        # guard define and include roots the runtime build uses; the two WS
        # calls that TU makes are stubbed in the test and abort if reached.
        if(EXISTS "${PSXRECOMP_ROOT}/runtime/src/lobby_ws/rnet_ws.c")
            add_executable(lobby_chat_ring_test tests/test_lobby_chat_ring.c
                src/mod_netplay.c src/psx_sha256.c)
            target_include_directories(lobby_chat_ring_test PRIVATE
                include
                src
                "${PSXRECOMP_ROOT}/runtime/src/lobby_ws"
                ${_RNET_ROOT}/include)
            target_compile_definitions(lobby_chat_ring_test PRIVATE
                PSX_HAS_LOBBY_CLIENT=1
                PSX_HAS_RECOMP_NET=1)
            # Links the REAL recomp_net and the real WS helpers rather than a
            # wall of stubs. Nothing in this test reaches a socket, so no fake
            # is needed and none can drift from what the runtime links.
            target_sources(lobby_chat_ring_test PRIVATE
                "${PSXRECOMP_ROOT}/runtime/src/lobby_ws/rnet_ws.c"
                "${PSXRECOMP_ROOT}/runtime/src/lobby_ws/rnet_sha1.c"
                "${PSXRECOMP_ROOT}/runtime/src/netplay_bios_settle.c")
            target_link_libraries(lobby_chat_ring_test PRIVATE recomp_net)
            add_test(NAME lobby_chat_ring_test COMMAND lobby_chat_ring_test)
            add_executable(netplay_bios_wire_test
                tests/test_netplay_bios_wire.c
                src/mod_netplay.c
                src/psx_sha256.c
                src/netplay_bios_settle.c
                src/lobby_ws/rnet_ws.c
                src/lobby_ws/rnet_sha1.c)
            target_include_directories(netplay_bios_wire_test PRIVATE
                include src src/lobby_ws ${_RNET_ROOT}/include)
            target_compile_definitions(netplay_bios_wire_test PRIVATE
                PSX_HAS_LOBBY_CLIENT=1 PSX_HAS_RECOMP_NET=1)
            target_link_libraries(netplay_bios_wire_test PRIVATE recomp_net)
            add_test(NAME netplay_bios_wire_test COMMAND netplay_bios_wire_test)
        endif()

        add_executable(rb_post_tip_filter_test tests/test_rb_post_tip_filter.c)
        target_include_directories(rb_post_tip_filter_test PRIVATE include)
        target_link_libraries(rb_post_tip_filter_test PRIVATE recomp_net)
        add_test(NAME rb_post_tip_filter_test COMMAND rb_post_tip_filter_test)

        add_executable(netplay_input_hist_test
            tests/test_netplay_input_hist.c
            src/netplay_input_hist.c
            src/psx_net_pad.c)
        target_include_directories(netplay_input_hist_test PRIVATE
            include
            ${_RNET_ROOT}/include)
        target_compile_definitions(netplay_input_hist_test PRIVATE
            PSX_HAS_RECOMP_NET=1)
        target_link_libraries(netplay_input_hist_test PRIVATE recomp_net)
        add_test(NAME netplay_input_hist_test COMMAND netplay_input_hist_test)
    endif()

    # IRQ policy for nested overlay call units: IRQs are delivered inside a
    # unit (a callee that polls for an IRQ-set flag, libcard MemCardSync, must
    # not starve: LoD "Checking MEMORY CARD" hang). Header-only, no runtime link.
    add_executable(overlay_unit_defer_test tests/test_overlay_unit_defer.c)
    target_include_directories(overlay_unit_defer_test PRIVATE src)
    if(MSVC)
        target_compile_options(overlay_unit_defer_test PRIVATE /UNDEBUG)
    else()
        target_compile_options(overlay_unit_defer_test PRIVATE -UNDEBUG)
    endif()
    add_test(NAME overlay_unit_defer_test COMMAND overlay_unit_defer_test)

    add_executable(overlay_store_cycle_barrier_test
        tests/test_overlay_store_cycle_barrier.c)
    target_include_directories(overlay_store_cycle_barrier_test PRIVATE include)
    add_test(NAME overlay_store_cycle_barrier_test
             COMMAND overlay_store_cycle_barrier_test)

    # Overlay stores update the host's store-PC breadcrumb (ABI v24). Built
    # with the defines compile_overlays.py gives every shard.
    add_executable(overlay_store_pc_forwarding_test
        tests/test_overlay_store_pc_forwarding.c)
    target_include_directories(overlay_store_pc_forwarding_test PRIVATE include)
    target_compile_definitions(overlay_store_pc_forwarding_test PRIVATE
        PSX_OVERLAY_DLL_BUILD PSX_NO_DEBUG_TOOLS PSX_ENABLE_BLOCK_CYCLES=1)
    if(MSVC)
        target_compile_options(overlay_store_pc_forwarding_test PRIVATE /UNDEBUG)
    else()
        target_compile_options(overlay_store_pc_forwarding_test PRIVATE -UNDEBUG)
    endif()
    add_test(NAME overlay_store_pc_forwarding_test
             COMMAND overlay_store_pc_forwarding_test)

    # frame_fingerprint judge columns are blind to device-write service order.
    add_executable(frame_fingerprint_test tests/test_frame_fingerprint.c)
    target_include_directories(frame_fingerprint_test PRIVATE include)
    add_test(NAME frame_fingerprint_test COMMAND frame_fingerprint_test)

    add_executable(psx_cycle_event_boundaries_test
        tests/test_psx_cycle_event_boundaries.c
        src/psx_cycles.c)
    target_include_directories(psx_cycle_event_boundaries_test PRIVATE include)
    add_test(NAME psx_cycle_event_boundaries_test
             COMMAND psx_cycle_event_boundaries_test)

    if(Python3_EXECUTABLE AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND CMAKE_GENERATOR MATCHES "Ninja")
        add_test(NAME observation_time_policy_test COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_observation_time.py"
            --cc "${CMAKE_C_COMPILER}" --cmake "${CMAKE_COMMAND}"
            --ninja "${CMAKE_MAKE_PROGRAM}")
        set_tests_properties(observation_time_policy_test PROPERTIES RUN_SERIAL TRUE)
    endif()

    # idle_skip store-counter loops: PsyQ v_wait skips, near misses do not.
    add_executable(idle_skip_store_counter_test
        tests/test_idle_skip_store_counter.c
        src/psx_cycles.c)
    target_include_directories(idle_skip_store_counter_test PRIVATE include)
    add_test(NAME idle_skip_store_counter_test COMMAND idle_skip_store_counter_test)

    # idle_skip poll sites: the VSync(-1) caller loop skips, near misses do not.
    add_executable(idle_skip_poll_test
        tests/test_idle_skip_poll.c
        src/psx_cycles.c)
    target_include_directories(idle_skip_poll_test PRIVATE include)
    add_test(NAME idle_skip_poll_test COMMAND idle_skip_poll_test)

    add_executable(psx_vblank_clock_test
        tests/test_psx_vblank_clock.c
        src/psx_vblank_clock.c)
    target_include_directories(psx_vblank_clock_test PRIVATE include)
    add_test(NAME psx_vblank_clock_test COMMAND psx_vblank_clock_test)

    # A state save goes through a temporary and replaces the old file only
    # when complete; a failed or uncreatable save keeps it byte for byte.
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        add_executable(boot_state_replace_test tests/test_boot_state_replace.c)
        target_include_directories(boot_state_replace_test PRIVATE include src)
        target_compile_definitions(boot_state_replace_test PRIVATE
            PSX_ENABLE_BLOCK_CYCLES=1 PSX_NO_DEBUG_TOOLS=1)
        target_compile_options(boot_state_replace_test PRIVATE -O2)
        add_test(NAME boot_state_replace_test COMMAND boot_state_replace_test
            ${CMAKE_CURRENT_BINARY_DIR})
    endif()

    # GPUSTAT bit 31 reads 0 in vertical blanking. The test includes gpu.c;
    # whole-program optimization drops the unrelated renderer machinery.
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        add_executable(gpu_interlace_status_test tests/test_gpu_interlace_status.c)
        target_include_directories(gpu_interlace_status_test PRIVATE include)
        target_compile_definitions(gpu_interlace_status_test PRIVATE
            PSX_ENABLE_BLOCK_CYCLES=1 PSX_NO_DEBUG_TOOLS=1)
        target_compile_options(gpu_interlace_status_test PRIVATE -O2 -fwhole-program)
        add_test(NAME gpu_interlace_status_test COMMAND gpu_interlace_status_test)
    endif()

    # A data shard replay marks its RAM writes executable by physical address.
    # The test includes data_shards.c; whole-program optimization drops the rest.
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        add_executable(data_shard_exec_mark_test tests/test_data_shard_exec_mark.c)
        target_include_directories(data_shard_exec_mark_test PRIVATE include)
        target_compile_definitions(data_shard_exec_mark_test PRIVATE
            PSX_ENABLE_BLOCK_CYCLES=1 PSX_NO_DEBUG_TOOLS=1)
        target_compile_options(data_shard_exec_mark_test PRIVATE -O2 -fwhole-program)
        add_test(NAME data_shard_exec_mark_test COMMAND data_shard_exec_mark_test)
    endif()

    # Device time runs inside an exception handler. The test includes the
    # owning sources; whole-program optimization drops unrelated machinery.
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        add_executable(vblank_in_exception_test tests/test_vblank_in_exception.c)
        target_include_directories(vblank_in_exception_test PRIVATE include)
        target_compile_definitions(vblank_in_exception_test PRIVATE
            PSX_ENABLE_BLOCK_CYCLES=1 PSX_NO_DEBUG_TOOLS=1)
        target_compile_options(vblank_in_exception_test PRIVATE -O2 -fwhole-program)
        add_test(NAME vblank_in_exception_test COMMAND vblank_in_exception_test)
    endif()

    add_executable(psx_video_timing_test
        tests/test_psx_video_timing.c
        src/psx_video_timing.c)
    target_include_directories(psx_video_timing_test PRIVATE include)
    add_test(NAME psx_video_timing_test COMMAND psx_video_timing_test)

    add_executable(spu_end_without_repeat_test
        tests/test_spu_end_without_repeat.c)
    target_include_directories(spu_end_without_repeat_test PRIVATE include)
    add_test(NAME spu_end_without_repeat_test
             COMMAND spu_end_without_repeat_test)

    add_executable(spu_silent_fetch_test tests/test_spu_silent_fetch.c)
    target_include_directories(spu_silent_fetch_test PRIVATE include)
    add_test(NAME spu_silent_fetch_test COMMAND spu_silent_fetch_test)

    add_executable(spu_pitch_zero_test
        tests/test_spu_pitch_zero.c)
    target_include_directories(spu_pitch_zero_test PRIVATE include)
    add_test(NAME spu_pitch_zero_test
             COMMAND spu_pitch_zero_test)

    add_executable(spu_pitch_modulation_test tests/test_spu_pitch_modulation.c)
    target_include_directories(spu_pitch_modulation_test PRIVATE include)
    add_test(NAME spu_pitch_modulation_test COMMAND spu_pitch_modulation_test)

    add_executable(spu_noise_clock_test tests/test_spu_noise_clock.c)
    target_include_directories(spu_noise_clock_test PRIVATE include)
    add_test(NAME spu_noise_clock_test COMMAND spu_noise_clock_test)

    # Guest-clocked SPU: accesses advance it to the current cycle (beads-eio.3.321).
    add_executable(spu_guest_clock_test tests/test_spu_guest_clock.c)
    target_include_directories(spu_guest_clock_test PRIVATE include)
    add_test(NAME spu_guest_clock_test COMMAND spu_guest_clock_test)
    add_executable(spu_restore_observation_test tests/test_spu_guest_clock.c)
    target_include_directories(spu_restore_observation_test PRIVATE include)
    target_compile_definitions(spu_restore_observation_test PRIVATE
        PSX_TEST_OBSERVATION=1 PSX_OBSERVATION_TIME=1)
    add_test(NAME spu_restore_observation_test COMMAND spu_restore_observation_test)
    add_executable(host_sampler_test tests/test_host_sampler.c src/host_sampler.c)
    target_include_directories(host_sampler_test PRIVATE include)
    target_compile_definitions(host_sampler_test PRIVATE PSX_NO_DEBUG_TOOLS=1)
    if(UNIX)
        find_package(Threads REQUIRED)
        target_link_libraries(host_sampler_test PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    endif()
    add_test(NAME host_sampler_test COMMAND host_sampler_test)
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        find_package(Python3 COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            add_test(NAME spu_block_audio
                COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_spu_block_audio.py
                    --cc ${CMAKE_C_COMPILER})
        endif()
    endif()
    add_executable(spu_sample_banks_test tests/test_spu_sample_banks.c)
    target_include_directories(spu_sample_banks_test PRIVATE include)
    add_test(NAME spu_sample_banks_test COMMAND spu_sample_banks_test)

    add_executable(spu_gaussian_test tests/test_spu_gaussian.c)
    target_include_directories(spu_gaussian_test PRIVATE include)
    add_test(NAME spu_gaussian_test COMMAND spu_gaussian_test)

    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME replay_observation_compare_test
                 COMMAND ${Python3_EXECUTABLE} -B
                         ${PSXRECOMP_ROOT}/tools/tasreplays/test_stream_compare.py)
        add_test(NAME checkpoint_tools_test
                 COMMAND ${Python3_EXECUTABLE} -B
                         ${PSXRECOMP_ROOT}/tools/tasreplays/test_checkpoint_tools.py)
        if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC
           AND NOT CMAKE_CROSSCOMPILING)
            add_test(NAME audio_trace_pcm_guard_test
                     COMMAND ${Python3_EXECUTABLE}
                             ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_audio_trace_pcm_guard.py
                             --cc ${CMAKE_C_COMPILER})
            add_test(NAME gpu_gp0_history_guard_test
                     COMMAND ${Python3_EXECUTABLE}
                             ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gpu_gp0_history_guard.py
                             --cc ${CMAKE_C_COMPILER})
            add_test(NAME gpu_native_submission_test
                     COMMAND ${Python3_EXECUTABLE}
                             ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gpu_native_submission.py
                             --cc ${CMAKE_C_COMPILER})
            add_test(NAME gpu_native_dma_submission_test
                     COMMAND ${Python3_EXECUTABLE}
                             ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_dma_gpu_list_cpu_hold.py
                             --cc ${CMAKE_C_COMPILER})
            if(CMAKE_GENERATOR MATCHES "Ninja")
                add_test(NAME build_manifest_test
                         COMMAND ${Python3_EXECUTABLE}
                                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_build_manifest.py
                                 --cmake ${CMAKE_COMMAND}
                                 --cc ${CMAKE_C_COMPILER}
                                 --cxx ${CMAKE_CXX_COMPILER}
                                 --ninja ${CMAKE_MAKE_PROGRAM})
            endif()
            add_test(NAME debug_input_route_test
                     COMMAND ${Python3_EXECUTABLE}
                             ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_debug_input_route.py
                             --cc ${CMAKE_C_COMPILER})
            add_test(NAME capture_exit_replay_test
                     COMMAND ${Python3_EXECUTABLE}
                             ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_capture_exit_replay.py
                             --cc ${CMAKE_C_COMPILER})
            add_test(NAME memory_debug_trace_guard_test
                     COMMAND ${Python3_EXECUTABLE}
                             ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_memory_debug_trace_guard.py
                             --cc ${CMAKE_C_COMPILER})
            add_test(NAME memory_byte_recorder_test
                     COMMAND ${Python3_EXECUTABLE}
                             ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_memory_byte_recorder.py
                             --cc ${CMAKE_C_COMPILER})
            # The frame-trace record path must stay allocation- and IO-free, or
            # it perturbs the frame it measures and no functional test notices.
            add_test(NAME frame_trace_guard_test
                     COMMAND ${Python3_EXECUTABLE}
                             ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_frame_trace_guard.py)
        endif()
        add_test(NAME fntrace_c_linkage_test COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fntrace_c_linkage.py)
        add_test(NAME depth24_present_hold_vblank_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_depth24_present_hold_vblank.py)
        add_test(NAME netplay_load_apply_flow_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_netplay_load_apply_flow.py)
        add_test(NAME restore_edge_irq_check_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_restore_edge_irq_check.py)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            add_test(NAME netplay_test_input_test
                     COMMAND ${Python3_EXECUTABLE}
                             ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_netplay_test_input.py
                             --compiler ${CMAKE_CXX_COMPILER})
        endif()
        if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
              add_test(NAME netplay_lan_rtt_wiring_test
                       COMMAND ${Python3_EXECUTABLE}
                               ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_netplay_lan_rtt_wiring.py
                               --compiler ${CMAKE_CXX_COMPILER})
            add_test(NAME netplay_rb_session_reset_test
                     COMMAND ${Python3_EXECUTABLE}
                             ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_netplay_rb_session_reset.py
                             --compiler ${CMAKE_C_COMPILER})
            if(PSXRECOMP_TEST_HAS_RBENGINE)
                if(TARGET recomp_net)
                    add_test(NAME netplay_delay_admit_test
                             COMMAND ${Python3_EXECUTABLE}
                                     ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_netplay_delay_admit.py
                                     --compiler ${CMAKE_C_COMPILER}
                                     --recomp-net ${_RNET_ROOT}
                                     --library $<TARGET_FILE:recomp_net>)
                endif()
                add_test(NAME netplay_commit_lineage_test
                         COMMAND ${Python3_EXECUTABLE}
                                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_netplay_commit_lineage.py
                                 --compiler ${CMAKE_C_COMPILER}
                                 --recomp-net ${_RNET_ROOT})
                add_test(NAME netplay_seal_prediction_test
                         COMMAND ${Python3_EXECUTABLE}
                                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_netplay_seal_prediction.py
                                 --compiler ${CMAKE_C_COMPILER}
                                 --recomp-net ${_RNET_ROOT})
                add_test(NAME netplay_begin_ownership_test
                         COMMAND ${Python3_EXECUTABLE}
                                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_netplay_begin_ownership.py
                                 --compiler ${CMAKE_C_COMPILER})
                add_test(NAME netplay_snapshot_resume_test
                         COMMAND ${Python3_EXECUTABLE}
                                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_netplay_snapshot_resume.py
                                 --compiler ${CMAKE_C_COMPILER})
                add_test(NAME netplay_joint_recovery_test
                         COMMAND ${Python3_EXECUTABLE}
                                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_netplay_joint_recovery.py
                                 --compiler ${CMAKE_C_COMPILER})
                # Multi-seat Verify with a lost POST (#636): production Verify
                # code, controlled clock and lossy transport.
                add_test(NAME netplay_rb_verify_lost_post_test
                         COMMAND ${Python3_EXECUTABLE}
                                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_netplay_rb_verify_lost_post.py
                                 --compiler ${CMAKE_C_COMPILER}
                                 --recomp-net ${_RNET_ROOT})
            endif()
            add_test(NAME overlay_abi_message_test COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_overlay_abi_message.py --cc ${CMAKE_C_COMPILER})
            add_test(NAME overlay_retry_c11_test COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_overlay_retry_c11.py --compiler ${CMAKE_C_COMPILER})
        endif()
        add_test(NAME setup_bios_assets_test COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_setup_bios_assets.py)
        add_test(NAME cli_generate_bios_profile_test COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cli_generate_bios_profile.py)
        add_test(NAME compile_overlays_publish_marker_test COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_compile_overlays_publish_marker.py)
        add_test(NAME compile_overlays_captures_retry_test COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_compile_overlays_captures_retry.py)
        add_test(NAME compile_overlays_first_load_test COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../tools/tests/test_compile_overlays_first_load.py)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            add_test(NAME launch_disc_path_test COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_launch_disc_path.py --compiler ${CMAKE_CXX_COMPILER})
            add_test(NAME persisted_settings_paths_test COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_persisted_settings_paths.py --compiler ${CMAKE_CXX_COMPILER})
        endif()
        add_test(NAME disc_picker_ascii_test COMMAND ${Python3_EXECUTABLE}
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_disc_picker_ascii.py)
        add_test(NAME host_input_focus_guards_test COMMAND ${Python3_EXECUTABLE}
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_input_focus_guards.py)
        add_test(NAME gl_swap_self_heal_test COMMAND ${Python3_EXECUTABLE}
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_swap_self_heal.py
                 --cc ${CMAKE_C_COMPILER})
        add_test(NAME disc_companion_test COMMAND ${Python3_EXECUTABLE} ${PSXRECOMP_ROOT}/tools/tests/test_disc_companion.py)
        add_test(NAME probe_boot_subdir_test COMMAND ${Python3_EXECUTABLE} ${PSXRECOMP_ROOT}/tools/tests/test_probe_boot_subdir.py)
        add_test(NAME sbi_registry_test COMMAND ${Python3_EXECUTABLE} ${PSXRECOMP_ROOT}/tools/tests/test_sbi_registry.py)
        add_test(NAME perf_campaign_test COMMAND ${Python3_EXECUTABLE} ${PSXRECOMP_ROOT}/tools/tests/test_perf_campaign.py)
        add_test(NAME perf_host_test COMMAND ${Python3_EXECUTABLE} ${PSXRECOMP_ROOT}/tools/tests/test_perf_host.py)
        if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
            add_test(NAME missing_sbi_reason_test COMMAND ${Python3_EXECUTABLE}
                ${PSXRECOMP_ROOT}/tools/tests/test_missing_sbi_reason.py
                --cxx ${CMAKE_CXX_COMPILER})
        endif()
        add_test(NAME host_pacing_policy_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_pacing_policy.py
                         --cmake ${CMAKE_COMMAND} --cc ${CMAKE_C_COMPILER}
                         --generator "${CMAKE_GENERATOR}"
                         --make-program "${CMAKE_MAKE_PROGRAM}")
        add_test(NAME present_skip_cadence_guard_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_present_skip_cadence_guard.py)
        add_test(NAME mod_bezel_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mod_bezel.py)
        add_test(NAME mod_fps_counter_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mod_fps_counter.py
                         --cxx ${CMAKE_CXX_COMPILER})
        add_test(NAME rewind_toggle_combo_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_rewind_toggle_combo.py)
        add_test(NAME savestate_status_protocol_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_savestate_status_protocol.py)
        add_test(NAME overlay_region_floor_config_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_overlay_region_floor_config.py)
        add_test(NAME screenshot_hires_pitch_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_screenshot_hires_pitch.py)
        add_test(NAME gl_depth24_upload_order_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gl_depth24_upload_order.py)
        add_test(NAME pal_cadence_host_refresh_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_pal_cadence_host_refresh.py)
        add_test(NAME mixed_refresh_display_cadence_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mixed_refresh_display_cadence.py)
        add_test(NAME cdrom_lid_integration_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cdrom_lid_integration.py)
        add_test(NAME cdrom_audio_disc_read_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cdrom_audio_disc_read.py
                         ${CMAKE_C_COMPILER} ${CMAKE_CURRENT_BINARY_DIR}/audio-disc-read)
        add_test(NAME bios_registry_zero_entry_guard_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_bios_registry_zero_entry.py)
        add_test(NAME game_runtime_bios_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_game_runtime_bios.py)
        # Exercises runtime/psx_check_mod_catalog.cmake -- the build-time guard
        # that fails a build when a title's mod packages land in the legacy
        # mods/packages layout instead of mods/bundled (bead beads-eio.3.101).
        # Needs the cmake executable, since the guard is a cmake -P script.
        add_test(NAME mod_catalog_layout_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mod_catalog_layout.py
                         --cmake ${CMAKE_COMMAND})
        # psxrecomp_add_game_runtime(... PGXP): the real function body under
        # cmake -P, forwarding the hook-flavor option for the title's one
        # runtime (docs/ENHANCEMENTS.md G1.11).
        add_test(NAME game_runtime_pgxp_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_game_runtime_pgxp.py
                         --cmake ${CMAKE_COMMAND})
        # The same real body: every argument reaches the runtime target as
        # what it is (EXTRAS_SOURCES compiled once, forwarded keywords keep
        # their values) wherever the title writes it, recomp-ui on or off.
        add_test(NAME game_runtime_keyword_forwarding_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_game_runtime_keyword_forwarding.py
                         --cmake ${CMAKE_COMMAND})
        add_test(NAME game_runtime_memcard_slots_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_game_runtime_memcard_slots.py
                         --cmake ${CMAKE_COMMAND})
        # tools/mod_channel_filter.py strips developer features from a staged
        # catalog; every entry that served one ([[requirement]] included) must
        # leave with it.
        add_test(NAME mod_channel_filter_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${PSXRECOMP_ROOT}/tools/tests/test_mod_channel_filter.py)
        # The overlay cache tag may be formatted in exactly two files. Three
        # release packagers hand-built it instead, the flavor-suffix fix reached
        # one of them, and the other two could not stage a matching Linux cache
        # at all -- Tomba 2 v0.0.9 shipped with no AppImage as a result.
        # bead beads-eio.3.102. This test is also the SHARED check a title's own
        # suite runs against its own tree (pass --root <repo>), so the rule has
        # one implementation like the staging it guards.
        add_test(NAME packagers_never_format_cache_tag_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_packagers_never_format_cache_tag.py)
        # Behavioural half of the same bead: tools/release_stage.py must select
        # shards by the tag DIRECTORY's identity (the old `-path "*/<tag>/*"`
        # substring match rejected the real ..._f0 directory and staged zero),
        # must never ship .abi_<tag>.ok / .c / .pair-lock, and must fail rather
        # than warn on an empty selection. Hermetic: synthetic cache trees, no
        # recompiler or captures needed.
        add_test(NAME release_stage_cache_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_release_stage_cache.py)
        # A python.org Python on macOS has no root certificates until the user
        # runs its "Install Certificates" script; downloads must still work.
        add_test(NAME https_roots_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_https_roots.py)
        add_test(NAME package_appimage_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_package_appimage.py)
        if(NOT CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
            set_tests_properties(package_appimage_test PROPERTIES DISABLED TRUE)
        endif()
        # Overlay shards and BIOS modules are compiled for the RUNTIME's
        # architecture: an x86_64 macOS runtime under Rosetta used to get arm64
        # shards (arm64-only Xcode clang, no -arch) in its macos-x64 cache and
        # ran every overlay interpreted. Pins the PSX_OVERLAY_ARCH_ABI handoff
        # (autocompile.c), -arch on macOS, the refusal when the Python cannot
        # load the runtime's architecture, and unchanged Windows/Linux commands;
        # with a real cc it builds and loads each slice this Mac can run.
        add_test(NAME overlay_compile_arch_test
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_overlay_compile_arch.py
                         --cc ${CMAKE_C_COMPILER})
    endif()

    # Full card protocol regression: read, write, address echo, per-slot state,
    # pad interruption, terminal ACK behavior and persistent FLAG semantics.
    add_executable(sio_card_protocol_test
        tests/test_sio_card_protocol.c
        src/sio.c
        src/memcard.c)
    target_include_directories(sio_card_protocol_test PRIVATE include src)
    # Runs in a build-tree scratch dir, NOT in tests/: the test writes
    # test_dir/card1.mcd relative to the working directory (self-provisioning it
    # via mkdir if absent), and tests/test_dir/card1.mcd is a TRACKED fixture —
    # running it from tests/ overwrites that file and leaves the repo dirty.
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/sio_card_protocol_scratch)
    add_test(NAME sio_card_protocol_test COMMAND sio_card_protocol_test
             WORKING_DIRECTORY
                 ${CMAKE_CURRENT_BINARY_DIR}/sio_card_protocol_scratch)

    # POSIX-only: dlopen()s a fixture .so out of a synthetic cache tree, so it
    # cannot link under MinGW/MSVC (-ldl). run_overlay_posix_test.sh already
    # stages the cache tree, builds the fixture and the test, and runs it — so
    # register THAT rather than reimplementing its fixture staging here.
    if(UNIX)
        find_program(BASH_EXECUTABLE bash)
        if(BASH_EXECUTABLE)
            add_test(NAME overlay_posix_test
                     COMMAND ${BASH_EXECUTABLE}
                             ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_overlay_posix_test.sh)
        else()
            message(STATUS "overlay_posix_test: bash not found - skipped")
        endif()
    endif()
endif()

# ---- test-registration completeness guard (must stay LAST) ------------------
# Fails configure if a file in runtime/tests/ or recompiler/tests/ is neither
# registered as a test nor listed as a deliberate exception. See the module
# header for the rot story this exists to prevent.
include(${CMAKE_CURRENT_SOURCE_DIR}/check_test_registration.cmake)
psxrecomp_check_all_tests_registered()

if(NOT MSVC)
    psxrecomp_add_runtime_target(psx-oracle
        ORACLE
        DEBUG_PORT 4371
        WINDOW_TITLE "psxrecomp - Oracle"
        DEFAULT_BIOS_PATH "${PSXRECOMP_ROOT}/bios/SCPH1001.BIN"
    )
endif()

# ---- psx-beetle target (Beetle PSX libretro standalone; MinGW, Linux, macOS) ----
#
# Standalone binary that runs Beetle PSX (mednafen-psx libretro core) with
# a debug server exposing the SAME wire-protocol commands as psx-runtime,
# on its own port (default 4382, set in beetle_main.cpp; --port N). No recomp
# code linked.
#
# Requires beetle-psx with the docs/beetle_*.patch hooks, built via:
#   cd beetle-psx && make platform=mingw_x86_64 STATIC_LINKING=1 HAVE_LIGHTREC=0
# (platform=unix on Linux, platform=osx on macOS; there the archive is named
# mednafen_psx_libretro.so/.dylib; copy it to libmednafen_psx.a). Recipes:
# docs/beetle-linux.md, docs/beetle-macos.md.

set(BEETLE_LIB "${CMAKE_SOURCE_DIR}/../beetle-psx/libmednafen_psx.a")

if(NOT MSVC AND EXISTS "${BEETLE_LIB}")
    message(STATUS "psx-beetle: found ${BEETLE_LIB}")

    set(BEETLE_DIR "${CMAKE_SOURCE_DIR}/../beetle-psx")
    set(LRC "${BEETLE_DIR}/libretro-common")
    set(LIBRETRO_COMMON_SOURCES
        ${LRC}/streams/file_stream.c
        ${LRC}/streams/file_stream_transforms.c
        ${LRC}/vfs/vfs_implementation.c
        ${LRC}/file/file_path.c
        ${LRC}/compat/compat_strl.c
        ${LRC}/compat/fopen_utf8.c
        ${LRC}/compat/compat_posix_string.c
        ${LRC}/string/stdstring.c
        ${LRC}/lists/string_list.c
        ${LRC}/encodings/encoding_utf.c
        ${LRC}/time/rtime.c
        ${LRC}/rthreads/rthreads.c
        ${LRC}/memmap/memalign.c
        ${LRC}/hash/rhash.c
    )

    add_executable(psx-beetle
        src/beetle_main.cpp
        src/beetle_libretro.cpp
        src/beetle_debug_server.c
        src/frame_pacing.c
        src/host_time.c
        src/parity_trace.c
        src/device_trace.c
        src/audio_trace.c
        ${LIBRETRO_COMMON_SOURCES}
    )

    target_include_directories(psx-beetle PRIVATE
        include
        ${PSX_SDL_INCLUDE_DIRS}
        ${CMAKE_SOURCE_DIR}/../beetle-psx/libretro-common/include
        ${CMAKE_SOURCE_DIR}/../beetle-psx
    )

    target_compile_definitions(psx-beetle PRIVATE
        PSX_BEETLE_BUILD=1
        DEFAULT_DEBUG_PORT=4380
        $<$<BOOL:${PSX_SDL3}>:PSX_SDL3=1>
    )
    if(NOT PSX_DEBUG_TOOLS)
        target_compile_definitions(psx-beetle PRIVATE PSX_NO_DEBUG_TOOLS=1)
    endif()

    target_link_libraries(psx-beetle PRIVATE
        "${BEETLE_LIB}"
        ${PSX_SDL_LIBRARIES}
    )

    if(WIN32 OR MINGW)
        target_link_libraries(psx-beetle PRIVATE ws2_32 -lpthread)
    endif()

    if(MINGW)
        target_link_options(psx-beetle PRIVATE -Wl,--stack,67108864)
    endif()
elseif(NOT MSVC)
    message(STATUS "psx-beetle: libmednafen_psx.a not found - skipping psx-beetle")
endif()

# Fixtures compiling the real mod runtime also need its read-only installer.
# Symbols the real sio.c needs that its standalone tests do not all bring. One
# symbol group per archive member: a test's own definition always wins.
if(BUILD_TESTING)
    add_library(sio_test_stubs STATIC
        tests/sio_stubs/latency_ring_stub.c
        tests/sio_stubs/host_read_stub.c
        tests/sio_stubs/memcard_debug_stub.c)
    target_include_directories(sio_test_stubs PRIVATE include)
    foreach(fixture
            sio_dualshock_p2_p3_test sio_dualshock_config_replies_test
            sio_card_irq_integrity_test sio_digital_command_test
            sio_digital_command_multitap_test sio_digital_command_dual_multitap_test
            sio_port_swap_1p_test sio_port_swap_2p_test sio_port_swap_5p_test
            sio_dualshock_rumble_test sio_jogcon_protocol_test
            sio_guncon_p2_test sio_guncon_p5_test sio_mouse_p2_test sio_mouse_p5_test
            sio_negcon_protocol_test sio_negcon_protocol_multitap_test
            psx_pad_apply_test sio_spu_istat_ownership_test sio_card_protocol_test)
        if(TARGET ${fixture})
            target_link_libraries(${fixture} PRIVATE sio_test_stubs)
        endif()
    endforeach()
endif()
if(BUILD_TESTING)
    foreach(fixture pgxp_session_test pgxp_session_hooks_test mod_runtime_test netplay_view_mods_test mod_runtime_cache_test mod_resident_test)
        target_sources(${fixture} PRIVATE src/texture_pack_install.cpp src/hashed_texture_pack.cpp tests/texture_install_stb.cpp)
        target_link_libraries(${fixture} PRIVATE psx_texture_image_decode psx_texture_preload Threads::Threads)
    endforeach()
endif()

if(BUILD_TESTING)
    add_executable(audio_catchup_test tests/test_audio_catchup.c)
    target_include_directories(audio_catchup_test PRIVATE include)
    add_test(NAME audio_catchup_test COMMAND audio_catchup_test)
    add_executable(audio_sink_resume_test tests/test_audio_sink_resume.c)
    target_include_directories(audio_sink_resume_test PRIVATE src)
    target_link_libraries(audio_sink_resume_test PRIVATE recomp-audio::core)
    if(NOT WIN32)
        target_link_libraries(audio_sink_resume_test PRIVATE m)
    endif()
    add_test(NAME audio_sink_resume_test COMMAND audio_sink_resume_test)
endif()

# Focused GPUSTAT fixture: whole-program optimization discards unused renderer paths.
if(BUILD_TESTING AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
    add_executable(gpu_texture_disable_status_test tests/test_gpu_texture_disable_status.c)
    target_include_directories(gpu_texture_disable_status_test PRIVATE include)
    target_compile_definitions(gpu_texture_disable_status_test PRIVATE PSX_ENABLE_BLOCK_CYCLES=1 PSX_NO_DEBUG_TOOLS=1)
    target_compile_options(gpu_texture_disable_status_test PRIVATE -O2 -fwhole-program)
    if(NOT WIN32)
        target_link_libraries(gpu_texture_disable_status_test PRIVATE m)
    endif()
    add_test(NAME gpu_texture_disable_status_test COMMAND gpu_texture_disable_status_test)
    # GPUREAD after a VRAM-to-CPU transfer and the GP1(10h) info latch.
    add_executable(gpu_gpuread_latch_test tests/test_gpu_gpuread_latch.c)
    target_include_directories(gpu_gpuread_latch_test PRIVATE include)
    target_compile_definitions(gpu_gpuread_latch_test PRIVATE PSX_ENABLE_BLOCK_CYCLES=1 PSX_NO_DEBUG_TOOLS=1)
    target_compile_options(gpu_gpuread_latch_test PRIVATE -O2 -fwhole-program)
    if(NOT WIN32)
        target_link_libraries(gpu_gpuread_latch_test PRIVATE m)
    endif()
    add_test(NAME gpu_gpuread_latch_test COMMAND gpu_gpuread_latch_test)
endif()

# Focused memory-map fixture: whole-program optimization discards unused device paths.
if(BUILD_TESTING AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
    add_executable(memory_cd_register_mirror_test tests/test_memory_cd_register_mirror.c)
    target_include_directories(memory_cd_register_mirror_test PRIVATE include)
    target_compile_definitions(memory_cd_register_mirror_test PRIVATE PSX_ENABLE_BLOCK_CYCLES=1 PSX_NO_DEBUG_TOOLS=1)
    target_compile_options(memory_cd_register_mirror_test PRIVATE -O2 -fwhole-program)
    add_test(NAME memory_cd_register_mirror_test COMMAND memory_cd_register_mirror_test)
endif()

# Compatibility reader/parser targets use the shared implementation too.
get_property(_shared_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_target IN LISTS _shared_targets)
  get_target_property(_sources ${_target} SOURCES)
  if("${_sources}" MATCHES "(frame_pacing|host_deadline)[.]c")
    target_link_libraries(${_target} PRIVATE retro-runtime::presentation)
  endif()
  if("${_sources}" MATCHES "(playtest_diagnostics|diagnostic_writer|diagnostic_telemetry)")
    target_link_libraries(${_target} PRIVATE recomp-diagnostics-core::core)
  endif()
  if("${_sources}" MATCHES "mod_runtime[.]cpp")
    target_link_libraries(${_target} PRIVATE recomp-mod-core::core)
  elseif("${_sources}" MATCHES "psx_sha256[.]c")
    target_link_libraries(${_target} PRIVATE recomp-mod-core::hash)
  endif()
  if("${_sources}" MATCHES "memcard[.]c|memcard_files|boot_state|portable_save_states|capture_writer|tas_checkpoint_roundtrip|netplay_capture_ring|atomic_file_write|config_loader[.]cpp")
    target_link_libraries(${_target} PRIVATE recomp-persistence-core::core)
  endif()
  if("${_sources}" MATCHES "(iso_reader|cue_sheet)[.]cpp")
    target_link_libraries(${_target} PRIVATE recomp-image-core::core)
  endif()
endforeach()
