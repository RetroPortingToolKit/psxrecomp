# Player/development diagnostics policy for one runtime target.
#
# Development build modes (quick, debug, qa, REFERENCE) keep the TCP debug
# listener and the diagnostic rings, whatever the compiler configuration.
# Player builds (PSX_BUILD_MODE=release) compile both out unless the title opts
# in. The two opt-ins are separate: a title may keep TCP control without rings
# (title.toml build.release_tcp_debug -> TCP_DEBUG_RELEASE) and/or the rings
# (build.release_diag_rings -> DIAG_RINGS_RELEASE). A player build that turns on
# PSX_DEBUG_TOOLS (the packager's preserve_diagnostic_rings) records the debug
# tools' rings too, so it requires the ring opt-in.
include_guard(GLOBAL)

function(psxrecomp_diagnostics_policy build_mode tcp_release rings_release debug_tools
         out_tcp out_rings)
    set(_tcp 1)
    set(_rings 1)
    if(build_mode STREQUAL "release")
        if(NOT tcp_release)
            set(_tcp 0)
        endif()
        if(NOT rings_release)
            set(_rings 0)
            if(debug_tools)
                message(FATAL_ERROR
                    "PSX_DEBUG_TOOLS=ON in a player build (PSX_BUILD_MODE=release) "
                    "records diagnostic rings; the title must opt in with "
                    "build.release_diag_rings = true (runtime option DIAG_RINGS_RELEASE)")
            endif()
        endif()
    endif()
    set(${out_tcp} ${_tcp} PARENT_SCOPE)
    set(${out_rings} ${_rings} PARENT_SCOPE)
endfunction()
