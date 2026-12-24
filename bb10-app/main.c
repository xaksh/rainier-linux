/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Start Linux app: window, input and the root script.
 *
 * The app itself has no special rights. When asked to start, it runs AutoRoot's
 * /base/bin/__root, a root shell that reads commands from standard input, sends it
 * start-linux.sh and reads the "Q5|..." lines it prints. Closing the pipe stops the
 * script; "fire" is only sent while this app is in front and its screen is lit.
 *
 * The window and input code follows bb2droid's boot chooser app
 * (bb10/boot-chooser-app/main.c, Copyright The bb2droid Authors, Apache-2.0),
 * changed for this app. See NOTICE and LICENSE-Apache-2.0.txt.
 * libscreen and libbps are loaded with dlopen, so the program links only libc.
 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/keycodes.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <screen/screen.h>
#include <bps/bps.h>
#include <bps/event.h>
#include <bps/navigator.h>
#include <bps/screen.h>
#include "ui.h"

#define ROOT_SHELL "/base/bin/__root"
#define SCRIPT "app/native/start-linux.sh"

static FILE *logf;
static void note(const char *fmt, ...)
{
    va_list ap;
    if (!logf) return;
    va_start(ap, fmt);
    fprintf(logf, "%ld ", (long)time(NULL));
    vfprintf(logf, fmt, ap);
    fputc('\n', logf);
    fflush(logf);
    va_end(ap);
}

static long mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* ------------------------------------------------------------ the root script */
static pid_t child = -1;
static int to_child = -1, from_child = -1;
static char out_buf[32768];      /* script and commands not sent yet */
static int out_len, out_off;
static char line[512];
static int line_len;

static void script_stop(void)
{
    if (to_child >= 0) close(to_child);
    if (from_child >= 0) close(from_child);
    to_child = from_child = -1;
    out_len = out_off = 0;
}

static void script_send(void)
{
    while (to_child >= 0 && out_off < out_len) {
        int n = (int)write(to_child, out_buf + out_off, out_len - out_off);
        if (n <= 0) {
            if (n < 0 && errno != EAGAIN && errno != EINTR) { note("write to root shell errno=%d", errno); out_off = out_len; }
            return;
        }
        out_off += n;
    }
}

static int script_start(const char *mode)
{
    char dir[256];
    int in[2], out[2], fd, n;

    script_stop();
    if (!getcwd(dir, sizeof dir) || strchr(dir, '\'')) return -1;
    if ((fd = open(SCRIPT, O_RDONLY)) < 0) { note("open script errno=%d", errno); return -1; }
    n = (int)read(fd, out_buf, sizeof out_buf - 512);
    close(fd);
    if (n <= 0 || n == (int)sizeof out_buf - 512) { note("script length %d", n); return -1; }
    out_len = n + snprintf(out_buf + n, 512, "\nq5_main %s '%s/app/native'\n", mode, dir);
    out_off = line_len = 0;
    if (pipe(in) != 0) return -1;
    if (pipe(out) != 0) { close(in[0]); close(in[1]); return -1; }
    child = fork();
    if (child == 0) {
        signal(SIGPIPE, SIG_DFL);   /* a closed pipe has to end the script */
        dup2(in[0], 0);
        dup2(out[1], 1);
        dup2(out[1], 2);
        for (fd = 3; fd < 256; fd++) close(fd);
        execl(ROOT_SHELL, ROOT_SHELL, (char *)NULL);
        _exit(127);
    }
    close(in[0]);
    close(out[1]);
    to_child = in[1];
    from_child = out[0];
    if (child < 0) { note("fork errno=%d", errno); script_stop(); return -1; }
    fcntl(to_child, F_SETFL, O_NONBLOCK);
    fcntl(from_child, F_SETFL, O_NONBLOCK);
    note("script %s pid=%d", mode, (int)child);
    return 0;
}

static void script_read(void)
{
    char buf[1024];
    int n;

    while (from_child >= 0 && (n = (int)read(from_child, buf, sizeof buf)) != 0) {
        if (n < 0) {
            if (errno == EAGAIN || errno == EINTR) return;
            break;
        }
        for (int i = 0; i < n; i++) {
            if (buf[i] == '\n') {
                line[line_len] = 0;
                line_len = 0;
                if (strncmp(line, "Q5|LEFT|", 8) != 0) note("< %s", line);
                ui_line(line);
            } else if (line_len < (int)sizeof line - 1) line[line_len++] = buf[i];
        }
    }
    if (from_child >= 0) { note("script ended"); script_stop(); ui_ended(); }
}

static void act(void)
{
    enum ui_do what = ui_take();
    if (what == DO_CHECK || what == DO_START) {
        if (script_start(what == DO_CHECK ? "check" : "go") != 0) ui_ended();
    } else if (what == DO_CANCEL) {
        note("cancel: %s", ui_error());
        script_stop();
    } else if (what == DO_FIRE) {
        note("fire");
        memcpy(out_buf, "fire\n", 5);
        out_len = 5;
        out_off = 0;
    }
    script_send();
}

