#pragma once

#include <cstddef>
#include <string>
#include <vector>

#if defined(T3K_TEST_A2_PREVIEW_AUDIT) && T3K_TEST_A2_PREVIEW_AUDIT
#include <atomic>
#endif

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && TARGET_OS_OSX
#include <array>
#include <cerrno>
#include <cstdint>
#include <dlfcn.h>
#include <fcntl.h>
#include <initializer_list>
#include <limits.h>
#include <libproc.h>
#include <new>
#include <optional>
#include <string_view>
#include <sys/attr.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <utility>
#endif

namespace t3k {

#if defined(T3K_TEST_A2_PREVIEW_AUDIT) && T3K_TEST_A2_PREVIEW_AUDIT
namespace a2_preview_test_audit {
inline thread_local bool audioCallback = false;
inline std::atomic<unsigned> recordReads{0};
inline std::atomic<unsigned> audioRecordReads{0};
}
#endif

enum class A2CalibrationKind { Lite, Full };
enum class A2CalibrationResourceStatus { Loaded, Absent, Unreadable };

struct A2CalibrationResource {
  A2CalibrationResourceStatus status = A2CalibrationResourceStatus::Unreadable;
  std::vector<std::byte> bytes;
  std::string recordId{};
};

#if defined(__APPLE__) && TARGET_OS_OSX
namespace a2_calibration_detail {

using Status = A2CalibrationResourceStatus;
inline constexpr std::size_t maxBytes = 64 * 1024 * 1024;
inline constexpr char executableName[] = "TONE3000 Native Preview";
inline constexpr std::array bundleExtensions{".app", ".component", ".clap", ".vst3", ".aaxplugin"};
using HostText = std::array<char, 64>;

// Writable, local storage gives dladdr an address in this image even when
// another copy of TONE3000 is loaded in the process.
static unsigned char imageMarker;

inline std::string_view sysctlText(const char* key, HostText& storage) noexcept {
  auto size = storage.size();
  if (::sysctlbyname(key, storage.data(), &size, nullptr, 0) != 0 ||
      size < 2 || size > storage.size()) return {};
  const std::string_view value(storage.data(), size);
  return value.find('\0') == size - 1 ? value.substr(0, size - 1) : std::string_view{};
}

inline bool digit(char c) { return c >= '0' && c <= '9'; }
inline bool upper(char c) { return c >= 'A' && c <= 'Z'; }
inline bool lower(char c) { return c >= 'a' && c <= 'z'; }

template <typename Predicate>
bool consume(std::string_view& text, Predicate predicate) {
  const auto size = text.size();
  while (!text.empty() && predicate(text.front())) text.remove_prefix(1);
  return text.size() != size;
}

inline bool validModel(std::string_view model) {
  if (model.size() >= HostText{}.size() ||
      !consume(model, [](char c) { return upper(c) || lower(c); }) ||
      !consume(model, digit) || !model.starts_with(',')) return false;
  model.remove_prefix(1);
  return consume(model, digit) && model.empty();
}

inline bool validBuild(std::string_view build) {
  if (build.size() >= HostText{}.size() || !consume(build, digit) ||
      build.empty() || !upper(build.front())) return false;
  build.remove_prefix(1);
  return consume(build, digit) && (build.empty() || (build.size() == 1 && lower(build.front())));
}

class Fd {
public:
  explicit Fd(int fd = -1) noexcept : fd_(fd) {}
  ~Fd() { if (fd_ >= 0) ::close(fd_); }
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  Fd(Fd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  Fd& operator=(Fd&& other) noexcept {
    std::swap(fd_, other.fd_);
    return *this;
  }
  explicit operator bool() const noexcept { return fd_ >= 0; }
  int get() const noexcept { return fd_; }

private:
  int fd_;
};

inline constexpr int directoryFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
inline constexpr int fileFlags = O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC;

inline std::string_view bundlePath(std::string_view image) {
  constexpr std::string_view suffix = "/Contents/MacOS/TONE3000 Native Preview";
  if (image.size() >= PATH_MAX || !image.starts_with('/') || !image.ends_with(suffix) ||
      image.find('\0') != std::string_view::npos) return {};
  const auto path = image.substr(0, image.size() - suffix.size());
  const auto name = path.substr(path.rfind('/') + 1);
  for (const std::string_view ext : bundleExtensions)
    if (name.size() > ext.size() && name.ends_with(ext)) return path;
  return {};
}

inline Fd openBundle(std::string_view path) {
  Fd current(::open("/", directoryFlags));
  path.remove_prefix(1);
  // Refuse ambiguous paths and follow no symlink at any depth.
  while (current) {
    const auto end = path.find('/');
    const auto component = path.substr(0, end);
    if (component.empty() || component == "." || component == "..") return Fd{};
    current = Fd(::openat(current.get(), std::string(component).c_str(), directoryFlags));
    if (end == std::string_view::npos) break;
    path.remove_prefix(end + 1);
  }
  return current;
}

// macOS commonly resolves paths case-insensitively. Ask the opened vnode for
// its stored name so a different spelling cannot satisfy an exact key.
inline std::optional<bool> exactName(int fd, std::string_view expected) {
  struct NameBuffer {
    std::uint32_t size;
    attrreference_t name;
    char storage[PATH_MAX];
  } buffer{};
  struct attrlist attributes{};
  attributes.bitmapcount = ATTR_BIT_MAP_COUNT;
  attributes.commonattr = ATTR_CMN_NAME;
  if (::fgetattrlist(fd, &attributes, &buffer, sizeof(buffer), 0) != 0) return std::nullopt;
  const auto offset = buffer.name.attr_dataoffset;
  if (offset < static_cast<std::int32_t>(sizeof(attrreference_t))) return std::nullopt;
  const auto start = offsetof(NameBuffer, name) + static_cast<std::size_t>(offset);
  const auto length = buffer.name.attr_length;
  if (buffer.size > sizeof(buffer) || start >= buffer.size ||
      length == 0 || length > buffer.size - start) return std::nullopt;
  const std::string_view name(reinterpret_cast<const char*>(&buffer) + start, length);
  if (name.find('\0') != length - 1) return std::nullopt;
  return name.substr(0, length - 1) == expected;
}

inline bool sameObject(const struct stat& a, const struct stat& b) {
  return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_mode == b.st_mode;
}

inline bool sameFile(const struct stat& a, const struct stat& b) {
  return sameObject(a, b) && a.st_size == b.st_size && a.st_nlink == b.st_nlink &&
         a.st_mtimespec.tv_sec == b.st_mtimespec.tv_sec && a.st_mtimespec.tv_nsec == b.st_mtimespec.tv_nsec &&
         a.st_ctimespec.tv_sec == b.st_ctimespec.tv_sec && a.st_ctimespec.tv_nsec == b.st_ctimespec.tv_nsec;
}

struct ResourceDirectory {
  Fd fd{};
  Status status = Status::Unreadable;
  struct stat executable{};
};

inline ResourceDirectory openResourceDirectory(std::string_view path) {
  const auto bundle = openBundle(path);
  if (!bundle) return {};
  Fd contents(::openat(bundle.get(), "Contents", directoryFlags));
  if (!contents || exactName(contents.get(), "Contents") != true) return {};
  const Fd macOS(::openat(contents.get(), "MacOS", directoryFlags));
  if (!macOS || exactName(macOS.get(), "MacOS") != true) return {};

  struct stat executable{}, opened{};
  if (::fstatat(macOS.get(), executableName, &executable, AT_SYMLINK_NOFOLLOW) != 0 ||
      !S_ISREG(executable.st_mode)) return {};
  const Fd binary(::openat(macOS.get(), executableName, fileFlags));
  if (!binary || ::fstat(binary.get(), &opened) != 0 || !sameFile(executable, opened) ||
      exactName(binary.get(), executableName) != true) return {};

  for (const auto* name : {"Resources", "A2Calibration"}) {
    Fd next(::openat(contents.get(), name, directoryFlags));
    if (!next) return {Fd{}, errno == ENOENT ? Status::Absent : Status::Unreadable, executable};
    const auto match = exactName(next.get(), name);
    if (match != true) return {Fd{}, match.has_value() ? Status::Absent : Status::Unreadable, executable};
    contents = std::move(next);
  }
  return {std::move(contents), Status::Loaded, executable};
}

// The bundle may have been updated while this plug-in was still loaded.
// Bind the executable on disk to the file backing this image's Mach-O header.
// Only query this process and this address. A path or UUID alone can also
// describe a later installation of the same build.
struct ImageFile {
  std::uint32_t device;
  std::uint64_t inode;
};

inline std::optional<ImageFile> loadedImageFile(const void* header) noexcept {
  if (!header) return std::nullopt;
  const auto address = reinterpret_cast<std::uintptr_t>(header);
  proc_regionwithpathinfo region{};
  if (::proc_pidinfo(::getpid(), PROC_PIDREGIONPATHINFO, address, &region, sizeof(region)) !=
      static_cast<int>(sizeof(region))) return std::nullopt;
  const auto& mapping = region.prp_prinfo;
  const auto& file = region.prp_vip.vip_vi.vi_stat;
  if (address < mapping.pri_address || address - mapping.pri_address >= mapping.pri_size ||
      !S_ISREG(file.vst_mode) || !file.vst_ino) return std::nullopt;
  return ImageFile{file.vst_dev, file.vst_ino};
}

inline std::string recordId(std::string_view model, std::string_view build, A2CalibrationKind kind) {
  if (!validModel(model) || !validBuild(build)) return {};
  std::string name(model);
  name += '-';
  name += build;
  switch (kind) {
    case A2CalibrationKind::Lite: return name + "-lite.json";
    case A2CalibrationKind::Full: return name + "-full.json";
    default: return {};
  }
}

// Image and host identity come from the OS in production. Fixtures exercise
// this implementation with synthetic identities and temporary bundles.
static inline A2CalibrationResource loadForImage(std::string_view image, std::string_view model,
                                                 std::string_view build, A2CalibrationKind kind,
                                                 ImageFile mapped) noexcept {
  try {
    const auto path = bundlePath(image);
    if (path.empty()) return {};
    auto name = recordId(model, build, kind);
    if (name.empty()) return {};

    const auto directory = openResourceDirectory(path);
    if (directory.status == Status::Unreadable ||
        static_cast<std::uint32_t>(directory.executable.st_dev) != mapped.device ||
        directory.executable.st_ino != mapped.inode) return {};
    if (!directory.fd) return {directory.status, {}};
    const int parent = directory.fd.get();
    struct stat before{}, opened{}, after{};
    if (::fstatat(parent, name.c_str(), &before, AT_SYMLINK_NOFOLLOW) != 0)
      return {errno == ENOENT ? Status::Absent : Status::Unreadable, {}};
    if (!S_ISREG(before.st_mode)) return {};
    const Fd file(::openat(parent, name.c_str(), fileFlags));
    if (!file || ::fstat(file.get(), &opened) != 0 || !sameFile(before, opened)) return {};
    const auto match = exactName(file.get(), name);
    if (match != true) return {match.has_value() ? Status::Absent : Status::Unreadable, {}};
    if (opened.st_size <= 0 || static_cast<std::uintmax_t>(opened.st_size) > maxBytes) return {};

    std::vector<std::byte> bytes(static_cast<std::size_t>(opened.st_size));
    std::size_t count = 0;
    while (count < bytes.size()) {
      const auto got = ::read(file.get(), bytes.data() + count, bytes.size() - count);
      if (got < 0 && errno == EINTR) continue;
      if (got <= 0) return {};
      count += static_cast<std::size_t>(got);
    }
    std::byte extra;
    if (::read(file.get(), &extra, 1) != 0) return {};

    // Rewalk from the image path to catch replacement of the record or one
    // of the bundle directories while the old file descriptor stayed valid.
    const auto current = openResourceDirectory(path);
    struct stat initialDir{}, currentDir{}, entry{};
    if (!current.fd || !sameFile(directory.executable, current.executable) ||
        ::fstat(parent, &initialDir) != 0 || ::fstat(current.fd.get(), &currentDir) != 0 ||
        !sameObject(initialDir, currentDir) ||
        ::fstatat(current.fd.get(), name.c_str(), &entry, AT_SYMLINK_NOFOLLOW) != 0 ||
        ::fstat(file.get(), &after) != 0 || !sameFile(opened, entry) || !sameFile(opened, after) ||
        exactName(file.get(), name) != true) return {};
    return {Status::Loaded, std::move(bytes), std::move(name)};
  } catch (const std::bad_alloc&) {
    return {};
  }
}

} // namespace a2_calibration_detail
#endif

// The CPU-default editor only needs to know whether this build includes a
// matching approval. Do not open a record or start a device during that check.
static inline std::string currentA2RecordId(A2CalibrationKind kind) {
#if defined(__APPLE__) && TARGET_OS_OSX
  namespace detail = a2_calibration_detail;
  detail::HostText model{}, build{};
  return detail::recordId(detail::sysctlText("hw.model", model),
                          detail::sysctlText("kern.osversion", build), kind);
#else
  (void)kind;
  return {};
#endif
}

// Preparation-thread I/O. Absent means there is no exact resource at the
// canonical location. Unreadable also covers invalid identity and unsupported
// platforms. Only Loaded has bytes. The caller owns parsing and qualification.
static inline A2CalibrationResource loadA2CalibrationResource(A2CalibrationKind kind) noexcept {
#if defined(T3K_TEST_A2_PREVIEW_AUDIT) && T3K_TEST_A2_PREVIEW_AUDIT
  a2_preview_test_audit::recordReads.fetch_add(1, std::memory_order_relaxed);
  if (a2_preview_test_audit::audioCallback)
    a2_preview_test_audit::audioRecordReads.fetch_add(1, std::memory_order_relaxed);
#endif
#if defined(__APPLE__) && TARGET_OS_OSX
  namespace detail = a2_calibration_detail;
  Dl_info image{};
  if (::dladdr(&detail::imageMarker, &image) == 0 || !image.dli_fname) return {};
  const auto mapped = detail::loadedImageFile(image.dli_fbase);
  if (!mapped) return {};
  detail::HostText model{}, build{};
  return detail::loadForImage(image.dli_fname, detail::sysctlText("hw.model", model),
                              detail::sysctlText("kern.osversion", build), kind, *mapped);
#else
  (void)kind;
  return {};
#endif
}

} // namespace t3k
