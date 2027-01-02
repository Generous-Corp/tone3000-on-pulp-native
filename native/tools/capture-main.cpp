#include "src/CatalogViews.hpp"
#include "src/LevelControls.hpp"
#include "src/MainScreen.hpp"
#include "src/SettingsScreen.hpp"
#include "A2Fixture.hpp"

#include <pulp/format/headless.hpp>
#include <pulp/gpu_audio/gpu_audio_program.hpp>
#include <pulp/runtime/trace_session.hpp>

#include <vellum/canvas/skia_canvas.hpp>
#include <vellum/view/plugin_key_routing.hpp>
#include <include/core/SkCanvas.h>
#include <include/core/SkData.h>
#include <include/core/SkSurface.h>
#include <include/encode/SkPngEncoder.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

namespace t3k {

static_assert(CatalogSignIn::clientId == "offline-test", "editor harness requires the offline catalog fixture");

struct MainScreenTestAccess {
  static void verifyCpuFooter(MainScreen& screen, const auto& update) {
    auto& gpu = *screen.gpu_;
    const auto require = [](bool ok, const char* message) {
      if (!ok) throw std::runtime_error(message);
    };
    auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(1024, 36));
    require(static_cast<bool>(surface), "cannot measure the audio footer");
    vellum::canvas::SkiaCanvas canvas(surface->getCanvas());
    canvas.set_font("sans-serif", 12);
    const auto checkAction = [&](std::string_view expected) {
      gpu.set_hovered(true);
      require(gpu.label() == expected && gpu.access_label() == expected && screen.faceplateHint_ == expected,
              "GPU action, accessibility and hover hint disagree with eligibility");
      require(canvas.measure_text(screen.faceplateHint_) <= 300, "GPU hint clipped");
    };
    for (auto kind : {A2Model::Kind::Lite, A2Model::Kind::Full}) {
      Processor::GpuStatus measured{.cpuStages = 1};
      measured.noteA2({.tier = a2::SelectedTier{kind, 0}, .eligible = true}, 0);
      update(measured);
      require(gpu.is_enabled() && !screen.gpuRequested_ && screen.gpuText_ == "CPU audio",
              "eligible A2 did not offer GPU while keeping CPU selected");
      checkAction("Use GPU audio · A2 eligible for this setup");
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
      measured.previewA2Measured = true;
      update(measured);
      require(gpu.is_enabled() && screen.gpuText_ == "CPU audio",
              "A passive preview candidate changed the CPU path or disabled the toggle");
      checkAction("Try experimental A2 GPU");
#endif
      measured.available = false;
      measured.problem = "Branched rigs use CPU audio";
      update(measured);
      checkAction("GPU audio unavailable");
    }
    gpu.set_hovered(false);
    for (auto reason : {"host_cell_not_measured", "no_record",
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
                        "preview_full_not_measured",
#endif
                        "waiting_host_shape", "no_timing_approval",
                        "wrong_model_or_slots", "sdk_unavailable"}) {
      Processor::GpuStatus cpu{.cpuStages = 1};
      cpu.noteA2({.tier = a2::SelectedTier{A2Model::Kind::Lite, 0},
                  .reason = reason, .explanation = explainA2Gpu(reason)}, 0);
      update(cpu);
      require(screen.gpuText_ == "CPU audio · A2" && screen.gpuSummary_ == screen.gpuText_,
              "CPU selection displayed a GPU qualification warning");
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
      require(gpu.is_enabled() && describeGpuStatus(cpu).find(cpu.problem) != std::string::npos,
              "A2 refusal disabled the selectable toggle or lost the Audio Stats detail");
#else
      require(!gpu.is_enabled() && describeGpuStatus(cpu).find(cpu.problem) != std::string::npos,
              "A2 status enabled GPU or lost the Audio Stats detail");
#endif
      gpu.set_hovered(true);
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
      require(screen.faceplateHint_.starts_with("A2") && gpu.access_label() == screen.faceplateHint_,
#else
      require(screen.faceplateHint_.starts_with("A2 GPU") && gpu.access_label() == screen.faceplateHint_,
#endif
              "GPU control did not explain A2 availability");
      const auto refusal = screen.faceplateHint_;
      checkAction(refusal);
      gpu.set_hovered(false);
      auto branched = cpu;
      branched.problem = "Branched rigs use CPU audio";
      update(branched);
      require(screen.gpuText_ == "CPU audio · Branched rigs use CPU audio",
              "a routing restriction was mistaken for passive A2 eligibility");
      auto mixed = cpu;
      mixed.noteModel(GpuEligibility::Eligible, {});
      update(mixed);
      require(gpu.is_enabled() && gpu.access_label() == gpu.label(),
              "a passive A2 model disabled an eligible A1 sibling");
      checkAction("Use GPU for eligible models");
      mixed.requested = true;
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
      mixed.latencySamples = 1536;
#else
      mixed.latencySamples = 768;
#endif
      mixed.gpuStages = 2;
      mixed.activeGpuStages = mixed.fallbackStages = 1;
      mixed.mixedDeliveryHistory = true;
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
      mixed.previewA2Measured = true;
      mixed.missedGpuBlocks = 12345;
#endif
      update(mixed);
      if (canvas.measure_text(screen.gpuSummary_) > 460)
        std::cerr << "mixed GPU summary width " << canvas.measure_text(screen.gpuSummary_)
                  << ": " << screen.gpuSummary_ << '\n';
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
      require(screen.gpuSummary_.starts_with("GPU + CPU fallback") &&
              canvas.measure_text(screen.gpuSummary_) <= 460, "mixed rig clipped the active engine");
      require(describeGpuStatus(mixed).find("experimental A2 GPU; measured on this Mac") !=
                  std::string::npos,
              "full GPU status lost the measured preview identity");
      t3k::Processor::GpuStatus missed;
      missed.requested = true;
      pulp::gpu_audio::GpuAudioStatus transport;
      transport.selected_engine = pulp::gpu_audio::GpuAudioEngine::Gpu;
      transport.missed_blocks = 7;
      transport.terminal_counts[static_cast<std::size_t>(
          pulp::gpu_audio::GpuAudioTerminalDisposition::LateRejected)] = 2;
      t3k::GpuNam::Delivery delivery;
      delivery.gpu_blocks = 1;
      missed.addGpuStage(transport, delivery);
      require(missed.missedGpuBlocks == 7 &&
                  describeGpuStatus(missed).find("Missed GPU blocks 7") != std::string::npos,
              "status confused missed GPU results with provider deadline decisions");
      auto delayCpu = cpu;
      delayCpu.requested = true;
      delayCpu.problemModel = GpuEligibility::A2;
      delayCpu.problem = t3k::explainA2Gpu("preview_delay_unavailable").detail;
      delayCpu.a2Summary = t3k::explainA2Gpu("preview_delay_unavailable").summary;
      update(delayCpu);
      require(screen.gpuSummary_.find("try Safer") != std::string::npos,
              "narrow GPU status lost the delay fallback action");
#else
      require(screen.gpuSummary_.starts_with("GPU selected + CPU fallback") &&
              canvas.measure_text(screen.gpuSummary_) <= 460, "mixed rig clipped the active engine");
#endif
      cpu.requested = true;
      update(cpu);
      checkAction(refusal);
#if !defined(T3K_HAS_A2_PREVIEW_RECORDS) || !T3K_HAS_A2_PREVIEW_RECORDS
      require(!gpu.is_enabled(), "strict A2 refusal left the faceplate toggle enabled");
#endif
      require(screen.gpuText_ == describeGpuStatus(cpu) &&
              screen.gpuSummary_ == "CPU audio · GPU preferred · " + std::string(cpu.a2Summary),
              "a saved GPU preference lost its explanation");
      cpu.requested = false;
      cpu.dropoutBlocks = 1;
      update(cpu);
      require(screen.gpuText_.starts_with("Dropouts") && screen.gpuSummary_.starts_with("Dropout"),
              "A2 status hid a dropout");
    }
    Processor::GpuStatus stopped{.cpuStages = 1};
    stopped.noteA2({.reason = "delivery_stopped", .explanation = explainA2Gpu("delivery_stopped")}, 0);
    update(stopped);
    require(screen.gpuText_ == describeGpuStatus(stopped) && screen.gpuSummary_.ends_with("A2 GPU stopped"),
            "a real A2 delivery failure lost its warning");
    Processor::GpuStatus a1{.available = true, .cpuStages = 1};
    update(a1);
    require(gpu.is_enabled() && screen.gpuText_ == "CPU audio", "switching to A1 left GPU disabled");
    checkAction("GPU for 48 kHz A1 · 44.1, 48 or 96 kHz host");
    gpu.set_hovered(false);
  }

#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  static void verifyPendingGpuAction(MainScreen& screen, Processor& processor) {
    auto& gpu = *screen.gpu_;
    if (!processor.gpuStatus().available || processor.gpuStatus().requested || !gpu.is_enabled())
      throw std::runtime_error("pending action fixture needs a prepared, eligible CPU rig");
    gpu.on_mouse_down({8, 8});
    gpu.on_mouse_up({8, 8});
    gpu.set_hovered(true);
    const auto status = processor.gpuStatus();
    if (!status.pendingGpuSwitch || !status.requested || !status.available || status.gpuStages ||
        gpu.label() != "GPU switch applies at next host prepare" ||
        gpu.access_label() != gpu.label() || screen.faceplateHint_ != gpu.label())
      throw std::runtime_error("pending GPU request did not retain availability and accessible action");
    processor.setGpuRequested(false);
  }
#endif

  static const std::string& hint(const MainScreen& screen) { return screen.faceplateHint_; }
  static vellum::view::TextButton& spreadAdvert(MainScreen& screen) { return *screen.spreadAdvert_; }
  static vellum::view::TextButton* accountRow(MainScreen& screen) { return screen.accountRow_; }
  static vellum::view::TextButton* detailInfoSignIn(MainScreen& screen) {
    return screen.detailInfoSignIn_;
  }
  static const MainScreen::SpreadControls& spreadControls(const MainScreen& screen) {
    return screen.spreadViews_;
  }
};

