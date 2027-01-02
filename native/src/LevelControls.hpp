#pragma once

#include "Catalog.hpp"
#include "CatalogSignIn.hpp"
#include "CatalogViews.hpp"
#include "GpuStatusText.hpp"
#include "MainScreen.hpp"
#include "QuadProcessor.hpp"
#include "PresetFolder.hpp"
#include "SettingsScreen.hpp"
#include "SignInViews.hpp"
#include "Processor.hpp"
#include "UpstreamSource.hpp"

#include <pulp/platform/open_url.hpp>
#include <pulp/platform/special_dir.hpp>
#include <pulp/vellum/editor_env.hpp>
#include <vellum/platform/clipboard.hpp>
#include <vellum/platform/file_dialog.hpp>
#include <vellum/view/buttons.hpp>
#include <vellum/view/overlay_dismissal.hpp>
#include <vellum/view/parameter_binding.hpp>
#include <vellum/view/plugin_view_host.hpp>
#include <vellum/view/pointer_dispatch.hpp>
#include <vellum/view/text_editor.hpp>
#include <vellum/view/widgets.hpp>

#include <cctype>
#include <chrono>
#include <cstdio>
#include <unordered_map>

namespace t3k {

class LevelControls final : public vellum::view::View {
  using CatalogActivity = CatalogRefreshPolicy::Activity;
public:
  // The four-lane Standalone hands the editor its wrapper. The editor is bound
  // to the wrapper's heard lane, whose parameters are the host's own store.
  static Processor& editorProcessor(pulp::format::Processor& processor) {
    if (auto* quad = dynamic_cast<QuadProcessor*>(&processor)) return quad->editorLane();
    return static_cast<Processor&>(processor);
  }

  enum class Context { plugin, offlineTierTest };
  LevelControls(pulp::vellum::EditorEnv& env, pulp::format::Processor& processor,
                Context context = Context::plugin, std::shared_ptr<CatalogSession> session = catalogSession())
      : processor_(editorProcessor(processor)), offlineTierTest_(context == Context::offlineTierTest),
        presetFolder_(offlineTierTest_ ? std::filesystem::path{} : userPresetDirectory()), params_(env.params),
        catalogAuth_(std::move(session)) {
    PULP_TRACE_SCOPE_NAMED("lifecycle", "tone3000_editor_construct");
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
    auto tier = std::make_unique<vellum::view::ToggleButton>();
    tier_ = tier.get();
    tier_->set_label("A2-Full");
    tier_->flex().preferred_width = 110;
    tier_->flex().preferred_height = 34;
    // ToggleButton dispatches on press. Use the same displayed snapshot as the radios.
    tier_->on_toggle = [this](bool high) { applyTier(high, displayedTier_); };
    modelOptions->add_child(std::move(tier));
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
    addButton(*presets, "Open Preset", [this] { chooseAsset("Open Preset", Asset::Preset); }, 100);
    addButton(*presets, "Save Preset", [this] { savePreset(); }, 100);
    addButton(*presets, "Catalog", [this] { openCatalog(); }, 85);
    addButton(*presets, "Main", [this] { showControls(false); }, 70);
    addButton(*presets, "About", [this] { showAbout(true); }, 70);
    controls->add_child(std::move(presets));

    auto performance = std::make_unique<vellum::view::View>();
    performance->flex().direction = vellum::view::FlexDirection::row;
    performance->flex().justify_content = vellum::view::FlexJustify::space_around;
    performance->flex().preferred_height = 34;
    auto gpu = std::make_unique<vellum::view::ToggleButton>();
    gpu->set_label("GPU NAM");
    gpu->flex().preferred_width = 150;
    gpu->flex().preferred_height = 34;
    gpu->on_toggle = [this](bool requested) { selectGpu(requested); };
    gpu_ = gpu.get();
    performance->add_child(std::move(gpu));
    addButton(*performance, "Audio Stats", [this] { showGpuStatus(); }, 120);
    controls->add_child(std::move(performance));

    auto status = std::make_unique<vellum::view::Label>();
    status->set_text_align(vellum::view::LabelAlign::center);
    status->flex().preferred_height = 30;
    status_ = status.get();
    controls->add_child(std::move(status));
    controls_->set_visible(false);
    add_child(std::move(controls));
    auto main = std::make_unique<MainScreen>(
        [this](std::size_t slot) {
          if (slot < processor_.blockCount()) {
            selected_ = slot;
            detailOpen_ = true;
            refreshBlock();
          } else {
            openCatalog(CatalogPurpose::append);
          }
        },
        [this] { showAccountMenu(); },
        [this](bool requested) { selectGpu(requested); },
        [this] { resetRig(); });
    main->flex().flex_grow = 1;
    main_ = main.get();
    main_->onCreateMerge([this](std::size_t index) {
      try {
        if (processor_.createMerge(index)) refreshBlock();
      } catch (const std::exception& error) {
        showMainNotice(error.what());
      }
    });
    main_->onRemoveMerge([this] {
      try {
        if (processor_.removeMerge()) refreshBlock();
      } catch (const std::exception& error) {
        showMainNotice(error.what());
      }
    });
    main_->addLocalFileAction([this] { chooseAsset("Load File", Asset::LocalTone, true); });
    main_->addTunerControls([this] { toggleTuner(); }, [this] { toggleTunerMute(); });
    main_->addPresetControls(
        [this] { stepPreset(-1); },
        [this] { stepPreset(1); },
        [this] { showPresetMenu(); },
        [this] { savePreset(); });
    refreshPresetBar();
    main_->addHistoryControls([this] { stepChainHistory(false); }, [this] { stepChainHistory(true); });
    main_->addDetailActions(
        [this] { detailOpen_ = false; refreshBlock(); },
        [this] {
          if (auto settings = processor_.blockSettings(selected_)) {
            settings->enabled = !settings->enabled;
            updateSelectedSettings(*settings);
          }
          refreshBlock();
        },
        [this] { stepCatalogModel(-1); },
        [this] { stepCatalogModel(1); },
        [this] { openCatalog(CatalogPurpose::replace); },
        [this] {
          try {
            processor_.removeBlock(selected_);
            refreshBlock();
          } catch (const std::exception& error) {
            showMainNotice(error.what());
          }
        }, [this] { chooseCatalogModel(); }, [this] {
          const auto toneId = processor_.blockNames(selected_).toneId;
          if (toneId <= 0) return;
          // The numeric path is the site's canonical URL for restored presets.
          const auto link = toneId == shareToneId_ && !shareToneUrl_.empty()
              ? shareToneUrl_ : std::string(catalogOrigin) + "/tones/" + std::to_string(toneId);
          const bool copied = vellum::platform::Clipboard::set_text(link);
          showMainNotice(copied ? "Link Copied" : "Could not copy link");
        });
    main_->addBlockOptions([this](bool full, MainScreen::TierInteraction interaction) {
      applyTier(full, std::move(interaction));
    }, [this] {
      return displayedTier_;
    }, [this] {
      if (auto settings = processor_.blockSettings(selected_); settings && processor_.blockIsModel(selected_)) {
        settings->normalizeModel = !settings->normalizeModel;
        updateSelectedSettings(*settings);
        refreshBlock();
      }
    });
    main_->addBlockInfoControls([this] { requestBlockInfo(); }, [this] {
      if (catalogAuth_.signedIn()) return;
      openCatalog();
      beginCatalogSignIn();
    });
    main_->addBlockEqControls([this](const BlockEqSettings& eq) {
      if (auto settings = processor_.blockSettings(selected_)) {
        settings->eq = eq;
        updateSelectedSettings(*settings);
      }
    });
    mainBlockKnobs_[0] = &main_->addKnob("", 147, true, 48, false, "Block input");
    mainBlockKnobs_[1] = &main_->addKnob("", 877, true, 48, false, "Block output");
    mainBlockKnobs_[2] = &main_->addKnob("", 817, true, 48, false, "Block mix");
    constexpr float BlockSettings::* members[] = {
        &BlockSettings::input, &BlockSettings::output, &BlockSettings::mix};
    constexpr const char* names[] = {"Block input", "Block output", "Block mix"};
    for (std::size_t i = 0; i < mainBlockKnobs_.size(); ++i) {
      mainBlockKnobs_[i]->set_access_label(names[i]);
      bindBlockKnob(*mainBlockKnobs_[i], members[i]);
    }
    auto bindFaceplate = [&](pulp::state::ParamID id, const char* name, float x, float diameter = 48) -> vellum::view::Knob& {
      auto& knob = main_->addKnob(name, x, false, diameter);
      bindings_.push_back(vellum::view::bind_parameter(knob, params_, params_.resolve(std::to_string(id))));
      return knob;
    };
    bindFaceplate(inputLevelId, "Input", 54);
    mainGateKnob_ = &bindFaceplate(gateThresholdId, "Gate", 185, 36);
    bindFaceplate(toneBassId, "Bass", 345);
    bindFaceplate(toneMidId, "Middle", 417);
    bindFaceplate(toneTrebleId, "Treble", 489);
    bindFaceplate(outputLevelId, "Output", 970);
    auto& gatePower = main_->addPower("Gate enabled", 223);
    mainGatePower_ = &gatePower;
    bindings_.push_back(vellum::view::bind_parameter(
        gatePower, params_, params_.resolve(std::to_string(gateEnabledId))));
    auto& eqPower = main_->addPower("Tone EQ enabled", 534);
    bindings_.push_back(vellum::view::bind_parameter(
        eqPower, params_, params_.resolve(std::to_string(toneEnabledId))));
    main_->addLanePanControls([this](std::size_t channel, float value) {
      auto pan = processor_.lanePan();
      pan.position[channel] = value;
      if (pan.linked) pan.position[1 - channel] = 1 - value;
      processor_.setLanePan(pan);
    }, [this](bool linked) {
      auto pan = processor_.lanePan();
      pan.linked = linked;
      if (linked) pan.position[1] = 1 - pan.position[0];
      processor_.setLanePan(pan);
    }, [this] {
      try {
        if (processor_.swapStereoLanes()) refreshBlock();
      } catch (const std::exception& error) {
        showMainNotice(error.what());
      }
    });
    main_->addLaneSoloControls([this](std::size_t channel, bool solo) {
      processor_.setLaneSolo(channel, solo);
    });
    main_->addLanePolarityControls([this](std::size_t channel, bool inverted) {
      processor_.setLanePolarity(channel, inverted);
      refreshHistory();
    });
    main_->addAlignControls([this](bool enabled) {
      if (auto align = processor_.mergeAlignment()) {
        align->enabled = enabled;
        processor_.setMergeAlignment(*align);
        refreshAlign();
      }
    }, [this](float offset) {
      if (auto align = processor_.mergeAlignment()) {
        align->offset = offset;
        processor_.setMergeAlignment(*align);
      }
    });
    const auto spread = main_->addSpreadControls([this] {
      if (!processor_.supportsStereoOutput() || processor_.hasBranchedRouting()) return;
      params_.set_normalized(params_.resolve(std::to_string(spreadEnabledId)), 1.f);
      main_->setSpreadEnabled(true);
    });
    const auto bindControl = [this](auto& view, pulp::state::ParamID id) {
      bindings_.push_back(vellum::view::bind_parameter(view, params_, params_.resolve(std::to_string(id))));
    };
    bindControl(*spread.offset, spreadOffsetId);
    bindControl(*spread.power, spreadEnabledId);
    bindControl(*spread.wobble, spreadWobbleId);
    bindControl(*spread.wobblePower, spreadWobbleEnabledId);
    bindControl(*spread.crossover, spreadCrossoverId);
    bindControl(*spread.crossoverPower, spreadCrossoverEnabledId);
    bindControl(*spread.diffusePower, spreadDiffuseEnabledId);
    bindControl(*spread.balance, outputBalanceId);
    const auto spreadPowerToggle = spread.power->on_toggle;
    spread.power->on_toggle = [this, power = spread.power, spreadPowerToggle](bool on) {
      if (!processor_.supportsStereoOutput() || processor_.hasBranchedRouting()) {
        power->set_on(!on);
        return;
      }
      spreadPowerToggle(on);
    };
    main_->setSpreadEligibility([this] {
      return processor_.supportsStereoOutput() && !processor_.hasBranchedRouting();
    });
    const auto pitch = main_->addPitchControls();
    bindControl(*pitch.semitones, pitchSemitonesId);
    bindControl(*pitch.power, pitchEnabledId);
    bindControl(*pitch.step, pitchStepId);
    bindControl(*pitch.tonality, pitchTonalityId);
    bindControl(*pitch.buffer, pitchWindowId);
    bindControl(*pitch.mix, pitchMixId);
    refreshSpread();
    add_child(std::move(main));
    auto settings = std::make_unique<SettingsScreen>(offlineTierTest_ ? std::string{} : editorPreferencesPath(),
        [this] { showSettings(false); },
        [this](bool show) {
          showGate_ = show;
          updateGateVisibility();
        },
#if defined(T3K_PREVIEW_TEST_COMMIT)
        "0.0.5 preview test " T3K_PREVIEW_TEST_COMMIT,
#else
        PULP_PLUGIN_VERSION,
#endif
        [this] { showAbout(true); },
        [this](bool show) { main_->setInfoBarVisible(show); },
        [this] { return processor_.gpuDelayState(); },
        [this](bool a2, GpuDelayChoice choice) {
          processor_.setGpuDelayChoice(a2, choice);
          updateMainGpuStatus(processor_.gpuStatus());
        },
        [this] {
          processor_.resetGpuDelayToSafe();
          updateMainGpuStatus(processor_.gpuStatus());
        });
    settings_ = settings.get();
    updatePitchVisibility();
    settings_->set_visible(false);
    add_child(std::move(settings));
    // Handle only keys the host offers this editor. Claiming dialog focus
    // here would take Space and Return away from DAW transport on macOS.
    on_global_key = [this](const vellum::view::KeyEvent& key) {
      if (key.key != vellum::view::KeyCode::escape || !key.is_down || key.is_repeat ||
          key.modifiers != 0 || !visible() || !settings_->visible() || dialog_.open() ||
          vellum::view::root_overlay_owns_keyboard(*this)) return false;
      auto* focus = vellum::view::focused_input_under_root(*this);
      if (focus && (focus->accepts_text_input() || focus->accepts_navigation_input())) return false;
      showSettings(false);
      return true;
    };
    if (!offlineTierTest_) {
      addAboutView();
      addCatalogView();
    }
    refreshBlock();
  }

