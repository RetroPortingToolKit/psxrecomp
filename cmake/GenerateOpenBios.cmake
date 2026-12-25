# Generate compiled BIOS backends from original images in the developer build.
# Retail images are build inputs only and are never copied to player output.
function(psxrecomp_generate_bios stem out_dir)
    set(PSXRECOMP_BIOS_AVAILABLE_${stem} OFF PARENT_SCOPE)
    set(_profile "${PSXRECOMP_ROOT}/bios/${stem}.toml")
    # Optional board consumers own their primary firmware profile outside the
    # framework. Additional declared backends retain their own stem profiles.
    if("${stem}" STREQUAL "${PSXRECOMP_BIOS_STEM_PRIMARY}"
            AND PSXRECOMP_BIOS_PROFILE)
        set(_profile "${PSXRECOMP_BIOS_PROFILE}")
    endif()
    if(stem STREQUAL "OpenBIOS")
        set(_image "${PSXRECOMP_ROOT}/bios/openbios.bin")
    else()
        set(_image_option "PSXRECOMP_BIOS_${stem}_IMAGE")
        set(${_image_option} "${PSXRECOMP_ROOT}/bios/${stem}.BIN" CACHE FILEPATH
            "Original ${stem} image for developer-side BIOS compilation")
        set(_image "${${_image_option}}")
        if(NOT EXISTS "${_image}")
            if(PSX_BUILD_MODE STREQUAL "release")
                message(FATAL_ERROR "Release requires declared BIOS backend ${stem}. Developer image missing: ${_image}. Set ${_image_option}; retail images are never packaged.")
            endif()
            message(WARNING "SKIPPING declared BIOS backend ${stem}: developer image missing: ${_image}. Set ${_image_option} to compile it. OpenBIOS remains available; release mode will refuse this incomplete backend list.")
            return()
        endif()
    endif()
    set(PSXRECOMP_BIOS_AVAILABLE_${stem} ON PARENT_SCOPE)
    set(_fingerprint "${PSXRECOMP_ROOT}/tools/bios_emitter_fingerprint.cmake")
    # The fingerprint uses the profile's image pin. Verify the actual bundled
    # image even on a cache hit, before reusing its compiled backend.
    file(STRINGS "${_profile}" _image_pin REGEX "^[ \t]*sha256[ \t]*=")
    list(LENGTH _image_pin _pin_count)
    if(NOT _pin_count EQUAL 1)
        message(FATAL_ERROR "${stem} profile must declare one image SHA-256 pin")
    endif()
    string(REGEX REPLACE "^[ \t]*sha256[ \t]*=[ \t]*\"([0-9a-fA-F]+)\".*$" "\\1" _expected "${_image_pin}")
    file(SHA256 "${_image}" _actual)
    if(NOT _actual STREQUAL _expected)
        message(FATAL_ERROR "${stem} image does not match its profile pin")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DROOT=${PSXRECOMP_ROOT}"
        "-DPROFILE=${_profile}" "-DRECOMP_SHARED_CORE_ROOT=${RECOMP_SHARED_CORE_ROOT}"
        -P "${_fingerprint}"
        OUTPUT_VARIABLE _current OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _result ERROR_VARIABLE _error)
    if(NOT _result EQUAL 0 OR NOT _current)
        message(FATAL_ERROR "Cannot fingerprint the ${stem} emitter: ${_error}")
    endif()
    set(_saved "")
    if(EXISTS "${out_dir}/${stem}.emitter.sha")
        file(READ "${out_dir}/${stem}.emitter.sha" _saved)
        string(STRIP "${_saved}" _saved)
    endif()
    # Use the fingerprint's own inventory, including shared decoder and runtime
    # cycle headers, so no second hand-maintained input list can drift.
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DROOT=${PSXRECOMP_ROOT}"
        "-DPROFILE=${_profile}" "-DRECOMP_SHARED_CORE_ROOT=${RECOMP_SHARED_CORE_ROOT}"
        -DFP_LIST=ON -P "${_fingerprint}"
        OUTPUT_VARIABLE _inventory RESULT_VARIABLE _result ERROR_VARIABLE _error)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "Cannot list ${stem} emitter inputs: ${_error}")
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
        "${_image}")
    if(_saved STREQUAL _current AND EXISTS "${out_dir}/${stem}_full.c"
            AND EXISTS "${out_dir}/${stem}_dispatch.c")
        return()
    endif()

    set(PSXRECOMP_BIOS_EMITTER_BUILD_DIR "${CMAKE_BINARY_DIR}/bios-emitter" CACHE PATH
        "Build tree for the BIOS emitter (shared with local disc generation)")
    set(_build "${PSXRECOMP_BIOS_EMITTER_BUILD_DIR}")
    set(_suffix "${CMAKE_EXECUTABLE_SUFFIX}")
    # The emitter runs here, during this configure. When the game is built for
    # another system, the emitter still has to be built for this one: in a tree
    # of its own, without the game's toolchain file.
    if(CMAKE_CROSSCOMPILING)
        string(APPEND _build "-host")
        set(_suffix "")
        if(CMAKE_HOST_WIN32)
            set(_suffix ".exe")
        endif()
    endif()
    message(STATUS "Generating ${stem} in ${out_dir}")
    set(_args -S "${PSXRECOMP_ROOT}/recompiler" -B "${_build}"
        -G "${CMAKE_GENERATOR}" -DCMAKE_BUILD_TYPE=Release
        -DBUILD_TESTING=OFF -DPSXRECOMP_ENABLE_CHD=OFF
        "-DRECOMP_SHARED_CORE_ROOT=${RECOMP_SHARED_CORE_ROOT}")
    if(CMAKE_MAKE_PROGRAM)
        list(APPEND _args "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}")
    endif()
    set(_configure "${CMAKE_COMMAND}")
    set(_help "")
    if(CMAKE_CROSSCOMPILING)
        # Plain clang builds for its own system unless a target is named. Any
        # other cross compiler cannot, so CMake looks for this system's own.
        # CMake has put the game's compilers in CC, CXX and the like: not for
        # the emitter.
        set(PSXRECOMP_HOST_C_COMPILER "" CACHE STRING
            "C compiler for tools that run on this computer in a cross build; empty = find one")
        set(PSXRECOMP_HOST_CXX_COMPILER "" CACHE STRING
            "C++ compiler for tools that run on this computer in a cross build; empty = find one")
        get_filename_component(_cc "${CMAKE_C_COMPILER}" NAME)
        if(PSXRECOMP_HOST_C_COMPILER AND PSXRECOMP_HOST_CXX_COMPILER)
            list(APPEND _args "-DCMAKE_C_COMPILER=${PSXRECOMP_HOST_C_COMPILER}"
                "-DCMAKE_CXX_COMPILER=${PSXRECOMP_HOST_CXX_COMPILER}")
        elseif(_cc MATCHES "^clang(-[0-9]+)?(\\.exe)?$")
            list(APPEND _args "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
                "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}")
        endif()
        foreach(_prefix IN LISTS _PSX_HOST_TOOL_PREFIXES)
            if(EXISTS "${_prefix}/deps/include/zlib.h")
                file(TO_CMAKE_PATH "${_prefix}/deps" _prefix)
                list(APPEND _args "-DZLIB_ROOT=${_prefix}")
                break()
            endif()
        endforeach()
        set(_configure "${CMAKE_COMMAND}" -E env --unset=CMAKE_TOOLCHAIN_FILE
            --unset=CC --unset=CXX --unset=ASM --unset=RC --unset=RCFLAGS
            --unset=LDFLAGS --unset=CFLAGS --unset=CXXFLAGS "${CMAKE_COMMAND}")
        set(_help "\nThe emitter is built for this computer, not for ${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR}, so it needs a ${CMAKE_HOST_SYSTEM_NAME} compiler. Name one with PSXRECOMP_HOST_C_COMPILER and PSXRECOMP_HOST_CXX_COMPILER.")
    else()
        list(APPEND _args "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
            "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}")
        if(CMAKE_TOOLCHAIN_FILE)
            list(APPEND _args "-DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}")
        endif()
    endif()
    execute_process(COMMAND ${_configure} ${_args}
        RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _error)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "${stem} emitter configure failed:${_help}\n${_output}\n${_error}")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" --build "${_build}"
        --config Release --target psxrecomp-bios
        RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _error)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "${stem} emitter build failed:${_help}\n${_output}\n${_error}")
    endif()
    set(_emitter "${_build}/psxrecomp-bios${_suffix}")
    if(NOT EXISTS "${_emitter}")
        set(_emitter "${_build}/Release/psxrecomp-bios${_suffix}")
    endif()
    file(MAKE_DIRECTORY "${out_dir}")
    execute_process(COMMAND "${_emitter}" --config "${_profile}" --rom "${_image}" --out-dir "${out_dir}"
        WORKING_DIRECTORY "${PSXRECOMP_ROOT}"
        RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _error)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "${stem} generation failed (${_result}):\n${_output}\n${_error}")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DROOT=${PSXRECOMP_ROOT}"
        "-DPROFILE=${_profile}" "-DRECOMP_SHARED_CORE_ROOT=${RECOMP_SHARED_CORE_ROOT}"
        -P "${_fingerprint}"
        OUTPUT_VARIABLE _after OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _result)
    if(NOT _result EQUAL 0 OR NOT _after STREQUAL _current)
        message(FATAL_ERROR "${stem} inputs changed during generation; rebuild before using it")
    endif()
    file(WRITE "${out_dir}/${stem}.emitter.sha" "${_current}\n")
endfunction()

function(psxrecomp_generate_openbios out_dir)
    psxrecomp_generate_bios(OpenBIOS "${out_dir}")
endfunction()