/* ------------------------------------------------------------ libscreen, libbps */
static struct {
    __typeof__(&screen_create_context) create_context;
    __typeof__(&screen_create_window) create_window;
    __typeof__(&screen_set_window_property_iv) set_window_property_iv;
    __typeof__(&screen_get_window_property_iv) get_window_property_iv;
    __typeof__(&screen_get_window_property_pv) get_window_property_pv;
    __typeof__(&screen_create_window_buffers) create_window_buffers;
    __typeof__(&screen_destroy_window_buffers) destroy_window_buffers;
    __typeof__(&screen_get_buffer_property_pv) get_buffer_property_pv;
    __typeof__(&screen_get_buffer_property_iv) get_buffer_property_iv;
    __typeof__(&screen_post_window) post_window;
    __typeof__(&screen_get_event_property_iv) get_event_property_iv;
} s;
static struct {
    __typeof__(&bps_initialize) initialize;
    __typeof__(&bps_get_event) get_event;
    __typeof__(&bps_event_get_domain) event_get_domain;
    __typeof__(&bps_event_get_code) event_get_code;
    __typeof__(&navigator_request_events) nav_request_events;
    __typeof__(&navigator_get_domain) nav_get_domain;
    __typeof__(&navigator_event_get_window_state) nav_window_state;
    __typeof__(&screen_request_events) scr_request_events;
    __typeof__(&screen_get_domain) scr_get_domain;
    __typeof__(&screen_event_get_event) scr_event_get_event;
} b;

static int load_libs(void)
{
    void *lib = dlopen("libscreen.so.1", RTLD_NOW), *bl = dlopen("libbps.so.3", RTLD_NOW);
    if (!lib || !bl) { note("dlopen: %s", dlerror()); return -1; }
#define LOAD(l, p, f, n) if (!(p.f = (__typeof__(p.f))dlsym(l, n))) { note("missing %s", n); return -1; }
    LOAD(lib, s, create_context, "screen_create_context")
    LOAD(lib, s, create_window, "screen_create_window")
    LOAD(lib, s, set_window_property_iv, "screen_set_window_property_iv")
    LOAD(lib, s, get_window_property_iv, "screen_get_window_property_iv")
    LOAD(lib, s, get_window_property_pv, "screen_get_window_property_pv")
    LOAD(lib, s, create_window_buffers, "screen_create_window_buffers")
    LOAD(lib, s, destroy_window_buffers, "screen_destroy_window_buffers")
    LOAD(lib, s, get_buffer_property_pv, "screen_get_buffer_property_pv")
    LOAD(lib, s, get_buffer_property_iv, "screen_get_buffer_property_iv")
    LOAD(lib, s, post_window, "screen_post_window")
    LOAD(lib, s, get_event_property_iv, "screen_get_event_property_iv")
    LOAD(bl, b, initialize, "bps_initialize")
    LOAD(bl, b, get_event, "bps_get_event")
    LOAD(bl, b, event_get_domain, "bps_event_get_domain")
    LOAD(bl, b, event_get_code, "bps_event_get_code")
    LOAD(bl, b, nav_request_events, "navigator_request_events")
    LOAD(bl, b, nav_get_domain, "navigator_get_domain")
    LOAD(bl, b, nav_window_state, "navigator_event_get_window_state")
    LOAD(bl, b, scr_request_events, "screen_request_events")
    LOAD(bl, b, scr_get_domain, "screen_get_domain")
    LOAD(bl, b, scr_event_get_event, "screen_event_get_event")
#undef LOAD
    return 0;
}

/* ------------------------------------------------------------ window and input */
static screen_context_t ctx;
static screen_window_t win;
static int W = 720, H = 720;

static int make_window(void)
{
    int v, size[2] = {0, 0};
    if (s.create_context(&ctx, SCREEN_APPLICATION_CONTEXT) != 0) { note("create_context errno=%d", errno); return -1; }
    if (s.create_window(&win, ctx) != 0) { note("create_window errno=%d", errno); return -1; }
    v = SCREEN_USAGE_WRITE | SCREEN_USAGE_NATIVE;
    s.set_window_property_iv(win, SCREEN_PROPERTY_USAGE, &v);
    v = SCREEN_FORMAT_RGBX8888;
    s.set_window_property_iv(win, SCREEN_PROPERTY_FORMAT, &v);
    /* Linux inherits the screen as it is: it must not time out during the wait */
    v = SCREEN_IDLE_MODE_KEEP_AWAKE;
    if (s.set_window_property_iv(win, SCREEN_PROPERTY_IDLE_MODE, &v) != 0) note("keep awake errno=%d", errno);
    if (s.get_window_property_iv(win, SCREEN_PROPERTY_SIZE, size) == 0 && size[0] >= 320 && size[1] >= 320) {
        W = size[0];
        H = size[1];
    }
    size[0] = W; size[1] = H;
    s.set_window_property_iv(win, SCREEN_PROPERTY_BUFFER_SIZE, size);
    if (s.create_window_buffers(win, 2) != 0) { note("create_window_buffers errno=%d", errno); return -1; }
    note("window %dx%d", W, H);
    return 0;
}

