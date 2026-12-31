#pragma once

#include "BlockEq.hpp"
#include "BlockSpectrum.hpp"
#include "BlockIcons.hpp"
#include "ChainGallery.hpp"
#include "EditorAssets.hpp"
#include "FixedRowScroll.hpp"
#include "ModelPicker.hpp"
#include "Tuner.hpp"
#include "tone3000_tuner_font_data.hpp"

#include <pulp/runtime/trace.hpp>
#include <vellum/canvas/bundled_fonts.hpp>
#include <vellum/view/buttons.hpp>
#include <vellum/view/widgets.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>
#include <cmath>
#include <functional>
#include <cstdio>

namespace t3k {

class MainScreen final : public vellum::view::View {
public:
  static constexpr int designWidth = 1024;
  static constexpr int coreHeight = 578;
  static constexpr int hintHeight = 36;
  static constexpr int designHeight = coreHeight + hintHeight;

  class QualityLabel final : public vellum::view::Label {
  public:
    void paint(vellum::canvas::Canvas&) override {}
  };

  MainScreen(std::function<void(std::size_t)> select, std::function<void()> account,
             std::function<void(bool)> selectGpu, std::function<void()> resetRig)
      : resetRig_(&addAction("New rig", std::move(resetRig))),
        account_(&addAction("Account menu", std::move(account))),
        cpu_(&addAction("Use CPU audio", [selectGpu] { selectGpu(false); })),
        gpu_(&addAction("GPU for 48 kHz A1 · 44.1, 48 or 96 kHz host", [selectGpu] { selectGpu(true); })),
        inputClip_(&addAction("Clear input clipping", [this] { clearClip(inputMeter_, *inputClip_, inputMeterX); })),
        outputClip_(&addAction("Clear output clipping", [this] {
          clearClip(outputMeter_, *outputClip_, stereoMeters_ ? outputMeterLeftX : outputMeterX);
        })),
        outputRightClip_(&addAction("Clear right output clipping", [this] {
          clearClip(outputRightMeter_, *outputRightClip_, outputMeterRightX);
        })) {
    inputClip_->set_visible(false);
    outputClip_->set_visible(false);
    outputRightClip_->set_visible(false);
    auto gallery = std::make_unique<ChainGallery>(std::move(select));
    gallery_ = gallery.get();
    add_child(std::move(gallery));
    auto tierLabel = std::make_unique<QualityLabel>();
    detailTierLabel_ = tierLabel.get();
    detailTierLabel_->set_visible(false);
    add_child(std::move(tierLabel));
  }

  struct DetailState {
    std::string type;
    std::size_t index;
    std::size_t count;
    bool enabled;
    std::string title;
    std::string model;
    bool hasModelTiers = false;
    std::shared_ptr<CatalogArtwork> artwork;
    bool canChooseModel = false;
    bool canStepModel = false;
    std::string gearLabel;
    BlockEqSettings eq;
    int catalogToneId = 0;
    bool fullTier = false;
    bool defaultFullTier = false;
    bool showTierControls = false;
    bool showNormalize = false;
    bool normalized = false;
    int modelPosition = 0;
    int modelCount = 0;
    bool genericTiers = false;
    bool intermediateTier = false;
    bool fixedTier = false;
  };

  struct TierInteraction {
    std::uint64_t generation = 0;
    std::size_t index = 0;
    std::weak_ptr<const void> identity;
  };

  class TierAction final : public vellum::view::TextButton {
  public:
    using Begin = std::function<TierInteraction()>;
    using Dispatch = std::function<void(TierInteraction)>;

    TierAction(std::string label, Begin begin, Dispatch dispatch)
        : TextButton(std::move(label)), begin_(std::move(begin)), dispatch_(std::move(dispatch)) {
      on_click = [this] {
        if (!pending_ && canActivate()) dispatch_(begin_());
      };
    }

    void cancel() {
      pending_.reset();
      key_.reset();
    }

    void on_mouse_down(vellum::view::Point) override {
      // TextButton fires on mouse-down. A tier must stay cancellable until
      // release, so handle the gesture here and reserve on_click for direct
      // accessibility activation. The faceplate paints the entire control.
      cancel();
      if (canActivate()) pending_ = begin_();
    }

    void on_mouse_up(vellum::view::Point pos) override {
      if (key_) return;
      const auto bounds = local_bounds();
      if (pos.x >= 0 && pos.y >= 0 && pos.x < bounds.width && pos.y < bounds.height)
        activate();
      else
        cancel();
    }

    void on_mouse_cancel(vellum::view::Point) override { cancel(); }

    void on_mouse_leave() override {
      if (!key_) cancel();
      TextButton::on_mouse_leave();
    }

    void on_focus_changed(bool gained) override {
      if (!gained) cancel();
      TextButton::on_focus_changed(gained);
    }

    bool on_key_event(const vellum::view::KeyEvent& event) override {
      if (event.key != vellum::view::KeyCode::enter && event.key != vellum::view::KeyCode::space)
        return TextButton::on_key_event(event);
      if (event.is_down) {
        if (!event.is_repeat && !pending_ && canActivate()) {
          key_ = event.key;
          pending_ = begin_();
        }
      } else if (key_ == event.key) {
        activate();
      }
      return true;
    }

    void paint(vellum::canvas::Canvas&) override {}

  private:
    bool canActivate() const {
      if (!is_enabled()) return false;
      for (const vellum::view::View* view = this; view; view = view->parent())
        if (!view->visible()) return false;
      return true;
    }

    void activate() {
      auto interaction = std::move(pending_);
      cancel();
      if (interaction && canActivate()) dispatch_(std::move(*interaction));
    }

    Begin begin_;
    Dispatch dispatch_;
    std::optional<vellum::view::KeyCode> key_;
    std::optional<TierInteraction> pending_;
  };

  void addTunerControls(std::function<void()> toggle, std::function<void()> mute) {
    tunerButton_ = &addAction("Tuner", toggle);
    tunerClose_ = &addAction("Close tuner", std::move(toggle));
    tunerMute_ = &addAction("Mute output while tuning", std::move(mute));
    tunerClose_->set_visible(false);
    tunerMute_->set_visible(false);
  }

  void setTuner(bool visible, bool muted) {
    tunerVisible_ = visible;
    tunerMuted_ = muted;
    tunerClose_->set_visible(visible);
    tunerMute_->set_visible(visible);
    tunerMute_->set_label(muted ? "Unmute output" : "Mute output while tuning");
    gallery_->set_visible(!visible && !detail_);
    if (!visible) tunerReading_ = {};
    request_repaint();
  }

  void setTunerReading(TunerInput::Reading reading) {
    if (tunerReading_ == reading) return;
    tunerReading_ = reading;
    const auto fit = fitWindow();
    request_repaint({fit.left + 40 * fit.scale, (123 + fit.stretch / 2) * fit.scale,
                     944 * fit.scale, 288 * fit.scale});
  }

  void addPresetControls(std::function<void()> previous, std::function<void()> next,
                         std::function<void()> browse, std::function<void()> save) {
    presetPrevious_ = &addAction("Previous preset", std::move(previous));
    presetNext_ = &addAction("Next preset", std::move(next));
    presetBrowse_ = &addAction("Browse presets", std::move(browse));
    presetSave_ = &addAction("Save preset", std::move(save));
    setPresetName({}, false);
  }

  void setPresetName(std::string name, bool hasPresets) {
    hasActivePreset_ = !name.empty();
    presetName_ = hasActivePreset_ ? std::move(name) : "Presets";
    hasPresets_ = hasPresets;
    presetPrevious_->set_enabled(hasPresets);
    presetNext_->set_enabled(hasPresets);
    presetBrowse_->set_access_label("Browse presets: " + presetName_);
    request_repaint();
  }

  void addHistoryControls(std::function<void()> undo, std::function<void()> redo) {
    undo_ = &addAction("Undo chain edit", std::move(undo));
    redo_ = &addAction("Redo chain edit", std::move(redo));
    undo_->set_enabled(false);
    redo_->set_enabled(false);
  }

  void setHistoryAvailability(bool canUndo, bool canRedo) {
    if (!undo_ || (canUndo_ == canUndo && canRedo_ == canRedo)) return;
    canUndo_ = canUndo;
    canRedo_ = canRedo;
    undo_->set_enabled(canUndo);
    redo_->set_enabled(canRedo);
    request_repaint();
  }

  using MenuRows = std::vector<std::pair<std::string, std::function<void()>>>;

  void showPresetMenu(MenuRows rows, std::function<void()> openFile) {
    rows.insert(rows.begin(), {"Open preset file…", std::move(openFile)});
    showHeaderMenu(std::move(rows), 307, 332);
  }

  void showAccountMenu(MenuRows rows) {
    showHeaderMenu(std::move(rows), 810, 190, true);
  }

  std::string_view displayedAccountLabel() const {
    if (!accountRow_) return {};
    return accountRow_->label();
  }

  void updateAccountLabel(std::string_view label) {
    if (!accountRow_ || !headerMenu_->visible() || displayedAccountLabel() == label) return;
    // Fill an unanswered account check in place. Once an action is offered,
    // dismiss it on any change instead of switching it under the pointer.
    if (!displayedAccountLabel().empty()) {
      closeHeaderMenu();
      return;
    }
    accountRow_->set_label(std::string(label));
    accountRow_->set_enabled(true);
    accountRow_->View::set_enabled(true);
    accountRow_->set_visible(true);
    headerRowHeight_ = 0;
    invalidate_layout();
  }

  bool modelPickerOpen() const { return modelPicker_ && modelPicker_->visible(); }

  void closeModelPicker(bool restoreFocus = false) {
    if (!modelPickerOpen()) return;
    modelPicker_->releaseSearchFocus();
    modelPicker_->set_visible(false);
    modelPickerDismiss_->set_visible(false);
    if (restoreFocus && detailModel_ && detailModel_->visible()) {
      detailModel_->set_focus(true);
      detailModel_->claim_input_focus();
    }
    request_repaint();
  }

  ModelPicker& openModelPicker(std::function<void(int)> select) {
    closeHeaderMenu();
    if (modelPicker_) {
      remove_child(modelPicker_);
      remove_child(modelPickerDismiss_);
    }
    auto dismiss = std::make_unique<Action>("Close model picker");
    dismiss->on_click = [this] { closeModelPicker(true); };
    dismiss->set_z_index(3);
    modelPickerDismiss_ = dismiss.get();
    add_child(std::move(dismiss));
    auto picker = std::make_unique<ModelPicker>([this, select = std::move(select)](int id) {
      closeModelPicker(true);
      select(id);
    }, [this] { closeModelPicker(true); });
    picker->set_z_index(4);
    modelPicker_ = picker.get();
    add_child(std::move(picker));
    invalidate_layout();
    return *modelPicker_;
  }

  ModelPicker* modelPicker() { return modelPickerOpen() ? modelPicker_ : nullptr; }

  void addLocalFileAction(std::function<void()> load) {
    gallery_->onEmptySlotMenu([this, load = std::move(load)](vellum::view::Point point) {
      const auto fit = fitWindow();
      constexpr float width = 160;
      const float x = std::clamp((point.x - fit.left) / fit.scale, 0.f, designWidth - width);
      const float y = std::clamp(point.y / fit.scale, 0.f, designHeight + fit.stretch - 48);
      showHeaderMenu({{"Load File", load}}, x, width, false, y);
    });
  }

  void closeHeaderMenu() {
    if (!headerMenu_) return;
    // Button callbacks can close the popover they belong to.
    headerMenu_->set_visible(false);
    headerDismiss_->set_visible(false);
  }

  void addBlockOptions(std::function<void(bool, TierInteraction)> setTier,
                       std::function<TierInteraction()> beginTier,
                       std::function<void()> toggleNormalize) {
    const auto addTier = [this, &setTier, &beginTier](const char* label, bool full) -> TierAction& {
      auto action = std::make_unique<TierAction>(label, beginTier,
          [setTier, full](TierInteraction interaction) { setTier(full, std::move(interaction)); });
      bindFaceplateHint(*action, label);
      auto* result = action.get();
      add_child(std::move(action));
      return *result;
    };
    detailLite_ = &addTier("Use A2-Lite for this block", false);
    detailFull_ = &addTier("Use A2-Full for this block", true);
    detailNormalize_ = &addAction("Normalize block output", std::move(toggleNormalize));
    detailLite_->set_access_role(AccessRole::radio);
    detailFull_->set_access_role(AccessRole::radio);
    detailNormalize_->set_access_role(AccessRole::toggle);
    updateBlockOptionControls();
  }

  void cancelTierActions() {
    if (detailLite_) detailLite_->cancel();
    if (detailFull_) detailFull_->cancel();
  }

  void addDetailActions(std::function<void()> back, std::function<void()> bypass,
                        std::function<void()> previous, std::function<void()> next,
                        std::function<void()> replace, std::function<void()> remove,
                        std::function<void()> chooseModel = {}, std::function<void()> share = {}) {
    detailBack_ = &addAction("Back to signal chain", std::move(back));
    detailBypass_ = &addAction("Bypass block", std::move(bypass));
    detailPrevious_ = &addAction("Previous model", std::move(previous));
    detailNext_ = &addAction("Next model", std::move(next));
    detailReplace_ = &addAction("Replace block", std::move(replace));
    detailRemove_ = &addAction("Remove block", std::move(remove));
    detailModel_ = &addAction("Browse models", std::move(chooseModel));
    if (share) detailShare_ = &addAction("Copy tone link", std::move(share));
    setDetail({});
  }

  void addBlockInfoControls(std::function<void()> load, std::function<void()> signIn) {
    detailInfo_ = &addAction("Tone info", [this, load = std::move(load)] {
      infoVisible_ = !infoVisible_;
      if (infoVisible_) {
        eqVisible_ = false;
        load();
      }
      updateDetailEqControls();
    });
    detailInfoSignIn_ = &addAction("Log In", std::move(signIn));
    detailInfoMore_ = &addAction("More", [this] {
      infoExpanded_ = !infoExpanded_;
      detailInfoMore_->set_label(infoExpanded_ ? "Less" : "More");
      infoScroll_->set_scroll(0, 0);
      invalidate_layout();
      request_repaint();
    });
    detailInfoMore_->set_visible(false);
    detailInfo_->set_visible(false);
    detailInfoSignIn_->set_visible(false);
    auto scroll = std::make_unique<vellum::view::ScrollView>();
    auto description = std::make_unique<vellum::view::Label>();
    description->set_font_family("sans-serif");
    description->set_font_size(14);
    description->set_multi_line(true);
    description->set_text_color(vellum::canvas::Color::rgba(1, 1, 1, 1));
    infoDescription_ = description.get();
    scroll->add_child(std::move(description));
    infoScroll_ = scroll.get();
    infoScroll_->set_visible(false);
    add_child(std::move(scroll));
  }

