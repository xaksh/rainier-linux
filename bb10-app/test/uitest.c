/* SPDX-License-Identifier: MIT */
/* Host test of ui.c. usage: uitest <folder for the pictures> */
#include <stdio.h>
#include <string.h>
#include "../ui.h"

static uint32_t fb[720 * 720];
static int bad;
static long t = 1000;
static const char *dir;
#define OK(c, what) do { int r_ = (c); printf("  %s %s\n", r_ ? "PASS" : "FAIL", what); if (!r_) bad++; } while (0)

static void shot(const char *name)
{
    char p[512];
    ui_draw(fb, 720);
    snprintf(p, sizeof p, "%s/%s.ppm", dir, name);
    FILE *f = fopen(p, "wb");
    if (!f) { bad++; return; }
    fprintf(f, "P6\n720 720\n255\n");
    for (int i = 0; i < 720 * 720; i++) { fputc(fb[i] >> 16 & 255, f); fputc(fb[i] >> 8 & 255, f); fputc(fb[i] & 255, f); }
    fclose(f);
}
static int tap(const char *label)
{
    int x, y;
    ui_draw(fb, 720);
    if (!ui_find(label, &x, &y)) return 0;
    ui_tap(x, y);
    return 1;
}
static void to_ready(void)
{
    ui_line("Q5|STEP|1"); ui_line("Q5|STEP|2"); ui_line("Q5|STEP|3"); ui_line("Q5|STEP|4");
    ui_line("Q5|LEFT|300"); ui_line("Q5|STEP|5"); ui_line("Q5|READY");
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    dir = argv[1];
    ui_init(720, 720);
    ui_time(t);
    shot("1-home");
    OK(tap("Start Linux") && ui_take() == DO_START, "Start Linux starts the script");
    ui_line("Q5|STEP|4"); ui_line("  detail"); ui_line("Q5|LEFT|437");
    shot("2-wait");
    OK(tap("Cancel") && ui_take() == DO_CANCEL && ui_state_now() == UI_FAILED, "Cancel during the wait");
    ui_line("Q5|READY"); ui_time(t += 20000);
    OK(ui_take() == DO_NONE && ui_state_now() == UI_FAILED, "a late READY after a cancel never fires");
    OK(tap("Back") && ui_state_now() == UI_HOME, "Back");

    ui_draw(fb, 720);
    ui_enter();
    OK(ui_take() == DO_START, "Enter starts");
    to_ready();
    ui_time(t += UI_COUNTDOWN_MS - 1);
    OK(ui_take() == DO_NONE && ui_state_now() == UI_COUNTDOWN, "no fire before the countdown ends");
    shot("3-countdown");
    ui_enter();
    OK(ui_state_now() == UI_COUNTDOWN, "Enter does not cancel");
    ui_left();
    ui_time(t += 60000);
    OK(ui_take() == DO_CANCEL && ui_take() == DO_NONE && ui_state_now() == UI_FAILED, "leaving the app cancels and never fires");
    ui_back();

    tap("Start Linux"); ui_take(); to_ready();
    ui_time(t += UI_COUNTDOWN_MS);
    OK(ui_take() == DO_FIRE && ui_state_now() == UI_FIRED, "fires once after the countdown");
    ui_time(t += 1000);
    OK(ui_take() == DO_NONE, "and only once");
    shot("4-starting");
    ui_left();
    OK(ui_state_now() == UI_FIRED && ui_take() == DO_NONE, "leaving after the fire changes nothing");
    ui_line("Q5|FAIL|Linux did not start: REFUSED-TZ-COUNTER");
    OK(ui_state_now() == UI_FAILED, "a refusal by the loader is shown");
    ui_ended();
    OK(strstr(ui_error(), "REFUSED-TZ-COUNTER") != NULL, "and stays shown when the script ends");
    shot("5-refused");
    ui_back();

    ui_draw(fb, 720);
    OK(tap("Check only") && ui_take() == DO_CHECK, "Check only");
    ui_line("Q5|STEP|4"); ui_line("Q5|LEFT|9"); shot("6-checking");
    ui_line("Q5|CHECKED"); ui_ended();
    OK(ui_state_now() == UI_CHECKED && ui_take() == DO_NONE, "a check ends without firing");
    shot("7-checked");
    ui_back(); tap("Start Linux"); ui_take(); ui_ended();
    OK(strstr(ui_error(), "root") != NULL, "no root access is named");
    shot("8-noroot");
    printf("uitest bad=%d\n", bad);
    return bad != 0;
}
