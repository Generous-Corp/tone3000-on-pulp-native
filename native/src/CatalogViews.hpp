#pragma once

#include "Catalog.hpp"
#include "EditorAssets.hpp"

#include <vellum/view/buttons.hpp>
#include <vellum/view/ui_components.hpp>
#include <vellum/view/widgets.hpp>

namespace t3k {

class CatalogHeader final : public vellum::view::View {
public:
  CatalogHeader() {
    flex().preferred_height = 64;
    flex().flex_shrink = 0;
  }

  void paint(vellum::canvas::Canvas& canvas) override {
    canvas.draw_svg(editorLogo, 0, 20, 160, 24.38f);
    canvas.set_fill_color(vellum::canvas::Color::rgba(.22f, .22f, .23f, 1));
    canvas.fill_rect(0, 63, local_bounds().width, 1);
  }
};

class CatalogScroll final : public vellum::view::ScrollView {
public:
  CatalogScroll() {
    auto content = std::make_unique<vellum::view::View>();
    content->flex().gap = 16;
    content_ = content.get();
    add_child(std::move(content));
  }

  View& content() { return *content_; }

  void setRows(std::size_t count, float rowHeight) {
    contentHeight_ = count == 0 ? 0.0f
        : count * rowHeight + (count - 1) * content_->flex().gap;
    invalidate_layout();
    set_scroll(0, 0);
  }

  bool owns_child_layout() const override { return true; }

  void layout_children() override {
    const auto area = local_bounds();
    content_->set_bounds({0, 0, area.width, contentHeight_});
    content_->layout_children_if_needed();
    set_content_size({area.width, contentHeight_});
  }

private:
  View* content_;
  float contentHeight_ = 0;
};

class CatalogGearChip final : public vellum::view::ToggleButton {
public:
  explicit CatalogGearChip(const CatalogGear& gear) {
    set_label(gear.label);
    flex().preferred_width = gear.chipWidth;
  }

  void paint(vellum::canvas::Canvas& canvas) override {
    using vellum::canvas::Color;
    const auto bounds = local_bounds();
    const float radius = bounds.height / 2;
    canvas.set_fill_color(is_on() ? Color::rgba(.16f, .16f, .17f, 1) : Color::rgba(0, 0, 0, 1));
    canvas.fill_rounded_rect(0, 0, bounds.width, bounds.height, radius);
    canvas.set_stroke_color(is_on() ? Color::rgba(.92f, .92f, .94f, 1)
                                    : Color::rgba(.25f, .25f, .27f, 1));
    canvas.set_line_width(1);
    canvas.stroke_rounded_rect(.5f, .5f, bounds.width - 1, bounds.height - 1, radius);
    canvas.set_font("sans-serif", 14);
    canvas.set_text_align(vellum::canvas::TextAlign::center);
    canvas.set_fill_color(Color::rgba(.89f, .89f, .91f, 1));
    canvas.fill_text(label(), bounds.width / 2, bounds.height / 2 + 5);
  }

};

class CatalogCard final : public vellum::view::TextButton {
public:
  CatalogCard(CatalogTone tone, std::function<void()> select)
      : TextButton(tone.title), tone_(std::move(tone)) {
    on_click = std::move(select);
    flex().flex_grow = 1;
    flex().flex_basis = 0;
    if (!tone_.artwork.empty()) {
      pendingArtwork_ = std::make_shared<std::string>();
      artworkJob_ = catalogJobs().submit({.name = "TONE3000 cover art"},
          [result = pendingArtwork_, url = tone_.artwork](auto& job) {
            auto response = catalogTransfer(job, url, {}, {}, 1024 * 1024, 4);
            if (response.ok()) *result = std::move(response.body);
          });
    }
  }

  ~CatalogCard() override { artworkJob_.cancel(); }

  void updateArtwork() {
    if (!pendingArtwork_ || !artworkJob_.is_finished()) return;
    artwork_ = std::move(*pendingArtwork_);
    pendingArtwork_.reset();
    if (!artwork_.empty()) request_repaint();
  }

  void paint(vellum::canvas::Canvas& canvas) override {
    using vellum::canvas::Color;
    const auto area = local_bounds();
    canvas.set_fill_color(Color::rgba(.09f, .09f, .10f, 1));
    canvas.fill_rounded_rect(0, 0, area.width, area.height, 12);
    const float imageSize = area.height - 24;
    const float textX = imageSize + 28;
    const bool isTone = tone_.id != 0;
    if (isTone) {
      canvas.set_fill_color(Color::rgba(.14f, .14f, .15f, 1));
      canvas.fill_rounded_rect(12, 12, imageSize, imageSize, 8);
      if (!artwork_.empty()) {
        canvas.save();
        canvas.clip_rect(12, 12, imageSize, imageSize);
        canvas.draw_image_from_data(reinterpret_cast<const uint8_t*>(artwork_.data()),
                                    artwork_.size(), 12, 12, imageSize, imageSize);
        canvas.restore();
      }
      std::string type = tone_.gear;
      for (const auto& gear : catalogGears) {
        if (tone_.gear == gear.id) {
          type = gear.label;
          break;
        }
      }
      if (!tone_.format.empty()) {
        if (!type.empty()) type += "   ";
        type += tone_.format == "nam" ? "NAM" : "IR";
      }
      text(canvas, type, textX, 34, 13, area.width, .62f);
      text(canvas, tone_.creator, textX, 86, 13, area.width, .62f);
      text(canvas, "↓ " + std::to_string(tone_.downloads) + "   ·   " +
           std::to_string(tone_.modelCount) + " models", textX, 113, 12, area.width, .62f);
    }
    text(canvas, tone_.title, isTone ? textX : 16, isTone ? 60 : area.height / 2 + 5,
         15, area.width, 1.0f);
  }

private:
  static void text(vellum::canvas::Canvas& canvas, const std::string& title,
                   float x, float y, float size, float width, float brightness) {
    canvas.save();
    canvas.clip_rect(x, 0, std::max(0.0f, width - x - 10), 136);
    canvas.set_text_align(vellum::canvas::TextAlign::left);
    canvas.set_font("sans-serif", size);
    canvas.set_fill_color(vellum::canvas::Color::rgba(brightness, brightness, brightness, 1));
    canvas.fill_text(title, x, y);
    canvas.restore();
  }

  CatalogTone tone_;
  pulp::runtime::BackgroundJobHandle artworkJob_;
  std::shared_ptr<std::string> pendingArtwork_;
  std::string artwork_;
};

}  // namespace t3k
