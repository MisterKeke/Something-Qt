cmake_minimum_required(VERSION 3.21)

if(NOT CMAKE_HOST_WIN32 OR NOT MODE MATCHES "^(portable|test)$")
    message(FATAL_ERROR "Select the portable or test Make target on Windows.")
endif()

if(NOT QT_PREFIX)
    file(TO_CMAKE_PATH "$ENV{CMAKE_PREFIX_PATH}" qt_prefixes)
    find_program(qmake NAMES qmake.exe NO_CACHE)
    if(qmake)
        get_filename_component(qmake_bin "${qmake}" DIRECTORY)
        get_filename_component(qmake_prefix "${qmake_bin}" DIRECTORY)
        list(APPEND qt_prefixes "${qmake_prefix}")
    endif()
    foreach(prefix IN LISTS qt_prefixes)
        if(EXISTS "${prefix}/lib/cmake/Qt6/Qt6Config.cmake")
            set(QT_PREFIX "${prefix}")
            break()
        endif()
    endforeach()
endif()
if(NOT QT_PREFIX OR NOT EXISTS "${QT_PREFIX}/lib/cmake/Qt6/Qt6Config.cmake")
    message(FATAL_ERROR "Set QT_PREFIX or CMAKE_PREFIX_PATH to the Qt MinGW kit directory.")
endif()
file(REAL_PATH "${QT_PREFIX}" qt_prefix)

# The Qt Online Installer records its compiler version in the selected kit.
if(NOT MINGW_BIN AND EXISTS "${qt_prefix}/mkspecs/qconfig.pri")
    file(READ "${qt_prefix}/mkspecs/qconfig.pri" qt_config)
    foreach(part IN ITEMS MAJOR MINOR PATCH)
        string(REGEX MATCH "QT_GCC_${part}_VERSION[ \t]*=[ \t]*([0-9]+)" match "${qt_config}")
        set(gcc_${part} "${CMAKE_MATCH_1}")
    endforeach()
    if(gcc_MAJOR AND NOT gcc_MINOR STREQUAL "" AND NOT gcc_PATCH STREQUAL "")
        set(MINGW_BIN "${qt_prefix}/../../Tools/mingw${gcc_MAJOR}${gcc_MINOR}${gcc_PATCH}_64/bin")
    endif()
endif()
if(NOT MINGW_BIN OR NOT EXISTS "${MINGW_BIN}/gcc.exe" OR NOT EXISTS "${MINGW_BIN}/g++.exe")
    message(FATAL_ERROR "Set MINGW_BIN to the bin directory of the compiler supplied for ${qt_prefix}.")
endif()
file(REAL_PATH "${MINGW_BIN}" mingw_bin)
set(qt_bin "${qt_prefix}/bin")
cmake_path(NATIVE_PATH mingw_bin mingw_path)
cmake_path(NATIVE_PATH qt_bin qt_path)
set(ENV{PATH} "${mingw_path};${qt_path};$ENV{PATH}")

file(REAL_PATH "${CMAKE_CURRENT_LIST_DIR}/.." source_dir)
if(MODE STREQUAL "portable")
    set(output_dir "${source_dir}/out/release")
    set(enable_tests OFF)
    set(enable_deployment ON)
    set(build_target --target SomethingQt)
else()
    set(output_dir "${source_dir}/out/tests")
    set(enable_tests ON)
    set(enable_deployment OFF)
endif()

# Keep each compiler/Qt pair in its own cache. Archives stay at the output root.
string(SHA256 kit_hash "${qt_prefix}|${mingw_bin}")
string(SUBSTRING "${kit_hash}" 0 12 kit_hash)
set(build_dir "${output_dir}/build-${kit_hash}")
set(cmake_args)
if(LEXBOR_SOURCE_DIR)
    list(APPEND cmake_args "-DFETCHCONTENT_SOURCE_DIR_LEXBOR=${LEXBOR_SOURCE_DIR}")
endif()
math(EXPR last_arg "${CMAKE_ARGC} - 1")
set(after_separator FALSE)
foreach(index RANGE "${last_arg}")
    set(arg "${CMAKE_ARGV${index}}")
    if(after_separator)
        string(REPLACE ";" "\\;" arg "${arg}")
        list(APPEND cmake_args "${arg}")
    elseif(arg STREQUAL "--")
        set(after_separator TRUE)
    endif()
endforeach()

message(STATUS "Qt kit: ${qt_prefix}")
message(STATUS "MinGW compiler: ${mingw_bin}/g++.exe")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -S "${source_dir}" -B "${build_dir}" -G Ninja ${cmake_args}
        "-DCMAKE_BUILD_TYPE=Release" "-DQt6_DIR=${qt_prefix}/lib/cmake/Qt6"
        "-DCMAKE_C_COMPILER=${mingw_bin}/gcc.exe" "-DCMAKE_CXX_COMPILER=${mingw_bin}/g++.exe"
        "-DSOMETHING_QT_BUILD_TESTS=${enable_tests}"
        "-DSOMETHING_QT_ENABLE_WINDOWS_DEPLOYMENT=${enable_deployment}"
    COMMAND_ERROR_IS_FATAL ANY
)
execute_process(
    COMMAND "${CMAKE_COMMAND}" --build "${build_dir}" --config Release --parallel "${JOBS}" ${build_target}
    COMMAND_ERROR_IS_FATAL ANY
)
if(MODE STREQUAL "portable")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" "-DBUILD_DIR=${build_dir}" "-DOUTPUT_DIR=${output_dir}"
            -P "${CMAKE_CURRENT_LIST_DIR}/package-portable.cmake"
        COMMAND_ERROR_IS_FATAL ANY
    )
else()
    if(NOT CTEST)
        get_filename_component(cmake_bin "${CMAKE_COMMAND}" DIRECTORY)
        set(CTEST "${cmake_bin}/ctest.exe")
    endif()
    execute_process(
        COMMAND "${CTEST}" --test-dir "${build_dir}" -C Release --output-on-failure
        COMMAND_ERROR_IS_FATAL ANY
    )
endif()
