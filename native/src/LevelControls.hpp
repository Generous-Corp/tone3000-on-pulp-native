#pragma once

#include "Processor.hpp"
#include "UpstreamSource.hpp"

#include <pulp/platform/open_url.hpp>
#include <pulp/vellum/editor_env.hpp>
#include <vellum/platform/file_dialog.hpp>
#include <vellum/view/buttons.hpp>
#include <vellum/view/parameter_binding.hpp>
#include <vellum/view/plugin_view_host.hpp>
#include <vellum/view/widgets.hpp>

#include <cstdio>

namespace t3k {

class LevelControls final : public vellum::view::View {
public:
  LevelControls(pulp::vellum::EditorEnv& env, pulp::format::Processor& processor)
      : processor_(static_cast<Processor&>(processor)), params_(env.params) {
    flex().direction = vellum::view::FlexDirection::column;
    auto controls = std::make_unique<vellum::view::View>();
    controls->flex().direction = vellum::view::FlexDirection::column;
    controls->flex().flex_grow = 1;
    controls_ = controls.get();
    auto levels = std::make_unique<vellum::view::View>();
    levels->flex().direction = vellum::view::FlexDirection::row;
    levels->flex().justify_content = vellum::view::FlexJustify::space_around;
    levels->flex().align_items = vellum::view::FlexAlign::center;
    levels->flex().preferred_height = 120;
    addKnob(*levels, env, inputLevelId, "Input");
    addKnob(*levels, env, outputLevelId, "Output");
    auto gateToggle = std::make_unique<vellum::view::ToggleButton>();
    gateToggle->set_label("Gate");
    gateToggle->flex().preferred_width = 92;
    gateToggle->flex().preferred_height = 34;
    bindings_.push_back(vellum::view::bind_parameter(
        *gateToggle, params_, params_.resolve(std::to_string(gateEnabledId))));
    levels->add_child(std::move(gateToggle));
    controls->add_child(std::move(levels));

    auto gate = std::make_unique<vellum::view::View>();
    gate->flex().direction = vellum::view::FlexDirection::row;
    gate->flex().justify_content = vellum::view::FlexJustify::space_around;
    gate->flex().align_items = vellum::view::FlexAlign::center;
    gate->flex().preferred_height = 110;
    addKnob(*gate, env, gateThresholdId, "Threshold", gateThresholdDb);
    addKnob(*gate, env, gateReleaseId, "Release", gateReleaseMs, "ms");
    addKnob(*gate, env, gateHoldId, "Hold", gateHoldMs, "ms");
    addKnob(*gate, env, gateRangeId, "Range", gateRangeDb);
    controls->add_child(std::move(gate));

    auto tone = std::make_unique<vellum::view::View>();
    tone->flex().direction = vellum::view::FlexDirection::row;
    tone->flex().justify_content = vellum::view::FlexJustify::space_around;
    tone->flex().align_items = vellum::view::FlexAlign::center;
    tone->flex().preferred_height = 110;
    addKnob(*tone, env, toneBassId, "Bass", toneBassDb);
    addKnob(*tone, env, toneMidId, "Mid", toneMidDb);
    addKnob(*tone, env, toneTrebleId, "Treble", toneTrebleDb);
    auto toneToggle = std::make_unique<vellum::view::ToggleButton>();
    toneToggle->set_label("Tone EQ");
    toneToggle->flex().preferred_width = 92;
    toneToggle->flex().preferred_height = 34;
    bindings_.push_back(vellum::view::bind_parameter(
        *toneToggle, params_, params_.resolve(std::to_string(toneEnabledId))));
    tone->add_child(std::move(toneToggle));
    controls->add_child(std::move(tone));

    auto assets = std::make_unique<vellum::view::View>();
    assets->flex().direction = vellum::view::FlexDirection::row;
    assets->flex().justify_content = vellum::view::FlexJustify::space_around;
    assets->flex().preferred_height = 34;
    addButton(*assets, "Load NAM", [this] { chooseAsset("Load NAM", Asset::Model); });
    addButton(*assets, "Load IR", [this] { chooseAsset("Load IR", Asset::Impulse); });
    controls->add_child(std::move(assets));

    auto chain = std::make_unique<vellum::view::View>();
    chain->flex().direction = vellum::view::FlexDirection::row;
    chain->flex().justify_content = vellum::view::FlexJustify::space_around;
    chain->flex().preferred_height = 34;
    addButton(*chain, "Append NAM", [this] { chooseAsset("Append NAM", Asset::Model, true); }, 120);
    addButton(*chain, "Append IR", [this] { chooseAsset("Append IR", Asset::Impulse, true); }, 120);
    removeLast_ = addButton(*chain, "Remove Last", [this] {
      try {
        status_->set_text(processor_.removeLastBlock() ? "Last block removed" : "The chain is empty");
        refreshBlock();
      } catch (const std::exception& error) {
        status_->set_text(error.what());
      }
    }, 120);
    controls->add_child(std::move(chain));

    auto selection = std::make_unique<vellum::view::View>();
    selection->flex().direction = vellum::view::FlexDirection::row;
    selection->flex().justify_content = vellum::view::FlexJustify::space_around;
    selection->flex().align_items = vellum::view::FlexAlign::center;
    selection->flex().preferred_height = 34;
    previous_ = addButton(*selection, "Previous", [this] {
      if (selected_ != 0) --selected_;
      refreshBlock();
    }, 90);
    auto selected = std::make_unique<vellum::view::Label>();
    selected->set_text_align(vellum::view::LabelAlign::center);
    selected->flex().preferred_width = 150;
    blockLabel_ = selected.get();
    selection->add_child(std::move(selected));
    next_ = addButton(*selection, "Next", [this] { ++selected_; refreshBlock(); }, 90);
    controls->add_child(std::move(selection));

    auto order = std::make_unique<vellum::view::View>();
    order->flex().direction = vellum::view::FlexDirection::row;
    order->flex().justify_content = vellum::view::FlexJustify::space_around;
    order->flex().preferred_height = 34;
    moveEarlier_ = addButton(*order, "Move Earlier", [this] {
      if (selected_ > 0) moveSelected(selected_ - 1);
    });
    moveLater_ = addButton(*order, "Move Later", [this] { moveSelected(selected_ + 1); });
    controls->add_child(std::move(order));

    auto modelOptions = std::make_unique<vellum::view::View>();
    modelOptions->flex().direction = vellum::view::FlexDirection::row;
    modelOptions->flex().justify_content = vellum::view::FlexJustify::space_around;
    modelOptions->flex().preferred_height = 34;
    addBlockToggle(*modelOptions, "Active", enabled_, [](BlockSettings& settings, bool on) {
      settings.enabled = on;
    });
    addBlockToggle(*modelOptions, "Full Tier", tier_, [](BlockSettings& settings, bool on) {
      settings.modelSize = on ? 1.0f : 0.0f;
    });
    addBlockToggle(*modelOptions, "Normalize", normalize_, [](BlockSettings& settings, bool on) {
      settings.normalizeModel = on;
    });
    addBlockToggle(*modelOptions, "Stereo IR", stereoIr_, [](BlockSettings& settings, bool on) {
      settings.stereoIr = on;
    });
    controls->add_child(std::move(modelOptions));

    auto block = std::make_unique<vellum::view::View>();
    block->flex().direction = vellum::view::FlexDirection::row;
    block->flex().justify_content = vellum::view::FlexJustify::space_around;
    block->flex().align_items = vellum::view::FlexAlign::center;
    block->flex().preferred_height = 110;
    addBlockKnob(*block, 0, "Block Input", &BlockSettings::input);
    addBlockKnob(*block, 1, "Block Output", &BlockSettings::output);
    addBlockKnob(*block, 2, "Wet Mix", &BlockSettings::mix);
    addKnob(*block, env, targetLoudnessId, "Target", targetLoudnessDb, "LUFS");
    controls->add_child(std::move(block));

    auto presets = std::make_unique<vellum::view::View>();
    presets->flex().direction = vellum::view::FlexDirection::row;
    presets->flex().justify_content = vellum::view::FlexJustify::space_around;
    presets->flex().preferred_height = 34;
    addButton(*presets, "Open Preset", [this] { chooseAsset("Open Preset", Asset::Preset); }, 120);
    addButton(*presets, "Save Preset", [this] { savePreset(); }, 120);
    addButton(*presets, "About", [this] { showAbout(true); }, 100);
    controls->add_child(std::move(presets));

    auto performance = std::make_unique<vellum::view::View>();
    performance->flex().direction = vellum::view::FlexDirection::row;
    performance->flex().justify_content = vellum::view::FlexJustify::space_around;
    performance->flex().preferred_height = 34;
    auto gpu = std::make_unique<vellum::view::ToggleButton>();
    gpu->set_label("GPU audio");
    gpu->flex().preferred_width = 150;
    gpu->flex().preferred_height = 34;
    gpu->on_toggle = [this](bool requested) {
      try {
        processor_.setGpuRequested(requested);
        showGpuStatus();
      } catch (const std::exception& error) {
        status_->set_text(error.what());
      }
      gpu_->set_on(processor_.gpuStatus().requested);
    };
    gpu_ = gpu.get();
    performance->add_child(std::move(gpu));
    addButton(*performance, "Audio Stats", [this] { showGpuStatus(); }, 120);
    controls->add_child(std::move(performance));

    auto status = std::make_unique<vellum::view::Label>();
    status->set_text_align(vellum::view::LabelAlign::center);
    status->flex().preferred_height = 30;
    status_ = status.get();
    controls->add_child(std::move(status));
    add_child(std::move(controls));
    addAboutView();
    refreshBlock();
  }

