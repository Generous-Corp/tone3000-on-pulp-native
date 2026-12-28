#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#include <unistd.h>
#if TARGET_OS_OSX
#include <cerrno>
#include <fcntl.h>
#include <libproc.h>
#include <limits.h>
#include <pwd.h>
#include <string_view>
#include <sys/stat.h>
#endif
#endif

namespace t3k {

enum class A2GpuLeaseReason : std::uint8_t { acquired, capacity_full, unavailable, other_process };

/// One host process per account, at most four independent GPU A2 nodes in it.
/// Acquire and destroy on the control thread only. Keep each lease until the
/// corresponding node has stopped. A failed acquisition always means CPU.
class A2GpuLease final {
public:
  static constexpr std::size_t capacity = 4;
  A2GpuLease() noexcept = default;
  A2GpuLease(const A2GpuLease&) = delete;
  A2GpuLease& operator=(const A2GpuLease&) = delete;
  A2GpuLease(A2GpuLease&& other) noexcept
      : fds_(std::exchange(other.fds_, {-1, -1})), process_(other.process_),
        reason_(std::exchange(other.reason_, A2GpuLeaseReason::unavailable)) {}
  A2GpuLease& operator=(A2GpuLease&& other) noexcept {
    if (this != &other) {
      A2GpuLease previous(std::move(*this));
      fds_ = std::exchange(other.fds_, {-1, -1});
      process_ = other.process_;
      reason_ = std::exchange(other.reason_, A2GpuLeaseReason::unavailable);
    }
    return *this;
  }
  ~A2GpuLease() {
#if defined(__APPLE__)
    // After fork this number may have been recycled in the child.
    if (process_ && process_ == ::getpid())
      for (int fd : fds_) if (fd >= 0) ::close(fd);
#endif
  }

  explicit operator bool() const noexcept {
#if defined(__APPLE__)
    return fds_[0] >= 0 && fds_[1] >= 0 && process_ == ::getpid();
#else
    return false;
#endif
  }
  A2GpuLeaseReason reason() const noexcept {
    if (reason_ == A2GpuLeaseReason::acquired && !*this) return A2GpuLeaseReason::unavailable;
    return reason_;
  }

  static A2GpuLease acquire() noexcept {
#if defined(__APPLE__) && TARGET_OS_OSX
    char buffer[16384];
    const auto home = accountHome(buffer);
    return home ? acquireInHome(home) : A2GpuLease{};
#else
    return {};
#endif
  }

private:
  std::array<int, 2> fds_{-1, -1};
  int process_ = 0;
  A2GpuLeaseReason reason_ = A2GpuLeaseReason::unavailable;

#if defined(__APPLE__) && TARGET_OS_OSX
  friend struct A2GpuLeaseTestAccess;
  explicit A2GpuLease(A2GpuLeaseReason reason) noexcept : process_(::getpid()), reason_(reason) {}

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

  // No pool may be derived from a host's HOME, sandbox or temporary directory.
  static const char* accountHome(char (&buffer)[16384]) noexcept {
    const auto uid = ::getuid();
    if (uid != ::geteuid()) return nullptr;
    struct passwd account {};
    struct passwd* result = nullptr;
    if (::getpwuid_r(uid, &account, buffer, sizeof(buffer), &result) != 0 ||
        !result || result->pw_uid != uid) return nullptr;
    return result->pw_dir;
  }

  static constexpr std::array names{".pulp-a2-gpu-owner.lock", ".pulp-a2-gpu-streams.lock"};

#if defined(O_CLOFORK) && defined(FD_CLOFORK) && defined(F_OFD_SETLKWTIMEOUT)
  static bool stable(int parent, std::string_view support, const char* name, int fd) noexcept {
    struct stat held {}, named {};
    char actual[PATH_MAX];
    const int flags = ::fcntl(fd, F_GETFD);
    if (flags < 0 || !(flags & FD_CLOEXEC) || !(flags & FD_CLOFORK) ||
        ::fstat(fd, &held) != 0 || ::fstatat(parent, name, &named, AT_SYMLINK_NOFOLLOW) != 0 ||
        held.st_dev != named.st_dev || held.st_ino != named.st_ino ||
        held.st_mode != named.st_mode || held.st_uid != ::getuid() || named.st_uid != held.st_uid ||
        !S_ISREG(held.st_mode) || (held.st_mode & 07777) != 0600 ||
        held.st_nlink != 1 || named.st_nlink != 1 || held.st_size || named.st_size ||
        ::fcntl(fd, F_GETPATH, actual) != 0) return false;
    std::string_view path(actual);
    if (!path.starts_with(support)) return false;
    path.remove_prefix(support.size());
    return path.starts_with('/') && path.substr(1) == name;
  }

