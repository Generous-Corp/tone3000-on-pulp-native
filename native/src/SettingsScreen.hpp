#pragma once

#include "EditorPreferences.hpp"
#include "GpuDelayChoice.hpp"

#include <pulp/state/properties_file.hpp>
#include <vellum/view/buttons.hpp>
#include <vellum/view/ui_components.hpp>
#include <vellum/view/widgets.hpp>

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace t3k {

class SettingsScreen final : public vellum::view::View {
public:
  SettingsScreen(std::string preferencesPath, std::function<void()> close,
                 std::function<void(bool)> applyGateVisibility, std::string version = {},
                 std::function<void()> about = {}, std::function<void(bool)> applyInfoBar = {},
                 std::function<GpuDelayState()> readGpuDelay = {},
                 std::function<void(bool, GpuDelayChoice)> requestGpuDelay = {},
                 std::function<void()> resetGpuDelay = {})
      : preferencesPath_(std::move(preferencesPath)), applyGateVisibility_(std::move(applyGateVisibility)),
        applyInfoBar_(std::move(applyInfoBar)), readGpuDelay_(std::move(readGpuDelay)),
        requestGpuDelay_(std::move(requestGpuDelay)), resetGpuDelayAction_(std::move(resetGpuDelay)) {
    flex().flex_grow = 1;
    set_access_role(AccessRole::dialog);
    set_access_label("Settings");

    auto scroll = std::make_unique<vellum::view::ScrollView>();
    scroll_ = scroll.get();
    auto content = std::make_unique<Content>(*this);
    content->flex().flex_grow = 1;
    content_ = content.get();
    scroll->add_child(std::move(content));
    add_child(std::move(scroll));

    auto closeButton = std::make_unique<CloseButton>("Close settings");
    closeButton->on_click = std::move(close);
    close_ = closeButton.get();
    content_->add_child(std::move(closeButton));

    infoBar_ = &addSwitch("Show Info Bar", "showInfoBar");
    auto gate = std::make_unique<GateSwitch>();
    gate->set_access_label("Show Gate");
    gate->on_toggle = [this](bool visible) { savePreference("showGate", visible); };
    gate_ = gate.get();
    content_->add_child(std::move(gate));
    pitch_ = &addSwitch("Show Pitch Shift", pitchControlPreference);

    auto lite = std::make_unique<TierButton>("A2-Lite", "Sounds great and uses less CPU");
    lite->on_click = [this] { savePreference(fullNamTierPreference, false); };
    lite_ = lite.get();
    content_->add_child(std::move(lite));
    auto full = std::make_unique<TierButton>("A2-Full", "Maximum accuracy model");
    full->on_click = [this] { savePreference(fullNamTierPreference, true); };
    full_ = full.get();
    content_->add_child(std::move(full));

    blockSize_ = &addSwitch("Per-Block NAM Size", blockSizeControlPreference);
    blockNormalize_ = &addSwitch("Per-Block Normalization", blockNormalizeControlPreference);
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
    constexpr std::array choices{
        std::pair{false, GpuDelayChoice::safer}, std::pair{false, GpuDelayChoice::lower},
        std::pair{true, GpuDelayChoice::safer}, std::pair{true, GpuDelayChoice::lower}};
    constexpr std::array labels{"A1 Safer · 384 samples", "A1 Lower · 256 samples",
                                "A2 Safer · 768 samples", "A2 Lower · 512 samples"};
    for (std::size_t i = 0; i < choices.size(); ++i) {
      auto button = std::make_unique<TierButton>(labels[i], "Applies at the next host prepare");
      button->on_click = [this, choice = choices[i]] {
        if (requestGpuDelay_) requestGpuDelay_(choice.first, choice.second);
        refresh();
      };
      gpuDelayButtons_[i] = button.get();
      content_->add_child(std::move(button));
    }
    auto reset = std::make_unique<VersionButton>("Reset to safe");
    reset->on_click = [this] {
      if (resetGpuDelayAction_) resetGpuDelayAction_();
      refresh();
    };
    resetGpuDelay_ = reset.get();
    content_->add_child(std::move(reset));
#endif
    if (!version.empty() && about) {
      auto versionLink = std::make_unique<VersionButton>("TONE3000 v" + version);
      versionLink->set_access_label(versionLink->label() + ", version and licenses");
      versionLink->on_click = std::move(about);
      version_ = versionLink.get();
      content_->add_child(std::move(versionLink));
    }
    refresh();
  }

  void refresh() {
    pulp::state::PropertiesFile preferences;
    if (!preferencesPath_.empty()) preferences.load(preferencesPath_);
    const bool visible = preferences.get_bool("showGate").value_or(true);
    gate_->set_on(visible, false);
    applyGateVisibility_(visible);
    const bool showInfoBar = preferences.get_bool("showInfoBar").value_or(true);
    infoBar_->set_on(showInfoBar, false);
    if (applyInfoBar_) applyInfoBar_(showInfoBar);
    fullDefault_ = preferences.get_bool(fullNamTierPreference).value_or(false);
    lite_->setSelected(!fullDefault_);
    full_->setSelected(fullDefault_);
    blockSize_->set_on(preferences.get_bool(blockSizeControlPreference).value_or(false), false);
    blockNormalize_->set_on(preferences.get_bool(blockNormalizeControlPreference).value_or(false), false);
    pitch_->set_on(preferences.get_bool(pitchControlPreference).value_or(false), false);
    refreshGpuDelayState();
    saveFailed_ = false;
    request_repaint();
  }

  void refreshGpuDelayState() {
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
    if (!readGpuDelay_) return;
    const auto delay = readGpuDelay_();
    gpuDelayButtons_[0]->setSelected(delay.a1 == GpuDelayChoice::safer);
    gpuDelayButtons_[1]->setSelected(delay.a1 == GpuDelayChoice::lower);
    for (std::size_t i = 2; i < gpuDelayButtons_.size(); ++i)
      gpuDelayButtons_[i]->setSelected(static_cast<unsigned>(delay.a2) == i - 2);
    if (gpuDelayPending_ != delay.pending) {
      gpuDelayPending_ = delay.pending;
      request_repaint();
    }
#endif
  }

  bool fullDefault() const { return fullDefault_; }
  bool showsBlockSize() const { return blockSize_->is_on(); }
  bool showsBlockNormalize() const { return blockNormalize_->is_on(); }
  bool showsPitch() const { return pitch_->is_on(); }
  bool hasGpuDelayControls() const noexcept { return resetGpuDelay_ != nullptr; }

  bool owns_child_layout() const override { return true; }

  void layout_children() override {
    const auto area = local_bounds();
    scroll_->set_bounds(area);
    scroll_->set_content_size({area.width, std::max(area.height, contentHeight)});
    scroll_->layout_children_if_needed();
  }

private:
  static constexpr float infoTop = 76;
  static constexpr float gateTop = 193;
  static constexpr float pitchTop = 289;
  static constexpr float modelHeading = 419;
  static constexpr float liteTop = 483;
  static constexpr float fullTop = 542;
  static constexpr float blockSizeTop = 615;
  static constexpr float normalizationTop = 690;
  static constexpr float gpuHeadingTop = 785;
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  static constexpr float versionTop = 1240, contentHeight = 1280;
#else
  static constexpr float versionTop = 785, contentHeight = 825;
#endif

  class Content final : public vellum::view::View {
  public:
    explicit Content(SettingsScreen& settings) : settings_(settings) {}
    bool owns_child_layout() const override { return true; }
    void layout_children() override { settings_.layoutContent(); }
    void paint(vellum::canvas::Canvas& canvas) override { settings_.paintContent(canvas); }

  private:
    SettingsScreen& settings_;
  };

  void layoutContent() {
    const auto [left, width] = column();
    close_->set_bounds({left + width - 28, 28, 28, 28});
    infoBar_->set_bounds({left + width - 40, infoTop, 40, 24});
    gate_->set_bounds({left + width - 40, gateTop, 40, 24});
    pitch_->set_bounds({left + width - 40, pitchTop, 40, 24});
    lite_->set_bounds({left, liteTop, width, 48});
    full_->set_bounds({left, fullTop, width, 48});
    blockSize_->set_bounds({left + width - 40, blockSizeTop, 40, 24});
    blockNormalize_->set_bounds({left + width - 40, normalizationTop, 40, 24});
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
    constexpr std::array tops{838.f, 893.f, 997.f, 1052.f};
    for (std::size_t i = 0; i < gpuDelayButtons_.size(); ++i)
      gpuDelayButtons_[i]->set_bounds({left, tops[i], width, 48});
    resetGpuDelay_->set_bounds({left, 1117, width, 24});
#endif
    if (version_) version_->set_bounds({left, versionTop, width, 24});
  }

  void paintContent(vellum::canvas::Canvas& canvas) {
    using vellum::canvas::Color;
    const auto area = content_->local_bounds();
    const auto [left, width] = column();
    canvas.save();
    canvas.set_fill_color(Color::rgba(0, 0, 0, 1));
    canvas.fill_rect(0, 0, area.width, area.height);
    canvas.set_text_align(vellum::canvas::TextAlign::left);
    canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
    canvas.set_font_full("Arial", 22, 600, 0, 0);
    canvas.fill_text("Settings", left, 49);
    canvas.set_font_full("Arial", 16, 600, 0, 0);
    canvas.fill_text("Show Info Bar", left, infoTop + 18);
    canvas.set_fill_color(Color::rgba(.63f, .63f, .66f, 1));
    canvas.set_font("Arial", 14);
    canvas.fill_text("Shows faceplate hints on hover and the CPU meter.", left, infoTop + 45);
    canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
    canvas.set_font_full("Arial", 16, 600, 0, 0);
    canvas.fill_text("Show Gate", left, gateTop + 18);
    canvas.set_fill_color(Color::rgba(.63f, .63f, .66f, 1));
    canvas.set_font("Arial", 14);
    canvas.fill_text("Reduces unwanted noise like hum and hiss while you're playing.", left, gateTop + 45);
    canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
    canvas.set_font_full("Arial", 16, 600, 0, 0);
    canvas.fill_text("Show Pitch Shift", left, pitchTop + 18);
    canvas.fill_text("NAM A2 Size", left, modelHeading);
    canvas.set_fill_color(Color::rgba(.63f, .63f, .66f, 1));
    canvas.set_font("Arial", 14);
    canvas.fill_text("Show Pitch on the faceplate when the effect is off.", left, pitchTop + 45);
    canvas.fill_text("Default size for new NAM blocks. Existing blocks keep their", left, modelHeading + 28);
    canvas.fill_text("own, so presets load as saved.", left, modelHeading + 48);
    canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
    canvas.set_font_full("Arial", 16, 600, 0, 0);
    canvas.fill_text("Per-Block NAM Size", left, blockSizeTop + 18);
    canvas.fill_text("Per-Block Normalization", left, normalizationTop + 18);
    canvas.set_fill_color(Color::rgba(.63f, .63f, .66f, 1));
    canvas.set_font("Arial", 14);
    canvas.fill_text("Show the LITE/FULL switch on A2 NAM blocks.", left, blockSizeTop + 45);
    canvas.fill_text("Show the normalization control on each NAM block.", left, normalizationTop + 45);
    canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
    canvas.set_font_full("Arial", 16, 600, 0, 0);
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
    canvas.fill_text("Experimental GPU", left, gpuHeadingTop);
    canvas.fill_text("A1 delay", left, 826);
    canvas.fill_text("A2 Lite / Full delay", left, 985);
    canvas.set_fill_color(Color::rgba(.63f, .63f, .66f, 1));
    canvas.set_font("Arial", 14);
    canvas.fill_text(gpuDelayPending_ ? "Requested delay applies at the next host prepare."
                                     : "Delay is saved with this session.", left, 1160);
#endif
    if (saveFailed_) canvas.fill_text("Could not save settings.", left, versionTop - 5);
    canvas.restore();
  }

  void savePreference(std::string_view key, bool value) {
    pulp::state::PropertiesFile preferences;
    if (!preferencesPath_.empty()) preferences.load(preferencesPath_);
    preferences.set_bool(key, value);
    const bool saved = !preferencesPath_.empty() && preferences.save(preferencesPath_);
    refresh();
    saveFailed_ = !saved;
    request_repaint();
  }

  std::pair<float, float> column() const {
    const auto area = content_->local_bounds();
    const float width = std::max(0.f, std::min(480.f, area.width) - 48);
    return {(area.width - width) / 2, width};
  }

  class CloseButton final : public vellum::view::TextButton {
  public:
    using TextButton::TextButton;

    void paint(vellum::canvas::Canvas& canvas) override {
      canvas.set_stroke_color(vellum::canvas::Color::rgba(1, 1, 1, 1));
      canvas.set_line_width(1.5f);
      canvas.stroke_line(8, 8, 20, 20);
      canvas.stroke_line(20, 8, 8, 20);
      if (has_focus()) canvas.stroke_rounded_rect(1, 1, 26, 26, 4);
    }
  };

  class TierButton final : public vellum::view::TextButton {
  public:
    TierButton(std::string label, std::string description)
        : TextButton(std::move(label)), description_(std::move(description)) {
      set_access_role(AccessRole::radio);
    }

    void setSelected(bool selected) {
      selected_ = selected;
      set_access_checked(selected ? "true" : "false");
      request_repaint();
    }

    void paint(vellum::canvas::Canvas& canvas) override {
      using vellum::canvas::Color;
      canvas.save();
      canvas.set_stroke_color(selected_ ? Color::rgba(1, 1, 1, 1) : Color::rgba(.45f, .45f, .48f, 1));
      canvas.set_line_width(1.5f);
      canvas.stroke_circle(9, 15, 8);
      canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
      if (selected_) canvas.fill_circle(9, 15, 4);
      canvas.set_text_align(vellum::canvas::TextAlign::left);
      canvas.set_font("Arial", 14);
      canvas.fill_text(label(), 30, 20);
      canvas.set_fill_color(Color::rgba(.63f, .63f, .66f, 1));
      canvas.fill_text(description_, 30, 40);
      if (has_focus()) canvas.stroke_rounded_rect(1, 1, local_bounds().width - 2, 46, 4);
      canvas.restore();
    }

  private:
    std::string description_;
    bool selected_ = false;
  };

  class VersionButton final : public vellum::view::TextButton {
  public:
    using TextButton::TextButton;

    void paint(vellum::canvas::Canvas& canvas) override {
      canvas.save();
      canvas.set_text_align(vellum::canvas::TextAlign::left);
      canvas.set_fill_color(vellum::canvas::Color::rgba(.63f, .63f, .66f, 1));
      canvas.set_font("Arial", 12);
      canvas.fill_text(label(), 0, 16);
      if (has_focus()) {
        canvas.set_stroke_color(vellum::canvas::Color::rgba(1, 1, 1, 1));
        canvas.set_line_width(1);
        canvas.stroke_rounded_rect(.5f, .5f, local_bounds().width - 1, 23, 4);
      }
      canvas.restore();
    }
  };

  class GateSwitch final : public vellum::view::Toggle {
  public:
    void paint(vellum::canvas::Canvas& canvas) override {
      using vellum::canvas::Color;
      canvas.set_fill_color(is_on() ? Color::rgba(0, .78f, .22f, 1)
                                    : Color::rgba(.40f, .40f, .43f, 1));
      canvas.fill_rounded_rect(0, 0, 40, 24, 12);
      canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
      canvas.fill_circle(is_on() ? 28 : 12, 12, 8);
      if (has_focus()) {
        canvas.set_stroke_color(Color::rgba(1, 1, 1, 1));
        canvas.set_line_width(1);
        canvas.stroke_rounded_rect(.5f, .5f, 39, 23, 12);
      }
    }
  };

  GateSwitch& addSwitch(const char* label, std::string_view preference) {
    auto control = std::make_unique<GateSwitch>();
    control->set_access_label(label);
    control->on_toggle = [this, preference](bool on) { savePreference(preference, on); };
    auto* handle = control.get();
    content_->add_child(std::move(control));
    return *handle;
  }

  std::string preferencesPath_;
  std::function<void(bool)> applyGateVisibility_;
  std::function<void(bool)> applyInfoBar_;
  std::function<GpuDelayState()> readGpuDelay_;
  std::function<void(bool, GpuDelayChoice)> requestGpuDelay_;
  std::function<void()> resetGpuDelayAction_;
  vellum::view::ScrollView* scroll_ = nullptr;
  Content* content_ = nullptr;
  CloseButton* close_ = nullptr;
  GateSwitch* infoBar_ = nullptr;
  GateSwitch* gate_ = nullptr;
  GateSwitch* blockSize_ = nullptr;
  GateSwitch* blockNormalize_ = nullptr;
  GateSwitch* pitch_ = nullptr;
  bool fullDefault_ = false;
  TierButton* lite_ = nullptr;
  TierButton* full_ = nullptr;
  VersionButton* version_ = nullptr;
  std::array<TierButton*, 4> gpuDelayButtons_{};
  VersionButton* resetGpuDelay_ = nullptr;
  bool gpuDelayPending_ = false;
  bool saveFailed_ = false;
};

}  // namespace t3k
