#pragma once

#include "EditorAssets.hpp"

#include <vellum/view/buttons.hpp>
#include <vellum/view/widgets.hpp>

#include <algorithm>
#include <array>
#include <optional>
#include <vector>
#include <cmath>
#include <functional>

namespace t3k {

class MainScreen final : public vellum::view::View {
public:
  static constexpr int designWidth = 1024;
  static constexpr int coreHeight = 578;
  static constexpr int hintHeight = 36;
  static constexpr int designHeight = coreHeight + hintHeight;

  MainScreen(std::function<void(std::size_t)> select, std::function<void()> settings,
             std::function<void(bool)> selectGpu, std::function<void()> addTone)
      : addTone_(&addAction("Add tone", std::move(addTone))),
        settings_(&addAction("Settings", std::move(settings))),
        cpu_(&addAction("Use CPU audio", [selectGpu] { selectGpu(false); })),
        gpu_(&addAction("Use GPU audio", [selectGpu] { selectGpu(true); })),
        inputClip_(&addAction("Clear input clipping", [this] { clearClip(inputMeter_, *inputClip_); })),
        outputClip_(&addAction("Clear output clipping", [this] { clearClip(outputMeter_, *outputClip_); })) {
    inputClip_->set_visible(false);
    outputClip_->set_visible(false);
    for (std::size_t slot = 0; slot < slots_.size(); ++slot) {
      slots_[slot] = &addAction("Select tone slot", [select, slot] { select(slot); });
    }
  }

  struct DetailState {
    std::string type;
    std::size_t index;
    std::size_t count;
    bool enabled;
  };

  void addDetailActions(std::function<void()> back, std::function<void()> bypass,
                        std::function<void()> previous, std::function<void()> next,
                        std::function<void()> replace, std::function<void()> remove) {
    detailBack_ = &addAction("Back to signal chain", std::move(back));
    detailBypass_ = &addAction("Bypass block", std::move(bypass));
    detailPrevious_ = &addAction("Previous block", std::move(previous));
    detailNext_ = &addAction("Next block", std::move(next));
    detailReplace_ = &addAction("Browse tones", std::move(replace));
    detailRemove_ = &addAction("Remove block", std::move(remove));
    setDetail({});
  }

  void setDetail(std::optional<DetailState> detail) {
    detail_ = std::move(detail);
    const bool open = detail_.has_value();
    for (auto* slot : slots_) slot->set_visible(!open);
    for (auto* action : {detailBack_, detailBypass_, detailPrevious_, detailNext_, detailReplace_, detailRemove_}) {
      if (action) action->set_visible(open);
    }
    for (const auto& knob : knobs_) {
      if (knob.detail) knob.view->set_visible(open);
    }
    if (detail_) {
      detailPrevious_->set_enabled(detail_->index > 0);
      detailNext_->set_enabled(detail_->index + 1 < detail_->count);
      detailBypass_->set_label(detail_->enabled ? "Bypass block" : "Enable block");
    }
    request_repaint();
  }

  void setBlocks(std::vector<std::string> blocks) {
    if (blocks_ == blocks) return;
    blocks_ = std::move(blocks);
    for (std::size_t slot = 0; slot < slots_.size(); ++slot) {
      slots_[slot]->set_label(slot < blocks_.size() ? blocks_[slot] : "Add tone");
    }
    request_repaint();
  }

  vellum::view::Knob& addKnob(std::string name, float center, bool detail = false) {
    auto knob = std::make_unique<FaceplateKnob>(std::move(name));
    auto* result = knob.get();
    knobs_.push_back({result, center, detail});
    knob->set_visible(!detail || detail_.has_value());
    add_child(std::move(knob));
    return *result;
  }

