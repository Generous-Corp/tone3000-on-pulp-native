#pragma once

#include "CatalogArtwork.hpp"
#include "ChainLane.hpp"

#include <vellum/view/buttons.hpp>
#include <vellum/view/ui_components.hpp>

#include <algorithm>
#include <array>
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
  static constexpr float stereoHeight = 344;

  struct Tile {
    std::string title;
    std::shared_ptr<CatalogArtwork> artwork;
    ChainLane lane = ChainLane::left;
    bool operator==(const Tile&) const = default;
  };

  explicit ChainGallery(std::function<void(std::size_t)> select) {
    set_direction(Direction::horizontal);
    auto track = std::make_unique<Track>(std::move(select));
    track_ = track.get();
    add_child(std::move(track));
    setBlocks({}, true);
  }

  void onCreateMerge(std::function<void(std::size_t)> create) { track_->createMerge = std::move(create); }

  void onRemoveMerge(std::function<void()> remove) { track_->removeMerge = std::move(remove); }

  void onEmptySlotMenu(std::function<void(vellum::view::Point)> open) {
    track_->openEmptyMenu = [this, open = std::move(open)](vellum::view::Point point) {
      const auto area = bounds();
      open({area.x + point.x - scroll_x(), area.y + point.y});
    };
  }

  void setBlocks(std::vector<Tile> blocks, bool canAppend, ChainRouting routing = {}) {
    if (track_->setBlocks(std::move(blocks), canAppend, routing)) invalidate_layout();
  }

  float designHeight() const { return track_->designHeight(); }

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
    const auto slot = track_->slotBounds(*reveal_);
    const float left = slot.x * scale_;
    const float right = left + slot.width * scale_;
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

    explicit Track(std::function<void(std::size_t)> select) : select_(std::move(select)) {
      auto junction = std::make_unique<Slot>();
      junction->set_label("Remove merge");
      junction->set_visible(false);
      junction->on_click = [this] { if (removeMerge) removeMerge(); };
      mergeJunction_ = junction.get();
      add_child(std::move(junction));
    }
    std::function<void(vellum::view::Point)> openEmptyMenu;
    std::function<void()> removeMerge;
    std::function<void(std::size_t)> createMerge;

    float designWidth() const { return designWidth_; }
    float designHeight() const { return routing_.branched ? stereoHeight : height; }

    vellum::view::Rect slotBounds(std::size_t index) const {
      return positions_.empty() ? vellum::view::Rect{} : positions_[std::min(index, positions_.size() - 1)];
    }

    bool setBlocks(std::vector<Tile> blocks, bool canAppend, ChainRouting routing) {
      if (!slots_.empty() && blocks_ == blocks && canAppend_ == canAppend && routing_ == routing) return false;
      canAppend_ = canAppend;
      routing_ = routing;
      mergeJunction_->set_visible(routing_.merged);
      blocks_ = std::move(blocks);
      // Keep open insertion slots visible on an empty chain and one at the
      // end of a populated chain.
      const auto populated = blocks_.size() + (canAppend ? 1 : 0);
      const auto count = routing_.branched ? populated : std::max<std::size_t>(4, populated);
      updatePositions(count);
      while (slots_.size() > count) {
        remove_child(slots_.back());
        slots_.pop_back();
        remove_child(mergeActions_.back());
        mergeActions_.pop_back();
      }
      while (slots_.size() < count) {
        const auto index = slots_.size();
        auto slot = std::make_unique<Slot>();
        slot->on_click = [this, index] { select_(index); };
        slot->on_context_menu = [this, index](vellum::view::Point point) {
          if (index >= blocks_.size() && canAppend_ && openEmptyMenu)
            openEmptyMenu({positions_[index].x * scale_ + point.x,
                           positions_[index].y * scale_ + point.y});
        };
        slots_.push_back(slot.get());
        add_child(std::move(slot));
        auto merge = std::make_unique<Slot>();
        merge->on_click = [this, index] { if (createMerge) createMerge(index); };
        mergeActions_.push_back(merge.get());
        add_child(std::move(merge));
      }
      for (std::size_t i = 0; i < slots_.size(); ++i) {
        const auto label = i < blocks_.size() ? blocks_[i].title + " block " + std::to_string(i + 1) : "Add tone";
        slots_[i]->set_label(label);
        const bool canMerge = routing_.branched && !routing_.merged && i < blocks_.size() &&
            (blocks_[i].lane == ChainLane::left || blocks_[i].lane == ChainLane::right);
        mergeActions_[i]->set_visible(canMerge);
        if (canMerge) mergeActions_[i]->set_label("Merge after " + label);
      }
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
      for (std::size_t i = 0; i < slots_.size(); ++i) {
        const auto box = positions_[i];
        slots_[i]->set_bounds({box.x * scale_, box.y * scale_, box.width * scale_, box.height * scale_});
        if (mergeActions_[i]->visible())
          mergeActions_[i]->set_bounds({(box.x + box.width) * scale_, box.y * scale_,
                                        stereoGap * scale_, box.height * scale_});
      }
      if (routing_.merged)
        mergeJunction_->set_bounds({stereoEnd_ * scale_, (stereoHeight / 2 - stereoGap) * scale_,
                                    2 * stereoGap * scale_, 2 * stereoGap * scale_});
    }

    void paint(vellum::canvas::Canvas& canvas) override {
      using vellum::canvas::Color;
      if (routing_.branched) {
        paintRouted(canvas);
        return;
      }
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
    static constexpr float stereoTile = 160;
    static constexpr float stereoGap = 24;
    static constexpr float stereoPitch = stereoTile + stereoGap;

    void updatePositions(std::size_t count) {
      positions_.resize(count);
      if (!routing_.branched) {
        designWidth_ = (count - 1) * pitch + tile;
        for (std::size_t i = 0; i < count; ++i)
          positions_[i] = {pitch * i, 2, tile, tile};
        return;
      }
      std::array<std::size_t, 4> lengths{};
      for (std::size_t i = 0; i < count; ++i) {
        const auto lane = i < blocks_.size() ? blocks_[i].lane : routing_.appendLane();
        ++lengths[static_cast<std::size_t>(lane)];
      }
      const auto laneWidth = [&](ChainLane lane) {
        return stereoPitch * std::max<std::size_t>(1, lengths[static_cast<std::size_t>(lane)]) - stereoGap;
      };
      const float branchLeft = laneWidth(ChainLane::head);
      stereoStart_ = branchLeft + 2 * stereoGap;
      stereoEnd_ = stereoStart_ + std::max(laneWidth(ChainLane::left), laneWidth(ChainLane::right));
      const float tailStart = stereoEnd_ + 2 * stereoGap;
      designWidth_ = routing_.merged ? tailStart + laneWidth(ChainLane::tail) : stereoEnd_ + stereoGap;
      const float middle = stereoPitch / 2;
      const std::array x{stereoStart_, 0.0f, stereoStart_, tailStart};
      const std::array y{0.0f, middle, stereoPitch, middle};
      lengths.fill(0);
      for (std::size_t i = 0; i < count; ++i) {
        const auto lane = i < blocks_.size() ? blocks_[i].lane : routing_.appendLane();
        const auto row = static_cast<std::size_t>(lane);
        positions_[i] = {x[row] + stereoPitch * lengths[row]++, y[row], stereoTile, stereoTile};
      }
    }

    void paintRouted(vellum::canvas::Canvas& canvas) {
      using vellum::canvas::Color;
      const auto rail = Color::rgba(1, 1, 1, 1);
      const auto tileColor = Color::rgba(28 / 255.f, 28 / 255.f, 30 / 255.f, 1);
      const float mid = stereoHeight / 2;
      const float top = stereoTile / 2;
      const float bottom = stereoHeight - top;
      const float split = stereoStart_ - stereoGap;
      const float join = stereoEnd_ + stereoGap;
      canvas.save();
      canvas.scale(scale_, scale_);
      canvas.set_line_width(2);
      canvas.set_stroke_color(rail);
      canvas.stroke_line(0, mid, split, mid);
      canvas.stroke_line(split, top, split, bottom);
      for (const float y : {top, bottom})
        canvas.stroke_line(split, y, routing_.merged ? join : stereoEnd_, y);
      if (routing_.merged) {
        canvas.stroke_line(join, top, join, bottom);
        canvas.stroke_line(join, mid, designWidth_, mid);
        canvas.set_fill_color(rail);
        canvas.fill_circle(join, mid, 6);
      }
      canvas.set_text_align(vellum::canvas::TextAlign::center);
      canvas.set_font("sans-serif", 12);
      for (std::size_t i = 0; i < positions_.size(); ++i) {
        const auto box = positions_[i];
        canvas.save();
        canvas.translate(box.x, box.y);
        canvas.set_fill_color(tileColor);
        canvas.fill_rounded_rect(0, 0, stereoTile, stereoTile, 16);
        const auto* block = i < blocks_.size() ? &blocks_[i] : nullptr;
        if (block && block->artwork) {
          canvas.save();
          canvas.clip_path_svg("M16 0H144Q160 0 160 16V144Q160 160 144 160H16Q0 160 0 144V16Q0 0 16 0Z");
          const bool painted = block->artwork->drawSquare(canvas, 0, 0, stereoTile);
          canvas.restore();
          if (painted) { canvas.restore(); continue; }
        }
        const float center = stereoTile / 2;
        canvas.stroke_circle(center, center, 14);
        if (block) {
          canvas.clip_rect(6, center + 17, stereoTile - 12, 20);
          canvas.set_fill_color(rail);
          canvas.fill_text(block->title, center, center + 30);
        } else {
          constexpr float dash[] = {6, 6};
          canvas.set_stroke_color(Color::rgba(102 / 255.f, 102 / 255.f, 106 / 255.f, 1));
          canvas.set_line_dash(dash, 2, 0);
          canvas.stroke_rounded_rect(1, 1, stereoTile - 2, stereoTile - 2, 16);
          canvas.set_line_dash(nullptr, 0, 0);
          canvas.set_stroke_color(rail);
          canvas.stroke_line(0, center, center - 14, center);
          canvas.stroke_line(center + 14, center, stereoTile, center);
          canvas.stroke_line(center - 6, center, center + 6, center);
          canvas.stroke_line(center, center - 6, center, center + 6);
        }
        canvas.restore();
      }
      for (std::size_t i = 0; i < positions_.size(); ++i) {
        if (!mergeActions_[i]->visible()) continue;
        const auto box = positions_[i];
        canvas.set_fill_color(rail);
        canvas.fill_circle(box.x + box.width + stereoGap / 2, box.y + box.height / 2, 4);
      }
      canvas.restore();
    }

    std::function<void(std::size_t)> select_;
    std::vector<Tile> blocks_;
    std::vector<vellum::view::Rect> positions_;
    ChainRouting routing_;
    float designWidth_ = 0;
    float stereoStart_ = 0;
    float stereoEnd_ = 0;
    std::vector<Slot*> slots_;
    std::vector<Slot*> mergeActions_;
    Slot* mergeJunction_ = nullptr;
    bool canAppend_ = true;
    float scale_ = 1;
  };

  Track* track_;
  float scale_ = 1;
  std::optional<std::size_t> reveal_;
};

}  // namespace t3k