  pulp::format::EditorSize preferred_editor_size() const { return {390, 730}; }
  void editor_opened() { refreshBlock(); }

  void editor_closing() { dialog_.cancel(); }

private:
  enum class Asset { Model, Impulse, Preset };

  class ActionButton final : public vellum::view::TextButton {
  public:
    using TextButton::TextButton;

    void paint(vellum::canvas::Canvas& canvas) override {
      // TextButton computes the centered label's left edge. A preceding
      // centered draw can otherwise shift the label by half its width again.
      canvas.save();
      canvas.set_text_align(vellum::canvas::TextAlign::left);
      TextButton::paint(canvas);
      canvas.restore();
    }
  };

  ActionButton* addButton(vellum::view::View& row, const char* title, std::function<void()> action, int width = 162) {
    auto button = std::make_unique<ActionButton>(title);
    button->flex().preferred_width = width;
    button->on_click = std::move(action);
    auto* handle = button.get();
    row.add_child(std::move(button));
    return handle;
  }

  void showAbout(bool show) {
    controls_->set_visible(!show);
    about_->set_visible(show);
  }

  void addAboutView() {
    auto about = std::make_unique<vellum::view::View>();
    about->flex().direction = vellum::view::FlexDirection::column;
    about->flex().align_items = vellum::view::FlexAlign::center;
    about->flex().justify_content = vellum::view::FlexJustify::center;
    about->flex().flex_grow = 1;

    auto label = [&about](std::string text) {
      auto view = std::make_unique<vellum::view::Label>();
      view->set_text(text);
      view->set_text_align(vellum::view::LabelAlign::center);
      view->flex().preferred_width = 380;
      view->flex().preferred_height = 32;
      about->add_child(std::move(view));
    };
    auto link = [this, &about](const std::string& text, std::string url) {
      addButton(*about, text.c_str(), [url = std::move(url)] {
        pulp::platform::open_url(url);
      }, 285);
    };

    label(std::string("TONE3000 on Pulp ") + PULP_PLUGIN_VERSION);
    const auto release = upstream::tag.empty() ? upstream::version : upstream::tag;
    label("Imported from TONE3000 " + std::string(release));
    const auto repository = std::string(upstream::repository);
    const auto commit = std::string(upstream::commit);
    link("Upstream source at " + commit.substr(0, 12), repository + "/tree/" + commit);
    if (!upstream::releaseNotesUrl.empty()) {
      link("Upstream release notes", std::string(upstream::releaseNotesUrl));
    }
    link("Upstream license", repository + "/blob/" + commit + "/LICENSE");
    addButton(*about, "Back", [this] { showAbout(false); });
    about_ = about.get();
    about->set_visible(false);
    add_child(std::move(about));
  }

