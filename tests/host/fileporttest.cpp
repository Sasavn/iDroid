// SPDX-License-Identifier: GPL-3.0-or-later

// The host's side of fileports (kernel/fileport_fd.h), as chronod uses them for a widget's
// timeline: it makes a file, opens it once for writing and once for reading, sends the first
// to the widget's extension, which writes the archive, and reads it through the second.
// With the limit on open files Linux gives its first process (1024, 4096 at most), under which
// nothing could be sent, and after raise_open_files; as root, and as a user who may not raise
// the hard limit; taken over with pidfd_getfd and, as on Linux before 5.6, without it.
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../../kernel/fileport_fd.h"

using namespace idroid;

namespace {

int g_fails;

void check(bool ok, const char* what) {
  printf("  %-66s %s\n", what, ok ? "ok" : "FAIL");
  if (!ok) ++g_fails;
}

constexpr size_t kArchive = 40000;  // over 32 KB: SwiftUI's reader maps such a file

// One archive through a port: the sender is this process, the extension a child of it.
bool send_archive(bool pidfd) {
  const char* tmp = getenv("TMPDIR");
  if (!tmp) tmp = access("/data/local/tmp", W_OK) == 0 ? "/data/local/tmp" : "/tmp";
  char path[256];
  snprintf(path, sizeof path, "%s/fileporttest.XXXXXX", tmp);
  int made = mkstemp(path);
  if (made < 0) return false;
  close(made);
  int w = open(path, O_WRONLY), r = open(path, O_RDONLY);
  int kept = fileport::keep(w);
  bool ok = kept >= fileport::kFirstFd;
  if (ok) {
    const int sender = getpid();
    pid_t child = fork();
    if (child == 0) {
      close(kept);  // (the other process has none of these)
      close(w);
      close(r);
      int fd = fileport::take(sender, kept, pidfd);
      if (fd < 0) _exit(1);
      char part[1000];
      memset(part, 'a', sizeof part);
      for (size_t n = 0; n < kArchive; n += sizeof part)
        if (write(fd, part, sizeof part) != static_cast<ssize_t>(sizeof part)) _exit(2);
      _exit(0);
    }
    int st = -1;
    waitpid(child, &st, 0);
    ok = st == 0 && lseek(r, 0, SEEK_END) == static_cast<off_t>(kArchive);
    if (ok) {
      void* m = mmap(nullptr, kArchive, PROT_READ, MAP_PRIVATE, r, 0);
      ok = m != MAP_FAILED && static_cast<char*>(m)[0] == 'a' && static_cast<char*>(m)[kArchive - 1] == 'a';
      if (m != MAP_FAILED) munmap(m, kArchive);
    }
    close(kept);
  }
  close(w);
  close(r);
  unlink(path);
  return ok;
}

void run(const char* who) {
  printf("%s:\n", who);
  rlimit was, now;
  getrlimit(RLIMIT_NOFILE, &now);
  check(now.rlim_cur == 1024 && now.rlim_max == 4096, "the limit is the first process's: 1024, 4096 at most");
  errno = 0;
  check(fileport::keep(0) < 0 && errno == EINVAL, "with it no descriptor can be kept (EINVAL)");
  check(!send_archive(true), "and no archive arrives");
  fileport::raise_open_files(&was, &now);
  const rlim_t want = geteuid() == 0 ? fileport::kOpenFiles : 4096;
  check(was.rlim_cur == 1024 && now.rlim_cur == want, "the limit is raised as far as it may be");
  check(send_archive(true), "an archive arrives (pidfd_getfd, where there is one)");
  check(send_archive(false), "an archive arrives (through /proc, as on Linux 4.14)");
  const rlimit before = now;
  fileport::raise_open_files(&was, &now);
  check(now.rlim_cur == before.rlim_cur && now.rlim_max == before.rlim_max, "raising it again changes nothing");
}

void in_child(const char* who, bool drop) {
  fflush(stdout);
  pid_t child = fork();
  if (child == 0) {
    const rlimit first = {1024, 4096};
    if (setrlimit(RLIMIT_NOFILE, &first) != 0) _exit(100);
    if (drop && (setgid(65534) != 0 || setuid(65534) != 0)) _exit(101);
    // setuid closes /proc/PID/fd even to the same user until the next exec; a program started
    // as that user, as an app is, has it open.
    if (drop) prctl(PR_SET_DUMPABLE, 1);
    run(who);
    fflush(stdout);
    _exit(g_fails);
  }
  int st = -1;
  waitpid(child, &st, 0);
  if (st != 0) ++g_fails;
}

}  // namespace

int main() {
  if (geteuid() == 0) {
    in_child("root", false);
    in_child("a user", true);
  } else {
    in_child("a user", false);
  }
  printf("fileporttest: %s\n", g_fails ? "FAILED" : "all ok");
  return g_fails ? 1 : 0;
}