  pulp::format::ViewSize editor_view_size() const {
    return {
        .preferred_width = MainScreen::designWidth,
        .preferred_height = MainScreen::designHeight,
        .min_width = MainScreen::designWidth,
        .min_height = MainScreen::designHeight,
        .max_width = 2 * MainScreen::designWidth,
        .max_height = 2 * MainScreen::designHeight,
        .aspect_ratio = static_cast<double>(MainScreen::designWidth) /
                        static_cast<double>(MainScreen::designHeight),
        .design_width = MainScreen::designWidth,
        .design_height = MainScreen::designHeight,
        .viewport_policy = pulp::format::ViewportPolicy::Responsive,
    };
  }
  ~LevelControls() override {
    blockInfoJob_.cancel();
    modelStepJob_.cancel();
    modelPickerJob_.cancel();
    closeTuner();
    stopMetering();
  }

  void editor_opened() {
    refreshBlock();
    updateMetering();
  }

  void editor_idle() {
    if (processor_.serviceA2Control()) refreshBlock();
    if (processor_.restoreGeneration() != lastRestoreGeneration_) refreshBlock();
    refreshSpread();
    if (offlineTierTest_) return; // Never start catalog, artwork or saved sign-in work in the harness.
    updateGateVisibility();
    updatePitchVisibility();
    refreshAlign();
    const bool showLaneRail = processor_.hasBranchedRouting() && !detailOpen_ && !tunerOpen_;
    main_->setLanePolarity(showLaneRail, processor_.lanePolarity());
    main_->setLaneSolo(showLaneRail, processor_.laneSolo());
    main_->setLanePan(showLaneRail, processor_.lanePanAvailable(), processor_.lanePan());
    finishCatalogModelStep();
    finishModelPicker();
    finishBlockInfo();
    if (tunerOpen_) main_->setTunerReading(processor_.tuner().read());
    updateBlockSpectrum();
    for (auto* card : catalogCards_) card->updateArtwork();
    for (auto& [url, artwork] : chainArtwork_)
      if (artwork->update()) main_->request_repaint();
    const auto now = std::chrono::steady_clock::now();
    if (mainNoticeUntil_ != std::chrono::steady_clock::time_point{} && now >= mainNoticeUntil_) {
      mainNoticeUntil_ = {};
      main_->setNotice({});
    }
    if (metering_) {
      const float elapsed = std::chrono::duration<float>(now - lastMeterUpdate_).count();
      if (now >= nextGpuRefresh_) {
        updateMainGpuStatus(processor_.gpuStatus());
        main_->setCpuLoad(processor_.takeCallbackLoadPercent());
        nextGpuRefresh_ = now + std::chrono::milliseconds(250);
      }
      if (elapsed >= 1.0f / 60.0f) {
        lastMeterUpdate_ = now;
        const auto peaks = processor_.takeMeterPeaks();
        main_->setMeterPeaks(peaks.input, peaks.left, peaks.right, peaks.stereo, elapsed);
        if (meteredBlock_) {
          const auto peaks = processor_.takeBlockMeterPeaks(*meteredBlock_);
          main_->setBlockMeterPeaks(peaks.input, peaks.output, elapsed);
        }
      }
    }
    const bool wasSignedIn = catalogAuth_.signedIn();
    if (refreshCatalogAuth()) {
      if (wasSignedIn && !catalogAuth_.signedIn() && catalog_->visible()) {
        catalogSearch_->set_text("");
        requestCatalog({}, 1);
      }
      if (signIn_ && signIn_->visible() && catalogAuth_.signedIn()) {
        finishCatalogSignIn();
      }
    }
    finishCatalogLoginRequest();
    if (awaitingBlockInfoSignIn_ && !catalogAuth_.refreshing()) {
      awaitingBlockInfoSignIn_ = false;
      if (main_->blockInfoOpen() && processor_.blockNames(selected_).toneId == blockInfoToneId_)
        requestBlockInfo();
    }
    if (afterRestore_ && !catalogAuth_.refreshing()) std::exchange(afterRestore_, {})();
    resumePendingCatalogTone();
    if (finishCatalogDownload()) return;
    if (!catalogResult_ || !catalogJob_.is_finished()) return;
    applyCatalogResult(std::exchange(catalogResult_, {}));
  }

private:
  bool finishCatalogDownload() {
    if (catalogDownload_ && catalogJob_.is_finished()) {
      auto download = std::exchange(catalogDownload_, {});
      setCatalogPicking({});
      if (download->asset.needsSignIn) refreshCatalogAuth();
      if (!download->asset.error.empty()) {
        catalogStatus_->set_visible(true);
        catalogStatus_->set_text(download->asset.error);
        return true;
      }
      try {
        const auto& tone = download->tone;
        processor_.loadCatalogAsset(std::move(download->asset.bytes), tone.format == "nam",
                                    download->append, catalogReplace_,
                                    {tone.title, download->model.title, tone.artwork, tone.id,
                                     download->model.id, 1, download->hasOtherModels, tone.gear,
                                     download->model.modelPosition, download->model.modelCount > 0
                                         ? download->model.modelCount : tone.modelCount},
                                    download->restoreGeneration);
        shareToneId_ = tone.id;
        shareToneUrl_ = tone.url;
        const bool replaced = catalogReplace_.has_value();
        if (replaced) {
          selected_ = catalogReplace_->index;
          detailOpen_ = true;
        } else if (download->append) {
          selected_ = processor_.blockCount() - 1;
          if (catalogPurpose_ == CatalogPurpose::append) detailOpen_ = true;
        }
        closeCatalog();
        refreshBlock();
        status_->set_text(replaced ? "Catalog asset replaced" :
                          download->append ? "Catalog asset appended" : "Catalog asset loaded");
      } catch (const std::exception& error) {
        if (staleCatalogReplacement()) {
          showStaleCatalogRequest();
        } else {
          catalogStatus_->set_visible(true);
          catalogStatus_->set_text(error.what());
        }
      }
      return true;
    }
    return false;
  }
  void applyCatalogResult(std::shared_ptr<CatalogResult> result) {
    if (result->needsSignIn) refreshCatalogAuth();
    vellum::view::View* gridRow = nullptr;
    for (std::size_t index = 0; index < result->tones.size(); ++index) {
      if (index % 2 == 0) {
        auto row = std::make_unique<vellum::view::View>();
        row->flex().direction = vellum::view::FlexDirection::row;
        row->flex().gap = 16;
        row->flex().preferred_height = 136;
        row->flex().flex_shrink = 0;
        gridRow = row.get();
        catalogTones_->add_child(std::move(row));
      }
      auto& tone = result->tones[index];
      auto card = std::make_unique<CatalogCard>(tone, CatalogCard::Kind::tone, [this, tone] {
        if (tone.id > 0 && (tone.format == "nam" || tone.format == "ir")) {
          // Kept until a restore has finished. Only then is it known whether
          // the user has to sign in.
          if constexpr (!CatalogSignIn::clientId.empty()) {
            pendingCatalogTone_ = tone;
            pendingCatalogToneGeneration_ = processor_.restoreGeneration();
          } else {
            catalogStatus_->set_visible(true);
            catalogStatus_->set_text("Sign-in is unavailable in this build");
          }
        }
      });
      catalogCards_.push_back(card.get());
      gridRow->add_child(std::move(card));
      if (index % 2 == 0 && index + 1 == result->tones.size()) {
        auto spacer = std::make_unique<vellum::view::View>();
        spacer->flex().flex_grow = 1;
        spacer->flex().flex_basis = 0;
        gridRow->add_child(std::move(spacer));
      }
    }
    catalogScroll_->setRows((result->tones.size() + 1) / 2, 136);
    if (!result->error.empty()) {
      catalogStatus_->set_text(catalogPersistenceWarning_.empty() ? result->error
          : catalogPersistenceWarning_ + " · " + result->error);
    } else if (result->tones.empty()) {
      catalogStatus_->set_text(catalogPersistenceWarning_.empty() ? "No tones match. Try fewer filters."
          : catalogPersistenceWarning_ + " · No tones match. Try fewer filters.");
    } else {
      const auto resultStatus = result->totalPages > 1
          ? "Results · Page " + std::to_string(catalogPage_) + " of " + std::to_string(result->totalPages)
          : "";
      catalogStatus_->set_text(catalogPersistenceWarning_.empty() ? resultStatus
          : catalogPersistenceWarning_ + (resultStatus.empty() ? "" : " · " + resultStatus));
    }
    catalogStatus_->set_visible(!catalogStatus_->text().empty());
    refreshCatalogNavigation(result->error.empty() && !result->tones.empty() ? result->totalPages : 0);
  }

public:
  void editor_closing() {
    dialog_.cancel();
    modelPickerJob_.cancel();
    modelPickerRequest_.reset();
    main_->closeModelPicker();
    if ((catalog_ && catalog_->visible()) || (signIn_ && signIn_->visible())) closeCatalog();
    stopMetering();
  }

private:
  enum class Asset { Model, Impulse, Preset, LocalTone };
  enum class CatalogPurpose { browse, append, replace };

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

