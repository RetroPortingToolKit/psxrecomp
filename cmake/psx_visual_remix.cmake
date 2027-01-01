include_guard(GLOBAL)
# Optional Visual Remix presentation adapter (recomp-remix-api).
#
# Off by default. A build without this option contains none of the adapter,
# needs no extra submodule and behaves exactly as before. With it, the adapter
# stays inert until the player enables a data-only mod package that names the
# trusted plugin "psxrecomp.visual_remix". See docs/VISUAL_REMIX.md.
option(PSX_ENABLE_VISUAL_REMIX
    "Build the optional Visual Remix presentation adapter" OFF)
set(RECOMP_REMIX_CORE_DIR "" CACHE PATH
    "Optional path to a private recomp-remix-core checkout (empty links the public stub)")
option(PSX_REMIX_USE_SAMPLE_CORE
    "Link the small public recomp-remix-api sample core instead of the stub (public tests only)" OFF)

# Presentation only: this does not alter simulation or peer identity.
function(psxrecomp_visual_remix target)
    if(NOT PSX_ENABLE_VISUAL_REMIX)
        return()
    endif()
    target_sources(${target} PRIVATE
        "${PSXRECOMP_ROOT}/runtime/src/psx_remix.c"
        "${PSXRECOMP_ROOT}/runtime/src/psx_remix_depth.c"
        "${PSXRECOMP_ROOT}/runtime/src/psx_remix_worker.c"
        "${PSXRECOMP_ROOT}/runtime/src/mod_builtin_visual_remix.c")
    target_compile_definitions(${target} PRIVATE PSX_ENABLE_VISUAL_REMIX=1)
    find_package(Threads REQUIRED)
    target_link_libraries(${target} PRIVATE psx_remix_impl Threads::Threads)
endfunction()

if(NOT PSX_ENABLE_VISUAL_REMIX)
    return()
endif()

# Not a required provider: only this option reads the submodule.
set(PSX_REMIX_API_ROOT "${CMAKE_CURRENT_LIST_DIR}/../external/shared-cores/recomp-remix-api")
get_filename_component(PSX_REMIX_API_ROOT "${PSX_REMIX_API_ROOT}" ABSOLUTE)
if(NOT TARGET recomp-remix-api::headers)
    if(NOT EXISTS "${PSX_REMIX_API_ROOT}/CMakeLists.txt")
        message(FATAL_ERROR
            "Missing recomp-remix-api submodule at '${PSX_REMIX_API_ROOT}'. Run "
            "`git submodule update --init external/shared-cores/recomp-remix-api` and re-configure.")
    endif()
    # The API project's own tests stay out of this build; the sample core is
    # only compiled when a target links it.
    set(_remix_had_testing FALSE)
    if(DEFINED BUILD_TESTING)
        set(_remix_had_testing TRUE)
        set(_remix_saved_testing "${BUILD_TESTING}")
    endif()
    set(BUILD_TESTING OFF)
    set(RECOMP_REMIX_API_BUILD_SAMPLE ON CACHE BOOL "" FORCE)
    add_subdirectory("${PSX_REMIX_API_ROOT}"
        "${CMAKE_BINARY_DIR}/shared-cores/recomp-remix-api" EXCLUDE_FROM_ALL)
    if(_remix_had_testing)
        set(BUILD_TESTING "${_remix_saved_testing}")
    else()
        unset(BUILD_TESTING)
    endif()
endif()

if(NOT TARGET psx_remix_impl)
    add_library(psx_remix_impl INTERFACE)
    if(RECOMP_REMIX_CORE_DIR)
        if(NOT EXISTS "${RECOMP_REMIX_CORE_DIR}/CMakeLists.txt")
            message(FATAL_ERROR
                "RECOMP_REMIX_CORE_DIR='${RECOMP_REMIX_CORE_DIR}' does not contain CMakeLists.txt")
        endif()
        if(NOT TARGET recomp-remix-core::core)
            set(RECOMP_REMIX_BUILD_PURPOSE "player" CACHE STRING "Build purpose" FORCE)
            set(RECOMP_REMIX_ENABLE_DEV_TOOLS OFF CACHE BOOL "" FORCE)
            add_subdirectory("${RECOMP_REMIX_CORE_DIR}"
                "${CMAKE_BINARY_DIR}/private-recomp-remix-core" EXCLUDE_FROM_ALL)
        endif()
        target_link_libraries(psx_remix_impl INTERFACE recomp-remix-core::core)
        message(STATUS "psxrecomp: Visual Remix linked: recomp-remix-core (${RECOMP_REMIX_CORE_DIR})")
    elseif(PSX_REMIX_USE_SAMPLE_CORE)
        target_link_libraries(psx_remix_impl INTERFACE recomp-remix-api::sample_core)
        message(STATUS "psxrecomp: Visual Remix linked: recomp-remix-api::sample_core")
    else()
        target_link_libraries(psx_remix_impl INTERFACE recomp-remix-api::stub)
        message(STATUS "psxrecomp: Visual Remix linked: recomp-remix-api::stub")
    endif()
endif()
