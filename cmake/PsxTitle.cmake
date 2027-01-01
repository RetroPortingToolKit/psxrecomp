# Shared title entry. A title supplies title.toml, game data, and its hooks.
include_guard(GLOBAL)
get_filename_component(PSXRECOMP_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

# Titles with compressed content imports share the same decoder in both
# the launcher and any standalone import tools.
function(psxrecomp_use_compression target)
    if(NOT TARGET recomp-compression::static)
        set(RECOMP_COMPRESSION_BUILD_STATIC ON)
        add_subdirectory("${PSXRECOMP_ROOT}/external/shared-cores/recomp-compression-core"
                         "${CMAKE_CURRENT_BINARY_DIR}/recomp-compression")
    endif()
    target_link_libraries(${target} PRIVATE recomp-compression::static)
endfunction()

function(_psx_title_scope_manifest target)
    get_target_property(_definitions ${target} COMPILE_DEFINITIONS)
    list(FILTER _definitions EXCLUDE REGEX "^PSX_BUILD_MANIFEST_CONFIG=")
    set_property(TARGET ${target} PROPERTY COMPILE_DEFINITIONS "${_definitions}")
endfunction()

function(_psxrecomp_add_title_target manifest)
    include("${PSXRECOMP_ROOT}/cmake/PsxBuild.cmake")
    find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
    set(_data "${CMAKE_CURRENT_SOURCE_DIR}/${manifest}")
    get_filename_component(_manifest_name "${manifest}" NAME_WE)
    set(_configured "${CMAKE_CURRENT_BINARY_DIR}/psx-title/${_manifest_name}.cmake")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${_data}" "${CMAKE_CURRENT_SOURCE_DIR}/game.toml"
        "${PSXRECOMP_ROOT}/external/shared-cores/recomp-platform-core/recomp_project.py"
        "${PSXRECOMP_ROOT}/tools/title_project.py"
        "${PSXRECOMP_ROOT}/tools/title_build_data.py")
    execute_process(COMMAND "${Python3_EXECUTABLE}"
        "${PSXRECOMP_ROOT}/tools/title_project.py"
        --project-root "${CMAKE_CURRENT_SOURCE_DIR}" --manifest "${manifest}" --cmake "${_configured}"
        --profile "${PSX_EXECUTION_PROFILE}"
        RESULT_VARIABLE _result COMMAND_ERROR_IS_FATAL ANY)
    include("${_configured}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/${PSXT_GAME_CONFIG}")
    set(_target "${PSXT_TARGET}")
    set(PSX_TITLE_VARIANTS ${PSXT_VARIANTS} PARENT_SCOPE)
    if(PSXT_ENABLED_OPTION)
        option(${PSXT_ENABLED_OPTION} "Build this declared regional title" ON)
        if(NOT ${PSXT_ENABLED_OPTION})
            return()
        endif()
    endif()
    execute_process(COMMAND "${Python3_EXECUTABLE}"
        "${PSXRECOMP_ROOT}/tools/title_project.py"
        --project-root "${CMAKE_CURRENT_SOURCE_DIR}" --manifest "${manifest}"
        --cmake "${_configured}" --profile "${PSX_EXECUTION_PROFILE}"
        --prepare COMMAND_ERROR_IS_FATAL ANY)
    include("${_configured}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${PSXT_CONFIGURE_INPUTS})
    foreach(_glob IN LISTS PSXT_HOOK_GLOBS)
        file(GLOB _hook_inputs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${_glob}")
    endforeach()

    set(CMAKE_C_STANDARD 99)
    set(CMAKE_CXX_STANDARD 20)
    include("${PSXRECOMP_ROOT}/cmake/PsxBuild.cmake")
    if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        set(CMAKE_BUILD_TYPE Debug CACHE STRING "Quick local build" FORCE)
    endif()
    set(PSX_SETUP_WIZARD OFF CACHE BOOL "Deprecated player build wizard" FORCE)
    if(NOT DEFINED PSXT_BIOS_STEMS)
        set(PSXT_BIOS_STEMS OpenBIOS SCPH1001)
    endif()
    set(PSXRECOMP_BIOS_STEMS "${PSXT_BIOS_STEMS}" CACHE STRING "Precompiled BIOS backends")
    set(PSX_NETPLAY "${PSXT_NETPLAY}" CACHE BOOL "Title-supported netplay")
    set(PSX_MOD_SESSION_RESOURCES "${PSXT_SESSION_RESOURCES}")
    if(DEFINED PSXT_MEMORY_CARD_MANAGER)
        set(PSX_MEMORY_CARD_MANAGER "${PSXT_MEMORY_CARD_MANAGER}")
    endif()
    if(DEFINED PSXT_WORKER_SAFE)
        set(PSX_LAUNCHER_MOD_COMMIT_WORKER_SAFE "${PSXT_WORKER_SAFE}")
    endif()
    if(DEFINED PSXT_BUILTIN_MODS)
        set(PSX_BUILTIN_MOD_ALLOWLIST ${PSXT_BUILTIN_MODS})
    endif()
    if(PSXT_LAUNCHER STREQUAL "external")
        set(PSX_RECOMP_UI OFF CACHE BOOL "This title declares an external launcher" FORCE)
    endif()
    include("${PSXRECOMP_ROOT}/runtime/runtime.cmake")
    if(PSX_BUILD_MODE STREQUAL "release" AND PSXT_RETAIL_BIOS_REQUIRED)
        set(_retail_backends ${_psxrt_bios_linked})
        list(REMOVE_ITEM _retail_backends OpenBIOS)
        if(NOT _retail_backends)
            message(FATAL_ERROR "This title requires retail BIOS, but this release links no retail BIOS backend")
        endif()
    endif()
    set(_options "")
    if(PSXT_RELEASE_TCP_DEBUG)
        list(APPEND _options TCP_DEBUG_RELEASE)
    endif()
    if(PSXT_RELEASE_DIAG_RINGS)
        list(APPEND _options DIAG_RINGS_RELEASE)
    endif()
    if(PSXT_NETPLAY)
        list(APPEND _options ENABLE_NETPLAY_IF_PRESENT)
    endif()
    if(PSXT_PGXP)
        list(APPEND _options PGXP)
    endif()
    if(PSX_EXECUTION_PROFILE STREQUAL "REFERENCE" AND DEFINED PSXT_REFERENCE_PGXP AND NOT PSXT_REFERENCE_PGXP)
        list(REMOVE_ITEM _options PGXP)
    endif()
    set(_mods "${CMAKE_CURRENT_SOURCE_DIR}/${PSXT_PRELOADED_MODS}")
    if(IS_ABSOLUTE "${PSXT_PRELOADED_MODS}")
        set(_mods "${PSXT_PRELOADED_MODS}")
    endif()
    if(PSXT_PRELOADED_MODS STREQUAL "NONE" OR
       (PSX_EXECUTION_PROFILE STREQUAL "REFERENCE" AND PSXT_REFERENCE_PRELOADED_MODS STREQUAL "NONE"))
        set(_mods NONE)
    endif()
    foreach(_dependency IN LISTS PSXT_FIND_PACKAGES)
        find_package(${_dependency} REQUIRED)
    endforeach()
    set(_static_overlay "")
    if(PSXT_STATIC_OVERLAYS)
        set(_static_overlay "${PSXT_GENERATED_DIR}/overlays_static.c")
    endif()
    set(_cover "${PSXRECOMP_ROOT}/assets/psxrecomp.png")
    if(PSXT_COVER)
        set(_cover "${CMAKE_CURRENT_SOURCE_DIR}/${PSXT_COVER}")
    endif()
    set(_icon "${PSXRECOMP_ROOT}/assets/psxrecomp.ico")
    if(PSXT_ICON)
        set(_icon "${CMAKE_CURRENT_SOURCE_DIR}/${PSXT_ICON}")
    endif()
    if(IS_ABSOLUTE "${PSXT_COVER}")
        set(_cover "${PSXT_COVER}")
    endif()
    get_filename_component(_runtime_config "${PSXT_GAME_CONFIG}" NAME)
    if(PSXT_RUNTIME_CONFIG_OVERRIDE)
        if(DEFINED ${PSXT_RUNTIME_CONFIG_OVERRIDE})
            set(_runtime_config "${${PSXT_RUNTIME_CONFIG_OVERRIDE}}")
        endif()
    endif()
    set(_excluded_mods ${PSXT_EXCLUDED_BUILTIN_MODS})
    if(PSX_PUBLIC_RELEASE OR PSX_BUILD_MODE STREQUAL "release")
        list(APPEND _excluded_mods psx.enhancement.cd-speed psx.enhancement.fast-loading)
    endif()
    psxrecomp_add_game_runtime(${_target} ${_options}
        EXE_NAME "${PSXT_EXECUTABLE}"
        WINDOW_TITLE "${PSXT_WINDOW_TITLE}"
        DEFAULT_GAME_CONFIG_PATH "${_runtime_config}"
        MAX_PLAYERS "${PSXT_PLAYERS}"
        VERSION_FILE "${CMAKE_CURRENT_SOURCE_DIR}/${PSXT_VERSION_FILE}"
        LAUNCHER_BOXART "${_cover}"
        APP_ICON "${_icon}"
        PRELOADED_MODS_DIR "${_mods}"
        NETPLAY_LOBBY_URL "${PSXT_LOBBY_URL}"
        GEN_MARKER "${PSXT_DISPATCH}"
        GEN_FULL_FALLBACK "${PSXT_FULL_FALLBACK}"
        GEN_FULL_GLOB "${PSXT_FULL_GLOB}"
        GAME_OVERLAY_STATIC_C "${_static_overlay}"
        NATIVE_IDLE_WAIT_SITES ${PSXT_NATIVE_IDLE_WAIT_SITES}
        EXCLUDE_BUILTIN_MODS ${_excluded_mods}
        EXTRAS_SOURCES ${PSXT_HOOK_SOURCES})
    if(PSX_DEBUG_TOOLS AND PSXT_DEBUG_HOOK_SOURCES)
        target_sources(${_target} PRIVATE ${PSXT_DEBUG_HOOK_SOURCES})
    endif()
    if(MSVC)
        foreach(_source IN LISTS PSXT_C11_ATOMIC_SOURCES)
            get_filename_component(_atomic_source "${_source}" ABSOLUTE
                BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
            set_property(SOURCE "${_atomic_source}" APPEND PROPERTY
                COMPILE_OPTIONS /std:c11 /experimental:c11atomics)
        endforeach()
    endif()
    if(PSXT_EXCLUDE_GENERATED_SOURCES)
        get_target_property(_sources ${_target} SOURCES)
        list(REMOVE_ITEM _sources ${PSXT_EXCLUDE_GENERATED_SOURCES})
        set_property(TARGET ${_target} PROPERTY SOURCES "${_sources}")
    endif()
    if(PSXT_IMPLEMENTATION_COUNT GREATER 0)
        math(EXPR _last_implementation "${PSXT_IMPLEMENTATION_COUNT}-1")
        foreach(_index RANGE 0 ${_last_implementation})
            psxrecomp_add_implementation(${_target}
                NAME "${PSXT_IMPL_${_index}_NAME}" CONTRACT "${PSXT_IMPL_${_index}_CONTRACT}"
                HLE_SOURCES ${PSXT_IMPL_${_index}_HLE_SOURCES}
                LLE_SOURCES ${PSXT_IMPL_${_index}_LLE_SOURCES}
                CONTRACT_FILES ${PSXT_IMPL_${_index}_CONTRACT_FILES})
        endforeach()
    endif()
    if(PSXT_GUEST_IMPLEMENTATION_COUNT GREATER 0)
        set(_implementation HLE)
        if(PSX_EXECUTION_PROFILE STREQUAL "REFERENCE")
            set(_implementation LLE)
        endif()
        math(EXPR _last_guest "${PSXT_GUEST_IMPLEMENTATION_COUNT}-1")
        foreach(_index RANGE 0 ${_last_guest})
            psxrecomp_select_guest_implementation(
                NAME "${PSXT_GUEST_IMPL_${_index}_NAME}" IMPLEMENTATION "${_implementation}"
                TARGETS ${_target} GENERATED_SOURCES ${PSXT_GUEST_IMPL_${_index}_GENERATED_SOURCES}
                SYMBOLS ${PSXT_GUEST_IMPL_${_index}_SYMBOLS}
                HLE_SOURCES ${PSXT_GUEST_IMPL_${_index}_HLE_SOURCES}
                REFERENCE_PREFIX "${PSXT_GUEST_IMPL_${_index}_REFERENCE_PREFIX}"
                SNAPSHOT_TAG "${PSXT_GUEST_IMPL_${_index}_SNAPSHOT_TAG}")
        endforeach()
    endif()
    set_property(TARGET ${_target} PROPERTY PSX_MOD_SESSION_RESOURCES "${PSXT_SESSION_RESOURCES}")
    if(PSXT_SESSION_RESOURCES)
        target_compile_definitions(${_target} PRIVATE PSX_MOD_SESSION_RESOURCES=1)
    endif()
    target_include_directories(${_target} PRIVATE ${PSXT_INCLUDE_DIRECTORIES})
    target_compile_definitions(${_target} PRIVATE ${PSXT_DEFINITIONS})
    if(PSXT_HOOK_DEFINITIONS AND PSXT_HOOK_SOURCES)
        set_property(SOURCE ${PSXT_HOOK_SOURCES} APPEND PROPERTY
            COMPILE_DEFINITIONS ${PSXT_HOOK_DEFINITIONS})
    endif()
    if(PSX_EXECUTION_PROFILE STREQUAL "REFERENCE")
        target_compile_definitions(${_target} PRIVATE ${PSXT_LLE_DEFINITIONS})
    else()
        target_compile_definitions(${_target} PRIVATE ${PSXT_HLE_DEFINITIONS})
    endif()
    if(PSXT_BUILD_MANIFEST)
        include("${PSXRECOMP_ROOT}/cmake/psx_build_manifest.cmake")
        get_filename_component(_tool_bin "${CMAKE_C_COMPILER}" DIRECTORY)
        get_filename_component(_tool_root "${_tool_bin}/.." ABSOLUTE)
        set(_roots "game=${CMAKE_CURRENT_SOURCE_DIR}" "build=${CMAKE_CURRENT_BINARY_DIR}"
            "sdk=${PSXRECOMP_ROOT}" "toolchain=${_tool_root}")
        set(_repositories game "${CMAKE_CURRENT_SOURCE_DIR}" sdk "${PSXRECOMP_ROOT}")
        set(_headers "${CMAKE_CURRENT_SOURCE_DIR}/src" "${PSXRECOMP_ROOT}/runtime/include")
        if(IS_DIRECTORY "${PSXT_GENERATED_DIR}")
            list(APPEND _headers "${PSXT_GENERATED_DIR}")
        endif()
        set(_provenance "${CMAKE_CURRENT_BINARY_DIR}/psx-title/provenance.json")
        foreach(_dependency RECOMP_UI_ROOT RECOMP_NET_ROOT RECOMP_RBENGINE_ROOT)
            if(${_dependency})
                list(APPEND _roots "${_dependency}=${${_dependency}}")
                list(APPEND _repositories "${_dependency}" "${${_dependency}}")
                foreach(_subdirectory src include)
                    if(IS_DIRECTORY "${${_dependency}}/${_subdirectory}")
                        list(APPEND _headers "${${_dependency}}/${_subdirectory}")
                    endif()
                endforeach()
            endif()
        endforeach()
        set(_provenance_args "")
        foreach(_root IN LISTS _roots)
            list(APPEND _provenance_args --root "${_root}")
        endforeach()
        list(LENGTH _repositories _repository_count)
        math(EXPR _last_repository "${_repository_count}-1")
        foreach(_index RANGE 0 ${_last_repository} 2)
            math(EXPR _next "${_index}+1")
            list(GET _repositories ${_index} _label)
            list(GET _repositories ${_next} _directory)
            list(APPEND _provenance_args --repository "${_label}=${_directory}")
        endforeach()
        add_custom_target(${_target}-build-provenance
            COMMAND "${Python3_EXECUTABLE}" "${PSXRECOMP_ROOT}/tools/build_provenance.py"
                --output "${_provenance}" --cache "${CMAKE_CURRENT_BINARY_DIR}/CMakeCache.txt"
                ${_provenance_args} BYPRODUCTS "${_provenance}" VERBATIM)
        file(GLOB _recipes CONFIGURE_DEPENDS "${PSXRECOMP_ROOT}/cmake/*.cmake"
            "${PSXRECOMP_ROOT}/runtime/*.cmake")
        psxrecomp_build_manifest(${_target} PYTHON "${Python3_EXECUTABLE}"
            ROOTS ${_roots}
            INPUTS "${CMAKE_CURRENT_SOURCE_DIR}/title.toml" "${CMAKE_CURRENT_SOURCE_DIR}/game.toml"
                "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt" "${PSXRECOMP_ROOT}/tools/build_provenance.py"
                "${PSXRECOMP_ROOT}/third_party/deps.manifest" "${_provenance}" ${_recipes}
            HEADER_DIRECTORIES ${_headers})
        set(_manifest_dir "${CMAKE_CURRENT_BINARY_DIR}/psx_build_manifest/${_target}$<$<BOOL:$<CONFIG>>:/$<CONFIG>>")
        foreach(_consumer "${PSXRECOMP_ROOT}/runtime/src/main.cpp" ${PSXT_MANIFEST_CONSUMERS})
            set_property(SOURCE "${_consumer}" APPEND PROPERTY COMPILE_DEFINITIONS
                "$<$<STREQUAL:$<TARGET_PROPERTY:NAME>,${_target}>:PSX_BUILD_MANIFEST_CONFIG=\"${_manifest_dir}/manifest.h\">")
        endforeach()
        cmake_language(EVAL CODE "cmake_language(DEFER CALL _psx_title_scope_manifest ${_target})")
        cmake_language(EVAL CODE "cmake_language(DEFER CALL add_dependencies ${_target}-build-manifest ${_target}-build-provenance)")
        if(TARGET ${_target}_app_icon)
            cmake_language(EVAL CODE "cmake_language(DEFER CALL add_dependencies ${_target}-build-manifest ${_target}_app_icon)")
        endif()
    endif()
    if(PSXT_COMPRESSION)
        psxrecomp_use_compression(${_target})
    endif()
    if(PSXT_LINK_LIBRARIES)
        target_link_libraries(${_target} PRIVATE ${PSXT_LINK_LIBRARIES})
    endif()
    set(_disabled_mods ${PSXT_DISABLED_MODS})
    if(NOT PSX_DEBUG_TOOLS)
        list(APPEND _disabled_mods ${PSXT_RELEASE_DISABLED_MODS})
    endif()
    if(_disabled_mods)
        list(JOIN _disabled_mods "," _disabled)
        target_compile_definitions(${_target} PRIVATE "PSX_MOD_DISABLED_PACKAGES=\"${_disabled}\"")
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
        add_custom_command(TARGET ${_target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/${PSXT_LAUNCHER_ART}"
                "$<TARGET_FILE_DIR:${_target}>" VERBATIM)
    endif()
    foreach(_directory IN LISTS PSXT_COPY_DIRECTORIES)
        add_custom_command(TARGET ${_target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/${_directory}"
                "$<TARGET_FILE_DIR:${_target}>/${_directory}" VERBATIM)
    endforeach()
    set(_diagnostic_options "")
    if(DEFINED PSXT_DIAGNOSTICS_OSD AND NOT PSXT_DIAGNOSTICS_OSD)
        list(APPEND _diagnostic_options NO_OSD)
    endif()
    if(_mods STREQUAL "NONE")
        # A deliberate reference build may omit the title's product catalog.
    elseif(PSXT_DIAGNOSTICS_CUSTOM)
        psxrecomp_playtest_diagnostics_defaults(${_target} MOD_ID "${PSXT_DIAGNOSTICS_ID}"
            RECORDING_FEATURE "${PSXT_DIAGNOSTICS_RECORDING_FEATURE}")
    else()
        psxrecomp_add_playtest_diagnostics(${_target} GAME_ID "${PSXT_ID}"
            MOD_ID "${PSXT_DIAGNOSTICS_ID}" ${_diagnostic_options})
    endif()
    set(_game_config "${CMAKE_CURRENT_SOURCE_DIR}/${PSXT_GAME_CONFIG}")
    if(PSXT_STAGED_GAME_CONFIG)
        set(_game_config "${PSXT_STAGED_GAME_CONFIG}")
    endif()
    add_custom_command(TARGET ${_target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_game_config}"
            "$<TARGET_FILE_DIR:${_target}>/${_runtime_config}" VERBATIM)
    if(PSXT_LAUNCHER_LANGUAGE AND NOT PSXT_LAUNCHER STREQUAL "external")
        recomp_target_launcher_language(${_target} "${PSXT_LAUNCHER_LANGUAGE}")
    endif()
    foreach(_configuration game_options.toml)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_configuration}")
            add_custom_command(TARGET ${_target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CMAKE_CURRENT_SOURCE_DIR}/${_configuration}"
                    "$<TARGET_FILE_DIR:${_target}>/${_configuration}" VERBATIM)
        endif()
    endforeach()
endfunction()

function(psxrecomp_add_title)
    if(NOT PSX_TITLE_MANIFEST)
        set(PSX_TITLE_MANIFEST title.toml)
    endif()
    _psxrecomp_add_title_target("${PSX_TITLE_MANIFEST}")
    foreach(_manifest IN LISTS PSX_TITLE_VARIANTS)
        _psxrecomp_add_title_target("${_manifest}")
    endforeach()
endfunction()