struct LevelControlsTestAccess {
  static void checkStaleCatalogGeneration(LevelControls& editor, Processor& processor,
                                          const std::vector<uint8_t>& bytes) {
    editor.addCatalogView();
    editor.catalogPurpose_ = LevelControls::CatalogPurpose::browse;
    editor.catalogReplace_.reset();
    editor.selected_ = 0;
    editor.main_->set_visible(true);
    const auto restore = [&](bool preset) {
      if (!preset) {
        if (!processor.deserialize_plugin_state(processor.serialize_plugin_state()))
          throw std::runtime_error("Catalog host restore fixture was refused");
      } else {
        const auto path = std::filesystem::temp_directory_path() /
            ("tone3000-catalog-generation-" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()) + ".tonepreset");
        processor.savePreset(path);
        try { processor.loadPreset(path); }
        catch (...) { std::filesystem::remove(path); throw; }
        std::filesystem::remove(path);
      }
    };
    for (const bool preset : {false, true}) {
      const auto generation = processor.restoreGeneration();
      auto pending = std::make_shared<LevelControls::CatalogDownload>();
      pending->tone.title = "Old browse request";
      pending->tone.id = 42;
      pending->tone.format = "nam";
      pending->asset.bytes = bytes;
      pending->restoreGeneration = generation;
      editor.catalogDownload_ = std::move(pending);
      editor.catalogJob_ = catalogJobs().submit({}, [](auto&) {});
      editor.catalogJob_.wait();
      restore(preset);
      const auto state = processor.serialize_plugin_state();
      if (processor.restoreGeneration() == generation || !editor.finishCatalogDownload() ||
          processor.serialize_plugin_state() != state ||
          editor.catalogStatus_->text() != "The session changed. Select the catalog item again.")
        throw std::runtime_error("A pre-restore browse completion installed over the restored model");
      CatalogTone queued;
      queued.title = "Old queued browse card";
      queued.id = 43;
      queued.format = "nam";
      editor.downloadCatalogModel(queued, generation);
      if (editor.pendingCatalogTone_ || editor.catalogDownload_ ||
          editor.catalogStatus_->text() != "The session changed. Select the catalog item again.")
        throw std::runtime_error("A pre-restore browse card started another download or lost its notice");
      editor.catalogStatus_->set_text("");
      editor.pendingCatalogTone_ = queued;
      editor.pendingCatalogToneGeneration_ = generation;
      editor.resumePendingCatalogTone();
      if (editor.pendingCatalogTone_ ||
          editor.catalogStatus_->text() != "The session changed. Select the catalog item again.")
        throw std::runtime_error("A stale sign-in request was dropped without a notice");

      bool resumed = false;
      const auto deferredGeneration = processor.restoreGeneration();
      editor.deferCatalogModelAction([&] {
        resumed = true;
        auto fresh = processor.catalogReplaceTarget(0);
        processor.loadCatalogAsset(bytes, true, false, fresh,
                                   {.model = "Deferred model step"}, processor.restoreGeneration());
      }, deferredGeneration);
      restore(preset);
      const auto after = processor.serialize_plugin_state();
      if (!editor.afterRestore_) throw std::runtime_error("Deferred model step lost its completion");
      std::exchange(editor.afterRestore_, {})();
      if (resumed || processor.serialize_plugin_state() != after)
        throw std::runtime_error("A deferred model step reacquired a target after restore");

      // The host can restore after the deferred check has passed. Complete
      // the actual step path with an in-memory asset instead of a network job.
      editor.detailOpen_ = true;
      editor.main_->set_visible(true);
      bool completed = false, raced = false, stepped = false;
      editor.completeCatalogStepForTest_ = [&] {
        auto result = std::exchange(editor.modelStep_, {});
        if (!result) throw std::runtime_error("Deferred step did not carry a target");
        completed = true;
        result->asset.bytes = bytes;
        result->names.model = "Fresh step capture";
        result->names.modelId = preset ? 202 : 201;
        editor.applyCatalogModelStep(std::move(result));
      };
      const auto original = processor.catalogSelection(0).value();
      editor.deferredAfterGenerationCheckForTest_ = [&] { restore(preset); raced = true; };
      editor.deferCatalogModelAction([&] {
        stepped = true;
        editor.stepCatalogModel(1, original);
      }, original.target.restoreGeneration);
      const auto beforeRace = processor.serialize_plugin_state();
      std::exchange(editor.afterRestore_, {})();
      std::cout << "Deferred race " << preset << ": raced=" << raced << " stepped=" << stepped
                << " completed=" << completed << " generation=" << processor.restoreGeneration()
                << "/" << original.target.restoreGeneration
                << " stateSame=" << (processor.serialize_plugin_state() == beforeRace) << '\n';
      if (!raced || !stepped || !completed ||
          processor.restoreGeneration() == original.target.restoreGeneration ||
          processor.serialize_plugin_state() != beforeRace)
        throw std::runtime_error("A restore after the deferred check installed a fresh-generation target");

      // A new click after that restore has a new generation and may install.
      const auto fresh = processor.catalogSelection(0).value();
      completed = false;
      editor.stepCatalogModel(1);
      if (!completed || processor.blockNames(0).modelId != (preset ? 202 : 201) ||
          processor.catalogSelection(0)->target.identity.lock() == fresh.target.identity.lock())
        throw std::runtime_error("A fresh catalog step after restore was refused");
      editor.completeCatalogStepForTest_ = {};
    }
    // A restore can invalidate a replacement target while its catalog stays open.
    // Both an in-flight download and a fresh click must close that stale view.
    for (const int scenario : {0, 1, 2}) {
      editor.catalogPurpose_ = LevelControls::CatalogPurpose::replace;
      editor.catalogFromMain_ = true;
      editor.catalog_->set_visible(true);
      editor.catalogReplace_ = processor.catalogReplaceTarget(0);
      const auto generation = processor.restoreGeneration();
      if (!editor.catalogReplace_) throw std::runtime_error("Could not capture replacement target");
      if (scenario == 2) {
        processor.loadCatalogAsset(bytes, true, false, editor.catalogReplace_);
        if (processor.restoreGeneration() != generation)
          throw std::runtime_error("Replacement identity fixture changed generation");
      } else if (!processor.deserialize_plugin_state(processor.serialize_plugin_state())) {
        throw std::runtime_error("Could not set up stale replacement target");
      }
      CatalogTone tone;
      tone.id = 45;
      tone.format = "nam";
      if (scenario == 0) {
        auto pending = std::make_shared<LevelControls::CatalogDownload>();
        pending->tone = tone;
        pending->asset.bytes = bytes;
        pending->restoreGeneration = generation;
        editor.catalogDownload_ = std::move(pending);
        editor.catalogJob_ = catalogJobs().submit({}, [](auto&) {});
        editor.catalogJob_.wait();
        if (!editor.finishCatalogDownload()) throw std::runtime_error("Replacement did not finish");
      } else {
        editor.downloadCatalogModel(tone, processor.restoreGeneration());
      }
      if (editor.catalogReplace_ || editor.catalog_->visible() || editor.pendingCatalogTone_ ||
          editor.catalogDownload_ ||
          editor.status_->text() != "The session changed. Reopen the catalog to replace a block.")
        throw std::runtime_error("Stale replacement view remained open or lost its reopen notice");
    }
    editor.catalogPurpose_ = LevelControls::CatalogPurpose::browse;
    auto settings = processor.blockSettings(0).value();
    settings.output = settings.output < 0.5f ? 0.75f : 0.25f;
    if (!processor.setBlockSettings(0, settings)) throw std::runtime_error("Could not create history fixture");
    for (const bool redo : {false, true}) {
      const auto generation = processor.restoreGeneration();
      if (!(redo ? processor.redoChain() : processor.undoChain()))
        throw std::runtime_error("Could not navigate catalog history fixture");
      CatalogTone stale;
      stale.id = 44;
      stale.format = "nam";
      editor.catalogStatus_->set_text("");
      editor.downloadCatalogModel(stale, generation);
      if (processor.restoreGeneration() == generation || editor.catalogDownload_ ||
          editor.catalogStatus_->text() != "The session changed. Select the catalog item again.")
        throw std::runtime_error("History change did not explain the stale catalog request");
    }
  }

  static void checkSettingsEscape(LevelControls& editor, LevelControls& other) {
    using namespace vellum::view;
    const auto require = [](bool ok, const char* why) {
      if (!ok) throw std::runtime_error(why);
    };
    const auto offered = [](LevelControls& root, KeyEvent key) {
      return route_plugin_key(root, {.key = key, .offer_global_hook = true});
    };
    const auto host = PluginKeyDisposition::forward_to_host;
    const auto escape = KeyEvent{.key = KeyCode::escape};
    require(offered(editor, escape) == host, "main screen took Escape");
    editor.addAboutView();
    editor.showSettings(true);
    other.showSettings(true);
    require(!root_overlay_owns_keyboard(editor) && !focused_input_under_root(editor),
            "Settings claimed the keyboard");
    for (auto key : {KeyCode::space, KeyCode::enter, KeyCode::a, KeyCode::tab, KeyCode::left,
                     KeyCode::right, KeyCode::up, KeyCode::down, KeyCode::home, KeyCode::end_})
      require(offered(editor, {.key = key}) == host, "Settings took a host key");
    for (auto mod : {kModShift, kModCtrl, kModAlt, kModMeta, kModCmd})
      require(offered(editor, {.key = KeyCode::escape, .modifiers = mod}) == host,
              "Settings took a modified Escape");
    require(offered(editor, {.key = KeyCode::escape, .is_down = false}) == host &&
                offered(editor, {.key = KeyCode::escape, .is_repeat = true}) == host &&
                editor.settings_->visible(), "Settings closed on key up or repeat");
    editor.showAbout(true);
    require(offered(editor, escape) == host && editor.about_->visible(), "About took a Settings key");
    editor.showAbout(false);
    require(offered(editor, escape) == PluginKeyDisposition::consumed && editor.main_->visible() &&
                !editor.settings_->visible() && other.settings_->visible() &&
                offered(editor, escape) == host, "Escape did not close just the active Settings once");
    other.layout_children_if_needed();
    auto* close = other.settings_->hit_test({714, 42});
    require(close && close != other.settings_, "missing Settings close button");
    close->on_mouse_down({14, 14});
    close->on_mouse_up({14, 14});
    require(!other.settings_->visible() && other.main_->visible() && offered(other, escape) == host,
            "the X button left a Settings shortcut active");
  }

  static void checkSignInRetry(LevelControls& editor) {
    // No real requests, storage access, or user preferences in this test.
    // Reject the initial submit with no handle and the retry by throwing.
    static int attempts = 0;
    attempts = 0;
    editor.catalogAuth_.submitRequest_ = +[](pulp::runtime::BackgroundJobFunction)
        -> pulp::runtime::BackgroundJobHandle {
      if (++attempts == 1) return {};
      throw std::runtime_error("test submission failed");
    };
    editor.catalogAuth_.account_ = CatalogSession::Account::none;
    editor.addCatalogView();
    editor.main_->set_visible(false);
    editor.catalog_->set_visible(true);
    editor.catalogFromMain_ = true;
    editor.layout_children_if_needed();
    const auto click = [&](vellum::view::TextButton* button) {
      if (!button || !button->visible() || !button->is_enabled())
        throw std::runtime_error("expected a visible, enabled sign-in action");
      button->on_mouse_down({6, 6});
      button->on_mouse_up({6, 6});
      editor.layout_children_if_needed();
    };
    const auto checkFailure = [&](int expected) {
      if (attempts != expected || editor.catalogAuth_.requesting() || !editor.signIn_->visible() ||
          editor.catalog_->visible() || !editor.signInRetry_->visible() ||
          editor.catalogAuthStatus_->text() != "Could not start TONE3000 sign-in. Try again.")
        throw std::runtime_error("failed sign-in did not leave a visible retry");
    };
    click(editor.catalogSignIn_);
    checkFailure(1);
    click(editor.signInRetry_);
    checkFailure(2);
    editor.editor_closing();
    if (editor.signIn_->visible() || editor.catalog_->visible() || !editor.main_->visible() ||
        !editor.catalogAuth_.status.empty() || attempts != 2)
      throw std::runtime_error("closing did not clear the failed sign-in");
  }

  static void checkManualSignInKeepsCatalogTone(LevelControls& editor) {
    editor.addCatalogView();
    editor.main_->set_visible(false);
    editor.catalog_->set_visible(true);
    editor.catalogFromMain_ = true;
    editor.catalogAuth_.signedIn_ = false;
    editor.catalogAuth_.refreshing_ = false;
    editor.catalogAuth_.account_ = CatalogSession::Account::none;
    editor.signIn_->set_visible(true);
    editor.catalog_->set_visible(false);
    editor.catalogQuery_ = "manual sign-in";

    CatalogTone tone;
    tone.id = 42;
    tone.title = "Manual sign-in tone";
    tone.format = "nam";
    auto result = std::make_shared<CatalogResult>();
    result->tones.push_back(tone);
    editor.applyCatalogResult(std::move(result));
    if (editor.catalogCards_.size() != 1 || editor.catalogTones_->child_count() == 0)
      throw std::runtime_error("catalog fixture did not create a selectable tone card");
    // The card is selected before the device flow completes.
    editor.queueCatalogToneForSignIn(tone);
    editor.signIn_->set_visible(true);
    editor.catalog_->set_visible(false);
    editor.catalogAuth_.signedIn_ = true;
    editor.catalogAuth_.account_ = CatalogSession::Account::saved;
    editor.finishCatalogSignIn();
    if (editor.signIn_->visible() || !editor.catalog_->visible() || editor.catalogCards_.size() != 1 ||
        editor.catalogTones_->child_count() == 0 || !editor.pendingCatalogTone_ ||
        editor.pendingCatalogTone_->id != tone.id || editor.pendingCatalogTone_->title != tone.title)
      throw std::runtime_error("successful sign-in discarded the selected catalog tone or cards");
    editor.signIn_->set_visible(true);
    editor.catalog_->set_visible(false);
    auto* back = editor.signIn_->child_at(1);
    if (!back) throw std::runtime_error("missing catalog sign-in Back action");
    back->on_mouse_down({6, 6});
    back->on_mouse_up({6, 6});
    if (editor.pendingCatalogTone_ || editor.signIn_->visible() || !editor.catalog_->visible())
      throw std::runtime_error("Back did not cancel the pending catalog download");

    editor.catalogAuth_.signedIn_ = false;
    editor.catalogAuth_.account_ = CatalogSession::Account::saved;
    editor.catalogAuth_.refreshing_ = true;
    editor.queueCatalogToneForSignIn(tone);
    if (!editor.pendingCatalogTone_ || editor.pendingCatalogTone_->id != tone.id ||
        editor.pendingCatalogTone_->title != tone.title)
      throw std::runtime_error("retained catalog tone was lost during saved-sign-in restore");
    editor.catalogAuth_.refreshing_ = false;
    editor.pendingCatalogTone_.reset();
    editor.signIn_->set_visible(true);
    editor.catalog_->set_visible(false);
    editor.queueCatalogToneForSignIn(tone);
    if (editor.pendingCatalogTone_)
      throw std::runtime_error("refused saved sign-in kept retrying the selected catalog tone");
    editor.editor_closing();
  }

  static void checkCpuFooter(LevelControls& editor) {
    MainScreenTestAccess::verifyCpuFooter(*editor.main_, [&](const auto& status) {
      editor.updateMainGpuStatus(status);
    });
    editor.updateMainGpuStatus(editor.processor_.gpuStatus());
  }

#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  static void checkPendingGpuAction(LevelControls& editor, Processor& processor) {
    editor.updateMainGpuStatus(processor.gpuStatus());
    MainScreenTestAccess::verifyPendingGpuAction(*editor.main_, processor);
    editor.updateMainGpuStatus(processor.gpuStatus());
  }
#endif

  static MainScreen& mainScreen(LevelControls& editor) { return *editor.main_; }
  static void failModelSwitch(LevelControls& editor) {
    auto target = editor.processor_.catalogReplaceTarget(editor.selected_).value();
    auto result = std::make_shared<LevelControls::PendingModelStep>(
        LevelControls::PendingModelStep{target, {}, {}, true});
    result->asset.error = "Could not switch the model";
    editor.applyCatalogModelStep(std::move(result));
  }

  static void checkNavigation(LevelControls& editor, LevelControls& peer) {
    // Open the account menu immediately in a new project. A delayed account
    // check must fill the open menu without a click, including while offline.
    if constexpr (!CatalogSignIn::clientId.empty()) {
      auto& main = *editor.main_;
      const auto row = [&] { return MainScreenTestAccess::accountRow(main); };
      for (const bool saved : {true, false}) {
        editor.catalogAuth_.account_ = CatalogSession::Account::checking;
        editor.showAccountMenu();
        editor.layout_children_if_needed();
        if (row() && (row()->visible() || row()->is_enabled() || row()->effectively_enabled()))
          throw std::runtime_error("account action offered while checking a new project");
        editor.catalogAuth_.account_ = saved ? CatalogSession::Account::saved : CatalogSession::Account::none;
        main.updateAccountLabel(editor.catalogAuth_.accountLabel());
        editor.layout_children_if_needed();
        if (!row() || !row()->effectively_enabled() || !row()->visible() ||
            main.hit_test({905, 116}) != row() || row()->label() != (saved ? "Logout" : "Login") || row()->access_label() != row()->label())
          throw std::runtime_error("delayed account check did not populate the open menu");
        main.updateAccountLabel(saved ? "Login" : "Logout");
        if (main.hit_test({905, 116}) == row())
          throw std::runtime_error("stale account menu stayed open after changing actions");
        editor.showAccountMenu();
        if (!row() || row()->label() != editor.catalogAuth_.accountLabel())
          throw std::runtime_error("reopened account menu lost its action");
        main.closeHeaderMenu();
      }
      editor.catalogAuth_.account_ = CatalogSession::Account::checking;
    }
    editor.addCatalogView();
    editor.main_->set_visible(false);
    editor.controls_->set_visible(false);
    editor.catalog_->set_visible(true);
    editor.refreshCatalogSignIn();
    if (editor.catalogSignIn_ && editor.catalogSignIn_->visible())
      throw std::runtime_error("an account action was offered before the check had answered");
    editor.catalogAuth_.signedIn_ = true;
    editor.catalogAuth_.account_ = CatalogSession::Account::saved;
    editor.refreshCatalogSignIn();
    auto& prev = *editor.catalogPrevious_;
    auto& next = *editor.catalogNext_;
    auto& browse = *editor.catalogBrowse_;
    auto* account = editor.catalogSignIn_;
    const auto positions = [&] {
      editor.layout_children_if_needed();
      return std::array{prev.bounds().x, browse.bounds().x, next.bounds().x,
                        account ? account->bounds().x : 1024.f};
    };
    const auto original = positions();
    // Signed in without an access token, as while offline.
    if (!(original[0] < original[1] && original[1] < original[2] && original[2] < original[3]) ||
        !browse.visible() || browse.label() != "Browse" ||
        (account && (!account->visible() || !account->is_enabled() || account->label() != "Logout")))
      throw std::runtime_error("catalog footer was not laid out");
    const auto check = [&](const char* state, bool previous, bool following) {
      const auto matches = [](const auto& button, bool expected) {
        return button.visible() && button.is_enabled() == expected && button.effectively_enabled() == expected &&
               button.access_disabled() == (expected ? "" : "true");
      };
      if (positions() != original || !matches(prev, previous) || !matches(next, following) ||
          !browse.visible() || (account && !account->visible()))
        throw std::runtime_error(std::string(state) + " moved or incorrectly enabled catalog navigation");
    };
    const auto page = [&](int index, int total, bool previous, bool following) {
      editor.beginCatalogPage(index);
      check("loading", false, false);
      if (!editor.catalogCards_.empty()) throw std::runtime_error("stale tone card during search");
      auto result = std::make_shared<CatalogResult>();
      result->totalPages = total;
      result->tones.emplace_back().title = "Offline tone";
      editor.applyCatalogResult(std::move(result));
      check("results", previous, following);
    };
    page(1, 3, false, true);
    page(2, 3, true, true);
    page(3, 3, true, false);
    page(1, 1, false, false);
    editor.beginCatalogPage(1);
    auto empty = std::make_shared<CatalogResult>();
    empty->totalPages = 3;
    editor.applyCatalogResult(std::move(empty));
    check("no matches", false, false);
    editor.beginCatalogPage(2);
    auto error = std::make_shared<CatalogResult>();
    error->totalPages = 3;
    error->error = "Offline failure";
    editor.applyCatalogResult(std::move(error));
    check("error", false, false);
    editor.catalogAuth_.signedIn_ = false;
    editor.catalogAuth_.account_ = CatalogSession::Account::none;
    editor.refreshCatalogSignIn();
    if (prev.visible() || next.visible() || browse.label() != "Trending" ||
        prev.is_enabled() || next.is_enabled() || (account && account->label() != "Login"))
      throw std::runtime_error("signed-out Trending navigation changed");
    if (account) {
      // A saved sign-in appears after this footer was painted. signOutCatalog()
      // throws in this harness, so a wrong route cannot reach a real sign-in.
      // Nor can a wrong one reach the network.
      editor.catalogAuth_.submitRequest_ = +[](pulp::runtime::BackgroundJobFunction) {
        return pulp::runtime::BackgroundJobHandle{};
      };
      editor.catalogAuth_.account_ = CatalogSession::Account::saved;
      account->on_mouse_down({account->local_bounds().width / 2, account->local_bounds().height / 2});
      account->on_mouse_up({account->local_bounds().width / 2, account->local_bounds().height / 2});
      if (editor.signIn_->visible()) throw std::runtime_error("a stale Login click opened the sign-in page");

      // A different instance signs in after Login was painted but before
      // this editor's next idle pass. Vellum activates on mouse down.
      auto& session = *peer.catalogAuth_.session();
      if (!session.signOut()) throw std::runtime_error("offline account could not be cleared");
      editor.catalogAuth_.showSession();
      editor.refreshCatalogSignIn();
      static int requests;
      requests = 0;
      editor.catalogAuth_.submitRequest_ = +[](pulp::runtime::BackgroundJobFunction) {
        ++requests;
        return pulp::runtime::BackgroundJobHandle{};
      };
      if (account->label() != "Login" || !session.accept({"offline", "fixture"}))
        throw std::runtime_error("failed to set up a shared account");
      const auto clickAccount = [&] {
        const vellum::view::Point center{account->local_bounds().width / 2, account->local_bounds().height / 2};
        account->on_mouse_down(center);
        account->on_mouse_up(center);
        if (requests || editor.signIn_->visible() || editor.catalogLogin_.take(false, false))
          throw std::runtime_error("stale account action started or queued device sign-in");
      };
      clickAccount();
      editor.catalogAuth_.showSession();
      editor.refreshCatalogSignIn();
      if (account->label() != "Logout" || !session.signOut())
        throw std::runtime_error("failed to sign out the shared account");
      clickAccount(); // signOutCatalog throws if this stale Logout is dispatched.

      // Repeat through the actual header menu before this editor's next idle.
      // Both openCatalog and signOutCatalog reject real work in this harness.
      editor.catalog_->set_visible(false);
      auto& main = *editor.main_;
      main.set_visible(true);
      for (const bool login : {true, false}) {
        editor.catalogAuth_.showSession();
        editor.showAccountMenu();
        editor.layout_children_if_needed();
        auto* row = MainScreenTestAccess::accountRow(main);
        if (!row || main.hit_test({905, 116}) != row || row->label() != (login ? "Login" : "Logout"))
          throw std::runtime_error("missing shared account menu action");
        if (!(login ? session.accept({"offline", "fixture"}) : session.signOut()))
          throw std::runtime_error("failed to change account in peer editor");
        const vellum::view::Point center{row->local_bounds().width / 2, row->local_bounds().height / 2};
        row->on_mouse_down(center);
        row->on_mouse_up(center);
        if (main.hit_test({905, 116}) == row || !main.visible() || editor.catalog_->visible() ||
            editor.signIn_->visible() || requests || editor.catalogLogin_.take(false, false))
          throw std::runtime_error("stale account menu action did not dismiss safely");
      }
    }
  }
};
} // namespace t3k

