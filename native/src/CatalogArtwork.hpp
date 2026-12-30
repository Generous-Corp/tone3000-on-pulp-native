#pragma once

#include "Catalog.hpp"

#include <pulp/runtime/crypto.hpp>
#include <vellum/canvas/canvas.hpp>

#include <span>

namespace t3k {

class CatalogArtwork {
public:
  explicit CatalogArtwork(const std::string& url, CatalogJobSubmit enqueue = nullptr,
                          decltype(&catalogTransfer) transfer = catalogTransfer) {
    if (!isArtworkUrl(url)) return;
    pending_ = std::make_shared<Image>();
    job_ = submitCatalogJob("TONE3000 cover art",
        [pending = pending_, url, transfer](auto& job) {
          try {
            auto response = transfer(job, url, {}, {}, 1024 * 1024, 4);
            if (!response.ok() || response.body.empty()) return;
            pending->key = pulp::runtime::sha256_hex(response.body);
            pending->bytes = std::move(response.body);
          } catch (...) {
            // A missing cover is harmless. Do not unwind through the host worker.
          }
        }, enqueue);
    if (!job_.valid()) pending_.reset();
  }

  explicit CatalogArtwork(std::span<const char> bytes) {
    if (bytes.empty() || bytes.size() > 1024 * 1024) return;
    image_.bytes.assign(bytes.data(), bytes.size());
    image_.key = pulp::runtime::sha256_hex(image_.bytes);
  }

  ~CatalogArtwork() { job_.cancel(); }

  bool update() {
    if (!pending_ || !job_.is_finished()) return false;
    image_ = std::move(*pending_);
    pending_.reset();
    return !image_.bytes.empty();
  }

  bool drawSquare(vellum::canvas::Canvas& canvas, float x, float y, float size) {
    if (image_.bytes.empty()) return false;
    const auto* data = reinterpret_cast<const uint8_t*>(image_.bytes.data());
    if (width_ == 0 && !canvas.measure_image_from_data(data, image_.bytes.size(), width_, height_))
      return false;
    if (width_ <= 0 || height_ <= 0 || width_ > 4096 || height_ > 4096) return false;
    const float source = std::min(width_, height_);
    return canvas.draw_image_from_keyed_data_rect(image_.key, data, image_.bytes.size(),
        (width_ - source) / 2, (height_ - source) / 2, source, source, x, y, size, size);
  }

private:
  struct Image {
    std::string bytes;
    std::string key;
  };

  pulp::runtime::BackgroundJobHandle job_;
  std::shared_ptr<Image> pending_;
  Image image_;
  float width_ = 0;
  float height_ = 0;
};

}  // namespace t3k