  void chooseAsset(const char* title, Asset asset, bool append = false) {
    if (dialog_.open()) return;
    auto* host = plugin_view_host();
    vellum::platform::FileDialog::OpenRequest request;
    request.title = title;
    switch (asset) {
      case Asset::Model: request.filters = {{"NAM model", "nam"}}; break;
      case Asset::Impulse: request.filters = {{"Impulse response WAV", "wav"}}; break;
      case Asset::Preset: request.filters = {{"TONE3000 native preset", "tonepreset"}}; break;
    }
    dialog_ = vellum::platform::FileDialog::open_async(dialogScope_, host ? host->native_handle() : nullptr,
        std::move(request), [this, asset, append](std::vector<std::string> files) {
          if (files.empty()) return;
          try {
            switch (asset) {
              case Asset::Model: processor_.loadModel(files.front(), append); break;
              case Asset::Impulse: processor_.loadCabinet(files.front(), append); break;
              case Asset::Preset: {
                const auto values = processor_.loadPreset(files.front());
                for (std::size_t i = 0; i < controls.size(); ++i)
                  params_.set_normalized(params_.resolve(std::to_string(controls[i].id)), values[i]);
                break;
              }
            }
            if (append && processor_.blockCount() != 0)
              selected_ = processor_.blockCount() - 1;
            if (asset == Asset::Preset) selected_ = 0;
            refreshBlock();
            status_->set_text(std::filesystem::path(files.front()).filename().string() + " loaded");
          } catch (const std::exception& error) {
            status_->set_text(error.what());
          }
        });
  }

