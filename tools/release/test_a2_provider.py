"""Check the compile-time A2 feature probe without linking or running an SDK."""

from pathlib import Path
import subprocess
import tempfile
import unittest


PROJECT = Path(__file__).resolve().parents[2]
MODULE = PROJECT / "native/cmake/A2Provider.cmake"

# Both mock packages expose the same file names. The diagnostic package
# lacks the realtime entry points, as in Pulp 1.320.0.
API = """
namespace pulp::audio { template<class> struct BufferView {}; }
namespace pulp::gpu_audio {
struct GpuA2HostSetup {};
struct GpuA2CalibrationResult {};
struct GpuA2Status {};
struct GpuAudioCallbackTiming {};
struct GpuNeuralModelRequest {
    GpuA2HostSetup a2_host;
    GpuA2CalibrationResult a2_calibration;
    void* a2_gpu;
};
struct GpuNeuralRealtimeNode { GpuA2Status a2_status(); };
struct GpuAudioTransport {
    void process(const audio::BufferView<const float>&, audio::BufferView<float>&,
                 int, GpuAudioCallbackTiming);
};
}
"""


class ProviderProbeTests(unittest.TestCase):
    def test_reconfigure_detects_api_not_filename_or_a_cached_answer(self):
        with tempfile.TemporaryDirectory(dir=PROJECT, prefix=".a2-probe-") as temp:
            source = Path(temp)
            for name, header in (("diagnostic", ""), ("provider", API)):
                headers = source / name / "pulp/gpu_audio"
                headers.mkdir(parents=True)
                (headers / "gpu_a2.hpp").write_text(header)
                (headers / "gpu_audio_transport.hpp").write_text('#include "gpu_a2.hpp"\n')
                (headers / "gpu_neural_model.hpp").write_text("")
            (source / "core.cpp").write_text("")
            (source / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(A2Probe LANGUAGES CXX)
add_library(core STATIC core.cpp)
if(SOURCE_BUILD)
    add_library(local_gpu INTERFACE)
    add_library(Pulp::gpu-audio ALIAS local_gpu)
else()
    add_library(Pulp::gpu-audio INTERFACE IMPORTED)
    set_property(TARGET Pulp::gpu-audio PROPERTY INTERFACE_INCLUDE_DIRECTORIES
                 "${{CMAKE_CURRENT_SOURCE_DIR}}/${{SDK}}")
endif()
include("{MODULE.as_posix()}")
t3k_check_a2_provider(core)
foreach(property COMPILE_DEFINITIONS INTERFACE_COMPILE_DEFINITIONS)
    get_target_property(defines core ${{property}})
    if(NOT defines STREQUAL "T3K_HAS_A2_PROVIDER_API=${{EXPECTED}}")
        message(FATAL_ERROR "Wrong ${{property}}: ${{defines}}")
    endif()
endforeach()
""")
            build = source / "build"
            for package, local, expected in (("diagnostic", "OFF", 0), ("provider", "OFF", 1),
                                             ("provider", "ON", 0), ("provider", "OFF", 1),
                                             ("diagnostic", "OFF", 0)):
                with self.subTest(package=package, local=local):
                    result = subprocess.run(
                        ["cmake", "-G", "Ninja", "-S", source, "-B", build,
                         "-DCMAKE_BUILD_TYPE=Release", f"-DSDK={package}",
                         f"-DSOURCE_BUILD={local}", f"-DEXPECTED={expected}"],
                        capture_output=True, text=True, timeout=60,
                    )
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
