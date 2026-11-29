cmake_minimum_required(VERSION 3.21)

set(zip_name "$ENV{SOMETHING_QT_ZIP_NAME}")
string(TOUPPER "${zip_name}" upper_name)
if(NOT zip_name MATCHES "^[A-Za-z0-9][A-Za-z0-9_.-]*$" OR zip_name MATCHES "[.]$"
    OR upper_name MATCHES "^(CON|PRN|AUX|NUL|COM[0-9]|LPT[0-9])([.]|$)")
    message(FATAL_ERROR "ZIP_NAME must be a Windows-safe filename using letters, digits, dots, underscores, or hyphens.")
endif()
if(NOT upper_name MATCHES "[.]ZIP$")
    string(APPEND zip_name ".zip")
endif()

get_filename_component(build_dir "${BUILD_DIR}" REALPATH)
if(NOT EXISTS "${build_dir}/CMakeCache.txt")
    message(FATAL_ERROR "Expected a configured Release build in ${build_dir}.")
endif()

string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef nonce)
set(staging_dir "${build_dir}/.portable-${nonce}")
if(EXISTS "${staging_dir}" OR IS_SYMLINK "${staging_dir}")
    message(FATAL_ERROR "The staging directory already exists. Retry packaging.")
endif()
file(MAKE_DIRECTORY "${staging_dir}/install")

function(remove_staging_dir)
    get_filename_component(resolved_staging_dir "${staging_dir}" REALPATH)
    if(NOT resolved_staging_dir STREQUAL staging_dir OR IS_SYMLINK "${staging_dir}")
        message(FATAL_ERROR "The staging directory changed during packaging: ${staging_dir}")
    endif()
    file(REMOVE_RECURSE "${staging_dir}")
endfunction()

function(fail_package reason)
    remove_staging_dir()
    message(FATAL_ERROR "${reason}")
endfunction()

execute_process(
    COMMAND "${CMAKE_COMMAND}" --install "${build_dir}" --config Release
        --prefix "${staging_dir}/install"
    RESULT_VARIABLE install_result
)
if(NOT install_result STREQUAL "0")
    fail_package("Portable installation failed (${install_result}).")
endif()
foreach(required IN ITEMS bin/SomethingQt.exe bin/Qt6Core.dll
    plugins/platforms/qwindows.dll plugins/sqldrivers/qsqlite.dll)
    if(NOT EXISTS "${staging_dir}/install/${required}")
        fail_package("Portable installation is missing ${required}.")
    endif()
endforeach()

set(staged_zip "${staging_dir}/package.zip")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E tar cf "${staged_zip}" --format=zip -- .
    WORKING_DIRECTORY "${staging_dir}/install"
    RESULT_VARIABLE zip_result
)
if(NOT zip_result STREQUAL "0")
    fail_package("ZIP creation failed (${zip_result}).")
endif()

if(NOT OUTPUT_DIR)
    set(OUTPUT_DIR "${build_dir}")
endif()
set(output_zip "${OUTPUT_DIR}/${zip_name}")
file(RENAME "${staged_zip}" "${output_zip}" RESULT rename_result)
if(NOT rename_result STREQUAL "0")
    fail_package("Could not publish ${output_zip} (${rename_result}).")
endif()
remove_staging_dir()
message(STATUS "Portable ZIP: ${output_zip}")
