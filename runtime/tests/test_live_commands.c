/* Unit test: live-command file parsing helpers + file polling (live_commands.c). */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "live_commands.h"

static int s_calls;
static char s_last[64];
static int s_quit_calls;

static int h_switch(const char *v, char *msg, size_t cap) {
    int b = psx_live_parse_bool(v);
    if (b < 0) return -1;
    s_calls++;
    snprintf(s_last, sizeof s_last, "%s", v);
    snprintf(msg, cap, "%s", b ? "ON" : "OFF");
    return 0;
}
static void h_quit(void) { s_quit_calls++; }

static void write_file(const char *p, const char *text, const char *mode) {
    FILE *f = fopen(p, mode);
    assert(f);
    fputs(text, f);
    fclose(f);
}

int main(int argc, char **argv) {
    char k[64], v[256];
    assert(psx_live_parse_line("", k, sizeof k, v, sizeof v) == 0);
    assert(psx_live_parse_line("   ", k, sizeof k, v, sizeof v) == 0);
    assert(psx_live_parse_line("# x=1", k, sizeof k, v, sizeof v) == 0);
    assert(psx_live_parse_line("quit", k, sizeof k, v, sizeof v) == 1 && !strcmp(k, "quit") && !v[0]);
    assert(psx_live_parse_line("  PSX_A = 0 ", k, sizeof k, v, sizeof v) == 1 && !strcmp(k, "PSX_A") && !strcmp(v, "0"));
    assert(psx_live_parse_line("mark=hold start", k, sizeof k, v, sizeof v) == 1 && !strcmp(v, "hold start"));
    assert(psx_live_parse_line("=1", k, sizeof k, v, sizeof v) == -1);
    char longkey[200]; memset(longkey, 'K', 199); longkey[199] = 0;
    assert(psx_live_parse_line(longkey, k, sizeof k, v, sizeof v) == -1);

    assert(psx_live_parse_bool("1") == 1 && psx_live_parse_bool("off") == 0 && psx_live_parse_bool("2") == -1);

    assert(psx_live_resume_offset(NULL, 0, "a\n", 2) == 0);
    assert(psx_live_resume_offset("a\n", 2, "a\nb\n", 4) == 2);
    assert(psx_live_resume_offset("a\n", 2, "c\nb\n", 4) == 0);
    assert(psx_live_resume_offset("a\nb\n", 4, "a\n", 2) == 0);

    /* File polling: append applies only new lines; partial lines wait. */
    const char *dir = argc > 1 ? argv[1] : ".";
    char path[1024];
    snprintf(path, sizeof path, "%s/live_commands_test.txt", dir);
    write_file(path, "", "wb");
    static char envbuf[1100];
    snprintf(envbuf, sizeof envbuf, "PSX_LIVE_FILE=%s", path);
    putenv(envbuf);
    assert(psx_live_register("SW", h_switch) == 0);
    psx_live_set_quit_handler(h_quit);

    uint64_t t = 1000;
    psx_live_poll(t);                                   /* init + empty file */
    assert(s_calls == 0);
    write_file(path, "SW=1\nSW=0\n", "ab");
    psx_live_poll(t += 100);                            /* < 250 ms: not polled */
    assert(s_calls == 0);
    psx_live_poll(t += 300);
    assert(s_calls == 2 && !strcmp(s_last, "0"));
    write_file(path, "SW=1\nSW=", "ab");                /* one complete + one partial */
    psx_live_poll(t += 300);
    assert(s_calls == 3 && !strcmp(s_last, "1"));
    write_file(path, "0\r\nSW=bad\nnope=1\nquit\n", "ab");
    psx_live_poll(t += 300);
    assert(s_calls == 4 && !strcmp(s_last, "0"));       /* bad value + unknown key ignored */
    assert(s_quit_calls == 1);
    psx_live_poll(t += 300);                            /* unchanged: nothing */
    assert(s_calls == 4 && s_quit_calls == 1);
    write_file(path, "SW=on\n", "wb");                  /* rewritten: applies from start */
    psx_live_poll(t += 300);
    assert(s_calls == 5 && !strcmp(s_last, "on"));
    remove(path);
    /* psx_live_apply: the same handler from code, no file involved */
    assert(psx_live_apply("SW", "1", NULL, 0) == 0 && s_calls == 6 && !strcmp(s_last, "1"));
    assert(psx_live_apply("SW", "bad", NULL, 0) == -1 && s_calls == 6);
    assert(psx_live_apply("NOPE", "1", NULL, 0) == -2 && s_calls == 6);
    printf("live_commands_test OK\n");
    return 0;
}