  void updateMetering() {
    if (!main_->visible()) {
      stopMetering();
    } else if (!metering_) {
      lastMeterUpdate_ = std::chrono::steady_clock::now();
      processor_.takeMeterPeaks();
      processor_.setMetering(true);
      metering_ = true;
    }
    updateBlockMetering();
  }

  void updateBlockMetering() {
    const auto target = metering_ && detailOpen_ ? std::optional{selected_} : std::nullopt;
    if (target == meteredBlock_) return;
    if (meteredBlock_) processor_.setBlockMetering(*meteredBlock_, false);
    meteredBlock_ = target;
    if (meteredBlock_) {
      processor_.takeBlockMeterPeaks(*meteredBlock_);
      processor_.setBlockMetering(*meteredBlock_, true);
    }
    main_->resetBlockMeters();
  }

  void updateBlockSpectrum() {
    const auto target = metering_ && main_->blockEqOpen() ? meteredBlock_ : std::nullopt;
    auto& spectrum = processor_.blockSpectrum();
    if (target != spectrumBlock_) {
      if (spectrumBlock_) spectrum.close();
      spectrumBlock_.reset();
      main_->setBlockSpectrum(std::nullopt);
      if (target && spectrum.open(*target)) spectrumBlock_ = target;
    }
    if (!spectrumBlock_) return;
    const auto now = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::duration<double>(now - lastSpectrumUpdate_).count();
    if (elapsed < 1.0 / 30.0) return;
    lastSpectrumUpdate_ = now;
    main_->setBlockSpectrum(spectrum.read(elapsed));
  }

  void stopMetering() {
    if (spectrumBlock_) {
      processor_.blockSpectrum().close();
      spectrumBlock_.reset();
      main_->setBlockSpectrum(std::nullopt);
    }
    closeTuner();
    if (!metering_) return;
    processor_.setMetering(false);
    metering_ = false;
    updateBlockMetering();
  }

  void toggleTuner() {
    if (tunerOpen_) {
      closeTuner();
      return;
    }
    if (!processor_.tuner().open()) {
      showMainNotice("The tuner is already in use");
      return;
    }
    tunerOpen_ = true;
    detailOpen_ = false;
    refreshBlock();
    processor_.tuner().setMuted(tunerMuted_);
    main_->setTuner(true, tunerMuted_);
  }

  void toggleTunerMute() {
    if (!tunerOpen_) return;
    tunerMuted_ = !tunerMuted_;
    processor_.tuner().setMuted(tunerMuted_);
    main_->setTuner(true, tunerMuted_);
  }

  void closeTuner() {
    if (!tunerOpen_) return;
    processor_.tuner().close();
    tunerOpen_ = false;
    main_->setTuner(false, false);
  }

  void showControls(bool show) {
    main_->set_visible(!show);
    controls_->set_visible(show);
    updateMetering();
  }

  void selectGpu(bool requested) {
    try {
      processor_.setGpuRequested(requested);
      // Switching engines can replace the asset backing the displayed tiers.
      refreshBlock();
      mainNoticeUntil_ = {};
      main_->setNotice({});
      showGpuStatus();
    } catch (const std::exception& error) {
      gpu_->set_on(processor_.gpuStatus().requested);
      status_->set_text(error.what());
      showMainNotice(error.what());
    }
  }

  void showMainNotice(std::string text) {
    mainNoticeUntil_ = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    main_->setNotice(std::move(text));
  }

  void updateGateVisibility() {
    const bool show = showGate_ || processor_.state().get_value(gateEnabledId) >= .5f;
    mainGateKnob_->set_visible(show);
    mainGatePower_->set_visible(show);
  }

  void updatePitchVisibility() {
    const bool enabled = processor_.state().get_value(pitchEnabledId) >= .5f;
    main_->setPitchFaceplate(settings_->showsPitch() || enabled, enabled,
                            processor_.state().get_value(pitchStepId) >= .5f, mainGateKnob_->visible());
  }

  void showSettings(bool show) {
    if (show) settings_->refresh();
    main_->set_visible(!show);
    settings_->set_visible(show);
    if (!show) refreshBlock();
    updateMetering();
  }

  void showAbout(bool show) {
    if (show) aboutFromSettings_ = settings_->visible();
    settings_->set_visible(!show && aboutFromSettings_);
    controls_->set_visible(!show && !aboutFromSettings_);
    about_->set_visible(show);
  }

  void addCatalogView() {
    auto catalog = std::make_unique<vellum::view::View>();
    catalog->flex().direction = vellum::view::FlexDirection::column;
    catalog->set_background_color(vellum::canvas::Color::rgba(0, 0, 0, 1));
    catalog->flex().padding_left = 32;
    catalog->flex().padding_right = 32;
    catalog->flex().gap = 10;
    catalog->flex().flex_grow = 1;
    catalog->add_child(std::make_unique<CatalogHeader>());
    auto heading = std::make_unique<vellum::view::View>();
    heading->flex().direction = vellum::view::FlexDirection::row;
    heading->flex().align_items = vellum::view::FlexAlign::center;
    heading->flex().gap = 10;
    heading->flex().preferred_height = 36;
    heading->flex().flex_shrink = 0;
    catalogBack_ = addButton(*heading, "←", [this] {
      closeCatalog();
    }, 28);
    catalogBack_->set_access_label("Back");
    auto title = std::make_unique<vellum::view::Label>("SELECT TONE");
    title->set_font_family("monospace");
    title->set_font_size(16);
    heading->add_child(std::move(title));
    catalog->add_child(std::move(heading));

    auto search = std::make_unique<vellum::view::View>();
    search->flex().direction = vellum::view::FlexDirection::row;
    search->flex().justify_content = vellum::view::FlexJustify::space_between;
    search->flex().flex_shrink = 0;
    search->flex().preferred_height = 38;
    auto input = std::make_unique<vellum::view::TextEditor>();
    input->placeholder = "Search…";
    input->max_length = 256;
    input->set_access_label("Search tones");
    input->flex().flex_grow = 1;
    input->on_return = [this](const std::string&) { searchCatalog(); };
    catalogSearch_ = input.get();
    search->add_child(std::move(input));
    addButton(*search, "Search", [this] { searchCatalog(); }, 88);
    catalogSearchRow_ = search.get();
    catalog->add_child(std::move(search));

    auto filters = std::make_unique<vellum::view::View>();
    filters->flex().direction = vellum::view::FlexDirection::row;
    filters->flex().gap = 10;
    filters->flex().preferred_height = 38;
    filters->flex().flex_shrink = 0;
    for (const auto& gear : catalogGears) {
      auto chip = std::make_unique<CatalogGearChip>(gear);
      chip->on_toggle = [this, id = gear.id](bool on) {
        catalogGear_ = on ? id : std::string_view{};
        refreshCatalogFilters();
        requestCatalog(catalogQuery_, 1);
      };
      catalogGearChips_.push_back(chip.get());
      filters->add_child(std::move(chip));
    }
    catalog->add_child(std::move(filters));

    auto status = std::make_unique<vellum::view::Label>();
    status->set_text_align(vellum::view::LabelAlign::center);
    status->flex().preferred_height = 42;
    status->flex().flex_shrink = 0;
    catalogStatus_ = status.get();
    catalog->add_child(std::move(status));

    auto scroll = std::make_unique<FixedRowScroll>();
    scroll->flex().flex_grow = 1;
    catalogTones_ = &scroll->content();
    catalogScroll_ = scroll.get();
    catalog->add_child(std::move(scroll));

    auto pages = std::make_unique<vellum::view::View>();
    pages->flex().direction = vellum::view::FlexDirection::row;
    pages->flex().justify_content = vellum::view::FlexJustify::space_around;
    pages->flex().flex_shrink = 0;
    pages->flex().preferred_height = 36;
    catalogPrevious_ = addButton(*pages, "Previous", [this] {
      if (catalog_->visible() && catalogPrevious_->is_enabled() && catalogPrevious_->effectively_enabled())
        requestCatalogPage(catalogPage_ - 1);
    }, 100);
    catalogBrowse_ = addButton(*pages, "Trending", [this] {
      catalogSearch_->set_text("");
      requestCatalog({}, 1);
    }, 100);
    catalogNext_ = addButton(*pages, "Next", [this] {
      if (catalog_->visible() && catalogNext_->is_enabled() && catalogNext_->effectively_enabled())
        requestCatalogPage(catalogPage_ + 1);
    }, 100);

    if constexpr (!CatalogSignIn::clientId.empty()) {
      catalogSignIn_ = addButton(*pages, "", [this] {
        if (catalogSignIn_) activateAccount(catalogSignIn_->label(), false);
      }, 110);
    }
    catalog->add_child(std::move(pages));
    catalog_ = catalog.get();
    refreshCatalogFilters();
    catalog_->set_visible(false);
    add_child(std::move(catalog));
    if constexpr (!CatalogSignIn::clientId.empty()) addCatalogSignInView();
  }

