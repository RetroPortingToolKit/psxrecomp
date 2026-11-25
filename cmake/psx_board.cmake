include_guard(GLOBAL)

# Board providers live with their system engine. Registration supplies only
# target-local properties and source dependencies; retail calls need no edits.
function(psxrecomp_register_board)
    cmake_parse_arguments(B "" "NAME;MAIN_RAM_BYTES;VRAM_HEIGHT;CPU_HZ"
        "SOURCES;CONTRACT_FILES" ${ARGN})
    if(B_UNPARSED_ARGUMENTS OR NOT B_NAME MATCHES "^[A-Z][A-Z0-9_]*$" OR
       B_NAME STREQUAL "PS1_RETAIL")
        message(FATAL_ERROR "Invalid external board registration: ${B_NAME}")
    endif()
    get_property(_exists GLOBAL PROPERTY "PSX_BOARD_${B_NAME}_REGISTERED")
    if(_exists)
        message(FATAL_ERROR "Board already registered: ${B_NAME}")
    endif()
    if(NOT B_MAIN_RAM_BYTES MATCHES "^(2097152|4194304|8388608)$" OR
       NOT B_VRAM_HEIGHT MATCHES "^(512|1024)$" OR
       NOT B_CPU_HZ MATCHES "^[1-9][0-9]*$" OR NOT B_SOURCES)
        message(FATAL_ERROR "Incomplete/unsupported board geometry: ${B_NAME}")
    endif()
    foreach(_kind SOURCES CONTRACT_FILES)
        set(_files "")
        foreach(_file IN LISTS B_${_kind})
            get_filename_component(_abs "${_file}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
            if(NOT EXISTS "${_abs}")
                message(FATAL_ERROR "Missing board ${_kind}: ${_abs}")
            endif()
            list(APPEND _files "${_abs}")
        endforeach()
        set_property(GLOBAL PROPERTY "PSX_BOARD_${B_NAME}_${_kind}" "${_files}")
    endforeach()
    foreach(_key MAIN_RAM_BYTES VRAM_HEIGHT CPU_HZ)
        set_property(GLOBAL PROPERTY "PSX_BOARD_${B_NAME}_${_key}" "${B_${_key}}")
    endforeach()
    set_property(GLOBAL PROPERTY "PSX_BOARD_${B_NAME}_REGISTERED" TRUE)
endfunction()

function(psxrecomp_validate_board board)
    if(board STREQUAL "PS1_RETAIL")
        return()
    endif()
    get_property(_registered GLOBAL PROPERTY "PSX_BOARD_${board}_REGISTERED")
    if(NOT _registered)
        message(FATAL_ERROR "Unknown/unregistered hardware board: ${board}")
    endif()
endfunction()

function(psxrecomp_configure_board target board)
    psxrecomp_validate_board("${board}")
    target_sources(${target} PRIVATE "${PSXRECOMP_ROOT}/runtime/src/psx_board.c")
    set_property(TARGET ${target} PROPERTY PSX_BOARD "${board}")
    if(board STREQUAL "PS1_RETAIL")
        return()
    endif()
    foreach(_key MAIN_RAM_BYTES VRAM_HEIGHT CPU_HZ SOURCES CONTRACT_FILES)
        get_property(_${_key} GLOBAL PROPERTY "PSX_BOARD_${board}_${_key}")
    endforeach()
    target_sources(${target} PRIVATE ${_SOURCES})
    target_compile_definitions(${target} PRIVATE PSX_BOARD_EXTERNAL=1
        "PSX_BOARD_ID=\"${board}\""
        "PSX_BOARD_MAIN_RAM_BYTES=${_MAIN_RAM_BYTES}u"
        "PSX_BOARD_VRAM_HEIGHT=${_VRAM_HEIGHT}"
        "PSX_BOARD_CPU_HZ=${_CPU_HZ}u")
    # Include selected hardware in existing execution/state compatibility
    # identity. Retail identity does not gain an unrelated implementation tier.
    set(_dir "${CMAKE_CURRENT_BINARY_DIR}/psx_board/${target}")
    file(MAKE_DIRECTORY "${_dir}")
    file(CONFIGURE OUTPUT "${_dir}/contract.h" CONTENT
        "/* ${board}: RAM=${_MAIN_RAM_BYTES}; VRAM=1024x${_VRAM_HEIGHT}; CPU=${_CPU_HZ} */\n" @ONLY)
    set_property(TARGET ${target} APPEND PROPERTY PSX_EXECUTION_CONTRACT_FILES
        "${_dir}/contract.h" "${PSXRECOMP_ROOT}/runtime/include/psx_board.h"
        "${PSXRECOMP_ROOT}/runtime/include/psx_board_config.h" ${_SOURCES} ${_CONTRACT_FILES})
    get_target_property(_profile ${target} PSX_EXECUTION_PROFILE)
    if(_profile)
        _psx_execution_stamp(${target})
    endif()
endfunction()
