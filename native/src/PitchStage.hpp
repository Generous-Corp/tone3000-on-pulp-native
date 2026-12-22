#pragma once

#include <algorithm>
#include <array>
#include <memory>
#include <span>

namespace t3k {

class PitchStage {
public:
  enum class Window { ms20, ms30, ms40, ms60 };
  static constexpr std::array windowDurations{20, 30, 40, 60};
  static constexpr float kTonalityOffHz = 20000;

  struct Params {
    float semitones = 0;
    float tonalityHz = 0;
    Window window = Window::ms30;
    float mix = 1;
  };

  PitchStage();
  ~PitchStage();
  void prepare(double sampleRate);
  void setEnabled(bool enabled);
  bool isRunning() const;
  void setParams(const Params& params);
  void process(std::span<float> samples);

  static Window windowFromIndex(int index) {
    return static_cast<Window>(std::clamp(index, 0, 3));
  }
  static int minDelaySamples(double rate) { return static_cast<int>(rate * 2 * .001); }
  static int windowSamples(Window window, double rate) {
    return static_cast<int>(rate * windowDurations[static_cast<int>(window)] * .001);
  }
  static int latencySamples(Window window, double rate) {
    return (minDelaySamples(rate) + windowSamples(window, rate)) / 2;
  }

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace t3k
