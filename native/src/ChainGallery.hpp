#pragma once

#include "CatalogArtwork.hpp"

#include <vellum/view/buttons.hpp>
#include <vellum/view/ui_components.hpp>

#include <algorithm>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace t3k {

class ChainGallery final : public vellum::view::ScrollView {
public:
  static constexpr float width = 827;
  static constexpr float height = 228;

  struct Tile {
    std::string title;
    std::shared_ptr<CatalogArtwork> artwork;
    bool operator==(const Tile&) const = default;
  };

  explicit ChainGallery(std::function<void(std::size_t)> select) {
    set_direction(Direction::horizontal);
    auto track = std::make_unique<Track>(std::move(select));
    track_ = track.get();
    add_child(std::move(track));
    setBlocks({}, true);
  }

  void onEmptySlotMenu(std::function<void(vellum::view::Point)> open) {
    track_->openEmptyMenu = [this, open = std::move(open)](vellum::view::Point point) {
      const auto area = bounds();
      open({area.x + point.x - scroll_x(), area.y + point.y});
    };
  }

  void setBlocks(std::vector<Tile> blocks, bool canAppend) {
    if (track_->setBlocks(std::move(blocks), canAppend)) invalidate_layout();
  }

  void setDesignScale(float scale) {
    if (scale_ == scale) return;
    scale_ = scale;
    invalidate_layout();
  }

  void reveal(std::size_t index) {
    reveal_ = index;
    invalidate_layout();
  }

  bool owns_child_layout() const override { return true; }

  void layout_children() override {
    const auto area = local_bounds();
    const float extent = track_->designWidth() * scale_;
    track_->setScale(scale_);
    track_->set_bounds({0, 0, extent, area.height});
    track_->layout_children_if_needed();
    set_content_size({extent, area.height});
    if (!reveal_) return;
    const float left = Track::pitch * *reveal_ * scale_;
    const float right = left + Track::tile * scale_;
    const float current = scroll_x();
    const float next = std::clamp(current, right - area.width, left);
    scroll_by(next - current, 0, false);
    reveal_.reset();
  }

  void paint(vellum::canvas::Canvas& canvas) override {
    const auto area = local_bounds();
    const float fade = 32 * scale_;
    const float remaining = content_size().width - area.width - scroll_x();
    paintFade(canvas, area.width - fade, area.width, area.height,
              std::clamp(remaining / fade, 0.0f, 1.0f), false);
    paintFade(canvas, 0, fade, area.height,
              std::clamp(scroll_x() / fade, 0.0f, 1.0f), true);
  }

private:
  static void paintFade(vellum::canvas::Canvas& canvas, float start, float end,
                        float height, float alpha, bool reverse) {
    if (alpha <= 0) return;
    using vellum::canvas::Color;
    const auto clear = Color::rgba(0, 0, 0, 0);
    const auto dark = Color::rgba(0, 0, 0, alpha);
    const Color colors[] = {reverse ? dark : clear, reverse ? clear : dark};
    constexpr float stops[] = {0, 1};
    canvas.save();
    canvas.set_fill_gradient_linear(start, 0, end, 0, colors, stops, 2);
    canvas.fill_rect(start, 0, end - start, height);
    canvas.restore();
  }

  class Slot final : public vellum::view::TextButton {
  public:
    using TextButton::TextButton;

    void paint(vellum::canvas::Canvas& canvas) override {
      if (!has_focus()) return;
      const auto area = local_bounds();
      canvas.set_stroke_color(vellum::canvas::Color::rgba(1, 1, 1, 1));
      canvas.set_line_width(2);
      canvas.stroke_rounded_rect(2, 2, area.width - 4, area.height - 4, 14);
    }
  };

  class Track final : public vellum::view::View {
  public:
    static constexpr float tile = 224;
    static constexpr float pitch = 248;

    explicit Track(std::function<void(std::size_t)> select) : select_(std::move(select)) {}
    std::function<void(vellum::view::Point)> openEmptyMenu;

    float designWidth() const { return (slots_.size() - 1) * pitch + tile; }

