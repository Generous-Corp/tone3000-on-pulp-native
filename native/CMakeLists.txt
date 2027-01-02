cmake_minimum_required(VERSION 3.24)
project(Tone3000Native LANGUAGES C CXX)

set(T3K_SPARKLE_FEED_URL "" CACHE STRING "Appcast URL for standalone app updates")
set(T3K_PULP_SOURCE_DIR "" CACHE PATH "Pulp source checkout for Android builds")
if(ANDROID)
    if(T3K_PULP_SOURCE_DIR STREQUAL "")
        message(FATAL_ERROR "Android builds require T3K_PULP_SOURCE_DIR to point to a Pulp checkout")
    endif()
    add_subdirectory("${T3K_PULP_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/pulp" EXCLUDE_FROM_ALL)
    if(TARGET pulp-format-core AND NOT TARGET Pulp::format-core)
        add_library(Pulp::format-core ALIAS pulp-format-core)
    endif()
    if(TARGET pulp-gpu-audio AND NOT TARGET Pulp::gpu-audio)
        add_library(Pulp::gpu-audio ALIAS pulp-gpu-audio)
    endif()
elseif(T3K_SPARKLE_FEED_URL AND CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    find_package(Pulp 1.301.0 CONFIG REQUIRED)
elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    find_package(Pulp CONFIG REQUIRED)
else()
    find_package(Pulp 1.300.3 CONFIG REQUIRED)
endif()
include(cmake/Nam.cmake)
set(T3K_RESAMPLER_INCLUDE_DIR "${T3K_NAM_SOURCE_ROOT}/AudioDSPTools/dsp/ResamplingContainer")
if(NOT EXISTS "${T3K_RESAMPLER_INCLUDE_DIR}/ResamplingContainer.h")
    message(FATAL_ERROR
        "Missing the pinned AudioDSPTools resampler. Initialize plugin/AudioDSPTools "
        "with git submodule update --init --recursive, or restore it in the source bundle.")
endif()

option(T3K_PROCESSOR_ONLY "Build the offline processor tools without the editor or plugin formats" OFF)
option(T3K_FORMAT_TEST_ONLY "Build editor-free CLAP and VST3 modules for hosted verification" OFF)
option(T3K_AAX_PREVIEW "Build the optional TONE3000 Native Preview AAX plug-in" OFF)
option(T3K_A2_ADMISSION_RENDERER
    "Build the private calibrated A2 admission renderer evidence bundle" OFF)
option(T3K_REQUIRE_A2_PROVIDER
    "Fail configure unless the installed Pulp SDK exposes the calibrated A2 GPU provider API" OFF)
if(T3K_REQUIRE_A2_PROVIDER AND T3K_PROCESSOR_ONLY)
    message(FATAL_ERROR "T3K_REQUIRE_A2_PROVIDER requires a product or format build, not T3K_PROCESSOR_ONLY")
endif()
if(T3K_A2_ADMISSION_RENDERER AND
   (NOT APPLE OR NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin" OR T3K_PROCESSOR_ONLY OR T3K_FORMAT_TEST_ONLY))
    message(FATAL_ERROR
        "T3K_A2_ADMISSION_RENDERER requires a Darwin product build with calibration resources")
endif()
if(T3K_PROCESSOR_ONLY AND T3K_FORMAT_TEST_ONLY)
    message(FATAL_ERROR "Choose either offline processor tools or hosted format verification")
endif()
if(T3K_FORMAT_TEST_ONLY)
    set(_plugin_name "TONE3000 Format Test")
    set(_bundle_id "com.generouscorp.tone3000.formattest")
else()
    set(_plugin_name "TONE3000 Native Preview")
    set(_bundle_id "com.generouscorp.tone3000.preview")
endif()
set(_vendor "Generous Corp")
set(T3K_BUILD_VERSION "0.0.5" CACHE STRING "Numeric app and plugin bundle version")
if(NOT T3K_BUILD_VERSION MATCHES "^[0-9]+[.][0-9]+[.][0-9]+$")
    message(FATAL_ERROR "T3K_BUILD_VERSION must have three numeric components")
endif()
set(_plugin_version "${T3K_BUILD_VERSION}")
set(T3K_PREVIEW_TEST_COMMIT "" CACHE STRING "Private preview test label commit; empty in release builds")
string(LENGTH "${T3K_PREVIEW_TEST_COMMIT}" _preview_commit_length)
if(NOT T3K_PREVIEW_TEST_COMMIT STREQUAL "" AND
   (NOT T3K_PREVIEW_TEST_COMMIT MATCHES "^[a-f0-9]+$" OR
    _preview_commit_length LESS 7 OR _preview_commit_length GREATER 64))
    message(FATAL_ERROR "T3K_PREVIEW_TEST_COMMIT must be 7 to 64 lowercase hex digits")
endif()

if(T3K_PROCESSOR_ONLY)
    add_library(Tone3000Native_Core STATIC src/Processor.cpp src/PitchStage.cpp)
    add_library(Tone3000Native::Processor ALIAS Tone3000Native_Core)
    target_include_directories(Tone3000Native_Core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_definitions(Tone3000Native_Core PUBLIC
        PULP_PLUGIN_NAME="${_plugin_name}"
        PULP_BUNDLE_ID="${_bundle_id}"
        PULP_PLUGIN_VENDOR="${_vendor}"
        PULP_PLUGIN_VERSION="${_plugin_version}")
    target_link_libraries(Tone3000Native_Core PUBLIC Pulp::format-core)
else()
    set(PULP_PLUGIN_ENTRY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src")
    if(T3K_FORMAT_TEST_ONLY)
        set(_editor NO_EDITOR)
        set(_formats VST3 CLAP)
        set(_component_code TnFt)
    else()
        include("${Pulp_DIR}/PulpVellumEditorPackage.cmake")

        include(cmake/UpstreamReceipt.cmake)
        configure_file(src/UpstreamSource.hpp.in generated/UpstreamSource.hpp @ONLY)

        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS assets/t3k.svg)
        file(READ "${CMAKE_CURRENT_SOURCE_DIR}/assets/t3k.svg" T3K_EDITOR_LOGO)
        configure_file(src/EditorAssets.hpp.in generated/EditorAssets.hpp @ONLY)

        pulp_add_vellum_editor_package(tone3000-controls
            VIEW_HEADER src/LevelControls.hpp
            VIEW_TYPE t3k::LevelControls
            SOURCES vendor/qrcodegen/qrcodegen.cpp src/CatalogSocket.cpp src/CatalogSession.cpp
                src/CatalogKeychain.cpp)
        pulp_add_binary_data(tone3000_tuner_font
            SOURCES assets/RobotoMono-Regular.ttf)
        target_link_libraries(tone3000-controls INTERFACE tone3000_tuner_font)
        if(TARGET skia::skia)
            add_executable(tone3000-capture-main EXCLUDE_FROM_ALL tools/capture-main.cpp)
            target_include_directories(tone3000-capture-main PRIVATE
                "${CMAKE_CURRENT_BINARY_DIR}/generated"
                "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/Dependencies/nlohmann")
            # Keep the raster and PNG libraries, but use the product's WebGPU
            # entry points. A second static Dawn has an uninitialized proc table.
            if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND TARGET Vellum::SkiaDawnProvider
                    AND PULP_SKIA_PROVIDES_DAWN)
                get_target_property(_raster_links skia::skia INTERFACE_LINK_LIBRARIES)
                list(REMOVE_ITEM _raster_links "${PULP_SKIA_DAWN_ARCHIVE}")
                target_include_directories(tone3000-capture-main SYSTEM PRIVATE
                    "$<TARGET_PROPERTY:skia::skia,INTERFACE_INCLUDE_DIRECTORIES>")
                target_compile_definitions(tone3000-capture-main PRIVATE
                    "$<TARGET_PROPERTY:skia::skia,INTERFACE_COMPILE_DEFINITIONS>")
                target_link_libraries(tone3000-capture-main PRIVATE Vellum::SkiaDawnProvider ${_raster_links})
            else()
                target_link_libraries(tone3000-capture-main PRIVATE skia::skia)
            endif()
            target_link_libraries(tone3000-capture-main PRIVATE tone3000-controls Tone3000Native_Core Pulp::host)
            target_compile_features(tone3000-capture-main PRIVATE cxx_std_23)
            target_compile_definitions(tone3000-capture-main PRIVATE
                PULP_PLUGIN_VERSION="${_plugin_version}" T3K_TEST_CATALOG_GENERATION=1)
        endif()
        set(T3K_CATALOG_CLIENT_ID "$ENV{T3K_CATALOG_CLIENT_ID}" CACHE STRING "Public TONE3000 OAuth client identifier")
        if(NOT T3K_CATALOG_CLIENT_ID MATCHES "^[A-Za-z0-9._~-]*$")
            message(FATAL_ERROR "T3K_CATALOG_CLIENT_ID contains unsupported characters")
        endif()
        option(T3K_REQUIRE_CATALOG_SIGN_IN "Require catalog sign-in for a distribution build" OFF)
        if(T3K_REQUIRE_CATALOG_SIGN_IN AND T3K_CATALOG_CLIENT_ID STREQUAL "")
            message(FATAL_ERROR "Catalog sign-in is required for this build. Set T3K_CATALOG_CLIENT_ID to the registered public OAuth client ID.")
        endif()
        # Sources in this interface compile in each consumer. Set a single ID
        # there so compiler definition order can never select the product ID
        # for the offline editor harness.
        set(_capture "$<STREQUAL:$<TARGET_PROPERTY:NAME>,tone3000-capture-main>")
        target_compile_definitions(tone3000-controls INTERFACE
            T3K_CATALOG_CLIENT_ID="$<IF:${_capture},offline-test,${T3K_CATALOG_CLIENT_ID}>")
        if(NOT T3K_PREVIEW_TEST_COMMIT STREQUAL "")
            target_compile_definitions(tone3000-controls INTERFACE
                "T3K_PREVIEW_TEST_COMMIT=\"${T3K_PREVIEW_TEST_COMMIT}\"")
        endif()
        if(APPLE AND CMAKE_SYSTEM_NAME STREQUAL "Darwin")
            target_link_libraries(tone3000-controls INTERFACE "-framework Security")

            add_executable(tone3000-test-catalog-restore EXCLUDE_FROM_ALL
                tools/test-catalog-restore.cpp tools/test-catalog-session.cpp
                src/CatalogSocket.cpp src/CatalogSession.cpp)
            target_compile_features(tone3000-test-catalog-restore PRIVATE cxx_std_23)
            target_compile_definitions(tone3000-test-catalog-restore PRIVATE T3K_CATALOG_CLIENT_ID="offline-test")
            target_include_directories(tone3000-test-catalog-restore PRIVATE
                src "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/Dependencies/nlohmann")
            # Without CatalogKeychain.cpp, so no test can reach a saved sign-in.
            target_link_libraries(tone3000-test-catalog-restore PRIVATE Pulp::runtime)
        endif()

        set(_formats VST3 CLAP Standalone)
        if(T3K_AAX_PREVIEW AND NOT PULP_HAS_AAX)
            message(FATAL_ERROR "AAX was requested but is unavailable. Use an AAX-capable Pulp SDK, enable PULP_ENABLE_AAX, and set PULP_AAX_SDK_DIR to the external Avid SDK.")
        endif()
        if(T3K_AAX_PREVIEW)
            list(APPEND _formats AAX)
        endif()
        option(T3K_MACOS_AUV3 "Build a macOS AUv3 preview instead of the AUv2 component" OFF)
        set(_component_code TnPv)
        if(APPLE AND CMAKE_SYSTEM_NAME STREQUAL "Darwin")
            if(T3K_MACOS_AUV3)
                enable_language(OBJC OBJCXX)
                list(APPEND _formats AUv3)
                set(_component_code TnP3)
                set(PULP_AUV3_ENTRY_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/au_v3_entry.cpp")
            else()
                list(APPEND _formats AU)
            endif()
        endif()

        set(_editor UI tone3000-controls)
    endif()

    pulp_add_plugin(Tone3000Native
        ${_editor}
        FORMATS ${_formats}
        PLUGIN_CODE ${_component_code}
        MANUFACTURER_CODE Gnrs
        AAX_PRODUCT_CODE T3KP
        AAX_NATIVE_CODE T3KN
        PLUGIN_NAME "${_plugin_name}"
        BUNDLE_ID "${_bundle_id}"
        MANUFACTURER "${_vendor}"
        VERSION "${_plugin_version}"
        CATEGORY Effect
        AAX_PRODUCT_CODE T3KP
        AAX_NATIVE_CODE T3KN
        PROCESSOR_FACTORY createTone3000
        SOURCES src/Processor.cpp src/PitchStage.cpp)
    # Pulp's NO_EDITOR formats skip runtime staging. The audio processor
    # still links Dawn. Stage only linked libraries before the SDK's deferred
    # portability check, using the same loader path as the shipping formats.
    if(APPLE AND T3K_FORMAT_TEST_ONLY AND TARGET Vellum::SkiaDawnProvider)
        pulp_register_macho_linked_runtime_dependency_target(Vellum::SkiaDawnProvider)
        foreach(_format IN LISTS _formats)
            if(TARGET Tone3000Native_${_format})
                pulp_stage_runtime_dependencies(Tone3000Native_${_format})
            endif()
        endforeach()
    endif()
    if(T3K_AAX_PREVIEW AND TARGET Tone3000Native_AAX)
        add_custom_command(TARGET Tone3000Native_AAX POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory
                "$<TARGET_BUNDLE_CONTENT_DIR:Tone3000Native_AAX>/Factory Presets"
            COMMENT "Staging AAX factory preset directory")
    endif()
    if(APPLE)
        include(cmake/BundleIcons.cmake)
        t3k_bundle_icons(Tone3000Native "${CMAKE_CURRENT_SOURCE_DIR}/assets/icon/tone3000.png")
    endif()
    if(TARGET Tone3000Native_Standalone AND CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        if(T3K_SPARKLE_FEED_URL)
            include("${Pulp_DIR}/PulpSparkle.cmake")
            set(_sparkle_version "2.11.0")
            set(_sparkle_sha256 "34940e60a4f8a0b1c3bcbb8a6ecc15a0708b55d0b667e9a3bfc732df354bb89e")
            pulp_add_sparkle(Tone3000Native_Standalone
                VERSION "${_sparkle_version}"
                SHA256 "${_sparkle_sha256}"
                FEED_URL "${T3K_SPARKLE_FEED_URL}"
                PUBLIC_ED_KEY "UUpHihx0UWfVMbSlw2+aGsi7aysz3ZclwYyRSxpvTUU="
                RELEASES_URL "https://github.com/Generous-Corp/tone3000-on-pulp-native/releases"
                INSTALLER app
                AUTOMATIC_INSTALL OFF)
            pulp_resolve_sparkle_distribution(_sparkle_distribution
                VERSION "${_sparkle_version}" SHA256 "${_sparkle_sha256}")
            configure_file("${_sparkle_distribution}/LICENSE"
                "${CMAKE_CURRENT_BINARY_DIR}/Sparkle-LICENSE.txt" COPYONLY)
            set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/Sparkle-LICENSE.txt"
                PROPERTIES HEADER_FILE_ONLY TRUE MACOSX_PACKAGE_LOCATION Resources)
            target_sources(Tone3000Native_Standalone PRIVATE
                "${CMAKE_CURRENT_BINARY_DIR}/Sparkle-LICENSE.txt")
        endif()
    endif()
    if(NOT T3K_FORMAT_TEST_ONLY)
        target_include_directories(Tone3000Native_Core PUBLIC "${CMAKE_CURRENT_BINARY_DIR}/generated")
    endif()
endif()

target_compile_features(Tone3000Native_Core PUBLIC cxx_std_23)
target_include_directories(Tone3000Native_Core SYSTEM PUBLIC "${T3K_RESAMPLER_INCLUDE_DIR}")
if(WIN32)
    # WDL includes windows.h through ChainRate.hpp.
    target_compile_definitions(Tone3000Native_Core PUBLIC NOMINMAX)
endif()
# The bundled resampler's WDL headers require signed plain char. On Linux
# AArch64, GCC and Clang default to unsigned char.
if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR ANDROID) AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    target_compile_options(Tone3000Native_Core PUBLIC
        "$<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang>:-fsigned-char>")
endif()
target_link_libraries(Tone3000Native_Core PUBLIC "$<LINK_LIBRARY:WHOLE_ARCHIVE,Tone3000Nam>" Pulp::gpu-audio)
option(T3K_TEST_A2_PREVIEW_AUDIT "Count A2 record reads in the private callback probe test" OFF)
if(T3K_TEST_A2_PREVIEW_AUDIT)
    target_compile_definitions(Tone3000Native_Core PUBLIC T3K_TEST_A2_PREVIEW_AUDIT=1)
endif()
include(cmake/A2Provider.cmake)
t3k_check_a2_provider(Tone3000Native_Core)
if(T3K_REQUIRE_A2_PROVIDER AND NOT T3K_A2_PROVIDER_API_AVAILABLE)
    message(FATAL_ERROR
        "T3K_REQUIRE_A2_PROVIDER requested, but this Pulp SDK lacks the calibrated A2 GPU provider API")
endif()
if(DEFINED PULP_GPU_AUDIO_HAS_DAWN_SHARED_IO AND NOT PULP_GPU_AUDIO_HAS_DAWN_SHARED_IO)
    message(STATUS "TONE3000: installed Pulp SDK declares no Dawn shared-I/O WaveNet provider")
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    include(cmake/A2PreviewResources.cmake)
    if("${T3K_A2_PREVIEW_MANIFEST}" STREQUAL "" AND
       (NOT "${T3K_A2_PREVIEW_MANIFEST_SHA256}" STREQUAL "" OR
        NOT "${T3K_A2_PREVIEW_PROVIDER_BUILD}" STREQUAL ""))
        message(FATAL_ERROR "Preview A2 inputs require a manifest, SHA-256 and provider build")
    endif()
    if(NOT "${T3K_A2_PREVIEW_MANIFEST}" STREQUAL "" AND
       (NOT "${T3K_A2_CALIBRATION_MANIFEST}" STREQUAL "" OR
        NOT "${T3K_A2_CALIBRATION_MANIFEST_SHA256}" STREQUAL "" OR
        NOT "${T3K_A2_CALIBRATION_PROVIDER_BUILD}" STREQUAL "" OR
        NOT "${T3K_A2_TIMING_MANIFEST}" STREQUAL "" OR
        NOT "${T3K_A2_TIMING_MANIFEST_SHA256}" STREQUAL ""))
        message(FATAL_ERROR "Preview and qualified A2 resources need separate builds")
    endif()
    include(cmake/A2CalibrationResources.cmake)
    if(NOT T3K_FORMAT_TEST_ONLY)
        t3k_add_a2_admission_renderer(Tone3000Native tools/render-model.cpp "${_plugin_version}")
    endif()
    if(NOT "${T3K_A2_PREVIEW_MANIFEST}" STREQUAL "")
        t3k_add_a2_preview_resources(Tone3000Native)
    else()
        t3k_add_a2_calibration_resources(Tone3000Native)
    endif()
endif()

if(APPLE AND NOT T3K_PROCESSOR_ONLY AND NOT T3K_FORMAT_TEST_ONLY)
    include(cmake/DistributionResources.cmake)
    set_source_files_properties(${_receipts} PROPERTIES
        HEADER_FILE_ONLY TRUE
        MACOSX_PACKAGE_LOCATION Resources)
    set_source_files_properties(${_notices} PROPERTIES
        HEADER_FILE_ONLY TRUE
        MACOSX_PACKAGE_LOCATION Resources/ModelNotices)
    foreach(_format IN LISTS _formats)
        target_sources(Tone3000Native_${_format} PRIVATE ${_receipts} ${_notices})
    endforeach()
    if(TARGET Tone3000Native_AUv3Host)
        target_sources(Tone3000Native_AUv3Host PRIVATE ${_receipts} ${_notices})
    endif()
endif()

if(NOT ANDROID AND NOT IOS)
    add_executable(tone3000-test-a2-gpu-lease EXCLUDE_FROM_ALL tools/test-a2-gpu-lease.cpp)
    target_compile_features(tone3000-test-a2-gpu-lease PRIVATE cxx_std_23)
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        foreach(image IN ITEMS A B)
            set(target "tone3000-lease-image-${image}")
            add_library(${target} MODULE EXCLUDE_FROM_ALL tools/a2-gpu-lease-image.cpp)
            target_compile_features(${target} PRIVATE cxx_std_23)
            set_target_properties(${target} PROPERTIES CXX_VISIBILITY_PRESET hidden
                VISIBILITY_INLINES_HIDDEN YES)
            add_dependencies(tone3000-test-a2-gpu-lease ${target})
            target_compile_definitions(tone3000-test-a2-gpu-lease PRIVATE
                "T3K_LEASE_IMAGE_${image}=\"$<TARGET_FILE:${target}>\"")
        endforeach()
    endif()

    add_executable(tone3000-test-render-pacing EXCLUDE_FROM_ALL tools/test-render-pacing.cpp)
    target_compile_features(tone3000-test-render-pacing PRIVATE cxx_std_23)

    add_executable(tone3000-test-a2-calibration-resources EXCLUDE_FROM_ALL tools/test-a2-calibration-resources.cpp)
    target_compile_features(tone3000-test-a2-calibration-resources PRIVATE cxx_std_23)
    if(APPLE)
        add_library(tone3000-a2-resource-fixture MODULE EXCLUDE_FROM_ALL
            tools/test-a2-calibration-resources.cpp)
        target_compile_features(tone3000-a2-resource-fixture PRIVATE cxx_std_23)
        target_compile_definitions(tone3000-a2-resource-fixture PRIVATE T3K_A2_CALIBRATION_TEST_MODULE)
        set_target_properties(tone3000-a2-resource-fixture PROPERTIES PREFIX "" SUFFIX ".so")
        add_dependencies(tone3000-test-a2-calibration-resources tone3000-a2-resource-fixture)
    endif()

    add_executable(tone3000-render-model EXCLUDE_FROM_ALL tools/render-model.cpp)
    target_link_libraries(tone3000-render-model PRIVATE Tone3000Native::Processor Pulp::host)
    if(TARGET Tone3000Native_A2RetiredBundles)
        add_dependencies(tone3000-render-model Tone3000Native_A2RetiredBundles)
    endif()
    add_executable(tone3000-test-a2-worker-plan EXCLUDE_FROM_ALL tools/test-a2-worker-plan.cpp)
    target_compile_features(tone3000-test-a2-worker-plan PRIVATE cxx_std_23)

    add_executable(tone3000-test-a2-callback-timing EXCLUDE_FROM_ALL tools/test-a2-callback-timing.cpp)
    target_compile_features(tone3000-test-a2-callback-timing PRIVATE cxx_std_23)
    target_include_directories(tone3000-test-a2-callback-timing PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src" "${T3K_RESAMPLER_INCLUDE_DIR}")

    # The handoff fixture supplies a CPU-only admission double. Compile its
    # processor separately so the hook cannot enter the shipped library.
    add_executable(tone3000-test-a2-slot-handoff EXCLUDE_FROM_ALL
        tools/test-a2-slot-handoff.cpp src/Processor.cpp src/PitchStage.cpp)
    target_compile_features(tone3000-test-a2-slot-handoff PRIVATE cxx_std_23)
    target_include_directories(tone3000-test-a2-slot-handoff PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_include_directories(tone3000-test-a2-slot-handoff SYSTEM PRIVATE "${T3K_RESAMPLER_INCLUDE_DIR}")
    target_compile_definitions(tone3000-test-a2-slot-handoff PRIVATE
        T3K_TEST_A2_HANDOFF=1 T3K_HAS_A2_PROVIDER_API=0
        PULP_PLUGIN_NAME="${_plugin_name}" PULP_BUNDLE_ID="${_bundle_id}"
        PULP_PLUGIN_VENDOR="${_vendor}" PULP_PLUGIN_VERSION="${_plugin_version}")
    target_link_libraries(tone3000-test-a2-slot-handoff PRIVATE
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,Tone3000Nam>" Pulp::gpu-audio Pulp::format-core)
    if(WIN32)
        target_compile_definitions(tone3000-test-a2-slot-handoff PRIVATE NOMINMAX)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
        target_compile_options(tone3000-test-a2-slot-handoff PRIVATE
            "$<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang>:-fsigned-char>")
    endif()

    if(APPLE)
        target_link_libraries(tone3000-render-model PRIVATE "-framework CoreFoundation")
    endif()
endif()

add_executable(tone3000-test-gpu-eligibility EXCLUDE_FROM_ALL tools/test-gpu-eligibility.cpp)
target_link_libraries(tone3000-test-gpu-eligibility PRIVATE Pulp::gpu-audio)
target_include_directories(tone3000-test-gpu-eligibility PRIVATE
    "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/Dependencies/nlohmann")

add_executable(tone3000-test-a2-selection EXCLUDE_FROM_ALL tools/test-a2-selection.cpp)
target_link_libraries(tone3000-test-a2-selection PRIVATE Tone3000Native::Processor)
target_include_directories(tone3000-test-a2-selection PRIVATE
    "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore"
    "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/Dependencies/nlohmann")

add_executable(tone3000-test-a2-request EXCLUDE_FROM_ALL tools/test-a2-request.cpp)
target_link_libraries(tone3000-test-a2-request PRIVATE Tone3000Native::Processor)
target_include_directories(tone3000-test-a2-request PRIVATE
    "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/Dependencies/nlohmann")

add_executable(tone3000-test-a2-reserve EXCLUDE_FROM_ALL tools/test-a2-reserve.cpp)
target_link_libraries(tone3000-test-a2-reserve PRIVATE Tone3000Native::Processor)
target_include_directories(tone3000-test-a2-reserve PRIVATE
    "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore"
    "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/Dependencies/eigen"
    "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/Dependencies/nlohmann")

add_executable(tone3000-test-a2-adapter EXCLUDE_FROM_ALL
    tools/test-a2-adapter.cpp tools/test-a2-production-path.cpp)
target_link_libraries(tone3000-test-a2-adapter PRIVATE Tone3000Native::Processor)
target_include_directories(tone3000-test-a2-adapter PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore"
    "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/Dependencies/eigen"
    "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/Dependencies/nlohmann")

if(APPLE)
    add_executable(tone3000-test-a2-worker EXCLUDE_FROM_ALL tools/test-a2-worker.cpp)
    target_compile_features(tone3000-test-a2-worker PRIVATE cxx_std_23)
    target_include_directories(tone3000-test-a2-worker PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(tone3000-test-a2-worker PRIVATE Pulp::gpu-audio)
endif()

add_executable(tone3000-check-rig-state EXCLUDE_FROM_ALL tools/check-rig-state.cpp)
target_link_libraries(tone3000-check-rig-state PRIVATE Tone3000Native::Processor)
add_executable(tone3000-test-multi-instance-lifecycle EXCLUDE_FROM_ALL
    tools/test-tone3000-multi-instance.cpp)
target_link_libraries(tone3000-test-multi-instance-lifecycle PRIVATE Tone3000Native::Processor)
add_executable(tone3000-test-a2-lane-audio EXCLUDE_FROM_ALL tools/test-a2-lane-audio.cpp)
target_compile_features(tone3000-test-a2-lane-audio PRIVATE cxx_std_23)
target_include_directories(tone3000-test-a2-lane-audio PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(tone3000-test-a2-lane-audio PRIVATE Pulp::format-core)

add_executable(tone3000-test-a2-quad-processor EXCLUDE_FROM_ALL tools/test-a2-quad-processor.cpp)
target_link_libraries(tone3000-test-a2-quad-processor PRIVATE Tone3000Native::Processor)
target_include_directories(tone3000-test-a2-quad-processor PRIVATE
    "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/Dependencies/nlohmann")

add_executable(tone3000-test-a2-multi-instance EXCLUDE_FROM_ALL
    tools/test-a2-multi-instance.cpp)
target_link_libraries(tone3000-test-a2-multi-instance PRIVATE Tone3000Native::Processor)
target_include_directories(tone3000-test-a2-multi-instance PRIVATE
    "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/Dependencies/nlohmann")
if(ANDROID)
    target_sources(tone3000-check-rig-state PRIVATE
        "${T3K_PULP_SOURCE_DIR}/core/platform/src/android/file_provider.cpp")
endif()
target_include_directories(tone3000-check-rig-state PRIVATE
    "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/Dependencies/nlohmann")
if((APPLE AND NOT IOS) OR WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(tone3000-check-rig-state PRIVATE T3K_CHECK_PLUGIN_FORMATS)
    target_link_libraries(tone3000-check-rig-state PRIVATE Pulp::host Pulp::clap ${CMAKE_DL_LIBS})
    if(APPLE AND NOT IOS)
        target_compile_definitions(tone3000-check-rig-state PRIVATE T3K_CHECK_AUV2)
        target_link_libraries(tone3000-check-rig-state PRIVATE "-framework AudioToolbox" "-framework CoreFoundation")
    endif()
endif()