  void setBlockInfo(std::string message, bool needsSignIn = false) {
    infoMessage_ = std::move(message);
    infoCreator_.clear();
    infoCounts_.reset();
    infoExpanded_ = false;
    if (detailInfoMore_) detailInfoMore_->set_label("More");
    if (infoDescription_) infoDescription_->set_text({});
    infoNeedsSignIn_ = needsSignIn;
    updateDetailEqControls();
  }

  void setBlockInfoDescription(std::string description, std::string creator) {
    setBlockInfo(description.empty() ? "No description available." : "");
    infoCreator_ = std::move(creator);
    infoDescription_->set_text(std::move(description));
    infoScroll_->set_scroll(0, 0);
    updateDetailEqControls();
  }

  void setBlockInfoCounts(std::array<int, 3> counts) {
    infoCounts_ = counts;
    request_repaint();
  }

  bool blockInfoOpen() const noexcept { return detail_.has_value() && infoVisible_; }

  bool blockEqOpen() const noexcept { return detail_.has_value() && eqVisible_; }

  void setBlockSpectrum(std::optional<BlockSpectrum::Bins> bins) {
    if (bins == blockSpectrum_) return;
    blockSpectrum_ = std::move(bins);
    request_repaint();
  }

  void addBlockEqControls(std::function<void(const BlockEqSettings&)> change) {
    eqChange_ = std::move(change);
    detailEq_ = &addAction("Edit block EQ", [this] {
      eqVisible_ = !eqVisible_;
      if (eqVisible_) infoVisible_ = false;
      updateDetailEqControls();
      request_repaint();
    });
    eqPower_ = &addAction("Toggle block EQ", [this] {
      auto settings = detail_->eq;
      settings.enabled = !settings.enabled;
      changeEq(settings);
    });
    eqPre_ = &addAction("Toggle EQ before or after the block", [this] {
      auto settings = detail_->eq;
      settings.pre = !settings.pre;
      changeEq(settings);
    });
    eqReset_ = &addAction("Reset block EQ", [this] { changeEq(BlockEqSettings{}); });
    eqMode_ = &addAction("Switch EQ curve or fader view", [this] {
      eqCurveVisible_ = !eqCurveVisible_;
      updateDetailEqControls();
    });
    auto curve = std::make_unique<EqCurveInput>([this](float x, float y) {
      return eqBandAt(x, y).has_value();
    }, [this](float x, float y, bool select) {
      auto settings = detail_->eq;
      if (select) {
        const auto band = eqBandAt(x, y);
        eqCurveDragging_ = band.has_value();
        if (band) eqBand_ = *band;
        updateDetailEqControls();
        return;
      }
      if (!eqCurveDragging_) return;
      auto& band = settings.bands[eqBand_];
      band.frequency = std::clamp(std::round(eqFrequency(x)), 20.0f, 20000.0f);
      if (band.type != BlockEqType::lowCut && band.type != BlockEqType::highCut)
        band.gainDb = std::clamp(std::round((.5f - y) / eqGainScale * 10) / 10, -15.0f, 15.0f);
      changeEq(settings);
    });
    eqCurveInput_ = curve.get();
    eqType_ = &addAction("Switch selected EQ band between shelf and cut", [this] {
      auto settings = detail_->eq;
      auto& type = settings.bands[eqBand_].type;
      if (eqBand_ == 0) type = type == BlockEqType::lowShelf ? BlockEqType::lowCut : BlockEqType::lowShelf;
      if (eqBand_ == 5) type = type == BlockEqType::highShelf ? BlockEqType::highCut : BlockEqType::highShelf;
      changeEq(settings);
    });
    auto q = std::make_unique<vellum::view::Fader>();
    q->set_orientation(vellum::view::Fader::Orientation::horizontal);
    q->set_access_label("Selected EQ band Q");
    q->on_change = [this](float value) {
      auto settings = detail_->eq;
      settings.bands[eqBand_].q = std::clamp(std::round(.1f * std::pow(100.0f, value) * 100) / 100, .1f, 10.0f);
      changeEq(settings);
    };
    eqQ_ = q.get();
    add_child(std::move(q));
    add_child(std::move(curve));
    for (std::size_t i = 0; i < eqGains_.size(); ++i) {
      auto fader = std::make_unique<EqFader>();
      fader->set_access_label("EQ band " + std::to_string(i + 1) + " gain");
      fader->on_change = [this, i](float value) {
        auto settings = detail_->eq;
        settings.bands[i].gainDb = std::clamp(std::round((value * 30 - 15) * 10) / 10, -15.0f, 15.0f);
        changeEq(settings);
      };
      eqGains_[i] = fader.get();
      add_child(std::move(fader));
    }
    updateDetailEqControls();
  }

  void setDetail(std::optional<DetailState> detail) {
    if (detail_ && !detail) gallery_->reveal(detail_->index);
    if (!detail || !detail_ || detail_->index != detail->index) {
      closeModelPicker();
      eqVisible_ = false;
      infoVisible_ = false;
    }
    if (detail && !detail->catalogToneId) infoVisible_ = false;
    if (!detail || !detail_ || detail_->catalogToneId != detail->catalogToneId) {
      closeModelPicker();
      infoVisible_ = false;
      infoCounts_.reset();
    }
    detail_ = std::move(detail);
    const bool open = detail_.has_value();
    gallery_->set_visible(!open && !tunerVisible_);
    for (auto* action : {detailBack_, detailBypass_, detailPrevious_, detailNext_, detailReplace_, detailRemove_, detailModel_}) {
      if (action) action->set_visible(open);
    }
    if (detailShare_) detailShare_->set_visible(open && detail_->catalogToneId);
    for (const auto& knob : knobs_) {
      if (knob.detail) knob.view->set_visible(open);
    }
    if (detail_) {
      detailPrevious_->set_enabled(detail_->canStepModel);
      detailNext_->set_enabled(detail_->canStepModel);
      detailModel_->set_enabled(detail_->canChooseModel);
      detailBypass_->set_label(detail_->enabled ? "Bypass block" : "Enable block");
    }
    updateDetailEqControls();
    request_repaint();
  }

  void onCreateMerge(std::function<void(std::size_t)> create) { gallery_->onCreateMerge(std::move(create)); }

  void onRemoveMerge(std::function<void()> remove) { gallery_->onRemoveMerge(std::move(remove)); }

  void setBlocks(std::vector<ChainGallery::Tile> blocks, bool canAppend, ChainRouting routing = {}) {
    gallery_->setBlocks(std::move(blocks), canAppend, routing);
  }

  vellum::view::Knob& addKnob(std::string name, float center, bool detail = false,
                             float diameter = 48, bool bipolar = false, std::string hint = {}) {
    auto knob = std::make_unique<FaceplateKnob>(name, diameter, detail || diameter < 48, bipolar);
    bindFaceplateHint(*knob, hint.empty() ? std::move(name) : std::move(hint));
    auto* result = knob.get();
    knobs_.push_back({result, center, detail});
    knob->set_visible(!detail || detail_.has_value());
    add_child(std::move(knob));
    return *result;
  }

  vellum::view::ToggleButton& addPower(const char* name, float center) {
    auto power = std::make_unique<FaceplatePower>();
    power->set_label(name);
    bindFaceplateHint(*power, name);
    auto* result = power.get();
    powerButtons_.push_back({result, center});
    add_child(std::move(power));
    return *result;
  }

  struct SpreadControls {
    vellum::view::Knob* offset;
    vellum::view::Knob* wobble;
    vellum::view::Knob* crossover;
    vellum::view::Knob* balance;
    vellum::view::ToggleButton* power;
    vellum::view::ToggleButton* wobblePower;
    vellum::view::ToggleButton* crossoverPower;
    vellum::view::ToggleButton* diffusePower;
  };

  SpreadControls addSpreadControls(std::function<void()> enable) {
    spreadAdvert_ = &addAction("Enable Spread", [this, enable = std::move(enable)] {
      if (visible() && spreadAdvert_->visible() && spreadAvailable_) enable();
    });
    spreadDismiss_ = &addAction("Close Spread controls", [this] { setSpreadDeck(false); });
    const auto addDeckPower = [this](const char* name) {
      auto power = std::make_unique<FaceplatePower>();
      power->set_label(name);
      bindFaceplateHint(*power, name);
      auto* view = power.get();
      add_child(std::move(power));
      return view;
    };
    spreadViews_ = {&addKnob("Offset", 707, false, 48, true), addDeckKnob("Wobble"),
                    addDeckKnob("Crossover"), &addKnob("Bal", 918, false, 36, true),
                    &addPower("Spread enabled", 751),
                    addDeckPower("Spread wobble enabled"), addDeckPower("Spread crossover enabled"),
                    addDeckPower("Spread diffusion enabled")};
    spreadAdvert_->on_context_menu = spreadViews_.offset->on_context_menu =
        [this](vellum::view::Point) { setSpreadDeck(!spreadDeckOpen_); };
    spreadViews_.power->on_context_menu = spreadAdvert_->on_context_menu;
    spreadViews_.balance->set_access_label("Output Balance");
    updateSpreadVisibility();
    return spreadViews_;
  }

  void addLanePolarityControls(std::function<void(std::size_t, bool)> change) {
    constexpr const char* labels[]{"Invert left lane polarity", "Invert right lane polarity"};
    for (std::size_t channel = 0; channel < lanePolarity_.size(); ++channel) {
      auto button = std::make_unique<LaneToggleButton>("Ø");
      button->set_label(labels[channel]);
      bindFaceplateHint(*button, labels[channel]);
      button->set_visible(false);
      button->on_toggle = [change, channel](bool inverted) { change(channel, inverted); };
      lanePolarity_[channel] = button.get();
      add_child(std::move(button));
    }
  }

  void addLanePanControls(std::function<void(std::size_t, float)> change,
                          std::function<void(bool)> link, std::function<void()> swap) {
    constexpr const char* names[]{"Pan L", "Pan R"};
    for (std::size_t channel = 0; channel < lanePanKnobs_.size(); ++channel) {
      auto knob = std::make_unique<FaceplateKnob>(names[channel], 36, true, true);
      bindFaceplateHint(*knob, names[channel]);
      knob->set_default_value(static_cast<float>(channel));
      knob->set_visible(false);
      knob->on_change = [change, channel](float position) { change(channel, position); };
      lanePanKnobs_[channel] = knob.get();
      add_child(std::move(knob));
    }
    auto button = std::make_unique<LaneToggleButton>("↔");
    button->set_label("Link lane pan");
    bindFaceplateHint(*button, "Link lane pan");
    button->set_visible(false);
    button->on_toggle = std::move(link);
    lanePanLink_ = button.get();
    add_child(std::move(button));
    laneSwap_ = &addAction("Swap left and right lanes", std::move(swap));
    laneSwap_->set_visible(false);
  }

  void setLanePan(bool visible, bool enabled, const LanePan& pan) {
    if (!lanePanLink_) return;
    lanePanLink_->set_visible(visible && enabled);
    laneSwap_->set_visible(visible && enabled);
    const bool monoSum = visible && !enabled;
    if (monoLaneSum_ != monoSum) {
      monoLaneSum_ = monoSum;
      request_repaint();
    }
    lanePanLink_->set_on(pan.linked);
    for (std::size_t channel = 0; channel < lanePanKnobs_.size(); ++channel) {
      auto* knob = lanePanKnobs_[channel];
      knob->set_visible(visible);
      knob->set_enabled(enabled);
      knob->set_opacity(enabled ? 1.f : .4f);
      knob->set_value(pan.position[channel]);
    }
  }

  void addLaneSoloControls(std::function<void(std::size_t, bool)> change) {
    constexpr const char* labels[]{"Solo left lane", "Solo right lane"};
    for (std::size_t channel = 0; channel < laneSolo_.size(); ++channel) {
      auto button = std::make_unique<LaneToggleButton>("S");
      button->set_label(labels[channel]);
      bindFaceplateHint(*button, labels[channel]);
      button->set_visible(false);
      button->on_toggle = [change, channel](bool solo) { change(channel, solo); };
      laneSolo_[channel] = button.get();
      add_child(std::move(button));
    }
  }

  void setLaneSolo(bool visible, std::array<bool, 2> solo) {
    for (std::size_t channel = 0; channel < laneSolo_.size(); ++channel) {
      if (auto* button = laneSolo_[channel]) {
        button->set_visible(visible);
        button->set_on(solo[channel]);
      }
    }
  }

  void setLanePolarity(bool visible, std::array<bool, 2> inverted) {
    for (std::size_t channel = 0; channel < lanePolarity_.size(); ++channel) {
      auto* button = lanePolarity_[channel];
      if (!button) continue;
      button->set_visible(visible);
      button->set_on(inverted[channel]);
    }
  }

  void addAlignControls(std::function<void(bool)> power, std::function<void(float)> offset) {
    alignAdvert_ = &addAction("Enable Align", [power] { power(true); });
    alignPower_ = &addPower("Align enabled", 763);
    alignPower_->on_toggle = std::move(power);
    alignOffset_ = &addKnob("Align", 719, false, 48, true);
    alignOffset_->on_change = std::move(offset);
    alignOffset_->set_default_value(.5f);
    alignOffset_->set_format([](float value) {
      return std::to_string(std::lround((2 * value - 1) * 24)) + " ms";
    });
    setAlignState(false, false, .5f);
  }

  void setAlignState(bool available, bool enabled, float offset) {
    if (!alignAdvert_) return;
    if (alignAvailable_ != available || alignEnabled_ != enabled) request_repaint();
    alignAvailable_ = available;
    alignEnabled_ = enabled;
    alignAdvert_->set_visible(available && !enabled);
    alignPower_->set_visible(available && enabled);
    alignOffset_->set_visible(available && enabled);
    alignPower_->set_on(enabled);
    alignOffset_->set_value(offset);
  }

  struct PitchControls {
    vellum::view::Knob* semitones;
    vellum::view::ToggleButton* power;
    vellum::view::ToggleButton* step;
    vellum::view::Knob* tonality;
    vellum::view::Knob* buffer;
    vellum::view::Knob* mix;
  };