  void addCatalogSignInView() {
    using namespace vellum::view;
    auto panel = std::make_unique<View>();
    panel->set_background_color(vellum::canvas::Color::rgba(0, 0, 0, 1));
    panel->flex().flex_grow = 1;
    panel->flex().gap = 16;
    panel->flex().padding_left = 32;
    panel->flex().padding_right = 32;
    panel->add_child(std::make_unique<CatalogHeader>());

    auto back = addButton(*panel, "← Back to tones", [this] {
      if (!signIn_->visible()) return;
      pendingCatalogTone_.reset();
      catalogLogin_.dismiss(catalogAuth_);
      showCatalogSignIn(false);
      refreshCatalogSignIn();
    }, 130);
    back->flex().align_self = FlexAlign::start;
    back->flex().preferred_height = 34;

    auto content = std::make_unique<View>();
    content->flex().align_items = FlexAlign::center;
    content->flex().gap = 16;
    auto heading = std::make_unique<Label>("Sign in to TONE3000");
    heading->set_font_size(24);
    content->add_child(std::move(heading));

    auto status = std::make_unique<Label>();
    status->set_text_align(LabelAlign::center);
    status->flex().preferred_width = 480;
    status->flex().preferred_height = 24;
    catalogAuthStatus_ = status.get();
    content->add_child(std::move(status));

    auto cards = std::make_unique<View>();
    cards->flex().direction = FlexDirection::row;
    cards->flex().align_items = FlexAlign::center;
    cards->flex().gap = 20;
    cards->flex().preferred_height = 160;
    auto qr = std::make_unique<SignInQr>();
    signInQr_ = qr.get();
    cards->add_child(std::move(qr));

    auto actions = std::make_unique<View>();
    actions->flex().gap = 8;
    actions->flex().preferred_width = 236;
    auto code = std::make_unique<TextEditor>();
    code->read_only = true;
    code->set_font_size(22);
    code->set_font_family("monospace");
    code->set_access_label("Device code");
    code->flex().preferred_height = 46;
    signInCode_ = code.get();
    actions->add_child(std::move(code));
    addButton(*actions, "Copy Code", [this] {
      if (catalogAuth_.code.empty()) return;
      const bool copied = vellum::platform::Clipboard::set_text(catalogAuth_.code);
      catalogAuthStatus_->set_text(copied ? "Code copied" : "Could not copy code");
    }, 236)->flex().preferred_height = 32;
    addButton(*actions, "Open TONE3000", [this] {
      if (!catalogAuth_.verificationCompleteUrl.empty())
        pulp::platform::open_url(catalogAuth_.verificationCompleteUrl);
    }, 236)->flex().preferred_height = 32;
    addButton(*actions, "Copy Link", [this] {
      if (catalogAuth_.verificationCompleteUrl.empty()) return;
      const bool copied = vellum::platform::Clipboard::set_text(catalogAuth_.verificationCompleteUrl);
      catalogAuthStatus_->set_text(copied ? "Link copied" : "Could not copy link");
    }, 236)->flex().preferred_height = 32;

    cards->add_child(std::move(actions));
    signInCards_ = cards.get();
    content->add_child(std::move(cards));
    signInRetry_ = addButton(*content, "Get a new code", [this] {
      if (catalogAuth_.sessionCurrent() && CatalogLoginIntent::retry(catalogAuth_, signIn_->visible()))
        refreshCatalogSignIn();
    }, 180);
    signInRetry_->flex().preferred_height = 34;
    panel->add_child(std::move(content));
    signIn_ = panel.get();
    signIn_->set_visible(false);
    add_child(std::move(panel));
    refreshCatalogSignIn();
  }

  void activateAccount(std::string_view displayed, bool fromMenu) {
    // A shared session may change after painting. Never turn a stale click
    // into the opposite action, especially a logout.
    if (displayed.empty() || displayed != catalogAuth_.accountLabel() || !catalogAuth_.sessionCurrent()) return;
    if (catalogAuth_.hasAccount()) {
      signOutCatalog();
      return;
    }
    if (fromMenu) openCatalog();
    beginCatalogSignIn();
  }

  void showAccountMenu() {
    MainScreen::MenuRows rows{{"Settings", [this] { showSettings(true); }}};
    if constexpr (!CatalogSignIn::clientId.empty()) {
      rows.emplace_back(catalogAuth_.accountLabel(), [this] {
        activateAccount(main_->displayedAccountLabel(), true);
      });
    }
    main_->showAccountMenu(std::move(rows));
  }

  void beginCatalogSignIn() {
    if constexpr (CatalogSignIn::clientId.empty()) return;
    catalogLogin_.request();
    finishCatalogLoginRequest();
  }

  void finishCatalogLoginRequest() {
    const auto label = catalogAuth_.accountLabel();
    if (!catalogLogin_.take(catalogAuth_.refreshing() || label.empty() || !catalogAuth_.sessionCurrent(),
                            catalogAuth_.signedIn())) return;
    if (catalogAuth_.hasAccount()) {
      // A saved account is never replaced by a new sign-in behind the user's back.
      catalogStatus_->set_visible(true);
      catalogStatus_->set_text(savedSignInUnreadable);
      return;
    }
    catalogAuth_.start();
    // Retry visibility depends on the panel already being open, including
    // when the request fails immediately and no worker will update it.
    showCatalogSignIn(true);
    refreshCatalogSignIn();
  }

  void signOutCatalog() {
    if (offlineTierTest_) throw std::logic_error("the harness must not erase a real sign-in");
    catalogLogin_.cancel();
    afterRestore_ = {};
    const bool signedOut = catalogAuth_.signOut();
    if (signedOut) {
      catalogAuth_.status = CatalogSignIn::signOutStatus(true);
      catalogPersistenceWarning_.clear();
    } else {
      catalogPersistenceWarning_ = catalogAuth_.status;
      showMainNotice(catalogAuth_.status);
    }
    catalogSearch_->set_text("");
    if (catalog_->visible()) requestCatalog({}, 1);
    refreshCatalogSignIn();
  }

  void showCatalogSignIn(bool show) {
    signIn_->set_visible(show);
    catalog_->set_visible(!show);
  }

  void openCatalog(CatalogPurpose purpose = CatalogPurpose::browse) {
    if (offlineTierTest_) throw std::logic_error("the harness must not start a catalog request");
    catalogReplace_ = purpose == CatalogPurpose::replace ? processor_.catalogReplaceTarget(selected_) : std::nullopt;
    if (purpose == CatalogPurpose::replace && !catalogReplace_) {
      showMainNotice("The selected block is no longer available");
      refreshBlock();
      return;
    }
    catalogPurpose_ = purpose;
    refreshCatalogAuth(CatalogActivity::catalogAction);
    catalogFromMain_ = main_->visible();
    main_->set_visible(false);
    updateMetering();
    controls_->set_visible(false);
    catalog_->set_visible(true);
    catalogSearch_->set_text("");
    requestCatalog({}, 1);
  }

  void searchCatalog() {
    auto query = catalogSearch_->text();
    const auto first = query.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
      requestCatalog({}, 1);
      return;
    }
    query = query.substr(first, query.find_last_not_of(" \t\r\n") - first + 1);
    if (query.size() > 256) {
      catalogStatus_->set_text("Search text is too long");
      return;
    }
    requestCatalog(std::move(query), 1);
  }

  void requestCatalog(std::string query, int page) {
    refreshCatalogAuth();
    cancelCatalogRequest();
    if (!query.empty() && !catalogAuth_.signedIn()) {
      catalogStatus_->set_visible(true);
      catalogStatus_->set_text(CatalogSignIn::clientId.empty() ?
          "Sign-in is unavailable in this build" : "Sign in to search TONE3000");
      return;
    }
    catalogQuery_ = std::move(query);
    requestCatalogPage(page);
  }

