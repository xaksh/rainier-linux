/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfx.h"
#include "ui.h"

#define BG    RGB(16, 20, 26)
#define PANEL RGB(30, 37, 47)
#define TEXT  RGB(238, 242, 246)
#define MUTED RGB(160, 172, 186)
#define GO    RGB(46, 184, 114)
#define GOTXT RGB(8, 26, 16)
#define BAD   RGB(240, 110, 100)

static const char *const STEPS[] = { "Find Linux on the card", "Prepare the tools", "Reserve memory",
                                     "Wait for the watchdog", "Start Linux" };
#define NSTEP 5

static int W, H, dirty = 1, step, left, checking;
static long now, fire_at;
static enum ui_state st;
static enum ui_do todo;
static char error[160];

static struct { char label[32]; int x, y, w, h; enum ui_do act; } btn[3];
static int nbtn;

void ui_init(int w, int h) { W = w; H = h; st = UI_HOME; todo = DO_NONE; dirty = 1; }
enum ui_state ui_state_now(void) { return st; }
const char *ui_error(void) { return error; }
int ui_dirty(void) { return dirty; }
enum ui_do ui_take(void) { enum ui_do d = todo; todo = DO_NONE; return d; }

static int busy(void) { return st == UI_RUN || st == UI_COUNTDOWN; }

static void fail(const char *why)
{
    snprintf(error, sizeof error, "%s", why);
    st = UI_FAILED;
    dirty = 1;
}

static void begin(enum ui_do what)
{
    checking = what == DO_CHECK;
    step = 0;
    left = -1;
    error[0] = 0;
    st = UI_RUN;
    todo = what;
    dirty = 1;
}

static void cancel(const char *why)
{
    if (!busy()) return;
    todo = DO_CANCEL;
    fail(why);
}

void ui_time(long now_ms)
{
    long before = now;
    now = now_ms;
    if (st != UI_COUNTDOWN) return;
    if (now >= fire_at) { st = UI_FIRED; todo = DO_FIRE; dirty = 1; }
    else if ((fire_at - now) / 1000 != (fire_at - before) / 1000) dirty = 1;
}

void ui_line(const char *l)
{
    if (strncmp(l, "Q5|", 3) != 0) return;
    l += 3;
    if (st != UI_RUN && !(st == UI_FIRED && !strncmp(l, "FAIL|", 5))) return;
    dirty = 1;
    if (!strncmp(l, "STEP|", 5)) { step = atoi(l + 5); left = -1; }
    else if (!strncmp(l, "LEFT|", 5)) left = atoi(l + 5);
    else if (!strncmp(l, "FAIL|", 5)) fail(l + 5);
    else if (!strcmp(l, "CHECKED")) st = UI_CHECKED;
    else if (!strcmp(l, "READY")) { st = UI_COUNTDOWN; fire_at = now + UI_COUNTDOWN_MS; }
}

void ui_ended(void)
{
    if (st == UI_RUN && step == 0) fail("No root access. The app needs a phone rooted with AutoRoot.");
    else if (busy() || st == UI_FIRED) fail("The start script stopped early. Try again.");
}

void ui_left(void) { cancel("Stopped, because the app was not in front any more."); }

void ui_back(void) { if (st == UI_FAILED || st == UI_CHECKED) { st = UI_HOME; dirty = 1; } }

static void press(enum ui_do act)
{
    if (act == DO_CANCEL) cancel("Cancelled. BB10 stays on.");
    else if (act == DO_CHECK || act == DO_START) begin(act);
    else ui_back();
}

void ui_tap(int x, int y)
{
    for (int i = 0; i < nbtn; i++)
        if (x >= btn[i].x && x < btn[i].x + btn[i].w && y >= btn[i].y && y < btn[i].y + btn[i].h) {
            press(btn[i].act);
            return;
        }
}

/* Enter never cancels: only the first button of the home and result screens */
void ui_enter(void) { if (!busy() && st != UI_FIRED && nbtn > 0) press(btn[0].act); }

int ui_find(const char *label, int *x, int *y)
{
    for (int i = 0; i < nbtn; i++)
        if (!strcmp(btn[i].label, label)) { *x = btn[i].x + btn[i].w / 2; *y = btn[i].y + btn[i].h / 2; return 1; }
    return 0;
}

