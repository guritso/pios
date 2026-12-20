/* Unprivileged virtual Ethernet gateway for the ARM integration test only. */
#include <arpa/inet.h>
#include <poll.h>
#include <slirp/libslirp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
static struct pollfd fds[64];
static unsigned nfds;
static int add(int fd, int e, void *arg)
{
    (void)arg;
    if (nfds >= 64)
        abort();
    fds[nfds] =
        (struct pollfd){fd,
                        ((e & SLIRP_POLL_IN) ? POLLIN : 0) | ((e & SLIRP_POLL_OUT) ? POLLOUT : 0) |
                            ((e & SLIRP_POLL_PRI) ? POLLPRI : 0),
                        0};
    return nfds++;
}
static int events(int i, void *arg)
{
    (void)arg;
    int e = fds[i].revents;
    return ((e & POLLIN) ? SLIRP_POLL_IN : 0) | ((e & POLLOUT) ? SLIRP_POLL_OUT : 0) |
           ((e & POLLERR) ? SLIRP_POLL_ERR : 0) | ((e & POLLHUP) ? SLIRP_POLL_HUP : 0) |
           ((e & POLLPRI) ? SLIRP_POLL_PRI : 0);
}
static ssize_t output(const void *p, size_t n, void *arg)
{
    (void)arg;
    return send(0, p, n, MSG_NOSIGNAL);
}
static int64_t clock_ns(void *arg)
{
    (void)arg;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}
static void noop(int fd, void *arg)
{
    (void)fd;
    (void)arg;
}
static void notify(void *arg) { (void)arg; }
static void error(const char *msg, void *arg)
{
    (void)arg;
    fprintf(stderr, "%s\n", msg);
}
int main(int argc, char **argv)
{
    int ready = argc == 3 && !strcmp(argv[2], "--ready");
    if (argc != 2 && !ready)
        return 1;
    SlirpConfig cfg = {.version = 1, .in_enabled = true};
    inet_pton(AF_INET, "10.0.2.0", &cfg.vnetwork);
    inet_pton(AF_INET, "255.255.255.0", &cfg.vnetmask);
    inet_pton(AF_INET, "10.0.2.2", &cfg.vhost);
    inet_pton(AF_INET, "10.0.2.3", &cfg.vnameserver);
    inet_pton(AF_INET, "10.0.2.15", &cfg.vdhcp_start);
    SlirpCb cb = {.send_packet = output,
                  .clock_get_ns = clock_ns,
                  .guest_error = error,
                  .register_poll_fd = noop,
                  .unregister_poll_fd = noop,
                  .notify = notify};
    Slirp *net = slirp_new(&cfg, &cb, NULL);
    struct in_addr host = {htonl(INADDR_LOOPBACK)};
    if (!net || slirp_add_hostfwd(net, 0, host, atoi(argv[1]), cfg.vdhcp_start, 22))
        return 2;
    if (ready) {
        puts("READY");
        fflush(stdout);
    }
    for (;;) {
        uint32_t timeout = 50;
        nfds = 0;
        add(0, SLIRP_POLL_IN, NULL);
        slirp_pollfds_fill_socket(net, &timeout, add, NULL);
        int rc = poll(fds, nfds, timeout);
        slirp_pollfds_poll(net, rc < 0, events, NULL);
        if (fds[0].revents) {
            uint8_t frame[1600];
            int n = recv(0, frame, sizeof frame, 0);
            if (n <= 0)
                break;
            slirp_input(net, frame, n);
        }
    }
    slirp_cleanup(net);
    return 0;
}
