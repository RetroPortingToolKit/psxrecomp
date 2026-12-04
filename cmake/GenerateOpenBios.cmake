# Generate the stable bundled BIOS from its original image, never source-tree C.
function(psxrecomp_generate_openbios out_dir)
    set(_profile "${PSXRECOMP_ROOT}/bios/OpenBIOS.toml")
    set(_fingerprint "${PSXRECOMP_ROOT}/tools/bios_emitter_fingerprint.cmake")
    # The fingerprint uses the profile's image pin. Verify the actual bundled
    # image even on a cache hit, before reusing its compiled backend.
    file(STRINGS "${_profile}" _image_pin REGEX "^[ \t]*sha256[ \t]*=")
    list(LENGTH _image_pin _pin_count)
    if(NOT _pin_count EQUAL 1)
        message(FATAL_ERROR "OpenBIOS profile must declare one image SHA-256 pin")
    endif()
    string(REGEX REPLACE "^[ \t]*sha256[ \t]*=[ \t]*\"([0-9a-fA-F]+)\".*$" "\\1" _expected "${_image_pin}")
    file(SHA256 "${PSXRECOMP_ROOT}/bios/openbios.bin" _actual)
    if(NOT _actual STREQUAL _expected)
        message(FATAL_ERROR "Bundled OpenBIOS image does not match its profile pin")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DROOT=${PSXRECOMP_ROOT}"
        "-DPROFILE=${_profile}" "-DRECOMP_SHARED_CORE_ROOT=${RECOMP_SHARED_CORE_ROOT}"
        -P "${_fingerprint}"
        OUTPUT_VARIABLE _current OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _result ERROR_VARIABLE _error)
    if(NOT _result EQUAL 0 OR NOT _current)
        message(FATAL_ERROR "Cannot fingerprint the OpenBIOS emitter: ${_error}")
    endif()
    set(_saved "")
    if(EXISTS "${out_dir}/OpenBIOS.emitter.sha")
        file(READ "${out_dir}/OpenBIOS.emitter.sha" _saved)
        string(STRIP "${_saved}" _saved)
    endif()
    # Use the fingerprint's own inventory, including shared decoder and runtime
    # cycle headers, so no second hand-maintained input list can drift.
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DROOT=${PSXRECOMP_ROOT}"
        "-DPROFILE=${_profile}" "-DRECOMP_SHARED_CORE_ROOT=${RECOMP_SHARED_CORE_ROOT}"
        -DFP_LIST=ON -P "${_fingerprint}"
        OUTPUT_VARIABLE _inventory RESULT_VARIABLE _result ERROR_VARIABLE _error)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "Cannot list OpenBIOS emitter inputs: ${_error}")
    endif()
    string(REPLACE "\r" "" _inventory "${_inventory}")
    string(REPLACE "\n" ";" _inventory "${_inventory}")
    set(_inputs "")
    foreach(_line IN LISTS _inventory)
        if(_line MATCHES "^[^\t]+\t[^\t]+\t(.+)$")
            get_filename_component(_input "${CMAKE_MATCH_1}" ABSOLUTE BASE_DIR "${PSXRECOMP_ROOT}")
            list(APPEND _inputs "${_input}")
        endif()
    endforeach()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        ${_inputs} "${_profile}" "${_fingerprint}"
        "${PSXRECOMP_ROOT}/recompiler/CMakeLists.txt"
        "${PSXRECOMP_ROOT}/recompiler/seeds/openbios_elf_seeds.json"
        "${PSXRECOMP_ROOT}/bios/openbios.bin")
    if(_saved STREQUAL _current AND EXISTS "${out_dir}/OpenBIOS_full.c"
            AND EXISTS "${out_dir}/OpenBIOS_dispatch.c")
        return()
    endif()

    set(PSXRECOMP_BIOS_EMITTER_BUILD_DIR "${PSXRECOMP_ROOT}/recompiler/build" CACHE PATH
        "Build tree for the BIOS emitter (shared with local disc generation)")
    set(_build "${PSXRECOMP_BIOS_EMITTER_BUILD_DIR}")
    message(STATUS "Generating stable OpenBIOS in ${out_dir}")
    set(_args -S "${PSXRECOMP_ROOT}/recompiler" -B "${_build}"
        -G "${CMAKE_GENERATOR}" -DCMAKE_BUILD_TYPE=Release
        -DBUILD_TESTING=OFF -DPSXRECOMP_ENABLE_CHD=OFF
        "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
        "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}")
    if(CMAKE_MAKE_PROGRAM)
        list(APPEND _args "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}")
    endif()
    if(CMAKE_TOOLCHAIN_FILE)
        list(APPEND _args "-DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" ${_args}
        RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _error)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "OpenBIOS emitter configure failed:\n${_output}\n${_error}")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" --build "${_build}"
        --config Release --target psxrecomp-bios --parallel 2
        RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _error)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "OpenBIOS emitter build failed:\n${_output}\n${_error}")
    endif()
    set(_emitter "${_build}/psxrecomp-bios${CMAKE_EXECUTABLE_SUFFIX}")
    if(NOT EXISTS "${_emitter}")
        set(_emitter "${_build}/Release/psxrecomp-bios${CMAKE_EXECUTABLE_SUFFIX}")
    endif()
    file(MAKE_DIRECTORY "${out_dir}")
    execute_process(COMMAND "${_emitter}" --config "${_profile}" --out-dir "${out_dir}"
        WORKING_DIRECTORY "${PSXRECOMP_ROOT}"
        RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _error)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "OpenBIOS generation failed:\n${_output}\n${_error}")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DROOT=${PSXRECOMP_ROOT}"
        "-DPROFILE=${_profile}" "-DRECOMP_SHARED_CORE_ROOT=${RECOMP_SHARED_CORE_ROOT}"
        -P "${_fingerprint}"
        OUTPUT_VARIABLE _after OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _result)
    if(NOT _result EQUAL 0 OR NOT _after STREQUAL _current)
        message(FATAL_ERROR "OpenBIOS inputs changed during generation; rebuild before using it")
    endif()
    file(WRITE "${out_dir}/OpenBIOS.emitter.sha" "${_current}\n")
endfunction()