  void setMeterPeaks(float input, float output, float seconds) {
    const auto update = [seconds](Meter& meter, float peak) {
      const float db = peak > .001f ? 20.0f * std::log10(peak) : -61.0f;
      meter.db = std::max(db, meter.db - 42.0f * seconds);
      const int dots = std::clamp(static_cast<int>(std::floor((meter.db + 60.0f) * 21 / 60.0f)) + 1, 0, 21);
      const bool changed = dots != meter.dots || (peak >= 1 && !meter.clipped);
      meter.dots = dots;
      meter.clipped |= peak >= 1;
      return changed;
    };
    const bool inputChanged = update(inputMeter_, input);
    const bool outputChanged = update(outputMeter_, output);
    inputClip_->set_visible(inputMeter_.clipped);
    outputClip_->set_visible(outputMeter_.clipped);
    if (inputChanged || outputChanged) request_repaint();
  }

  void setGpuPreference(bool requested, std::string text) {
    if (gpuRequested_ == requested && gpuText_ == text) return;
    gpuRequested_ = requested;
    setFooter(std::move(text));
  }

  void setNotice(std::string text) {
    setFooter(std::move(text));
  }

  bool owns_child_layout() const override { return true; }

  void layout_children() override {
    const auto fit = fitWindow();
    for (std::size_t slot = 0; slot < slots_.size(); ++slot) {
      position(*slots_[slot], fit, 114 + 248 * slot, 155 + fit.stretch / 2, 224, 224);
    }
    for (const auto& knob : knobs_) {
      if (knob.detail) {
        position(*knob.view, fit, knob.center - 25, 363 + fit.stretch / 2, 50, 61);
      } else {
        position(*knob.view, fit, knob.center - 35, 483 + fit.stretch, 70, 85);
      }
    }
    if (detail_) {
      const float stretch = fit.stretch / 2;
      position(*detailBack_, fit, 106, 82, 29, 32);
      position(*detailBypass_, fit, 122, 130 + stretch, 35, 38);
      position(*detailPrevious_, fit, 191, 395 + stretch, 42, 36);
      position(*detailNext_, fit, 640, 395 + stretch, 42, 36);
      position(*detailReplace_, fit, 813, 130 + stretch, 56, 38);
      position(*detailRemove_, fit, 870, 130 + stretch, 31, 38);
    }
    position(*addTone_, fit, 558, 14, 34, 36);
    position(*settings_, fit, 929, 12, 71, 40);
    position(*cpu_, fit, 897, coreHeight + fit.stretch + 5, 50, 26);
    position(*gpu_, fit, 947, coreHeight + fit.stretch + 5, 50, 26);
    position(*inputClip_, fit, 47, 91 + fit.stretch / 2, 16, 16);
    position(*outputClip_, fit, 961, 91 + fit.stretch / 2, 16, 16);
  }

  void paint(vellum::canvas::Canvas& canvas) override {
    using vellum::canvas::Color;
    const auto fit = fitWindow();
    const auto area = local_bounds();
    canvas.set_fill_color(Color::rgba(0, 0, 0, 1));
    canvas.fill_rect(0, 0, area.width, area.height);
    canvas.save();
    canvas.translate(fit.left, 0);
    canvas.scale(fit.scale, fit.scale);
    canvas.clip_rect(0, 0, designWidth, designHeight + fit.stretch);

    canvas.draw_svg(editorLogo, 24, 20, 160, 24.38f);
    canvas.set_fill_color(Color::rgba(43 / 255.f, 43 / 255.f, 46 / 255.f, 1));
    canvas.fill_rounded_rect(315, 14, 202, 36, 8);
    label(canvas, "Presets", 392, 37, 14);
    label(canvas, "+", 568, 39, 20);
    label(canvas, "☰   ●", 943, 38, 16);
    separator(canvas, 63);
    if (detail_) {
      paintDetail(canvas, fit.stretch / 2);
    } else {
      paintGallery(canvas, fit.stretch / 2);
    }

    drawMeter(canvas, inputMeter_, 55, 42, 99 + fit.stretch / 2);
    drawMeter(canvas, outputMeter_, 969, 996, 99 + fit.stretch / 2);
    const float plateTop = 470 + fit.stretch;
    canvas.set_fill_color(Color::rgba(28 / 255.f, 28 / 255.f, 30 / 255.f, 1));
    canvas.fill_rect(0, plateTop, designWidth, 108);
    separator(canvas, plateTop);
    separator(canvas, coreHeight + fit.stretch);
    paintAudioFooter(canvas, coreHeight + fit.stretch);
    canvas.restore();
  }

private:
  void setFooter(std::string text) {
    gpuText_ = std::move(text);
    const auto fit = fitWindow();
    request_repaint({fit.left, (coreHeight + fit.stretch) * fit.scale,
                     designWidth * fit.scale, hintHeight * fit.scale});
  }

