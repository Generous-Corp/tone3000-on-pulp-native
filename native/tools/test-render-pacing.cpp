#include "RenderPacing.hpp"

#include <chrono>
#include <iostream>
#include <string_view>
#include <vector>

namespace {
using Duration = std::chrono::nanoseconds;
using Time = std::chrono::time_point<std::chrono::steady_clock, Duration>;
using namespace std::chrono_literals;

int checks = 0;
int failures = 0;

void check(bool ok, std::string_view message) {
  ++checks;
  if (!ok) {
    ++failures;
    std::cerr << "Failed: " << message << '\n';
  }
}

struct FakeClock {
  Time current{};
  Duration oversleep{};
  bool frozen = false;
  bool coalesce = false;
  int reads = 0;
  std::vector<Time> waits;

  void pace(Time target, Duration budget) {
    t3k::render::waitForCallback(target, budget, [&] {
      ++reads;
      return current;
    }, [&](Time wake) {
      waits.push_back(wake);
      if (!frozen && wake > current)
        current = wake + oversleep + (coalesce ? (wake - current) / 2 : Duration::zero());
    });
  }
};

void ordinaryWaits() {
  const Time start{3ms};
  for (auto budget : {0ns, -1ns}) {
    FakeClock clock;
    clock.pace(start, budget);
    check(clock.reads == 0 && clock.waits == std::vector<Time>{start},
          "full blocks and unsplittable budgets get the original wait");
  }
  for (auto delay : {-90us, 0us, 50us}) {
    FakeClock clock;
    clock.current = start + delay;
    clock.pace(start, 180us);
    check(clock.waits == std::vector<Time>{start}, "already near or late gets one absolute wait");
    check(clock.current == (delay > 0ns ? start + delay : start), "lateness is never reset");
  }
}

void oddTicks() {
  // Half a single tick truncates to zero. No midpoint can be represented.
  FakeClock oneTick;
  oneTick.pace(Time(11ns), 1ns);
  check(oneTick.reads == 0 && oneTick.waits == std::vector<Time>{Time(11ns)},
        "a one-tick budget uses only the original absolute target");

  // Half of five ticks is two. The first half of an eleven-tick wait
  // truncates to five. Keep the odd remainder for the next step.
  FakeClock clock;
  clock.pace(Time(11ns), 5ns);
  check(clock.waits == std::vector<Time>{Time(5ns), Time(8ns), Time(9ns), Time(11ns)},
        "integer midpoints round down and stop at the half-budget boundary");

  using Coarse = std::chrono::time_point<std::chrono::steady_clock, std::chrono::milliseconds>;
  for (auto budget : {1ms, 5ms}) {
    Coarse current{};
    std::vector<Coarse> waits;
    t3k::render::waitForCallback(Coarse(11ms), budget, [&] { return current; },
                                [&](Coarse wake) {
                                  current = wake;
                                  waits.push_back(wake);
                                });
    const auto expected = budget == 1ms ? std::vector<Coarse>{Coarse(11ms)}
                                        : std::vector<Coarse>{Coarse(5ms), Coarse(8ms),
                                                              Coarse(9ms), Coarse(11ms)};
    check(waits == expected, "a coarse clock uses its own tick size");
  }
}

void shortTail() {
  // Same endpoint rounding as a two-second 44.1 kHz render.
  const auto frameTime = [](int frame) {
    return Time(std::chrono::duration_cast<Duration>(std::chrono::duration<double>(frame / 44100.0)));
  };
  const auto start = frameTime(88192);
  const auto deadline = frameTime(88200);
  const auto budget = deadline - start;
  check(budget == 181406ns, "the last eight frames keep their exact budget");
  for (int block : {32, 64, 128}) {
    FakeClock clock;
    clock.current = frameTime(88192 - block);
    auto previous = clock.current;
    clock.pace(start, budget);
    check(clock.waits.size() >= 2 && clock.waits.size() <= 7, "short-block wait is bounded");
    for (auto wake : clock.waits) {
      check(wake > previous && wake <= start, "waits advance without moving past the start");
      previous = wake;
    }
    check(clock.current == start, "the callback never starts early");
    check(deadline - clock.current == budget, "no extra time was granted");

    // A timer that delays each wake by half the requested wait misses this
    // tail before any rendering starts. A series of shorter waits can help.
    FakeClock ordinary;
    ordinary.current = frameTime(88192 - block);
    ordinary.coalesce = true;
    FakeClock split = ordinary;
    ordinary.pace(start, 0ns);
    split.pace(start, budget);
    check(ordinary.current > deadline, "one coalesced wait reproduces the miss");
    check(split.current >= start && split.current < deadline,
          "a shorter final wait can meet the same deadline");
  }
}

void stalledOrLate() {
  const Time start{10ms};
  FakeClock frozen;
  frozen.frozen = true;
  frozen.pace(start, 2ns);
  // An injected clock can violate sleep_until's contract. Even if every
  // early wake still reports time zero, the final wait must be unconditional.
  std::vector<Time> stalledTargets(6, Time(5ms));
  stalledTargets.push_back(start);
  check(frozen.reads == 6 && frozen.waits == stalledTargets,
        "a frozen clock retries its original midpoint at most six times");

  FakeClock late;
  late.oversleep = 6ms;
  late.pace(start, 100us);
  check(late.waits == std::vector<Time>{Time(5ms), start}, "oversleep stops intermediate waits");
  check(late.current - start == 1ms, "oversleep remains visible at entry");
  check(start + 100us - late.current == -900us, "a real missed deadline stays negative");
}
}  // namespace

int main() {
  ordinaryWaits();
  oddTicks();
  shortTail();
  stalledOrLate();
  std::cout << checks << " checks, " << failures << " failures\n";
  return failures ? 1 : 0;
}
