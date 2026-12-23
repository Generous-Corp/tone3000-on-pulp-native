#pragma once

#include "FixedRowScroll.hpp"

#include <vellum/view/buttons.hpp>
#include <vellum/view/text_editor.hpp>
#include <vellum/view/widgets.hpp>

#include <algorithm>
#include <cctype>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace t3k {

class ModelPicker final : public vellum::view::View {
public:
  struct Option {
    int id;
    std::string title;
  };

  ModelPicker(std::function<void(int)> select, std::function<void()> dismiss)
      : select_(std::move(select)) {
    set_access_label("Models");
    set_background_color(vellum::canvas::Color::rgba(.22f, .22f, .23f, 1));
    set_border_radius(8);

    auto search = std::make_unique<SearchEditor>(*this);
    search->set_painter(std::make_shared<SearchPainter>());
    search->set_font_family("Arial");
    search->max_length = 256;
    search->set_access_label("Search captures");
    search->on_change = [this](const std::string&) { rebuild(); };
    search->on_return = [this](const std::string&) {
      auto& row = rowAt(highlighted_);
      if (row.on_click) row.on_click();
    };
    search->on_escape = std::move(dismiss);
    search_ = search.get();
    add_child(std::move(search));

    auto clear = std::make_unique<ClearButton>("Clear search");
    clear->on_click = [this] {
      search_->set_text("");
      search_->set_focus(true);
      search_->claim_input_focus();
      rebuild();
    };
    clear_ = clear.get();
    add_child(std::move(clear));

    auto list = std::make_unique<FixedRowScroll>(0);
    list_ = list.get();
    add_child(std::move(list));
    search_->set_visible(false);
    setStatus("Loading models…");
  }

  void setStatus(std::string text) {
    status_ = std::move(text);
    rebuild();
  }

  void setOptions(std::vector<Option> options, int selected) {
    options_ = std::move(options);
    selected_ = selected;
    search_->set_visible(options_.size() > 1);
    status_.clear();
    rebuild();
    if (search_->visible()) {
      search_->set_focus(true);
      search_->claim_input_focus();
    }
  }

  void releaseSearchFocus() {
    search_->release_input_focus();
    search_->set_focus(false);
  }

  float designHeight() const {
    return (search_->visible() ? searchArea : 0) + rowHeight *
        std::min<std::size_t>(5, list_->content().child_count());
  }

  void setDesignScale(float scale) {
    if (scale_ == scale) return;
    scale_ = scale;
    updateRows();
    invalidate_layout();
  }

  bool owns_child_layout() const override { return true; }

  void layout_children() override {
    const auto area = local_bounds();
    const float searchHeight = search_->visible() ? searchArea * scale_ : 0;
    if (search_->visible()) {
      search_->set_bounds({12 * scale_, 12 * scale_, area.width - 24 * scale_, 33 * scale_});
      search_->set_font_size(13 * scale_);
      search_->set_insets({.right = 32 * scale_, .left = 32 * scale_});
      clear_->set_bounds({area.width - 41 * scale_, 17 * scale_, 22 * scale_, 22 * scale_});
    }
    list_->set_bounds({0, searchHeight, area.width, area.height - searchHeight});
    list_->layout_children_if_needed();
    if (revealOnLayout_) {
      revealOnLayout_ = false;
      revealHighlight();
    }
  }

private:
  static constexpr float rowHeight = 42;
  static constexpr float searchArea = 45;

  class SearchEditor final : public vellum::view::TextEditor {
  public:
    explicit SearchEditor(ModelPicker& picker) : picker_(picker) {}

    bool on_key_event(const vellum::view::KeyEvent& event) override {
      using vellum::view::KeyCode;
      if (event.is_down && event.modifiers == 0 &&
          (event.key == KeyCode::up || event.key == KeyCode::down)) {
        picker_.moveHighlight(event.key == KeyCode::down ? 1 : -1);
        return true;
      }
      return TextEditor::on_key_event(event);
    }

  private:
    ModelPicker& picker_;
  };

  class SearchPainter final : public vellum::view::WidgetPainter {
  public:
    bool paint_text_field_background(vellum::canvas::Canvas& canvas,
                                      const vellum::view::TextFieldPaintState& state,
                                      View& source) override {
      using vellum::canvas::Color;
      const auto box = source.local_bounds();
      const float scale = box.height / 33;
      canvas.set_fill_color(Color::rgba(.16f, .16f, .17f, 1));
      canvas.fill_rounded_rect(0, 0, box.width, box.height, 9 * scale);
      canvas.set_stroke_color(Color::rgba(.60f, .60f, .63f, 1));
      canvas.set_line_width(scale);
      canvas.stroke_circle(17.5f * scale, 15.5f * scale, 4.5f * scale);
      canvas.stroke_line(21 * scale, 19 * scale, 24 * scale, 22 * scale);
      if (state.empty) {
        canvas.set_fill_color(Color::rgba(.60f, .60f, .63f, 1));
        canvas.set_font("Arial", 13 * scale);
        canvas.set_text_align(vellum::canvas::TextAlign::left);
        canvas.fill_text("Search", 32 * scale, 21 * scale);
      }
      return true;
    }

    bool paint_text_field_outline(vellum::canvas::Canvas& canvas,
                                   const vellum::view::TextFieldPaintState&,
                                   View& source) override {
      using vellum::canvas::Color;
      const auto box = source.local_bounds();
      const float scale = box.height / 33;
      canvas.set_stroke_color(Color::rgba(.28f, .28f, .30f, 1));
      canvas.set_line_width(scale);
      canvas.stroke_rounded_rect(.5f * scale, .5f * scale, box.width - scale,
                                 box.height - scale, 9 * scale);
      return true;
    }
  };