  void paintAudioFooter(vellum::canvas::Canvas& canvas, float top) {
    using vellum::canvas::Color;
    canvas.save();
    canvas.clip_rect(24, top + 1, 858, hintHeight - 1);
    canvas.set_fill_color(Color::rgba(.59f, .59f, .62f, 1));
    canvas.set_text_align(vellum::canvas::TextAlign::right);
    canvas.set_font("sans-serif", 12);
    canvas.fill_text(gpuText_, 880, top + 23);
    canvas.restore();

    canvas.set_fill_color(Color::rgba(.10f, .10f, .11f, 1));
    canvas.fill_rounded_rect(897, top + 5, 100, 26, 13);
    canvas.set_fill_color(Color::rgba(.24f, .24f, .25f, 1));
    canvas.fill_rounded_rect(gpuRequested_ ? 947 : 899, top + 7, 48, 22, 11);
    canvas.set_fill_color(Color::rgba(.9f, .9f, .92f, 1));
    canvas.set_text_align(vellum::canvas::TextAlign::center);
    canvas.set_font("sans-serif", 12);
    canvas.fill_text("CPU", 922, top + 22);
    canvas.fill_text("GPU", 972, top + 22);
  }

  void paintDetail(vellum::canvas::Canvas& canvas, float stretch) {
    using vellum::canvas::Color;
    label(canvas, "←", 114, 105, 17);
    label(canvas, "BLOCK", 144, 105, 16, "monospace");
    canvas.set_stroke_color(Color::rgba(.21f, .21f, .22f, 1));
    canvas.set_line_width(1);
    canvas.stroke_rounded_rect(112, 126 + stretch, 800, 320, 16);
    canvas.stroke_line(112, 171 + stretch, 912, 171 + stretch);
    label(canvas, detail_->enabled ? "⏻" : "○", 132, 155 + stretch, 17);
    label(canvas, "Browse", 817, 154 + stretch, 12);
    label(canvas, "×", 880, 155 + stretch, 18);
    canvas.set_fill_color(Color::rgba(.10f, .10f, .11f, 1));
    canvas.fill_rounded_rect(189, 188 + stretch, 192, 192, 8);
    label(canvas, detail_->type, 260, 292 + stretch, 22);
    label(canvas, detail_->type + " block", 405, 236 + stretch, 20);
    label(canvas, "In", 141, 383 + stretch, 13);
    label(canvas, "Mix", 805, 383 + stretch, 13);
    label(canvas, "Out", 864, 383 + stretch, 13);
    canvas.set_fill_color(Color::rgba(.17f, .17f, .18f, 1));
    canvas.fill_rounded_rect(189, 395 + stretch, 586, 36, 8);
    if (detail_->index > 0) label(canvas, "‹", 207, 418 + stretch, 20);
    if (detail_->index + 1 < detail_->count) label(canvas, "›", 656, 418 + stretch, 20);
    label(canvas, "Block " + std::to_string(detail_->index + 1) + " / " +
          std::to_string(detail_->count), 398, 419 + stretch, 14);
  }

