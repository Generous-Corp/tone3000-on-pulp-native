#pragma once

#include "../src/A2GpuLease.hpp"

#if defined(__APPLE__) && TARGET_OS_OSX
namespace t3k {
struct A2GpuLeaseTestAccess {
  static bool resolvesAccount() noexcept {
    char buffer[16384];
    const auto* home = A2GpuLease::accountHome(buffer);
    return home && *home == '/';
  }
  static A2GpuLease acquire(const char* root) noexcept { return A2GpuLease::acquireInHome(root); }
  static int descriptor(const A2GpuLease& lease, unsigned index = 0) noexcept { return lease.fds_[index]; }
  static const char* poolName() noexcept { return A2GpuLease::names[1]; }
  static const char* gateName() noexcept { return A2GpuLease::names[0]; }
#if defined(O_CLOFORK) && defined(FD_CLOFORK) && defined(F_OFD_SETLKWTIMEOUT)
  static off_t firstLockStart() noexcept {
    const auto birth = A2GpuLease::birthMicros();
    return birth ? A2GpuLease::stride + birth : 0;
  }
#endif
};
} // namespace t3k
#endif
