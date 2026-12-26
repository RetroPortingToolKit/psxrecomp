# Shared by player apps and the emitters bundled with them. runtime.cmake
# includes it for every title, with or without PsxBuild.cmake.
include_guard(DIRECTORY)
get_filename_component(_psx_path_engine "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    foreach(_root "${CMAKE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}" "${_psx_path_engine}")
        add_compile_options("-ffile-prefix-map=${_root}=." "-fdebug-prefix-map=${_root}=.")
    endforeach()
elseif(MSVC)
    add_compile_options("/pathmap:${CMAKE_SOURCE_DIR}=." "/pathmap:${CMAKE_BINARY_DIR}=.")
endif()