  void paintGallery(vellum::canvas::Canvas& canvas, float stretch) {
    using vellum::canvas::Color;
    label(canvas, "SIGNAL CHAIN", 114, 104, 16, "monospace");

    const float top = 155 + stretch;
    const float center = top + 112;
    canvas.save();
    canvas.clip_rect(114, top - 2, 827, 228);
    for (int index = 0; index < 4; ++index) {
      const float left = 114 + 248 * index;
      canvas.set_fill_color(Color::rgba(28 / 255.f, 28 / 255.f, 30 / 255.f, 1));
      canvas.fill_rounded_rect(left, top, 224, 224, 16);
      canvas.set_stroke_color(Color::rgba(102 / 255.f, 102 / 255.f, 106 / 255.f, 1));
      canvas.set_line_width(2);
      const float dash[] = {6, 6};
      canvas.set_line_dash(dash, 2, 0);
      canvas.stroke_rounded_rect(left + 1, top + 1, 222, 222, 16);
      canvas.set_line_dash(nullptr, 0, 0);
    }
    canvas.set_stroke_color(Color::rgba(1, 1, 1, 1));
    canvas.stroke_line(226, center, 941, center);
    for (int index = 0; index < 3; ++index) {
      const float x = 226 + 248 * index;
      canvas.set_fill_color(Color::rgba(28 / 255.f, 28 / 255.f, 30 / 255.f, 1));
      canvas.fill_circle(x, center, 20);
      canvas.stroke_circle(x, center, 20);
      if (static_cast<std::size_t>(index) < blocks_.size()) {
        label(canvas, blocks_[index], x - 15, center + 5, 14);
      } else {
        canvas.stroke_line(x - 9, center, x + 9, center);
        canvas.stroke_line(x, center - 9, x, center + 9);
      }
    }
    const Color fade[] = {Color::rgba(0, 0, 0, 0), Color::rgba(0, 0, 0, 1)};
    const float stops[] = {0, 1};
    canvas.set_fill_gradient_linear(908, top, 941, top, fade, stops, 2);
    canvas.fill_rect(908, top - 2, 33, 228);
    canvas.clear_fill_gradient();
    canvas.restore();
  }

  struct Meter {
    float db = -61;
    int dots = 0;
    bool clipped = false;
  };

  void clearClip(Meter& meter, View& button) {
    meter.clipped = false;
    button.set_visible(false);
    request_repaint();
  }

  static void drawMeter(vellum::canvas::Canvas& canvas, const Meter& meter,
                        float x, float labelRight, float top) {
    using vellum::canvas::Color;
    constexpr int lastDot = 21;
    for (int i = 0; i <= lastDot; ++i) {
      const float position = static_cast<float>(i) / lastDot;
      const float blue = std::max(0.0f, 1.0f - 2 * position);
      const float red = std::min(1.0f, 2 * position);
      const float green = 1.0f - std::abs(2 * position - 1.0f);
      const bool lit = i == lastDot ? meter.clipped : i < meter.dots;
      canvas.set_fill_color(Color::rgba(red, green, blue, lit ? 1.0f : .22f));
      canvas.fill_circle(x, top + 16 * (lastDot - i), 3);
    }
    canvas.set_fill_color(Color::rgba(.55f, .55f, .58f, 1));
    canvas.set_font("monospace", 8);
    canvas.set_text_align(vellum::canvas::TextAlign::right);
    for (const int db : {-60, -48, -36, -24, -18, -12, -9, -6, -3, 0}) {
      const float y = top + 16 * lastDot * (-db / 60.0f);
      canvas.fill_text(std::to_string(db), labelRight, y + 3);
    }
  }

  struct WindowFit {
    float scale;
    float left;
    float stretch;
  };

  WindowFit fitWindow() const {
    const auto area = local_bounds();
    const float scale = std::max(.05f, std::min(area.width / designWidth, area.height / designHeight));
    const float stretch = std::clamp(std::floor(area.height / scale) - designHeight,
                                     0.0f, static_cast<float>(coreHeight));
    return {scale, (area.width - designWidth * scale) / 2, stretch};
  }

