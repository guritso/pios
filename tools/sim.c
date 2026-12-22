#include "pios.h"
#include "pios/storage.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

static uint8_t response[240], length;
int remote_send(const uint8_t *data, unsigned n)
{
    memcpy(response, data, n);
    length = n;
    return 1;
}
void radio(void) {}
void keyboard(void) {}
void refresh(void) {}
void output(const char *s) { (void)s; }
void brightness(unsigned n) { (void)n; }

int main(int argc, char **argv)
{
    char line[512], reply[MSG];
    struct timespec start, now;
    timespec_get(&start, TIME_UTC);
    if (argc == 2 && !strcmp(argv[1], "--wire")) {
        uint8_t secret[32], in[240], n;
        if (fread(secret, 1, 32, stdin) != 32)
            return 1;
        remote_init(secret);
        while (fread(&n, 1, 1, stdin) == 1 && n <= 240 && fread(in, 1, n, stdin) == n) {
            length = 0;
            remote_enqueue(in, n);
            schedule(uptime_ms + 5);
            putchar(length);
            fwrite(response, 1, length, stdout);
            fflush(stdout);
            if (shutdown_pending)
                break;
        }
        return 0;
    }
    while (!shutdown_pending) {
        printf("pios$ ");
        fflush(stdout);
        if (!fgets(line, sizeof line, stdin))
            break;
        line[strcspn(line, "\r\n")] = 0;
        timespec_get(&now, TIME_UTC);
        schedule((now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000);
        shell(TTY_LOCAL, line, reply);
        if (*reply) puts(reply);
        if (copy_busy()) {
            while (copy_busy())
                schedule(uptime_ms + 1);
            copy_status(reply);
            puts(reply);
        }
    }
}
