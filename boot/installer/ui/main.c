/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Touch front end of the on-tablet installer. The backend writes one JSON state per line on
 * stdin and reads one JSON action per line from stdout.
 *
 * Without --headless it draws on /dev/fb0 and reads touch from evdev. With --headless it renders
 * into memory and also takes test lines on stdin: {"tap":[x,y]}, {"press":[x,y]}, {"move":[x,y]}, {"release":1},
 * {"tap":"label"}, {"press":"label"},
 * {"wait":ms} and {"shot":"file.ppm"}; time then advances only through them. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "lvgl.h"
#include "cJSON.h"
#include "ui.h"

#ifdef ERHAI_UI_DEVICE
#include <linux/kd.h>
#include <sys/ioctl.h>
#include <linux/input.h>
#endif

#define SCREEN_W 3392
#define SCREEN_H 2400

static int headless;
static uint32_t fake_ms;
static lv_display_t *disp;
static uint8_t *shot_buf;
static lv_point_t ptr_pt;
static int ptr_down;

static uint32_t tick_ms(void)
{
    if (headless)
        return fake_ms;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

void ui_send(cJSON *msg)
{
    char *s = cJSON_PrintUnformatted(msg);
    if (s) {
        fputs(s, stdout);
        fputc('\n', stdout);
        fflush(stdout);
        free(s);
    }
    cJSON_Delete(msg);
}

static void advance(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 10) {
        fake_ms += 10;
        lv_timer_handler();
    }
}

static void write_shot(const char *path)
{
    lv_refr_now(disp);
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "cannot write %s: %s\n", path, strerror(errno));
        return;
    }
    fprintf(f, "P6\n%d %d\n255\n", SCREEN_W, SCREEN_H);
    uint8_t *row = malloc(SCREEN_W * 3);
    for (int y = 0; y < SCREEN_H; y++) {
        const uint8_t *src = shot_buf + (size_t)y * SCREEN_W * 4;
        for (int x = 0; x < SCREEN_W; x++) {
            row[x * 3] = src[x * 4 + 2];
            row[x * 3 + 1] = src[x * 4 + 1];
            row[x * 3 + 2] = src[x * 4];
        }
        fwrite(row, 1, SCREEN_W * 3, f);
    }
    free(row);
    fclose(f);
}

static int test_line(cJSON *j)
{
    cJSON *v;
    if ((v = cJSON_GetObjectItem(j, "press")) || (v = cJSON_GetObjectItem(j, "tap"))) {
        if (cJSON_IsString(v)) {
            if (!ui_locate(v->valuestring, &ptr_pt)) {
                fprintf(stderr, "no label \"%s\"\n", v->valuestring);
                exit(3);
            }
        } else {
            ptr_pt.x = cJSON_GetArrayItem(v, 0)->valueint;
            ptr_pt.y = cJSON_GetArrayItem(v, 1)->valueint;
        }
        ptr_down = 1;
        advance(100);
        if (cJSON_GetObjectItem(j, "tap")) {
            ptr_down = 0;
            advance(100);
        }
    } else if ((v = cJSON_GetObjectItem(j, "move"))) {
        ptr_pt.x = cJSON_GetArrayItem(v, 0)->valueint;
        ptr_pt.y = cJSON_GetArrayItem(v, 1)->valueint;
        advance(100);
    } else if (cJSON_GetObjectItem(j, "release")) {
        ptr_down = 0;
        advance(100);
    } else if ((v = cJSON_GetObjectItem(j, "wait"))) {
        advance((uint32_t)v->valueint);
    } else if ((v = cJSON_GetObjectItem(j, "shot"))) {
        write_shot(v->valuestring);
    } else {
        return 0;
    }
    return 1;
}

static void handle_line(char *line)
{
    cJSON *j = cJSON_Parse(line);
    if (!j || !cJSON_IsObject(j)) {
        fprintf(stderr, "ignored line: %.200s\n", line);
        cJSON_Delete(j);
        return;
    }
    if (headless && test_line(j)) {
        cJSON_Delete(j);
        return;
    }
    ui_show(j); /* takes ownership */
}

static void headless_flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void)a;
    (void)px;
    lv_display_flush_ready(d);
}

static void headless_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->point = ptr_pt;
    data->state = ptr_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

#ifdef ERHAI_UI_DEVICE
/* ERHAI_UI_TOUCH takes "swap", "flipx" and "flipy" for a touch frame that does not match the
 * panel's scan frame; the shipped kernel already reports in the scan frame. */
static void touch_setup(lv_indev_t *indev, const struct input_absinfo *ax, const struct input_absinfo *ay)
{
    const char *t = getenv("ERHAI_UI_TOUCH");
    if (!t)
        return;
    int x0 = ax->minimum, x1 = ax->maximum, y0 = ay->minimum, y1 = ay->maximum;
    if (strstr(t, "swap")) {
        lv_evdev_set_swap_axes(indev, true);
        int a = x0, b = x1;
        x0 = y0, x1 = y1, y0 = a, y1 = b;
    }
    if (strstr(t, "flipx")) {
        int a = x0;
        x0 = x1, x1 = a;
    }
    if (strstr(t, "flipy")) {
        int a = y0;
        y0 = y1, y1 = a;
    }
    lv_evdev_set_calibration(indev, x0, y0, x1, y1);
}