namespace {

int checkSettings(const std::string& path) {
  if (std::filesystem::exists(path)) {
    std::cerr << "Use a new settings fixture path.\n";
    return 1;
  }
  bool showGate = false;
  bool closed = false;
  bool aboutOpened = false;
  bool showInfoBar = false;
  t3k::GpuDelayState gpuDelay;
  auto applyGate = [&](bool visible) { showGate = visible; };
  t3k::SettingsScreen settings(path, [&] { closed = true; }, applyGate,
                               PULP_PLUGIN_VERSION, [&] { aboutOpened = true; },
                               [&](bool show) { showInfoBar = show; },
                               [&] { return gpuDelay; },
                               [&](bool a2, t3k::GpuDelayChoice choice) {
                                 (a2 ? gpuDelay.a2 : gpuDelay.a1) = choice;
                                 gpuDelay.pending = true;
                               },
                               [&] {
                                 gpuDelay.a1 = gpuDelay.a2 = t3k::GpuDelayChoice::safer;
                                 gpuDelay.pending = true;
                               });
  settings.set_bounds({0, 0, 1024, 614});
  settings.layout_children_if_needed();
  auto* infoBar = dynamic_cast<vellum::view::Toggle*>(settings.hit_test({708, 88}));
  if (!infoBar || !infoBar->is_on() || !showInfoBar) return 1;
  infoBar->on_mouse_down({20, 12});
  infoBar->on_mouse_up({20, 12});
  settings.refresh();
  if (infoBar->is_on() || showInfoBar) return 1;
  auto* gate = dynamic_cast<vellum::view::Toggle*>(settings.hit_test({708, 205}));
  if (!gate || !gate->is_on() || !showGate) return 1;
  gate->on_mouse_down({20, 12});
  gate->on_mouse_up({20, 12});
  if (gate->is_on() || showGate) return 1;

  t3k::SettingsScreen reopened(path, [] {}, applyGate);
  reopened.set_bounds({0, 0, 1024, 614});
  reopened.layout_children_if_needed();
  auto* restored = dynamic_cast<vellum::view::Toggle*>(reopened.hit_test({708, 205}));
  if (!restored || restored->is_on() || showGate) return 1;
  restored->on_mouse_down({20, 12});
  restored->on_mouse_up({20, 12});
  settings.refresh();
  if (!gate->is_on() || !showGate) return 1;

  auto* full = dynamic_cast<vellum::view::TextButton*>(settings.hit_test({320, 557}));
  if (!full || full->label() != "A2-Full") return 1;
  full->on_mouse_down({24, 15});
  full->on_mouse_up({24, 15});
  pulp::state::PropertiesFile preferences;
  if (!preferences.load(path) || !preferences.get_bool(t3k::fullNamTierPreference).value_or(false)) return 1;
  reopened.refresh();
  auto* lite = dynamic_cast<vellum::view::TextButton*>(reopened.hit_test({320, 498}));
  if (!lite || lite->label() != "A2-Lite") return 1;
  lite->on_mouse_down({24, 15});
  lite->on_mouse_up({24, 15});
  if (!preferences.load(path) || preferences.get_bool(t3k::fullNamTierPreference) != false) return 1;

  auto* pitch = dynamic_cast<vellum::view::Toggle*>(settings.hit_test({708, 301}));
  if (!pitch || pitch->is_on()) return 1;
  pitch->on_mouse_down({20, 12});
  pitch->on_mouse_up({20, 12});
  reopened.refresh();
  if (!reopened.showsPitch()) return 1;

  auto* scroll = dynamic_cast<vellum::view::ScrollView*>(gate->parent()->parent());
  if (!scroll || settings.hit_test({320, 776})) return 1;
  scroll->scroll_by(0, 240, false);
  const float firstOffset = scroll->scroll_y();
  auto* blockSize = dynamic_cast<vellum::view::Toggle*>(settings.hit_test({708, 627 - firstOffset}));
  auto* blockNormalize = dynamic_cast<vellum::view::Toggle*>(settings.hit_test({708, 702 - firstOffset}));
  if (firstOffset <= 162 || !blockSize || !blockNormalize) return 1;
  blockSize->on_mouse_down({20, 12});
  blockNormalize->on_mouse_down({20, 12});
  reopened.refresh();
  if (!reopened.showsBlockSize() || !reopened.showsBlockNormalize()) return 1;

#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  if (!settings.hasGpuDelayControls()) return 1;
  scroll->scroll_by(0, 500, false);
  const float gpuOffset = scroll->scroll_y();
  auto clickDelay = [&](float top, std::string_view label) {
    auto* button = dynamic_cast<vellum::view::TextButton*>(settings.hit_test({320, top + 15 - gpuOffset}));
    if (!button || button->label() != label) return false;
    button->on_mouse_down({24, 15});
    button->on_mouse_up({24, 15});
    return true;
  };
  if (gpuOffset < 600 || !clickDelay(893, "A1 Lower · 256 samples") ||
      !clickDelay(1052, "A2 Lower · 512 samples") ||
      gpuDelay.a1 != t3k::GpuDelayChoice::lower || gpuDelay.a2 != t3k::GpuDelayChoice::lower ||
      !gpuDelay.pending || !clickDelay(1117, "Reset to safe") ||
      gpuDelay.a1 != t3k::GpuDelayChoice::safer || gpuDelay.a2 != t3k::GpuDelayChoice::safer) return 1;
#else
  if (settings.hasGpuDelayControls() || reopened.hasGpuDelayControls()) return 1;
  const float gpuOffset = firstOffset;
#endif
  constexpr float versionY =
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
      1252;
#else
      776;
#endif
  auto* version = settings.hit_test({320, versionY - gpuOffset});
  if (!version || version == &settings) return 1;
  version->on_mouse_down({24, 12});
  version->on_mouse_up({24, 12});
  if (!aboutOpened) return 1;

  settings.set_bounds({0, 0, 1024, 400});
  settings.layout_children_if_needed();
  scroll->scroll_by(0, 300, false);
  const float offset = scroll->scroll_y();
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  if (offset <= gpuOffset || settings.hit_test({320, versionY - offset}) != version) return 1;
#else
  if (settings.hit_test({320, versionY - offset}) != version) return 1;
#endif
  aboutOpened = false;
  version->on_mouse_down({24, 12});
  version->on_mouse_up({24, 12});
  if (!aboutOpened) return 1;
  settings.set_bounds({0, 0, 1024, 614});
  settings.layout_children_if_needed();
  if (scroll->scroll_y() > gpuOffset) return 1;
  scroll->scroll_by(0, -1000, false);
  if (scroll->scroll_y() != 0 || settings.hit_test({320, 776})) return 1;

  auto* close = settings.hit_test({714, 42});
  if (!close || close == &settings) return 1;
  close->on_mouse_down({14, 14});
  close->on_mouse_up({14, 14});
  if (!closed) return 1;

  t3k::SettingsScreen unwritable(path + "/settings.json", [] {}, applyGate);
  unwritable.set_bounds({0, 0, 1024, 614});
  unwritable.layout_children_if_needed();
  auto* unsaved = dynamic_cast<vellum::view::Toggle*>(unwritable.hit_test({708, 205}));
  if (!unsaved || !unsaved->is_on()) return 1;
  unsaved->on_mouse_down({20, 12});
  unsaved->on_mouse_up({20, 12});
  if (!unsaved->is_on() || !showGate) return 1;

#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  std::cout << "Settings gate, A2 default and atomic GPU delay reset passed; scrolling, version, close and save failure passed.\n";
#else
  std::cout << "Strict Settings has no Experimental GPU delay controls; scrolling, version, close and save failure passed.\n";
#endif
  return 0;
}

int checkGpuDelayEditorStress() try {
  pulp::format::HeadlessHost host([]() -> std::unique_ptr<pulp::format::Processor> {
    return std::make_unique<t3k::Processor>(std::string{});
  });
  auto& rig = static_cast<t3k::Processor&>(*host.processor());
  rig.loadCatalogAsset(t3k::fixtures::a2SignalBytes(), true, false);
  host.prepare(48000, 128, 2, 2);
  std::atomic<bool> editsDone{false};
  std::atomic<unsigned> callbacks{0};
  std::exception_ptr audioError;
  std::thread audio([&] {
    try {
      pulp::audio::Buffer<float> input(2, 128), output(2, 128);
      for (const auto channel : {0, 1})
        std::fill(input.channel(channel).begin(), input.channel(channel).end(), .04f);
      const auto in = std::as_const(input).view();
      auto out = output.view();
      pulp::format::ProcessContext context;
      context.sample_rate = 48000;
      context.num_samples = 128;
      context.process_mode = pulp::format::ProcessMode::Realtime;
      context.render_speed_hint = pulp::format::RenderSpeedHint::Realtime;
      bool audible = false;
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
      while (!editsDone.load(std::memory_order_acquire) || callbacks.load() < 512) {
        if (std::chrono::steady_clock::now() >= deadline)
          throw std::runtime_error("Editor stress audio callback timed out");
        host.process(out, in, context);
        for (const auto sample : output.channel(0)) {
          if (!std::isfinite(sample)) throw std::runtime_error("Editor stress rendered NaN");
          audible |= std::abs(sample) > 1e-6f;
        }
        callbacks.fetch_add(1, std::memory_order_release);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      if (!audible) throw std::runtime_error("Editor stress rendered silence");
    } catch (...) { audioError = std::current_exception(); }
  });
  unsigned closed = 0;
  unsigned delayRequests = 0;
  unsigned resets = 0;
  std::exception_ptr editError;
  try {
    for (unsigned editor = 0; editor < 55; ++editor) {
      bool closeRequested = false;
      auto screen = std::make_unique<t3k::SettingsScreen>(
          std::string{}, [&] { closeRequested = true; }, [](bool) {}, PULP_PLUGIN_VERSION,
          [] {}, [](bool) {}, [&] { return rig.gpuDelayState(); },
          [&](bool a2, t3k::GpuDelayChoice choice) {
            if (!rig.setGpuDelayChoice(a2, choice))
              throw std::runtime_error("Editor stress rejected a delay request");
            ++delayRequests;
          },
          [&] {
            rig.resetGpuDelayToSafe();
            ++resets;
          });
      screen->set_bounds({0, 0, 1024, 614});
      screen->layout_children_if_needed();
      auto* gate = dynamic_cast<vellum::view::Toggle*>(screen->hit_test({708, 205}));
      if (!gate) throw std::runtime_error("Editor stress lost its Settings scroll view");
      auto* scroll = dynamic_cast<vellum::view::ScrollView*>(gate->parent()->parent());
      if (!scroll) throw std::runtime_error("Editor stress lost its Settings scroll view");
      scroll->scroll_by(0, 240, false);
      scroll->scroll_by(0, 500, false);
      const auto offset = scroll->scroll_y();
      const auto click = [&](float top, std::string_view label) {
        auto* button = dynamic_cast<vellum::view::TextButton*>(screen->hit_test({320, top + 15 - offset}));
        if (!button || button->label() != label)
          throw std::runtime_error("Editor stress lost a GPU delay control");
        button->on_mouse_down({24, 15});
        button->on_mouse_up({24, 15});
      };
      click(893, "A1 Lower · 256 samples");
      click(1052, "A2 Lower · 512 samples");
      const auto afterLower = callbacks.load(std::memory_order_acquire);
      const auto nextCallback = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (callbacks.load(std::memory_order_acquire) == afterLower &&
             std::chrono::steady_clock::now() < nextCallback)
        std::this_thread::yield();
      if (callbacks.load(std::memory_order_acquire) == afterLower)
        throw std::runtime_error("Editor stayed open without a realtime callback");
      click(1117, "Reset to safe");
      if (const auto safe = rig.gpuDelayState(); safe.a1 != t3k::GpuDelayChoice::safer ||
          safe.a2 != t3k::GpuDelayChoice::safer)
        throw std::runtime_error("Reset to safe published mixed delay choices");
      scroll->scroll_by(0, -1000, false);
      screen->layout_children_if_needed();
      auto* close = screen->hit_test({714, 42});
      if (!close) throw std::runtime_error("Editor stress lost its close button");
      close->on_mouse_down({14, 14});
      close->on_mouse_up({14, 14});
      if (!closeRequested) throw std::runtime_error("Editor stress did not close Settings");
      screen.reset();
      ++closed;
    }
  } catch (...) { editError = std::current_exception(); }
  editsDone.store(true, std::memory_order_release);
  audio.join();
  if (audioError) std::rethrow_exception(audioError);
  if (editError) std::rethrow_exception(editError);
  if (callbacks.load() < 512 || closed != 55 || delayRequests != 110 || resets != 55)
    throw std::runtime_error("Editor stress missed a delay request, close or callback");
  host.release();
  std::cout << "GPU delay editor stress passed: " << delayRequests << " requests, " << resets
            << " atomic resets, " << closed << " closes, "
            << callbacks.load() << " realtime callbacks\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << "GPU delay editor stress failed: " << error.what() << '\n';
  return 1;
}

int checkBlockOptions() {
  t3k::MainScreen root([](std::size_t) {}, [] {}, [](bool) {}, [] {});
  const auto action = [] {};
  root.addDetailActions(action, action, action, action, action, action);
  root.addBlockEqControls([](const auto&) {});
  t3k::MainScreen::DetailState detail{
      .type = "NAM", .index = 0, .count = 1, .enabled = true,
      .hasModelTiers = true, .normalized = true};
  root.addBlockOptions([&](bool full, t3k::MainScreen::TierInteraction) {
    detail.fullTier = full;
    root.setDetail(detail);
  }, [] { return t3k::MainScreen::TierInteraction{}; }, [&] {
    detail.normalized = !detail.normalized;
    root.setDetail(detail);
  });
  root.set_bounds({0, 0, 1024, 614});
  const auto click = [&](float x, float y, std::string_view label) {
    root.layout_children_if_needed();
    auto* button = dynamic_cast<vellum::view::TextButton*>(root.hit_test({x, y}));
    if (!button || button->label() != label) return false;
    button->on_mouse_down({4, 4});
    button->on_mouse_up({4, 4});
    return true;
  };
  root.setDetail(detail);
  if (click(206, 149, "Use A2-Full for this block") || click(839, 413, "Normalize block output"))
    return 1;
  detail.showTierControls = true;
  detail.showNormalize = true;
  root.setDetail(detail);
  if (!click(206, 149, "Use A2-Full for this block") || !detail.fullTier ||
      !click(839, 413, "Normalize block output") || detail.normalized ||
      !click(174, 149, "Use A2-Lite for this block") || detail.fullTier)
    return 1;
  detail.enabled = false;
  root.setDetail(detail);
  if (click(839, 413, "Normalize block output")) return 1;
  const auto checked = [&](float x, std::string_view label, std::string_view state) {
    root.layout_children_if_needed();
    auto* action = dynamic_cast<vellum::view::TextButton*>(root.hit_test({x, 149}));
    return action && action->label() == label && action->access_checked() == state;
  };
  detail.enabled = true;
  detail.fullTier = true;
  root.setDetail(detail);
  if (!checked(174, "Use A2-Lite for this block", "false") ||
      !checked(206, "Use A2-Full for this block", "true")) return 1;
  detail.genericTiers = detail.intermediateTier = true;
  detail.fullTier = false;
  root.setDetail(detail);
  if (!checked(174, "Use minimum size for this block", "false") ||
      !checked(206, "Use maximum size for this block", "false")) return 1;
  detail.genericTiers = detail.intermediateTier = false;
  root.setDetail(detail);
  if (!checked(174, "Use A2-Lite for this block", "true") ||
      !checked(206, "Use A2-Full for this block", "false")) return 1;
  // Do not move the pointer while the tier labels change or disappear.
  for (bool full : {false, true}) {
    detail.fixedTier = false;
    detail.showTierControls = true;
    detail.genericTiers = true;
    root.setDetail(detail);
    root.layout_children_if_needed();
    auto* hovered = dynamic_cast<vellum::view::TextButton*>(root.hit_test({full ? 206.f : 174.f, 149}));
    if (!hovered) return 1;
    hovered->set_hovered(true);
    if (t3k::MainScreenTestAccess::hint(root) != (full ? "Use maximum size for this block" :
                                                        "Use minimum size for this block")) return 1;
    detail.genericTiers = false;
    root.setDetail(detail);
    if (t3k::MainScreenTestAccess::hint(root) != (full ? "Use A2-Full for this block" :
                                                        "Use A2-Lite for this block")) return 1;
    detail.fullTier = full;
    detail.fixedTier = true;
    detail.showTierControls = false;
    root.setDetail(detail);
    if (hovered->visible() || !t3k::MainScreenTestAccess::hint(root).empty()) {
      std::cerr << "Fixed " << (full ? "Full" : "Lite") << " retained a hidden tier hint\n";
      return 1;
    }
  }
  detail.fixedTier = false;
  detail.hasModelTiers = false;
  root.setDetail(detail);
  if (click(206, 149, "Use A2-Full for this block") || click(174, 149, "Use A2-Lite for this block")) return 1;
  std::cout << "Block options track A2 and generic tiers, single models, normalization and bypass.\n";
  return 0;
}

class CaptureEditorContext final : public pulp::format::EditorContext {
public:
  explicit CaptureEditorContext(pulp::format::ParamPort& params) : params_(params) {}
  pulp::format::ParamPort& params() override { return params_; }
  pulp::format::VisualPort* visuals() override { return nullptr; }
  bool request_resize(const pulp::format::EditorSize&) override { return true; }
  bool host_action(const pulp::format::HostActionRequest&) override { return false; }
  pulp::format::EditorHostKind host_kind() const override { return pulp::format::EditorHostKind::standalone; }

private:
  pulp::format::ParamPort& params_;
};

int checkEditorSettingsEscape() try {
  pulp::format::HeadlessHost host([]() -> std::unique_ptr<pulp::format::Processor> {
    return std::make_unique<t3k::Processor>(std::string{});
  });
  auto& processor = static_cast<t3k::Processor&>(*host.processor());
  host.prepare(48000, 128, 2, 2);
  pulp::format::StateStoreParamPort port(processor.state());
  pulp::vellum::ParamPortModel params(port);
  CaptureEditorContext context(port);
  pulp::vellum::EditorEnv env(context, params);
  t3k::LevelControls editor(env, processor, t3k::LevelControls::Context::offlineTierTest);
  t3k::LevelControls other(env, processor, t3k::LevelControls::Context::offlineTierTest);
  for (auto* root : {&editor, &other}) {
    root->set_bounds({0, 0, 1024, 614});
    root->editor_opened();
  }
  t3k::LevelControlsTestAccess::checkSettingsEscape(editor, other);
  std::cout << "PASS: offered Escape closes only visible Settings and leaves host shortcuts alone.\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << "Settings Escape: " << error.what() << '\n';
  return 1;
}

int checkEditorSignInRetry() try {
  pulp::format::HeadlessHost host([]() -> std::unique_ptr<pulp::format::Processor> {
    return std::make_unique<t3k::Processor>(std::string{});
  });
  auto& processor = static_cast<t3k::Processor&>(*host.processor());
  host.prepare(48000, 128, 2, 2);
  pulp::format::StateStoreParamPort port(processor.state());
  pulp::vellum::ParamPortModel params(port);
  CaptureEditorContext context(port);
  pulp::vellum::EditorEnv env(context, params);
  t3k::LevelControls editor(env, processor, t3k::LevelControls::Context::offlineTierTest);
  editor.set_bounds({0, 0, 1024, 614});
  editor.editor_opened();
  t3k::LevelControlsTestAccess::checkSignInRetry(editor);
  std::cout << "PASS: a refused sign-in left Get a new code visible, retried once and closed cleanly.\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << "Sign-in retry: " << error.what() << '\n';
  return 1;
}

int checkEditorManualSignInKeepsCatalogTone() try {
  pulp::format::HeadlessHost host([]() -> std::unique_ptr<pulp::format::Processor> {
    return std::make_unique<t3k::Processor>(std::string{});
  });
  auto& processor = static_cast<t3k::Processor&>(*host.processor());
  host.prepare(48000, 128, 2, 2);
  pulp::format::StateStoreParamPort port(processor.state());
  pulp::vellum::ParamPortModel params(port);
  CaptureEditorContext context(port);
  pulp::vellum::EditorEnv env(context, params);
  t3k::LevelControls editor(env, processor, t3k::LevelControls::Context::offlineTierTest);
  editor.set_bounds({0, 0, 1024, 614});
  editor.editor_opened();
  t3k::LevelControlsTestAccess::checkManualSignInKeepsCatalogTone(editor);
  std::cout << "PASS: manual sign-in kept the selected catalog tone queued for download.\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << "Manual sign-in tone: " << error.what() << '\n';
  return 1;
}

int checkEditorSpread() try {
  using vellum::view::Point;
  const auto require = [](bool pass, const char* message) {
    if (!pass) throw std::runtime_error(message);
  };
  pulp::format::HeadlessHost host([]() -> std::unique_ptr<pulp::format::Processor> {
    return std::make_unique<t3k::Processor>(std::string{});
  });
  auto& processor = static_cast<t3k::Processor&>(*host.processor());
  host.prepare(48000, 128, 2, 2);
  require(processor.supportsStereoOutput() && !processor.hasBranchedRouting(), "serial stereo fixture");
  const auto serialRig = processor.serialize_plugin_state();
  pulp::format::StateStoreParamPort port(processor.state());
  pulp::vellum::ParamPortModel params(port);
  CaptureEditorContext context(port);
  pulp::vellum::EditorEnv env(context, params);
  t3k::LevelControls editor(env, processor, t3k::LevelControls::Context::offlineTierTest);
  editor.set_bounds({0, 0, 1024, 614});
  editor.editor_opened();
  auto& screen = t3k::LevelControlsTestAccess::mainScreen(editor);
  auto& advert = t3k::MainScreenTestAccess::spreadAdvert(screen);
  const auto& spread = t3k::MainScreenTestAccess::spreadControls(screen);
  const auto readPower = [&] { return port.get(t3k::spreadEnabledId); };
  const auto refresh = [&] {
    editor.editor_idle();
    editor.layout_children_if_needed();
  };
  const auto prepareOutput = [&](int channels) {
    host.release();
    host.prepare(48000, 128, channels, channels);
    require(processor.supportsStereoOutput() == (channels == 2), "output layout did not change");
  };
  const auto deckClosed = [&] {
    return !spread.wobble->visible() && !spread.crossover->visible() &&
           !spread.wobblePower->visible() && !spread.crossoverPower->visible() &&
           !spread.diffusePower->visible();
  };
  const auto brightestPillInk = [&](int left, int right) {
    // Fixed design-size crop, rasterized at 2x to sample the thin arrow strokes.
    auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(2048, 1228));
    require(static_cast<bool>(surface), "cannot allocate Spread raster");
    surface->getCanvas()->scale(2, 2);
    vellum::canvas::SkiaCanvas canvas(surface->getCanvas());
    editor.paint_all(canvas);
    SkPixmap image;
    require(surface->peekPixels(&image), "cannot read Spread raster");
    unsigned int brightest = 0;
    for (int y = 514 * 2; y < 529 * 2; ++y)
      for (int x = left * 2; x < right * 2; ++x)
        brightest = std::max(brightest, static_cast<unsigned int>(SkColorGetR(image.getColor(x, y))));
    return brightest;
  };
  constexpr Point pill{707, 521}, power{751, 522}, wobble{741, 431};
  const auto checkMono = [&](float savedPower) {
    require(advert.visible() && !advert.is_enabled() && advert.access_disabled() == "true" &&
            advert.access_label() == "Spread unavailable. Requires stereo output" &&
            !advert.has_focus() && !spread.power->has_focus() &&
            !spread.offset->visible() && !spread.power->visible() &&
            !spread.balance->visible() && deckClosed(), "mono status, accessibility, or hidden controls");
    require(editor.hit_test(pill) != &advert && !editor.simulate_context_click(pill), "mono accepts input");
    editor.simulate_click(pill);
    advert.on_click(); // Also cover a queued accessibility action.
    require(readPower() == savedPower && deckClosed(), "mono input changed Spread");
    const auto ink = brightestPillInk(645, 769);
    require(ink >= 145 && ink <= 185 && brightestPillInk(650, 681) >= 120 &&
                brightestPillInk(733, 764) >= 120,
            "mono status text or white disabled ink");
  };

  refresh();
  require(brightestPillInk(656, 676) > 205 && brightestPillInk(738, 758) > 205,
          "stereo pill arrows missing");
  require(editor.simulate_context_click(pill) && editor.hit_test(wobble) == spread.wobble &&
          readPower() == 0, "right-click on the stereo pill did not open the deck without enabling Spread");
  editor.simulate_click({600, 375});
  require(deckClosed(), "outside click did not close the deck");

  struct Size { float width, height, scale, left, stretch; };
  for (const auto size : {Size{1024, 614, 1, 0, 0}, Size{1280, 614, 1, 128, 0},
                          Size{1536, 1161, 1.5f, 0, 160}}) {
    editor.set_bounds({0, 0, size.width, size.height});
    refresh();
    const auto at = [&](Point p) -> Point {
      return {size.left + p.x * size.scale, (p.y + size.stretch) * size.scale};
    };
    require(editor.hit_test(at(pill)) == &advert && advert.is_enabled() && advert.access_disabled().empty() &&
            advert.access_label() == "Enable Spread" && readPower() == 0, "stereo pill layout or eligibility");
    // Seed keyboard focus, then let the root dispatch the pointer gesture.
    advert.set_focus(true);
    advert.claim_input_focus();
    editor.simulate_click(at(pill));
    editor.layout_children_if_needed();
    require(readPower() == 1 && !advert.visible() && spread.power->is_on() &&
            editor.hit_test(at({707, 513})) == spread.offset && editor.hit_test(at(power)) == spread.power &&
            editor.hit_test(at({918, 513})) == spread.balance && spread.power->has_focus() &&
            !advert.has_focus(), "stereo click did not enable the bound parameter, controls, or focus");
    editor.simulate_click(at(power));
    require(readPower() == 0, "power click did not turn off the real bound parameter");
    refresh();
    require(editor.hit_test(at(pill)) == &advert && !spread.offset->visible() && !spread.power->visible() &&
            advert.has_focus() && !spread.power->has_focus(), "power-off did not restore pill and focus");
  }

  editor.set_bounds({0, 0, 1024, 614});
  refresh();
  prepareOutput(1);
  editor.simulate_click(pill);
  require(readPower() == 0, "stale stereo pill enabled Spread before the mono refresh");
  refresh();
  checkMono(0);
  prepareOutput(2);
  refresh();
  editor.simulate_click(pill);
  refresh();
  require(editor.simulate_context_click(power) && editor.hit_test(wobble) == spread.wobble,
          "right-click on active power did not open the deck");
  editor.simulate_click({600, 375});
  require(deckClosed(), "outside click did not close the active deck");
  prepareOutput(1);
  // The stale view still receives the context press. It must not open the deck.
  const auto monoPowerBeforeRefresh = readPower();
  editor.simulate_click(power);
  editor.simulate_context_click(power);
  require(readPower() == monoPowerBeforeRefresh && spread.power->is_on() && deckClosed(),
          "stale mono power or deck changed Spread before refresh");
  refresh();
  checkMono(1);
  prepareOutput(2);
  refresh();
  require(editor.hit_test(power) == spread.power && spread.power->is_on() && deckClosed(),
          "stereo recovery did not restore saved power with the deck closed");

  // Existing routed-state format with an empty chain and the branch flag set.
  constexpr std::array<std::uint8_t, 12> branchedRig{'T', '3', 'R', '8', 0, 0, 0, 0, 1, 0, 0, 0};
  require(processor.deserialize_plugin_state(branchedRig) && processor.hasBranchedRouting(), "branched fixture");
  const auto branchedPowerBeforeRefresh = readPower();
  editor.simulate_click(power);
  editor.simulate_context_click(power);
  require(readPower() == branchedPowerBeforeRefresh && spread.power->is_on() && deckClosed(),
          "stale branched power or deck changed Spread before refresh");
  refresh();
  require(!advert.visible() && !spread.offset->visible() && !spread.power->visible() &&
          spread.balance->visible() && deckClosed() && brightestPillInk(645, 769) < 45,
          "branched faceplate did not hide Spread or preserve Balance");
  require(readPower() == 1, "branching lost the saved Spread setting");
  port.set(t3k::spreadEnabledId, 0);
  refresh();
  editor.simulate_click(pill);
  require(!editor.simulate_context_click(pill) && readPower() == 0 && !advert.visible() && deckClosed(),
          "branched controls responded to the hidden pill");
  require(processor.deserialize_plugin_state(serialRig) && !processor.hasBranchedRouting(), "serial fixture restore");
  refresh();
  require(editor.hit_test(pill) == &advert && advert.is_enabled(), "unbranching did not restore the stereo pill");
  editor.editor_closing();
  host.release();
  std::cout << "Spread passed stereo clicks, parameter binding, focus, context deck, mono, branched, and resize checks.\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << "Spread check failed: " << error.what() << '\n';
  return 1;
}

enum class TierCheck { restore, accessibility, gpuLite, gpuFull, pendingGpu };

int checkEditorTierActions(TierCheck mode) try {
  using namespace t3k::fixtures;
  using Button = vellum::view::TextButton;
  using Role = vellum::view::View::AccessRole;
  const auto bytes = [](const Json& root) {
    const auto text = root.dump();
    return std::vector<std::uint8_t>(text.begin(), text.end());
  };
  const auto factory = []() -> std::unique_ptr<pulp::format::Processor> {
    return std::make_unique<t3k::Processor>(std::string{});
  };
  // Independent hosts prevent replacement policy from seeding the restore fixtures.
  const auto save = [&](const Json& root, float size, bool automaticMix = false) {
    pulp::format::HeadlessHost source(factory);
    auto& rig = static_cast<t3k::Processor&>(*source.processor());
    rig.loadCatalogAsset(bytes(root), true, false);
    auto settings = rig.blockSettings(0).value();
    if (automaticMix) settings.mix = -1.0f;
    settings.modelSize = size;
    if (!rig.setBlockSettings(0, settings)) throw std::runtime_error("cannot seed model size");
    return source.save_state();
  };
  auto generic = a2Container();
  for (auto& entry : generic["config"]["submodels"]) {
    entry["model"] = {{"version", "0.5.0"}, {"architecture", "Linear"}, {"sample_rate", 48000},
                      {"config", {{"receptive_field", 1}, {"bias", false}}},
                      {"weights", Json::array({entry.at("max_value")})}};
  }
  const auto genericState = save(generic, 0.0f);
  auto reversed = a2Container();
  auto& children = reversed["config"]["submodels"];
  const auto lite = children.at(0);
  const auto full = children.at(1);
  children = Json::array({full, lite});
  children[0]["max_value"] = 0.375;
  children[1]["max_value"] = 1.0;
  const auto reversedState = save(reversed, 1.0f);
  const auto automaticState = save(reversed, 1.0f, true);
  if (automaticState == reversedState)
    throw std::runtime_error("automatic and explicit mix fixtures have identical serialized state");
  const auto reversedFullState = save(reversed, 0.25f);
  auto single = a2Container();
  single["config"]["submodels"] = Json::array({full});
  const auto singleState = save(single, 0.0f);
  auto singleLite = a2Container();
  singleLite["config"]["submodels"] = Json::array({lite});
  singleLite["config"]["submodels"][0]["max_value"] = 1.0;
  const auto singleLiteState = save(singleLite, 0.0f);

  pulp::format::HeadlessHost host(factory);
  auto& processor = static_cast<t3k::Processor&>(*host.processor());
  const auto restore = [&](const char* name, const auto& state) {
    const auto generation = processor.restoreGeneration();
    if (!host.load_state(state) || processor.restoreGeneration() != generation + 1)
      throw std::runtime_error(std::string(name) + " restore failed or generation did not advance");
  };
  const bool afterGpu = mode == TierCheck::gpuLite || mode == TierCheck::gpuFull ||
                        mode == TierCheck::pendingGpu;
  const bool startsFull = mode == TierCheck::gpuLite;
  if (mode == TierCheck::restore) {
    restore("generic", genericState);
  } else {
    restore("reversed", startsFull ? reversedFullState : reversedState);
  }
  if (afterGpu) {
    const auto a1 = Json::parse(R"({"architecture":"WaveNet","version":"0.5.1","sample_rate":48000,
      "config":{"head_scale":1.0,"layers":[{"input_size":1,"condition_size":1,"channels":1,"kernel_size":1,
                                           "head_size":1,"head_bias":false,"activation":"Tanh","dilations":[1]}]},
      "weights":[0,0,0,0,0,0,0,1]})");
    processor.setGpuRequested(false);
    processor.loadCatalogAsset(bytes(a1), true, true);
    host.prepare(48000, 128, 2, 2);
    if (processor.blockCount() != 2 || processor.gpuStatus().gpuEligibleStages != 1)
      throw std::runtime_error("expected a prepared rig with an A1 GPU candidate and the A2 model");
  }
  pulp::format::StateStoreParamPort port(processor.state());
  pulp::vellum::ParamPortModel params(port);
  CaptureEditorContext context(port);
  pulp::vellum::EditorEnv env(context, params);
  t3k::LevelControls editor(env, processor, t3k::LevelControls::Context::offlineTierTest);
  editor.set_bounds({0, 0, 1024, 614});
  editor.editor_opened();
  if (mode == TierCheck::restore) t3k::LevelControlsTestAccess::checkCpuFooter(editor);
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  if (afterGpu) t3k::LevelControlsTestAccess::checkPendingGpuAction(editor, processor);
  if (mode == TierCheck::pendingGpu) {
    editor.editor_closing();
    host.release();
    std::cout << "Pending GPU availability and accessible action passed.\n";
    return 0;
  }
#endif
  const auto button = [&](float x, float y, const char* label) {
    editor.layout_children_if_needed();
    auto* hit = editor.hit_test({x, y});
    auto* action = dynamic_cast<Button*>(hit);
    if (!action || action->label() != label || action->access_label() != label || !action->is_enabled())
      throw std::runtime_error(std::string("expected enabled '") + label + "', hit '" +
                               (hit ? hit->access_label() : "<nothing>") + "'");
    return action;
  };
  const auto click = [](Button* action) {
    action->on_mouse_down({8, 8});
    action->on_mouse_up({8, 8});
  };
  click(button(226, 267, "NAM block 1"));
  const auto check = [&](const char* step, bool a2, bool high, float size) {
    const auto settings = processor.blockSettings(0);
    if (!settings || settings->modelSize != size)
      throw std::runtime_error(std::string(step) + " expected size " + std::to_string(size) +
                               ", got " + (settings ? std::to_string(settings->modelSize) : "no block"));
    if (a2) {
      const auto child = t3k::importA2Model(bytes(reversed), settings->modelSize);
      if (!child || child->index != (high ? 0 : 1) ||
          child->kind != (high ? t3k::A2Model::Kind::Full : t3k::A2Model::Kind::Lite))
        throw std::runtime_error(std::string(step) + " selected the wrong reversed child");
    }
    auto* low = button(174, 149, a2 ? "Use A2-Lite for this block" : "Use minimum size for this block");
    auto* upper = button(206, 149, a2 ? "Use A2-Full for this block" : "Use maximum size for this block");
    for (auto* action : {low, upper}) {
      const auto expected = (action == upper) == high ? "true" : "false";
      if (action->access_role() != Role::radio || action->access_checked() != expected)
        throw std::runtime_error(std::string(step) + " " + action->label() + " expected radio checked=" +
                                 expected + ", got " + action->access_checked());
    }
    std::cout << step << " size " << size << ", " << (high ? upper : low)->label() << " checked\n";
    return std::pair{low, upper};
  };