  PitchControls addPitchControls() {
    pitchDismiss_ = &addAction("Close Pitch controls", [this] { setPitchDeck(false); });
    auto backdrop = std::make_unique<PitchDeckBackground>();
    pitchPanel_ = backdrop.get();
    add_child(std::move(backdrop));
    auto step = std::make_unique<PitchStepButton>();
    step->set_label("Step");
    bindFaceplateHint(*step, "Step pitch changes");
    pitchViews_ = {&addKnob("Pitch", 253, false, 36, true), &addPower("Pitch enabled", 291),
                   step.get(), addDeckKnob("Tonality"), addDeckKnob("Buffer"), addDeckKnob("Mix")};
    add_child(std::move(step));
    pitchViews_.semitones->set_default_value(.5f);
    pitchViews_.semitones->set_format([](float value) {
      return std::to_string(std::lround((value - .5f) * 48)) + " st";
    });
    pitchViews_.tonality->set_default_value(1.f);
    pitchViews_.tonality->set_format([](float value) {
      return value >= 1.f ? std::string("Off") : std::to_string(std::lround(1000 * std::pow(20.f, value))) + " Hz";
    });
    pitchViews_.buffer->set_range(0, 3, 1);
    pitchViews_.buffer->set_default_value(1.f / 3.f);
    pitchViews_.buffer->set_format([](float value) {
      constexpr int ms[] = {20, 30, 40, 60};
      return std::to_string(ms[std::lround(value * 3)]) + " ms";
    });
    pitchViews_.mix->set_default_value(1.f);
    pitchViews_.semitones->on_context_menu = pitchViews_.power->on_context_menu =
        [this](vellum::view::Point) { setPitchDeck(!pitchDeckOpen_); };
    pitchViews_.semitones->set_visible(false);
    pitchViews_.power->set_visible(false);
    setPitchDeck(false);
    return pitchViews_;
  }

  void setPitchFaceplate(bool visible, bool enabled, bool stepped, bool gateVisible) {
    if (!pitchDismiss_) return;
    if (pitchVisible_ != visible || pitchWithGate_ != gateVisible) invalidate_layout();
    pitchVisible_ = visible;
    pitchWithGate_ = gateVisible;
    pitchViews_.semitones->set_visible(visible);
    pitchViews_.power->set_visible(visible);
    if (!visible && pitchDeckOpen_) setPitchDeck(false);
    if (pitchPowered_ != enabled) {
      pitchPowered_ = enabled;
      pitchViews_.semitones->set_opacity(enabled ? 1.f : .4f);
    }
    if (pitchStepped_ != stepped) {
      pitchStepped_ = stepped;
      pitchViews_.semitones->set_range(-24, 24, stepped ? 1 : 0);
    }
  }

  void setSpreadEnabled(bool enabled) {
    if (!spreadAdvert_ || spreadEnabled_ == enabled) return;
    const bool transferFocus = spreadAvailable_ &&
        (enabled ? spreadAdvert_->has_focus() : spreadViews_.power->has_focus());
    spreadEnabled_ = enabled;
    spreadViews_.power->set_on(enabled);
    updateSpreadVisibility();
    if (transferFocus) {
      auto* focus = enabled ? static_cast<vellum::view::View*>(spreadViews_.power) : spreadAdvert_;
      focus->set_focus(true);
      focus->claim_input_focus();
    }
  }

  void setSpreadAvailable(bool stereoOutput, bool branched) {
    const bool available = stereoOutput && !branched;
    if (!spreadAdvert_ || (spreadAvailable_ == available && branchedImage_ == branched)) return;
    spreadAvailable_ = available;
    branchedImage_ = branched;
    if (!available) spreadDeckOpen_ = false;
    if (branched) spreadAdvert_->set_hovered(false);
    const char* hint = !stereoOutput && !branched ? "Spread unavailable. Requires stereo output" : "Enable Spread";
    spreadAdvert_->set_access_label(hint);
    spreadAdvert_->set_access_disabled(available ? "" : "true");
    bindFaceplateHint(*spreadAdvert_, hint);
    // TextButton and View separately gate button activation and tree input.
    spreadAdvert_->set_enabled(available);
    for (auto* view : {static_cast<vellum::view::View*>(spreadAdvert_),
                       static_cast<vellum::view::View*>(spreadViews_.offset),
                       static_cast<vellum::view::View*>(spreadViews_.power)}) {
      view->set_enabled(available);
    }
    updateSpreadVisibility();
  }

  void setSpreadEligibility(std::function<bool()> eligibility) {
    spreadEligibility_ = std::move(eligibility);
  }

  void setMeterPeaks(float input, float output, float seconds) {
    setMeterPeaks(input, output, 0, false, seconds);
  }

  void setMeterPeaks(float input, float left, float right, bool stereo, float seconds) {
    if (stereoMeters_ != stereo) {
      stereoMeters_ = stereo;
      outputRightMeter_ = {};
      outputRightClip_->set_visible(false);
      outputClip_->set_access_label(stereo ? "Clear left output clipping" : "Clear output clipping");
      invalidate_layout();
      request_repaint();
    }
    const auto update = [this, seconds](Meter& meter, View& clip, float x, float peak) {
      const float db = peak > .001f ? 20.0f * std::log10(peak) : -61.0f;
      meter.db = std::max(db, meter.db - 42.0f * seconds);
      const int dots = std::clamp(static_cast<int>(std::floor((meter.db + 60.0f) * meterSteps / 60.0f)) + 1,
                                  0, meterSteps);
      if (dots != meter.dots) {
        const int previous = std::exchange(meter.dots, dots);
        repaintMeterDots(x, std::min(dots, previous), std::max(dots, previous) - 1);
      }
      if (peak >= 1 && !meter.clipped) {
        meter.clipped = true;
        clip.set_visible(true);
        repaintMeterDots(x, meterSteps, meterSteps);
      }
    };
    update(inputMeter_, *inputClip_, inputMeterX, input);
    update(outputMeter_, *outputClip_, stereo ? outputMeterLeftX : outputMeterX, left);
    if (stereo) update(outputRightMeter_, *outputRightClip_, outputMeterRightX, right);
  }

  void setBlockMeterPeaks(float input, float output, float seconds) {
    const auto update = [this, seconds](Meter& meter, float x, float peak) {
      const float db = peak > .001f ? 20.0f * std::log10(peak) : -61.0f;
      meter.db = std::max(db, meter.db - 42.0f * seconds);
      const int dots = std::clamp(static_cast<int>(std::floor((meter.db + 60.0f) * blockMeterSteps / 60.0f)) + 1,
                                  0, blockMeterSteps + 1);
      if (dots == meter.dots) return;
      meter.dots = dots;
      const auto fit = fitWindow();
      request_repaint({fit.left + (x - 4) * fit.scale,
                       (blockMeterTop + fit.stretch / 2 - 4) * fit.scale,
                       8 * fit.scale, (blockMeterPitch * blockMeterSteps + 8) * fit.scale});
    };
    update(blockInputMeter_, 147, input);
    update(blockOutputMeter_, 877, output);
  }

  void resetBlockMeters() {
    blockInputMeter_ = {};
    blockOutputMeter_ = {};
    if (detail_) request_repaint();
  }

  void setGpuPreference(bool requested, std::string text, std::string summary, bool available,
                        std::string_view unavailableHint = {}) {
    gpu_->set_enabled(available);
    const std::string_view hint = unavailableHint.empty() ? std::string_view(gpu_->label()) : unavailableHint;
    if (gpu_->access_label() != hint) {
      gpu_->set_access_label(std::string(hint));
      bindFaceplateHint(*gpu_, std::string(hint));
    }
    if (gpuRequested_ == requested && gpuText_ == text && gpuSummary_ == summary &&
        gpuAvailable_ == available) return;
    gpuAvailable_ = available;
    gpuRequested_ = requested;
    gpuText_ = std::move(text);
    gpuSummary_ = std::move(summary);
    repaintFooter();
  }

  void setCpuLoad(float percent) {
    char text[24];
    std::snprintf(text, sizeof(text), "CPU %.1f%%", percent);
    if (cpuText_ == text) return;
    cpuText_ = text;
    if (showInfoBar_) repaintFooter();
  }

  void setInfoBarVisible(bool visible) {
    if (showInfoBar_ == visible) return;
    showInfoBar_ = visible;
    repaintFooter();
  }

  void setNotice(std::string text) {
    if (notice_ == text) return;
    notice_ = std::move(text);
    request_repaint();
  }

  bool owns_child_layout() const override { return true; }

  void layout_children() override {
    PULP_TRACE_SCOPE_NAMED("render", "tone3000_main_layout");
    const auto fit = fitWindow();
    gallery_->setDesignScale(fit.scale);
    const float galleryHeight = gallery_->designHeight();
    const float galleryTop = 153 + (ChainGallery::height - galleryHeight + fit.stretch) / 2;
    const float panRailWidth = galleryHeight == ChainGallery::stereoHeight ? 57.0f : 0.0f;
    position(*gallery_, fit, 114 + panRailWidth, galleryTop, ChainGallery::width - panRailWidth, galleryHeight);
    gallery_->layout_children_if_needed();
    for (std::size_t channel = 0; channel < lanePolarity_.size(); ++channel) {
      const float y = 194 + 196 * channel + fit.stretch / 2;
      if (auto* button = lanePolarity_[channel]) position(*button, fit, 109, y, 21, 20);
      if (auto* button = laneSolo_[channel]) position(*button, fit, 90, y, 19, 20);
      if (auto* knob = lanePanKnobs_[channel])
        position(*knob, fit, 75, 118 + 196 * channel + fit.stretch / 2, 70, 75);
    }
    if (lanePanLink_) {
      position(*lanePanLink_, fit, 84, 254 + fit.stretch / 2, 26, 26);
      position(*laneSwap_, fit, 110, 254 + fit.stretch / 2, 26, 26);
    }
    for (const auto& knob : knobs_) {
      if (knob.detail) {
        // The secondary face is 36 px across and shares the trim rail's centerline.
        constexpr float paintWidth = 70.0f * 36.0f / 48.0f;
        constexpr float paintTop = 413.0f - 30.0f * paintWidth / 70.0f;
        const float center = knob.center == 817 ? knob.center - normalizeRailWidth() : knob.center;
        position(*knob.view, fit, center - paintWidth / 2, paintTop + fit.stretch / 2,
                 paintWidth, 46);
      } else {
        position(*knob.view, fit, effectKnobX(knob.center) - 35, 483 + fit.stretch, 70, 85);
      }
    }
    for (const auto& power : powerButtons_)
      position(*power.view, fit, effectPowerX(power.center) - 10, 512 + fit.stretch, 20, 20);
    if (alignAdvert_)
      position(*alignAdvert_, fit, effectKnobX(719) - 74, 498 + fit.stretch, 148, 48);
    if (spreadAdvert_) {
      const float stretch = fit.stretch;
      position(*spreadAdvert_, fit, effectKnobX(707) - 74, 509 + stretch, 148, 25);
      position(*spreadDismiss_, fit, 0, 0, designWidth, 398 + stretch);
      position(*spreadViews_.wobble, fit, 706, 395 + stretch, 70, 85);
      position(*spreadViews_.crossover, fit, 806, 395 + stretch, 70, 85);
      position(*spreadViews_.wobblePower, fit, 765, 421 + stretch, 20, 20);
      position(*spreadViews_.crossoverPower, fit, 865, 421 + stretch, 20, 20);
      position(*spreadViews_.diffusePower, fit, 931, 421 + stretch, 20, 20);
    }
    if (pitchDismiss_) {
      const float x = effectKnobX(253);
      const float stretch = fit.stretch;
      position(*pitchDismiss_, fit, 0, 0, designWidth, 410 + stretch);
      position(*pitchPanel_, fit, x - 18, 410 + stretch, 334, 85);
      position(*pitchViews_.step, fit, x + 12, 442 + stretch, 39, 20);
      position(*pitchViews_.tonality, fit, x + 68, 407 + stretch, 70, 85);
      position(*pitchViews_.buffer, fit, x + 150, 407 + stretch, 70, 85);
      position(*pitchViews_.mix, fit, x + 232, 407 + stretch, 70, 85);
    }
    if (detail_) {
      const float stretch = fit.stretch / 2;
      position(*detailBack_, fit, 106, 82, 29, 32);
      position(*detailBypass_, fit, 122, 130 + stretch, 35, 38);
      position(*detailPrevious_, fit, 201, 395 + stretch, 20, 36);
      position(*detailNext_, fit, 652 - normalizeRailWidth(), 395 + stretch, 20, 36);
      position(*detailModel_, fit, 231, 395 + stretch, 411 - normalizeRailWidth(), 36);
      if (modelPickerOpen()) {
        modelPickerDismiss_->set_bounds(local_bounds());
        modelPicker_->setDesignScale(fit.scale);
        const auto height = modelPicker_->designHeight();
        position(*modelPicker_, fit, 189, 391 + stretch - height,
                 586 - normalizeRailWidth(), height);
        modelPicker_->layout_children_if_needed();
      }
      if (detailLite_) position(*detailLite_, fit, 157, 137 + stretch, 34, 24);
      if (detailFull_) position(*detailFull_, fit, 191, 137 + stretch, 35, 24);
      if (detailTierLabel_) position(*detailTierLabel_, fit, 157, 137 + stretch, 69, 24);
      if (detailNormalize_) position(*detailNormalize_, fit, 827, 402 + stretch, 24, 23);
      position(*detailReplace_, fit, 824, 130 + stretch, 34, 38);
      position(*detailRemove_, fit, 870, 130 + stretch, 31, 38);
      if (detailShare_) position(*detailShare_, fit, 780, 130 + stretch, 34, 38);
      if (detailInfo_) position(*detailInfo_, fit, 736, 130 + stretch, 34, 38);
      if (detailInfoSignIn_) position(*detailInfoSignIn_, fit, 565, 413 + stretch, 78, 36);
      if (infoScroll_ && infoScroll_->visible()) {
        const float width = 581 * fit.scale;
        infoDescription_->set_font_size(14 * fit.scale);
        infoDescription_->set_line_clamp(0);
        const float fullHeight = infoDescription_->measured_height(width);
        const float collapsedHeight = 57 * fit.scale;
        const bool expandable = fullHeight > collapsedHeight;
        infoDescription_->set_line_clamp(expandable && !infoExpanded_ ? 3 : 0);
        const float height = infoDescription_->measured_height(width);
        position(*infoScroll_, fit, 313, 357 + stretch, 581, expandable ? 57 : 88);
        infoDescription_->set_bounds({0, 0, width, height});
        infoScroll_->set_content_size({width, height});
        detailInfoMore_->set_visible(expandable);
        position(*detailInfoMore_, fit, 313, 420 + stretch, 66, 24);
      }
      if (detailEq_) {
        const float shift = detail_->catalogToneId ? 88 : 0;
        position(*detailEq_, fit, 781 - shift, 130 + stretch, 34, 38);
        position(*eqPower_, fit, 543 - shift, 135 + stretch, 26, 27);
        position(*eqPre_, fit, 580 - shift, 135 + stretch, 36, 27);
        position(*eqReset_, fit, 624 - shift, 135 + stretch, 55, 27);
        position(*eqMode_, fit, 712 - shift, 135 + stretch, 56, 27);
        position(*eqType_, fit, 152, 137 + stretch, 65, 24);
        position(*eqQ_, fit, 373, 139 + stretch, 62, 20);
        position(*eqCurveInput_, fit, eqPlotX, eqPlotY + stretch, eqPlotWidth, eqPlotHeight);
        for (std::size_t i = 0; i < eqGains_.size(); ++i)
          position(*eqGains_[i], fit, 180 + 127.5f * i, 196 + stretch, 26, 226);
      }
    }
    if (presetBrowse_) {
      position(*presetPrevious_, fit, 319, 14, 22, 36);
      position(*presetBrowse_, fit, 341, 14, 150, 36);
      position(*presetNext_, fit, 491, 14, 22, 36);
      position(*presetSave_, fit, 525, 18, 28, 28);
    }
    if (headerMenu_ && headerMenu_->visible()) {
      headerDismiss_->set_bounds(local_bounds());
      const float rowHeight = headerDesignRowHeight_ * fit.scale;
      auto& rows = headerScroll_->content();
      const auto count = rows.child_count() - (accountRow_ && !accountRow_->visible() ? 1u : 0u);
      if (headerRowHeight_ != rowHeight) {
        headerRowHeight_ = rowHeight;
        for (std::size_t i = 0; i < rows.child_count(); ++i)
          rows.child_at(i)->flex().preferred_height = rowHeight;
        headerScroll_->setRows(count, rowHeight);
      }
      headerMenu_->flex().padding = headerMenuPadding_ * fit.scale;
      position(*headerMenu_, fit, headerMenuLeft_, headerMenuTop_, headerMenuWidth_,
               2 * headerMenuPadding_ + headerDesignRowHeight_ *
                   std::min<std::size_t>(11, count));
      headerMenu_->layout_children_if_needed();
    }
    if (tunerButton_) {
      position(*tunerButton_, fit, 749, 18, 28, 28);
      position(*tunerMute_, fit, 939, 78, 30, 32);
      position(*tunerClose_, fit, 975, 78, 30, 32);
    }
    position(*resetRig_, fit, 561, 18, 28, 28);
    if (undo_) {
      position(*undo_, fit, 817, 18, 28, 28);
      position(*redo_, fit, 861, 18, 28, 28);
    }
    position(*account_, fit, 929, 12, 71, 40);
    position(*cpu_, fit, 897, coreHeight + fit.stretch + 5, 50, 26);
    position(*gpu_, fit, 947, coreHeight + fit.stretch + 5, 50, 26);
    position(*inputClip_, fit, 47, 91 + fit.stretch / 2, 16, 16);
    position(*outputClip_, fit, stereoMeters_ ? outputMeterLeftX - 5 : outputMeterX - 8,
             91 + fit.stretch / 2, stereoMeters_ ? 10 : 16, 16);
    position(*outputRightClip_, fit, outputMeterRightX - 5, 91 + fit.stretch / 2, 10, 16);
  }