  class ClearButton final : public vellum::view::TextButton {
  public:
    using TextButton::TextButton;
    void paint(vellum::canvas::Canvas& canvas) override {
      using vellum::canvas::Color;
      const float scale = local_bounds().height / 22;
      canvas.set_stroke_color(Color::rgba(.60f, .60f, .63f, 1));
      canvas.set_line_width(scale);
      canvas.stroke_line(7 * scale, 7 * scale, 15 * scale, 15 * scale);
      canvas.stroke_line(15 * scale, 7 * scale, 7 * scale, 15 * scale);
    }
  };

  class Row final : public vellum::view::TextButton {
  public:
    Row(std::string title, bool selected, std::function<void()> click)
        : TextButton(std::move(title)), selected_(selected) {
      on_click = std::move(click);
    }

    void setHighlighted(bool highlighted) {
      highlighted_ = highlighted;
      request_repaint();
    }

    void paint(vellum::canvas::Canvas& canvas) override {
      using vellum::canvas::Color;
      const auto area = local_bounds();
      const float scale = area.height / rowHeight;
      const bool active = highlighted_ || is_hovered() || is_pressed() || has_focus();
      if (active) {
        canvas.set_fill_color(Color::rgba(.28f, .28f, .30f, 1));
        canvas.fill_rect(0, 0, area.width, area.height);
      }
      canvas.set_stroke_color(Color::rgba(.32f, .32f, .34f, 1));
      canvas.stroke_line(0, area.height - .5f, area.width, area.height - .5f);
      canvas.save();
      canvas.clip_rect(16 * scale, 0, area.width - 48 * scale, area.height);
      canvas.set_font("Arial", 14 * scale);
      canvas.set_text_align(vellum::canvas::TextAlign::left);
      const float brightness = on_click ? .98f : .64f;
      canvas.set_fill_color(Color::rgba(brightness, brightness, brightness, 1));
      canvas.fill_text(label(), 16 * scale, 26 * scale);
      canvas.restore();
      if (selected_) {
        canvas.set_stroke_color(Color::rgba(.98f, .98f, .98f, 1));
        canvas.set_line_width(scale);
        const float x = area.width - 25 * scale;
        canvas.stroke_line(x - 3 * scale, 21 * scale, x, 24 * scale);
        canvas.stroke_line(x, 24 * scale, x + 6 * scale, 17 * scale);
      }
    }

  private:
    bool selected_;
    bool highlighted_ = false;
  };

  static std::string lower(std::string value) {
    std::ranges::transform(value, value.begin(), [](unsigned char ch) { return std::tolower(ch); });
    return value;
  }

  void rebuild() {
    auto& content = list_->content();
    while (content.child_count()) content.remove_child(content.child_at(0));
    highlighted_ = 0;
    clear_->set_visible(search_->visible() && !search_->text().empty());
    auto query = lower(search_->text());
    const auto first = query.find_first_not_of(" \t\r\n");
    query = first == std::string::npos ? std::string{}
        : query.substr(first, query.find_last_not_of(" \t\r\n") - first + 1);
    for (const auto& option : options_) {
      if (!query.empty() && !lower(option.title).contains(query)) continue;
      const bool active = option.id == selected_;
      if (query.empty() && active) highlighted_ = content.child_count();
      content.add_child(std::make_unique<Row>(option.title, active, [this, id = option.id] {
        select_(id);
      }));
    }
    if (content.child_count()) {
      rowAt(highlighted_).setHighlighted(true);
    } else {
      content.add_child(std::make_unique<Row>(status_.empty() ? "No matches." : status_, false, nullptr));
    }
    updateRows();
    if (parent()) parent()->invalidate_layout();
  }

  Row& rowAt(std::size_t index) {
    return static_cast<Row&>(*list_->content().child_at(index));
  }

  void moveHighlight(int delta) {
    const auto count = list_->content().child_count();
    if (count < 2) return;
    const auto next = static_cast<std::size_t>(
        std::clamp(static_cast<int>(highlighted_) + delta, 0, static_cast<int>(count - 1)));
    if (next == highlighted_) return;
    rowAt(highlighted_).setHighlighted(false);
    highlighted_ = next;
    rowAt(highlighted_).setHighlighted(true);
    revealHighlight();
  }

  void revealHighlight() {
    const float offset = list_->scroll_y();
    const float viewport = list_->local_bounds().height;
    const float top = highlighted_ * rowHeight * scale_;
    const float bottom = top + rowHeight * scale_;
    const float next = std::min(top, std::max(offset, bottom - viewport));
    if (next != offset) list_->set_scroll(0, next);
  }

  void updateRows() {
    auto& content = list_->content();
    for (std::size_t i = 0; i < content.child_count(); ++i) {
      auto& flex = content.child_at(i)->flex();
      flex.preferred_height = rowHeight * scale_;
      flex.flex_shrink = 0;
    }
    list_->setRows(content.child_count(), rowHeight * scale_);
    revealOnLayout_ = true;
  }

  std::function<void(int)> select_;
  std::vector<Option> options_;
  std::string status_;
  vellum::view::TextEditor* search_ = nullptr;
  FixedRowScroll* list_ = nullptr;
  ClearButton* clear_ = nullptr;
  float scale_ = 1;
  int selected_ = 0;
  std::size_t highlighted_ = 0;
  bool revealOnLayout_ = false;
};

} // namespace t3k
