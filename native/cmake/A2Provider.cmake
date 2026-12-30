# The diagnostic SDK also ships gpu_a2.hpp. Compile the interfaces used by
# the consumer, without running code or treating their presence as admission.
function(t3k_check_a2_provider target)
    include(CheckCXXSourceCompiles)
    # CheckCXXSourceCompiles may reuse a normal or cached probe variable when a
    # parent project reconfigures this subdirectory. Clear both forms so the
    # result always comes from the current SDK headers and link target.
    unset(_t3k_a2_api)
    unset(_t3k_a2_api CACHE)
    set(T3K_A2_PROVIDER_API_AVAILABLE FALSE PARENT_SCOPE)
    include(CMakePushCheckState)
    cmake_push_check_state(RESET)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    # Only a packaged SDK can supply the calibrated provider on desktop.
    get_target_property(_installed Pulp::gpu-audio IMPORTED)
    if(_installed)
        set(CMAKE_REQUIRED_LIBRARIES Pulp::gpu-audio)
        check_cxx_source_compiles([=[
            #include <pulp/gpu_audio/gpu_audio_transport.hpp>
            #include <pulp/gpu_audio/gpu_neural_model.hpp>
            using namespace pulp::gpu_audio;
            void check(GpuNeuralModelRequest& request, GpuNeuralRealtimeNode& node,
                       GpuAudioTransport& transport, GpuAudioCallbackTiming timing,
                       const pulp::audio::BufferView<const float>& input,
                       pulp::audio::BufferView<float>& output) {
                request.a2_host = GpuA2HostSetup{};
                request.a2_calibration = GpuA2CalibrationResult{};
                request.a2_gpu = nullptr;
                GpuA2Status status = node.a2_status();
                (void)status;
                transport.process(input, output, 128, timing);
            }
        ]=] _t3k_a2_api)
    endif()
    cmake_pop_check_state()
    # Return a fresh result explicitly. Callers must not inspect the helper's
    # implementation variable, which can be shadowed by a parent directory.
    set(T3K_A2_PROVIDER_API_AVAILABLE "${_t3k_a2_api}" PARENT_SCOPE)
    if(_t3k_a2_api)
        target_compile_definitions(${target} PUBLIC T3K_HAS_A2_PROVIDER_API=1)
    else()
        target_compile_definitions(${target} PUBLIC T3K_HAS_A2_PROVIDER_API=0)
        message(STATUS "TONE3000: no calibrated A2 provider API in this SDK. A2 stays on CPU.")
    endif()
endfunction()