  void showGpuStatus() {
    const auto status = processor_.gpuStatus();
    if (!status.requested) {
      status_->set_text("CPU audio");
    } else if (status.latencySamples == 0) {
      status_->set_text("CPU audio · " + std::string(status.problem));
    } else {
      auto text = "GPU " + std::to_string(status.gpuBlocks) + " · Fallback " +
                  std::to_string(status.fallbackBlocks);
      if (status.cpuStages > 0) text += " · CPU NAM " + std::to_string(status.cpuStages);
      text += " · +" + std::to_string(status.latencySamples) + " samples";
      status_->set_text(text);
    }
  }

  void moveSelected(std::size_t destination) {
    try {
      if (processor_.moveBlock(selected_, destination)) {
        selected_ = destination;
        status_->set_text("Block moved");
      }
      refreshBlock();
    } catch (const std::exception& error) {
      status_->set_text(error.what());
    }
  }

  void refreshBlock() {
    gpu_->set_on(processor_.gpuStatus().requested);
    const auto count = processor_.blockCount();
    selected_ = count ? std::min(selected_, count - 1) : 0;
    const bool hasPrevious = selected_ > 0;
    const bool hasNext = selected_ + 1 < count;
    previous_->set_enabled(hasPrevious);
    next_->set_enabled(hasNext);
    moveEarlier_->set_enabled(hasPrevious);
    moveLater_->set_enabled(hasNext);
    removeLast_->set_enabled(count != 0);
    blockLabel_->set_text(count ? std::string(processor_.blockIsModel(selected_) ? "NAM " : "IR ")
                                      + std::to_string(selected_ + 1) + " of " + std::to_string(count)
                                : "No blocks");
    const auto settings = processor_.blockSettings(selected_);
    for (auto* knob : blockKnobs_) knob->set_visible(settings.has_value());
    enabled_->set_visible(settings.has_value());
    tier_->set_visible(processor_.blockHasTiers(selected_));
    normalize_->set_visible(processor_.blockIsModel(selected_));
    stereoIr_->set_visible(processor_.blockHasStereoIr(selected_));
    if (!settings) return;
    enabled_->set_on(settings->enabled);
    tier_->set_on(settings->modelSize > 0.0f);
    normalize_->set_on(settings->normalizeModel);
    stereoIr_->set_on(settings->stereoIr);
    blockKnobs_[0]->set_value(settings->input);
    blockKnobs_[1]->set_value(settings->output);
    blockKnobs_[2]->set_value(settings->mix);
  }

