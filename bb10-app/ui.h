/* SPDX-License-Identifier: MIT */
/* Start Linux app: state and screens. No phone calls in here: main.c feeds it the
 * script's lines, time and input, and the host test (test/uitest.c) does the same. */
#ifndef UI_H
#define UI_H
#include <stdint.h>

enum ui_state { UI_HOME, UI_RUN, UI_COUNTDOWN, UI_FIRED, UI_CHECKED, UI_FAILED };
enum ui_do { DO_NONE, DO_CHECK, DO_START, DO_CANCEL, DO_FIRE };

#define UI_COUNTDOWN_MS 5000

void ui_init(int w, int h);
void ui_time(long now_ms);
void ui_line(const char *line);          /* one line of start-linux.sh */
void ui_ended(void);                     /* the script ended without saying why */
void ui_left(void);                      /* the app is no longer in front */
void ui_tap(int x, int y);
void ui_back(void);                      /* back gesture or key */
void ui_enter(void);                     /* Enter key: the main button */
enum ui_do ui_take(void);                /* what main.c has to do now */
enum ui_state ui_state_now(void);
const char *ui_error(void);
int ui_dirty(void);
void ui_draw(uint32_t *px, int stride);  /* stride in pixels */
int ui_find(const char *label, int *x, int *y);   /* test: centre of a drawn button */
#endif
