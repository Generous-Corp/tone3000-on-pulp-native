#pragma once

#include <pulp/state/properties_file.hpp>
#include <vellum/view/buttons.hpp>
#include <vellum/view/widgets.hpp>

#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace t3k {

class SettingsScreen final : public vellum::view::View {
public:
  SettingsScreen(std::string preferencesPath, std::function<void()> close,
                 std::function<void(bool)> applyGateVisibility, std::string version = {},
                 std::function<void()> about = {})
      : preferencesPath_(std::move(preferencesPath)), applyGateVisibility_(std::move(applyGateVisibility)) {
    flex().flex_grow = 1;
    set_access_role(AccessRole::dialog);
    set_access_label("Settings");

    auto closeButton = std::make_unique<CloseButton>("Close settings");
    closeButton->on_click = std::move(close);
    close_ = closeButton.get();
    add_child(std::move(closeButton));

    auto gate = std::make_unique<GateSwitch>();
    gate->set_access_label("Show Gate");
    gate->on_toggle = [this](bool visible) {
      pulp::state::PropertiesFile preferences;
      if (!preferencesPath_.empty()) preferences.load(preferencesPath_);
      preferences.set_bool("showGate", visible);
      if (preferencesPath_.empty() || !preferences.save(preferencesPath_)) {
        refresh();
        saveFailed_ = true;
        request_repaint();
        return;
      }
      saveFailed_ = false;
      applyGateVisibility_(visible);
      request_repaint();
    };
    gate_ = gate.get();
    add_child(std::move(gate));
    if (!version.empty() && about) {
      auto versionLink = std::make_unique<VersionButton>("TONE3000 v" + version);
      versionLink->set_access_label(versionLink->label() + ", version and licenses");
      versionLink->on_click = std::move(about);
      version_ = versionLink.get();
      add_child(std::move(versionLink));
    }
    refresh();
  }

  void refresh() {
    pulp::state::PropertiesFile preferences;
    if (!preferencesPath_.empty()) preferences.load(preferencesPath_);
    const bool visible = preferences.get_bool("showGate").value_or(true);
    gate_->set_on(visible, false);
    applyGateVisibility_(visible);
    saveFailed_ = false;
    request_repaint();
  }

  bool owns_child_layout() const override { return true; }

  void layout_children() override {
    const auto [left, width] = column();
    close_->set_bounds({left + width - 28, 28, 28, 28});
    gate_->set_bounds({left + width - 40, 76, 40, 24});
    if (version_) version_->set_bounds({left, 170, width, 24});
  }

  void paint(vellum::canvas::Canvas& canvas) override {
    using vellum::canvas::Color;
    const auto area = local_bounds();
    const auto [left, width] = column();
    canvas.save();
    canvas.set_fill_color(Color::rgba(0, 0, 0, 1));
    canvas.fill_rect(0, 0, area.width, area.height);
    canvas.set_text_align(vellum::canvas::TextAlign::left);
    canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
    canvas.set_font_full("Arial", 22, 600, 0, 0);
    canvas.fill_text("Settings", left, 49);
    canvas.set_font_full("Arial", 16, 600, 0, 0);
    canvas.fill_text("Show Gate", left, 94);
    canvas.set_fill_color(Color::rgba(.63f, .63f, .66f, 1));
    canvas.set_font("Arial", 14);
    canvas.fill_text("Reduces unwanted noise like hum and hiss while you're playing.", left, 121);
    if (saveFailed_) canvas.fill_text("Could not save settings.", left, 151);
    canvas.restore();
  }

private:
  std::pair<float, float> column() const {
    const float width = std::max(0.f, std::min(480.f, local_bounds().width) - 48);
    return {(local_bounds().width - width) / 2, width};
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

  std::string preferencesPath_;
  std::function<void(bool)> applyGateVisibility_;
  CloseButton* close_ = nullptr;
  GateSwitch* gate_ = nullptr;
  VersionButton* version_ = nullptr;
  bool saveFailed_ = false;
};

}  // namespace t3k
