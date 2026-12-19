set(T3K_NAM_SOURCE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../plugin")
if(NOT EXISTS "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/NAM/get_dsp.h")
    message(FATAL_ERROR "Initialize the pinned NAM dependencies with git submodule update --init --recursive")
endif()

set(NAM_SRC "${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/NAM")
# A2 models run on the simd engine of nam-a2-engine: its two C files, its
# NeuralAmpModelerCore adapter, and NamA2Engine.cpp, which registers it with
# core. They are part of this library so that everything that links NAM (the
# plugin, the tests) gets the same A2 implementation.
set(NAM_A2_ENGINE "${T3K_NAM_SOURCE_ROOT}/nam-a2-engine")
add_library(Tone3000Nam STATIC
    ${NAM_SRC}/activations.cpp
    ${NAM_SRC}/conv1d.cpp
    ${NAM_SRC}/container.cpp
    ${NAM_SRC}/convnet.cpp
    ${NAM_SRC}/dsp.cpp
    ${NAM_SRC}/get_dsp.cpp
    ${NAM_SRC}/linear.cpp
    ${NAM_SRC}/lstm.cpp
    ${NAM_SRC}/nam_file.cpp
    ${NAM_SRC}/ring_buffer.cpp
    ${NAM_SRC}/sequential.cpp
    ${NAM_SRC}/standard/a2/model.cpp
    ${NAM_SRC}/util.cpp
    ${NAM_SRC}/wav.cpp
    ${NAM_SRC}/wavenet/model.cpp
    ${NAM_SRC}/wavenet/slimmable.cpp
    ${NAM_A2_ENGINE}/engines/simd/a2lite/nam_a2lite.c
    ${NAM_A2_ENGINE}/engines/simd/a2full/nam_a2full.c
    ${NAM_A2_ENGINE}/adapters/nam-core/a2_engine_dsp.cpp
    ${T3K_NAM_SOURCE_ROOT}/src/NamA2Engine.cpp
)
target_include_directories(Tone3000Nam PUBLIC
    ${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore
    ${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/Dependencies/eigen
    ${T3K_NAM_SOURCE_ROOT}/NeuralAmpModelerCore/Dependencies/nlohmann
)
target_include_directories(Tone3000Nam PRIVATE
    ${NAM_A2_ENGINE}/engines/simd/a2lite
    ${NAM_A2_ENGINE}/engines/simd/a2full
    ${NAM_A2_ENGINE}/adapters/nam-core
)
# Keep model parser registrations local to each plugin image.
set_target_properties(Tone3000Nam PROPERTIES
    POSITION_INDEPENDENT_CODE TRUE
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN TRUE)
# Second guard for the same bug (GCC-only flag; Clang never emits unique
# symbols). It also keeps the .so dlclose'able: unique symbols pin a loaded
# library NODELETE.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(Tone3000Nam PRIVATE -fno-gnu-unique)
endif()
# Core recognises A2-Lite and A2-Full models and hands them to the engine.
target_compile_definitions(Tone3000Nam PRIVATE NAM_ENABLE_A2_FAST)

target_compile_features(Tone3000Nam PUBLIC cxx_std_20)
