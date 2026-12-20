#pragma once

#include <vellum/view/ui_components.hpp>

namespace t3k {

class FixedRowScroll final : public vellum::view::ScrollView {
public:
  explicit FixedRowScroll(float gap = 16) {
    auto content = std::make_unique<vellum::view::View>();
    content->flex().gap = gap;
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

}  // namespace t3k
