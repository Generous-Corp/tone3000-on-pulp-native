#pragma once

#include "vendor/qrcodegen/qrcodegen.hpp"

#include <vellum/view/view.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>

namespace t3k {

class SignInQr final : public vellum::view::View {
public:
  SignInQr() {
    flex().preferred_width = 160;
    flex().preferred_height = 160;
    set_access_role(View::AccessRole::image);
    set_access_label("Scan to open TONE3000 sign-in");
  }

  void setUrl(const std::string& url) {
    if (url_ == url) return;
    url_ = url;
    qr_.reset();
    if (!url.empty())
      qr_.emplace(qrcodegen::QrCode::encodeText(url.c_str(), qrcodegen::QrCode::Ecc::MEDIUM));
    set_visible(qr_.has_value());
    request_repaint();
  }

  void paint(vellum::canvas::Canvas& canvas) override {
    if (!qr_) return;
    using vellum::canvas::Color;
    constexpr int quietZone = 4;
    const auto bounds = local_bounds();
    const float size = std::min(bounds.width, bounds.height);
    const float module = std::floor(size / (qr_->getSize() + 2 * quietZone));
    if (module < 1) return;
    const float start = (size - module * qr_->getSize()) / 2;
    canvas.set_fill_color(Color::rgba(1, 1, 1, 1));
    canvas.fill_rect(0, 0, size, size);
    canvas.set_fill_color(Color::rgba(0, 0, 0, 1));
    for (int y = 0; y < qr_->getSize(); ++y) {
      for (int x = 0; x < qr_->getSize(); ++x) {
        if (qr_->getModule(x, y))
          canvas.fill_rect(start + x * module, start + y * module, module, module);
      }
    }
  }

private:
  std::optional<qrcodegen::QrCode> qr_;
  std::string url_;
};

}  // namespace t3k
