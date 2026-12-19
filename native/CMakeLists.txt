cmake_minimum_required(VERSION 3.24)
project(Tone3000Native LANGUAGES C CXX)

find_package(Pulp 1.300.3 CONFIG REQUIRED)
include("${Pulp_DIR}/PulpVellumEditorPackage.cmake")
set(PULP_PLUGIN_ENTRY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src")
include(cmake/Nam.cmake)

set(T3K_UPSTREAM_RECEIPT "${CMAKE_CURRENT_SOURCE_DIR}/../upstream-source.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${T3K_UPSTREAM_RECEIPT}")
file(READ "${T3K_UPSTREAM_RECEIPT}" _upstream_receipt)
foreach(_field IN ITEMS repository commit version tag release_notes_url)
    string(JSON T3K_UPSTREAM_${_field} GET "${_upstream_receipt}" "${_field}")
endforeach()
configure_file(src/UpstreamSource.hpp.in generated/UpstreamSource.hpp @ONLY)

pulp_add_vellum_editor_package(tone3000-controls
    VIEW_HEADER src/LevelControls.hpp
    VIEW_TYPE t3k::LevelControls)

set(_formats VST3 CLAP Standalone)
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

pulp_add_plugin(Tone3000Native
    UI tone3000-controls
    FORMATS ${_formats}
    PLUGIN_CODE ${_component_code}
    MANUFACTURER_CODE Gnrs
    PLUGIN_NAME "TONE3000 Native Preview"
    BUNDLE_ID "com.generouscorp.tone3000.preview"
    MANUFACTURER "Generous Corp"
    VERSION "0.0.1"
    CATEGORY Effect
    PROCESSOR_FACTORY createTone3000
    SOURCES src/Processor.cpp)

target_compile_features(Tone3000Native_Core PUBLIC cxx_std_23)
target_include_directories(Tone3000Native_Core PUBLIC "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_include_directories(Tone3000Native_Core SYSTEM PUBLIC
    "${T3K_NAM_SOURCE_ROOT}/AudioDSPTools/dsp/ResamplingContainer")
target_link_libraries(Tone3000Native_Core PUBLIC "$<LINK_LIBRARY:WHOLE_ARCHIVE,Tone3000Nam>" Pulp::gpu-audio)

if(APPLE)
    set_source_files_properties(LICENSE "${T3K_UPSTREAM_RECEIPT}" PROPERTIES
        HEADER_FILE_ONLY TRUE
        MACOSX_PACKAGE_LOCATION Resources)
    set(_model_notices "${CMAKE_CURRENT_BINARY_DIR}/ModelNotices")
    configure_file("${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/LICENSE" "${_model_notices}/NeuralAmpModelerCore.txt" COPYONLY)
    configure_file("${T3K_NAM_SOURCE_ROOT}/nam-a2-engine/LICENSE" "${_model_notices}/NAM-A2-License.txt" COPYONLY)
    configure_file("${T3K_NAM_SOURCE_ROOT}/nam-a2-engine/NOTICE" "${_model_notices}/NAM-A2-Notice.txt" COPYONLY)
    foreach(_notice IN ITEMS COPYING.APACHE COPYING.BSD COPYING.MINPACK COPYING.MPL2 COPYING.README)
        configure_file("${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/Dependencies/eigen/${_notice}"
                       "${_model_notices}/Eigen-${_notice}.txt" COPYONLY)
    endforeach()
    set(_notices licenses/nlohmann-json.txt licenses/audio-dsp-tools-resampling.txt)
    file(GLOB _nam_notices "${_model_notices}/*.txt")
    list(APPEND _notices ${_nam_notices})
    set_source_files_properties(${_notices} PROPERTIES
        HEADER_FILE_ONLY TRUE
        MACOSX_PACKAGE_LOCATION Resources/ModelNotices)
    foreach(_format IN LISTS _formats)
        target_sources(Tone3000Native_${_format} PRIVATE LICENSE "${T3K_UPSTREAM_RECEIPT}" ${_notices})
    endforeach()
    if(TARGET Tone3000Native_AUv3Host)
        target_sources(Tone3000Native_AUv3Host PRIVATE LICENSE "${T3K_UPSTREAM_RECEIPT}" ${_notices})
    endif()
endif()

add_executable(tone3000-render-model EXCLUDE_FROM_ALL tools/render-model.cpp)
target_link_libraries(tone3000-render-model PRIVATE Tone3000Native::Processor Pulp::host)

add_executable(tone3000-check-rig-state EXCLUDE_FROM_ALL tools/check-rig-state.cpp)
target_link_libraries(tone3000-check-rig-state PRIVATE Tone3000Native::Processor)
if(APPLE)
    target_link_libraries(tone3000-check-rig-state PRIVATE Pulp::host)
endif()