  if (afterGpu) {
    auto [liteAction, fullAction] = check("before selecting GPU", true, startsFull, startsFull ? 0.25f : 1.0f);
    const auto generation = processor.restoreGeneration();
    const auto before = processor.catalogReplaceTarget(0).value().identity.lock();
    click(button(972, 595, "Use GPU for eligible models"));
    const auto after = processor.catalogReplaceTarget(0).value().identity.lock();
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
    if (!processor.gpuStatus().requested || !processor.gpuStatus().pendingGpuSwitch ||
        !before || before != after || processor.restoreGeneration() != generation ||
        processor.latency_samples() != 0)
      throw std::runtime_error("GPU selection did not defer the A2 asset and latency until prepare");
#else
    if (!processor.gpuStatus().requested || !before || !after || before == after ||
        processor.restoreGeneration() != generation)
      throw std::runtime_error("GPU selection did not replace the A2 asset at the same restore generation");
#endif
    editor.editor_idle();
    click(startsFull ? liteAction : fullAction);
    check(startsFull ? "first Lite click after GPU" : "first Full click after GPU",
          true, !startsFull, startsFull ? 1.0f : 0.0f);
    editor.editor_closing();
    host.release();
    return 0;
  }

  if (mode == TierCheck::accessibility) {
    auto [liteAction, fullAction] = check("visible accessibility actions", true, false, 1.0f);
    fullAction->on_click();
    check("direct Full activation", true, true, 0.0f);
    liteAction->on_click();
    check("direct Lite activation", true, false, 1.0f);
    auto* faceplate = fullAction->parent();
    const auto beforeHide = host.save_state();
    faceplate->set_visible(false);
    fullAction->on_click();
    faceplate->set_visible(true);
    if (host.save_state() != beforeHide)
      throw std::runtime_error("direct activation changed state while the faceplate was hidden");
    restore("reversed Full before accessibility action", reversedFullState);
    liteAction->on_click();
    if (host.save_state() != reversedFullState)
      throw std::runtime_error("direct activation from the stale view changed restored state");
    editor.editor_idle();
    liteAction->on_click();
    check("direct Lite activation after restore refresh", true, false, 1.0f);
    editor.editor_closing();
    return 0;
  }