  void addBlockToggle(vellum::view::View& row, const char* label, vellum::view::ToggleButton*& handle,
                      void (*update)(BlockSettings&, bool)) {
    auto toggle = std::make_unique<vellum::view::ToggleButton>();
    toggle->set_label(label);
    toggle->flex().preferred_width = 110;
    toggle->flex().preferred_height = 34;
    toggle->on_toggle = [this, update](bool on) {
      try {
        if (auto settings = processor_.blockSettings(selected_)) {
          update(*settings, on);
          processor_.setBlockSettings(selected_, *settings);
        }
      } catch (const std::exception& error) {
        status_->set_text(error.what());
      }
      refreshBlock();
    };
    handle = toggle.get();
    row.add_child(std::move(toggle));
  }

  void addBlockKnob(vellum::view::View& row, std::size_t index, const char* label,
                    float BlockSettings::* member) {
    auto knob = std::make_unique<vellum::view::Knob>();
    knob->set_label(label);
    knob->flex().preferred_width = 90;
    knob->flex().preferred_height = 110;
    knob->set_format([member](float normalized) {
      char text[32];
      if (member == &BlockSettings::mix)
        std::snprintf(text, sizeof(text), "%.0f%%", 100.0f * normalized);
      else
        std::snprintf(text, sizeof(text), "%+.1f dB", levelDb(normalized));
      return std::string(text);
    });
    knob->on_change = [this, member](float value) {
      auto settings = processor_.blockSettings(selected_);
      if (!settings) return;
      (*settings).*member = value;
      processor_.setBlockSettings(selected_, *settings);
    };
    blockKnobs_[index] = knob.get();
    row.add_child(std::move(knob));
  }

  void savePreset() {
    if (dialog_.open()) return;
    auto* host = plugin_view_host();
    vellum::platform::FileDialog::SaveRequest request;
    request.title = "Save Preset";
    request.default_name = "TONE3000.tonepreset";
    request.filters = {{"TONE3000 native preset", "tonepreset"}};
    dialog_ = vellum::platform::FileDialog::save_async(dialogScope_, host ? host->native_handle() : nullptr,
        std::move(request), [this](std::optional<std::string> file) {
          if (!file) return;
          try {
            processor_.savePreset(*file);
            status_->set_text(std::filesystem::path(*file).filename().string() + " saved");
          } catch (const std::exception& error) {
            status_->set_text(error.what());
          }
        });
  }

  void addKnob(vellum::view::View& row, pulp::vellum::EditorEnv& env, pulp::state::ParamID id,
               const char* label, float (*convert)(float) = levelDb, const char* unit = "dB") {
    auto knob = std::make_unique<vellum::view::Knob>();
    knob->set_id(std::to_string(id));
    knob->set_label(label);
    knob->flex().preferred_width = 90;
    knob->flex().preferred_height = 110;
    knob->set_format([convert, unit](float normalized) {
      char text[32];
      std::snprintf(text, sizeof(text), convert == levelDb ? "%+.1f %s" : "%.1f %s",
                    convert(normalized), unit);
      return std::string(text);
    });
    bindings_.push_back(vellum::view::bind_parameter(*knob, env.params, env.params.resolve(std::to_string(id))));
    row.add_child(std::move(knob));
  }

  Processor& processor_;
  pulp::vellum::ParamPortModel& params_;
  vellum::view::View* controls_ = nullptr;
  vellum::view::View* about_ = nullptr;
  vellum::view::Label* status_ = nullptr;
  vellum::view::ToggleButton* gpu_ = nullptr;
  vellum::view::Label* blockLabel_ = nullptr;
  ActionButton* previous_ = nullptr;
  ActionButton* next_ = nullptr;
  ActionButton* removeLast_ = nullptr;
  ActionButton* moveEarlier_ = nullptr;
  ActionButton* moveLater_ = nullptr;
  vellum::view::ToggleButton* tier_ = nullptr;
  vellum::view::ToggleButton* enabled_ = nullptr;
  vellum::view::ToggleButton* normalize_ = nullptr;
  vellum::view::ToggleButton* stereoIr_ = nullptr;
  std::size_t selected_ = 0;
  std::array<vellum::view::Knob*, 3> blockKnobs_{};
  std::vector<vellum::view::ParameterBinding> bindings_;
  vellum::platform::MainThreadScope dialogScope_;
  vellum::platform::DialogSession dialog_;

};

}  // namespace t3k
