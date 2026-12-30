# Check the dedicated evidence output before staging resources or following
# paths. Multi-config generators insert one configuration directory.
function(_t3k_verify_evidence_directory root)
    set(evidence "${root}/A2AdmissionEvidence")
    if(IS_SYMLINK "${evidence}")
        message(FATAL_ERROR "Linked A2 evidence directory: ${evidence}")
    endif()
    file(GLOB children LIST_DIRECTORIES TRUE "${evidence}/*")
    foreach(child IN LISTS children)
        if(IS_SYMLINK "${child}")
            message(FATAL_ERROR "Linked A2 evidence path: ${child}")
        endif()
    endforeach()
    file(GLOB apps LIST_DIRECTORIES TRUE "${evidence}/*.app" "${evidence}/*/*.app")
    foreach(app IN LISTS apps)
        if(IS_SYMLINK "${app}" OR IS_SYMLINK "${app}/Contents")
            message(FATAL_ERROR "Linked A2 evidence bundle: ${app}")
        endif()
        list(FIND T3K_A2_CONFIGURED_EVIDENCE "${app}/Contents" index)
        if(index EQUAL -1)
            message(FATAL_ERROR "Retired A2 evidence renderer in the build tree: ${app}. Use a separate clean build directory.")
        endif()
    endforeach()
endfunction()

if(CMAKE_SCRIPT_MODE_FILE AND DEFINED T3K_A2_EVIDENCE_ROOT)
    _t3k_verify_evidence_directory("${T3K_A2_EVIDENCE_ROOT}")
    return()
endif()

# The CLI, processor and format-only builds can all reuse a former evidence
# tree. Check on configure and again if an app is restored between builds.
function(t3k_add_a2_calibration_resources target)
    if(CMAKE_SCRIPT_MODE_FILE)
        return()
    endif()
    add_custom_target(${target}_A2EvidenceDirectory
        COMMAND "${CMAKE_COMMAND}" "-DT3K_A2_EVIDENCE_ROOT=${CMAKE_CURRENT_BINARY_DIR}"
            "-DT3K_A2_CONFIGURED_EVIDENCE=${T3K_A2_CONFIGURED_EVIDENCE}"
            -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}"
        VERBATIM)
    add_dependencies(${target}_Core ${target}_A2EvidenceDirectory)
    if(NOT T3K_FORMAT_TEST_ONLY)
        _t3k_attach_calibration(${target})
        add_dependencies(${target}_A2RetiredBundles ${target}_A2EvidenceDirectory)
    endif()
endfunction()

