# Retiring approvals in a reused build must not leave files in an old bundle.
# This guard also works when the new configuration has no Python dependency.
function(_t3k_check_retired contents)
    set(_a2_retired "${contents}/Resources/A2Calibration")
    if(EXISTS "${_a2_retired}" OR IS_SYMLINK "${_a2_retired}")
        message(FATAL_ERROR "Stale A2 calibration directory after opt-out: ${_a2_retired}. Remove the generated bundle before rebuilding.")
    endif()
endfunction()

if(CMAKE_SCRIPT_MODE_FILE AND DEFINED T3K_A2_OPT_OUT_BUNDLE_CONTENTS)
    _t3k_check_retired("${T3K_A2_OPT_OUT_BUNDLE_CONTENTS}")
    return()
elseif(CMAKE_SCRIPT_MODE_FILE AND DEFINED T3K_A2_BUNDLE_INDEX)
    # Entries are data, never CMake scripts. A target can disappear on
    # reconfigure, along with the generator expression for its bundle.
    file(GLOB _entries LIST_DIRECTORIES FALSE "${T3K_A2_BUNDLE_INDEX}/*.path")
    foreach(_entry IN LISTS _entries)
        if(IS_SYMLINK "${_entry}")
            message(FATAL_ERROR "Invalid A2 bundle path entry: ${_entry}")
        endif()
        file(READ "${_entry}" _contents)
        if(NOT IS_ABSOLUTE "${_contents}" OR NOT _contents MATCHES "/Contents$")
            message(FATAL_ERROR "Invalid A2 bundle path entry: ${_entry}")
        endif()
        _t3k_check_retired("${_contents}")
    endforeach()
    return()
endif()

# Release operators supply all three pins explicitly. With no pins, a fresh
# build has no A2 resources, Python requirement, or generated lookup.
set(T3K_A2_CALIBRATION_MANIFEST "" CACHE STRING "Absolute path to the approved A2 calibration manifest")
set(T3K_A2_CALIBRATION_MANIFEST_SHA256 "" CACHE STRING "Independently supplied SHA-256 of the A2 manifest")
set(T3K_A2_CALIBRATION_PROVIDER_BUILD "" CACHE STRING "Expected provider build ID from the verified release SDK")

set(_a2_resources)
set(_a2_pins)
set(_a2_enabled FALSE)
if(NOT T3K_A2_CALIBRATION_MANIFEST STREQUAL "" OR
   NOT T3K_A2_CALIBRATION_MANIFEST_SHA256 STREQUAL "" OR
   NOT T3K_A2_CALIBRATION_PROVIDER_BUILD STREQUAL "")
    if(T3K_A2_CALIBRATION_MANIFEST STREQUAL "" OR
       T3K_A2_CALIBRATION_MANIFEST_SHA256 STREQUAL "" OR
       T3K_A2_CALIBRATION_PROVIDER_BUILD STREQUAL "" OR
       NOT Pulp_VERSION)
        message(FATAL_ERROR "A2 calibration requires a manifest, its independent SHA-256, a provider build pin, and the exact Pulp package version")
    endif()
    if(T3K_A2_CALIBRATION_MANIFEST MATCHES "[;\r\n]")
        message(FATAL_ERROR "A2 calibration manifest path contains a CMake list separator or newline")
    endif()
    set(_a2_enabled TRUE)
endif()

if(_a2_enabled)
    find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
    set(_a2_helper "${CMAKE_CURRENT_LIST_DIR}/../../tools/release/stage_a2_calibration.py")
    set(_a2_stage "${CMAKE_CURRENT_BINARY_DIR}/Tone3000A2Calibration")
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" -B "${_a2_helper}" stage
            "--manifest=${T3K_A2_CALIBRATION_MANIFEST}"
            "--manifest-sha256=${T3K_A2_CALIBRATION_MANIFEST_SHA256}"
            "--sdk-version=${Pulp_VERSION}"
            "--provider-build=${T3K_A2_CALIBRATION_PROVIDER_BUILD}"
            "--output=${_a2_stage}"
        OUTPUT_VARIABLE _a2_pin_lines
        OUTPUT_STRIP_TRAILING_WHITESPACE
        COMMAND_ERROR_IS_FATAL ANY)
    string(REPLACE "\n" ";" _a2_pins "${_a2_pin_lines}")
    cmake_path(GET T3K_A2_CALIBRATION_MANIFEST PARENT_PATH _a2_input_dir)
    set(_a2_inputs "${_a2_helper}" "${T3K_A2_CALIBRATION_MANIFEST}")
    foreach(_a2_pin IN LISTS _a2_pins)
        string(REGEX REPLACE ":[a-f0-9]+$" "" _a2_name "${_a2_pin}")
        list(APPEND _a2_inputs "${_a2_input_dir}/${_a2_name}")
        list(APPEND _a2_resources "${_a2_stage}/A2Calibration/${_a2_name}")
    endforeach()
    if(NOT CMAKE_SCRIPT_MODE_FILE)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_a2_inputs}")
    endif()