static void present(void)
{
    screen_buffer_t buf[2] = {NULL, NULL};
    void *ptr = NULL;
    int stride = 0, rect[4] = {0, 0, W, H};
    static int which;
    if (s.get_window_property_pv(win, SCREEN_PROPERTY_RENDER_BUFFERS, (void **)buf) != 0 || !buf[0]) {
        s.destroy_window_buffers(win);   /* BB10 can take the buffers away: make new ones, draw next time */
        s.create_window_buffers(win, 2);
        note("render buffers rebuilt");
        return;
    }
    screen_buffer_t target = buf[1] ? buf[which & 1] : buf[0];
    which++;
    if (s.get_buffer_property_pv(target, SCREEN_PROPERTY_POINTER, &ptr) != 0 || !ptr) return;
    s.get_buffer_property_iv(target, SCREEN_PROPERTY_STRIDE, &stride);
    ui_draw((uint32_t *)ptr, stride / 4);
    if (s.post_window(win, target, 1, rect, SCREEN_WAIT_IDLE) != 0) note("post_window errno=%d", errno);
}

static void screen_event(screen_event_t e)
{
    static int down[2], is_down;
    int type = SCREEN_EVENT_NONE, pos[2] = {0, 0}, flags = 0, sym = 0;
    s.get_event_property_iv(e, SCREEN_PROPERTY_TYPE, &type);
    if (type == SCREEN_EVENT_MTOUCH_TOUCH) {
        s.get_event_property_iv(e, SCREEN_PROPERTY_SOURCE_POSITION, down);
        is_down = 1;
    } else if (type == SCREEN_EVENT_MTOUCH_RELEASE && is_down) {
        is_down = 0;
        s.get_event_property_iv(e, SCREEN_PROPERTY_SOURCE_POSITION, pos);
        if (abs(pos[0] - down[0]) < 40 && abs(pos[1] - down[1]) < 40) ui_tap(down[0], down[1]);
    } else if (type == SCREEN_EVENT_KEYBOARD) {
        s.get_event_property_iv(e, SCREEN_PROPERTY_KEY_FLAGS, &flags);
        s.get_event_property_iv(e, SCREEN_PROPERTY_KEY_SYM, &sym);
        if (!(flags & KEY_DOWN) || (flags & KEY_REPEAT) || !(flags & KEY_SYM_VALID)) return;
        if (sym == KEYCODE_RETURN || sym == KEYCODE_KP_ENTER) ui_enter();
        else if (sym == KEYCODE_ESCAPE || sym == KEYCODE_BACKSPACE) ui_back();
    }
}

int main(void)
{
    int visible = 1, shown = 0;

    logf = fopen("logs/start-linux-app.log", "w");
    note("start pid=%d uid=%d", (int)getpid(), (int)getuid());
    signal(SIGPIPE, SIG_IGN);
    if (load_libs() != 0 || make_window() != 0) return 2;
    if (b.initialize() != 0) { note("bps_initialize failed"); return 2; }
    b.nav_request_events(0);
    b.scr_request_events(ctx);
    ui_init(W, H);
    for (;;) {
        bps_event_t *ev = NULL;
        /* 200 ms while the script runs; otherwise sleep until something happens */
        int wait = ui_state_now() == UI_RUN || ui_state_now() == UI_COUNTDOWN || ui_state_now() == UI_FIRED ||
                   (visible && ui_dirty()) ? 200 : -1;
        if (!shown) wait = 0;
        if (b.get_event(&ev, wait) == BPS_SUCCESS && ev) {
            int dom = b.event_get_domain(ev);
            if (dom == b.scr_get_domain()) {
                screen_event(b.scr_event_get_event(ev));
            } else if (dom == b.nav_get_domain()) {
                unsigned code = b.event_get_code(ev);
                if (code == NAVIGATOR_EXIT) { note("exit"); script_stop(); return 0; }
                if (code == NAVIGATOR_BACK) ui_back();
                if (code == NAVIGATOR_WINDOW_STATE) {
                    navigator_window_state_t state = b.nav_window_state(ev);
                    note("window state %d", (int)state);
                    visible = state != NAVIGATOR_WINDOW_INVISIBLE;
                    if (state != NAVIGATOR_WINDOW_FULLSCREEN) ui_left();
                    shown = 0;   /* draw again */
                }
            }
        }
        act();              /* before the clock: a cancel must win over the end of the countdown */
        script_read();
        ui_time(mono_ms());
        act();
        while (child > 0 && waitpid(child, NULL, WNOHANG) == child) child = -1;
        if (visible && (ui_dirty() || !shown)) { present(); shown = 1; }
    }
}
