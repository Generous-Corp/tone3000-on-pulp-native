#pragma once

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace t3k {

class PresetFolder {
public:
  void select(const std::filesystem::path& file) {
    current_ = file;
    refresh();
  }

  void refresh() {
    presets_.clear();
    if (current_.empty()) return;
    std::error_code error;
    const auto folder = current_.has_parent_path() ? current_.parent_path() : std::filesystem::path(".");
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end;
         it.increment(error)) {
      std::error_code entryError;
      const auto& path = it->path();
      if (path.extension() == ".tonepreset" && it->is_regular_file(entryError))
        presets_.push_back(current_.has_parent_path() ? path : path.filename());
    }
    std::sort(presets_.begin(), presets_.end());
  }

  std::optional<std::filesystem::path> step(int direction) const {
    if (presets_.empty()) return {};
    const auto it = std::find(presets_.begin(), presets_.end(), current_);
    if (it == presets_.end()) return direction > 0 ? presets_.front() : presets_.back();
    if (direction > 0) return std::next(it) == presets_.end() ? presets_.front() : *std::next(it);
    return it == presets_.begin() ? presets_.back() : *std::prev(it);
  }

  static std::string name(const std::filesystem::path& file) {
    const auto utf8 = file.stem().u8string();
    return {reinterpret_cast<const char*>(utf8.data()), utf8.size()};
  }

  const auto& files() const { return presets_; }
  const auto& selected() const { return current_; }

private:
  std::filesystem::path current_;
  std::vector<std::filesystem::path> presets_;
};

}  // namespace t3k