  void refreshCatalogFilters() {
    const bool authenticated = catalogAuth_.signedIn();
    catalogSearchRow_->set_visible(authenticated);
    catalogBrowse_->set_label(authenticated ? "Browse" : "Trending");
    for (std::size_t i = 0; i < std::size(catalogGears); ++i) {
      catalogGearChips_[i]->set_on(catalogGear_ == catalogGears[i].id);
    }
    if (catalogPrevious_->visible() != authenticated) refreshCatalogNavigation(0);
  }

  // Keep the signed-in row in place while loading and when a search has
  // only one page. TextButton and View gate separate paths for input.
  void refreshCatalogNavigation(int pages) {
    const bool authenticated = catalogAuth_.signedIn();
    const auto update = [authenticated](ActionButton& button, bool canPage) {
      const bool enabled = authenticated && canPage;
      button.set_visible(authenticated);
      button.set_enabled(enabled);
      button.View::set_enabled(enabled);
      button.set_access_disabled(enabled ? "" : "true");
      button.request_repaint();
    };
    update(*catalogPrevious_, pages > 1 && catalogPage_ > 1);
    update(*catalogNext_, catalogPage_ < pages);
  }

  void beginCatalogPage(int page) {
    refreshCatalogFilters();
    clearCatalogCards();
    catalogStatus_->set_visible(true);
    catalogPage_ = page;
    refreshCatalogNavigation(0);
    catalogStatus_->set_text(!catalogPersistenceWarning_.empty() ? catalogPersistenceWarning_ :
        !catalogAuth_.signedIn() ? "Loading trending tones…" : "Searching TONE3000…");
  }

  void requestCatalogPage(int page) {
    refreshCatalogAuth();
    cancelCatalogRequest();
    beginCatalogPage(page);
    catalogResult_ = std::make_shared<CatalogResult>();
    catalogJob_ = catalogJobs().submit({.name = "TONE3000 catalog"},
        [result = catalogResult_, session = catalogAuth_.session(), query = catalogQuery_,
         gear = catalogGear_, page](auto& job) {
      try {
        *result = withCatalogToken(*session, [&](const std::string& token) {
          return fetchCatalogTones(job, query, page, token, gear);
        });
      } catch (const std::exception&) {
        result->error = "Could not load tones";
      }
    });
  }

  void cancelCatalogRequest() {
    catalogJob_.cancel();
    catalogResult_.reset();
    if (catalogDownload_) setCatalogPicking({});
    catalogDownload_.reset();
    pendingCatalogTone_.reset();
  }

  struct CatalogDownload {
    CatalogTone tone;
    CatalogTone model;
    CatalogAsset asset;
    bool hasOtherModels = false;
    bool append = false;
    uint64_t restoreGeneration = 0;
  };

  void setCatalogPicking(std::optional<int> id) {
    for (auto* card : catalogCards_) card->setPicking(id);
  }

  void resumePendingCatalogTone() {
    if (!pendingCatalogTone_ || (!catalogAuth_.signedIn() && catalogAuth_.refreshing())) return;
    const auto tone = std::exchange(pendingCatalogTone_, {});
    downloadCatalogModel(*tone, pendingCatalogToneGeneration_);
  }

  bool staleCatalogReplacement() const {
    if (!catalogReplace_) return false;
    const auto identity = catalogReplace_->identity.lock();
    const auto current = processor_.catalogReplaceTarget(catalogReplace_->index);
    return !identity || !current || current->identity.lock() != identity ||
        current->restoreGeneration != catalogReplace_->restoreGeneration;
  }

  void showStaleCatalogRequest() {
    if (staleCatalogReplacement()) {
      closeCatalog();
      constexpr auto message = "The session changed. Reopen the catalog to replace a block.";
      status_->set_text(message);
      showMainNotice(message);
      return;
    }
    catalogStatus_->set_visible(true);
    catalogStatus_->set_text("The session changed. Select the catalog item again.");
  }

  void downloadCatalogModel(const CatalogTone& tone, uint64_t requestGeneration) {
    if (staleCatalogReplacement() || requestGeneration != processor_.restoreGeneration()) {
      showStaleCatalogRequest();
      return;
    }
    if (catalogDownload_) return;
    refreshCatalogAuth(CatalogActivity::catalogAction);
    if (!catalogAuth_.signedIn()) {
      queueCatalogToneForSignIn(tone, requestGeneration);
      return;
    }
    cancelCatalogRequest();
    auto download = std::make_shared<CatalogDownload>();
    download->tone = tone;
    download->append = catalogPurpose_ == CatalogPurpose::append;
    download->restoreGeneration = requestGeneration;
    catalogStatus_->set_visible(false);
    setCatalogPicking(tone.id);
    catalogDownload_ = download;
    catalogJob_ = catalogJobs().submit({.name = "TONE3000 model download"},
        [download, session = catalogAuth_.session()](auto& job) {
      try {
        auto fetchAsset = [&](const std::string& url) {
          return withCatalogToken(*session, [&](const std::string& token) {
            return downloadCatalogAsset(job, url, token);
          });
        };
        auto models = withCatalogToken(*session, [&](const std::string& token) {
          return fetchCatalogModels(job, download->tone, 1, token);
        });
        auto result = downloadFirstCatalogModel(std::move(models), fetchAsset);
        download->hasOtherModels = result.hasOtherModels;
        download->model = std::move(result.model);
        download->asset = std::move(result.asset);
      } catch (const std::exception&) {
        download->asset.error = "Could not download the model";
      }
    });
  }

  void queueCatalogToneForSignIn(const CatalogTone& tone,
                                 std::optional<uint64_t> requestGeneration = {}) {
    if (catalogAuth_.hasAccount() && !catalogAuth_.refreshing()) {
      // A retained account that could not be restored must be repaired or
      // signed out explicitly. Do not keep retrying a catalog card every idle
      // pass while the saved-sign-in error is visible.
      pendingCatalogTone_.reset();
      if (!signIn_ || !signIn_->visible()) beginCatalogSignIn();
      return;
    }
    // Keep the card selection while the user completes manual sign-in.
    // Without this assignment a failed saved-account restore consumes the
    // pending tone before the device-code flow can finish.
    pendingCatalogTone_ = tone;
    pendingCatalogToneGeneration_ = requestGeneration.value_or(processor_.restoreGeneration());
    if (!catalogAuth_.refreshing() && (!signIn_ || !signIn_->visible())) beginCatalogSignIn();
  }

  void finishCatalogSignIn() {
    // A tone card can have queued a download while the user completed device
    // sign-in. Keep the existing cards in place and let the idle pass start
    // the download against the new session. Refreshing here would clear the
    // cards before the download starts, leaving an empty catalog on failure.
    showCatalogSignIn(false);
    if (pendingCatalogTone_) return;
    requestCatalog(catalogQuery_, 1);
  }

  void clearCatalogCards() {
    catalogCards_.clear();
    while (catalogTones_->child_count() > 0)
      catalogTones_->remove_child(catalogTones_->child_at(0));
    catalogScroll_->setRows(0, 0);
  }

  void closeCatalog() {
    catalogLogin_.dismiss(catalogAuth_);
    cancelCatalogRequest();
    catalogReplace_.reset();
    if (signIn_) signIn_->set_visible(false);
    refreshCatalogSignIn();
    clearCatalogCards();
    catalog_->set_visible(false);
    showControls(!catalogFromMain_);
    if (main_->blockInfoOpen()) requestBlockInfo();
  }

  void requestBlockInfo() {
    blockInfoJob_.cancel();
    pendingBlockInfo_.reset();
    awaitingBlockInfoSignIn_ = false;
    blockInfoToneId_ = processor_.blockNames(selected_).toneId;
    if (blockInfoToneId_ <= 0) return;
    refreshCatalogAuth(CatalogActivity::catalogAction);
    if (catalogAuth_.refreshing()) {
      awaitingBlockInfoSignIn_ = true;
      main_->setBlockInfo("Loading tone details…");
      return;
    }
    if (!catalogAuth_.signedIn()) {
      if (catalogAuth_.hasAccount()) main_->setBlockInfo(savedSignInUnreadable);
      else main_->setBlockInfo("Sign in to TONE3000 to see tone details.", true);
      return;
    }
    main_->setBlockInfo("Loading tone details…");
    pendingBlockInfo_ = std::make_shared<CatalogToneInfo>();
    blockInfoJob_ = catalogJobs().submit({.name = "TONE3000 tone details"},
        [result = pendingBlockInfo_, id = blockInfoToneId_,
         session = catalogAuth_.session()](auto& job) {
      try {
        *result = withCatalogToken(*session, [&](const std::string& token) {
          return fetchCatalogToneInfo(job, id, token);
        });
      } catch (const std::exception&) {
        result->error = "Failed to load tone details.";
      }
    });
  }

  void finishBlockInfo() {
    if (!pendingBlockInfo_ || !blockInfoJob_.is_finished()) return;
    auto result = std::exchange(pendingBlockInfo_, {});
    if (!main_->blockInfoOpen() || processor_.blockNames(selected_).toneId != blockInfoToneId_) return;
    if (result->needsSignIn) {
      refreshCatalogAuth();
      main_->setBlockInfo("Sign in to TONE3000 to see tone details.", true);
    } else if (!result->error.empty()) {
      main_->setBlockInfo(std::move(result->error));
    } else {
      main_->setBlockInfoDescription(std::move(result->description), std::move(result->creator));
      main_->setBlockInfoCounts(result->counts);
      shareToneId_ = blockInfoToneId_;
      shareToneUrl_ = std::move(result->url);
    }
  }

  CatalogTone selectedTone(const Processor::BlockNames& names, bool isModel) const {
    return {.title = names.tone,
            .url = names.toneId == shareToneId_ ? shareToneUrl_ : std::string{},
            .id = names.toneId,
            .format = isModel ? "nam" : "ir",
            .gear = names.gear, .artwork = names.artwork, .modelCount = names.modelCount};
  }

