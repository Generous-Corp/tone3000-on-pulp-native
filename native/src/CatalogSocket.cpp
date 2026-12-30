#if defined(__APPLE__)
#include "CatalogSocket.hpp"

#include <cerrno>
#include <sys/socket.h>

// The SDK's HTTP client writes with a plain send(). When the server has reset
// the connection, macOS answers that with SIGPIPE and ends the whole host. The
// signal goes to the process, so blocking it on the catalog thread is no help.
// The static SDK library links to this definition instead of the system one.
// It stays inside this binary and leaves the host's signal handling alone.
extern "C" __attribute__((visibility("hidden"))) ssize_t send(int socket, const void* data, size_t size,
                                                              int flags) {
  const int on = 1;
  if (setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on)) != 0 && errno == EINVAL) {
    // A connection which is already gone takes no options. Report what the
    // write would have reported.
    errno = EPIPE;
    return -1;
  }
  return sendto(socket, data, size, flags, nullptr, 0);
}

namespace t3k {
void linkCatalogSocket() noexcept {}
} // namespace t3k
#endif
