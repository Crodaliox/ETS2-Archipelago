cmake_minimum_required(VERSION 4.4)

# Use CMake's runtime-library setting instead of editing compiler flag strings.
cmake_policy(SET CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

project(ETS2Archipelago VERSION 0.1.1 LANGUAGES CXX)

# version.rc.in requires four numeric components (major, minor, patch, tweak).
# Keep the public project version at 0.1.1 while defaulting the resource
# version's fourth component to zero.
if(NOT PROJECT_VERSION_TWEAK)
    set(PROJECT_VERSION_TWEAK 0)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "ETS2Archipelago must be built for x64.")
endif()

add_compile_definitions(_AMD64_)

set(PLUGIN_NAME "ETS2Archipelago")
set(RC_COMPANY "Track'n'Truck Devs")

# Sources included in the plugin DLL.
set(PLUGIN_SOURCES
    src/archipelago/ArchipelagoManager.cpp
    src/archipelago/CheckManager.cpp
    src/archipelago/ItemManager.cpp
    src/core/PluginLifecycle.cpp
    src/core/PluginState.cpp
    src/jobs/DeliveryManager.cpp
    src/jobs/JobHooks.cpp
    src/jobs/QuickJobManager.cpp
    src/main.cpp
    src/progression/LevelProgression.cpp
    src/progression/SkillHooks.cpp
    src/progression/SkillManager.cpp
    src/telemetry/GameplayEvents.cpp
    src/telemetry/TelemetryManager.cpp
    src/telemetry/TruckEvents.cpp
    src/ui/GameLogManager.cpp
    src/ui/NotificationManager.cpp
    src/utils/Config.cpp
    src/utils/Json.cpp
    src/utils/Logger.cpp
    src/utils/Memory.cpp
    src/world/CityDatabase.cpp
    src/world/CityDiscovery.cpp
)

add_library(${PLUGIN_NAME} SHARED ${PLUGIN_SOURCES})

set_target_properties(${PLUGIN_NAME} PROPERTIES
    PREFIX ""
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/${PLUGIN_NAME}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/${PLUGIN_NAME}"
)

target_include_directories(${PLUGIN_NAME} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/SPF_API"
)

target_compile_definitions(${PLUGIN_NAME} PRIVATE
    PLUGIN_NAME="${PLUGIN_NAME}"
    PLUGIN_VERSION="${PROJECT_VERSION}"
    PLUGIN_AUTHOR="${RC_COMPANY}"
)

target_link_libraries(${PLUGIN_NAME} PRIVATE ws2_32)

if(MSVC)
    # Keep the exception model used by the previous plugin build.
    # CMake's default /EHsc flag is changed to /EHa, as before.
    set(_msvc_flag_variables
        CMAKE_CXX_FLAGS
        CMAKE_CXX_FLAGS_DEBUG
        CMAKE_CXX_FLAGS_RELEASE
        CMAKE_CXX_FLAGS_RELWITHDEBINFO
        CMAKE_CXX_FLAGS_MINSIZEREL
    )

    foreach(_flag_variable IN LISTS _msvc_flag_variables)
        string(REPLACE "/EHsc" "/EHa" _updated_flags
            "${${_flag_variable}}")
        string(REPLACE "/EHs" "/EHa" _updated_flags
            "${_updated_flags}")
        set(${_flag_variable} "${_updated_flags}")
    endforeach()

    target_compile_options(${PLUGIN_NAME} PRIVATE /utf-8)
endif()

if(MINGW)
    target_link_options(${PLUGIN_NAME} PRIVATE
        -static-libgcc
        -static-libstdc++
        -Wl,-Bstatic
        -lwinpthread
        -Wl,-Bdynamic
    )

    # MinSizeRel can fail to link some libstdc++ string move operations with -Os.
    # Use -O2 for this configuration, as in the previous build setup.
    string(REPLACE "-Os" "-O2" CMAKE_CXX_FLAGS_MINSIZEREL
        "${CMAKE_CXX_FLAGS_MINSIZEREL}")
    string(REPLACE "-Os" "-O2" CMAKE_C_FLAGS_MINSIZEREL
        "${CMAKE_C_FLAGS_MINSIZEREL}")