  void paint(vellum::canvas::Canvas& canvas) override {
    PULP_TRACE_SCOPE_NAMED("render", "tone3000_main_paint");
    using vellum::canvas::Color;
    const auto fit = fitWindow();
    const auto area = local_bounds();
    canvas.set_fill_color(Color::rgba(0, 0, 0, 1));
    canvas.fill_rect(0, 0, area.width, area.height);
    canvas.save();
    canvas.translate(fit.left, 0);
    canvas.scale(fit.scale, fit.scale);
    canvas.clip_rect(0, 0, designWidth, designHeight + fit.stretch);

    {
      PULP_TRACE_SCOPE_NAMED("render", "tone3000_draw_logo");
      canvas.draw_svg(editorLogo, 24, 20, 160, 24.38f);
    }
    canvas.set_fill_color(Color::rgba(43 / 255.f, 43 / 255.f, 46 / 255.f, 1));
    canvas.fill_rounded_rect(315, 14, 202, 36, 8);
    {
      PULP_TRACE_SCOPE_NAMED("render", "tone3000_draw_preset_header");
      paintPresetBar(canvas);
    }
    label(canvas, "+", 568, 39, 20);
    paintAccountButton(canvas);
    separator(canvas, 63);
    if (tunerButton_) paintTunerButton(canvas);
    if (undo_) {
      paintHistoryArrow(canvas, 831, 1.0f, canUndo_);
      paintHistoryArrow(canvas, 875, -1.0f, canRedo_);
    }
    if (tunerVisible_) {
      paintTuner(canvas, fit.stretch / 2);
    } else if (detail_) {
      paintDetail(canvas, fit.stretch / 2);
    } else if (gallery_->designHeight() == ChainGallery::height) {
      label(canvas, "SIGNAL CHAIN", 114, 104, 16, "monospace");
    }

    if (!tunerVisible_) {
      drawMeter(canvas, inputMeter_, inputMeterX, 42, meterTop + fit.stretch / 2);
      const float meterY = meterTop + fit.stretch / 2;
      drawMeter(canvas, outputMeter_, stereoMeters_ ? outputMeterLeftX : outputMeterX, 996, meterY);
      if (stereoMeters_)
        drawMeterDots(canvas, outputRightMeter_, outputMeterRightX, meterY, meterSteps, meterPitch, 3, true);
    }
    const float plateTop = 470 + fit.stretch;
    canvas.set_fill_color(Color::rgba(28 / 255.f, 28 / 255.f, 30 / 255.f, 1));
    canvas.fill_rect(0, plateTop, designWidth, 108);
    separator(canvas, plateTop);
    if (spreadAdvert_) paintSpread(canvas, fit.stretch);
    if (alignAvailable_ && !alignEnabled_) paintAlign(canvas, fit.stretch);
    if (laneSwap_ && laneSwap_->visible()) label(canvas, "⇅", 118, 272 + fit.stretch / 2, 16, "sans-serif");
    if (monoLaneSum_) label(canvas, "MONO", 90, 272 + fit.stretch / 2, 12, "sans-serif");
    separator(canvas, coreHeight + fit.stretch);
    paintAudioFooter(canvas, coreHeight + fit.stretch);
    paintNotice(canvas, plateTop - 24);
    canvas.restore();
  }

private:
  friend struct MainScreenTestAccess;
  vellum::view::Knob* addDeckKnob(const char* name) {
    auto knob = std::make_unique<FaceplateKnob>(name, 36, true);
    bindFaceplateHint(*knob, name);
    auto* view = knob.get();
    add_child(std::move(knob));
    return view;
  }

  float effectKnobX(float base) const {
    if (!pitchVisible_) return base;
    if (!pitchWithGate_) return base == 253 ? 185 : base;
    switch (static_cast<int>(base)) {
      case 185: return 163;
      case 345: return 391;
      case 417: return 463;
      case 489: return 535;
      case 707: return 730;
      default: return base;
    }
  }

  float effectPowerX(float base) const {
    if (!pitchVisible_) return base;
    if (!pitchWithGate_) return base == 291 ? 223 : base;
    switch (static_cast<int>(base)) {
      case 223: return 201;
      case 534: return 579;
      case 751: return 774;
      default: return base;
    }
  }

  void setPitchDeck(bool open) {
    if (open && spreadDeckOpen_) setSpreadDeck(false);
    pitchDeckOpen_ = open;
    pitchDismiss_->set_visible(open);
    pitchPanel_->set_visible(open);
    pitchViews_.step->set_visible(open);
    for (auto* knob : {pitchViews_.tonality, pitchViews_.buffer, pitchViews_.mix})
      knob->set_visible(open);
    request_repaint();
  }

  void setSpreadDeck(bool open) {
    if (open && (!spreadAvailable_ || (spreadEligibility_ && !spreadEligibility_()))) return;
    if (open && pitchDeckOpen_) setPitchDeck(false);
    spreadDeckOpen_ = open;
    updateSpreadVisibility();
  }

  void updateSpreadVisibility() {
    const auto show = [](vellum::view::View& view, bool visible, bool interactive = true) {
      if ((!visible || !interactive) && view.has_focus()) {
        view.set_focus(false);
        view.release_input_focus();
      }
      view.set_visible(visible);
    };
    const bool active = spreadEnabled_ && spreadAvailable_;
    show(*spreadAdvert_, !branchedImage_ && !active, spreadAvailable_);
    show(*spreadViews_.offset, active);
    show(*spreadViews_.power, active);
    show(*spreadViews_.balance, branchedImage_ || active);
    for (auto* view : {spreadViews_.wobble, spreadViews_.crossover})
      show(*view, spreadDeckOpen_);
    for (auto* view : {spreadViews_.wobblePower, spreadViews_.crossoverPower, spreadViews_.diffusePower})
      show(*view, spreadDeckOpen_);
    show(*spreadDismiss_, spreadDeckOpen_);
    request_repaint();
  }

  void paintAlign(vellum::canvas::Canvas& canvas, float stretch) {
    const float x = effectKnobX(719);
    const float y = 522 + stretch;
    canvas.set_stroke_color(vellum::canvas::Color::rgba(1, 1, 1, 1));
    canvas.set_line_width(1);
    canvas.stroke_rounded_rect(x - 73.5f, y - 23.5f, 147, 47, 23.5f);
    canvas.set_fill_color(vellum::canvas::Color::rgba(1, 1, 1, 1));
    canvas.set_text_align(vellum::canvas::TextAlign::center);
    canvas.set_font("sans-serif", 12);
    canvas.fill_text("ALIGN", x, y + 4);
    constexpr auto arrows = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 10"><path d="M7 3l14 2-14 2zM93 3l-14 2 14 2z" fill="none" stroke="#fff" stroke-width="1"/></svg>)svg";
    canvas.draw_svg(arrows, x - 50, y - 5, 100, 10);
  }

  void paintSpread(vellum::canvas::Canvas& canvas, float stretch) {
    if (branchedImage_) return;
    using vellum::canvas::Color;
    if (spreadAdvert_->visible()) {
      const float x = effectKnobX(707);
      canvas.set_stroke_color(Color::rgba(1, 1, 1, spreadAvailable_ ? 1.f : .4f));
      canvas.set_line_width(1);
      canvas.stroke_rounded_rect(x - 73.5f, 509.5f + stretch, 147, 24, 12);
      canvas.set_text_align(vellum::canvas::TextAlign::center);
      if (spreadAvailable_) {
        canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
        canvas.set_font("sans-serif", 12);
        canvas.fill_text("SPREAD", x, 526 + stretch);
        constexpr auto arrows = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 10"><path d="M20 2 2 5l18 3zM80 2l18 3-18 3z" fill="none" stroke="#fff" stroke-width="1.15"/></svg>)svg";
        canvas.draw_svg(arrows, x - 50, 517 + stretch, 100, 10);
      } else {
        canvas.set_fill_color(Color::rgba(.68f, .68f, .70f, 1));
        canvas.set_font("sans-serif", 11);
        canvas.fill_text("SPREAD · STEREO ONLY", x, 526 + stretch);
      }
    }
    if (!spreadDeckOpen_) return;
    paintDeckBackground(canvas, 628, 398 + stretch, 371);
    canvas.set_fill_color(Color::rgba(.59f, .59f, .62f, 1));
    canvas.set_text_align(vellum::canvas::TextAlign::center);
    canvas.set_font("sans-serif", 14);
    canvas.fill_text("Diffuse", 941, 470 + stretch);
  }

  static void paintDeckBackground(vellum::canvas::Canvas& canvas, float x, float y, float width) {
    using vellum::canvas::Color;
    canvas.set_fill_color(Color::rgba(.086f, .086f, .094f, 1));
    canvas.fill_rounded_rect(x, y, width, 85, 14);
    canvas.set_stroke_color(Color::rgba(.24f, .24f, .25f, 1));
    canvas.set_line_width(1);
    canvas.stroke_rounded_rect(x + .5f, y + .5f, width - 1, 84, 13);
  }

  void bindFaceplateHint(vellum::view::View& view, std::string label) {
    if (label.empty()) return;
    const auto activeLabel = label;
    view.on_hover_enter = [this, label = std::move(label)] {
      faceplateHint_ = label;
      if (showInfoBar_) repaintFooter();
    };
    view.on_hover_leave = [this] {
      faceplateHint_.clear();
      if (showInfoBar_) repaintFooter();
    };
    if (view.is_hovered()) {
      faceplateHint_ = activeLabel;
      if (showInfoBar_) repaintFooter();
    }
  }

  void repaintFooter() {
    const auto fit = fitWindow();
    request_repaint({fit.left, (coreHeight + fit.stretch) * fit.scale,
                     designWidth * fit.scale, hintHeight * fit.scale});
  }

  void paintPresetBar(vellum::canvas::Canvas& canvas) {
    using vellum::canvas::Color;
    canvas.save();
    canvas.clip_rect(344, 14, 144, 36);
    canvas.set_text_align(vellum::canvas::TextAlign::center);
    canvas.set_font("sans-serif", 14);
    canvas.set_fill_color(hasActivePreset_ ? Color::rgba(1, 1, 1, 1)
                                          : Color::rgba(141 / 255.f, 141 / 255.f, 147 / 255.f, 1));
    {
      PULP_TRACE_SCOPE_NAMED("render", "tone3000_draw_preset_name");
      canvas.fill_text(presetName_, 416, 37);
    }
    canvas.restore();

    canvas.set_line_width(1.25f);
    const float brightness = hasPresets_ ? .9f : .56f;
    canvas.set_stroke_color(Color::rgba(brightness, brightness, brightness, 1));
    canvas.stroke_line(332, 28, 328, 32);
    canvas.stroke_line(328, 32, 332, 36);
    canvas.stroke_line(500, 28, 504, 32);
    canvas.stroke_line(504, 32, 500, 36);
    canvas.set_stroke_color(Color::rgba(.94f, .94f, .96f, 1));
    canvas.stroke_rounded_rect(532, 25, 14, 14, 2);
    canvas.stroke_rect(535, 33, 7, 6);
    canvas.stroke_line(535, 28, 540, 28);
  }