  click(check("generic restore", false, false, 0.0f).second);
  check("maximum click", false, true, 1.0f);
  restore("reversed Lite", reversedState);
  editor.editor_idle();
  click(check("reversed restore", true, false, 1.0f).second);
  auto [low, high] = check("Full click", true, true, 0.0f);

  // A stale view must not apply a click even before the first idle refresh.
  restore("pre-idle reversed Full", reversedFullState);
  click(low);
  if (host.save_state() != reversedFullState)
    throw std::runtime_error("stale pre-idle click changed restored state");
  editor.editor_idle();
  check("pre-idle click ignored", true, true, 0.25f);

  // A restore between pointer-down and pointer-up must cancel each old tier action.
  low->on_mouse_down({8, 8});
  restore("reversed Full", reversedFullState);
  editor.editor_idle();
  low->on_mouse_up({8, 8});
  if (host.save_state() != reversedFullState) throw std::runtime_error("stale Lite click changed restored state");
  auto [staleLite, staleFull] = check("restored Full", true, true, 0.25f);
  (void)staleLite;
  staleFull->on_mouse_down({8, 8});
  restore("reversed Lite after Full press", reversedState);
  editor.editor_idle();
  staleFull->on_mouse_up({8, 8});
  if (host.save_state() != reversedState)
    throw std::runtime_error("stale Full click changed restored state");
  auto [keyboardLite, keyboardFull] = check("keyboard source", true, false, 1.0f);
  keyboardFull->on_mouse_down({8, 8});
  keyboardFull->on_mouse_cancel({8, 8});
  keyboardFull->on_mouse_up({8, 8});
  check("cancelled pointer release", true, false, 1.0f);
  keyboardFull->on_mouse_down({8, 8});
  keyboardFull->on_mouse_up({-2, 8});
  check("release outside tier control", true, false, 1.0f);
  keyboardFull->on_mouse_down({8, 8});
  t3k::LevelControlsTestAccess::failModelSwitch(editor);
  check("press before release", true, false, 1.0f);
  keyboardFull->on_mouse_up({8, 8});
  check("Full click across failed model switch", true, true, 0.0f);
  keyboardLite->on_key_event({.key = vellum::view::KeyCode::enter, .is_down = true});
  t3k::LevelControlsTestAccess::failModelSwitch(editor);
  keyboardLite->on_key_event({.key = vellum::view::KeyCode::enter, .is_down = false});
  check("Lite key across failed model switch", true, false, 1.0f);
  keyboardLite->on_key_event({.key = vellum::view::KeyCode::space, .is_down = true});
  restore("reversed Full after keyboard press", reversedFullState);
  editor.editor_idle();
  keyboardLite->on_key_event({.key = vellum::view::KeyCode::space, .is_down = true, .is_repeat = true});
  keyboardLite->on_key_event({.key = vellum::view::KeyCode::space, .is_down = false});
  if (host.save_state() != reversedFullState)
    throw std::runtime_error("stale keyboard tier activation changed restored state");
  click(check("stale activation ignored", true, true, 0.25f).first);
  check("Lite click", true, false, 1.0f);
  restore("same-size automatic mix", automaticState);
  editor.editor_idle();
  auto* sameSizeLite = check("same-size source", true, false, 1.0f).first;
  const std::pair noHistory{false, false};
  if (host.save_state() != automaticState || processor.historyAvailability() != noHistory)
    throw std::runtime_error("automatic mix restore did not start with a clean undo history");
  click(sameSizeLite);
  if (host.save_state() != automaticState || processor.historyAvailability() != noHistory)
    throw std::runtime_error("same-size tier activation changed automatic mix or created undo history");

  auto [replacementLite, replacementFull] = check("replacement source", true, false, 1.0f);
  (void)replacementFull;
  replacementLite->on_mouse_down({8, 8});
  const auto replacementTarget = processor.catalogReplaceTarget(0);
  if (!replacementTarget) throw std::runtime_error("replacement target was unavailable");
  processor.loadCatalogAsset(bytes(generic), true, false, replacementTarget);
  const auto replacedState = host.save_state();
  editor.editor_idle();
  replacementLite->on_mouse_up({8, 8});
  if (host.save_state() != replacedState)
    throw std::runtime_error("stale tier click changed a replaced block");
  restore("reversed after replacement", reversedState);
  editor.editor_idle();

  restore("single", singleState);
  editor.editor_idle();
  button(139, 149, "Bypass block"); // Detail must still be open.
  const auto fixedFull = processor.blockTierOptions(0);
  if (!fixedFull || !fixedFull->a2 || fixedFull->selectable || !fixedFull->high() || low->visible() || high->visible())
    throw std::runtime_error("single Full child lost fixed quality or retained tier controls");
  editor.layout_children_if_needed();
  auto* fixedQuality = dynamic_cast<vellum::view::Label*>(editor.hit_test({174, 149}));
  if (!fixedQuality || fixedQuality->text() != "A2-Full quality" ||
      fixedQuality->access_label() != "A2-Full quality")
    throw std::runtime_error("single Full child is missing visual or accessible quality");
  for (float x : {174.f, 206.f}) {
    auto* hit = editor.hit_test({x, 149});
    if (hit && hit->access_role() == Role::radio)
      throw std::runtime_error("single child retained action " + hit->access_label());
  }
  // Simulate a queued accessibility action after both buttons disappeared.
  low->on_click();
  high->on_click();
  if (host.save_state() != singleState) throw std::runtime_error("hidden action modified single-child state");
  restore("single Lite", singleLiteState);
  editor.editor_idle();
  const auto fixedLite = processor.blockTierOptions(0);
  if (!fixedLite || !fixedLite->a2 || fixedLite->selectable || !fixedLite->low())
    throw std::runtime_error("single Lite child lost fixed quality or retained tier controls");
  editor.layout_children_if_needed();
  fixedQuality = dynamic_cast<vellum::view::Label*>(editor.hit_test({174, 149}));
  if (!fixedQuality || fixedQuality->text() != "A2-Lite quality" ||
      fixedQuality->access_label() != "A2-Lite quality")
    throw std::runtime_error("single Lite child is missing visual or accessible quality");
  editor.editor_closing();
  std::cout << "Single-child A2-Lite and A2-Full quality stayed visible and accessible without tier actions.\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << "Editor restore tier check failed: " << error.what() << '\n';
  return 1;
}