endif()

# Version information embedded in the DLL.
if(WIN32 OR MINGW)
    set(RC_DESCRIPTION "${PLUGIN_NAME} - SPF Plugin")
    set(RC_INTERNAL_NAME "${PLUGIN_NAME}.dll")
    set(RC_FILENAME "${PLUGIN_NAME}.dll")
    set(RC_PRODUCT "${PLUGIN_NAME}")

    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/version.rc.in"
        "${CMAKE_CURRENT_BINARY_DIR}/version.rc"
        @ONLY
    )
    target_sources(${PLUGIN_NAME} PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}/version.rc"
    )
endif()

# Optional code signing. Set these in CMakeUserPresets.json, not in this file.
set(SPF_SIGN_CERT "" CACHE FILEPATH "Path to the code-signing PFX file")
set(SPF_SIGN_PASS "" CACHE STRING "Code-signing certificate password")

if(SPF_SIGN_CERT)
    if(NOT EXISTS "${SPF_SIGN_CERT}")
        message(WARNING "Signing certificate was not found: ${SPF_SIGN_CERT}")
    else()
        find_program(OSSLSIGNCODE_EXECUTABLE osslsigncode)

        if(OSSLSIGNCODE_EXECUTABLE)
            set(_signed_file "$<TARGET_FILE:${PLUGIN_NAME}>.signed")
            set(_sign_args sign -pkcs12 "${SPF_SIGN_CERT}")

            if(SPF_SIGN_PASS)
                list(APPEND _sign_args -pass "${SPF_SIGN_PASS}")
            endif()

            list(APPEND _sign_args
                -in "$<TARGET_FILE:${PLUGIN_NAME}>"
                -out "${_signed_file}"
            )

            add_custom_command(TARGET ${PLUGIN_NAME} POST_BUILD
                COMMAND "${OSSLSIGNCODE_EXECUTABLE}" ${_sign_args}
                COMMAND ${CMAKE_COMMAND} -E rename
                    "${_signed_file}"
                    "$<TARGET_FILE:${PLUGIN_NAME}>"
                COMMENT "Signing ${PLUGIN_NAME}.dll"
                VERBATIM
            )
        else()
            find_program(SIGNTOOL_EXECUTABLE signtool
                HINTS
                    "$ENV{WindowsSdkDir}/bin/$ENV{WindowsSDKVersion}/x64"
                    "C:/Program Files (x86)/Windows Kits/10/bin/10.0.22621.0/x64"
                    "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64"
            )

            if(SIGNTOOL_EXECUTABLE)
                set(_sign_command
                    "${SIGNTOOL_EXECUTABLE}" sign
                    /f "${SPF_SIGN_CERT}"
                    /td sha256 /fd sha256
                )

                if(SPF_SIGN_PASS)
                    list(APPEND _sign_command /p "${SPF_SIGN_PASS}")
                endif()

                list(APPEND _sign_command "$<TARGET_FILE:${PLUGIN_NAME}>")

                add_custom_command(TARGET ${PLUGIN_NAME} POST_BUILD
                    COMMAND ${_sign_command}
                    COMMENT "Signing ${PLUGIN_NAME}.dll"
                    VERBATIM
                )
            else()
                message(WARNING "No signing tool found. The DLL will not be signed.")
            endif()
        endif()
    endif()
else()
    message(STATUS "Code signing is disabled.")
endif()

# Copy the finished plugin to an ETS2 or ATS plugin directory when configured.
set(ATS_PLUGINS_DIR "" CACHE PATH "Path to ATS bin/win_x64/plugins")
set(ETS2_PLUGINS_DIR "" CACHE PATH "Path to ETS2 bin/win_x64/plugins")