  // Resume after saved-account lookup only while the host/preset state that
  // requested this action is still current.
  void deferCatalogModelAction(std::function<void()> action, uint64_t requestGeneration) {
    afterRestore_ = [this, action = std::move(action), block = selected_,
                     tone = processor_.blockNames(selected_).toneId, requestGeneration] {
      if (processor_.restoreGeneration() == requestGeneration && main_->visible() &&
          selected_ == block && processor_.blockNames(selected_).toneId == tone) {
#if defined(T3K_TEST_CATALOG_GENERATION) && T3K_TEST_CATALOG_GENERATION
        if (deferredAfterGenerationCheckForTest_) std::exchange(deferredAfterGenerationCheckForTest_, {})();
#endif
        action();
      }
    };
  }

  bool canChangeCatalogModel(std::function<void()> action, uint64_t requestGeneration) {
#if defined(T3K_TEST_CATALOG_GENERATION) && T3K_TEST_CATALOG_GENERATION
    if (completeCatalogStepForTest_) return true;
#endif
    refreshCatalogAuth(CatalogActivity::catalogAction);
    if (catalogAuth_.signedIn()) return true;
    if (catalogAuth_.refreshing()) {
      deferCatalogModelAction(std::move(action), requestGeneration);
      return false;
    }
    showMainNotice(catalogAuth_.hasAccount() ? savedSignInUnreadable : "Sign in to switch catalog models");
    return false;
  }

  struct PendingModelPicker {
    Processor::CatalogReplaceTarget target;
    Processor::BlockNames names;
    bool isModel = false;
    CatalogResult result;
  };

  void chooseCatalogModel(std::optional<Processor::CatalogSelection> request = {}) {
    if (modelStep_) return;
    const auto selection = request ? std::move(request) : processor_.catalogSelection(selected_);
    if (!selection || selected_ != selection->target.index || selection->names.toneId <= 0 ||
        !canChangeCatalogModel([this, selection] { chooseCatalogModel(selection); },
                               selection->target.restoreGeneration)) return;
    modelPickerJob_.cancel();
    auto pending = std::make_shared<PendingModelPicker>(
        PendingModelPicker{selection->target, selection->names, selection->isModel, {}});
    modelPickerRequest_ = pending;
    main_->openModelPicker([this, pending](int id) { pickCatalogModel(*pending, id); });
    modelPickerJob_ = catalogJobs().submit({.name = "TONE3000 list block captures"},
        [pending, tone = selectedTone(selection->names, selection->isModel),
         session = catalogAuth_.session()](auto& job) {
      try {
        pending->result = collectCatalogModelPages([&](int page) {
          if (job.is_cancelled()) return CatalogResult{.error = "Could not load models"};
          return withCatalogToken(*session, [&](const std::string& token) {
            return fetchCatalogModels(job, tone, page, token, catalogModelPickerLimit);
          });
        });
      } catch (const std::exception&) {
        pending->result.error = "Could not load models";
      }
    });
  }

  void finishModelPicker() {
    if (!modelPickerRequest_) return;
    auto* picker = main_->modelPicker();
    if (!picker || !main_->visible()) {
      modelPickerJob_.cancel();
      modelPickerRequest_.reset();
      main_->closeModelPicker();
      return;
    }
    if (!modelPickerJob_.is_finished()) return;
    auto pending = std::exchange(modelPickerRequest_, {});
    const auto& result = pending->result;
    if (result.needsSignIn) refreshCatalogAuth();
    if (!result.error.empty()) {
      picker->setStatus(result.error);
      return;
    }
    std::vector<ModelPicker::Option> options;
    options.reserve(result.tones.size());
    for (const auto& model : result.tones)
      if (model.id > 0) options.push_back({model.id, model.title});
    picker->setOptions(std::move(options), pending->names.modelId);
  }

  struct PendingModelStep {
    Processor::CatalogReplaceTarget target;
    Processor::BlockNames names;
    CatalogAsset asset;
    bool isModel;
  };

  void pickCatalogModel(const PendingModelPicker& picker, int id) {
    if (modelStep_ || id == picker.names.modelId || selected_ != picker.target.index ||
        !canChangeCatalogModel([this, picker, id] { pickCatalogModel(picker, id); },
                               picker.target.restoreGeneration)) return;
    const auto option = std::ranges::find(picker.result.tones, id, &CatalogTone::id);
    if (option == picker.result.tones.end()) return;
    auto result = std::make_shared<PendingModelStep>(
        PendingModelStep{picker.target, picker.names, {}, picker.isModel});
    result->names.model = option->title;
    result->names.modelId = option->id;
    result->names.modelPosition = option->modelPosition;
    result->names.modelPage = (std::max(1, option->modelPosition) - 1) / catalogModelsPerPage + 1;
    result->names.hasOtherModels = picker.result.tones.size() > 1 || picker.result.totalPages > 1;
    if (option->modelCount > 0) result->names.modelCount = option->modelCount;
    modelStep_ = result;
    modelStepJob_ = catalogJobs().submit({.name = "TONE3000 select block capture"},
        [result, url = option->url, session = catalogAuth_.session()](auto& job) {
      try {
        result->asset = withCatalogToken(*session, [&](const std::string& token) {
          return downloadCatalogAsset(job, url, token);
        });
      } catch (const std::exception&) {
        result->asset.error = "Could not switch the model";
      }
    });
    refreshBlock();
    showMainNotice("Downloading model…");
  }

  void stepCatalogModel(int direction, std::optional<Processor::CatalogSelection> request = {}) {
    if (modelStep_) return;
    const auto selection = request ? std::move(request) : processor_.catalogSelection(selected_);
    if (!selection || selected_ != selection->target.index ||
        selection->names.toneId <= 0 || selection->names.modelId <= 0 ||
        !canChangeCatalogModel([this, direction, selection] { stepCatalogModel(direction, selection); },
                               selection->target.restoreGeneration)) return;
    auto tone = selectedTone(selection->names, selection->isModel);
    modelStep_ = std::make_shared<PendingModelStep>(
        PendingModelStep{selection->target, selection->names, {}, selection->isModel});
#if defined(T3K_TEST_CATALOG_GENERATION) && T3K_TEST_CATALOG_GENERATION
    if (completeCatalogStepForTest_) {
      completeCatalogStepForTest_();
      return;
    }
#endif
    modelStepJob_ = catalogJobs().submit({.name = "TONE3000 switch model"},
        [result = modelStep_, tone = std::move(tone), direction,
         session = catalogAuth_.session()](auto& job) {
      try {
        const auto fetchPage = [&](int number) {
          return withCatalogToken(*session, [&](const std::string& token) {
            return fetchCatalogModels(job, tone, number, token);
          });
        };
        const auto page = fetchPage(result->names.modelPage);
        if (!page.error.empty()) {
          result->asset = {.error = page.error, .needsSignIn = page.needsSignIn};
          return;
        }
        int adjoining = 0;
        auto model = catalogModelNeighbor(page, result->names.modelId,
                                          result->names.modelPage, direction, adjoining);
        if (!model && adjoining > 0) {
          const auto neighbor = fetchPage(adjoining);
          if (!neighbor.error.empty()) {
            result->asset = {.error = neighbor.error, .needsSignIn = neighbor.needsSignIn};
            return;
          }
          if (!neighbor.tones.empty()) {
            const auto& endpoint = direction > 0 ? neighbor.tones.front() : neighbor.tones.back();
            model = CatalogModelStep{endpoint, adjoining};
          }
        }
        if (!model || model->model.id == result->names.modelId) {
          result->asset.error = "Open the model list to choose another model";
          return;
        }
        result->asset = withCatalogToken(*session, [&](const std::string& token) {
          return downloadCatalogAsset(job, model->model.url, token);
        });
        result->names.model = std::move(model->model.title);
        result->names.modelId = model->model.id;
        result->names.modelPage = model->page;
        result->names.modelPosition = model->model.modelPosition;
        if (model->model.modelCount > 0) result->names.modelCount = model->model.modelCount;
      } catch (const std::exception&) {
        result->asset.error = "Could not switch the model";
      }
    });
    refreshBlock();
    showMainNotice("Downloading model…");
  }

  void finishCatalogModelStep() {
    if (!modelStep_ || !modelStepJob_.is_finished()) return;
    applyCatalogModelStep(std::exchange(modelStep_, {}));
  }

  friend struct LevelControlsTestAccess;
  void applyCatalogModelStep(std::shared_ptr<PendingModelStep> result) {
    if (result->asset.needsSignIn) refreshCatalogAuth();
    if (!detailOpen_ || selected_ != result->target.index || !main_->visible()) {
      refreshBlock();
      return;
    }
    try {
      if (!result->asset.error.empty()) throw std::runtime_error(result->asset.error);
      processor_.loadCatalogAsset(std::move(result->asset.bytes), result->isModel,
                                  false, result->target, std::move(result->names),
                                  result->target.restoreGeneration);
      showMainNotice("Model loaded");
    } catch (const std::exception& error) {
      showMainNotice(error.what());
    }
    refreshBlock();
  }

  void refreshCatalogSignIn() {
    refreshCatalogFilters();
    if (!catalogAuthStatus_) return;
    const auto label = catalogAuth_.accountLabel();
    catalogSignIn_->set_visible(!label.empty());
    catalogSignIn_->set_label(std::string(label));
    catalogAuthStatus_->set_text(catalogAuth_.refreshing() || catalogAuth_.signedIn() ? ""
                                                                                       : catalogAuth_.status);
    if (signInCode_->text() != catalogAuth_.code)
      signInCode_->set_text(catalogAuth_.code);
    signInQr_->setUrl(catalogAuth_.verificationCompleteUrl);
    signInCards_->set_visible(!catalogAuth_.code.empty());
    signInRetry_->set_visible(CatalogLoginIntent::canRetry(catalogAuth_, signIn_->visible()));
  }