if(NOT CMAKE_SCRIPT_MODE_FILE)
    # A renderer can remain enabled while a configuration is removed.
    # Compute one inventory for configure, CLI, and bundle retirement.
    set(T3K_A2_CONFIGURED_EVIDENCE "")
    if(T3K_A2_ADMISSION_RENDERER)
        set(_a2_output "${CMAKE_CURRENT_BINARY_DIR}/A2AdmissionEvidence")
        set(_a2_image_name "TONE3000 Native Preview")
        get_property(_a2_multi GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
        if(_a2_multi)
            set(_a2_configs "${CMAKE_CONFIGURATION_TYPES}")
        else()
            set(_a2_configs "${CMAKE_BUILD_TYPE}")
            list(APPEND T3K_A2_CONFIGURED_EVIDENCE "${_a2_output}/${_a2_image_name}.app/Contents")
        endif()
        foreach(config IN LISTS _a2_configs)
            if(NOT config MATCHES "^[A-Za-z0-9_+-]+$")
                message(FATAL_ERROR "Invalid A2 evidence configuration: ${config}")
            endif()
            if(_a2_multi)
                list(APPEND T3K_A2_CONFIGURED_EVIDENCE "${_a2_output}/${config}/${_a2_image_name}.app/Contents")
            endif()
        endforeach()
    endif()
    _t3k_verify_evidence_directory("${CMAKE_CURRENT_BINARY_DIR}")
    if(T3K_FORMAT_TEST_ONLY)
        return()
    endif()
endif()

# Retiring approvals in a reused build must not leave files in an old bundle.
# This guard also works when the new configuration has no Python dependency.
function(_t3k_check_retired contents)
    set(_a2_retired "${contents}/Resources/A2Calibration")
    if(EXISTS "${_a2_retired}" OR IS_SYMLINK "${_a2_retired}")
        message(FATAL_ERROR "Stale A2 calibration directory after opt-out: ${_a2_retired}. Remove the generated bundle before rebuilding.")
    endif()
    # An omitted product can retain its table even if its resource directory
    # has already gone. Scan each image, including all slices of helpers,
    # without adding a Python requirement to ordinary CPU-only builds.
    set(_macos "${contents}/MacOS")
    if(IS_SYMLINK "${_macos}")
        message(FATAL_ERROR "Linked executable directory during A2 retirement: ${_macos}")
    endif()
    file(GLOB _images LIST_DIRECTORIES FALSE "${_macos}/*")
    foreach(_image IN LISTS _images)
        if(IS_SYMLINK "${_image}")
            message(FATAL_ERROR "Linked executable during A2 retirement: ${_image}")
        endif()
        file(STRINGS "${_image}" _stale LIMIT_COUNT 1 NO_HEX_CONVERSION
            REGEX "T3K-A2-TIMING-v1=|T3K-A2-TIMING-LINK-v|__t3k_a2_timing")
        if(NOT "${_stale}" STREQUAL "")
            message(FATAL_ERROR "Bundle retains a withdrawn timing approval after opt-out: ${_image}")
        endif()
    endforeach()
endfunction()

if(CMAKE_SCRIPT_MODE_FILE AND DEFINED T3K_A2_OPT_OUT_BUNDLE_CONTENTS)
    _t3k_check_retired("${T3K_A2_OPT_OUT_BUNDLE_CONTENTS}")
    return()
elseif(CMAKE_SCRIPT_MODE_FILE AND DEFINED T3K_A2_BUNDLE_ROOT)
    # Scan the dedicated binary tree, including products whose targets
    # disappeared. A clean configure may have erased all cached metadata.
    cmake_policy(SET CMP0009 NEW)
    cmake_policy(SET CMP0057 NEW)
    if(NOT IS_ABSOLUTE "${T3K_A2_BUNDLE_ROOT}" OR
       NOT IS_DIRECTORY "${T3K_A2_BUNDLE_ROOT}" OR IS_SYMLINK "${T3K_A2_BUNDLE_ROOT}" OR
       T3K_A2_BUNDLE_ROOT STREQUAL "/")
        message(FATAL_ERROR "Invalid A2 build root")
    endif()
    file(GLOB_RECURSE _entries LIST_DIRECTORIES TRUE "${T3K_A2_BUNDLE_ROOT}/*")
    foreach(_entry IN LISTS _entries)
        if(_entry MATCHES "/Contents$" OR _entry MATCHES "[.](app|aaxplugin|appex|vst3|clap|component)$")
            if(IS_SYMLINK "${_entry}")
                message(FATAL_ERROR "Linked A2 bundle path during retirement: ${_entry}")
            endif()
            if(_entry MATCHES "/Contents$" AND NOT _entry IN_LIST T3K_A2_ACTIVE)
                # A sibling configuration can have a valid but inactive
                # evidence app. Audit its existing records and linked image
                # below, exactly as for the other inactive bundles.
                if(_entry MATCHES "/A2AdmissionEvidence/([^/]+/)?[^/]+[.]app/Contents$" AND
                   NOT _entry IN_LIST T3K_A2_CONFIGURED_EVIDENCE)
                    message(FATAL_ERROR "Retired A2 evidence renderer in the build tree: ${_entry}. Use a separate clean build directory.")
                endif()
                set(_records "${_entry}/Resources/A2Calibration")
                if(DEFINED T3K_A2_TIMING_AUDIT_HELPER)
                    execute_process(
                        COMMAND "${T3K_A2_PYTHON}" -B "${T3K_A2_TIMING_AUDIT_HELPER}" audit-retired
                            "--output=${T3K_A2_TIMING_STAGE}"
                            "--calibration=${T3K_A2_CALIBRATION_MANIFEST}"
                            "--calibration-sha256=${T3K_A2_CALIBRATION_MANIFEST_SHA256}"
                            "--timing=${T3K_A2_TIMING_MANIFEST}"
                            "--timing-sha256=${T3K_A2_TIMING_MANIFEST_SHA256}"
                            "--sdk-version=${Pulp_VERSION}"
                            "--provider-build=${T3K_A2_CALIBRATION_PROVIDER_BUILD}"
                            "--bundle-contents=${_entry}"
                        RESULT_VARIABLE _timing_status)
                    if(NOT _timing_status STREQUAL "0")
                        message(FATAL_ERROR "Retired A2 bundle has stale timing approval: ${_entry}. Remove this generated bundle or rebuild its target.")
                    endif()
                elseif(DEFINED T3K_A2_TIMING_WITHDRAWN)
                    execute_process(
                        COMMAND "${T3K_A2_PYTHON}" -B "${T3K_A2_TIMING_HELPER}" withdraw
                            "--output=${T3K_A2_TIMING_STAGE}" "--bundle-contents=${_entry}"
                        RESULT_VARIABLE _timing_status)
                    if(NOT _timing_status STREQUAL "0")
                        message(FATAL_ERROR "Retired A2 bundle has withdrawn timing approval: ${_entry}. Remove this generated bundle or rebuild its target.")
                    endif()
                endif()
                if(NOT DEFINED T3K_A2_AUDIT_HELPER)
                    _t3k_check_retired("${_entry}")
                elseif(EXISTS "${_records}" OR IS_SYMLINK "${_records}")
                    # A renamed or disabled product must still match the new
                    # generation. Do not change a bundle we no longer build.
                    execute_process(
                        COMMAND "${T3K_A2_PYTHON}" -B "${T3K_A2_AUDIT_HELPER}" audit
                            "--output=${T3K_A2_STAGE}" "--bundle-contents=${_entry}" ${T3K_A2_PINS}
                        RESULT_VARIABLE _status)
                    if(NOT _status STREQUAL "0")
                        message(FATAL_ERROR "Retired A2 bundle has stale calibration: ${_entry}. Remove this generated bundle or rebuild its target.")
                    endif()
                endif()
            endif()
        endif()
    endforeach()
    return()
endif()

# Release operators supply all three pins explicitly. With no pins, a fresh
# build has no A2 resources, Python requirement, or generated lookup.
set(T3K_A2_CALIBRATION_MANIFEST "" CACHE STRING "Absolute path to the approved A2 calibration manifest")
set(T3K_A2_CALIBRATION_MANIFEST_SHA256 "" CACHE STRING "Independently supplied SHA-256 of the A2 manifest")
set(T3K_A2_CALIBRATION_PROVIDER_BUILD "" CACHE STRING "Expected provider build ID from the verified release SDK")

set(T3K_A2_TIMING_MANIFEST "" CACHE STRING "Absolute path to approved A2 worker timing observations")
set(T3K_A2_TIMING_MANIFEST_SHA256 "" CACHE STRING "Independent SHA-256 of the approved A2 timing manifest")
set(_t3k_a2_release_sdk_version "1.321.0")
set(_a2_timing FALSE)

function(_t3k_require_a2_sha256 value label)
    string(LENGTH "${value}" _length)
    if(NOT _length EQUAL 64 OR NOT "${value}" MATCHES "^[a-f0-9]+$")
        message(FATAL_ERROR "${label} must be exactly 64 lowercase hexadecimal characters")
    endif()
    if("${value}" MATCHES "^0+$")
        message(FATAL_ERROR "${label} must not be all zeros")
    endif()
endfunction()

if(NOT T3K_A2_TIMING_MANIFEST STREQUAL "" OR NOT T3K_A2_TIMING_MANIFEST_SHA256 STREQUAL "")
    if(T3K_A2_TIMING_MANIFEST STREQUAL "" OR T3K_A2_TIMING_MANIFEST_SHA256 STREQUAL "" OR
       T3K_A2_CALIBRATION_MANIFEST STREQUAL "" OR T3K_A2_TIMING_MANIFEST MATCHES "[;\r\n]")
        message(FATAL_ERROR "A2 timing requires the calibration pins, a timing manifest and its independent SHA-256")
    endif()
    _t3k_require_a2_sha256("${T3K_A2_TIMING_MANIFEST_SHA256}" "A2 timing SHA-256")
    set(_a2_timing TRUE)
endif()

set(_a2_resources)
set(_a2_pins)
set(_a2_enabled FALSE)
set(_a2_stage "${CMAKE_CURRENT_BINARY_DIR}/Tone3000A2Calibration")
if(NOT T3K_A2_CALIBRATION_MANIFEST STREQUAL "" OR
   NOT T3K_A2_CALIBRATION_MANIFEST_SHA256 STREQUAL "" OR
   NOT T3K_A2_CALIBRATION_PROVIDER_BUILD STREQUAL "")
    if(T3K_A2_CALIBRATION_MANIFEST STREQUAL "" OR
       T3K_A2_CALIBRATION_MANIFEST_SHA256 STREQUAL "" OR
       T3K_A2_CALIBRATION_PROVIDER_BUILD STREQUAL "" OR
       NOT Pulp_VERSION)
        message(FATAL_ERROR "A2 calibration requires a manifest, its independent SHA-256, a provider build pin, and the exact Pulp package version")
    endif()
    if(NOT "${Pulp_VERSION}" STREQUAL "${_t3k_a2_release_sdk_version}")
        message(FATAL_ERROR "A2 release approvals require Pulp_VERSION ${_t3k_a2_release_sdk_version} (got ${Pulp_VERSION})")
    endif()
    if(T3K_A2_CALIBRATION_MANIFEST MATCHES "[;\r\n]")
        message(FATAL_ERROR "A2 calibration manifest path contains a CMake list separator or newline")
    endif()
    set(_a2_enabled TRUE)
endif()

if(_a2_enabled)
    find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
    set(_a2_helper "${CMAKE_CURRENT_LIST_DIR}/../../tools/release/stage_a2_calibration.py")
    set(_a2_script_dir "${CMAKE_CURRENT_LIST_DIR}/../../tools/release")
    set(_a2_timing_helper "${_a2_script_dir}/stage_a2_timing.py")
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
    if(_a2_timing)
        set(_a2_timing_args
            "--calibration=${T3K_A2_CALIBRATION_MANIFEST}"
            "--calibration-sha256=${T3K_A2_CALIBRATION_MANIFEST_SHA256}"
            "--timing=${T3K_A2_TIMING_MANIFEST}"
            "--timing-sha256=${T3K_A2_TIMING_MANIFEST_SHA256}"
            "--sdk-version=${Pulp_VERSION}"
            "--provider-build=${T3K_A2_CALIBRATION_PROVIDER_BUILD}"
            "--output=${_a2_stage}")
        execute_process(
            COMMAND "${Python3_EXECUTABLE}" -B "${_a2_timing_helper}" generate ${_a2_timing_args}
            COMMAND_ERROR_IS_FATAL ANY)
        list(APPEND _a2_inputs "${_a2_timing_helper}" "${_a2_script_dir}/a2_measured_timing.py"
            "${T3K_A2_TIMING_MANIFEST}")
    endif()
    if(NOT CMAKE_SCRIPT_MODE_FILE)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_a2_inputs}")
    endif()