  void paintNotice(vellum::canvas::Canvas& canvas, float bottom) {
    if (notice_.empty()) return;
    using vellum::canvas::Color;
    canvas.save();
    canvas.set_font("sans-serif", 16);
    const float width = std::min(designWidth - 48.0f, canvas.measure_text(notice_) + 48.0f);
    const float left = (designWidth - width) / 2;
    canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
    canvas.fill_rounded_rect(left, bottom - 44, width, 44, 16);
    canvas.clip_rect(left + 24, bottom - 44, width - 48, 44);
    canvas.set_fill_color(Color::rgba(0, 0, 0, 1));
    canvas.set_text_align(vellum::canvas::TextAlign::center);
    canvas.fill_text(notice_, designWidth / 2, bottom - 16);
    canvas.restore();
  }

  void paintAudioFooter(vellum::canvas::Canvas& canvas, float top) {
    using vellum::canvas::Color;
    canvas.save();
    canvas.clip_rect(24, top + 1, 858, hintHeight - 1);
    canvas.set_fill_color(Color::rgba(.59f, .59f, .62f, 1));
    canvas.set_text_align(vellum::canvas::TextAlign::right);
    canvas.set_font("sans-serif", 12);
    if (showInfoBar_) canvas.fill_text(cpuText_, 880, top + 23);
    canvas.save();
    const float width = showInfoBar_ ? 460 : 550;
    canvas.clip_rect(330, top + 1, width, hintHeight - 1);
    // A right-aligned label otherwise loses its engine name as the counters grow.
    const auto& label = canvas.measure_text(gpuText_) > width ? gpuSummary_ : gpuText_;
    canvas.fill_text(label, 330 + width, top + 23);
    canvas.restore();
    if (showInfoBar_ && !faceplateHint_.empty()) {
      canvas.clip_rect(24, top + 1, 300, hintHeight - 1);
      canvas.set_text_align(vellum::canvas::TextAlign::left);
      canvas.fill_text(faceplateHint_, 24, top + 23);
    }
    canvas.restore();

    canvas.set_fill_color(Color::rgba(.10f, .10f, .11f, 1));
    canvas.fill_rounded_rect(897, top + 5, 100, 26, 13);
    canvas.set_fill_color(Color::rgba(.24f, .24f, .25f, 1));
    canvas.fill_rounded_rect(gpuRequested_ ? 947 : 899, top + 7, 48, 22, 11);
    canvas.set_fill_color(Color::rgba(.9f, .9f, .92f, 1));
    canvas.set_text_align(vellum::canvas::TextAlign::center);
    canvas.set_font("sans-serif", 12);
    canvas.fill_text("CPU", 922, top + 22);
    if (!gpuAvailable_) canvas.set_fill_color(Color::rgba(.45f, .45f, .48f, 1));
    canvas.fill_text("GPU", 972, top + 22);
  }

  static void paintHistoryArrow(vellum::canvas::Canvas& canvas, float x, float direction, bool enabled) {
    const auto alpha = enabled ? 1.0f : .45f;
    canvas.set_stroke_color(vellum::canvas::Color::rgba(1, 1, 1, alpha));
    canvas.set_line_width(1.5f);
    const auto point = [=](float dx, float y) -> vellum::canvas::Point2D { return {x + dx * direction, y}; };
    const vellum::canvas::Point2D arrow[] = {point(-2, 26), point(-6, 30), point(-2, 34)};
    const vellum::canvas::Point2D tail[] = {
        point(-6, 30), point(1, 30), point(4, 31), point(6, 33),
        point(6, 35), point(4, 37), point(2, 38), point(-1, 38)};
    canvas.stroke_path(arrow, 3);
    canvas.stroke_path(tail, 8);
  }

  void paintTunerButton(vellum::canvas::Canvas& canvas) const {
    using vellum::canvas::Color;
    if (tunerVisible_) {
      canvas.set_fill_color(Color::rgba(.17f, .17f, .18f, 1));
      canvas.fill_rounded_rect(749, 18, 28, 28, 3);
    }
    canvas.set_line_width(1.5f);
    canvas.set_stroke_color(Color::rgba(.94f, .94f, .95f, 1));
    canvas.stroke_line(760, 25, 760, 31);
    canvas.stroke_line(766, 25, 766, 31);
    canvas.stroke_arc(763, 31, 3, 0, 3.14159265f);
    canvas.stroke_line(763, 34, 763, 39);
  }

  void paintTuner(vellum::canvas::Canvas& canvas, float stretch) const {
    using vellum::canvas::Color;
    canvas.set_line_width(1.5f);
    canvas.set_stroke_color(Color::rgba(.94f, .94f, .95f, 1));
    const vellum::canvas::Point2D speaker[] = {
        {946, 91}, {950, 91}, {954, 87}, {954, 101}, {950, 97}, {946, 97}, {946, 91}};
    canvas.stroke_path(speaker, 7);
    if (tunerMuted_) {
      canvas.stroke_line(957, 91, 963, 97);
      canvas.stroke_line(957, 97, 963, 91);
    } else {
      canvas.stroke_arc(953, 94, 5, -.7f, .7f);
      canvas.stroke_arc(953, 94, 9, -.7f, .7f);
    }
    canvas.stroke_line(985, 89, 995, 99);
    canvas.stroke_line(985, 99, 995, 89);
    canvas.save();
    canvas.translate(0, stretch);
    const auto blue = Color::rgba(0, 0, 1, 1);
    const auto yellow = Color::rgba(1, 1, 0, 1);
    const auto red = Color::rgba(1, 0, 0, 1);
    const Color bands[] = {blue, yellow, yellow, red, red, red};
    const int cents = tunerReading_.cents;
    const bool voiced = tunerReading_.frequency > 0;
    constexpr int inTuneCents = 5;
    const bool inTune = voiced && std::abs(cents) <= inTuneCents;
    const int lit = 1 + std::clamp((std::abs(cents) - inTuneCents + 4) / 9, 0, 5);
    for (const int side : {-1, 1}) {
      const int count = !voiced ? 0 : inTune ? 1 : cents * side > 0 ? lit : 0;
      for (int index = 0; index < 6; ++index) {
        const float inner = 512 + side * (92 + 66 * index);
        const float outer = inner + side * 50;
        const vellum::canvas::Point2D points[] = {{outer, 177}, {inner, 207}, {inner, 328}, {outer, 358}};
        canvas.set_fill_color(index < count ? bands[index] : Color::rgba(.11f, .11f, .12f, 1));
        canvas.fill_path(points, 4);
      }
    }
    if (voiced) {
      canvas.set_fill_color(blue);
      const vellum::canvas::Point2D down[] = {{481, 123}, {542, 123}, {512, 176}};
      const vellum::canvas::Point2D up[] = {{481, 411}, {542, 411}, {512, 358}};
      if (inTune || cents > 0) canvas.fill_path(down, 3);
      if (inTune || cents < 0) canvas.fill_path(up, 3);
      constexpr const char* notes[] = {"C", "C♯", "D", "D♯", "E", "F", "F♯", "G", "G♯", "A", "A♯", "B"};
      canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
      canvas.set_text_align(vellum::canvas::TextAlign::center);
      canvas.set_font_full("Arial", 111, 700, 0, 0);
      const std::string name = notes[tunerReading_.note];
      const std::string letter = name.substr(0, 1);
      const float letterWidth = canvas.measure_text(letter);
      canvas.fill_text(letter, 512, 305);
      if (name.size() > 1) {
        canvas.set_text_align(vellum::canvas::TextAlign::left);
        canvas.set_font_full("Arial", 39.2f, 700, 0, 0);
        canvas.fill_text(name.substr(1), 512 + letterWidth / 2, 251.5f);
        canvas.set_text_align(vellum::canvas::TextAlign::center);
      }
      char text[48];
      std::snprintf(text, sizeof(text), "%.1f Hz %+d¢", tunerReading_.frequency, cents);
      canvas.set_fill_color(Color::rgba(141 / 255.f, 141 / 255.f, 147 / 255.f, 1));
      static const bool tunerFontRegistered = vellum::canvas::register_font(
          tone3000_tuner_font::RobotoMono_Regular_ttf,
          tone3000_tuner_font::RobotoMono_Regular_ttf_size, "TONE3000 Roboto Mono");
      canvas.set_font(tunerFontRegistered ? "TONE3000 Roboto Mono" : "monospace", 13);
      canvas.fill_text(text, 512, 330);
    }
    canvas.restore();
  }

  static void paintPowerButton(vellum::canvas::Canvas& canvas, float x, float y, bool enabled) {
    if (!enabled) {
      canvas.set_fill_color(vellum::canvas::Color::rgba(235 / 255.f, 235 / 255.f, 245 / 255.f, .18f));
      canvas.fill_rounded_rect(x - 10, y - 10, 20, 20, 2);
    }
    canvas.draw_svg(enabled ? blockPowerIcon : blockPowerIconBypassed, x - 7, y - 7, 14, 14);
  }

  void paintDetail(vellum::canvas::Canvas& canvas, float stretch) {
    using vellum::canvas::Color;
    label(canvas, "←", 114, 105, 17);
    label(canvas, "BLOCK", 144, 105, 16, "monospace");
    canvas.set_stroke_color(Color::rgba(.21f, .21f, .22f, 1));
    canvas.set_line_width(1);
    canvas.stroke_rounded_rect(112, 126 + stretch, 800, 320, 16);
    canvas.stroke_line(112, 171 + stretch, 912, 171 + stretch);
    paintPowerButton(canvas, 139, 149 + stretch, detail_->enabled);
    paintBlockTier(canvas, stretch);
    paintBlockTools(canvas, stretch);
    if (detail_->catalogToneId) {
      canvas.draw_svg(blockShareIcon, 790, 142 + stretch, 14, 14);
      if (detailInfo_) {
        if (infoVisible_) {
          canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
          canvas.fill_rounded_rect(743, 139 + stretch, 20, 20, 3);
        }
        canvas.draw_svg(infoVisible_ ? blockInfoIconActive : blockInfoIcon, 746, 142 + stretch, 14, 14);
      }
    }
    if (detailEq_) {
      canvas.save();
      if (detail_->catalogToneId) canvas.translate(-88, 0);
      canvas.set_line_width(1);
      if (eqVisible_) {
        canvas.set_fill_color(Color::rgba(.16f, .16f, .17f, 1));
        canvas.fill_rounded_rect(532, 135 + stretch, 288, 28, 14);
        paintPowerButton(canvas, 556, 149 + stretch, detail_->eq.enabled);
        label(canvas, detail_->eq.pre ? "PRE" : "POST", 580, 153 + stretch, 12);
        label(canvas, "Reset", 634, 153 + stretch, 12);
        label(canvas, eqCurveVisible_ ? "Faders" : "Curve", 720, 153 + stretch, 12);
      }
      if (eqVisible_ || detail_->eq.active()) {
        canvas.set_fill_color(eqVisible_ ? Color::rgba(1, 1, 1, 1) : Color::rgba(1, 1, 0, 1));
        canvas.fill_rounded_rect(783, 139 + stretch, 24, 20, 3);
        canvas.set_fill_color(Color::rgba(0, 0, 0, 1));
      } else {
        canvas.set_stroke_color(Color::rgba(.24f, .24f, .25f, 1));
        canvas.stroke_rounded_rect(783.5f, 139.5f + stretch, 23, 19, 2.5f);
        canvas.set_fill_color(Color::rgba(.56f, .56f, .59f, 1));
      }
      canvas.set_text_align(vellum::canvas::TextAlign::center);
      canvas.set_font("monospace", 12);
      canvas.fill_text("EQ", 795, 153 + stretch);
      canvas.restore();
      if (eqVisible_) {
        paintBlockSpectrum(canvas, stretch);
        if (eqCurveVisible_) paintBlockEqCurve(canvas, stretch);
        else paintBlockEq(canvas, stretch);
        return;
      }
    }
    if (infoVisible_) {
      canvas.set_fill_color(Color::rgba(.086f, .086f, .093f, 1));
      canvas.fill_rounded_rect(129, 188 + stretch, 160, 160, 8);
      if (detail_->artwork) detail_->artwork->drawSquare(canvas, 129, 188 + stretch, 160);
      label(canvas, detail_->title, 313, 207 + stretch, 18);
      label(canvas, detail_->gearLabel, 313, 237 + stretch, 14);
      if (infoCounts_) paintBlockInfoCounts(canvas, 313, 258 + stretch);
      if (!infoCreator_.empty()) label(canvas, infoCreator_, 313, 310 + stretch, 14);
      canvas.set_stroke_color(Color::rgba(.24f, .24f, .25f, 1));
      canvas.stroke_line(313, 345 + stretch, 894, 345 + stretch);
      canvas.save();
      canvas.clip_rect(313, 352 + stretch, 581, 84);
      canvas.set_text_align(vellum::canvas::TextAlign::center);
      canvas.set_font("sans-serif", 14);
      canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
      canvas.fill_text(infoMessage_, 604, 391 + stretch);
      canvas.restore();
      if (detailInfoMore_ && detailInfoMore_->visible())
        label(canvas, infoExpanded_ ? "LESS" : "MORE", 315, 437 + stretch, 12);
      if (infoNeedsSignIn_) {
        canvas.fill_rounded_rect(565, 413 + stretch, 78, 36, 18);
        canvas.set_fill_color(Color::rgba(0, 0, 0, 1));
        canvas.fill_text("Log In", 604, 435 + stretch);
      }
      return;
    }
    drawMeterDots(canvas, blockInputMeter_, 147, blockMeterTop + stretch,
                  blockMeterSteps, blockMeterPitch, 2, false);
    drawMeterDots(canvas, blockOutputMeter_, 877, blockMeterTop + stretch,
                  blockMeterSteps, blockMeterPitch, 2, false);

    canvas.set_fill_color(Color::rgba(.086f, .086f, .093f, 1));
    canvas.fill_rounded_rect(189, 188 + stretch, 192, 192, 8);
    bool hasArtwork = false;
    if (detail_->artwork) {
      canvas.save();
      canvas.translate(189, 188 + stretch);
      canvas.clip_path_svg("M8 0H184Q192 0 192 8V184Q192 192 184 192H8Q0 192 0 184V8Q0 0 8 0Z");
      hasArtwork = detail_->artwork->drawSquare(canvas, 0, 0, 192);
      canvas.restore();
    }
    if (!hasArtwork) paintBlockGlyph(canvas, stretch);
    const auto title = detail_->title.empty() ? detail_->type + " block" : detail_->title;
    canvas.save();
    canvas.clip_rect(405, 188 + stretch, 429, 166);
    canvas.set_font_full("sans-serif", 18, 700, 0, 0);
    canvas.set_text_align(vellum::canvas::TextAlign::left);
    canvas.set_fill_color(Color::rgba(.97f, .97f, .98f, 1));
    canvas.fill_text(title, 405, 276 + stretch);
    if (infoCounts_) {
      paintBlockInfoCounts(canvas, 405, 286 + stretch);
    } else {
      float badgeX = 405;
      if (!detail_->gearLabel.empty()) {
        canvas.set_font("sans-serif", 14);
        canvas.set_fill_color(Color::rgba(.56f, .56f, .59f, 1));
        canvas.fill_text(detail_->gearLabel, 405, 306 + stretch);
        badgeX += std::round(canvas.measure_text(detail_->gearLabel)) + 16;
      }
      const float badgeWidth = detail_->type == "IR" ? 27 : 34;
      paintBlockBadge(canvas, detail_->type, badgeX, 292 + stretch, badgeWidth);
      if (detail_->hasModelTiers && !detail_->genericTiers) {
        canvas.draw_svg(blockA2Icon, badgeX + badgeWidth + 10, 292 + stretch, 18, 18);
      }
    }
    canvas.restore();

    const float rail = normalizeRailWidth();
    canvas.set_fill_color(Color::rgba(141 / 255.f, 141 / 255.f, 147 / 255.f, 1));
    canvas.set_text_align(vellum::canvas::TextAlign::center);
    canvas.set_font("sans-serif", 14);
    canvas.fill_text("In", 147, 383 + stretch);
    canvas.fill_text("Mix", 817 - rail, 383 + stretch);
    canvas.fill_text("Out", 876, 383 + stretch);
    canvas.set_text_align(vellum::canvas::TextAlign::left);
    if (rail > 0) {
      if (!detail_->normalized) {
        canvas.set_fill_color(Color::rgba(235 / 255.f, 235 / 255.f, 245 / 255.f, .18f));
        canvas.fill_rounded_rect(829, 403 + stretch, 20, 20, 2);
      }
      canvas.set_stroke_color(detail_->normalized ? Color::rgba(1, 1, 1, 1) : Color::rgba(.56f, .56f, .59f, 1));
      canvas.set_line_width(1.2f);
      canvas.stroke_line(835, 411.25f + stretch, 843, 411.25f + stretch);
      canvas.stroke_line(835, 414.75f + stretch, 843, 414.75f + stretch);
    }
    canvas.set_fill_color(Color::rgba(.17f, .17f, .18f, 1));
    canvas.fill_rounded_rect(189, 395 + stretch, 586 - rail, 36, 8);
    canvas.draw_svg(detail_->canStepModel ? blockPreviousIcon : blockPreviousIconDisabled,
                    201, 403 + stretch, 20, 20);
    canvas.draw_svg(detail_->canStepModel ? blockNextIcon : blockNextIconDisabled,
                    652 - rail, 403 + stretch, 20, 20);
    canvas.set_stroke_color(Color::rgba(84 / 255.0f, 84 / 255.0f, 88 / 255.0f, .65f));
    canvas.set_line_width(1);
    canvas.stroke_line(682.5f - rail, 403 + stretch, 682.5f - rail, 423 + stretch);
    const auto tally = detail_->catalogToneId == 0 ? std::string("1/1")
        : detail_->modelPosition > 0 && detail_->modelCount >= detail_->modelPosition
            ? std::to_string(detail_->modelPosition) + "/" + std::to_string(detail_->modelCount)
            : std::string{};
    canvas.set_font("Arial", 13);
    const float clusterWidth = tally.empty() ? 14.0f : 20.0f + canvas.measure_text(tally);
    const float clusterLeft = 729 - rail - clusterWidth / 2;
    canvas.draw_svg(blockFolderIcon, clusterLeft, 406 + stretch, 14, 14);
    canvas.set_fill_color(Color::rgba(1, 1, 1, .60f));
    canvas.set_text_align(vellum::canvas::TextAlign::left);
    canvas.fill_text(tally, clusterLeft + 20, 418 + stretch);
    canvas.save();
    canvas.clip_rect(231, 395 + stretch, 411 - rail, 36);
    canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
    canvas.set_text_align(vellum::canvas::TextAlign::center);
    canvas.set_font("Arial", 14);
    canvas.fill_text(detail_->model.empty() ? title : detail_->model, 436.5f - rail / 2, 418 + stretch);
    canvas.restore();
  }