endif()

function(t3k_add_a2_calibration_resources target)
    if(CMAKE_SCRIPT_MODE_FILE)
        return()
    endif()
    # A fresh configure can discard every cached option while retaining
    # earlier bundles. Always verify absence on the Python-free path.
    set(_index "${CMAKE_CURRENT_BINARY_DIR}/Tone3000A2BundlePaths")
    if(NOT _a2_enabled)
        add_custom_target(${target}_A2RetiredBundles
            COMMAND "${CMAKE_COMMAND}" "-DT3K_A2_BUNDLE_INDEX=${_index}"
                -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}"
            VERBATIM)
    else()
        # file(GENERATE) replaces the target/configuration entry at the
        # end of this configure. Retain each earlier destination once, even
        # if a still-enabled format changes output name or directory.
        file(GLOB previous LIST_DIRECTORIES FALSE "${_index}/${target}_*.path")
        foreach(entry IN LISTS previous)
            if(IS_SYMLINK "${entry}")
                message(FATAL_ERROR "Invalid A2 bundle path entry: ${entry}")
            endif()
            file(SHA256 "${entry}" digest)
            set(history "${_index}/previous-${digest}.path")
            if(IS_SYMLINK "${history}")
                message(FATAL_ERROR "Invalid A2 bundle path entry: ${history}")
            endif()
            file(COPY_FILE "${entry}" "${history}" ONLY_IF_DIFFERENT)
        endforeach()
        target_include_directories(${target}_Core PUBLIC "${_a2_stage}")
        target_compile_definitions(${target}_Core PUBLIC T3K_HAS_A2_CALIBRATION_APPROVALS=1)
        set_source_files_properties(${_a2_resources} PROPERTIES
            HEADER_FILE_ONLY TRUE
            MACOSX_PACKAGE_LOCATION Resources/A2Calibration)
    endif()
    foreach(format IN ITEMS Standalone AU CLAP VST3 AAX AUv3 AUv3Host)
        set(bundle "${target}_${format}")
        if(TARGET ${bundle})
            set(bundle_records)
            if(_a2_enabled)
                # Preserve actual Pulp output paths outside CMakeFiles so
                # --fresh and disabled AAX or AUv3 targets cannot hide them.
                file(GENERATE OUTPUT "${_index}/${bundle}-$<CONFIG>.path"
                    CONTENT "$<TARGET_BUNDLE_CONTENT_DIR:${bundle}>")
                target_sources(${bundle} PRIVATE ${_a2_resources})
                foreach(resource IN LISTS _a2_resources)
                    cmake_path(GET resource FILENAME name)
                    list(APPEND bundle_records "$<TARGET_BUNDLE_CONTENT_DIR:${bundle}>/Resources/A2Calibration/${name}")
                endforeach()
                set(audit_command "${Python3_EXECUTABLE}" -B "${_a2_helper}" audit
                    "--output=${_a2_stage}"
                    "--bundle-contents=$<TARGET_BUNDLE_CONTENT_DIR:${bundle}>"
                    ${_a2_pins})
            else()
                add_dependencies(${bundle} ${target}_A2RetiredBundles)
                set(audit_command "${CMAKE_COMMAND}"
                    "-DT3K_A2_OPT_OUT_BUNDLE_CONTENTS=$<TARGET_BUNDLE_CONTENT_DIR:${bundle}>"
                    -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}")
            endif()
            # Depend on CMake's bundle copies so the audit sees the new bytes.
            # Keep it on the bundle path even for explicit incremental targets.
            add_custom_target(${bundle}_A2CalibrationAudit
                COMMAND ${audit_command}
                DEPENDS ${bundle_records}
                VERBATIM)
            add_dependencies(${bundle} ${bundle}_A2CalibrationAudit)
            add_custom_command(TARGET ${bundle} POST_BUILD
                COMMAND ${audit_command}
                VERBATIM)
        endif()
    endforeach()
endfunction()