  // Each slot has its own disjoint range. The kernel reports a conflicting
  // OFD lock's start and length, but no owning PID. Encode the process birth
  // time within the range and the PID in its length. No file data is read or
  // written. An inherited or stale PID alone can never establish ownership.
  static constexpr off_t stride = off_t{1} << 60;
  static off_t birthMicros() noexcept {
    struct proc_bsdinfo info {};
    const auto pid = ::getpid();
    if (pid <= 0 || ::proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof(info)) != sizeof(info) ||
        info.pbi_pid != static_cast<uint32_t>(pid) || !info.pbi_start_tvsec ||
        info.pbi_start_tvsec >= (stride - INT_MAX) / 1'000'000 || info.pbi_start_tvusec >= 1'000'000)
      return 0;
    return static_cast<off_t>(info.pbi_start_tvsec * 1'000'000 + info.pbi_start_tvusec);
  }

  // Each anchor has an admission gate at byte zero and four lifetime
  // ranges. Take both gates in the same order. A single replaced file
  // cannot split ownership: the other still serializes and records every
  // existing lease. A concurrent close can only remove a slot.
  static A2GpuLease claim(int parent, std::string_view support) noexcept {
    const auto birth = birthMicros();
    if (!birth) return {};
    A2GpuLease lease(A2GpuLeaseReason::acquired);
    for (std::size_t i = 0; i < names.size(); ++i) {
      auto& fd = lease.fds_[i];
      // Restrictive host masks can remove owner permissions. Only change a
      // file this call created. Never modify the host's process-wide umask.
      constexpr int flags = O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC | O_CLOFORK;
      fd = ::openat(parent, names[i], flags | O_CREAT | O_EXCL, 0600);
      if (fd >= 0) {
        if (::fchmod(fd, 0600) != 0) return {};
      } else if (errno == EEXIST) {
        fd = ::openat(parent, names[i], flags);
      }
      if (fd < 0 || !stable(parent, support, names[i], fd)) return {};
      struct flocktimeout gate {};
      gate.fl.l_type = F_WRLCK;
      gate.fl.l_whence = SEEK_SET;
      gate.fl.l_len = 1;
      gate.timeout.tv_nsec = 100'000'000; // A stalled preparer cannot hang the next host.
      if (::fcntl(fd, F_OFD_SETLKWTIMEOUT, &gate) != 0) return {};
    }

    off_t available = -1;
    for (std::size_t i = 0; i < capacity; ++i) {
      const auto base = static_cast<off_t>(i + 1) * stride;
      bool busy = false;
      for (int fd : lease.fds_) {
        struct flock occupied {};
        occupied.l_type = F_WRLCK;
        occupied.l_whence = SEEK_SET;
        occupied.l_start = base;
        occupied.l_len = stride;
        if (::fcntl(fd, F_OFD_GETLK, &occupied) != 0) return {};
        if (occupied.l_type == F_UNLCK) continue;
        if (occupied.l_type != F_WRLCK || occupied.l_pid != -1 || occupied.l_whence != SEEK_SET ||
            occupied.l_start <= base || occupied.l_start >= base + stride - INT_MAX ||
            occupied.l_len <= 0 || occupied.l_len > INT_MAX) return {};
        if (occupied.l_start != base + birth || occupied.l_len != lease.process_)
          return A2GpuLease(A2GpuLeaseReason::other_process);
        busy = true;
      }
      // Never return early on a free slot. A different owner may hold a later one.
      if (!busy && available < 0) available = base;
    }
    if (available < 0) return A2GpuLease(A2GpuLeaseReason::capacity_full);

    struct flock lifetime {};
    lifetime.l_type = F_WRLCK;
    lifetime.l_whence = SEEK_SET;
    lifetime.l_start = available + birth;
    lifetime.l_len = lease.process_;
    for (int fd : lease.fds_)
      if (::fcntl(fd, F_OFD_SETLK, &lifetime) != 0) return {};
    for (std::size_t i = 0; i < names.size(); ++i)
      if (!stable(parent, support, names[i], lease.fds_[i])) return {};
    struct flock release {};
    release.l_type = F_UNLCK;
    release.l_whence = SEEK_SET;
    release.l_len = 1;
    for (int fd : lease.fds_)
      if (::fcntl(fd, F_OFD_SETLK, &release) != 0) return {};
    return lease;
  }
#endif

  static A2GpuLease acquireInHome(const char* home) noexcept {
#if defined(O_CLOFORK) && defined(FD_CLOFORK) && defined(F_OFD_SETLKWTIMEOUT)
    const std::string_view path(home);
    if (!path.starts_with('/') || path.ends_with('/') || path.find("/Containers/") != path.npos ||
        path.find("/Group Containers/") != path.npos) return {};
    const Directory user(AT_FDCWD, home);
    if (!user) return {};
    const Directory library(user.fd, "Library");
    if (!library) return {};
    const Directory support(library.fd, "Application Support");
    if (!support) return {};
    // Refuse path redirection. Hosts must contend on the same directory.
    char actual[PATH_MAX];
    if (::fcntl(support.fd, F_GETPATH, actual) != 0) return {};
    std::string_view resolved(actual);
    if (!resolved.starts_with(path) || resolved.substr(path.size()) != "/Library/Application Support")
      return {};
    return claim(support.fd, resolved);
#else
    // Unverified fork inheritance can keep a dead host's lease alive.
    (void)home;
    return {};
#endif
  }
#endif
};

} // namespace t3k