  void paintBlockInfoCounts(vellum::canvas::Canvas& canvas, float x, float y) const {
    const std::string* icons[]{&blockDownloadIcon, &blockBookmarkIcon, &blockFolderIcon};
    canvas.set_text_align(vellum::canvas::TextAlign::left);
    canvas.set_font("sans-serif", 14);
    canvas.set_fill_color(vellum::canvas::Color::rgba(141 / 255.0f, 141 / 255.0f, 147 / 255.0f, 1));
    for (std::size_t index = 0; index < infoCounts_->size(); ++index) {
      auto value = std::to_string((*infoCounts_)[index]);
      for (int digit = static_cast<int>(value.size()) - 3; digit > 0; digit -= 3)
        value.insert(static_cast<std::size_t>(digit), ",");
      canvas.draw_svg(*icons[index], x, y, 16, 16);
      canvas.fill_text(value, x + 24, y + 12.5f);
      x += 48 + std::round(canvas.measure_text(value));
    }
  }

  void changeEq(const BlockEqSettings& settings) {
    if (!detail_ || !eqVisible_) return;
    detail_->eq = settings;
    if (eqChange_) eqChange_(settings);
    updateDetailEqControls();
  }

  float normalizeRailWidth() const {
    return detail_ && detail_->showNormalize && !eqVisible_ && !infoVisible_ ? 30.0f : 0.0f;
  }

  void updateBlockOptionControls() {
    if (!detailLite_) return;
    const bool tiers = detail_ && detail_->hasModelTiers && detail_->showTierControls;
    if (!tiers) {
      // Hiding a view does not send a hover-leave. Release its footer
      // hint before relabeling these same buttons for another model.
      cancelTierActions();
      detailLite_->set_hovered(false);
      detailFull_->set_hovered(false);
    }
    detailLite_->set_visible(tiers);
    detailFull_->set_visible(tiers);
    const bool fixed = detail_ && detail_->fixedTier;
    detailTierLabel_->set_visible(fixed);
    if (fixed) {
      const auto label = detail_->fullTier ? "A2-Full quality" : "A2-Lite quality";
      detailTierLabel_->set_text(label);
      detailTierLabel_->set_access_label(label);
    }
    detailNormalize_->set_visible(normalizeRailWidth() > 0);
    detailNormalize_->set_enabled(detail_ && detail_->enabled);
    detailNormalize_->View::set_enabled(detail_ && detail_->enabled);
    if (detail_) {
      const auto labelTier = [this](vellum::view::TextButton& button, const char* label, bool checked) {
        if (button.label() != label) {
          button.set_label(label);
          bindFaceplateHint(button, label);
        }
        button.set_access_checked(checked ? "true" : "false");
      };
      labelTier(*detailLite_, detail_->genericTiers ? "Use minimum size for this block" : "Use A2-Lite for this block",
                !detail_->fullTier && !detail_->intermediateTier);
      labelTier(*detailFull_, detail_->genericTiers ? "Use maximum size for this block" : "Use A2-Full for this block",
                detail_->fullTier);
      detailNormalize_->set_access_checked(detail_->normalized ? "true" : "false");
    }
    invalidate_layout();
  }

  void paintBlockTier(vellum::canvas::Canvas& canvas, float stretch) const {
    if (!detail_->hasModelTiers || (!detail_->showTierControls && !detail_->fixedTier && !detail_->intermediateTier &&
                                    detail_->fullTier == detail_->defaultFullTier))
      return;
    using vellum::canvas::Color;
    const float y = 139 + stretch;
    const bool controls = detail_->showTierControls;
    canvas.save();
    canvas.set_fill_color(Color::rgba(.16f, .16f, .17f, 1));
    canvas.fill_rounded_rect(157, y, controls ? 69 : 37, 20, 4);
    if (controls && !detail_->intermediateTier) {
      canvas.set_fill_color(Color::rgba(.30f, .30f, .32f, 1));
      canvas.fill_rounded_rect(detail_->fullTier ? 191 : 157, y, 34, 20, 4);
    }
    canvas.set_fill_color(Color::rgba(.95f, .95f, .96f, 1));
    canvas.set_text_align(vellum::canvas::TextAlign::center);
    canvas.set_font("Arial", 11);
    const char* low = detail_->genericTiers ? "MIN" : "LITE";
    const char* high = detail_->genericTiers ? "MAX" : "FULL";
    const char* active = detail_->intermediateTier ? "MID" : detail_->fullTier ? high : low;
    canvas.fill_text(controls ? low : active, 174, y + 14);
    if (controls) canvas.fill_text(high, 208, y + 14);
    canvas.restore();
  }

  void updateDetailEqControls() {
    updateBlockOptionControls();
    if (!detailEq_) return;
    const bool open = detail_.has_value();
    const bool eqOpen = open && eqVisible_;
    detailEq_->set_visible(open);
    if (detailInfo_) detailInfo_->set_visible(open && detail_->catalogToneId);
    if (detailInfoSignIn_) detailInfoSignIn_->set_visible(open && infoVisible_ && infoNeedsSignIn_);
    if (infoScroll_) infoScroll_->set_visible(open && infoVisible_ && !infoDescription_->text().empty());
    if (detailInfoMore_ && (!open || !infoVisible_ || infoDescription_->text().empty()))
      detailInfoMore_->set_visible(false);
    for (auto* action : {eqPower_, eqPre_, eqReset_, eqMode_}) action->set_visible(eqOpen);
    const bool curveOpen = eqOpen && eqCurveVisible_;
    eqCurveInput_->set_visible(curveOpen);
    eqType_->set_visible(curveOpen);
    eqType_->set_enabled(curveOpen && (eqBand_ == 0 || eqBand_ == 5));
    eqQ_->set_visible(curveOpen);
    if (curveOpen)
      eqQ_->set_value(std::log(detail_->eq.bands[eqBand_].q / .1f) / std::log(100.0f));
    for (auto* action : {detailPrevious_, detailNext_, detailModel_}) action->set_visible(open && !eqOpen && !infoVisible_);
    for (const auto& knob : knobs_)
      if (knob.detail) knob.view->set_visible(open && !eqOpen && !infoVisible_);
    for (std::size_t i = 0; i < eqGains_.size(); ++i) {
      eqGains_[i]->set_visible(eqOpen && !curveOpen);
      if (eqOpen) eqGains_[i]->set_value((detail_->eq.bands[i].gainDb + 15) / 30);
    }
    request_repaint();
  }

  void paintBlockEq(vellum::canvas::Canvas& canvas, float stretch) const {
    using vellum::canvas::Color;
    canvas.set_line_width(1);
    for (int db = -15; db <= 15; db += 5) {
      const float y = 196 + (15 - db) * 226 / 30.0f + stretch;
      canvas.set_stroke_color(db == 0 ? Color::rgba(.19f, .19f, .21f, 1)
                                     : Color::rgba(.10f, .10f, .11f, 1));
      canvas.stroke_line(113, y, 911, y);
      label(canvas, std::to_string(db), 122, y + 8, 9);
    }
    canvas.set_text_align(vellum::canvas::TextAlign::center);
    canvas.set_font("Arial", 11);
    canvas.set_fill_color(Color::rgba(.56f, .56f, .59f, 1));
    for (std::size_t i = 0; i < detail_->eq.bands.size(); ++i) {
      const auto& band = detail_->eq.bands[i];
      char text[40];
      std::snprintf(text, sizeof(text), "%.0f Hz", band.frequency);
      canvas.fill_text(text, 193 + 127.5f * i, 438 + stretch);
    }
  }

  static constexpr float eqPlotX = 113, eqPlotY = 172, eqPlotWidth = 798, eqPlotHeight = 275;
  static constexpr float eqGainScale = (.5f - 12.f / 273.f) / 15.f;

  static float eqFrequency(float position) { return 20 * std::pow(1000.0f, position); }
  static float eqFrequencyPosition(float hz) { return std::log(hz / 20) / std::log(1000.0f); }
  static float eqGainPosition(float db) { return .5f - db * eqGainScale; }
  static float eqBandGain(const BlockEqBand& band) {
    return band.type == BlockEqType::lowCut || band.type == BlockEqType::highCut ? 0 : band.gainDb;
  }

  std::optional<std::size_t> eqBandAt(float x, float y) const {
    if (!detail_) return {};
    std::optional<std::size_t> hit;
    constexpr float dotHitRadius = 7.f;
    constexpr float selectedHitRadius = 10.f;
    float nearest = selectedHitRadius * selectedHitRadius;
    const auto& bands = detail_->eq.bands;
    for (std::size_t i = 0; i < bands.size(); ++i) {
      const auto& band = bands[i];
      const float dx = (x - eqFrequencyPosition(band.frequency)) * eqPlotWidth;
      const float dy = (y - eqGainPosition(eqBandGain(band))) * eqPlotHeight;
      const float distance = dx * dx + dy * dy;
      const float radius = i == eqBand_ ? selectedHitRadius : dotHitRadius;
      if (distance <= nearest && distance <= radius * radius) {
        hit = i;
        nearest = distance;
      }
    }
    return hit;
  }

  void paintBlockSpectrum(vellum::canvas::Canvas& canvas, float stretch) const {
    if (!blockSpectrum_) return;
    using vellum::canvas::Color;
    const float top = eqPlotY + stretch;
    const float floor = top + eqPlotHeight;
    std::array<vellum::canvas::Point2D, BlockSpectrum::Bins{}.size() + 2> points;
    points.front() = {eqPlotX, floor};
    points.back() = {eqPlotX + eqPlotWidth, floor};
    for (std::size_t i = 0; i < blockSpectrum_->size(); ++i) {
      const float x = eqPlotX + eqPlotWidth * i / (blockSpectrum_->size() - 1);
      const float level = std::clamp(((*blockSpectrum_)[i] + 80) / 80, 0.0f, 1.0f);
      points[i + 1] = {x, floor - (floor - top) * level};
    }
    const Color colors[] = {Color::rgba(0, 0, 1, .30f), Color::rgba(1, 1, 0, .30f),
                            Color::rgba(1, 0, 0, .30f), Color::rgba(1, 0, 0, .30f)};
    const float stops[] = {0, .4f, .7f, 1};
    canvas.set_fill_gradient_linear(eqPlotX, floor, eqPlotX, top, colors, stops, 4);
    canvas.fill_path(points.data(), points.size());
    canvas.clear_fill_gradient();
  }

