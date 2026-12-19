#define main vita_main
#include "tools/vita.c"
#undef main

int main(int argc, char **argv)
{
    if (argc != 4 || sodium_init() < 0) return 1;
    linkfd = atoi(argv[1]);
    bt_login(argv[2]);
    if (strcmp(request("pwd"), "/root")) fail(response);
    if (!strcmp(argv[3], "save")) {
        if (strcmp(request("write note persisted"), "OK")) fail(response);
    } else if (strcmp(request("cat note"), "persisted")) fail(response);
    if (!strstr(request("net"), "Gateway offline")) fail(response);
    if (strcmp(request("@pty 00180050"), "OK")) fail(response);
    if (*request("@io") != '+') fail(response);
    if (strcmp(request("@close"), "OK")) fail(response);
    return 0;
}
