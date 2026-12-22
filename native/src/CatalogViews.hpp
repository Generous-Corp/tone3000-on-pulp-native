#pragma once

#include "BlockIcons.hpp"
#include "CatalogArtwork.hpp"
#include "CatalogGearGlyphs.hpp"
#include "EditorAssets.hpp"

#include <vellum/view/buttons.hpp>
#include <vellum/view/widgets.hpp>

#include <optional>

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

class CatalogGearChip final : public vellum::view::ToggleButton {
public:
  explicit CatalogGearChip(const CatalogGear& gear) {
    constexpr std::pair<std::string_view, const char*> glyphs[] = {
        {"amp-cab", catalogFullRigGlyph}, {"amp", catalogAmpGlyph},
        {"cab", catalogSpeakerCabGlyph}, {"pedal", catalogPedalGlyph},
        {"outboard", catalogOutboardGlyph}, {"space", catalogSpaceGlyph},
        {"experimental", catalogExperimentalGlyph},
    };
    const auto glyph = std::ranges::find_if(glyphs, [&](const auto& item) { return item.first == gear.id; });
    if (glyph != std::end(glyphs)) {
      activeGlyph_ = glyph->second;
      idleGlyph_ = activeGlyph_;
      for (std::size_t pos = 0; (pos = idleGlyph_.find("#ffffff", pos)) != std::string::npos; pos += 7)
        idleGlyph_.replace(pos, 7, "#8d8d93");
    }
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
    constexpr float glyphSize = 20;
    constexpr float gap = 6;
    const float left = (bounds.width - glyphSize - gap - canvas.measure_text(label())) / 2;
    canvas.draw_svg(is_on() ? activeGlyph_ : idleGlyph_, left, (bounds.height - glyphSize) / 2,
                    glyphSize, glyphSize);
    canvas.set_text_align(vellum::canvas::TextAlign::left);
    canvas.set_fill_color(is_on() ? Color::rgba(1, 1, 1, 1)
                                 : Color::rgba(141 / 255.f, 141 / 255.f, 147 / 255.f, 1));
    canvas.fill_text(label(), left + glyphSize + gap, bounds.height / 2 + 5);
  }

private:
  std::string activeGlyph_;
  std::string idleGlyph_;
};

class CatalogCard final : public vellum::view::TextButton {
public:
  enum class Kind { tone, model };

  CatalogCard(CatalogTone tone, Kind kind, std::function<void()> select)
      : TextButton(tone.title), tone_(std::move(tone)), kind_(kind), title_(tone_.title),
        artwork_(kind == Kind::tone ? tone_.artwork : std::string{}) {
    on_click = std::move(select);
    flex().flex_grow = 1;
    flex().flex_basis = 0;
    title_.set_font_family("sans-serif");
    title_.set_font_size(14);
    title_.set_font_weight(700);
    title_.set_line_height(18.2f);
    title_.set_multi_line(true);
    title_.set_line_clamp(2);
    title_.set_text_color(vellum::canvas::Color::rgba(1, 1, 1, 1));
  }

  void setPicking(std::optional<int> active) {
    picking_ = active && *active == tone_.id;
    View::set_enabled(!active);
    TextButton::set_enabled(!active);
    set_opacity(active && !picking_ ? .45f : 1.0f);
    request_repaint();
  }

  void updateArtwork() {
    if (artwork_.update()) request_repaint();
  }

  void paint(vellum::canvas::Canvas& canvas) override {
    using vellum::canvas::Color;
    const auto area = local_bounds();
    canvas.set_fill_color(Color::rgba(.09f, .09f, .10f, 1));
    canvas.fill_rounded_rect(0, 0, area.width, area.height, 12);
    canvas.save();
    canvas.clip_rect(0, 0, area.width, area.height);
    if (kind_ == Kind::model) {
      text(canvas, tone_.title, 16, area.height / 2 + 5, 15, area.width, 1.0f);
      paintPicking(canvas, area);
      canvas.restore();
      return;
    }
    const float imageSize = area.height - 24;
    const float textX = imageSize + 28;
    canvas.set_fill_color(Color::rgba(.14f, .14f, .15f, 1));
    canvas.fill_rounded_rect(12, 12, imageSize, imageSize, 8);
    canvas.save();
    canvas.clip_rect(12, 12, imageSize, imageSize);
    artwork_.drawSquare(canvas, 12, 12, imageSize);
    canvas.restore();
    std::string type = tone_.gear;
    for (const auto& gear : catalogGears) {
      if (tone_.gear == gear.id) {
        type = gear.label;
        break;
      }
    }
    canvas.set_font("sans-serif", 13);
    const float badgeX = textX + (type.empty() ? 0 : canvas.measure_text(type) + 8);
    text(canvas, type, textX, 34, 13, area.width, .62f);
    if (tone_.format == "nam" || tone_.format == "ir") {
      const bool nam = tone_.format == "nam";
      const float badgeWidth = nam ? 34 : 27;
      paintBlockBadge(canvas, nam ? "NAM" : "IR", badgeX, 20, badgeWidth);
      if (tone_.hasA2Models)
        canvas.draw_svg(blockA2Icon, badgeX + badgeWidth + 8, 20, 18, 18);
    }
    const float titleWidth = std::max(0.0f, area.width - textX - 12);
    const float titleHeight = title_.measured_height(titleWidth);
    constexpr float titleTop = 42;
    title_.set_bounds({0, 0, titleWidth, titleHeight});
    canvas.save();
    canvas.translate(textX, titleTop);
    canvas.clip_rect(0, 0, titleWidth, titleHeight);
    title_.paint(canvas);
    canvas.restore();
    const float creatorBaseline = titleTop + titleHeight + 16;
    text(canvas, tone_.creator, textX, creatorBaseline, 13, area.width, .62f);
    canvas.set_font("sans-serif", 13);
    const std::string downloads = std::to_string(tone_.downloads);
    const float modelsX = textX + 20 + canvas.measure_text(downloads) + 16;
    const float statsBaseline = creatorBaseline + 22;
    canvas.draw_svg(blockDownloadIcon, textX, statsBaseline - 12, 14, 14);
    canvas.draw_svg(blockFolderIcon, modelsX, statsBaseline - 12, 14, 14);
    text(canvas, downloads, textX + 20, statsBaseline, 13, area.width, .62f);
    text(canvas, std::to_string(tone_.modelCount), modelsX + 20, statsBaseline, 13, area.width, .62f);
    paintPicking(canvas, area);
    canvas.restore();
  }

private:
  void paintPicking(vellum::canvas::Canvas& canvas, const vellum::view::Rect& area) const {
    if (!picking_) return;
    using vellum::canvas::Color;
    canvas.set_fill_color(Color::rgba(0, 0, 0, .65f));
    canvas.fill_rounded_rect(0, 0, area.width, area.height, 12);
    canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
    for (float x : {-12.0f, 0.0f, 12.0f})
      canvas.fill_circle(area.width / 2 + x, area.height / 2, 3);
  }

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
  Kind kind_;
  bool picking_ = false;
  vellum::view::Label title_;
  CatalogArtwork artwork_;
};

}  // namespace t3k