/* The touch controller's module may load after the installer starts: look once a second. */
static void touch_scan(lv_timer_t *timer)
{
    for (int i = 0; i < 32; i++) {
        char path[32];
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            continue;
        unsigned long abs[(ABS_MAX + 1) / (8 * sizeof(long)) + 1] = { 0 };
        struct input_absinfo ax, ay;
        int ok = ioctl(fd, EVIOCGBIT(EV_ABS, sizeof abs), abs) >= 0 &&
                 (abs[ABS_MT_POSITION_X / (8 * sizeof(long))] >> (ABS_MT_POSITION_X % (8 * sizeof(long))) & 1) &&
                 ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) == 0 && ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay) == 0;
        close(fd);
        if (!ok)
            continue;
        lv_indev_t *indev = lv_evdev_create(LV_INDEV_TYPE_POINTER, path);
        if (!indev)
            continue;
        lv_indev_set_display(indev, disp);
        touch_setup(indev, &ax, &ay);
        fprintf(stderr, "touch %s %d..%d x %d..%d\n", path, ax.minimum, ax.maximum, ay.minimum, ay.maximum);
        lv_timer_delete(timer);
        return;
    }
}

static void device_init(void)
{
    /* Keep fbcon's cursor and messages off the installer. */
    int tty = open("/dev/tty0", O_RDWR | O_CLOEXEC);
    if (tty >= 0)
        ioctl(tty, KDSETMODE, KD_GRAPHICS);

    disp = lv_linux_fbdev_create();
    if (!disp || lv_linux_fbdev_set_file(disp, getenv("ERHAI_UI_FB") ? getenv("ERHAI_UI_FB") : "/dev/fb0") != LV_RESULT_OK) {
        fprintf(stderr, "no framebuffer\n");
        exit(1);
    }
    /* The panel scans 3392x2400 landscape; rotate a portrait framebuffer to it. */
    int32_t w = lv_display_get_horizontal_resolution(disp), h = lv_display_get_vertical_resolution(disp);
    lv_display_rotation_t rot = (w < h) ? LV_DISPLAY_ROTATION_90 : LV_DISPLAY_ROTATION_0;
    const char *r = getenv("ERHAI_UI_ROTATE");
    if (r)
        rot = (lv_display_rotation_t)((atoi(r) / 90) & 3);
    lv_display_set_rotation(disp, rot);
    lv_timer_ready(lv_timer_create(touch_scan, 1000, NULL));
}
#endif

static void headless_init(void)
{
    disp = lv_display_create(SCREEN_W, SCREEN_H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_XRGB8888);
    size_t size = (size_t)SCREEN_W * SCREEN_H * 4;
    shot_buf = malloc(size);
    lv_display_set_buffers(disp, shot_buf, NULL, size, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, headless_flush);
    lv_indev_t *p = lv_indev_create();
    lv_indev_set_type(p, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(p, headless_read);
    lv_indev_set_display(p, disp);
}

static void usage(void)
{
    fprintf(stderr, "usage: erhai-installer-ui [--headless] [--lang zh|en] [--font FILE]\n");
    exit(2);
}

int main(int argc, char **argv)
{
    const char *lang = "zh", *font = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--headless"))
            headless = 1;
        else if (!strcmp(argv[i], "--lang") && i + 1 < argc)
            lang = argv[++i];
        else if (!strcmp(argv[i], "--font") && i + 1 < argc)
            font = argv[++i];
        else
            usage();
    }
    lv_init();
    lv_tick_set_cb(tick_ms);
    if (headless)
        headless_init();
    else {
#ifdef ERHAI_UI_DEVICE
        device_init();
#else
        fprintf(stderr, "this build only runs --headless\n");
        return 2;
#endif
    }
    if (ui_init(disp, font, !strcmp(lang, "en")) != 0)
        return 1;

    fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);
    static char buf[1 << 16];
    size_t len = 0;
    for (;;) {
        uint32_t wait = headless ? 0 : lv_timer_handler();
        struct pollfd pfd = { .fd = 0, .events = POLLIN };
        int timeout = headless ? -1 : (int)(wait > 50 ? 50 : wait);
        if (poll(&pfd, 1, timeout) <= 0)
            continue;
        ssize_t n = read(0, buf + len, sizeof(buf) - 1 - len);
        if (n == 0)
            return 0;
        if (n < 0) {
            if (errno == EAGAIN || errno == EINTR)
                continue;
            return 1;
        }
        len += (size_t)n;
        char *start = buf, *nl;
        while ((nl = memchr(start, '\n', len - (size_t)(start - buf)))) {
            *nl = 0;
            handle_line(start);
            start = nl + 1;
        }
        len -= (size_t)(start - buf);
        memmove(buf, start, len);
        if (len == sizeof(buf) - 1)
            len = 0;
        if (headless)
            advance(20);
    }
}
