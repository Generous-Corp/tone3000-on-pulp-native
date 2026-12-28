#pragma once

// Headless renderer only: the scheduling state of this process and every one of
// its threads, plug-in threads included, taken while they are still alive.

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <sys/qos.h>
#include <sys/resource.h>

#include <cctype>
#include <sstream>
#include <stdexcept>
#include <string>

namespace t3k::render {

inline const char* qosName(qos_class_t qos) {
  switch (qos) {
    case QOS_CLASS_USER_INTERACTIVE: return "user_interactive";
    case QOS_CLASS_USER_INITIATED: return "user_initiated";
    case QOS_CLASS_DEFAULT: return "default";
    case QOS_CLASS_UTILITY: return "utility";
    case QOS_CLASS_BACKGROUND: return "background";
    case QOS_CLASS_UNSPECIFIED: return "unspecified";
    default: return "unknown";
  }
}

// JSON with no timing values. `render` marks the calling thread, which runs the
// audio callbacks. `qos` is the class the thread asked for; `priority` is its
// base scheduling priority, which does not decay with load; `realtime` means a
// time-constraint policy is set.
inline std::string threadReport() {
  const int darwinBackground = getpriority(PRIO_DARWIN_PROCESS, 0);
  const int nice = getpriority(PRIO_PROCESS, 0);
  thread_act_array_t threads = nullptr;
  mach_msg_type_number_t count = 0;
  if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS)
    throw std::runtime_error("Could not list benchmark threads");
  const thread_port_t self = pthread_mach_thread_np(pthread_self());
  std::ostringstream json;
  json << "{\n\"darwin_background\": " << darwinBackground << ",\n\"nice\": " << nice
       << ",\n\"threads\": [";
  for (mach_msg_type_number_t i = 0; i < count; ++i) {
    thread_extended_info_data_t info{};
    mach_msg_type_number_t size = THREAD_EXTENDED_INFO_COUNT;
    const bool read = thread_info(threads[i], THREAD_EXTENDED_INFO,
                                  reinterpret_cast<thread_info_t>(&info), &size) == KERN_SUCCESS;
    thread_time_constraint_policy_data_t constraint{};
    mach_msg_type_number_t constraintSize = THREAD_TIME_CONSTRAINT_POLICY_COUNT;
    boolean_t isDefault = FALSE;
    const bool realtime =
        thread_policy_get(threads[i], THREAD_TIME_CONSTRAINT_POLICY,
                          reinterpret_cast<thread_policy_t>(&constraint), &constraintSize,
                          &isDefault) == KERN_SUCCESS && !isDefault;
    qos_class_t qos = QOS_CLASS_UNSPECIFIED;
    int relative = 0;
    const pthread_t thread = pthread_from_mach_thread_np(threads[i]);
    const bool hasQos = thread && pthread_get_qos_class_np(thread, &qos, &relative) == 0;
    std::string name;
    for (const char c : std::string(read ? info.pth_name : ""))
      name += std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '-' || c == '_' || c == '.' ? c : '_';
    json << (i ? ",\n" : "\n") << "{\"name\": \"" << name << "\", \"render\": "
         << (threads[i] == self ? "true" : "false") << ", \"qos\": \""
         << (hasQos ? qosName(qos) : "unavailable") << "\", \"priority\": "
         << (read ? info.pth_priority : -1) << ", \"realtime\": " << (realtime ? "true" : "false") << "}";
    mach_port_deallocate(mach_task_self(), threads[i]);
  }
  vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(threads), count * sizeof(*threads));
  json << "\n]\n}\n";
  return json.str();
}

}  // namespace t3k::render
#endif