endif()

# Keep the evidence renderer out of the format list and the default build.
# The product and the isolated linkage test share this target definition.
function(t3k_add_a2_admission_renderer target renderer version)
    if(T3K_A2_ADMISSION_RENDERER)
        if(NOT _a2_enabled OR NOT _a2_timing)
            message(FATAL_ERROR
                "T3K_A2_ADMISSION_RENDERER requires all production calibration and timing inputs")
        endif()
        string(TOUPPER "${PULP_GPU_AUDIO_HAS_DAWN_SHARED_IO}" _a2_shared_io)
        if(NOT T3K_A2_PROVIDER_API_AVAILABLE OR NOT _a2_shared_io MATCHES "^(1|ON|YES|TRUE)$")
            message(FATAL_ERROR "A2 admission requires a calibrated provider and shared I/O")
        endif()
        add_executable(${target}_A2AdmissionImage EXCLUDE_FROM_ALL MACOSX_BUNDLE
            "${renderer}")
        target_compile_features(${target}_A2AdmissionImage PRIVATE cxx_std_23)
        target_link_libraries(${target}_A2AdmissionImage PRIVATE
            ${target}::Processor Pulp::host "-framework CoreFoundation")
        target_compile_definitions(${target}_A2AdmissionImage PRIVATE T3K_A2_ADMISSION_RENDERER=1)
        set_target_properties(${target}_A2AdmissionImage PROPERTIES
            OUTPUT_NAME "${_a2_image_name}"
            RUNTIME_OUTPUT_DIRECTORY "${_a2_output}"
            MACOSX_BUNDLE_BUNDLE_NAME "TONE3000 Native Preview"
            MACOSX_BUNDLE_GUI_IDENTIFIER "com.generouscorp.tone3000.a2admission"
            MACOSX_BUNDLE_BUNDLE_VERSION "${version}"
            MACOSX_BUNDLE_SHORT_VERSION_STRING "${version}")
        # CMAKE_RUNTIME_OUTPUT_DIRECTORY_<CONFIG> initializes a property
        # that takes precedence over RUNTIME_OUTPUT_DIRECTORY. Constrain
        # the private image even when a parent overrides its own outputs.
        foreach(config IN LISTS _a2_configs)
            string(TOUPPER "${config}" key)
            set(directory "${_a2_output}")
            if(_a2_multi)
                string(APPEND directory "/${config}")
            endif()
            set_target_properties(${target}_A2AdmissionImage PROPERTIES
                "RUNTIME_OUTPUT_DIRECTORY_${key}" "${directory}"
                "OUTPUT_NAME_${key}" "${_a2_image_name}"
                "${key}_POSTFIX" "")
        endforeach()
    endif()