int checkEditorCatalogNavigation() try {
  const auto factory = []() -> std::unique_ptr<pulp::format::Processor> {
    return std::make_unique<t3k::Processor>(std::string{});
  };
  pulp::format::HeadlessHost host(factory);
  auto& processor = static_cast<t3k::Processor&>(*host.processor());
  pulp::format::StateStoreParamPort port(processor.state());
  pulp::vellum::ParamPortModel params(port);
  CaptureEditorContext context(port);
  pulp::vellum::EditorEnv env(context, params);
  struct OfflineStore final : t3k::CatalogStore {
    bool readsSilently() const override { return false; }
    Read read(t3k::CatalogGrant&) override { return Read::empty; }
    bool write(const t3k::CatalogGrant&) override { return true; }
    bool erase() override { return true; }
    Write replace(std::string_view, const t3k::CatalogGrant*) override { return Write::failed; }
  };
  auto session = std::make_shared<t3k::CatalogSession>(
      std::make_shared<OfflineStore>(), t3k::CatalogSession::Request{}, "offline-test");
  t3k::LevelControls editor(env, processor, t3k::LevelControls::Context::offlineTierTest, session);
  t3k::LevelControls peer(env, processor, t3k::LevelControls::Context::offlineTierTest, session);
  editor.set_bounds({0, 0, 1024, 614});
  t3k::LevelControlsTestAccess::checkNavigation(editor, peer);
  std::cout << "Catalog footer stayed fixed across delayed, multi-page, single, empty and failed searches.\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

int checkEditorCatalogGeneration() try {
  const auto factory = []() -> std::unique_ptr<pulp::format::Processor> {
    return std::make_unique<t3k::Processor>(std::string{});
  };
  pulp::format::HeadlessHost host(factory);
  auto& processor = static_cast<t3k::Processor&>(*host.processor());
  const auto bytes = t3k::fixtures::a2SignalBytes();
  processor.loadCatalogAsset(bytes, true, false, {},
                             {.tone = "Restored tone", .toneId = 42, .modelId = 1});
  pulp::format::StateStoreParamPort port(processor.state());
  pulp::vellum::ParamPortModel params(port);
  CaptureEditorContext context(port);
  pulp::vellum::EditorEnv env(context, params);
  t3k::LevelControls editor(env, processor, t3k::LevelControls::Context::offlineTierTest);
  editor.set_bounds({0, 0, 1024, 614});
  t3k::LevelControlsTestAccess::checkStaleCatalogGeneration(editor, processor, bytes);
  std::cout << "Browse completion and deferred model step rejected stale host and preset generations.\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

int checkGallery() {
  std::optional<std::size_t> selected;
  t3k::ChainGallery gallery([&](std::size_t index) { selected = index; });
  gallery.setBlocks(std::vector<t3k::ChainGallery::Tile>(15, {"NAM", {}}), true);
  for (const float scale : {1.0f, 1.5f}) {
    gallery.setDesignScale(scale);
    gallery.set_bounds({0, 0, t3k::ChainGallery::width * scale, t3k::ChainGallery::height * scale});
    gallery.reveal(15);
    gallery.layout_children_if_needed();
    auto* slot = dynamic_cast<vellum::view::TextButton*>(gallery.hit_test(
        {(t3k::ChainGallery::width - 112) * scale, 114 * scale}));
    if (!slot || slot->label() != "Add tone") return 1;
    slot->on_mouse_down({112 * scale, 112 * scale});
    slot->on_mouse_up({112 * scale, 112 * scale});
    if (selected != 15) return 1;

    selected.reset();
    gallery.reveal(0);
    gallery.layout_children_if_needed();
    slot = dynamic_cast<vellum::view::TextButton*>(gallery.hit_test({112 * scale, 114 * scale}));
    if (!slot || slot->label() != "NAM block 1") return 1;
    slot->on_mouse_down({112 * scale, 112 * scale});
    slot->on_mouse_up({112 * scale, 112 * scale});
    if (selected != 0) return 1;
  }
  using Lane = t3k::ChainLane;
  bool mergeClicked = false;
  gallery.onRemoveMerge([&] { mergeClicked = true; });
  gallery.setBlocks({{"Head", {}, Lane::head}, {"Left", {}, Lane::left},
                     {"Right", {}, Lane::right}, {"Tail", {}, Lane::tail}}, true, {true, true});
  struct RoutedTile { float x, y; std::size_t index; };
  constexpr RoutedTile routedTiles[] = {
      {80, 172, 0}, {288, 80, 1}, {288, 264, 2}, {496, 172, 3}, {680, 172, 4},
  };
  for (const float scale : {1.0f, 1.5f}) {
    gallery.setDesignScale(scale);
    gallery.set_bounds({0, 0, t3k::ChainGallery::width * scale, gallery.designHeight() * scale});
    gallery.reveal(0);
    gallery.layout_children_if_needed();
    for (auto [x, y, index] : routedTiles) {
      selected.reset();
      auto* slot = dynamic_cast<vellum::view::TextButton*>(gallery.hit_test({x * scale, y * scale}));
      if (!slot) return 1;
      slot->on_mouse_down({80 * scale, 80 * scale});
      slot->on_mouse_up({80 * scale, 80 * scale});
      if (selected != index) return 1;
    }
    mergeClicked = false;
    auto* junction = dynamic_cast<vellum::view::TextButton*>(gallery.hit_test({392 * scale, 172 * scale}));
    if (!junction || junction->label() != "Remove merge") return 1;
    junction->on_mouse_down({24 * scale, 24 * scale});
    junction->on_mouse_up({24 * scale, 24 * scale});
    if (!mergeClicked) return 1;
  }
  selected.reset();
  gallery.onCreateMerge([&](std::size_t index) { selected = index; });
  gallery.setBlocks({{"Head", {}, Lane::head}, {"Left", {}, Lane::left}, {"Right", {}, Lane::right}},
                    true, {true, false});
  gallery.setDesignScale(1);
  gallery.set_bounds({0, 0, t3k::ChainGallery::width, gallery.designHeight()});
  gallery.reveal(0);
  gallery.layout_children_if_needed();
  auto* merge = dynamic_cast<vellum::view::TextButton*>(gallery.hit_test({380, 264}));
  if (!merge || merge->label() != "Merge after Right block 3") return 1;
  merge->on_mouse_down({12, 80});
  merge->on_mouse_up({12, 80});
  if (selected != 2) return 1;

  t3k::MainScreen root([](std::size_t) {}, [] {}, [](bool) {}, [] {});
  bool loadRequested = false;
  root.addLocalFileAction([&] { loadRequested = true; });
  root.set_bounds({0, 0, t3k::MainScreen::designWidth, t3k::MainScreen::designHeight});
  root.layout_children_if_needed();
  auto* slot = root.hit_test({226, 267});
  if (!slot || !slot->on_context_menu) return 1;
  slot->on_context_menu({112, 112});
  root.layout_children_if_needed();
  auto* load = dynamic_cast<vellum::view::TextButton*>(root.hit_test({260, 292}));
  if (!load || load->label() != "Load File") return 1;
  load->on_mouse_down({34, 17});
  load->on_mouse_up({34, 17});
  if (!loadRequested) return 1;
  bool alignRequested = false;
  root.addAlignControls([&](bool enabled) {
    alignRequested = enabled;
    root.setAlignState(true, enabled, .5f);
  }, [](float) {});
  root.setAlignState(true, false, .5f);
  root.layout_children();
  auto* align = dynamic_cast<vellum::view::TextButton*>(root.hit_test({719, 522}));
  if (!align || align->label() != "Enable Align") return 1;
  align->on_mouse_down({74, 24});
  align->on_mouse_up({74, 24});
  if (!alignRequested) return 1;
  std::optional<std::size_t> invertedLane;
  root.addLanePolarityControls([&](std::size_t channel, bool inverted) {
    if (inverted) invertedLane = channel;
  });
  root.setLanePolarity(true, {false, false});
  root.layout_children();
  auto* polarity = dynamic_cast<vellum::view::ToggleButton*>(root.hit_test({119, 400}));
  if (!polarity || polarity->label() != "Invert right lane polarity") return 1;
  polarity->on_mouse_down({10, 10});
  polarity->on_mouse_up({10, 10});
  if (invertedLane != 1) return 1;
  std::optional<std::size_t> soloLane;
  root.addLaneSoloControls([&](std::size_t channel, bool solo) {
    if (solo) soloLane = channel;
  });
  root.setLaneSolo(true, {});
  root.layout_children();
  auto* solo = dynamic_cast<vellum::view::ToggleButton*>(root.hit_test({99, 204}));
  if (!solo || solo->label() != "Solo left lane") return 1;
  solo->on_mouse_down({9, 10});
  solo->on_mouse_up({9, 10});
  if (soloLane != 0) return 1;
  bool swapped = false;
  root.addLanePanControls([](std::size_t, float) {}, [](bool) {}, [&] { swapped = true; });
  root.setLanePan(true, true, {});
  root.layout_children();
  auto* swap = dynamic_cast<vellum::view::TextButton*>(root.hit_test({123, 267}));
  if (!swap || swap->label() != "Swap left and right lanes") return 1;
  swap->on_mouse_down({13, 13});
  swap->on_mouse_up({13, 13});
  if (!swapped) return 1;
  root.setLanePan(true, false, {});
  if (swap->visible()) return 1;
  std::cout << "Gallery hit tests, Load File, Align, polarity, Solo and lane swap actions passed.\n";
  return 0;
}

int checkModelNavigation() {
  {
    using namespace pulp::runtime;
    static BackgroundJobFunction retained;
    static std::atomic<int> transfers{0};
    const auto failTransfer = +[](BackgroundJobContext&, const std::string&, const std::string&,
                                  std::string_view, std::size_t, int) -> HttpResponse {
      ++transfers;
      throw 1;
    };
    const std::string url = "https://assets.tone3000.com/offline.png";
    {
      t3k::CatalogArtwork rejected(url, [](BackgroundJobFunction job) -> BackgroundJobHandle {
        retained = std::move(job);
        throw 1;
      }, failTransfer);
      if (!retained || rejected.update()) return 1;
    }
    t3k::catalogJobs().submit({}, std::move(retained)).wait();
    if (transfers != 0) return 1;
    t3k::CatalogArtwork invalid(url, [](BackgroundJobFunction job) {
      retained = std::move(job);
      return BackgroundJobHandle{};
    }, failTransfer);
    if (!retained || invalid.update()) return 1;
    t3k::catalogJobs().submit({}, std::move(retained)).wait();
    if (transfers != 0 || invalid.update()) return 1;
    t3k::CatalogArtwork failed(url, nullptr, failTransfer);
    t3k::catalogJobs().wait_all();
    if (transfers != 1 || failed.update()) return 1;
    std::cout << "Rejected artwork work stayed idle and failed artwork left the editor usable.\n";
  }

  if (t3k::isCatalogAuthenticatedDownloadUrl("https://files.tone3000.com/model.nam") ||
      !t3k::isCatalogAuthenticatedDownloadUrl("https://www.tone3000.com/api/v1/models/42") ||
      t3k::isCatalogAuthenticatedDownloadUrl("https://files.tone3000.com.example.org/model.nam") ||
      t3k::isCatalogAuthenticatedDownloadUrl("https://files.tone3000.com@example.org/model.nam") ||
      t3k::isCatalogAuthenticatedDownloadUrl("http://files.tone3000.com/model.nam")) {
    std::cerr << "Catalog model downloads must authenticate only to the documented HTTPS hosts.\n";
    return 1;
  }
  constexpr auto infoJson = R"json({"id":42,"url":"https://www.tone3000.com/tones/amp-42","description":"Amp capture","format":"nam","downloads_count":5246,"favorites_count":320,"models_count":7,"a2_models_count":6,"user":{"username":"maker"}})json";
  const auto info = t3k::parseCatalogToneInfo(infoJson, 42);
  if (!info.error.empty() || info.description != "Amp capture" || info.creator != "maker" ||
      info.counts != std::array{5246, 320, 6} || info.url != "https://www.tone3000.com/tones/amp-42" ||
      !t3k::parseCatalogToneInfo(R"json({"id":42,"url":"https://example.org/tones/amp-42"})json", 42).url.empty() ||
      t3k::parseCatalogToneInfo(infoJson, 43).error.empty() ||
      t3k::parseCatalogToneInfo("[]", 42).error.empty()) {
    std::cerr << "Catalog tone detail parsing or identity validation failed.\n";
    return 1;
  }

  if (t3k::catalogRoute(false, {}, 1, "cab") != "/api/v1/tones/trending?gear=cab" ||
      t3k::catalogRoute(true, {}, 2, "cab") != "/api/v1/tones/search?page_size=10&page=2&gears=cab" ||
      t3k::catalogRoute(true, "amp head", 3) != "/api/v1/tones/search?page_size=10&page=3&query=amp%20head") {
    std::cerr << "Catalog browse and search request paths did not preserve pagination.\n";
    return 1;
  }

  const auto catalog = t3k::parseCatalogTones(R"json({"data":[
    {"id":1,"title":"NAM","url":"https://www.tone3000.com/tones/nam-1",
     "format":"nam","models_count":9,"a2_models_count":0},
    {"id":2,"title":"IR","url":"https://www.tone3000.com/tones/ir-2",
     "format":"ir","models_count":4,"a2_models_count":0},
    {"id":3,"title":"Older NAM","url":"https://www.tone3000.com/tones/nam-3",
     "format":"nam","models_count":2},
    {"id":4,"title":"A2 NAM","url":"https://www.tone3000.com/tones/nam-4",
     "format":"nam","models_count":5,"a2_models_count":3}
  ]})json");
  if (catalog.tones.size() != 4 || catalog.tones[0].modelCount != 0 ||
      catalog.tones[1].modelCount != 4 || catalog.tones[2].modelCount != 2 ||
      catalog.tones[3].modelCount != 3 || catalog.tones[0].hasA2Models ||
      catalog.tones[1].hasA2Models || catalog.tones[2].hasA2Models || !catalog.tones[3].hasA2Models) {
    std::cerr << "Catalog model counts do not match the picker format.\n";
    return 1;
  }

  t3k::CatalogResult models;
  models.tones = {{.title = "Crunch", .id = 101}, {.title = "Crunch", .id = 102}};
  int adjoining = 0;
  const auto first = t3k::catalogModelNeighbor(models, 102, 1, 1, adjoining);
  const auto last = t3k::catalogModelNeighbor(models, 101, 1, -1, adjoining);
  if (!first || first->model.id != 101 || !last || last->model.id != 102 || adjoining != 0)
    return 1;
  models.totalPages = 3;
  if (t3k::catalogModelNeighbor(models, 102, 3, 1, adjoining) || adjoining != 1) return 1;
  if (t3k::catalogModelNeighbor(models, 101, 1, -1, adjoining) || adjoining != 3) return 1;
  if (t3k::catalogModelNeighbor(models, 101, 2, -1, adjoining) || adjoining != 1) return 1;
  adjoining = 0;
  if (t3k::catalogModelNeighbor(models, 999, 2, -1, adjoining) || adjoining != 0) return 1;
  const auto replay = t3k::parseCatalogModels(R"json({"data":[
    {"id":99,"name":"Invalid URL","model_url":"http://example.org/no.nam"},
    {"id":101,"name":"Crunch BAL3 CAB2","model_url":"https://files.tone3000.com/first.nam"},
    {"id":102,"name":"Drive","model_url":"https://files.tone3000.com/second.nam"}],
    "total_pages":2})json", "nam", 2);
  if (!replay.error.empty() || replay.tones.size() != 2 || replay.totalPages != 2 ||
      replay.tones.front().id != 101 || replay.tones.front().format != "nam" ||
      replay.tones.front().modelPosition != 12 || replay.tones.front().modelCount != 13) return 1;

  std::vector<int> requestedPages;
  const auto pickerModels = t3k::collectCatalogModelPages([&](int page) {
    requestedPages.push_back(page);
    return t3k::parseCatalogModels(page == 1
        ? R"json({"data":[{"id":201,"name":"First","model_url":"https://files.tone3000.com/first.nam"}],"total_pages":2})json"
        : R"json({"data":[{"id":202,"name":"Later","model_url":"https://files.tone3000.com/later.nam"}],"total_pages":2})json",
        "nam", page, t3k::catalogModelPickerLimit);
  });
  if (requestedPages != std::vector<int>{1, 2} || pickerModels.tones.size() != 2 ||
      pickerModels.tones.back().id != 202 ||
      pickerModels.tones.back().modelPosition != t3k::catalogModelPickerLimit + 1 ||
      pickerModels.tones.front().modelCount != t3k::catalogModelPickerLimit + 1) return 1;
  const auto failedPicker = t3k::collectCatalogModelPages([&](int page) {
    if (page == 1) return pickerModels;
    return t3k::CatalogResult{.error = "Sign in to browse models", .needsSignIn = true};
  });
  if (!failedPicker.needsSignIn || failedPicker.error.empty() || !failedPicker.tones.empty()) return 1;

  int selections = 0;
  t3k::CatalogCard modelCard(replay.tones.front(), t3k::CatalogCard::Kind::model, [&] {
    ++selections;
  });
  modelCard.set_bounds({0, 0, 300, 48});
  auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(300, 136));
  if (!surface) return 1;
  surface->getCanvas()->clear(SK_ColorTRANSPARENT);
  vellum::canvas::SkiaCanvas canvas(surface->getCanvas());
  modelCard.paint_all(canvas);
  SkPixmap image;
  if (!surface->peekPixels(&image)) return 1;
  bool titleVisible = false;
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); ++x) {
      const auto color = image.getColor(x, y);
      if (y >= 48 && color != SK_ColorTRANSPARENT) return 1;
      if (y < 48 && SkColorGetR(color) > 200) titleVisible = true;
    }
  }
  if (!titleVisible) return 1;
  modelCard.on_mouse_down({150, 24});
  modelCard.on_mouse_up({150, 24});
  if (selections != 1) return 1;
  modelCard.setPicking(replay.tones.front().id);
  modelCard.on_mouse_down({150, 24});
  modelCard.on_mouse_up({150, 24});
  if (modelCard.effectively_enabled() || selections != 1) {
    std::cerr << "A pending model card must reject clicks.\n";
    return 1;
  }
  surface->getCanvas()->clear(SK_ColorTRANSPARENT);
  modelCard.paint_all(canvas);
  if (!surface->peekPixels(&image) || SkColorGetR(image.getColor(150, 24)) < 220) {
    std::cerr << "A pending model card must paint the center progress dot.\n";
    return 1;
  }
  modelCard.setPicking({});
  modelCard.on_mouse_down({150, 24});
  modelCard.on_mouse_up({150, 24});
  if (selections != 2) {
    std::cerr << "Clearing the pending state must restore model card clicks.\n";
    return 1;
  }
  std::cout << "Catalog replay, model navigation, row clipping, and picking state passed.\n";
  return 0;
}

int checkPresetControls() {
  for (const float scale : {1.0f, 1.5f}) {
    int action = 0;
    bool signedIn = false;
    t3k::MainScreen root([](std::size_t) {}, [&] {
      root.showAccountMenu({{"Settings", [&] { action = 6; }},
                            {signedIn ? "Logout" : "Login", [&] {
                              action = 7;
                              signedIn = !signedIn;
                            }}});
    }, [](bool) {}, [&] { action = 5; });
    root.addPresetControls([&] { action = -1; }, [&] { action = 1; }, [&] {
      root.showPresetMenu({{"First preset", [&] { action = 2; }}}, [&] { action = 3; });
    }, [&] { action = 4; });
    root.setPresetName("First preset", true);
    root.set_bounds({0, 0, t3k::MainScreen::designWidth * scale,
                     t3k::MainScreen::designHeight * scale});
    const auto click = [&](float x, float y) {
      root.layout_children();
      auto* target = root.hit_test({x * scale, y * scale});
      if (!target || target == &root) return false;
      const auto bounds = target->local_bounds();
      target->on_mouse_down({bounds.width / 2, bounds.height / 2});
      target->on_mouse_up({bounds.width / 2, bounds.height / 2});
      return true;
    };
    // Settings still works without an account client. A late update must
    // neither insert an action into this menu nor affect a different menu.
    root.showAccountMenu({{"Settings", [&] { action = 6; }}});
    root.updateAccountLabel("Logout");
    if (t3k::MainScreenTestAccess::accountRow(root) || !click(905, 84) || action != 6) return 1;
    for (const auto* label : {"Login", "Logout"}) {
      action = 0;
      root.showAccountMenu({{"Settings", [&] { action = 6; }}, {"", [&] { action = 7; }}});
      root.layout_children();
      auto* row = t3k::MainScreenTestAccess::accountRow(root);
      if (row && root.hit_test({905 * scale, 116 * scale}) == row) return 1;
      root.updateAccountLabel(label);
      if (!click(905, 116) || action != 7) return 1;
    }
    if (!click(956, 32)) return 1;
    root.layout_children();
    auto* account = dynamic_cast<vellum::view::TextButton*>(root.hit_test({905 * scale, 116 * scale}));
    root.updateAccountLabel("Login");
    if (!account || account->label() != "Login" || account->access_label() != account->label()) return 1;
    // A restore can finish while the account menu is open. The stale Login
    // row must be removed before it can turn into a Logout action in place.
    signedIn = true;
    root.updateAccountLabel("Logout");
    if (root.hit_test({905 * scale, 116 * scale}) == account) return 1;
    if (!click(956, 32)) return 1;
    root.layout_children();
    account = dynamic_cast<vellum::view::TextButton*>(root.hit_test({905 * scale, 116 * scale}));
    if (!account || account->label() != "Logout" || account->access_label() != account->label() ||
        !click(905, 116) || action != 7 || signedIn) return 1;
    if (!click(330, 32) || action != -1 || !click(502, 32) || action != 1 ||
        !click(416, 32) || !click(416, 114) || action != 2 ||
        !click(539, 32) || action != 4 || !click(575, 32) || action != 5 ||
        !click(956, 32) || !click(905, 116) || action != 7 ||
        !click(956, 32) || !click(905, 84) || action != 6 ||
        !click(956, 32) || !click(720, 42) || !click(539, 32) || action != 4) {
      std::cerr << "Header menu hit test failed at " << scale
                << "x (last action " << action << ").\n";
      return 1;
    }
  }
  std::cout << "Preset and account menus passed at 1x and 1.5x.\n";
  return 0;
}