  static void position(View& view, WindowFit fit, float x, float y, float width, float height) {
    view.set_bounds({fit.left + x * fit.scale, y * fit.scale, width * fit.scale, height * fit.scale});
  }

  static void separator(vellum::canvas::Canvas& canvas, float y) {
    canvas.set_fill_color(vellum::canvas::Color::rgba(55 / 255.f, 55 / 255.f, 57 / 255.f, 1));
    canvas.fill_rect(0, y, designWidth, 1);
  }

  static void label(vellum::canvas::Canvas& canvas, const std::string& text,
                    float x, float y, float size, const char* family = "sans-serif") {
    canvas.set_fill_color(vellum::canvas::Color::rgba(.91f, .91f, .93f, 1));
    canvas.set_text_align(vellum::canvas::TextAlign::left);
    canvas.set_font(family, size);
    canvas.fill_text(text, x, y);
  }

  class Action final : public vellum::view::TextButton {
  public:
    using TextButton::TextButton;
    void paint(vellum::canvas::Canvas&) override {}
  };

  Action& addAction(const char* title, std::function<void()> callback) {
    auto action = std::make_unique<Action>(title);
    action->on_click = std::move(callback);
    auto* result = action.get();
    add_child(std::move(action));
    return *result;
  }

  class FaceplateKnob final : public vellum::view::Knob {
  public:
    explicit FaceplateKnob(std::string name) : name_(std::move(name)) { set_label(name_); }

    void paint(vellum::canvas::Canvas& canvas) override {
      using vellum::canvas::Color;
      const float scale = local_bounds().width / 70;
      canvas.save();
      canvas.scale(scale, scale);
      canvas.set_fill_color(Color::rgba(0, 0, 0, 1));
      canvas.fill_circle(35, 30, 24);
      canvas.set_stroke_color(Color::rgba(1, 1, 0, 1));
      canvas.set_line_width(2);
      canvas.stroke_arc(35, 30, 22, 2.35f, 2.35f + value() * 4.71f);
      const Color colors[] = {Color::rgba(.65f, .65f, .65f, 1), Color::rgba(.12f, .12f, .13f, 1)};
      const float stops[] = {0, 1};
      canvas.set_fill_gradient_linear(35, 10, 35, 50, colors, stops, 2);
      canvas.fill_circle(35, 30, 20);
      canvas.clear_fill_gradient();
      const float angle = 2.35f + value() * 4.71f;
      canvas.set_fill_color(Color::rgba(0, 0, 0, 1));
      canvas.fill_circle(35 + 13 * std::cos(angle), 30 + 13 * std::sin(angle), 3);
      canvas.set_fill_color(Color::rgba(.59f, .59f, .62f, 1));
      canvas.set_text_align(vellum::canvas::TextAlign::center);
      canvas.set_font("sans-serif", 14);
      canvas.fill_text(name_, 35, 76);
      canvas.restore();
    }

  private:
    std::string name_;
  };

  struct PositionedKnob {
    FaceplateKnob* view;
    float center;
    bool detail;
  };

  std::array<Action*, 3> slots_{};
  std::vector<PositionedKnob> knobs_;
  std::vector<std::string> blocks_;
  Action* addTone_;
  Action* settings_;
  Action* cpu_;
  Action* gpu_;
  Action* inputClip_;
  Action* outputClip_;
  Action* detailBack_ = nullptr;
  Action* detailBypass_ = nullptr;
  Action* detailPrevious_ = nullptr;
  Action* detailNext_ = nullptr;
  Action* detailReplace_ = nullptr;
  Action* detailRemove_ = nullptr;
  std::optional<DetailState> detail_;
  Meter inputMeter_;
  Meter outputMeter_;
  std::string gpuText_ = "CPU audio";
  bool gpuRequested_ = false;
};

}  // namespace t3k