static void button(canvas_t *c, int y, int h, const char *label, int strong, enum ui_do act)
{
    int x = 40, w = W - 80;
    gfx_round(c, x, y, w, h, 14, strong ? GO : PANEL, 0);
    gfx_text(c, &F_TITLE, x + (w - gfx_text_width(&F_TITLE, label)) / 2, y + h / 2 + 12, strong ? GOTXT : TEXT, label);
    snprintf(btn[nbtn].label, sizeof btn[nbtn].label, "%s", label);
    btn[nbtn].x = x; btn[nbtn].y = y; btn[nbtn].w = w; btn[nbtn].h = h; btn[nbtn].act = act;
    nbtn++;
}

static void steps(canvas_t *c)
{
    for (int i = 0; i < NSTEP; i++) {
        int y = 150 + i * 56, n = i + 1, last = checking && n == NSTEP;
        uint32_t col = n <= step ? TEXT : MUTED;
        if (last) continue;   /* a check never starts Linux */
        if (n < step) gfx_text(c, &F_BODYB, 44, y, GO, "\xe2\x9c\x93");
        else gfx_circle(c, 56, y - 10, 9, n == step ? GO : PANEL);
        gfx_text(c, n == step ? &F_BODYB : &F_BODY, 92, y, col, STEPS[i]);
    }
    if (step == 4 && left >= 0) {
        char t[16];
        snprintf(t, sizeof t, "%d:%02d", left / 60, left % 60);
        gfx_text(c, &F_BODYB, W - 40 - gfx_text_width(&F_BODYB, t), 150 + 3 * 56, TEXT, t);
    }
}

void ui_draw(uint32_t *px, int stride)
{
    canvas_t cv = { px, W, H, stride }, *c = &cv;
    char t[64];
    int by = H - 40;

    dirty = 0;
    nbtn = 0;
    gfx_fill(c, 0, 0, W, H, BG);
    if (st == UI_FIRED) {
        gfx_text(c, &F_HEAD, 40, 320, TEXT, "Starting Linux");
        gfx_wrap(c, &F_BODY, 40, 376, W - 80, 40, MUTED, "The screen changes in a few seconds.", 0);
        return;
    }
    gfx_text(c, &F_HEAD, 40, 80, TEXT, st == UI_FAILED ? "Linux did not start" : st == UI_CHECKED ? "Ready for Linux" :
             st == UI_HOME ? "Start Linux" : checking ? "Checking" : "Getting ready");
    switch (st) {
    case UI_HOME:
        gfx_wrap(c, &F_BODY, 40, 150, W - 80, 40, TEXT, "This closes BB10 and starts Linux from the microSD card. "
                 "Save your work first.", 0);
        gfx_wrap(c, &F_BODY, 40, 290, W - 80, 40, MUTED, "It can take up to 8 minutes, because it has to wait for "
                 "BB10's watchdog timer. To come back to BB10, restart the phone.", 0);
        button(c, by - 210, 110, "Start Linux", 1, DO_START);
        button(c, by - 84, 84, "Check only", 0, DO_CHECK);
        break;
    case UI_RUN:
        steps(c);
        gfx_wrap(c, &F_BODY, 40, 470, W - 80, 40, MUTED, checking ? "Keep this app open. BB10 stays on after the check." :
                 "Keep this app open. Linux starts by itself when the wait is over.", 0);
        button(c, by - 84, 84, "Cancel", 0, DO_CANCEL);
        break;
    case UI_COUNTDOWN:
        steps(c);
        snprintf(t, sizeof t, "Starting in %ld", (fire_at - now + 999) / 1000);
        gfx_text(c, &F_TITLE, 40, 490, TEXT, t);
        button(c, by - 84, 84, "Cancel", 0, DO_CANCEL);
        break;
    case UI_CHECKED:
        gfx_wrap(c, &F_BODY, 40, 150, W - 80, 40, TEXT, "Every check passed. Linux was not started.", 0);
        button(c, by - 210, 110, "Start Linux", 1, DO_START);
        button(c, by - 84, 84, "Back", 0, DO_NONE);
        break;
    case UI_FAILED:
        gfx_wrap(c, &F_BODY, 40, 150, W - 80, 40, BAD, error, 5);
        gfx_wrap(c, &F_BODY, 40, 370, W - 80, 40, MUTED, "BB10 is still running.", 0);
        button(c, by - 84, 84, "Back", 0, DO_NONE);
        break;
    default:
        break;
    }
}