int checkBlockEqControls() {
  for (const float scale : {1.0f, 1.5f}) {
    t3k::BlockEqSettings settings;
    t3k::MainScreen root([](std::size_t) {}, [] {}, [](bool) {}, [] {});
    const auto action = [] {};
    int shares = 0;
    root.addDetailActions(action, action, action, action, action, action, {}, [&] { ++shares; });
    root.addBlockEqControls([&](const auto& value) { settings = value; });
    int infoLogins = 0;
    root.addBlockInfoControls([&] {
      root.setBlockInfo("Sign in to TONE3000 to see tone details.", true);
    }, [&] { ++infoLogins; });
    root.set_bounds({0, 0, t3k::MainScreen::designWidth * scale,
                     t3k::MainScreen::designHeight * scale});
    root.setDetail(t3k::MainScreen::DetailState{"NAM", 0, 1, true, "AC30 Brl 3", "AC30 Brl 3"});
    root.layout_children();
    const auto click = [&](float x, float y) {
      auto* target = root.hit_test({x * scale, y * scale});
      if (!target || target == &root) return false;
      const auto box = target->local_bounds();
      target->on_mouse_down({box.width / 2, box.height / 2});
      target->on_mouse_up({box.width / 2, box.height / 2});
      return true;
    };
    if (!click(795, 150)) return 1;
    auto* fader = dynamic_cast<vellum::view::Fader*>(root.hit_test({193 * scale, 300 * scale}));
    if (!fader) return 1;
    fader->set_current_value(.7);
    if (settings.bands[0].gainDb != 6 || !click(599, 150) || !settings.pre ||
        !click(555, 150) || settings.enabled || !click(649, 150) ||
        settings != t3k::BlockEqSettings{} || fader->value() != .5f ||
        !click(737, 150) || fader->visible()) return 1;
    auto* graph = root.hit_test({299 * scale, 309.5f * scale});
    if (!graph || graph == &root) return 1;
    graph->on_mouse_down({186 * scale, 137.5f * scale});
    graph->on_mouse_drag({250 * scale, 75 * scale});
    graph->on_mouse_up({250 * scale, 75 * scale});
    if (settings.bands[0].frequency <= 100 || settings.bands[0].gainDb <= 0) return 1;
    graph->on_mouse_down({250 * scale, 75 * scale});
    graph->on_mouse_drag({313 * scale, 238 * scale});
    graph->on_mouse_up({313 * scale, 238 * scale});
    if (root.hit_test({426 * scale, 410 * scale}) != graph ||
        root.hit_test({435 * scale, 410 * scale}) != graph) return 1;
    auto* q = dynamic_cast<vellum::view::Fader*>(root.hit_test({404 * scale, 150 * scale}));
    if (!q) return 1;
    q->set_current_value(.7);
    if (settings.bands[0].q <= 1 || !click(177, 150) ||
        settings.bands[0].type != t3k::BlockEqType::lowCut ||
        !click(795, 150) || q->visible() || shares != 0) return 1;

    root.setDetail(t3k::MainScreen::DetailState{
        .type = "NAM", .index = 0, .count = 1, .enabled = true,
        .title = "AC30 Brl 3", .model = "AC30 Brl 3", .catalogToneId = 42});
    root.layout_children_if_needed();
    if (!click(795, 150) || shares != 1 || root.blockEqOpen() ||
        !click(707, 150) || !root.blockEqOpen() ||
        !click(753, 150) || !root.blockInfoOpen() || root.blockEqOpen()) return 1;
    auto* infoSignIn = t3k::MainScreenTestAccess::detailInfoSignIn(root);
    if (!infoSignIn || infoSignIn->label() != "Log In" || infoSignIn->access_label() != "Log In" ||
        !click(604, 430) || infoLogins != 1 ||
        !click(707, 150) || !root.blockEqOpen() || root.blockInfoOpen()) return 1;

    if (!click(753, 150) || !root.blockInfoOpen()) return 1;
    std::string longDescription;
    for (int i = 0; i < 30; ++i)
      longDescription += "An amp capture with a long description that wraps in the Info panel. ";
    root.setBlockInfoDescription(std::move(longDescription), "Capture author");
    root.layout_children_if_needed();
    auto* target = root.hit_test({400 * scale, 380 * scale});
    vellum::view::ScrollView* scroller = nullptr;
    for (auto* view = target; view && !scroller; view = view->parent())
      scroller = dynamic_cast<vellum::view::ScrollView*>(view);
    if (!scroller) return 1;
    const float collapsedHeight = scroller->content_size().height;
    if (!click(332, 430)) return 1;
    root.layout_children_if_needed();
    if (scroller->content_size().height <= collapsedHeight + 100 * scale) return 1;
    scroller->scroll_by(0, 40 * scale, false);
    if (scroller->scroll_y() <= 0 || !click(332, 430)) return 1;
    root.layout_children_if_needed();
    if (scroller->content_size().height != collapsedHeight || scroller->scroll_y() != 0) return 1;

    t3k::BlockEqSettings activeEq;
    activeEq.bands[0].type = t3k::BlockEqType::lowCut;
    const auto buttonColor = [&](bool enabled) {
      activeEq.enabled = enabled;
      root.setDetail(t3k::MainScreen::DetailState{
          .type = "NAM", .index = 1, .count = 2, .enabled = true,
          .title = "AC30 Brl 3", .model = "AC30 Brl 3", .eq = activeEq});
      auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(
          static_cast<int>(t3k::MainScreen::designWidth * scale),
          static_cast<int>(t3k::MainScreen::designHeight * scale)));
      if (!surface) return SK_ColorTRANSPARENT;
      vellum::canvas::SkiaCanvas canvas(surface->getCanvas());
      root.layout_children_if_needed();
      root.paint_all(canvas);
      SkPixmap image;
      if (!surface->peekPixels(&image)) return SK_ColorTRANSPARENT;
      return image.getColor(static_cast<int>(786 * scale), static_cast<int>(149 * scale));
    };
    if (buttonColor(true) != SK_ColorYELLOW || buttonColor(false) != SK_ColorBLACK) return 1;
  }
  std::cout << "EQ controls, active/bypassed paint, Catalog header hit targets, and Info scrolling passed at 1x and 1.5x.\n";
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--check-editor-settings-escape") return checkEditorSettingsEscape();
  if (argc == 2 && std::string_view(argv[1]) == "--check-editor-sign-in-retry") return checkEditorSignInRetry();
  if (argc == 2 && std::string_view(argv[1]) == "--check-editor-manual-sign-in-tone")
    return checkEditorManualSignInKeepsCatalogTone();
  if (argc == 2 && std::string_view(argv[1]) == "--check-block-options") return checkBlockOptions();
  if (argc == 2 && std::string_view(argv[1]) == "--check-editor-catalog-navigation")
    return checkEditorCatalogNavigation();
  if (argc == 2 && std::string_view(argv[1]) == "--check-editor-catalog-generation")
    return checkEditorCatalogGeneration();
  if (argc == 2 && std::string_view(argv[1]) == "--check-editor-spread") return checkEditorSpread();
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  if (argc == 2 && std::string_view(argv[1]) == "--check-editor-pending-gpu")
    return checkEditorTierActions(TierCheck::pendingGpu);
