#ifndef _RIVE_CLI_SOCKET_COMPAT_HPP_
#define _RIVE_CLI_SOCKET_COMPAT_HPP_

// The BSD/Winsock differences the live link and the debug server share.
// Native only; the browser player speaks WebSocket through emscripten.

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace rive::cli::sockets
{

#ifdef _WIN32
using SocketHandle = SOCKET;
constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;

inline void closeSocket(SocketHandle fd) { ::closesocket(fd); }
inline int pollSockets(pollfd* fds, size_t count, int timeoutMs)
{
  return ::WSAPoll(fds, (ULONG)count, timeoutMs);
}
inline void setNonBlocking(SocketHandle fd)
{
  u_long mode = 1;
  ::ioctlsocket(fd, FIONBIO, &mode);
}
inline void closeOnExec(SocketHandle) {}
inline bool wouldBlock() { return ::WSAGetLastError() == WSAEWOULDBLOCK; }
inline bool connectPending() { return ::WSAGetLastError() == WSAEWOULDBLOCK; }

// Winsock needs process-wide setup; refcounted so either end can own it.
struct WinsockScope
{
  WinsockScope()
  {
    WSADATA data;
    ::WSAStartup(MAKEWORD(2, 2), &data);
  }
  ~WinsockScope() { ::WSACleanup(); }
};
#else
using SocketHandle = int;
constexpr SocketHandle kInvalidSocket = -1;

inline void closeSocket(SocketHandle fd) { ::close(fd); }
inline int pollSockets(pollfd* fds, size_t count, int timeoutMs)
{
  return ::poll(fds, (nfds_t)count, timeoutMs);
}
inline void setNonBlocking(SocketHandle fd)
{
  int flags = ::fcntl(fd, F_GETFL, 0);
  ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}
// Otherwise a tool the host spawns, like an emulator, inherits the socket
// and keeps the port after we are gone.
inline void closeOnExec(SocketHandle fd) { ::fcntl(fd, F_SETFD, FD_CLOEXEC); }
inline bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK; }
inline bool connectPending() { return errno == EINPROGRESS; }

struct WinsockScope
{};
#endif

// Rebinds a listening port straight after a restart. Windows' SO_REUSEADDR
// would also let a second process listen on it and take its connections.
inline void reuseListenPort(SocketHandle fd)
{
  int one = 1;
#ifdef _WIN32
  ::setsockopt(
      fd,
      SOL_SOCKET,
      SO_EXCLUSIVEADDRUSE,
      (const char*)&one,
      sizeof(one));
#else
  ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof(one));
#endif
}

inline void disableNagle(SocketHandle fd)
{
  int one = 1;
  ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
}

// Writing to a peer that just disconnected raises SIGPIPE on POSIX, whose
// default disposition kills the process instead of letting the reconnect path
// run. Apple carries the flag on the socket, Linux on each send.
#if defined(SO_NOSIGPIPE)
inline void suppressSigPipe(SocketHandle fd)
{
  int one = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, (const char*)&one, sizeof(one));
}
#else
inline void suppressSigPipe(SocketHandle) {}
#endif

#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

} // namespace rive::cli::sockets
#endif
