#pragma once

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace t3k {

class PresetFolder {
public:
  explicit PresetFolder(std::filesystem::path directory) : directory_(std::move(directory)) {
    refresh();
  }

  void select(const std::filesystem::path& file) {
    current_ = file.lexically_normal();
    directory_ = file.has_parent_path() ? file.parent_path() : std::filesystem::path(".");
    refresh();
  }

  void clearSelection() { current_.clear(); }

  void refresh() {
    presets_.clear();
    if (directory_.empty()) return;
    std::error_code error;
    for (std::filesystem::directory_iterator it(directory_, error), end; !error && it != end;
         it.increment(error)) {
      std::error_code entryError;
      const auto& path = it->path();
      if (path.extension() == ".tonepreset" && it->is_regular_file(entryError))
        presets_.push_back(path.lexically_normal());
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
  const auto& directory() const { return directory_; }
  const auto& selected() const { return current_; }

private:
  std::filesystem::path directory_;
  std::filesystem::path current_;
  std::vector<std::filesystem::path> presets_;
};

}  // namespace t3k