function(deploy_plugin game_name plugins_dir)
    if("${plugins_dir}" STREQUAL "")
        message(STATUS "${game_name} deployment skipped: no plugin directory configured.")
        return()
    endif()

    if(NOT IS_DIRECTORY "${plugins_dir}")
        message(WARNING "${game_name} plugin directory does not exist: ${plugins_dir}")
        return()
    endif()

    set(deploy_dir "${plugins_dir}/spfPlugins/${PLUGIN_NAME}")

    add_custom_command(TARGET ${PLUGIN_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${deploy_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:${PLUGIN_NAME}>"
            "${deploy_dir}"
        COMMENT "Deploying ${PLUGIN_NAME} to ${game_name}"
        VERBATIM
    )

    foreach(asset_dir IN ITEMS localization data)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${asset_dir}")
            add_custom_command(TARGET ${PLUGIN_NAME} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${CMAKE_CURRENT_SOURCE_DIR}/${asset_dir}"
                    "${deploy_dir}/${asset_dir}"
                VERBATIM
            )
        endif()
    endforeach()

    message(STATUS "${game_name} deployment: ${deploy_dir}")
endfunction()

deploy_plugin("ATS" "${ATS_PLUGINS_DIR}")
deploy_plugin("ETS2" "${ETS2_PLUGINS_DIR}")

# Optional staging directory used by release/installer scripts.
set(INSTALLER_STAGE_DIR "" CACHE PATH "Directory used to stage the release files")

if(INSTALLER_STAGE_DIR)
    add_custom_command(TARGET ${PLUGIN_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${INSTALLER_STAGE_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:${PLUGIN_NAME}>"
            "${INSTALLER_STAGE_DIR}"
        COMMENT "Staging ${PLUGIN_NAME} for the installer"
        VERBATIM
    )

    foreach(asset_dir IN ITEMS localization data)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${asset_dir}")
            add_custom_command(TARGET ${PLUGIN_NAME} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${CMAKE_CURRENT_SOURCE_DIR}/${asset_dir}"
                    "${INSTALLER_STAGE_DIR}/${asset_dir}"
                VERBATIM
            )
        endif()
    endforeach()
endif()

# Short build summary.
message(STATUS "")
message(STATUS "========== ETS2 Archipelago ==========")
message(STATUS "Version:    ${PROJECT_VERSION}")
message(STATUS "Generator:  ${CMAKE_GENERATOR}")
message(STATUS "Platform:   ${CMAKE_SYSTEM_PROCESSOR} (64-bit)")
message(STATUS "C++:        C++${CMAKE_CXX_STANDARD}")

if(CMAKE_CONFIGURATION_TYPES)
    message(STATUS "Configs:    ${CMAKE_CONFIGURATION_TYPES}")
else()
    message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")
endif()

if(MSVC)
    message(STATUS "Runtime:    MSVC dynamic (/MD, /MDd for Debug)")
elseif(MINGW)
    message(STATUS "Runtime:    MinGW static runtime")
endif()

message(STATUS "Output:     ${CMAKE_BINARY_DIR}/plugins/${PLUGIN_NAME}")
message(STATUS "======================================")

# Keep compile_commands.json at the project root for clangd when using
# Ninja or Makefiles with a separate build directory.
if(CMAKE_EXPORT_COMPILE_COMMANDS AND NOT CMAKE_GENERATOR MATCHES "Visual Studio")
    if(NOT CMAKE_BINARY_DIR STREQUAL "${CMAKE_SOURCE_DIR}/build")
        add_custom_command(TARGET ${PLUGIN_NAME} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_BINARY_DIR}/compile_commands.json"
                "${CMAKE_SOURCE_DIR}/compile_commands.json"
            COMMENT "Updating compile_commands.json for clangd"
            VERBATIM
        )
    endif()
endif()