    bool setBlocks(std::vector<Tile> blocks, bool canAppend) {
      if (!slots_.empty() && blocks_ == blocks && canAppend_ == canAppend) return false;
      canAppend_ = canAppend;
      blocks_ = std::move(blocks);
      // Keep open insertion slots visible on an empty chain and one at the
      // end of a populated chain.
      const auto count = std::max<std::size_t>(4, blocks_.size() + (canAppend ? 1 : 0));
      while (slots_.size() > count) {
        remove_child(slots_.back());
        slots_.pop_back();
      }
      while (slots_.size() < count) {
        const auto index = slots_.size();
        auto slot = std::make_unique<Slot>();
        slot->on_click = [this, index] { select_(index); };
        slot->on_context_menu = [this, index](vellum::view::Point point) {
          if (index >= blocks_.size() && canAppend_ && openEmptyMenu)
            openEmptyMenu({index * pitch * scale_ + point.x, 2 * scale_ + point.y});
        };
        slots_.push_back(slot.get());
        add_child(std::move(slot));
      }
      for (std::size_t i = 0; i < slots_.size(); ++i)
        slots_[i]->set_label(i < blocks_.size() ? blocks_[i].title + " block " + std::to_string(i + 1) : "Add tone");
      request_repaint();
      return true;
    }

    void setScale(float scale) {
      if (scale_ == scale) return;
      scale_ = scale;
      invalidate_layout();
    }

    bool owns_child_layout() const override { return true; }

    void layout_children() override {
      for (std::size_t i = 0; i < slots_.size(); ++i)
        slots_[i]->set_bounds({pitch * i * scale_, 2 * scale_, tile * scale_, tile * scale_});
    }

    void paint(vellum::canvas::Canvas& canvas) override {
      using vellum::canvas::Color;
      constexpr float center = 114;
      constexpr float radius = 20;
      const auto body = Color::rgba(28 / 255.f, 28 / 255.f, 30 / 255.f, 1);
      const auto white = Color::rgba(1, 1, 1, 1);
      canvas.save();
      canvas.scale(scale_, scale_);
      canvas.set_line_width(2);
      for (std::size_t i = 0; i < slots_.size(); ++i) {
        const float x = pitch * i;
        canvas.set_fill_color(body);
        canvas.fill_rounded_rect(x, 2, tile, tile, 16);
        canvas.set_stroke_color(Color::rgba(102 / 255.f, 102 / 255.f, 106 / 255.f, 1));
        constexpr float dash[] = {6, 6};
        canvas.set_line_dash(dash, 2, 0);
        canvas.stroke_rounded_rect(x + 1, 3, tile - 2, tile - 2, 16);
      }
      canvas.set_line_dash(nullptr, 0, 0);
      canvas.set_stroke_color(white);
      canvas.stroke_line(tile / 2, center, designWidth() - tile / 2, center);
      canvas.set_text_align(vellum::canvas::TextAlign::center);
      canvas.set_font("sans-serif", 14);
      for (std::size_t i = 0; i < slots_.size(); ++i) {
        const float x = pitch * i + tile / 2;
        if (i < blocks_.size() && blocks_[i].artwork) {
          canvas.save();
          canvas.translate(pitch * i, 2);
          canvas.clip_path_svg("M16 0H208Q224 0 224 16V208Q224 224 208 224H16Q0 224 0 208V16Q0 0 16 0Z");
          const bool painted = blocks_[i].artwork->drawSquare(canvas, 0, 0, tile);
          canvas.restore();
          if (painted) continue;
        }
        canvas.set_fill_color(body);
        canvas.fill_circle(x, center, radius);
        canvas.stroke_circle(x, center, radius);
        if (i < blocks_.size()) {
          canvas.save();
          canvas.clip_rect(x - tile / 2 + 12, center + 30, tile - 24, 24);
          canvas.set_fill_color(white);
          canvas.fill_text(blocks_[i].title, x, center + 48);
          canvas.restore();
        } else {
          canvas.stroke_line(x - 9, center, x + 9, center);
          canvas.stroke_line(x, center - 9, x, center + 9);
        }
      }
      canvas.restore();
    }

  private:
    std::function<void(std::size_t)> select_;
    std::vector<Tile> blocks_;
    std::vector<Slot*> slots_;
    bool canAppend_ = true;
    float scale_ = 1;
  };

  Track* track_;
  float scale_ = 1;
  std::optional<std::size_t> reveal_;
};

}  // namespace t3k