#endif
  if (argc == 2 && std::string_view(argv[1]) == "--check-editor-restore-tier-actions")
    return checkEditorTierActions(TierCheck::restore);
  if (argc == 2 && std::string_view(argv[1]) == "--check-editor-tier-accessibility")
    return checkEditorTierActions(TierCheck::accessibility);
  if (argc == 3 && std::string_view(argv[1]) == "--check-editor-tier-after-gpu") {
    const std::string_view tier = argv[2];
    if (tier == "lite") return checkEditorTierActions(TierCheck::gpuLite);
    if (tier == "full") return checkEditorTierActions(TierCheck::gpuFull);
    std::cerr << "Usage: tone3000-capture-main --check-editor-tier-after-gpu lite|full\n";
    return 2;
  }
  if (argc == 3 && std::string_view(argv[1]) == "--check-settings") return checkSettings(argv[2]);
  if (argc == 2 && std::string_view(argv[1]) == "--check-gpu-delay-editor-stress")
    return checkGpuDelayEditorStress();
  if (argc == 2 && std::string_view(argv[1]) == "--check-gallery") return checkGallery();
  if (argc == 2 && std::string_view(argv[1]) == "--check-presets") return checkPresetControls();
  if (argc == 2 && std::string_view(argv[1]) == "--check-models") return checkModelNavigation();
  if (argc == 2 && std::string_view(argv[1]) == "--check-eq") return checkBlockEqControls();
  const bool resizeEqCurve = argc == 3 && std::string_view(argv[2]) == "--resize-eq-curve";
  const bool resize = resizeEqCurve || (argc == 3 && std::string_view(argv[2]) == "--resize");
  const bool eqCurve = resizeEqCurve || (argc == 3 && std::string_view(argv[2]) == "--eq-curve");
  const bool eq = eqCurve || (argc == 3 && std::string_view(argv[2]) == "--eq");
  const bool signedOutInfo = argc == 3 && std::string_view(argv[2]) == "--detail-info-signed-out";
  const bool shareNotice = argc == 3 && std::string_view(argv[2]) == "--detail-share";
  const bool modelSearch = argc == 3 && std::string_view(argv[2]) == "--detail-model-search";
  const bool modelSelect = modelSearch || (argc == 3 && std::string_view(argv[2]) == "--detail-model-select");
  const bool catalogDetail = modelSelect || shareNotice || signedOutInfo || (argc == 3 && std::string_view(argv[2]) == "--detail-catalog");
  const bool bypassed = argc == 3 && std::string_view(argv[2]) == "--detail-bypassed";
  const bool blockOptions = argc == 3 && std::string_view(argv[2]) == "--detail-block-options";
  const bool detail = eq || catalogDetail || bypassed || blockOptions || (argc == 3 && std::string_view(argv[2]) == "--detail");
  const bool monoStretched = argc == 4 && std::string_view(argv[2]) == "--mono-stretched";
  const bool monoHotCleared = argc == 4 && std::string_view(argv[2]) == "--mono-hot-cleared";
  const bool monoHot = monoHotCleared || (argc == 4 && std::string_view(argv[2]) == "--mono-hot");
  const bool account = argc == 4 && std::string_view(argv[2]) == "--account";
  const bool spreadDeck = argc == 4 && std::string_view(argv[2]) == "--spread-deck";
  const bool spreadOn = spreadDeck || (argc == 4 && std::string_view(argv[2]) == "--spread-on");
  const bool pitchDeck = argc == 4 && std::string_view(argv[2]) == "--pitch-deck";
  const bool mono = account || monoStretched || monoHot || spreadOn || pitchDeck ||
      (argc == 4 && std::string_view(argv[2]) == "--mono");
  const int stretch = monoStretched ? 160 : 0;
  const bool settings = argc == 3 && std::string_view(argv[2]) == "--settings";
  const bool routed = (argc == 3 || argc == 4) && std::string_view(argv[2]) == "--routed";
  const bool catalogCards = argc == 3 && std::string_view(argv[2]) == "--catalog-cards";
  const bool artwork = argc == 4 && std::string_view(argv[2]) == "--artwork";
  const std::string_view mode = argc == 3 ? argv[2] : "";
  constexpr std::pair<std::string_view, t3k::TunerInput::Reading> tunerFixtures[] = {
      {"--tuner", {110.0, 0, 9}},
      {"--tuner-idle", {}},
      {"--tuner-intune", {110.0, 0, 9}},
      {"--tuner-flat", {193.4, -23, 7}},
      {"--tuner-sharp", {335.0, 27, 4}},
      {"--tuner-accidental", {371.9, 9, 6}},
  };
  const auto tunerFixture = std::ranges::find_if(tunerFixtures, [mode](const auto& fixture) {
    return fixture.first == mode;
  });
  const bool tuner = tunerFixture != std::end(tunerFixtures);
  if (argc != 2 && !detail && !resize && !account && !artwork && !tuner && !settings &&
      !mono && !catalogCards && !routed) {
    std::cerr << "Usage: tone3000-capture-main <capture.png> [--detail|--detail-bypassed|--detail-block-options|--detail-catalog|--detail-share|--detail-model-select|--detail-model-search|--detail-info-signed-out|--eq|--eq-curve|--resize|--resize-eq-curve|--tuner|--settings] or --check-gallery or --check-presets or --check-editor-restore-tier-actions\n"
                 "       tone3000-capture-main --check-editor-spread\n"
                 "       tone3000-capture-main --check-editor-settings-escape\n"
                 "       tone3000-capture-main --check-editor-manual-sign-in-tone\n"
                 "       tone3000-capture-main --check-editor-tier-accessibility\n"
                 "       tone3000-capture-main --check-editor-tier-after-gpu lite|full\n"
                 "       tone3000-capture-main <capture.png> --artwork <public cover URL>\n"
                 "       tone3000-capture-main <capture.png> --catalog-cards\n"
                 "       tone3000-capture-main <capture.png> --routed [<reference fixture images>]\n"
                 "       tone3000-capture-main <capture.png> [--spread-on|--spread-deck] <reference fixture images>\n"
                 "       tone3000-capture-main <capture.png> --pitch-deck <reference fixture images>\n"
                 "       tone3000-capture-main <capture.png> [--mono|--mono-hot|--mono-hot-cleared|--mono-stretched|--account] <reference fixture images>\n";
    return 2;
  }

  pulp::runtime::ScopedTracingAttachment tracing;
  std::optional<std::size_t> selectedBlock;
  bool undoClicked = false;
  bool redoClicked = false;
  bool settingsRequested = false;
  t3k::MainScreen root([&](std::size_t index) { selectedBlock = index; }, [&] {
    root.showAccountMenu({{"Settings", [&] { settingsRequested = true; }}, {"Login", [] {}}});
  }, [](bool) {}, [] {});
  root.addPresetControls([] {}, [] {}, [] {}, [] {});
  root.addTunerControls([] {}, [] {});
  if (tuner) {
    root.setPresetName("Crunch Rhythm", true);
    root.setTuner(true, false);
    root.setTunerReading(tunerFixture->second);
  }
  root.addKnob("Input", 54).set_value(.5f);
  root.addKnob("Gate", 185, false, 36).set_value(.2f);
  root.addKnob("Bass", 345).set_value(.5f);
  root.addKnob("Middle", 417).set_value(.5f);
  root.addKnob("Treble", 489).set_value(.5f);
  root.addKnob("Output", 970).set_value(.5f);
  root.addPower("Gate enabled", 223).set_on(true);
  root.addPower("Tone EQ enabled", 534).set_on(true);
  const auto spread = root.addSpreadControls([&] { root.setSpreadEnabled(true); });
  spread.offset->set_value(.55f);
  spread.wobble->set_value(.25f);
  spread.crossover->set_value(.5f);
  spread.power->set_on(true);
  spread.wobblePower->set_on(true);
  spread.crossoverPower->set_on(true);
  spread.diffusePower->set_on(true);
  const auto pitch = root.addPitchControls();
  if (pitchDeck) {
    root.setPitchFaceplate(true, true, true, true);
    pitch.semitones->set_value(.5f);
    pitch.power->set_on(true);
    pitch.step->set_on(true);
    pitch.tonality->set_value(1.f);
    pitch.buffer->set_value(1.f / 3.f);
    pitch.mix->set_value(1.f);
  }
  t3k::MainScreen::DetailState display{"NAM", 0, 1, true, "AC30 Brl 3", "AC30 Brl 3",
                                       true, {}, false, false, "Amp Head"};
  bool shareClicked = false;
  int pickedModel = 0;
  if (detail) {
    const auto action = [] {};
    root.addDetailActions(action, [&] {
      display.enabled = !display.enabled;
      root.setDetail(display);
    }, action, action, action, action, [&] {
      auto& picker = root.openModelPicker([&](int id) { pickedModel = id; });
      if (modelSearch) {
        picker.setOptions({{1, "AC30-6 TB Brl 3"}, {2, "AC30-6 TB Brl 2"},
                           {3, "AC30-6 TB Brl 4"}, {4, "AC30-6 TB Nrm 2"},
                           {5, "AC30-6 TB Nrm 3"}, {6, "AC30-6 TB Nrm 4"},
                           {7, "AC30-6 TB Brl 5"}, {8, "AC30-6 TB Brl 6"},
                           {9, "AC30-6 TB Brl 7"}, {10, "AC30-6 TB Nrm 5"},
                           {11, "AC30-6 TB Nrm 6"}, {12, "AC30-6 TB Nrm 7"}}, 1);
      } else {
        picker.setOptions({{1, "AC30-6 TB Brl 3"}, {2, "AC30-6 TB Brl 2"},
                           {3, "AC30-6 TB Brl 4"}, {4, "AC30-6 TB Nrm 2"},
                           {5, "AC30-6 TB Nrm 3"}, {6, "AC30-6 TB Nrm 4"}}, 1);
      }
    }, [&] {
      shareClicked = true;
      root.setNotice("Link Copied");
    });
    root.addBlockInfoControls([&] {
      root.setBlockInfo("Sign in to TONE3000 to see tone details.", true);
    }, action);
    root.addBlockEqControls([](const auto&) {});
    if (blockOptions) {
      root.addBlockOptions([](bool, t3k::MainScreen::TierInteraction) {},
                           [] { return t3k::MainScreen::TierInteraction{}; }, action);
      display.showTierControls = true;
      display.fullTier = true;
      display.showNormalize = true;
      display.normalized = true;
    }
    root.addKnob("", 147, true).set_value(.5f);
    root.addKnob("", 817, true).set_value(.85f);
    root.addKnob("", 877, true).set_value(.5f);
    display.catalogToneId = catalogDetail || eq ? 42 : 0;
    if (modelSelect) {
      display.title = "'02 Vox AC30/6 Top Boost";
      display.model = "AC30-6 TB Brl 3";
      display.canStepModel = true;
    }
    if (signedOutInfo) display.title = "'02 Vox AC30/6 Top Boost";
    if (eq) {
      display.eq.bands[0] = {t3k::BlockEqType::lowCut, 80, 0, .71f};
      display.eq.bands[1] = {t3k::BlockEqType::bell, 220, -2.5f, 1.2f};
      display.eq.bands[2] = {t3k::BlockEqType::bell, 800, 3, .9f};
      display.eq.bands[3] = {t3k::BlockEqType::bell, 2200, 1.5f, 1.4f};
      display.eq.bands[4] = {t3k::BlockEqType::bell, 4500, -1, 2};
      display.eq.bands[5] = {t3k::BlockEqType::highCut, 9500, 0, .71f};

      // Recreate the reference testbed spectrum for the seeded EQ scenarios.
      t3k::BlockSpectrum::Bins bins{};
      for (std::size_t i = 0; i < bins.size(); ++i) {
        const double x = static_cast<double>(i) / (bins.size() - 1);
        const double offset = x - .28;
        const double level = -18 - 220 * offset * offset + 4 * std::sin(i * 1.7) * std::exp(-x * 1.5);
        bins[i] = static_cast<float>(std::clamp(level, -100.0, -8.0));
      }
      root.setBlockSpectrum(bins);
    }
    if (catalogDetail && !signedOutInfo) {
      display.canChooseModel = true;
      display.modelPosition = modelSelect ? 1 : 2;
      display.modelCount = modelSearch ? 12 : 6;
    }
    root.setDetail(display);
    if (catalogDetail && !signedOutInfo) root.setBlockInfoCounts({5246, 320, 6});
    // The local-model reference seeds block input at -22 dBFS and output at -16 dBFS.
    root.setBlockMeterPeaks(std::pow(10.0f, -22.0f / 20.0f), std::pow(10.0f, -16.0f / 20.0f), 0);
  }
  root.set_bounds({0, 0, t3k::MainScreen::designWidth, t3k::MainScreen::designHeight});
  const auto fixtureArtwork = [&](const char* filename) -> std::shared_ptr<t3k::CatalogArtwork> {
    const auto path = std::filesystem::path(argv[3]) / filename;
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (size <= 0 || size > 1024 * 1024) {
      std::cerr << "Missing or oversized fixture artwork " << path << '\n';
      return {};
    }
    std::vector<char> bytes(static_cast<std::size_t>(size));
    file.seekg(0);
    if (!file.read(bytes.data(), size)) return {};
    return std::make_shared<t3k::CatalogArtwork>(std::span<const char>(bytes));
  };
  // Seed the reference's loaded mono chain through the same tile API used by the editor.
  if (mono) {
    std::vector<t3k::ChainGallery::Tile> tiles;
    constexpr std::pair<const char*, const char*> fixture[] = {
      {"Green Russian Big Muff + BD-2", "pedal-muff.jpg"},
      {"'02 Vox AC30/6 Top Boost", "amp-vox.jpg"},
      {"UK Greenback - Marshall 1960TV 4x12 M201", "cab-412.jpg"},
    };
    for (const auto& [title, filename] : fixture) {
      auto cover = fixtureArtwork(filename);
      if (!cover) return 1;
      tiles.push_back({title, std::move(cover)});
    }
    root.set_bounds({0, 0, t3k::MainScreen::designWidth, static_cast<float>(t3k::MainScreen::designHeight + stretch)});
    root.setBlocks(std::move(tiles), true);
    root.setPresetName("Crunch Rhythm", true);
    root.addHistoryControls([&] { undoClicked = true; }, [&] { redoClicked = true; });
    root.setHistoryAvailability(true, false);
    root.setMeterPeaks(monoHot ? 1.0f : .105f, monoHot ? .708f : .208f, 0);
  } else {
    root.setMeterPeaks(.105f, .208f, 0);
  }
  if (routed) {
    using Lane = t3k::ChainLane;
    if (argc == 4) {
      std::vector<t3k::ChainGallery::Tile> tiles;
      struct ReferenceTile { const char* title; const char* file; Lane lane; };
      constexpr ReferenceTile fixture[] = {
          {"'02 Vox AC30/6 Top Boost", "amp-vox.jpg", Lane::head},
          {"UK Greenback - Marshall 1960TV 4x12 M201", "cab-412.jpg", Lane::left},
          {"Roland JC-40", "amp-jc40.jpg", Lane::right},
          {"AMS Neve 88R LB", "outboard-neve.jpg", Lane::tail},
      };
      for (const auto& [title, file, lane] : fixture) {
        auto cover = fixtureArtwork(file);
        if (!cover) return 1;
        tiles.push_back({title, std::move(cover), lane});
      }
      root.setBlocks(std::move(tiles), true, {true, true});
      root.addHistoryControls([] {}, [] {});
      root.setHistoryAvailability(true, false);
    } else {
      root.setBlocks({{"ProCo RAT 2", {}, Lane::head}, {"Orange OR60", {}, Lane::left},
                      {"Rockerverb", {}, Lane::right}, {"Cabinet", {}, Lane::tail},
                      {"Space Echo", {}, Lane::tail}}, true, {true, true});
      root.setPresetName("Dual Orange Merge", true);
    }
    root.setSpreadAvailable(false, true);
    root.addLanePolarityControls([](std::size_t, bool) {});
    root.setLanePolarity(true, {});
    root.addLaneSoloControls([](std::size_t, bool) {});
    root.setLaneSolo(true, {});
    root.addLanePanControls([](std::size_t, float) {}, [](bool) {}, [] {});
    root.setLanePan(true, true, {});
    root.addAlignControls([](bool) {}, [](float) {});
    root.setAlignState(true, false, .5f);
  }
  if (artwork) {
    if (!t3k::isArtworkUrl(argv[3])) return 2;
    auto cover = std::make_shared<t3k::CatalogArtwork>(argv[3]);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    bool loaded = false;
    while (!(loaded = cover->update()) && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (!loaded) {
      std::cerr << "The public cover did not load.\n";
      return 1;
    }
    root.setBlocks({{"Studio 3 Live Room", cover}}, true);
  }
  root.layout_children();
  if (mono) {
    for (std::size_t i = 0; i < 3; ++i) {
      auto* tile = root.hit_test({226.0f + 248.0f * i, 267.0f + stretch / 2.0f});
      if (!tile || tile == &root) return 1;
      const auto area = tile->local_bounds();
      tile->on_mouse_down({area.width / 2, area.height / 2});
      tile->on_mouse_up({area.width / 2, area.height / 2});
      if (selectedBlock != i) return 1;
    }
    auto clickHistory = [&](vellum::view::Point point) {
      auto* target = root.hit_test(point);
      if (!target || target == &root) return;
      target->on_mouse_down({14, 14});
      target->on_mouse_up({14, 14});
    };
    clickHistory({831, 32});
    clickHistory({875, 32});
    if (!undoClicked || redoClicked) return 1;
    root.setHistoryAvailability(false, true);
    clickHistory({875, 32});
    if (!redoClicked) return 1;
    root.setHistoryAvailability(true, false);
  }
  if (monoHotCleared) {
    const vellum::view::Point clipPosition{55, 99};
    auto* clip = root.hit_test(clipPosition);
    if (!clip || clip == &root) return 1;
    clip->on_mouse_down({8, 8});
    clip->on_mouse_up({8, 8});
    root.layout_children_if_needed();
    if (clip->visible() || root.hit_test(clipPosition) == clip) return 1;
  }
  if (eq || signedOutInfo || bypassed || shareNotice) {
    const auto click = [&](float x) {
      auto* target = root.hit_test({x, 150});
      if (!target || target == &root) return false;
      const auto box = target->local_bounds();
      target->on_mouse_down({box.width / 2, box.height / 2});
      target->on_mouse_up({box.width / 2, box.height / 2});
      return true;
    };
    if (bypassed) {
      if (!click(139) || display.enabled) return 1;
    } else if (shareNotice) {
      if (!click(797) || !shareClicked) return 1;
    } else if (signedOutInfo) {
      if (!click(753) || !root.blockInfoOpen()) return 1;
    } else if (!click(707) || (eqCurve && !click(649))) {
      return 1;
    }
    if (eqCurve) {
      // Select the second band shown in the upstream curve capture.
      constexpr float plotLeft = 113;
      constexpr float plotTop = 172;
      const float x = 798 * std::log(220.f / 20) / std::log(1000.f);
      const float y = 275 * (.5f + 2.5f / 15 * (.5f - 12.f / 273));
      auto* curve = root.hit_test({plotLeft + x, plotTop + y});
      if (!curve || curve == &root) return 1;
      curve->on_mouse_down({x, y});
      curve->on_mouse_up({x, y});
    }
  }

  if (modelSelect) {
    auto* trigger = root.hit_test({436, 413});
    if (!trigger || trigger == &root) return 1;
    trigger->on_mouse_down({20, 18});
    trigger->on_mouse_up({20, 18});
    if (!root.modelPickerOpen()) return 1;
    root.layout_children_if_needed();
    auto* search = dynamic_cast<vellum::view::TextEditor*>(root.hit_test({218, 166}));
    if (!search) return 1;
    if (modelSearch) {
      search->on_text_input({"nrm"});
      root.layout_children_if_needed();
      if (search->text() != "nrm") return 1;
      const auto pickerBounds = root.modelPicker()->bounds();
      const float y = pickerBounds.y + 66;
      auto* row = dynamic_cast<vellum::view::TextButton*>(root.hit_test({250, y}));
      if (!row || row->label() != "AC30-6 TB Nrm 2") return 1;
    }
  }

  const auto clickAccountPoint = [&](vellum::view::Point point, vellum::view::Point local) {
    auto* target = root.hit_test(point);
    if (!target || target == &root) return false;
    target->on_mouse_down(local);
    target->on_mouse_up(local);
    root.layout_children_if_needed();
    return true;
  };
  if (spreadOn) {
    if (!clickAccountPoint({707, 521}, {74, 12}) ||
        !spread.offset->visible() || !spread.power->visible() ||
        root.hit_test({918, 519}) != spread.balance) return 1;
    root.setMeterPeaks(.105f, .208f, .18f, true, 0);
    root.layout_children_if_needed();
    if (spreadDeck) {
      spread.offset->on_context_menu({35, 30});
      if (!spread.wobble->visible() || root.hit_test({741, 431}) != spread.wobble) return 1;
    }
  }
  if (pitchDeck) {
    if (root.hit_test({253, 519}) != pitch.semitones || pitch.buffer->visible()) return 1;
    pitch.semitones->on_context_menu({35, 36});
    if (root.hit_test({438, 443}) != pitch.buffer) return 1;
    pitch.buffer->set_current_value(1);
    if (pitch.buffer->get_value_string() != "60 ms") return 1;
    pitch.buffer->set_value(1.f / 3.f);
  }
  if (account || settings) {
    if (!clickAccountPoint({960, 32}, {31, 20})) return 1;
    auto* row = dynamic_cast<vellum::view::TextButton*>(root.hit_test({855, 87}));
    if (!row || row->label() != "Settings" || settingsRequested) return 1;
    if (settings && (!clickAccountPoint({855, 87}, {36, 18}) || !settingsRequested ||
                     root.hit_test({855, 87}) == row)) return 1;
  }

  const int rasterScale = resize ? 3 : 2;
  auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(
      rasterScale * t3k::MainScreen::designWidth, rasterScale * (t3k::MainScreen::designHeight + stretch)));
  if (!surface) return 1;
  auto* pixels = surface->getCanvas();
  pixels->scale(2, 2);
  vellum::canvas::SkiaCanvas canvas(pixels);
  if (catalogCards) {
    pixels->clear(SK_ColorBLACK);
    const auto paintCard = [&](float x, const char* title) {
      t3k::CatalogTone tone;
      tone.title = title;
      tone.creator = "Fixture creator";
      tone.gear = "amp";
      tone.format = "nam";
      tone.downloads = 1240;
      tone.modelCount = 12;
      t3k::CatalogCard card(std::move(tone), t3k::CatalogCard::Kind::tone, [] {});
      card.set_bounds({0, 0, 428, 136});
      canvas.save();
      canvas.translate(x, 24);
      card.paint_all(canvas);
      canvas.restore();
    };
    paintCard(24, "British Combo");
    paintCard(464, "Édition spéciale British Valve Combo with a bright channel and additional cabinet options");
  } else if (settings) {
    t3k::SettingsScreen screen({}, [] {}, [](bool) {}, PULP_PLUGIN_VERSION, [] {});
    screen.set_bounds({0, 0, t3k::MainScreen::designWidth, t3k::MainScreen::designHeight});
    screen.layout_children_if_needed();
    screen.paint_all(canvas);
  } else if (resize) {
    for (int frame = 0; frame < 120; ++frame) {
      PULP_TRACE_SCOPE_NAMED("render", "tone3000_offscreen_resize");
      const float scale = 1 + std::min(frame, 119 - frame) / 118.0f;
      root.set_bounds({0, 0, scale * t3k::MainScreen::designWidth,
                       scale * t3k::MainScreen::designHeight});
      root.layout_children_if_needed();
      pixels->clear(SK_ColorBLACK);
      root.paint_all(canvas);
    }
  } else {
    root.paint_all(canvas);
  }
  if (modelSelect) {
    const auto pickerBounds = root.modelPicker()->bounds();
    if (modelSearch) {
      using vellum::view::KeyCode;
      auto* search = dynamic_cast<vellum::view::TextEditor*>(root.hit_test({218, pickerBounds.y + 25}));
      if (!search) return 1;
      for (int i = 0; i < 5; ++i)
        if (!search->on_key_event({KeyCode::down})) return 1;
      auto* last = dynamic_cast<vellum::view::TextButton*>(
          root.hit_test({250, pickerBounds.y + pickerBounds.height - 12}));
      if (!last || last->label() != "AC30-6 TB Nrm 7") return 1;
      if (!search->on_key_event({KeyCode::up}) || !search->on_key_event({KeyCode::enter}) ||
          pickedModel != 11 || root.modelPickerOpen()) return 1;
      auto* trigger = root.hit_test({436, 413});
      if (!trigger || !trigger->has_focus()) return 1;
      trigger->on_mouse_down({20, 18});
      trigger->on_mouse_up({20, 18});
      root.layout_children_if_needed();
      if (!root.modelPickerOpen()) return 1;
      search = dynamic_cast<vellum::view::TextEditor*>(
          root.hit_test({218, root.modelPicker()->bounds().y + 25}));
      if (!search || !search->on_key_event({KeyCode::escape}) || root.modelPickerOpen() ||
          pickedModel != 11 || !trigger->has_focus()) return 1;
    } else {
      auto* row = root.hit_test({250, pickerBounds.y + 66});
      if (!row) return 1;
      row->on_mouse_down({15, 15});
      row->on_mouse_up({15, 15});
      if (pickedModel != 1 || root.modelPickerOpen()) return 1;
    }
  }
  SkPixmap image;
  if (!surface->peekPixels(&image)) return 1;
  const auto png = SkPngEncoder::Encode(image, {});
  if (!png) return 1;
  std::ofstream output(argv[1], std::ios::binary);
  output.write(static_cast<const char*>(png->data()), static_cast<std::streamsize>(png->size()));
  return output ? 0 : 1;
}
