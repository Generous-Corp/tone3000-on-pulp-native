#include "A2GpuLeaseTestAccess.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>

#if defined(__APPLE__) && TARGET_OS_OSX
#include <dlfcn.h>
#include <filesystem>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#endif

namespace {
using Lease = t3k::A2GpuLease;
using Reason = t3k::A2GpuLeaseReason;
static_assert(!std::is_copy_constructible_v<Lease> && !std::is_copy_assignable_v<Lease>);
static_assert(std::is_nothrow_move_constructible_v<Lease> && std::is_nothrow_move_assignable_v<Lease>);
static_assert(Lease::capacity == 4);

void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

#if defined(__APPLE__) && TARGET_OS_OSX && defined(O_CLOFORK) && defined(FD_CLOFORK) && defined(F_OFD_SETLKWTIMEOUT)
using Access = t3k::A2GpuLeaseTestAccess;
namespace fs = std::filesystem;

struct Fixture {
  fs::path root, support, pool, gate;
  Fixture() {
    auto path = (fs::canonical(fs::temp_directory_path()) / "t3k-a2-gpu-lease.XXXXXX").string();
    require(::mkdtemp(path.data()) != nullptr, "mkdtemp failed");
    root = path;
    support = root / "Library/Application Support";
    pool = support / Access::poolName();
    gate = support / Access::gateName();
    require(::mkdir((root / "Library").c_str(), 0700) == 0 && ::mkdir(support.c_str(), 0700) == 0,
            "private test directories failed");
  }
  ~Fixture() {
    std::error_code error;
    fs::remove_all(root, error);
  }
  Lease acquire() const { return Access::acquire(root.c_str()); }
  void refused(Reason why) const {
    auto result = acquire();
    require(!result && result.reason() == why, "unexpected lease or wrong refusal");
  }
};

// Run before creating workers. umask is process-wide and production code
// must never change it, even briefly.
void testRestrictiveCreationMask() {
  for (auto mask : {0200, 0400, 0600}) {
    const Fixture f;
    const auto saved = ::umask(mask);
    auto first = f.acquire();
    const auto observed = ::umask(saved);
    require(observed == mask, "slot acquisition changed the process umask");
    const bool created = bool(first);
    first = {};
    auto reopened = f.acquire();
    require(bool(reopened), "initial umask left an unusable anchor behind");
    require(created, "umask prevented first slot acquisition");
    for (const auto& path : {f.pool, f.gate}) {
      struct stat info {};
      require(::stat(path.c_str(), &info) == 0 && (info.st_mode & 07777) == 0600,
              "new anchors must have exact owner read/write mode");
    }
    reopened = {};
    require(::chmod(f.gate.c_str(), 0400) == 0, "pre-existing anchor fixture failed");
    f.refused(Reason::unavailable);
    struct stat existing {};
    require(::stat(f.gate.c_str(), &existing) == 0 && (existing.st_mode & 07777) == 0400,
            "acquisition must leave invalid existing anchors untouched");
  }
}

void testCapacityAndMove(const Fixture& f) {
  std::array<Lease, 4> leases;
  for (auto& lease : leases) {
    lease = f.acquire();
    require(lease && lease.reason() == Reason::acquired, "same process refused before four");
    for (unsigned i : {0u, 1u}) {
      const auto flags = ::fcntl(Access::descriptor(lease, i), F_GETFD);
      require(flags >= 0 && (flags & FD_CLOEXEC) && (flags & FD_CLOFORK), "inheritable descriptor");
    }
  }
  f.refused(Reason::capacity_full);
  auto moved = std::move(leases[0]);
  require(moved && !leases[0] && leases[0].reason() == Reason::unavailable, "move construction");
  leases[1] = std::move(moved);
  require(leases[1] && !moved, "move assignment");
  auto freed = f.acquire();
  require(bool(freed), "move assignment failed to free one slot");
  f.refused(Reason::capacity_full);
}

bool readOne(int fd, char& byte) {
  pollfd waiter{fd, POLLIN, 0};
  return ::poll(&waiter, 1, 10000) == 1 && ::read(fd, &byte, 1) == 1;
}

bool reaped(pid_t child, int signal = 0) {
  int status = 0;
  pid_t result;
  do { result = ::waitpid(child, &status, 0); } while (result < 0 && errno == EINTR);
  if (result != child) return false;
  return signal ? WIFSIGNALED(status) && WTERMSIG(status) == signal
                : WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

// The parent cannot take the two unused slots, or even one after the first
// child slot has been released. Kill the child without running destructors.
void testIndependentChild(const Fixture& f) {
  int ready[2], release[2];
  require(::pipe(ready) == 0 && ::pipe(release) == 0, "pipe failed");
  const pid_t child = ::fork();
  require(child >= 0, "fork failed");
  if (child == 0) {
    ::close(ready[0]); ::close(release[1]); ::alarm(15);
    auto first = f.acquire();
    auto second = f.acquire();
    char command;
    if (!first || !second || ::write(ready[1], "2", 1) != 1 || !readOne(release[0], command)) _exit(2);
    first = {};
    if (::write(ready[1], "1", 1) != 1) _exit(3);
    for (;;) ::pause();
  }
  ::close(ready[1]); ::close(release[0]);
  char count;
  const bool held = readOne(ready[0], count) && count == '2';
  auto a = f.acquire();
  auto b = f.acquire();
  const bool one = held && ::write(release[1], "x", 1) == 1 && readOne(ready[0], count) && count == '1';
  auto c = f.acquire();
  ::close(ready[0]); ::close(release[1]);
  const bool stopped = ::kill(child, SIGKILL) == 0 && reaped(child, SIGKILL);
  require(held && one && stopped, "child did not hold and release the expected slots");
  for (auto* denied : {&a, &b, &c})
    require(!*denied && denied->reason() == Reason::other_process, "foreign host entered spare slots");
  testCapacityAndMove(f);
}

// Both hosts stay alive while ownership passes to the parent and back.
void testLiveHandoff(const Fixture& f) {
  int send[2], replies[2];
  require(::pipe(send) == 0 && ::pipe(replies) == 0, "handoff pipes failed");
  const auto child = ::fork();
  require(child >= 0, "handoff fork failed");
  if (!child) {
    ::close(send[1]); ::close(replies[0]); ::alarm(15);
    const auto exchange = [&](char token) {
      return ::write(replies[1], &token, 1) == 1 && readOne(send[0], token);
    };
    auto lease = f.acquire();
    if (!lease || !exchange('A')) _exit(1);
    lease = {};
    if (!exchange('B')) _exit(2);
    if (f.acquire().reason() != Reason::other_process || !exchange('C')) _exit(3);
    _exit(f.acquire() ? 0 : 4);
  }
  ::close(send[0]); ::close(replies[1]);
  char token;
  const auto receive = [&](char expected) { return readOne(replies[0], token) && token == expected; };
  const auto next = [&] { return ::write(send[1], "x", 1) == 1; };
  bool ok = receive('A') && f.acquire().reason() == Reason::other_process && next() && receive('B');
  if (ok) {
    auto during = f.acquire();
    ok = during && next() && receive('C');
  }
  ok = ok && next();
  ::close(send[1]); ::close(replies[0]);
  require(reaped(child) && ok, "normal release did not transfer ownership between live hosts");
}

// Fork copies C++ objects but must neither grant an inherited lease nor let
// their destructors close unrelated, newly reused descriptor numbers.
void testForkAndReplacement(const Fixture& f) {
  std::array<Lease, 4> owned;
  for (auto& lease : owned) lease = f.acquire();
  const int oldFd = Access::descriptor(owned[0]);
  const int siblingFd = Access::descriptor(owned[0], 1);
  require(oldFd >= 0 && siblingFd >= 0, "fork fixture missing owner");
  require(::unlink(f.gate.c_str()) == 0, "gate replacement fixture failed");
  const auto child = ::fork();
  require(child >= 0, "fork failed");
  if (!child) {
    ::alarm(15);
    if (owned[0] || owned[0].reason() != Reason::unavailable ||
        ::fcntl(oldFd, F_GETFD) != -1 || errno != EBADF ||
        ::fcntl(siblingFd, F_GETFD) != -1 || errno != EBADF) _exit(1);
    int fresh = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (fresh < 0 || ::dup2(fresh, oldFd) != oldFd) _exit(2);
    owned[0] = {};
    if (::fcntl(oldFd, F_GETFD) < 0) _exit(3);
    const auto other = f.acquire();
    _exit(!other && other.reason() == Reason::other_process ? 0 : 4);
  }
  require(reaped(child), "fork inherited a lease, closed a recycled descriptor or split the pool");
  f.refused(Reason::capacity_full);
  owned = {};
  testCapacityAndMove(f);
}

void testProcessRace(const Fixture& f) {
  std::array<pid_t, 6> children{};
  int start[2], ready[2], release[2];
  require(::pipe(start) == 0 && ::pipe(ready) == 0 && ::pipe(release) == 0, "race pipes failed");
  for (auto& child : children) {
    child = ::fork();
    require(child >= 0, "race fork failed");
    if (!child) {
      ::alarm(15);
      ::close(start[1]); ::close(ready[0]); ::close(release[1]);
      char byte;
      // EOF on the gate wakes all contenders, and later releases them.
      if (::read(start[0], &byte, 1) != 0) _exit(2);
      auto a = f.acquire();
      auto b = f.acquire();
      byte = a && b ? 'W' : (!a && !b && a.reason() == Reason::other_process &&
                                  b.reason() == Reason::other_process ? 'F' : 'X');
      if (::write(ready[1], &byte, 1) != 1 || ::read(release[0], &byte, 1) != 0) _exit(3);
      _exit(0);
    }
  }
  ::close(start[0]); ::close(start[1]); ::close(ready[1]); ::close(release[0]);
  unsigned won = 0, foreign = 0;
  for (std::size_t i = 0; i < children.size(); ++i) {
    char value;
    if (!readOne(ready[0], value)) break;
    won += value == 'W';
    foreign += value == 'F';
  }
  ::close(release[1]); ::close(ready[0]);
  bool clean = true;
  for (const auto child : children) clean &= reaped(child);
  require(clean && won == 1 && foreign == children.size() - 1, "process race split the pool");
  testCapacityAndMove(f);
}

void testProcessGeneration(const Fixture& f) {
  const int fd = ::open(f.pool.c_str(), O_RDWR | O_CLOEXEC | O_CLOFORK);
  const auto start = Access::firstLockStart();
  require(fd >= 0 && start > 1, "process generation fixture unavailable");
  struct flock old {};
  old.l_type = F_WRLCK;
  old.l_whence = SEEK_SET;
  old.l_start = start - 1;
  old.l_len = ::getpid();
  require(::fcntl(fd, F_OFD_SETLK, &old) == 0, "old generation fixture failed");
  f.refused(Reason::other_process);
  old.l_type = F_UNLCK;
  require(::fcntl(fd, F_OFD_SETLK, &old) == 0, "old generation fixture cleanup failed");
  old.l_type = F_RDLCK;
  require(::fcntl(fd, F_OFD_SETLK, &old) == 0, "malformed range fixture failed");
  f.refused(Reason::unavailable);
  ::close(fd);
  testCapacityAndMove(f);
}

void testPoolReplacement(const Fixture& f) {
  std::array<Lease, 4> owner;
  for (auto& lease : owner) lease = f.acquire();
  f.refused(Reason::capacity_full);
  const auto oldPool = f.root / "original";
  fs::rename(f.pool, oldPool);
  auto split = f.acquire();
  require(!split && split.reason() == Reason::capacity_full, "replacing the pool split a live owner");
  owner = {};
  testCapacityAndMove(f);
}

void testConcurrentImages(const Fixture& f) {
  using Entry = int (*)(const char*, unsigned);
  auto* a = ::dlopen(T3K_LEASE_IMAGE_A, RTLD_LOCAL | RTLD_NOW);
  auto* b = ::dlopen(T3K_LEASE_IMAGE_B, RTLD_LOCAL | RTLD_NOW);
  require(a && b && a != b, "independent image loads failed");
  const auto first = reinterpret_cast<Entry>(::dlsym(a, "t3kTestLease"));
  const auto second = reinterpret_cast<Entry>(::dlsym(b, "t3kTestLease"));
  require(first && second && first != second, "independent image entry points missing");
  for (int round = 0; round < 8; ++round) {
    std::array<std::thread, 8> threads;
    std::array<int, 8> results{};
    std::atomic<bool> go{false};
    for (unsigned i = 0; i < threads.size(); ++i) {
      threads[i] = std::thread([&, i] {
        while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
        results[i] = (i < 4 ? first : second)(f.root.c_str(), i % 4);
      });
    }
    go.store(true, std::memory_order_release);
    for (auto& thread : threads) thread.join();
    unsigned held = 0, full = 0;
    for (int result : results) {
      held += result == static_cast<int>(Reason::acquired);
      full += result == static_cast<int>(Reason::capacity_full);
    }
    require(held == 4 && full == 4, "two images did not share exactly four slots");
    f.refused(Reason::capacity_full);
    for (auto entry : {first, second})
      for (unsigned i = 0; i < 4; ++i) entry(nullptr, i);
  }
  for (auto entry : {first, second})
    for (unsigned i = 0; i < 2; ++i)
      require(entry(f.root.c_str(), i) == static_cast<int>(Reason::acquired), "two images could not share");
  f.refused(Reason::capacity_full);
  require(::dlclose(a) == 0, "image A did not unload");
  auto one = f.acquire(), two = f.acquire();
  require(one && two, "unload did not release just image A");
  f.refused(Reason::capacity_full);
  require(::dlclose(b) == 0, "image B did not unload");
}

void testRefusals(const Fixture& f) {
  for (const auto* name : {"Containers", "Group Containers"}) {
    const auto sandbox = f.root / "Library" / name / "MacHost/Data";
    fs::create_directories(sandbox / "Library/Application Support");
    auto lease = Access::acquire(sandbox.c_str());
    require(!lease && lease.reason() == Reason::unavailable &&
            !fs::exists(sandbox / "Library/Application Support" / Access::poolName()),
            "sandboxed host created a second pool");
  }
  require(::chmod(f.support.c_str(), 0777) == 0, "mode fixture failed");
  f.refused(Reason::unavailable);
  require(::chmod(f.support.c_str(), 0700) == 0, "mode restore failed");
  require(::chmod(f.gate.c_str(), 0666) == 0, "gate mode fixture failed");
  f.refused(Reason::unavailable);
  require(::chmod(f.gate.c_str(), 0600) == 0, "gate mode restore failed");
  const int gate = ::open(f.gate.c_str(), O_RDWR | O_CLOEXEC | O_CLOFORK);
  struct flock stalled {};
  stalled.l_type = F_WRLCK;
  stalled.l_whence = SEEK_SET;
  stalled.l_len = 1;
  require(gate >= 0 && ::fcntl(gate, F_OFD_SETLK, &stalled) == 0, "gate contention fixture failed");
  const auto start = std::chrono::steady_clock::now();
  f.refused(Reason::unavailable);
  require(std::chrono::steady_clock::now() - start < std::chrono::seconds(3), "gate wait unbounded");
  ::close(gate);

  const auto target = f.root / "target";
  fs::rename(f.gate, target);
  fs::create_symlink(target, f.gate);
  f.refused(Reason::unavailable);
  fs::remove(f.gate);
  fs::create_hard_link(target, f.gate);
  f.refused(Reason::unavailable);
  fs::remove(f.gate);
  require(::mkfifo(f.gate.c_str(), 0600) == 0, "fifo fixture failed");
  f.refused(Reason::unavailable);
  fs::remove(f.gate);
  fs::create_directory(f.gate);
  f.refused(Reason::unavailable);
  fs::remove(f.gate);
  fs::rename(target, f.gate);
  const int damaged = ::open(f.gate.c_str(), O_WRONLY | O_CLOEXEC);
  require(damaged >= 0 && ::write(damaged, "x", 1) == 1, "gate damage fixture failed");
  ::close(damaged);
  f.refused(Reason::unavailable);
  require(fs::file_size(f.gate) == 1, "unexpected gate mutation");
  fs::resize_file(f.gate, 0);
  const auto alias = f.root / "alias";
  fs::create_directory_symlink(f.root, alias);
  require(!Access::acquire(alias.c_str()) && !Access::acquire(f.gate.c_str()),
          "root alias or ordinary file accepted");
  fs::rename(f.pool, target);
  fs::create_symlink(target, f.pool);
  f.refused(Reason::unavailable);
  fs::remove(f.pool);
  fs::rename(target, f.pool);
  testCapacityAndMove(f);
}
#endif
} // namespace

int main() try {
#if defined(__APPLE__) && TARGET_OS_OSX && defined(O_CLOFORK) && defined(FD_CLOFORK) && defined(F_OFD_SETLKWTIMEOUT)
  // Only this lookup reads the account. All writes use a disposable home.
  require(Access::resolvesAccount(), "macOS account has no home");
  testRestrictiveCreationMask();
  const Fixture f;
  testCapacityAndMove(f);
  testIndependentChild(f);
  testLiveHandoff(f);
  testForkAndReplacement(f);
  testProcessRace(f);
  testProcessGeneration(f);
  testPoolReplacement(f);
  testConcurrentImages(f);
  testRefusals(f);
  std::cout << "PASS one account owner, four nodes, foreign refusal, 2+2 refused, SIGKILL recovery,"
               " live handoff, fork descriptor reuse, replacement of either file, six-process race, PID generation,"
               " two images x eight rounds, release on unload, bounded contention, account lookup,"
               " restricted creation masks, sandbox and file integrity\n";
#else
  const auto lease = Lease::acquire();
  require(!lease && lease.reason() == Reason::unavailable, "unsupported platform admitted a lease");
  std::cout << "PASS unsupported platform refuses A2 leases (no ownership evidence)\n";
#endif
  return EXIT_SUCCESS;
} catch (const std::exception& error) {
  std::cerr << "A2 GPU lease test failure: " << error.what() << '\n';
  return EXIT_FAILURE;
}
