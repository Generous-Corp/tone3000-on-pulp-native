#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>

#if defined(__APPLE__)
#include <cerrno>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <string_view>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace t3k {

enum class A2GpuLeaseReason : std::uint8_t { acquired, capacity_full, unavailable };

/// Per-user admission shared by all formats and hosts. One lease per prepared
/// A2 stream. Acquire off the audio thread and keep it until the node stops.
/// Never unlink slot files. The kernel releases the lock on last close, even
/// when a host exits without running destructors.
/// A sandbox that hides or redirects the user's Application Support directory
/// cannot participate in this pool. Report unavailable and keep that stream
/// on CPU, even if the host has its own writable container or cache.
class A2GpuLease final {
public:
  static constexpr std::size_t capacity = 4;
  A2GpuLease() noexcept = default;
  A2GpuLease(const A2GpuLease&) = delete;
  A2GpuLease& operator=(const A2GpuLease&) = delete;
  A2GpuLease(A2GpuLease&& other) noexcept
      : fd_(std::exchange(other.fd_, -1)),
        reason_(std::exchange(other.reason_, A2GpuLeaseReason::unavailable)) {}
  A2GpuLease& operator=(A2GpuLease&& other) noexcept {
    if (this != &other) {
      A2GpuLease previous(std::move(*this));
      fd_ = std::exchange(other.fd_, -1);
      reason_ = std::exchange(other.reason_, A2GpuLeaseReason::unavailable);
    }
    return *this;
  }
  ~A2GpuLease() {
#if defined(__APPLE__)
    if (fd_ >= 0) ::close(fd_);
#endif
  }

  explicit operator bool() const noexcept { return fd_ >= 0; }
  A2GpuLeaseReason reason() const noexcept { return reason_; }

  static A2GpuLease acquire() noexcept {
#if defined(__APPLE__)
    char buffer[16384];
    const auto home = accountHome(buffer);
    return home ? acquireInHome(home) : A2GpuLease{};
#else
    return {};
#endif
  }

private:
  int fd_ = -1;
  A2GpuLeaseReason reason_ = A2GpuLeaseReason::unavailable;

#if defined(__APPLE__)
  friend struct A2GpuLeaseTestAccess;
  A2GpuLease(int fd, A2GpuLeaseReason reason) noexcept : fd_(fd), reason_(reason) {}

  struct Directory {
    int fd;
    Directory(int parent, const char* name) noexcept
        : fd(::openat(parent, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW_ANY)) {}
    Directory(const Directory&) = delete;
    Directory& operator=(const Directory&) = delete;
    ~Directory() { if (fd >= 0) ::close(fd); }
    explicit operator bool() const noexcept {
      struct stat info {};
      return fd >= 0 && ::fstat(fd, &info) == 0 && S_ISDIR(info.st_mode) &&
          info.st_uid == ::getuid() && info.st_nlink > 0 &&
          (info.st_mode & (S_IWGRP | S_IWOTH)) == 0;
    }
  };

  // No pool may be derived from a host's HOME or temporary directory.
  static const char* accountHome(char (&buffer)[16384]) noexcept {
    const auto uid = ::getuid();
    if (uid != ::geteuid()) return nullptr;
    struct passwd account {};
    struct passwd* result = nullptr;
    if (::getpwuid_r(uid, &account, buffer, sizeof(buffer), &result) != 0 ||
        !result || result->pw_uid != uid) return nullptr;
    return result->pw_dir;
  }

  static A2GpuLease acquireInHome(const char* home) noexcept {
    const std::string_view path(home);
    if (!path.starts_with('/') || path.ends_with('/') || path.find("/Containers/") != path.npos ||
        path.find("/Group Containers/") != path.npos) return {};
    const Directory user(AT_FDCWD, home);
    if (!user) return {};
    const Directory library(user.fd, "Library");
    if (!library) return {};
    const Directory support(library.fd, "Application Support");
    if (!support) return {};
    // Refuse path redirection. Hosts must contend on the same files.
    char actual[PATH_MAX];
    if (::fcntl(support.fd, F_GETPATH, actual) != 0) return {};
    std::string_view resolved(actual);
    if (!resolved.starts_with(path) || resolved.substr(path.size()) != "/Library/Application Support")
      return {};

    constexpr const char* slots[] = {
        ".pulp-a2-gpu-lease-0.lock", ".pulp-a2-gpu-lease-1.lock",
        ".pulp-a2-gpu-lease-2.lock", ".pulp-a2-gpu-lease-3.lock"};
    static_assert(sizeof(slots) / sizeof(*slots) == capacity);
    for (const auto* name : slots) {
      const auto fd = ::openat(support.fd, name,
          O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
      if (fd < 0) return {};
      A2GpuLease lease(fd, A2GpuLeaseReason::acquired);
      struct stat initial {}, current {};
      if (::fstat(fd, &initial) != 0 || !S_ISREG(initial.st_mode) ||
          initial.st_uid != ::getuid() || initial.st_nlink != 1 ||
          (initial.st_mode & (S_IWGRP | S_IWOTH)) != 0) return {};
      if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        if (errno == EWOULDBLOCK || errno == EAGAIN) continue;
        return {};
      }
      if (::fstatat(support.fd, name, &current, AT_SYMLINK_NOFOLLOW) != 0 ||
          initial.st_dev != current.st_dev || initial.st_ino != current.st_ino ||
          initial.st_mode != current.st_mode || current.st_nlink != 1) return {};
      return lease;
    }
    return {-1, A2GpuLeaseReason::capacity_full};
  }
#endif
};

} // namespace t3k