endfunction()

function(_t3k_attach_calibration target)
    # A fresh configure can discard every cached option while retaining
    # earlier bundles. Always verify absence on the Python-free path.
    if(CMAKE_CURRENT_BINARY_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
        message(FATAL_ERROR "Use a dedicated build directory for TONE3000 bundles")
    endif()
    if(NOT _a2_enabled)
        add_custom_target(${target}_A2RetiredBundles
            COMMAND "${CMAKE_COMMAND}" "-DT3K_A2_BUNDLE_ROOT=${CMAKE_CURRENT_BINARY_DIR}"
                -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}"
            VERBATIM)
    else()
        target_include_directories(${target}_Core PUBLIC "${_a2_stage}")
        target_compile_definitions(${target}_Core PUBLIC T3K_HAS_A2_CALIBRATION_APPROVALS=1)
        if(_a2_timing)
            # The generated table includes the source selector. Processor-only
            # builds expose the native root but do not add its src directory.
            target_include_directories(${target}_Core BEFORE PUBLIC "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src")
            # Reconstruct and compare the table even on incremental builds.
            add_custom_target(${target}_A2TimingAudit
                COMMAND "${Python3_EXECUTABLE}" -B "${_a2_timing_helper}" audit ${_a2_timing_args}
                VERBATIM)
            add_dependencies(${target}_Core ${target}_A2TimingAudit)
            set(_a2_timing_header "${_a2_stage}/A2MeasuredTimingApprovals.hpp")
            target_compile_definitions(${target}_Core PUBLIC
                T3K_HAS_A2_MEASURED_TIMING_APPROVALS=1
                "T3K_A2_MEASURED_TIMING_HEADER=\"${_a2_timing_header}\"")
        endif()
        set(active)
        foreach(format IN ITEMS Standalone AU CLAP VST3 AAX AUv3 AUv3Host)
            if(TARGET ${target}_${format})
                list(APPEND active "$<TARGET_BUNDLE_CONTENT_DIR:${target}_${format}>")
            endif()
        endforeach()
        # The admission renderer is a private evidence bundle. Keep it in the
        # active set so production retirement scans do not classify its
        # approved inputs as an omitted shipping product. It is intentionally
        # absent from _formats and never receives distribution resources.
        if(TARGET ${target}_A2AdmissionImage)
            list(APPEND active "$<TARGET_BUNDLE_CONTENT_DIR:${target}_A2AdmissionImage>")
        endif()
        if(_a2_timing)
            set(_a2_timing_retirement_args
                "-DT3K_A2_TIMING_AUDIT_HELPER=${_a2_timing_helper}"
                "-DT3K_A2_TIMING_STAGE=${_a2_stage}"
                "-DT3K_A2_CALIBRATION_MANIFEST=${T3K_A2_CALIBRATION_MANIFEST}"
                "-DT3K_A2_CALIBRATION_MANIFEST_SHA256=${T3K_A2_CALIBRATION_MANIFEST_SHA256}"
                "-DT3K_A2_TIMING_MANIFEST=${T3K_A2_TIMING_MANIFEST}"
                "-DT3K_A2_TIMING_MANIFEST_SHA256=${T3K_A2_TIMING_MANIFEST_SHA256}"
                "-DT3K_A2_CALIBRATION_PROVIDER_BUILD=${T3K_A2_CALIBRATION_PROVIDER_BUILD}"
                "-DPulp_VERSION=${Pulp_VERSION}")
        else()
            set(_a2_timing_retirement_args
                "-DT3K_A2_TIMING_WITHDRAWN=1"
                "-DT3K_A2_TIMING_HELPER=${_a2_timing_helper}"
                "-DT3K_A2_TIMING_STAGE=${_a2_stage}")
        endif()
        add_custom_target(${target}_A2RetiredBundles
            COMMAND "${CMAKE_COMMAND}" "-DT3K_A2_BUNDLE_ROOT=${CMAKE_CURRENT_BINARY_DIR}"
                "-DT3K_A2_CONFIGURED_EVIDENCE=${T3K_A2_CONFIGURED_EVIDENCE}"
                "-DT3K_A2_ACTIVE=${active}" "-DT3K_A2_AUDIT_HELPER=${_a2_helper}"
                "-DT3K_A2_PYTHON=${Python3_EXECUTABLE}" "-DT3K_A2_STAGE=${_a2_stage}"
                "-DT3K_A2_PINS=${_a2_pins}" ${_a2_timing_retirement_args}
                -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}"
            VERBATIM)
    endif()
    if(TARGET ${target}_Core)
        add_dependencies(${target}_Core ${target}_A2RetiredBundles)
    endif()
    set(_a2_bundle_targets)
    foreach(format IN ITEMS Standalone AU CLAP VST3 AAX AUv3 AUv3Host)
        if(TARGET ${target}_${format})
            list(APPEND _a2_bundle_targets "${target}_${format}")
        endif()
    endforeach()
    if(TARGET ${target}_A2AdmissionImage)
        list(APPEND _a2_bundle_targets "${target}_A2AdmissionImage")
    endif()
    foreach(bundle IN LISTS _a2_bundle_targets)
        if(_a2_enabled)
            # The helper owns all record writes, including replacements.
            # CMake's normal resource copy runs before target audits and
            # can follow a reused bundle's linked resource directory.
            set(args "--output=${_a2_stage}"
                "--bundle-contents=$<TARGET_BUNDLE_CONTENT_DIR:${bundle}>"
                ${_a2_pins})
            set(install_command "${Python3_EXECUTABLE}" -B "${_a2_helper}" populate ${args})
            set(audit_command "${Python3_EXECUTABLE}" -B "${_a2_helper}" audit ${args})
        else()
            set(audit_command "${CMAKE_COMMAND}"
                "-DT3K_A2_OPT_OUT_BUNDLE_CONTENTS=$<TARGET_BUNDLE_CONTENT_DIR:${bundle}>"
                -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}")
            set(install_command ${audit_command})
        endif()
        add_custom_target(${bundle}_A2CalibrationAudit
            COMMAND ${install_command}
            VERBATIM)
        add_dependencies(${bundle}_A2CalibrationAudit ${target}_A2RetiredBundles)
        add_custom_command(TARGET ${bundle} POST_BUILD
            COMMAND ${audit_command}
            VERBATIM)
        add_dependencies(${bundle} ${bundle}_A2CalibrationAudit)
        if(_a2_enabled)
            if(_a2_timing)
                set(_verify_timing audit-bundle ${_a2_timing_args})
            else()
                set(_verify_timing withdraw)
            endif()
            # The identity is part of the compiled table. Never update
            # product evidence before linking has succeeded.
            set(_verify_admission)
            if(bundle STREQUAL "${target}_A2AdmissionImage")
                set(_verify_admission "--admission-image")
            endif()
            set(verify_image "${Python3_EXECUTABLE}" -B "${_a2_timing_helper}" ${_verify_timing}
                "--bundle-contents=$<TARGET_BUNDLE_CONTENT_DIR:${bundle}>" ${_verify_admission})
            add_custom_command(TARGET ${bundle} POST_BUILD COMMAND ${verify_image} VERBATIM)
            if(bundle STREQUAL "${target}_A2AdmissionImage")
                # The public build target runs even on a no-op link. Restored
                # evidence must match the compiled timing table on every use.
                add_custom_target(${target}_A2Admission
                    COMMAND ${audit_command}
                    COMMAND ${verify_image}
                    DEPENDS ${bundle}
                    VERBATIM)
            endif()
        endif()
    endforeach()
endfunction()
