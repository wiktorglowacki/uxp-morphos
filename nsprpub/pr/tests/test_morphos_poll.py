#!/usr/bin/env python3
"""Exercise the actual select-backed poll with distinct socket/file tables."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'src/md/unix/unix.c').read_text()
start = source.index('int poll(struct pollfd *filedes, unsigned long nfds, int timeout)')
body = source[start:source.index('#endif /* _PR_NEED_FAKE_POLL */', start)]
harness = r'''
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <sys/select.h>
#include <sys/socket.h>
typedef int PRBool;
typedef int _PRSockLen_t;
#define PR_FALSE 0
#define PR_TRUE 1
#define PR_ASSERT(x) assert(x)
static int error, selects, files, sockets, infinite;
static long millis;
static int fake_select(int n, fd_set* r, fd_set* w, fd_set* e, struct timeval* t) {
    (void)n; ++selects; infinite = !t;
    millis = t ? t->tv_sec * 1000 + t->tv_usec / 1000 : -1;
    if (error) { errno = error; return -1; }
    int ready = FD_ISSET(7, w);
    FD_ZERO(r); FD_ZERO(w); FD_ZERO(e);
    if (ready) FD_SET(7, w);
    return ready;
}
static int fake_fcntl(int fd, int command, int arg) {
    assert(command == F_GETFL && arg == 0); ++files;
#ifdef MORPHOS
    /* A libc file occupies number 9; the valid socket 7 has no libc entry. */
    if (fd == 9) return 0;
#else
    if (fd == 7) return 0;
#endif
    errno = EBADF; return -1;
}
static int fake_getsockopt(int fd, int level, int option, void* value, int* length) {
    assert(level == SOL_SOCKET && option == SO_TYPE && *length == sizeof(int));
    ++sockets;
    if (fd == 7) { *(int*)value = SOCK_STREAM; return 0; }
    errno = EBADF; return -1;
}
#define select fake_select
#define fcntl fake_fcntl
#define getsockopt fake_getsockopt
#define poll tested_poll
''' + body + r'''
int main(void) {
    struct pollfd fds[] = {{7,POLLIN,0},{9,POLLIN,0},{-1,POLLIN,99}};
    unsigned checks = 0;
    error = EBADF;
    assert(tested_poll(fds,3,1501) == 1);
    assert(fds[0].revents == 0 && fds[1].revents == POLLNVAL && fds[2].revents == 0);
    assert(millis == 1501 && !infinite); ++checks;
#ifdef MORPHOS
    assert(sockets == 2 && files == 0);
#else
    assert(files == 2 && sockets == 0);
#endif
    ++checks;
    fds[0].fd = 8;
    assert(tested_poll(fds,3,-1) == 2 && infinite);
    assert(fds[0].revents == POLLNVAL && fds[1].revents == POLLNVAL); ++checks;
    fds[0] = (struct pollfd){7,POLLOUT,0};
    error = 0;
    assert(tested_poll(fds,1,0) == 1 && fds[0].revents == POLLOUT && millis == 0); ++checks;
    fds[0] = (struct pollfd){7,POLLIN,0};
    assert(tested_poll(fds,1,250) == 0 && fds[0].revents == 0 && millis == 250); ++checks;
    int oldFiles = files, oldSockets = sockets;
    error = EINTR;
    assert(tested_poll(fds,1,250) == -1 && errno == EINTR);
    assert(files == oldFiles && sockets == oldSockets); ++checks;
    int oldSelects = selects;
    assert(tested_poll(fds,1,-2) == -1 && errno == EINVAL && selects == oldSelects); ++checks;
    /* Keep both stand-ins checked by the compiler in either platform arm. */
    (void)fake_fcntl; (void)fake_getsockopt;
    printf("actual poll socket/file-table, readiness, timeout and error controls: %u PASS\n", checks);
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='morphos-poll-') as directory:
    p = Path(directory)
    (p / 'check.c').write_text(harness)
    for flags in ([], ['-DMORPHOS']):
        subprocess.run(['cc', '-std=gnu99', '-Wall', '-Wextra', '-Werror',
                        '-Wno-sign-compare', *flags,
                        str(p / 'check.c'), '-o', str(p / 'check')], check=True)
        subprocess.run([str(p / 'check')], check=True)
