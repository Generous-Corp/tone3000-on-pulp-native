#include "A2GpuLeaseTestAccess.hpp"

#include <array>

// Build twice with hidden C++ symbols. Each image owns its leases and calls
// its own copy of the header, just like two formats in the same host.
extern "C" __attribute__((visibility("default")))
int t3kTestLease(const char* home, unsigned index) {
  static std::array<t3k::A2GpuLease, t3k::A2GpuLease::capacity> leases;
  if (index >= leases.size()) return -1;
  auto& lease = leases[index];
  if (!home) {
    lease = {};
    return 0;
  }
  if (lease) return -1;
  lease = t3k::A2GpuLeaseTestAccess::acquire(home);
  return static_cast<int>(lease.reason());
}
