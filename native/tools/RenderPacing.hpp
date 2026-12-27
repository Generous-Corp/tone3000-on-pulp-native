#pragma once

#include <chrono>

namespace t3k::render {

// A long sleep can wake later than the entire budget of a short final block.
// Approach the original start with a few shorter sleeps. Absolute targets
// keep the schedule fixed even when a wait overshoots or the thread stalls.
template <typename Clock, typename Duration, typename Now, typename SleepUntil>
void waitForCallback(std::chrono::time_point<Clock, Duration> start, Duration tailBudget,
                     Now&& now, SleepUntil&& sleepUntil) {
  // A zero budget selects the ordinary full-block wait. Also use it when
  // the clock cannot represent half a tick-sized tail.
  const auto halfBudget = tailBudget / 2;
  if (halfBudget > Duration::zero()) {
    for (int step = 0; step < 6; ++step) {
      const auto current = now();
      const auto remaining = start - current;
      if (remaining <= halfBudget) break;
      sleepUntil(current + remaining / 2);
    }
  }
  sleepUntil(start);
}

}  // namespace t3k::render
