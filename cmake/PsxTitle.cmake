# Shared title entry. A title supplies title.toml, game data, and its hooks.
include_guard(GLOBAL)
get_filename_component(PSXRECOMP_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

function(psxrecomp_add_title)
    find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
    set(_data "${CMAKE_CURRENT_SOURCE_DIR}/title.toml")
    set(_configured "${CMAKE_CURRENT_BINARY_DIR}/psx-title/data.cmake")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${_data}" "${CMAKE_CURRENT_SOURCE_DIR}/game.toml"
        "${PSXRECOMP_ROOT}/tools/title_project.py")
    execute_process(COMMAND "${Python3_EXECUTABLE}"
        "${PSXRECOMP_ROOT}/tools/title_project.py"
        --project-root "${CMAKE_CURRENT_SOURCE_DIR}" --cmake "${_configured}"
        RESULT_VARIABLE _result COMMAND_ERROR_IS_FATAL ANY)
    include("${_configured}")

    set(CMAKE_C_STANDARD 99)
    set(CMAKE_CXX_STANDARD 20)
    include("${PSXRECOMP_ROOT}/cmake/PsxBuild.cmake")
    if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        set(CMAKE_BUILD_TYPE Debug CACHE STRING "Quick local build" FORCE)
    endif()
    set(PSX_SETUP_WIZARD ON CACHE BOOL "Original-disc picker and shared preparation")
    set(PSXRECOMP_BIOS_STEMS OpenBIOS CACHE STRING "Stable compiled OpenBIOS")
    set(PSX_NETPLAY "${PSXT_NETPLAY}" CACHE BOOL "Title-supported netplay")
    set(PSX_MOD_SESSION_RESOURCES "${PSXT_SESSION_RESOURCES}")
    if(DEFINED PSXT_BUILTIN_MODS)
        set(PSX_BUILTIN_MOD_ALLOWLIST ${PSXT_BUILTIN_MODS})
    endif()
    include("${PSXRECOMP_ROOT}/runtime/runtime.cmake")
    set(_options ENABLE_SETUP_WIZARD)
    if(PSXT_NETPLAY)
        list(APPEND _options ENABLE_NETPLAY_IF_PRESENT)
    endif()
    if(PSXT_PGXP)
        list(APPEND _options PGXP)
    endif()
    foreach(_dependency IN LISTS PSXT_FIND_PACKAGES)
        find_package(${_dependency} REQUIRED)
    endforeach()
    psxrecomp_add_game_runtime(psx-runtime ${_options}
        EXE_NAME "${PSXT_EXECUTABLE}"
        WINDOW_TITLE "${PSXT_WINDOW_TITLE}"
        DEFAULT_GAME_CONFIG_PATH "${PSXT_GAME_CONFIG}"
        MAX_PLAYERS "${PSXT_PLAYERS}"
        VERSION_FILE "${CMAKE_CURRENT_SOURCE_DIR}/VERSION"
        LAUNCHER_BOXART "${CMAKE_CURRENT_SOURCE_DIR}/${PSXT_COVER}"
        APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/${PSXT_ICON}"
        PRELOADED_MODS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/${PSXT_PRELOADED_MODS}"
        NETPLAY_LOBBY_URL "${PSXT_LOBBY_URL}"
        GEN_MARKER "${PSXT_DISPATCH}"
        GEN_FULL_FALLBACK "${PSXT_FULL_FALLBACK}"
        GEN_FULL_GLOB "${PSXT_FULL_GLOB}"
        CODEGEN_SETUP_SOURCES "${CMAKE_CURRENT_BINARY_DIR}/psx-title/setup.c"
        NATIVE_IDLE_WAIT_SITES ${PSXT_NATIVE_IDLE_WAIT_SITES}
        EXCLUDE_BUILTIN_MODS
            psx.enhancement.cd-speed psx.enhancement.fast-loading ${PSXT_EXCLUDED_BUILTIN_MODS}
        EXTRAS_SOURCES ${PSXT_HOOK_SOURCES})
    set_property(TARGET psx-runtime PROPERTY PSX_MOD_SESSION_RESOURCES "${PSXT_SESSION_RESOURCES}")
    if(PSXT_SESSION_RESOURCES)
        target_compile_definitions(psx-runtime PRIVATE PSX_MOD_SESSION_RESOURCES=1)
    endif()
    target_include_directories(psx-runtime PRIVATE ${PSXT_INCLUDE_DIRECTORIES})
    target_compile_definitions(psx-runtime PRIVATE ${PSXT_DEFINITIONS})
    if(PSXT_BUILD_MANIFEST)
        include("${PSXRECOMP_ROOT}/cmake/psx_build_manifest.cmake")
        get_filename_component(_tool_bin "${CMAKE_C_COMPILER}" DIRECTORY)
        get_filename_component(_tool_root "${_tool_bin}/.." ABSOLUTE)
        psxrecomp_build_manifest(psx-runtime PYTHON "${Python3_EXECUTABLE}"
            ROOTS "game=${CMAKE_CURRENT_SOURCE_DIR}" "build=${CMAKE_CURRENT_BINARY_DIR}"
                "sdk=${PSXRECOMP_ROOT}" "toolchain=${_tool_root}"
            INPUTS "${CMAKE_CURRENT_SOURCE_DIR}/title.toml" "${CMAKE_CURRENT_SOURCE_DIR}/game.toml"
                "${PSXRECOMP_ROOT}/third_party/deps.manifest"
            HEADER_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/src" "${PSXRECOMP_ROOT}/runtime/include")
    endif()
    if(PSXT_LINK_LIBRARIES)
        target_link_libraries(psx-runtime PRIVATE ${PSXT_LINK_LIBRARIES})
    endif()
    if(PSXT_DISABLED_MODS)
        list(JOIN PSXT_DISABLED_MODS "," _disabled)
        target_compile_definitions(psx-runtime PRIVATE "PSX_MOD_DISABLED_PACKAGES=\"${_disabled}\"")
    endif()
    if(PSXT_WIDESCREEN_MOD)
        set_property(SOURCE "${RECOMP_UI_ROOT}/src/common/backends/imgui/launcher_imgui.cpp"
            APPEND PROPERTY COMPILE_DEFINITIONS
            "RECOMP_UI_DISPLAY_WIDESCREEN_PACKAGE=\"${PSXT_WIDESCREEN_MOD}\""
            "RECOMP_UI_PINNED_MOD_GROUP=\"Display\"")
    endif()
    include("${PSXRECOMP_ROOT}/runtime/playtest_diagnostics.cmake")
    if(PSXT_ADVANCED_MOD_PREFIX)
        set_property(SOURCE "${RECOMP_UI_ROOT}/src/common/backends/imgui/launcher_imgui.cpp"
            APPEND PROPERTY COMPILE_DEFINITIONS
            "RECOMP_UI_ADVANCED_MOD_PREFIX=\"${PSXT_ADVANCED_MOD_PREFIX}\""
            "RECOMP_UI_ADVANCED_MOD_LABEL=\"${PSXT_ADVANCED_MOD_LABEL}\"")
    endif()
    if(PSXT_LAUNCHER_ART AND IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/${PSXT_LAUNCHER_ART}")
        add_custom_command(TARGET psx-runtime POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/${PSXT_LAUNCHER_ART}"
                "$<TARGET_FILE_DIR:psx-runtime>" VERBATIM)
    endif()
    psxrecomp_add_playtest_diagnostics(psx-runtime GAME_ID "${PSXT_ID}"
        MOD_ID "${PSXT_DIAGNOSTICS_ID}" NO_OSD)
    foreach(_configuration game.toml game_options.toml)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_configuration}")
            add_custom_command(TARGET psx-runtime POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CMAKE_CURRENT_SOURCE_DIR}/${_configuration}"
                    "$<TARGET_FILE_DIR:psx-runtime>/${_configuration}" VERBATIM)
        endif()
    endforeach()
endfunction()