  void paintBlockEqCurve(vellum::canvas::Canvas& canvas, float stretch) const {
    PULP_TRACE_SCOPE_NAMED("render", "tone3000_eq_curve_paint");
    using vellum::canvas::Color;
    const float top = eqPlotY + stretch;
    canvas.set_line_width(1);
    constexpr std::array frequencies{50.f, 100.f, 200.f, 500.f, 1000.f, 2000.f, 5000.f, 10000.f};
    constexpr std::array frequencyLabels{"50", "100", "200", "500", "1k", "2k", "5k", "10k"};
    canvas.set_stroke_color(Color::rgba(.92f, .92f, .96f, .07f));
    canvas.set_fill_color(Color::rgba(.92f, .92f, .96f, .35f));
    canvas.set_text_align(vellum::canvas::TextAlign::left);
    canvas.set_font("sans-serif", 9);
    for (std::size_t i = 0; i < frequencies.size(); ++i) {
      const float x = eqPlotX + eqFrequencyPosition(frequencies[i]) * eqPlotWidth;
      canvas.stroke_line(x, top, x, top + eqPlotHeight);
      canvas.fill_text(frequencyLabels[i], std::round(x + 4), top + eqPlotHeight * (257.f / 273.f));
    }
    for (const float db : {-7.5f, 0.f, 7.5f}) {
      const float y = top + eqGainPosition(db) * eqPlotHeight;
      canvas.set_stroke_color(Color::rgba(.92f, .92f, .96f, db == 0 ? .18f : .05f));
      canvas.stroke_line(eqPlotX, y, eqPlotX + eqPlotWidth, y);
    }
    const auto& settings = detail_->eq;
    const BlockEq response(settings, 48000);
    constexpr auto curveSamples = static_cast<std::size_t>(eqPlotWidth);
    std::array<vellum::canvas::Point2D, curveSamples + 2> points;
    for (std::size_t i = 0; i < curveSamples; ++i) {
      const float position = static_cast<float>(i) / (curveSamples - 1);
      const float y = std::clamp(eqGainPosition(response.magnitudeDb(eqFrequency(position), 48000)),
                                 -8.f / 273.f, 1.f + 8.f / 273.f);
      points[i] = {eqPlotX + position * eqPlotWidth, top + y * eqPlotHeight};
    }
    const float zero = top + eqGainPosition(0) * eqPlotHeight;
    points[curveSamples] = {eqPlotX + eqPlotWidth, zero};
    points[curveSamples + 1] = {eqPlotX, zero};
    canvas.save();
    canvas.clip_rect(eqPlotX, top, eqPlotWidth, eqPlotHeight);
    canvas.set_fill_color(Color::rgba(142 / 255.f, 142 / 255.f, 147 / 255.f, .1f));
    canvas.fill_path(points.data(), points.size());
    canvas.set_stroke_color(Color::rgba(142 / 255.f, 142 / 255.f, 147 / 255.f, 1));
    canvas.set_line_width(1.25f);
    canvas.stroke_path(points.data(), curveSamples);
    for (std::size_t i = 0; i < settings.bands.size(); ++i) {
      const auto& band = settings.bands[i];
      const float x = eqPlotX + eqFrequencyPosition(band.frequency) * eqPlotWidth;
      const float y = top + eqGainPosition(eqBandGain(band)) * eqPlotHeight;
      canvas.set_line_width(1.5f);
      if (i == eqBand_) {
        canvas.set_stroke_color(Color::rgba(1, 1, 1, 1));
        canvas.stroke_circle(x, y, 9);
      }
      canvas.set_fill_color(i == eqBand_ ? Color::rgba(1, 1, 1, 1) : Color::rgba(.72f, .72f, .745f, 1));
      canvas.fill_circle(x, y, 5.5f);
      canvas.set_stroke_color(Color::rgba(0, 0, 0, 1));
      canvas.stroke_circle(x, y, 5.5f);
    }
    canvas.restore();
    const auto& band = settings.bands[eqBand_];
    const char* types[] = {"Low cut", "Low shelf", "Bell", "High shelf", "High cut"};
    const std::string bandLabel = "Band " + std::to_string(eqBand_ + 1);
    const std::string typeLabel = std::string(" · ") + types[static_cast<std::size_t>(band.type)];
    const float labelX = eqPlotX + 16;
    const float labelY = top + 26;
    canvas.set_text_align(vellum::canvas::TextAlign::left);
    canvas.set_font("Arial", 11);
    const float typeX = labelX + std::round(canvas.measure_text(bandLabel));
    canvas.set_fill_color(Color::rgba(0, 0, 0, .9f));
    canvas.fill_text(bandLabel, labelX, labelY + 1);
    canvas.fill_text(typeLabel, typeX, labelY + 1);
    canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
    canvas.fill_text(bandLabel, labelX, labelY);
    canvas.set_fill_color(Color::rgba(.92f, .92f, .96f, .6f));
    canvas.fill_text(typeLabel, typeX, labelY);
    char text[64];
    std::snprintf(text, sizeof(text), "%.0f Hz   %+.1f dB   Q %.2f", band.frequency, eqBandGain(band), band.q);
    label(canvas, types[static_cast<std::size_t>(band.type)], 158, 154 + stretch, 11);
    label(canvas, text, 222, 154 + stretch, 10, "monospace");
  }

  void paintBlockGlyph(vellum::canvas::Canvas& canvas, float stretch) const {
    using vellum::canvas::Color;
    const auto grey = Color::rgba(.55f, .55f, .58f, 1);
    canvas.save();
    canvas.translate(285, 284 + stretch);
    canvas.set_line_width(4);
    canvas.set_stroke_color(grey);
    if (detail_->type == "NAM") {
      canvas.stroke_rounded_rect(-30, -12, 60, 29, 4);
      canvas.stroke_arc(0, 3, 22, 3.9f, 5.52f);
      canvas.set_fill_color(grey);
      canvas.fill_rounded_rect(-21, 2, 42, 15, 4);
      canvas.set_fill_color(Color::rgba(.086f, .086f, .093f, 1));
      for (const float x : {-12.0f, 0.0f, 12.0f}) canvas.fill_circle(x, 9, 2.6f);
    } else {
      canvas.stroke_rounded_rect(-23, -26, 46, 52, 6);
      canvas.stroke_circle(0, 5, 13);
      canvas.set_fill_color(grey);
      canvas.fill_circle(0, -14, 4);
    }
    canvas.restore();
  }

  static void paintBlockTools(vellum::canvas::Canvas& canvas, float stretch) {
    canvas.draw_svg(blockSwapIcon, 834, 142 + stretch, 14, 14);
    canvas.draw_svg(blockRemoveIcon, 878, 142 + stretch, 14, 14);
  }

  struct Meter {
    float db = -61;
    int dots = 0;
    bool clipped = false;
  };

  static constexpr int blockMeterSteps = 11;
  static constexpr float blockMeterTop = 195;
  static constexpr float blockMeterPitch = 14;
  static constexpr int meterSteps = 21;
  static constexpr float meterTop = 99;
  static constexpr float meterPitch = 16;
  static constexpr float inputMeterX = 55;
  static constexpr float outputMeterX = 969;
  static constexpr float outputMeterLeftX = 963.5f;
  static constexpr float outputMeterRightX = 974.5f;

  void repaintMeterDots(float x, int first, int last) {
    const auto fit = fitWindow();
    constexpr float halo = 5;
    const float top = meterTop + fit.stretch / 2 + meterPitch * (meterSteps - last);
    request_repaint({fit.left + (x - halo) * fit.scale, (top - halo) * fit.scale,
                     2 * halo * fit.scale, (meterPitch * (last - first) + 2 * halo) * fit.scale});
  }

  void clearClip(Meter& meter, View& button, float x) {
    meter.clipped = false;
    button.set_visible(false);
    repaintMeterDots(x, meterSteps, meterSteps);
  }

  static void drawMeter(vellum::canvas::Canvas& canvas, const Meter& meter,
                        float x, float labelRight, float top) {
    using vellum::canvas::Color;
    drawMeterDots(canvas, meter, x, top, meterSteps, meterPitch, 3, true);
    canvas.set_fill_color(Color::rgba(.55f, .55f, .58f, 1));
    canvas.set_font("monospace", 8);
    canvas.set_text_align(vellum::canvas::TextAlign::right);
    for (const int db : {-60, -48, -36, -24, -18, -12, -9, -6, -3, 0}) {
      const float y = top + meterPitch * meterSteps * (-db / 60.0f);
      canvas.fill_text(std::to_string(db), labelRight, y + 3);
    }
  }

