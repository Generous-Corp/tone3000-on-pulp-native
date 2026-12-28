#include "../src/A2GpuLease.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

#if defined(__APPLE__)
#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
namespace t3k {
struct A2GpuLeaseTestAccess {
  static bool resolvesAccount() noexcept {
    char buffer[16384];
    const auto* home = A2GpuLease::accountHome(buffer);
    return home && *home == '/';
  }

  static A2GpuLease acquire(const std::string& root) noexcept {
    return A2GpuLease::acquireInHome(root.c_str());
  }
};
}
#endif

namespace {

constexpr std::string_view lockPrefix = ".pulp-a2-gpu-lease-";
constexpr std::string_view lockSuffix = ".lock";

void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

void testApiShape() {
  static_assert(!std::is_copy_constructible_v<t3k::A2GpuLease>);
  static_assert(!std::is_copy_assignable_v<t3k::A2GpuLease>);
  static_assert(std::is_move_constructible_v<t3k::A2GpuLease>);
  static_assert(std::is_move_assignable_v<t3k::A2GpuLease>);
  require(t3k::A2GpuLease::capacity == 4, "A2 lease capacity changed");
}

#if defined(__APPLE__)

std::string makeTempDirectory() {
  namespace fs = std::filesystem;
  auto pattern = (fs::canonical(fs::temp_directory_path()) / "t3k-a2-gpu-lease.XXXXXX").string();
  const char* path = mkdtemp(pattern.data());
  if (path == nullptr) throw std::runtime_error("mkdtemp failed");
  require(::mkdir((fs::path(path) / "Library").c_str(), 0700) == 0 &&
          ::mkdir((fs::path(path) / "Library/Application Support").c_str(), 0700) == 0,
          "creation of private lease directories failed");
  return path;
}

std::string lockPath(const std::string& root, std::size_t index) {
  return root + "/Library/Application Support/" + std::string(lockPrefix) + std::to_string(index) +
         std::string(lockSuffix);
}

void removeLockFiles(const std::string& root) noexcept {
  for (std::size_t index = 0; index < t3k::A2GpuLease::capacity; ++index)
    unlink(lockPath(root, index).c_str());
}

void removeDirectory(const std::string& root) noexcept {
  removeLockFiles(root);
  rmdir((root + "/Library/Application Support").c_str());
  rmdir((root + "/Library").c_str());
  rmdir(root.c_str());
}

void testSameProcessCapacityAndMove(const std::string& root) {
  std::array<t3k::A2GpuLease, t3k::A2GpuLease::capacity> leases = {
      t3k::A2GpuLeaseTestAccess::acquire(root),
      t3k::A2GpuLeaseTestAccess::acquire(root),
      t3k::A2GpuLeaseTestAccess::acquire(root),
      t3k::A2GpuLeaseTestAccess::acquire(root),
  };
  for (const auto& lease : leases)
    require(static_cast<bool>(lease), "same-process lease did not acquire");

  auto fifth = t3k::A2GpuLeaseTestAccess::acquire(root);
  require(!fifth && fifth.reason() == t3k::A2GpuLeaseReason::capacity_full,
          "fifth lease did not refuse with capacity_full");

  auto moved = std::move(leases[0]);
  require(moved && !leases[0], "lease move did not transfer the descriptor");

  leases[1] = std::move(moved);
  require(leases[1] && !moved, "lease move assignment did not transfer the descriptor");

  auto freed = t3k::A2GpuLeaseTestAccess::acquire(root);
  require(freed && !t3k::A2GpuLeaseTestAccess::acquire(root),
          "move assignment must release exactly one lock and retain all other leases");
  require(access(lockPath(root, 0).c_str(), F_OK) == 0,
          "lease release removed an ordinary lock file");
}

// Two leases in a second process and two in the parent must fill the same
// pool. Synchronize explicitly so the crash test cannot race a normal exit.
void testIndependentChildCapacity(const std::string& root) {
  int ready[2];
  require(pipe(ready) == 0, "pipe failed");
  const pid_t child = fork();
  require(child >= 0, "fork failed");
  if (child == 0) {
    close(ready[0]);
    alarm(15);
    auto a = t3k::A2GpuLeaseTestAccess::acquire(root);
    auto b = t3k::A2GpuLeaseTestAccess::acquire(root);
    if (!a || !b || write(ready[1], "R", 1) != 1) _exit(2);
    close(ready[1]);
    for (;;) pause();
  }
  close(ready[1]);
  pollfd wake{ready[0], POLLIN, 0};
  char state = 0;
  const bool acquired = poll(&wake, 1, 10000) == 1 &&
      read(ready[0], &state, 1) == 1 && state == 'R';
  close(ready[0]);
  auto a = t3k::A2GpuLeaseTestAccess::acquire(root);
  auto b = t3k::A2GpuLeaseTestAccess::acquire(root);
  auto fifth = t3k::A2GpuLeaseTestAccess::acquire(root);
  const bool stopped = kill(child, SIGKILL) == 0;
  int status = 0;
  pid_t result;
  do { result = waitpid(child, &status, 0); } while (result < 0 && errno == EINTR);
  require(acquired && stopped && result == child && WIFSIGNALED(status) &&
          WTERMSIG(status) == SIGKILL, "child did not hold two leases until forced exit");
  require(a && b && !fifth && fifth.reason() == t3k::A2GpuLeaseReason::capacity_full,
          "two hosts must share exactly four leases");
  auto c = t3k::A2GpuLeaseTestAccess::acquire(root);
  auto d = t3k::A2GpuLeaseTestAccess::acquire(root);
  require(c && d && !t3k::A2GpuLeaseTestAccess::acquire(root),
          "forced exit must free exactly the two child leases");
}

void testSymlinkAndUnavailableRefuse(const std::string& root) {
  const auto folder = root + "/Library/Application Support";
  const auto container = root + "/Library/Containers/MacHost/Data";
  std::filesystem::create_directories(container + "/Library/Application Support");
  const auto sandboxed = t3k::A2GpuLeaseTestAccess::acquire(container);
  require(!sandboxed && sandboxed.reason() == t3k::A2GpuLeaseReason::unavailable &&
          !std::filesystem::exists(lockPath(container, 0)), "a host container created a second pool");
  std::filesystem::remove_all(root + "/Library/Containers");
  require(chmod(folder.c_str(), 0777) == 0, "mode fixture failed");
  auto openFolder = t3k::A2GpuLeaseTestAccess::acquire(root);
  require(!openFolder && openFolder.reason() == t3k::A2GpuLeaseReason::unavailable,
          "shared writable directory was accepted");
  require(chmod(folder.c_str(), 0700) == 0, "mode restore failed");
  const auto target = root + "/target";
  const int targetDescriptor = open(target.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
  require(targetDescriptor >= 0, "symlink target creation failed");
  close(targetDescriptor);
  const auto link = lockPath(root, 0);
  require(symlink(target.c_str(), link.c_str()) == 0, "lock symlink creation failed");
  const auto symlinkLease = t3k::A2GpuLeaseTestAccess::acquire(root);
  require(!symlinkLease && symlinkLease.reason() == t3k::A2GpuLeaseReason::unavailable,
          "symlink lock was followed or skipped");
  unlink(link.c_str());
  unlink(target.c_str());

  const auto hardlinkTarget = root + "/hardlink-target";
  const int hardlinkDescriptor =
      open(hardlinkTarget.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
  require(hardlinkDescriptor >= 0, "hard-link target creation failed");
  close(hardlinkDescriptor);
  require(::link(hardlinkTarget.c_str(), lockPath(root, 0).c_str()) == 0,
          "lock hard-link creation failed");
  const auto hardlinkLease = t3k::A2GpuLeaseTestAccess::acquire(root);
  require(!hardlinkLease && hardlinkLease.reason() == t3k::A2GpuLeaseReason::unavailable,
          "hard-linked lock file was accepted");
  unlink(lockPath(root, 0).c_str());
  unlink(hardlinkTarget.c_str());

  const auto rootLink = root + ".link";
  require(symlink(root.c_str(), rootLink.c_str()) == 0, "root symlink creation failed");
  const auto rootLinkLease = t3k::A2GpuLeaseTestAccess::acquire(rootLink);
  require(!rootLinkLease && rootLinkLease.reason() == t3k::A2GpuLeaseReason::unavailable,
          "root symlink was followed");
  unlink(rootLink.c_str());

  const auto ordinaryFile = root + ".file";
  const int ordinaryDescriptor = open(ordinaryFile.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
  require(ordinaryDescriptor >= 0, "unavailable fixture creation failed");
  close(ordinaryDescriptor);
  const auto unavailable = t3k::A2GpuLeaseTestAccess::acquire(ordinaryFile);
  require(!unavailable && unavailable.reason() == t3k::A2GpuLeaseReason::unavailable,
          "non-directory root did not refuse");
  unlink(ordinaryFile.c_str());
}

#endif

}  // namespace

int main() {
  try {
    testApiShape();
#if defined(__APPLE__)
    // Exercise the real account lookup but never create locks in the user's home.
    require(t3k::A2GpuLeaseTestAccess::resolvesAccount(), "macOS account has no home");
    const auto root = makeTempDirectory();
    try {
      testSameProcessCapacityAndMove(root);
      removeLockFiles(root);
      testIndependentChildCapacity(root);
      removeLockFiles(root);
      testSymlinkAndUnavailableRefuse(root);
    } catch (...) {
      removeDirectory(root);
      throw;
    }
    removeDirectory(root);
    std::cout << "A2 GPU lease tests passed: account lookup, same-process capacity, move lifetime, child process capacity, crash release, sandbox, symlink and unavailable refusal\n";
#else
    const auto lease = t3k::A2GpuLease::acquire();
    require(!lease && lease.reason() == t3k::A2GpuLeaseReason::unavailable,
            "non-Apple acquisition did not refuse cleanly");
    std::cout << "A2 GPU lease tests passed: non-Apple refusal\n";
#endif
    return EXIT_SUCCESS;
  } catch (const std::exception& error) {
    std::cerr << "A2 GPU lease test failure: " << error.what() << '\n';
    return EXIT_FAILURE;
  }
}
