// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// The host's side of a fileport (bsd_misc.cpp): the descriptor the sender keeps for it, how
// another process takes it over, and the limit on open files that both need. Nothing of the
// guest's here, so that tests/host/fileporttest.cpp runs the same code on any Linux.
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cstdio>

#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif
#ifndef SYS_pidfd_getfd
#define SYS_pidfd_getfd 438
#endif

namespace idroid::fileport {

// Where the kept descriptors start: above what a guest program numbers itself.
inline constexpr int kFirstFd = 2000;
// The limit Android's init gives every app.
inline constexpr rlim_t kOpenFiles = 32768;

// Raises the limit on open files to kOpenFiles, or as far as this process may. Linux gives
// its first process 1024 (4096 at most), and Android's init raises that; where something else
// starts ikernel, keep() below fails with EINVAL without this, and so does every xpc_fd_create:
// chronod then cannot hand a widget extension the file its timeline goes into, and widgets are
// drawn without content. Guests never set the host's limit (bsd.cpp, B_setrlimit).
inline void raise_open_files(rlimit* was, rlimit* now) {
  *was = {};
  getrlimit(RLIMIT_NOFILE, was);
  *now = *was;
  if (was->rlim_cur >= kOpenFiles) return;
  rlimit want = {kOpenFiles, was->rlim_max > kOpenFiles ? was->rlim_max : kOpenFiles};
  if (setrlimit(RLIMIT_NOFILE, &want) != 0) {  // (only root raises the hard limit)
    want = {was->rlim_max, was->rlim_max};
    setrlimit(RLIMIT_NOFILE, &want);
  }
  getrlimit(RLIMIT_NOFILE, now);
}

// The sender's own duplicate of fd, kept for whoever receives the port. -1 and errno.
inline int keep(int fd) { return fcntl(fd, F_DUPFD_CLOEXEC, kFirstFd); }

// A descriptor of this process for another's: the same open file with pidfd_getfd (Linux 5.6),
// or, without it or where it is refused, the file opened again through /proc, which works for
// files but not for sockets. -1 and errno.
inline int take(int host_pid, int fd, bool pidfd = true) {
  int got = -1;
  if (pidfd) {
    int pfd = static_cast<int>(syscall(SYS_pidfd_open, host_pid, 0));
    if (pfd >= 0) {
      got = static_cast<int>(syscall(SYS_pidfd_getfd, pfd, fd, 0));
      close(pfd);
    }
  }
  if (got < 0) {
    char p[64];
    snprintf(p, sizeof p, "/proc/%d/fd/%d", host_pid, fd);
    got = open(p, O_RDWR);
    if (got < 0) got = open(p, O_RDONLY);
  }
  return got;
}

}  // namespace idroid::fileport