  bool refreshCatalogAuth(CatalogActivity activity = CatalogActivity::idle) {
    if (!catalogAuth_.update(activity)) return false;
    main_->updateAccountLabel(catalogAuth_.accountLabel());
    refreshCatalogSignIn();
    if (catalogAuth_.status == "Signed in to TONE3000")
      catalogPersistenceWarning_.clear();
    if (catalogAuth_.status == "Signed in, but could not save TONE3000 sign-in") {
      catalogPersistenceWarning_ = catalogAuth_.status;
      showMainNotice(catalogAuth_.status);
      if (catalog_->visible()) {
        catalogStatus_->set_visible(true);
        catalogStatus_->set_text(catalogAuth_.status);
      }
    }
    return true;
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
    if (asset == Asset::Preset)
      request.default_path = presetFolder_.directory().string();
    switch (asset) {
      case Asset::Model: request.filters = {{"NAM model", "nam"}}; break;
      case Asset::Impulse: request.filters = {{"Impulse response WAV", "wav"}}; break;
      case Asset::LocalTone: request.filters = {{"NAM model or WAV impulse response", "nam;wav"}}; break;
      case Asset::Preset: request.filters = {{"TONE3000 native preset", "tonepreset"}}; break;
    }
    dialog_ = vellum::platform::FileDialog::open_async(dialogScope_, host ? host->native_handle() : nullptr,
        std::move(request), [this, asset, append](std::vector<std::string> files) {
          if (files.empty()) return;
          try {
            switch (asset) {
              case Asset::Model: processor_.loadModel(files.front(), append); break;
              case Asset::Impulse: processor_.loadCabinet(files.front(), append); break;
              case Asset::LocalTone: {
                auto extension = std::filesystem::path(files.front()).extension().string();
                std::transform(extension.begin(), extension.end(), extension.begin(),
                               [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                if (extension == ".wav")
                  processor_.loadCabinet(files.front(), append);
                else if (extension == ".nam")
                  processor_.loadModel(files.front(), append);
                else
                  throw std::runtime_error("Choose a NAM model or WAV impulse response");
                break;
              }
              case Asset::Preset: openPreset(files.front()); return;
            }
            if (append && processor_.blockCount() != 0)
              selected_ = processor_.blockCount() - 1;
            refreshBlock();
            status_->set_text(std::filesystem::path(files.front()).filename().string() + " loaded");
          } catch (const std::exception& error) {
            status_->set_text(error.what());
            if (main_->visible()) showMainNotice(error.what());
          }
        });
  }

  // The hover area has its own width budget. A mixed rig also needs room
  // in the summary for the active engine, CPU stages and latency.
  static std::string_view passiveA2Hint(std::string_view reason) {
    if (reason == "sdk_unavailable") return "A2 GPU unavailable in this build";
    if (reason == "host_cell_not_measured") return "A2 GPU unavailable at this rate or buffer size";
    if (reason == "waiting_host_shape") return "A2 GPU waiting for a steady buffer size";
    if (reason == "no_record") return "A2 GPU unavailable on this Mac";
    if (reason == "preview_full_not_measured") return "A2 Full GPU not measured on this Mac";
    if (reason == "no_timing_approval") return "A2 GPU timing unavailable";
    if (reason == "wrong_model_or_slots") return "A2 GPU unavailable for this model or setup";
    return {};
  }

  void updateMainGpuStatus(const Processor::GpuStatus& status) {
    if (settings_ && settings_->visible()) settings_->refreshGpuDelayState();
    gpu_->set_on(status.requested);
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
    // A failed preview A2 cell still needs an operable toggle: the user can
    // request GPU, hear the CPU path, and read the refusal in the status line.
    const bool selectable = status.available || status.requested || status.cpuStages || status.gpuStages;
    const bool faceplateSelectable = selectable;
#else
    const bool selectable = status.available || status.requested;
    const bool faceplateSelectable = status.available;
#endif
    gpu_->set_enabled(selectable);
    // Availability can come from an A1 sibling even when A2 was refused.
    std::string_view action = "GPU audio unavailable";
    if (previewGpuStatusText && status.pendingGpuSwitch) {
      action = "GPU switch applies at next host prepare";
    } else if (status.available) {
      if (previewGpuStatusText && !status.requested && status.previewA2Measured &&
          status.a2Refusal.empty() && !status.gpuStages &&
          status.gpuEligibleStages == status.a2LiteStages + status.a2FullStages)
        action = "Try experimental A2 GPU";
      else if (!status.a2Refusal.empty() || status.problemModel == GpuEligibility::A2)
        action = "Use GPU for eligible models";
      else if (status.a2LiteStages || status.a2FullStages)
        action = "Use GPU audio · A2 eligible for this setup";
      else
        action = "GPU for 48 kHz A1 · 44.1, 48 or 96 kHz host";
    }
    // Keep both selectors on the saved preference, even while the status
    // text reports priming or CPU fallback.
    // A passive eligibility check is not a playback warning. Keep its reason
    // on the unavailable GPU control and in Audio Stats. Never hide a stop,
    // dropout, host override, or a fallback from a saved GPU preference.
    if (!status.gpuStages && !status.dropoutBlocks && !status.pendingGpuSwitch &&
        status.problemModel == GpuEligibility::A2 &&
        status.problem == explainA2Gpu(status.a2Refusal).detail) {
      const auto hint = passiveA2Hint(status.a2Refusal);
      if (!hint.empty()) {
        if (!status.available) action = hint;
        if (!status.requested) {
          main_->setGpuPreference(false, "CPU audio · A2", "CPU audio · A2", faceplateSelectable, action);
          return;
        }
      }
    }
    main_->setGpuPreference(status.requested, describeGpuStatus(status),
                            describeGpuStatus(status, GpuStatusDetail::Summary), faceplateSelectable, action);
  }

  void showGpuStatus() {
    const auto status = processor_.gpuStatus();
    updateMainGpuStatus(status);
    status_->set_text(describeGpuStatus(status));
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

  void stepChainHistory(bool redo) {
    try {
      if (!(redo ? processor_.redoChain() : processor_.undoChain())) return;
      detailOpen_ = false;
      refreshBlock();
    } catch (const std::exception& error) {
      showMainNotice(error.what());
    }
  }

  void refreshHistory() {
    const auto [canUndo, canRedo] = processor_.historyAvailability();
    main_->setHistoryAvailability(canUndo, canRedo);
  }

  void refreshAlign() {
    const auto align = processor_.mergeAlignment();
    main_->setAlignState(align.has_value(), align && align->enabled, align ? align->offset : .5f);
  }

  void refreshSpread() {
    main_->setSpreadAvailable(processor_.supportsStereoOutput(), processor_.hasBranchedRouting());
    main_->setSpreadEnabled(processor_.state().get_value(spreadEnabledId) >= .5f);
  }

  void refreshBlock() {
    lastRestoreGeneration_ = processor_.restoreGeneration();
    refreshHistory();
    refreshAlign();
    updateMainGpuStatus(processor_.gpuStatus());
    const auto count = processor_.blockCount();
    selected_ = count ? std::min(selected_, count - 1) : 0;
    std::vector<ChainGallery::Tile> blocks;
    blocks.reserve(count);
    decltype(chainArtwork_) visibleArtwork;
    for (std::size_t index = 0; index < count; ++index) {
      auto names = processor_.blockNames(index);
      std::shared_ptr<CatalogArtwork> artwork;
      if (!offlineTierTest_ && !names.artwork.empty()) {
        auto [entry, added] = visibleArtwork.try_emplace(names.artwork);
        if (added) {
          const auto existing = chainArtwork_.find(names.artwork);
          entry->second = existing == chainArtwork_.end()
              ? std::make_shared<CatalogArtwork>(names.artwork) : existing->second;
        }
        artwork = entry->second;
      }
      blocks.push_back({names.tone.empty() ? (processor_.blockIsModel(index) ? "NAM" : "IR")
                                          : std::move(names.tone), std::move(artwork), processor_.blockLane(index)});
    }
    chainArtwork_ = std::move(visibleArtwork);
    const auto selectedArtwork = count ? blocks[selected_].artwork : nullptr;
    main_->setBlocks(std::move(blocks), count < Processor::maxBlocks, processor_.chainRouting());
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
    // A restore may precede the next idle event. A new press still targets
    // the model and generation shown on screen, even in that interval.
    MainScreen::TierInteraction target{lastRestoreGeneration_, selected_, {}};
    const auto tiers = processor_.blockTierOptions(selected_, &target.identity);
    // A failed asynchronous model switch refreshes the same controls. Keep
    // the original press only while it still refers to that exact target.
    if (!tiers || !tiers->selectable || target.generation != displayedTier_.generation ||
        target.index != displayedTier_.index || target.identity.expired() ||
        target.identity.lock() != displayedTier_.identity.lock())
      main_->cancelTierActions();
    displayedTier_ = std::move(target);
    if (!settings) detailOpen_ = false;
    if (detailOpen_) {
      auto names = processor_.blockNames(selected_);
      std::string gearLabel = names.gear;
      for (const auto& gear : catalogGears)
        if (gear.id == names.gear) gearLabel = gear.label;
      main_->setDetail(MainScreen::DetailState{
          processor_.blockIsModel(selected_) ? "NAM" : "IR", selected_, count, settings->enabled,
          std::move(names.tone), std::move(names.model), tiers.has_value(), selectedArtwork,
          names.toneId > 0, names.modelId > 0 && names.hasOtherModels && !modelStep_, std::move(gearLabel), settings->eq, names.toneId,
          tiers && tiers->high(), tiers && tiers->a2 && settings_->fullDefault(),
          tiers && tiers->selectable && (offlineTierTest_ || settings_->showsBlockSize()),
          settings_->showsBlockNormalize() && processor_.blockIsModel(selected_), settings->normalizeModel,
          names.modelPosition, names.modelCount, tiers && !tiers->a2, tiers && !tiers->high() && !tiers->low(),
          tiers && tiers->a2 && !tiers->selectable});
    } else {
      main_->setDetail({});
    }
    for (auto* knob : blockKnobs_) knob->set_visible(settings.has_value());
    enabled_->set_visible(settings.has_value());
    tier_->set_visible(tiers && tiers->selectable);
    if (tiers) tier_->set_label(tiers->a2 ? "A2-Full" : "Maximum size");
    normalize_->set_visible(processor_.blockIsModel(selected_));
    stereoIr_->set_visible(processor_.blockHasStereoIr(selected_));
    updateBlockMetering();
    if (!settings) return;
    enabled_->set_on(settings->enabled);
    tier_->set_on(tiers && tiers->high());
    normalize_->set_on(settings->normalizeModel);
    stereoIr_->set_on(settings->stereoIr);
    blockKnobs_[0]->set_value(settings->input);
    blockKnobs_[1]->set_value(settings->output);
    blockKnobs_[2]->set_value(settings->mix);
    mainBlockKnobs_[0]->set_value(settings->input);
    mainBlockKnobs_[1]->set_value(settings->output);
    mainBlockKnobs_[2]->set_value(settings->mix);
  }

  void addBlockToggle(vellum::view::View& row, const char* label, vellum::view::ToggleButton*& handle,
                      auto update) {
    auto toggle = std::make_unique<vellum::view::ToggleButton>();
    toggle->set_label(label);
    toggle->flex().preferred_width = 110;
    toggle->flex().preferred_height = 34;
    toggle->on_toggle = [this, update](bool on) {
      try {
        if (auto settings = processor_.blockSettings(selected_)) {
          const auto before = *settings;
          update(*settings, on);
          if (before != *settings)
            processor_.setBlockSettings(selected_, *settings, lastRestoreGeneration_);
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
    knob->set_render_style(vellum::view::WidgetRenderStyle::silver);
    bindBlockKnob(*knob, member);
    blockKnobs_[index] = knob.get();
    row.add_child(std::move(knob));
  }

  void applyTier(bool high, MainScreen::TierInteraction interaction) {
    try {
      if (interaction.index == selected_)
        processor_.setBlockTier({interaction.index, interaction.identity}, interaction.generation, high);
    } catch (const std::exception& error) {
      status_->set_text(error.what());
    }
    refreshBlock();
  }

  void updateSelectedSettings(BlockSettings settings, std::optional<uint64_t> generation = {}) {
    try {
      if (processor_.setBlockSettings(selected_, settings, generation)) refreshHistory();
    } catch (const std::exception& error) {
      status_->set_text(error.what());
      if (detailOpen_) showMainNotice(error.what());
    }
  }

  void bindBlockKnob(vellum::view::Knob& knob, float BlockSettings::* member) {
    knob.set_format([member](float normalized) {
      char text[32];
      if (member == &BlockSettings::mix)
        std::snprintf(text, sizeof(text), "%.0f%%", 100.0f * normalized);
      else
        std::snprintf(text, sizeof(text), "%+.1f dB", levelDb(normalized));
      return std::string(text);
    });
    knob.on_change = [this, member](float value) {
      auto settings = processor_.blockSettings(selected_);
      if (!settings) return;
      (*settings).*member = value;
      updateSelectedSettings(*settings);
    };
  }

  static std::filesystem::path userPresetDirectory() {
    const auto base = pulp::platform::special_dir(pulp::platform::SpecialDir::app_data);
    if (base.empty()) return {};
    return base / "TONE3000 on Pulp" / "Presets";
  }

  void refreshPresetBar() {
    main_->setPresetName(PresetFolder::name(presetFolder_.selected()), !presetFolder_.files().empty());
  }

  void resetRig() {
    if (dialog_.open()) return;
    main_->closeHeaderMenu();
    closeTuner();
    processor_.clearBlocks();
    for (const auto& control : controls)
      params_.set_normalized(params_.resolve(std::to_string(control.id)), control.initial);
    selected_ = 0;
    detailOpen_ = false;
    presetFolder_.clearSelection();
    refreshPresetBar();
    refreshBlock();
    status_->set_text("New rig");
  }

  void openPreset(const std::filesystem::path& file) {
    const auto values = processor_.loadPreset(file);
    closeTuner();
    for (std::size_t i = 0; i < controls.size(); ++i)
      params_.set_normalized(params_.resolve(std::to_string(controls[i].id)), values[i]);
    selected_ = 0;
    detailOpen_ = false;
    presetFolder_.select(file);
    refreshPresetBar();
    refreshBlock();
    status_->set_text(PresetFolder::name(file) + " loaded");
  }

  void stepPreset(int direction) {
    if (dialog_.open()) return;
    presetFolder_.refresh();
    refreshPresetBar();
    if (const auto file = presetFolder_.step(direction)) {
      try {
        openPreset(*file);
      } catch (const std::exception& error) {
        showMainNotice(error.what());
      }
    }
  }

  void showPresetMenu() {
    presetFolder_.refresh();
    refreshPresetBar();
    std::vector<std::pair<std::string, std::function<void()>>> rows;
    for (const auto& file : presetFolder_.files()) {
      rows.emplace_back(PresetFolder::name(file), [this, file] {
        try {
          openPreset(file);
        } catch (const std::exception& error) {
          showMainNotice(error.what());
        }
      });
    }
    main_->showPresetMenu(std::move(rows), [this] { chooseAsset("Open Preset", Asset::Preset); });
  }

  void savePreset() {
    if (dialog_.open()) return;
    auto* host = plugin_view_host();
    vellum::platform::FileDialog::SaveRequest request;
    request.title = "Save Preset";
    request.default_name = presetFolder_.selected().empty() ? "TONE3000.tonepreset"
                                                             : presetFolder_.selected().filename().string();
    if (const auto& directory = presetFolder_.directory(); !directory.empty()) {
      std::error_code error;
      std::filesystem::create_directories(directory, error);
      if (!error) request.default_path = directory.string();
    }
    request.filters = {{"TONE3000 native preset", "tonepreset"}};
    dialog_ = vellum::platform::FileDialog::save_async(dialogScope_, host ? host->native_handle() : nullptr,
        std::move(request), [this](std::optional<std::string> file) {
          if (!file) return;
          try {
            processor_.savePreset(*file);
            presetFolder_.select(*file);
            refreshPresetBar();
            status_->set_text(PresetFolder::name(*file) + " saved");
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
  const bool offlineTierTest_;
  PresetFolder presetFolder_;
  pulp::vellum::ParamPortModel& params_;
  MainScreen* main_ = nullptr;
  std::array<vellum::view::Knob*, 3> mainBlockKnobs_{};
  bool detailOpen_ = false;
  std::chrono::steady_clock::time_point lastMeterUpdate_;
  std::chrono::steady_clock::time_point nextGpuRefresh_{};
  std::chrono::steady_clock::time_point mainNoticeUntil_{};
  bool metering_ = false;
  bool tunerOpen_ = false;
  bool tunerMuted_ = false;
  std::optional<std::size_t> meteredBlock_, spectrumBlock_;
  std::chrono::steady_clock::time_point lastSpectrumUpdate_;
  bool catalogFromMain_ = false;
  vellum::view::Knob* mainGateKnob_ = nullptr;
  vellum::view::ToggleButton* mainGatePower_ = nullptr;
  bool showGate_ = true;
  SettingsScreen* settings_ = nullptr;
  bool aboutFromSettings_ = false;
  vellum::view::View* controls_ = nullptr;
  vellum::view::View* about_ = nullptr;
  vellum::view::View* catalog_ = nullptr;
  std::vector<CatalogCard*> catalogCards_;
  std::unordered_map<std::string, std::shared_ptr<CatalogArtwork>> chainArtwork_;
  FixedRowScroll* catalogScroll_ = nullptr;
  vellum::view::View* catalogTones_ = nullptr;
  vellum::view::Label* catalogStatus_ = nullptr;
  std::string catalogPersistenceWarning_;
  vellum::view::Label* catalogAuthStatus_ = nullptr;
  vellum::view::View* catalogSearchRow_ = nullptr;
  std::vector<CatalogGearChip*> catalogGearChips_;
  std::string_view catalogGear_;
  vellum::view::TextEditor* catalogSearch_ = nullptr;
  ActionButton* catalogBrowse_ = nullptr;
  ActionButton* catalogPrevious_ = nullptr;
  ActionButton* catalogNext_ = nullptr;
  ActionButton* catalogBack_ = nullptr;
  ActionButton* catalogSignIn_ = nullptr;
  vellum::view::View* signIn_ = nullptr;
  vellum::view::View* signInCards_ = nullptr;
  vellum::view::TextEditor* signInCode_ = nullptr;
  SignInQr* signInQr_ = nullptr;
  ActionButton* signInRetry_ = nullptr;
  CatalogSignIn catalogAuth_;
  CatalogLoginIntent catalogLogin_;
  static constexpr const char* savedSignInUnreadable =
      "Could not read the saved TONE3000 sign-in. Sign out, then sign in again.";
  bool awaitingBlockInfoSignIn_ = false;
  std::function<void()> afterRestore_;
  std::optional<CatalogTone> pendingCatalogTone_;
  uint64_t pendingCatalogToneGeneration_ = 0;
  std::shared_ptr<CatalogDownload> catalogDownload_;
  CatalogPurpose catalogPurpose_ = CatalogPurpose::browse;
  std::optional<Processor::CatalogReplaceTarget> catalogReplace_;
  std::shared_ptr<PendingModelPicker> modelPickerRequest_;
  pulp::runtime::BackgroundJobHandle modelPickerJob_;
  std::shared_ptr<PendingModelStep> modelStep_;
#if defined(T3K_TEST_CATALOG_GENERATION) && T3K_TEST_CATALOG_GENERATION
  std::function<void()> deferredAfterGenerationCheckForTest_;
  std::function<void()> completeCatalogStepForTest_;
#endif
  pulp::runtime::BackgroundJobHandle modelStepJob_;
  std::shared_ptr<CatalogToneInfo> pendingBlockInfo_;
  pulp::runtime::BackgroundJobHandle blockInfoJob_;
  int blockInfoToneId_ = 0;
  int shareToneId_ = 0;
  std::string shareToneUrl_;
  std::string catalogQuery_;
  int catalogPage_ = 1;
  std::shared_ptr<CatalogResult> catalogResult_;
  pulp::runtime::BackgroundJobHandle catalogJob_;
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
  uint64_t lastRestoreGeneration_ = 0;
  MainScreen::TierInteraction displayedTier_;
  std::array<vellum::view::Knob*, 3> blockKnobs_{};
  std::vector<vellum::view::ParameterBinding> bindings_;
  vellum::platform::MainThreadScope dialogScope_;
  vellum::platform::DialogSession dialog_;

};

}  // namespace t3k
