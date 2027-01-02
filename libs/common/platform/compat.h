#ifndef PUDDLE_COMPAT_H
#define PUDDLE_COMPAT_H

/* The POSIX names the server programs (Levee, Pond) use, on every OS. The Puddle and libs/common go through
 * platform/fsutil.h, net.h and process.h instead; this is for code written against POSIX, so that it builds with MinGW
 * on Windows. Include it in place of <unistd.h> and the socket headers. Only headers: nothing to link but ws2_32. */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <fcntl.h>
#include <time.h>

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <direct.h>
#include <io.h>
#include <process.h>
#include <unistd.h>

#ifndef O_CLOEXEC
#define O_CLOEXEC _O_NOINHERIT
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#define LOCK_EX 2

/* Before main(): Winsock for name lookups and sockets, and files read and written as bytes (no CRLF translation). */
struct pp_windows_start {
    pp_windows_start()
    {
        WSADATA d;
        WSAStartup(MAKEWORD(2, 2), &d);
        _set_fmode(_O_BINARY);
    }
};
inline pp_windows_start pp_windows_started;

inline int mkdir(const char *path, int) { return _mkdir(path); }
inline int fsync(int fd) { return _commit(fd); }
inline int flock(int fd, int) /* exclusive, waiting; released when the descriptor is closed */
{
    OVERLAPPED at = {};
    return LockFileEx((HANDLE)_get_osfhandle(fd), LOCKFILE_EXCLUSIVE_LOCK, 0, MAXDWORD, MAXDWORD, &at) ? 0 : -1;
}
inline int64_t pp_at(int fd, void *buf, size_t len, int64_t offset, bool write)
{
    OVERLAPPED at = {};
    at.Offset = (DWORD)offset;
    at.OffsetHigh = (DWORD)((uint64_t)offset >> 32);
    DWORD done = 0, n = len > 0x40000000 ? 0x40000000 : (DWORD)len;
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    BOOL ok = write ? WriteFile(h, buf, n, &done, &at) : ReadFile(h, buf, n, &done, &at);
    if (ok || GetLastError() == ERROR_HANDLE_EOF)
        return done;
    errno = EIO;
    return -1;
}
inline int64_t pread(int fd, void *buf, size_t len, int64_t offset) { return pp_at(fd, buf, len, offset, false); }
inline int64_t pwrite(int fd, const void *buf, size_t len, int64_t offset)
{
    return pp_at(fd, const_cast<void *>(buf), len, offset, true);
}

/* rename(), replacing `to` if it exists */
inline int pp_rename(const char *from, const char *to)
{
    if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return 0;
    errno = EACCES;
    return -1;
}

inline void pp_closesocket(int s) { closesocket((SOCKET)s); }
inline int pp_nonblocking(int s)
{
    u_long on = 1;
    return ioctlsocket((SOCKET)s, FIONBIO, &on) ? -1 : 0;
}
inline int pp_poll(WSAPOLLFD *fds, size_t n, int ms) { return WSAPoll(fds, (ULONG)n, ms); }
typedef WSAPOLLFD pp_pollfd;
inline pp_pollfd pp_pollin(int s) { return { (SOCKET)s, POLLIN, 0 }; }

/* the terminal, even when stdin and stdout are pipes: a descriptor for each way, or -1 */
inline int pp_tty_in() { return _open("CONIN$", _O_RDWR); }
inline int pp_tty_out() { return _open("CONOUT$", _O_RDWR); }
/* stop showing what is typed, or show it again; false if this is no terminal */
inline bool pp_echo(int fd, bool on)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    DWORD mode;
    if (!GetConsoleMode(h, &mode))
        return false;
    return SetConsoleMode(h, on ? mode | ENABLE_ECHO_INPUT : mode & ~(DWORD)ENABLE_ECHO_INPUT) != 0;
}

inline time_t timegm(struct tm *t) { return _mkgmtime(t); }
inline struct tm *pp_gmtime(const time_t *t, struct tm *out) { return gmtime_s(out, t) ? nullptr : out; }

#else

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0 /* macOS: SIGPIPE is ignored by the programs instead */
#endif

inline int pp_rename(const char *from, const char *to) { return rename(from, to); }
inline struct tm *pp_gmtime(const time_t *t, struct tm *out) { return gmtime_r(t, out); }
inline void pp_closesocket(int s) { close(s); }
inline int pp_nonblocking(int s)
{
    int flags = fcntl(s, F_GETFL, 0);
    return flags < 0 || fcntl(s, F_SETFL, flags | O_NONBLOCK) || fcntl(s, F_SETFD, FD_CLOEXEC) ? -1 : 0;
}
inline int pp_poll(struct pollfd *fds, size_t n, int ms) { return poll(fds, n, ms); }
typedef struct pollfd pp_pollfd;
inline pp_pollfd pp_pollin(int s) { return { s, POLLIN, 0 }; }

inline int pp_tty_in() { return open("/dev/tty", O_RDWR); }
inline int pp_tty_out() { return open("/dev/tty", O_WRONLY); }
inline bool pp_echo(int fd, bool on)
{
    struct termios t;
    if (tcgetattr(fd, &t))
        return false;
    if (on)
        t.c_lflag |= ECHO;
    else
        t.c_lflag &= ~(tcflag_t)ECHO;
    return tcsetattr(fd, TCSAFLUSH, &t) == 0;
}

#endif
#endif