  static void drawMeterDots(vellum::canvas::Canvas& canvas, const Meter& meter, float x, float top,
                            int steps, float pitch, float radius, bool clipIndicator) {
    using vellum::canvas::Color;
    for (int i = 0; i <= steps; ++i) {
      const float position = static_cast<float>(i) / steps;
      const float blue = std::max(0.0f, 1.0f - 2 * position);
      const float red = std::min(1.0f, 2 * position);
      const float green = position <= .5f ? red : 2 * (1.0f - position);
      const auto quantize = [](float channel) { return std::round(channel * 255) / 255; };
      const bool lit = clipIndicator && i == steps ? meter.clipped : i < meter.dots;
      canvas.set_fill_color(Color::rgba(quantize(red), quantize(green), quantize(blue), lit ? 1.0f : .22f));
      canvas.fill_circle(x, top + pitch * (steps - i), radius);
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

  static void paintAccountButton(vellum::canvas::Canvas& canvas) {
    using vellum::canvas::Color;
    canvas.set_line_width(1);
    canvas.set_stroke_color(Color::rgba(.20f, .20f, .21f, 1));
    canvas.stroke_rounded_rect(929.5f, 12.5f, 70, 39, 20);
    canvas.set_stroke_color(Color::rgba(.94f, .94f, .96f, 1));
    canvas.set_line_width(1.5f);
    for (const float y : {27.5f, 32.0f, 36.5f}) canvas.stroke_line(945, y, 957, y);
    canvas.set_fill_color(Color::rgba(.61f, .61f, .64f, 1));
    canvas.fill_circle(982, 32, 12);
    canvas.set_fill_color(Color::rgba(.10f, .10f, .11f, 1));
    canvas.fill_circle(982, 29, 3.6f);
    canvas.fill_rounded_rect(975.5f, 34, 13, 6, 3);
  }

  class AccountRow final : public vellum::view::TextButton {
  public:
    AccountRow(std::string name, bool settings)
        : TextButton(std::move(name)), settings_(settings) {}

    void paint(vellum::canvas::Canvas& canvas) override {
      using vellum::canvas::Color;
      const auto area = local_bounds();
      canvas.save();
      const float scale = area.height / 38;
      canvas.scale(scale, scale);
      if (is_hovered() || is_pressed() || has_focus()) {
        canvas.set_fill_color(Color::rgba(.19f, .19f, .20f, 1));
        canvas.fill_rounded_rect(0, 0, area.width / scale, 38, 7);
      }
      const auto white = Color::rgba(.96f, .96f, .97f, 1);
      canvas.set_stroke_color(white);
      canvas.set_line_width(1.5f);
      if (settings_) {
        canvas.stroke_circle(20, 18, 2.2f);
        constexpr int samples = 72;
        std::array<vellum::canvas::Point2D, samples + 1> outline;
        for (int i = 0; i <= samples; ++i) {
          const float angle = static_cast<float>(i) * 6.2831853f / samples;
          const float radius = 6.4f - 1.2f * std::cos(6 * angle);
          outline[i] = {20 + radius * std::cos(angle), 18 + radius * std::sin(angle)};
        }
        canvas.stroke_path(outline.data(), outline.size());
      } else {
        const bool logout = label() == "Logout";
        const float tip = logout ? 13 : 22;
        const float wing = logout ? 17 : 18;
        canvas.stroke_line(13, 19, 22, 19);
        canvas.stroke_line(tip, 19, wing, 15);
        canvas.stroke_line(tip, 19, wing, 23);
        canvas.stroke_line(22, 12, 27, 12);
        canvas.stroke_line(27, 12, 27, 26);
        canvas.stroke_line(27, 26, 22, 26);
      }
      canvas.set_fill_color(white);
      canvas.set_text_align(vellum::canvas::TextAlign::left);
      canvas.set_font("sans-serif", 14);
      canvas.fill_text(label(), 41, 24);
      canvas.restore();
    }

  private:
    bool settings_;
  };

  void showHeaderMenu(MenuRows rows, float left, float width, bool account = false, float top = 60) {
    if (headerMenu_ && headerMenu_->visible()) {
      closeHeaderMenu();
      return;
    }
    if (headerMenu_) {
      accountRow_ = nullptr;
      remove_child(headerMenu_);
      remove_child(headerDismiss_);
    }
    headerRowHeight_ = 0;
    headerMenuLeft_ = left;
    headerMenuTop_ = top;
    headerMenuWidth_ = width;
    headerDesignRowHeight_ = account ? 38 : 32;
    headerMenuPadding_ = account ? 9 : 8;
    auto dismiss = std::make_unique<Action>("Close menu");
    dismiss->on_click = [this] { closeHeaderMenu(); };
    dismiss->set_z_index(1);
    headerDismiss_ = dismiss.get();
    add_child(std::move(dismiss));

    auto panel = std::make_unique<View>();
    panel->set_background_color(vellum::canvas::Color::rgba(.10f, .10f, .11f, 1));
    if (account) {
      panel->set_border_width(1);
      panel->set_border_color(vellum::canvas::Color::rgba(.25f, .25f, .27f, 1));
    }
    panel->set_border_radius(12);
    panel->set_z_index(2);
    auto scroll = std::make_unique<FixedRowScroll>(0);
    scroll->flex().flex_grow = 1;
    for (auto& [name, activate] : rows) {
      std::unique_ptr<vellum::view::TextButton> row;
      if (account) {
        const bool settings = name == "Settings";
        row = std::make_unique<AccountRow>(std::move(name), settings);
        if (!settings) {
          accountRow_ = row.get();
          if (row->label().empty()) {
            row->set_visible(false);
            row->set_enabled(false);
            row->View::set_enabled(false);
          }
        }
      } else {
        row = std::make_unique<vellum::view::TextButton>(std::move(name));
      }
      row->flex().flex_shrink = 0;
      row->set_style(vellum::view::TextButton::Style::ghost);
      row->on_click = [this, activate = std::move(activate)] {
        if (!headerMenu_->visible()) return;
        closeHeaderMenu();
        activate();
      };
      scroll->content().add_child(std::move(row));
    }
    headerScroll_ = scroll.get();
    panel->add_child(std::move(scroll));
    headerMenu_ = panel.get();
    add_child(std::move(panel));
  }

  Action& addAction(const char* title, std::function<void()> callback) {
    auto action = std::make_unique<Action>(title);
    bindFaceplateHint(*action, title);
    action->on_click = std::move(callback);
    auto* result = action.get();
    add_child(std::move(action));
    return *result;
  }

  class FaceplateKnob final : public vellum::view::Knob {
  public:
    FaceplateKnob(std::string name, float diameter, bool secondary, bool bipolar = false)
        : name_(std::move(name)), diameter_(diameter), secondary_(secondary), bipolar_(bipolar) { set_label(name_); }

    void paint(vellum::canvas::Canvas& canvas) override {
      using vellum::canvas::Color;
      const float scale = local_bounds().width / 70;
      canvas.save();
      canvas.scale(scale, scale);
      canvas.save();
      // The controls share a baseline. The smaller gate knob sits lower.
      const float diskScale = diameter_ / 48;
      canvas.translate(35 * (1 - diskScale), 54 * (1 - diskScale));
      canvas.scale(diskScale, diskScale);
      const auto gray = [](int value) {
        const float shade = value / 255.0f;
        return Color::rgba(shade, shade, shade, 1);
      };
      canvas.set_fill_color(gray(29));
      canvas.fill_circle(35, 30, 24);
      canvas.set_fill_color(gray(0));
      canvas.fill_circle(35, 30, 24 * .984f);
      constexpr float start = 2.35619449f, sweep = 4.71238898f;
      const float angle = start + value() * sweep;
      const float origin = bipolar_ ? start + sweep * .5f : start;
      if (std::abs(angle - origin) > .00436f) {
        canvas.set_stroke_color(Color::rgba(1, 1, 0, 1));
        canvas.set_line_width(24 * .1012f);
        canvas.stroke_arc(35, 30, 24 * .9156f, std::min(origin, angle), std::max(origin, angle));
      }
      canvas.set_fill_color(gray(29));
      canvas.fill_circle(35, 30, 24 * .864f);
      const int primary[][2] = {{168, 61}, {169, 36}, {151, 35}};
      const int secondary[][2] = {{163, 163}, {169, 0}, {80, 0}};
      const auto& shades = secondary_ ? secondary : primary;
      const float radii[] = {24 * .849f, 24 * .8275f, 24 * .7905f};
      const float stops[] = {0, 1};
      for (std::size_t i = 0; i < std::size(radii); ++i) {
        const float radius = radii[i];
        const Color colors[] = {gray(shades[i][0]), gray(shades[i][1])};
        canvas.set_fill_gradient_linear(35, 30 - radius, 35, 30 + radius, colors, stops, 2);
        canvas.fill_circle(35, 30, radius);
      }
      canvas.clear_fill_gradient();
      const float pointerX = 35 + 24 * .51f * std::cos(angle);
      const float pointerY = 30 + 24 * .51f * std::sin(angle);
      constexpr float pointerRadius = 24 * .144f;
      const Color bevel[] = {gray(4), gray(27), gray(98), gray(169), gray(169)};
      const float bevelStops[] = {0, .2f, .5f, .78f, 1};
      canvas.set_fill_gradient_linear(pointerX, pointerY - pointerRadius, pointerX,
                                      pointerY + pointerRadius, bevel, bevelStops, 5);
      canvas.fill_circle(pointerX, pointerY, pointerRadius);
      canvas.clear_fill_gradient();
      canvas.set_fill_color(gray(0));
      canvas.fill_circle(pointerX, pointerY, 24 * .1025f);
      canvas.restore();
      canvas.set_fill_color(Color::rgba(.59f, .59f, .62f, 1));
      canvas.set_text_align(vellum::canvas::TextAlign::center);
      canvas.set_font("sans-serif", 14);
      canvas.fill_text(name_, 35, 76);
      canvas.restore();
    }

  private:
    std::string name_;
    float diameter_;
    bool secondary_;
    bool bipolar_;
  };

  class EqCurveInput final : public vellum::view::View {
  public:
    EqCurveInput(std::function<bool(float, float)> hitsBand, std::function<void(float, float, bool)> edit)
        : hitsBand_(std::move(hitsBand)), edit_(std::move(edit)) {
      set_access_label("EQ curve");
    }
    bool wants_mouse_input() const override { return true; }
    View* hit_test(vellum::view::Point pos) override {
      const auto box = local_bounds();
      if (box.width <= 0 || box.height <= 0 || !hitsBand_(pos.x / box.width, pos.y / box.height))
        return nullptr;
      return View::hit_test(pos);
    }
    void on_mouse_down(vellum::view::Point pos) override { update(pos, true); }
    void on_mouse_drag(vellum::view::Point pos) override { update(pos, false); }

  private:
    void update(vellum::view::Point pos, bool select) {
      const auto box = local_bounds();
      if (box.width <= 0 || box.height <= 0) return;
      edit_(std::clamp(pos.x / box.width, 0.0f, 1.0f),
            std::clamp(pos.y / box.height, 0.0f, 1.0f), select);
    }
    std::function<bool(float, float)> hitsBand_;
    std::function<void(float, float, bool)> edit_;
  };

  class EqFader final : public vellum::view::Fader {
  public:
    void paint(vellum::canvas::Canvas& canvas) override {
      using vellum::canvas::Color;
      const auto box = local_bounds();
      const float scale = box.width / 26;
      const float y = (1 - value()) * (box.height - 12 * scale);
      canvas.set_fill_color(Color::rgba(.16f, .16f, .17f, 1));
      canvas.fill_rect(9 * scale, 0, 8 * scale, box.height);
      canvas.set_fill_color(Color::rgba(.87f, .87f, .89f, 1));
      canvas.fill_rect(0, y, box.width, 12 * scale);
      canvas.set_fill_color(Color::rgba(.11f, .11f, .12f, 1));
      canvas.fill_rect(0, y + 5 * scale, box.width, 2 * scale);
    }
  };

  class LaneToggleButton final : public vellum::view::ToggleButton {
  public:
    explicit LaneToggleButton(const char* glyph) : glyph_(glyph) {}

    void paint(vellum::canvas::Canvas& canvas) override {
      using vellum::canvas::Color;
      const auto area = local_bounds();
      canvas.set_fill_color(Color::rgba(.16f, .16f, .17f, 1));
      canvas.fill_rounded_rect(0, 0, area.width, area.height, 2);
      canvas.set_fill_color(is_on() ? Color::rgba(1, .92f, 0, 1) : Color::rgba(.62f, .62f, .65f, 1));
      canvas.set_font("sans-serif", 12 * area.height / 20);
      canvas.set_text_align(vellum::canvas::TextAlign::center);
      canvas.fill_text(glyph_, area.width / 2, area.height * .7f);
      if (has_focus()) {
        canvas.set_stroke_color(Color::rgba(1, 1, 1, 1));
        canvas.set_line_width(1);
        canvas.stroke_rounded_rect(.5f, .5f, area.width - 1, area.height - 1, 2);
      }
    }
  private:
    const char* glyph_;
  };

  class FaceplatePower final : public vellum::view::ToggleButton {
  public:
    void paint(vellum::canvas::Canvas& canvas) override {
      using vellum::canvas::Color;
      const float scale = local_bounds().width / 20;
      canvas.save();
      canvas.scale(scale, scale);
      paintPowerButton(canvas, 10, 10, is_on());
      if (has_focus()) {
        canvas.set_stroke_color(Color::rgba(.94f, .94f, .96f, 1));
        canvas.set_line_width(1.35f);
        canvas.stroke_rounded_rect(1, 1, 18, 18, 4);
      }
      canvas.restore();
    }
  };

  class PitchStepButton final : public vellum::view::ToggleButton {
  public:
    void paint(vellum::canvas::Canvas& canvas) override {
      using vellum::canvas::Color;
      const auto bounds = local_bounds();
      const auto yellow = Color::rgba(1, 1, 0, 1);
      if (is_on()) {
        canvas.set_fill_color(yellow);
        canvas.fill_rounded_rect(0, 0, bounds.width, bounds.height, 2);
      } else {
        canvas.set_stroke_color(Color::rgba(.5f, .5f, .52f, 1));
        canvas.set_line_width(1);
        canvas.stroke_rounded_rect(.5f, .5f, bounds.width - 1, bounds.height - 1, 2);
      }
      canvas.set_fill_color(is_on() ? Color::rgba(0, 0, 0, 1) : Color::rgba(.92f, .92f, .94f, 1));
      canvas.set_font("sans-serif", bounds.height * .6f);
      canvas.set_text_align(vellum::canvas::TextAlign::center);
      canvas.fill_text("STEP", bounds.width / 2, bounds.height * .70f);
      if (has_focus()) {
        canvas.set_stroke_color(Color::rgba(.94f, .94f, .96f, 1));
        canvas.set_line_width(1);
        canvas.stroke_rounded_rect(.5f, .5f, bounds.width - 1, bounds.height - 1, 2);
      }
    }
  };

  class PitchDeckBackground final : public vellum::view::View {
  public:
    bool wants_mouse_input() const override { return true; }
    void paint(vellum::canvas::Canvas& canvas) override {
      const float scale = local_bounds().width / 334;
      canvas.save();
      canvas.scale(scale, scale);
      paintDeckBackground(canvas, 0, 0, 334);
      canvas.restore();
    }
  };

  struct PositionedPower {
    FaceplatePower* view;
    float center;
  };

  struct PositionedKnob {
    FaceplateKnob* view;
    float center;
    bool detail;
  };

  ChainGallery* gallery_ = nullptr;
  std::vector<PositionedKnob> knobs_;
  std::vector<PositionedPower> powerButtons_;
  std::array<vellum::view::ToggleButton*, 2> lanePolarity_{};
  std::array<vellum::view::ToggleButton*, 2> laneSolo_{};
  std::array<vellum::view::Knob*, 2> lanePanKnobs_{};
  vellum::view::ToggleButton* lanePanLink_ = nullptr;
  Action* laneSwap_ = nullptr;
  bool monoLaneSum_ = false;
  Action* alignAdvert_ = nullptr;
  vellum::view::Knob* alignOffset_ = nullptr;
  vellum::view::ToggleButton* alignPower_ = nullptr;
  bool alignAvailable_ = false;
  bool alignEnabled_ = false;
  Action* spreadAdvert_ = nullptr;
  Action* spreadDismiss_ = nullptr;
  SpreadControls spreadViews_{};
  bool spreadEnabled_ = false;
  bool spreadAvailable_ = true;
  bool branchedImage_ = false;
  bool spreadDeckOpen_ = false;
  std::function<bool()> spreadEligibility_;
  Action* pitchDismiss_ = nullptr;
  vellum::view::View* pitchPanel_ = nullptr;
  PitchControls pitchViews_{};
  bool pitchVisible_ = false;
  bool pitchWithGate_ = false;
  bool pitchPowered_ = true;
  bool pitchStepped_ = false;
  bool pitchDeckOpen_ = false;
  Action* tunerButton_ = nullptr;
  Action* undo_ = nullptr;
  Action* redo_ = nullptr;
  bool canUndo_ = false;
  bool canRedo_ = false;
  Action* tunerClose_ = nullptr;
  Action* tunerMute_ = nullptr;
  TunerInput::Reading tunerReading_;
  bool tunerVisible_ = false;
  bool tunerMuted_ = false;
  Action* resetRig_;
  Action* account_;
  Action* cpu_;
  Action* gpu_;
  Action* inputClip_;
  Action* outputClip_;
  Action* outputRightClip_;
  Action* presetPrevious_ = nullptr;
  Action* presetNext_ = nullptr;
  Action* presetBrowse_ = nullptr;
  Action* presetSave_ = nullptr;
  Action* headerDismiss_ = nullptr;
  View* headerMenu_ = nullptr;
  vellum::view::TextButton* accountRow_ = nullptr;
  FixedRowScroll* headerScroll_ = nullptr;
  float headerRowHeight_ = 0;
  float headerMenuLeft_ = 0;
  float headerMenuTop_ = 60;
  float headerMenuWidth_ = 0;
  float headerDesignRowHeight_ = 32;
  float headerMenuPadding_ = 8;
  std::string presetName_ = "Presets";
  bool hasActivePreset_ = false;
  bool hasPresets_ = false;
  Action* detailBack_ = nullptr;
  Action* detailBypass_ = nullptr;
  Action* detailPrevious_ = nullptr;
  Action* detailNext_ = nullptr;
  Action* detailReplace_ = nullptr;
  Action* detailShare_ = nullptr;
  Action* detailInfo_ = nullptr;
  Action* detailInfoSignIn_ = nullptr;
  Action* detailInfoMore_ = nullptr;
  bool infoExpanded_ = false;
  bool infoVisible_ = false;
  bool infoNeedsSignIn_ = false;
  std::string infoMessage_;
  std::string infoCreator_;
  std::optional<std::array<int, 3>> infoCounts_;
  vellum::view::ScrollView* infoScroll_ = nullptr;
  vellum::view::Label* infoDescription_ = nullptr;
  Action* detailRemove_ = nullptr;
  Action* detailModel_ = nullptr;
  Action* modelPickerDismiss_ = nullptr;
  ModelPicker* modelPicker_ = nullptr;
  Action* detailEq_ = nullptr;
  Action* eqPower_ = nullptr;
  Action* eqPre_ = nullptr;
  Action* eqReset_ = nullptr;
  Action* eqMode_ = nullptr;
  Action* eqType_ = nullptr;
  EqCurveInput* eqCurveInput_ = nullptr;
  vellum::view::Fader* eqQ_ = nullptr;
  std::size_t eqBand_ = 0;
  bool eqCurveVisible_ = false;
  bool eqCurveDragging_ = false;
  std::optional<BlockSpectrum::Bins> blockSpectrum_;
  bool eqVisible_ = false;
  std::array<EqFader*, 6> eqGains_{};
  std::function<void(const BlockEqSettings&)> eqChange_;
  TierAction* detailLite_ = nullptr;
  TierAction* detailFull_ = nullptr;
  Action* detailNormalize_ = nullptr;
  QualityLabel* detailTierLabel_ = nullptr;
  std::optional<DetailState> detail_;
  Meter inputMeter_;
  Meter blockInputMeter_;
  Meter blockOutputMeter_;
  Meter outputMeter_;
  Meter outputRightMeter_;
  bool stereoMeters_ = false;
  std::string notice_;
  std::string gpuText_ = "CPU audio";
  std::string gpuSummary_ = "CPU audio";
  std::string faceplateHint_;
  std::string cpuText_ = "CPU 0.0%";
  bool showInfoBar_ = true;
  bool gpuRequested_ = false;
  bool gpuAvailable_ = true;
};

}  // namespace t3k
