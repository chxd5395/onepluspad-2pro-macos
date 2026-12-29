/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Screens of the installer. Geometry is in pixels of the 3392x2400 panel (274x193 mm, about
 * 12.4 px/mm): touch targets are at least 120 px (about 9.7 mm). Colours and face follow the
 * boot menu (firmware/boot-manager/UiPicker.c mPal, Noto Sans CJK SC). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ui.h"

#define W 3392
#define H 2400
#define M 200

#define C_BG 0x0A0B0E
#define C_IDLE 0x14161B
#define C_SEL 0x20242D
#define C_BDR 0x262A33
#define C_BDR_SEL 0xE8ECF4
#define C_WELL 0x1B1E26
#define C_FG 0xF2F4F8
#define C_MUTED 0x8E94A0
#define C_AMBER 0xF5B971
#define C_PRESSED 0xC9CED8

#define REPO_URL "github.com/yzddmr6/onepluspad-2pro-macos"
#define LINUX_URL "github.com/yzddmr6/onepluspad-2pro-mainline"

/* ---- text ---- */

enum {
    S_HEADER, S_FOOTER, S_HERO, S_PROJECT_VERSION, S_START, S_OTHER_LANG, S_THIS_TABLET, S_MODEL,
    S_PRODUCT, S_MEMORY, S_SYSTEMS, S_DEFAULT_SYSTEM, S_AUTO_SAVE, S_SAVED, S_RESTART_NOW, S_NONE,
    S_BATTERY, S_PLUGGED, S_UNFINISHED,
    S_MAINTAIN, S_INSTALLED, S_THIS_RELEASE, S_LAYOUT_TITLE, S_RESIZE,
    S_RESIZE_TITLE, S_RESIZE_NOTE, S_RANGE, S_REST, S_REGION, S_CONTINUE, S_BACK, S_WIFI_TITLE,
    S_ACCOUNT, S_USER, S_REPEAT, S_DEFAULT, S_PUBLIC, S_RESERVED, S_BAD_USER, S_BAD_PASSWORD,
    S_WIFI_NEED, S_SCAN, S_NO_NETWORKS, S_OPEN, S_NETWORK, S_PICK_NETWORK, S_PASSWORD, S_SHOW, S_HIDE,
    S_PROXY, S_PROXY_HINT, S_CONNECT, S_CONNECTING, S_ERR_AUTH, S_ERR_DHCP, S_ERR_DNS, S_ERR_PROXY, S_ERR_TIMEOUT,
    S_CONFIRM_TITLE, S_CONFIRM_RESTORE, S_CONFIRM_INSTALLER, S_ERASE, S_KEEP,
    S_SIZES, S_CHANGE, S_LINUX_LATER, S_MINUTES, S_HOLD, S_STARTING, S_INSTALLING, S_UPDATING, S_RESTORING, S_ETA_MIN,
    S_CHANGE_NETWORK, S_STOPPING_DOWNLOAD,
    S_ETA_LESS, S_CHARGER, S_DONE, S_RESTORED, S_DONE_INSTALLER, S_INSTALLER_REBOOT_NOTE, S_REBOOT, S_REBOOT_ANDROID,
    S_REBOOT_MENU, S_REBOOT_IN, S_REBOOTING, S_UNMARKED, S_SLOT_B, S_CHECK_UPDATE, S_CHECKING, S_UP_TO_DATE, S_CHECK_ERR,
    S_ERR_TITLE, S_ERR_STEP, S_ERR_HELP_LOG, S_ERR_HELP, S_RETRY, S_POWEROFF, S_POWERING_OFF, S_HOST_BUSY_TITLE,
    S_HOST_BUSY_NOTE, S_COUNT
};

static const char *const STR[S_COUNT][2] = {
    [S_HEADER] = { "一加平板 2 Pro · macOS 安装", "OnePlus Pad 2 Pro · macOS Installer" },
    [S_FOOTER] = { "© yzddmr6 · " REPO_URL, "© yzddmr6 · " REPO_URL },
    [S_HERO] = { "在这台平板上安装 macOS", "Install macOS on this tablet" },
    [S_PROJECT_VERSION] = { "项目版本 %s", "Project version %s" },
    [S_START] = { "开始", "Start" },
    [S_OTHER_LANG] = { "English", "中文" },
    [S_THIS_TABLET] = { "这台平板", "This tablet" },
    [S_MODEL] = { "型号", "Model" },
    [S_PRODUCT] = { "一加平板 2 Pro", "OnePlus Pad 2 Pro" },
    [S_MEMORY] = { "内存与存储", "Memory and storage" },
    [S_SYSTEMS] = { "现有系统", "Installed systems" },
    [S_DEFAULT_SYSTEM] = { "默认系统", "Default system" },
    [S_AUTO_SAVE] = { "点选即保存", "Tap to save" },
    [S_SAVED] = { "已保存", "Saved" },
    [S_RESTART_NOW] = { "立即重启", "Restart now" },
    [S_NONE] = { "无", "None" },
    [S_BATTERY] = { "电量", "Battery" },
    [S_PLUGGED] = { "已接电源", "power connected" },
    [S_MAINTAIN] = { "安装与更新", "Install and update" },
    [S_INSTALLED] = { "已安装 %s · %s", "Installed %s · %s" },
    [S_UNFINISHED] = { "上次没有装完 · %s", "Not finished last time · %s" },
    [S_THIS_RELEASE] = { "本版 %s · macOS %s", "This release %s · macOS %s" },
    [S_LAYOUT_TITLE] = { "选择布局", "Choose a layout" },
    [S_RESIZE] = { "调整大小", "Adjust sizes" },
    [S_RESIZE_TITLE] = { "分配空间", "Divide the storage" },
    [S_RESIZE_NOTE] = { "拖动分隔条，或选一个系统输入数字，其余归 macOS。",
                        "Drag a divider, or choose a system and enter its size. macOS takes the rest." },
    [S_RANGE] = { "%d–%d GB", "%d–%d GB" },
    [S_REST] = { "其余空间", "The rest" },
    [S_REGION] = { "语言与地区", "Language and region" },
    [S_CONTINUE] = { "继续", "Continue" },
    [S_BACK] = { "返回", "Back" },
    [S_WIFI_TITLE] = { "连接 Wi‑Fi", "Connect to Wi‑Fi" },
    [S_WIFI_NEED] = { "安装需要下载约 %s，请连接可以上网的网络。",
                      "The installer downloads about %s. Join a network with internet access." },
    [S_SCAN] = { "刷新", "Refresh" },
    [S_NO_NETWORKS] = { "没有找到网络", "No networks found" },
    [S_OPEN] = { "开放", "Open" },
    [S_NETWORK] = { "网络", "Network" },
    [S_PICK_NETWORK] = { "在左边选择网络", "Choose a network on the left" },
    [S_ACCOUNT] = { "macOS 管理员", "macOS administrator" },
    [S_USER] = { "用户名", "Username" },
    [S_REPEAT] = { "确认密码", "Confirm password" },
    [S_DEFAULT] = { "使用默认账户", "Use default account" },
    [S_PUBLIC] = { "默认密码公开，请登录后立即更改。", "The default password is public. Change it after login." },
    [S_RESERVED] = { "系统账户名已占用，请换一个。", "Choose a name other than a system account." },
    [S_BAD_USER] = { "以小写字母开头，限小写字母、数字和下划线，最多 31 位。",
                     "Start with a lowercase letter. Use up to 31 lowercase letters, digits or underscores." },
    [S_BAD_PASSWORD] = { "密码不能为空，两次输入须一致。", "Enter the same nonempty password twice." },
    [S_PASSWORD] = { "密码", "Password" },
    [S_SHOW] = { "显示", "Show" },
    [S_HIDE] = { "隐藏", "Hide" },
    [S_PROXY] = { "HTTP 代理（可选）", "HTTP proxy (optional)" },
    [S_PROXY_HINT] = { "主机:端口", "host:port" },
    [S_CONNECT] = { "连接", "Connect" },
    [S_CONNECTING] = { "正在连接 %s…", "Connecting to %s…" },
    [S_ERR_AUTH] = { "密码不对，请重新输入。", "The password is not correct." },
    [S_ERR_DHCP] = { "已连上，但没有拿到网络地址。", "Joined, but no network address was assigned." },
    [S_ERR_DNS] = { "已连上，但这个网络没有提供 DNS。请换一个网络，或填写 IP 地址形式的 HTTP 代理。",
                    "Joined, but this network provides no DNS. Choose another network, or enter an HTTP proxy by its IP address." },
    [S_ERR_PROXY] = { "连不上这个 HTTP 代理，请检查地址和端口。", "Cannot reach this HTTP proxy. Check its address and port." },
    [S_ERR_TIMEOUT] = { "连接超时。", "The connection timed out." },
    [S_CONFIRM_TITLE] = { "确认安装", "Confirm installation" },
    [S_CONFIRM_RESTORE] = { "确认恢复 Android", "Confirm restoring Android" },
    [S_CONFIRM_INSTALLER] = { "更新安装环境到 %s", "Update installer to %s" },
    [S_ERASE] = { "将清空", "Will be erased" },
    [S_KEEP] = { "保留", "Kept" },
    [S_SIZES] = { "分配：%s", "Sizes: %s" },
    [S_CHANGE] = { "macOS %s，需要两段各 %d GiB 的空闲空间", "macOS %s; needs two free pieces of %d GiB" },
    [S_LINUX_LATER] = { "Ubuntu：预留分区，之后用一加 Linux 项目安装\n" LINUX_URL,
                        "Ubuntu: partitions reserved; install it later with the OnePlus Linux project\n" LINUX_URL },
    [S_MINUTES] = { "预计约 %d 分钟", "About %d min" },
    [S_HOLD] = { "按住 2 秒开始", "Hold 2 s to start" },
    [S_STARTING] = { "正在开始…", "Starting…" },
    [S_INSTALLING] = { "正在安装", "Installing" },
    [S_UPDATING] = { "正在更新", "Updating" },
    [S_RESTORING] = { "正在恢复 Android", "Restoring Android" },
    [S_ETA_MIN] = { "剩余约 %d 分钟", "About %d min left" },
    [S_ETA_LESS] = { "剩余不到 1 分钟", "Less than a minute left" },
    [S_CHANGE_NETWORK] = { "更换网络或代理", "Change network or proxy" },
    [S_STOPPING_DOWNLOAD] = { "正在停止下载…", "Stopping download…" },
    [S_CHARGER] = { "请接上充电器，完成前不要关机。", "Keep the charger connected and do not power off until it finishes." },
    [S_DONE] = { "安装完成", "Installation complete" },
    [S_RESTORED] = { "已恢复 Android", "Android restored" },
    [S_DONE_INSTALLER] = { "安装环境已更新", "Installer updated" },
    [S_INSTALLER_REBOOT_NOTE] = { "重启后会打开启动菜单，请选择“安装与更新”继续。没有选择时，平板照常启动默认系统。",
                                  "The boot menu opens after the restart. Choose \"Install and update\" to continue; "
                                  "without a choice, the default system starts as usual." },
    [S_REBOOT] = { "重启进入 macOS", "Restart into macOS" },
    [S_REBOOT_ANDROID] = { "重启进入 Android", "Restart into Android" },
    [S_REBOOT_MENU] = { "重启", "Restart" },
    [S_REBOOT_IN] = { "%d 秒后自动重启", "Restarting in %d s" },
    [S_REBOOTING] = { "正在重启…", "Restarting…" },
    [S_CHECK_UPDATE] = { "检查新版本", "Check for update" },
    [S_CHECKING] = { "正在检查新版本…", "Checking for a new version…" },
    [S_UP_TO_DATE] = { "当前已是最新版本 (%s)", "Already on the latest version (%s)" },
    [S_CHECK_ERR] = { "无法检查更新：%s", "Could not check for updates: %s" },
    [S_UNMARKED] = { "没能把 A 槽标记为“启动成功”。平板照常启动；以后如果停在 fastboot，在电脑上运行：\n"
                     "fastboot --set-active=a\nfastboot reboot",
                     "Slot A could not be marked as started successfully. The tablet starts as usual; if it later stops "
                     "in fastboot, run on a computer:\nfastboot --set-active=a\nfastboot reboot" },
    [S_SLOT_B] = { "Android 在 B 槽，要由引导程序切换。重启后平板停在 fastboot，在电脑上运行：\n"
                   "fastboot --set-active=b\nfastboot reboot",
                   "Android is in slot B, which only the bootloader can switch to. The tablet restarts into fastboot; "
                   "run on a computer:\nfastboot --set-active=b\nfastboot reboot" },
    [S_ERR_TITLE] = { "安装没有完成", "Installation did not finish" },
    [S_ERR_STEP] = { "停在：%s", "Stopped at: %s" },
    [S_ERR_HELP_LOG] = { "请到 " REPO_URL "/issues 提 Issue，并附上 ESP 分区里的 %s。",
                         "Please open an issue at " REPO_URL "/issues and attach %s from the ESP partition." },
    [S_ERR_HELP] = { "请到 " REPO_URL "/issues 提 Issue，写上上面的原因。",
                     "Please open an issue at " REPO_URL "/issues with the reason above." },
    [S_RETRY] = { "重试", "Try again" },
    [S_POWEROFF] = { "关机", "Power off" },
    [S_POWERING_OFF] = { "正在关机…", "Powering off…" },
    [S_HOST_BUSY_TITLE] = { "电脑正在操作这台平板", "A computer is working on this tablet" },
    [S_HOST_BUSY_NOTE] = { "请在电脑上查看进度，完成前不要关机。",
                           "Follow progress on the computer. Do not power off until it finishes." },
};

struct name { const char *id, *zh, *en; };

static const struct name SYSTEM_NAMES[] = {
    { "android", "Android", "Android" }, { "linux", "Ubuntu", "Ubuntu" },
    { "macos", "macOS", "macOS" }, { NULL, NULL, NULL },
};
static const struct name DATA_NAMES[] = {
    { "android_data", "Android 的应用和数据", "Android apps and data" },
    { "android_system", "Android 系统", "The Android system" },
    { "macos_data", "macOS 的全部数据", "All macOS data" },
    { "linux_data", "Ubuntu 的全部数据", "All Ubuntu data" },
    { "all", "这台平板上的全部数据", "Everything on this tablet" },
    { NULL, NULL, NULL },
};
static const struct name STEP_NAMES[] = {
    { "check", "检查设备", "Check the tablet" }, { "partition", "分区", "Partition storage" },
    { "download", "下载", "Download" }, { "assemble", "组装系统盘", "Assemble the system disk" },
    { "boot", "写入启动", "Install the boot files" },
    { NULL, NULL, NULL },
};
static const struct name MODE_NAMES[] = {
    { "update", "更新到 %s", "Update to %s" }, { "reinstall-macos", "重装 macOS", "Reinstall macOS" },
    { "install", "全新安装", "Clean install" }, { "restore-android", "恢复 Android", "Restore Android" },
    { NULL, NULL, NULL },
};
static const struct name MODE_NOTES[] = {
    { "update", "数据全部保留，只换启动文件和内核", "Keeps all data; replaces the boot files and kernel" },
    { "reinstall-macos", "清空 macOS，Android 和 Ubuntu 不动", "Erases macOS; Android and Ubuntu stay" },
    { "install", "重新选择布局，清空全部数据，包括 Android 和 Ubuntu", "Choose a layout again; erases everything, Android and Ubuntu too" },
    { "restore-android", "移除 macOS，回到原厂 Android 布局", "Removes macOS and returns to the stock Android layout" },
    { NULL, NULL, NULL },
};
/* Shown in each region's own language. */
static const struct name REGION_NAMES[] = {
    { "zh_CN", "简体中文 · 中国大陆", NULL }, { "zh_TW", "繁體中文 · 台灣", NULL },
    { "en_US", "English · US", NULL }, { "en_GB", "English · UK", NULL },
    { "ja_JP", "日本語 · 日本", NULL }, { "ko_KR", "한국어 · 대한민국", NULL }, { NULL, NULL, NULL },
};

static int lang;

#define T(s) STR[s][lang]

static const char *name_of(const struct name *t, const char *id)
{
    if (!id)
        return "";
    for (; t->id; t++)
        if (!strcmp(t->id, id))
            return (lang && t->en) ? t->en : t->zh;
    return id;
}

/* ---- JSON ---- */

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static double jnum(const cJSON *o, const char *k, double def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? v->valuedouble : def;
}

static void send_action(const char *action, const char *k1, const char *v1, const char *k2, const char *v2)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "action", action);
    if (k1)
        cJSON_AddStringToObject(m, k1, v1 ? v1 : "");
    if (k2)
        cJSON_AddStringToObject(m, k2, v2 ? v2 : "");
    ui_send(m);
}

/* ---- widgets ---- */

enum { F36, F44, F52, F64, F96, F128, F300, F_COUNT };
static const int FONT_PX[F_COUNT] = { 36, 44, 52, 64, 96, 128, 300 };
static lv_font_t *font[F_COUNT];

static lv_obj_t *root;

/* A bare object: no theme styles apply, so every visible property is set here. */
static lv_obj_t *bare(lv_obj_t *p)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_set_scrollable(o, false);
    return o;
}

static lv_obj_t *box(lv_obj_t *p, int x, int y, int w, int h, int32_t bg, int32_t border, int bw, int radius)
{
    lv_obj_t *o = bare(p);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    if (bg >= 0) {
        lv_obj_set_style_bg_color(o, lv_color_hex((uint32_t)bg), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }
    if (border >= 0) {
        lv_obj_set_style_border_color(o, lv_color_hex((uint32_t)border), 0);
        lv_obj_set_style_border_width(o, bw, 0);
    }
    lv_obj_set_style_radius(o, radius, 0);
    return o;
}

/* A transparent flex column or row that sizes to its content. */
static lv_obj_t *stack(lv_obj_t *p, lv_flex_flow_t flow, int gap)
{
    lv_obj_t *o = bare(p);
    lv_obj_set_size(o, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(o, flow);
    lv_obj_set_flex_align(o, LV_FLEX_ALIGN_START,
                          flow == LV_FLEX_FLOW_ROW ? LV_FLEX_ALIGN_CENTER : LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(o, gap, 0);
    lv_obj_set_style_pad_column(o, gap, 0);
    return o;
}

static lv_obj_t *text(lv_obj_t *p, const char *s, int f, uint32_t color, int width)
{
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, s);
    lv_obj_set_style_text_font(l, font[f], 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    if (width > 0) {
        lv_obj_set_width(l, width);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    }
    return l;
}

static lv_obj_t *button(lv_obj_t *p, int w, int h, const char *s, int primary, lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = box(p, 0, 0, w, h, primary ? C_FG : C_IDLE, primary ? -1 : C_BDR, 2, 24);
    lv_obj_set_clickable(b, true);
    lv_obj_set_style_bg_color(b, lv_color_hex(primary ? C_PRESSED : C_SEL), LV_STATE_PRESSED);
    lv_obj_t *l = text(b, s, F52, primary ? C_BG : C_FG, 0);
    lv_obj_center(l);
    if (cb)
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    return b;
}

/* A check mark drawn in a circle of the given size. */
static void check(lv_obj_t *circle, int size)
{
    static lv_point_precise_t pts[3][3];
    int i = size > 100 ? 2 : size > 60 ? 1 : 0;
    pts[i][0] = (lv_point_precise_t){ size * 27 / 100, size * 52 / 100 };
    pts[i][1] = (lv_point_precise_t){ size * 44 / 100, size * 68 / 100 };
    pts[i][2] = (lv_point_precise_t){ size * 74 / 100, size * 35 / 100 };
    lv_obj_t *l = lv_line_create(circle);
    lv_line_set_points(l, pts[i], 3);
    lv_obj_set_style_line_width(l, size / 10 + 2, 0);
    lv_obj_set_style_line_color(l, lv_color_hex(C_BG), 0);
    lv_obj_set_style_line_rounded(l, true, 0);
}

static void hline(lv_obj_t *p, int w)
{
    box(p, 0, 0, w, 2, C_BDR, -1, 0, 0);
}

static void frame(void)
{
    lv_obj_t *l = text(root, T(S_HEADER), F44, C_MUTED, 0);
    lv_obj_set_pos(l, M, 38);
    box(root, 0, 138, W, 2, C_BDR, -1, 0, 0);
    l = text(root, T(S_FOOTER), F44, C_MUTED, 0);
    lv_obj_align(l, LV_ALIGN_BOTTOM_MID, 0, -48);
}

/* ---- state ---- */

static cJSON *cur;
static char cur_screen[32];
static char sel_layout[64], sel_region[16];
/* The systems of the selected layout, in the order of their partitions: what each gets, and the least it can. macOS is the last. */
static struct { const char *id; int gb, least; } share[3];
static int shares, resizable, resizing;
/* The system whose number the keys enter, the number, and whether the next key starts it anew. */
static int entered, entry, entry_whole;
#define FIELD_MAX 128
static char sel_ssid[128], tried_ssid[128], psk[FIELD_MAX], proxy[FIELD_MAX];
static int psk_shown, kb_mode, typing_proxy;
static lv_obj_t *ta, *proxy_ta, *kb, *focused_field;
static lv_obj_t *username, *password, *repeat_password;
static int countdown;
static lv_timer_t *done_timer;
static lv_obj_t *done_reboot, *done_countdown;
static uint32_t hold_start;
static int hold_fired;
static lv_obj_t *hold_fill, *hold_label;

static void redraw(void);

static void on_action(lv_event_t *e)
{
    send_action(lv_event_get_user_data(e), NULL, NULL, NULL, NULL);
}

static void on_lang(lv_event_t *e)
{
    (void)e;
    lang ^= 1;
    send_action("lang", "value", lang ? "en" : "zh", NULL, NULL);
    redraw();
}

static void on_mode(lv_event_t *e)
{
    send_action("mode", "value", lv_event_get_user_data(e), NULL, NULL);
}

/* ---- welcome ---- */

static const char *systems_text(const cJSON *arr, char *buf, size_t n)
{
    buf[0] = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        if (!cJSON_IsString(it))
            continue;
        size_t len = strlen(buf);
        snprintf(buf + len, n - len, "%s%s", len ? " · " : "", name_of(SYSTEM_NAMES, it->valuestring));
    }
    return buf[0] ? buf : T(S_NONE);
}

/* "android-linux-macos" -> "Android + Ubuntu + macOS" */
static const char *layout_text(const char *id, char *buf, size_t n)
{
    char tmp[128];
    snprintf(tmp, sizeof tmp, "%s", id ? id : "");
    buf[0] = 0;
    for (char *save = NULL, *p = strtok_r(tmp, "-", &save); p; p = strtok_r(NULL, "-", &save)) {
        size_t len = strlen(buf);
        snprintf(buf + len, n - len, "%s%s", len ? " + " : "", name_of(SYSTEM_NAMES, p));
    }
    return buf;
}

static void device_row(lv_obj_t *card, const char *label, const char *value, uint32_t color)
{
    lv_obj_t *row = box(card, 0, 0, 1112, 128, -1, -1, 0, 0);
    lv_obj_t *l = text(row, label, F44, C_MUTED, 0);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    l = text(row, value, F52, color, 0);
    lv_obj_align(l, LV_ALIGN_RIGHT_MID, 0, 0);
}

/* What an update to another macOS says of it; NULL when it keeps the installed one. */
static const char *change_text(const cJSON *m, char *out, size_t size)
{
    const cJSON *change = cJSON_GetObjectItemCaseSensitive(m, "change");
    const char *from = jstr(change, "from"), *to = jstr(change, "to");
    char versions[96];
    if (!to)
        return NULL;
    snprintf(versions, sizeof versions, "%s%s%s", from ? from : "", from ? " → " : "", to);
    snprintf(out, size, T(S_CHANGE), versions, (int)jnum(change, "gib", 0));
    return out;
}

static void mark_busy(lv_obj_t *b, int label)
{
    lv_obj_set_clickable(b, false);
    lv_label_set_text(lv_obj_get_child(b, 0), T(label));
}

static void on_reboot(lv_event_t *e)
{
    countdown = 0;
    if (done_countdown)
        lv_label_set_text(done_countdown, "");
    mark_busy(lv_event_get_target(e), S_REBOOTING);
    send_action("reboot", NULL, NULL, NULL, NULL);
}

static void on_poweroff(lv_event_t *e)
{
    mark_busy(lv_event_get_target(e), S_POWERING_OFF);
    send_action("poweroff", NULL, NULL, NULL, NULL);
}

static void battery_text(const cJSON *m, char *out, size_t size)
{
    char value[16] = "—";
    double battery = jnum(m, "battery", -1);
    if (battery >= 0 && battery <= 100)
        snprintf(value, sizeof value, "%d%%", (int)battery);
    int plugged = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "charging"));
    snprintf(out, size, "%s%s%s", value, plugged ? " · " : "", plugged ? T(S_PLUGGED) : "");
}

static void on_default_system(lv_event_t *e)
{
    send_action("default_system", "value", lv_event_get_user_data(e), NULL, NULL);
}

static void build_welcome(const cJSON *m)
{
    char a[256], b[256];
    const cJSON *dev = cJSON_GetObjectItemCaseSensitive(m, "device");
    const cJSON *installed = cJSON_GetObjectItemCaseSensitive(m, "installed");
    const cJSON *boot = cJSON_GetObjectItemCaseSensitive(installed, "boot");
    int saved = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(boot, "saved"));
    const cJSON *modes = cJSON_GetObjectItemCaseSensitive(m, "modes");
    const char *version = jstr(m, "version") ? jstr(m, "version") : "";
    const char *macos = jstr(m, "macos") ? jstr(m, "macos") : "";

    lv_obj_t *left = stack(root, LV_FLEX_FLOW_COLUMN, 28);
    lv_obj_align(left, LV_ALIGN_LEFT_MID, M, 0);
    if (!cJSON_IsObject(installed)) {
        text(left, T(S_HERO), F128, C_FG, 1560);
        box(left, 0, 0, 1, 12, -1, -1, 0, 0);
        snprintf(a, sizeof a, "macOS %s", macos);
        text(left, a, F64, C_FG, 0);
        snprintf(a, sizeof a, T(S_PROJECT_VERSION), version);
        text(left, a, F44, C_MUTED, 0);
        box(left, 0, 0, 1, 100, -1, -1, 0, 0);
        lv_obj_t *row = stack(left, LV_FLEX_FLOW_ROW, 40);
        const cJSON *first = cJSON_GetArrayItem(modes, 0);
        button(row, 520, 150, T(S_START), 1, on_mode, (void *)(cJSON_IsString(first) ? first->valuestring : "install"));
        button(row, 360, 150, T(S_OTHER_LANG), 0, on_lang, NULL);
        button(row, 360, 150, T(S_REBOOT_MENU), 0, on_reboot, NULL);
    } else {
        text(left, T(S_MAINTAIN), F128, C_FG, 1560);
        layout_text(jstr(installed, "layout"), b, sizeof b);
        int finished = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(installed, "finished"));
        if (finished)
            snprintf(a, sizeof a, T(S_INSTALLED), jstr(installed, "version") ? jstr(installed, "version") : "", b);
        else
            snprintf(a, sizeof a, T(S_UNFINISHED), b);
        text(left, a, F44, C_MUTED, 0);
        snprintf(a, sizeof a, T(S_THIS_RELEASE), version, macos);
        text(left, a, F44, C_MUTED, 0);
        box(left, 0, 0, 1, 40, -1, -1, 0, 0);
        const cJSON *it;
        cJSON_ArrayForEach(it, modes) {
            if (!cJSON_IsString(it))
                continue;
            lv_obj_t *card = box(left, 0, 0, 1500, 190, C_IDLE, C_BDR, 2, 24);
            lv_obj_set_clickable(card, true);
            lv_obj_set_style_bg_color(card, lv_color_hex(C_SEL), LV_STATE_PRESSED);
            lv_obj_set_style_border_color(card, lv_color_hex(C_BDR_SEL), LV_STATE_PRESSED);
            lv_obj_add_event_cb(card, on_mode, LV_EVENT_CLICKED, it->valuestring);
            snprintf(a, sizeof a, name_of(MODE_NAMES, it->valuestring), version);
            lv_obj_t *l = text(card, a, F64, C_FG, 0);
            lv_obj_set_pos(l, 56, 22);
            const char *change = strcmp(it->valuestring, "update") ? NULL : change_text(m, b, sizeof b);
            l = text(card, change ? change : name_of(MODE_NOTES, it->valuestring), F44, C_MUTED, 0);
            lv_obj_set_pos(l, 56, 112);
        }
        box(left, 0, 0, 1, 12, -1, -1, 0, 0);
        lv_obj_t *row = stack(left, LV_FLEX_FLOW_ROW, 32);
        button(row, 360, 130, T(S_OTHER_LANG), 0, on_lang, NULL);
        if (finished)   /* an installation that stopped is carried on first */
            button(row, 480, 130, T(S_CHECK_UPDATE), 0, on_action, "check_update");
        button(row, 360, 130, T(saved ? S_RESTART_NOW : S_REBOOT_MENU), 0, on_reboot, NULL);
        const cJSON *uc = cJSON_GetObjectItemCaseSensitive(m, "update_check");
        const char *st = jstr(uc, "state");
        if (st && !strcmp(st, "checking")) {
            text(left, T(S_CHECKING), F44, C_MUTED, 1500);
        } else if (st && !strcmp(st, "up_to_date")) {
            snprintf(a, sizeof a, T(S_UP_TO_DATE), jstr(uc, "version") ? jstr(uc, "version") : version);
            text(left, a, F44, C_MUTED, 1500);
        } else if (st && !strcmp(st, "error")) {
            snprintf(a, sizeof a, T(S_CHECK_ERR), jstr(uc, "detail") ? jstr(uc, "detail") : "");
            text(left, a, F44, C_AMBER, 1500);
            button(stack(left, LV_FLEX_FLOW_ROW, 32), 700, 130, T(S_CHANGE_NETWORK), 0, on_action, "change_network");
        }
    }

    lv_obj_t *card = box(root, 0, 0, 1192, LV_SIZE_CONTENT, C_IDLE, C_BDR, 2, 32);
    lv_obj_set_style_pad_all(card, 40, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 0, 0);
    lv_obj_align(card, LV_ALIGN_RIGHT_MID, -M, 0);
    lv_obj_t *t = text(card, T(S_THIS_TABLET), F44, C_MUTED, 0);
    lv_obj_set_style_pad_bottom(t, 24, 0);
    snprintf(a, sizeof a, "%s · %s", T(S_PRODUCT), jstr(dev, "model") ? jstr(dev, "model") : "");
    device_row(card, T(S_MODEL), a, C_FG);
    hline(card, 1112);
    snprintf(a, sizeof a, "%d GB · %d GB", (int)jnum(dev, "ram_gb", 0), (int)jnum(dev, "disk_gb", 0));
    device_row(card, T(S_MEMORY), a, C_FG);
    hline(card, 1112);
    device_row(card, T(S_SYSTEMS), systems_text(cJSON_GetObjectItemCaseSensitive(dev, "systems"), b, sizeof b), C_FG);
    hline(card, 1112);
    battery_text(dev, a, sizeof a);
    device_row(card, T(S_BATTERY), a, C_FG);

    const cJSON *choices = cJSON_GetObjectItemCaseSensitive(boot, "systems");
    const char *current = jstr(boot, "default");
    int count = cJSON_GetArraySize(choices);
    if (current && count > 1) {
        hline(card, 1112);
        lv_obj_t *group = stack(card, LV_FLEX_FLOW_COLUMN, 24);
        lv_obj_set_style_pad_top(group, 32, 0);
        lv_obj_t *heading = box(group, 0, 0, 1112, 68, -1, -1, 0, 0);
        lv_obj_align(text(heading, T(S_DEFAULT_SYSTEM), F44, C_FG, 0), LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_align(text(heading, T(saved ? S_SAVED : S_AUTO_SAVE), F44, saved ? 0x82DAA4 : 0xACB5C2, 0),
                     LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_t *row = stack(group, LV_FLEX_FLOW_ROW, 24);
        int width = (1112 - (count - 1) * 24) / count;
        const cJSON *it;
        cJSON_ArrayForEach(it, choices) {
            if (!cJSON_IsString(it))
                continue;
            int selected = !strcmp(current, it->valuestring);
            lv_obj_t *choice = button(row, width, 130, name_of(SYSTEM_NAMES, it->valuestring),
                                      0, selected ? NULL : on_default_system, it->valuestring);
            if (selected) {
                lv_obj_set_style_bg_color(choice, lv_color_hex(0x1B283D), 0);
                lv_obj_set_style_border_color(choice, lv_color_hex(0x9CBEFF), 0);
                lv_obj_t *label = lv_obj_get_child(choice, 0);
                lv_obj_align(label, LV_ALIGN_CENTER, (48 + 18) / 2, 0);
                lv_obj_t *mark = box(choice, 0, 0, 48, 48, 0x9CBEFF, -1, 0, 24);
                lv_obj_align_to(mark, label, LV_ALIGN_OUT_LEFT_MID, -18, 0);
                check(mark, 48);
            }
        }
    }
}

/* ---- layouts ---- */

static uint32_t part_color(const char *id)
{
    if (id && !strcmp(id, "macos"))
        return C_BDR_SEL;
    if (id && !strcmp(id, "android"))
        return C_MUTED;
    if (id && !strcmp(id, "linux"))
        return 0x545A66;
    return 0x3A3F4A;
}

static void select_layout(const cJSON *m, const char *id)
{
    const cJSON *opt, *p;
    snprintf(sel_layout, sizeof sel_layout, "%s", id);
    shares = resizing = 0;
    cJSON_ArrayForEach(opt, cJSON_GetObjectItemCaseSensitive(m, "options")) {
        if (!jstr(opt, "id") || strcmp(jstr(opt, "id"), sel_layout))
            continue;
        cJSON_ArrayForEach(p, cJSON_GetObjectItemCaseSensitive(opt, "parts")) {
            const cJSON *system = cJSON_GetArrayItem(p, 0), *gb = cJSON_GetArrayItem(p, 1), *least = cJSON_GetArrayItem(p, 2);
            if (shares == 3 || !cJSON_IsString(system) || !cJSON_IsNumber(gb))
                break;
            share[shares].id = system->valuestring;
            share[shares].gb = gb->valueint;
            share[shares++].least = cJSON_IsNumber(least) ? least->valueint : gb->valueint;
        }
    }
    resizable = 0;
    for (int i = 0; shares > 1 && i < shares; i++)
        resizable |= share[i].gb > share[i].least;
}

static void on_layout(lv_event_t *e)
{
    const char *id = lv_event_get_user_data(e);
    if (strcmp(id, sel_layout))
        select_layout(cur, id);
    redraw();
}

static void on_region(lv_event_t *e)
{
    snprintf(sel_region, sizeof sel_region, "%s", (const char *)lv_event_get_user_data(e));
    redraw();
}

static int entry_fits(void);

static void on_layout_go(lv_event_t *e)
{
    (void)e;
    if (resizing && !entry_fits())
        return;
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "action", "layout");
    cJSON_AddStringToObject(m, "id", sel_layout);
    cJSON_AddStringToObject(m, "region", sel_region);
    if (resizable) {
        cJSON *sizes = cJSON_AddObjectToObject(m, "sizes");
        for (int i = 0; i < shares - 1; i++)
            cJSON_AddNumberToObject(sizes, share[i].id, share[i].gb);
    }
    ui_send(m);
}

/* ---- sizes ---- */

#define BAR_Y 520
#define BAR_W (W - 2 * M)
#define SNAP_GB 8

static lv_obj_t *part_bar[3], *divider[2], *part_number[3], *part_range[3], *size_go;
static int dragged;

static int total_gb(void)
{
    int all = 0;
    for (int i = 0; i < shares; i++)
        all += share[i].gb;
    return all;
}

/* The most a system can be given: all that macOS can spare. */
static int most_gb(int i)
{
    return share[i].gb + share[shares - 1].gb - share[shares - 1].least;
}

static int entry_fits(void)
{
    return entry >= share[entered].least && entry <= most_gb(entered);
}

static void show_sizes(void)
{
    char a[64];
    int x = 0, before = 0, all = total_gb();
    for (int i = 0; i < shares; i++) {
        int bad = i == entered && !entry_fits();
        before += share[i].gb;
        int end = (int)((int64_t)BAR_W * before / all);
        lv_obj_set_x(part_bar[i], x);
        lv_obj_set_width(part_bar[i], end - x);
        if (i < shares - 1)
            lv_obj_set_x(divider[i], M + end - lv_obj_get_style_width(divider[i], 0) / 2);
        x = end;
        snprintf(a, sizeof a, "%d GB", i == entered ? entry : share[i].gb);
        lv_label_set_text(part_number[i], a);
        lv_obj_set_style_text_color(part_number[i], lv_color_hex(bad ? C_AMBER : C_FG), 0);
        if (i < shares - 1)
            snprintf(a, sizeof a, T(S_RANGE), share[i].least, most_gb(i));
        lv_label_set_text(part_range[i], i < shares - 1 ? a : T(S_REST));
        lv_obj_set_style_text_color(part_range[i], lv_color_hex(bad ? C_AMBER : C_MUTED), 0);
    }
    lv_obj_set_style_bg_opa(size_go, entry_fits() ? LV_OPA_COVER : LV_OPA_40, 0);
}

static void enter_size(int i)
{
    entered = i;
    entry = share[i].gb;
    entry_whole = 1;
}

static void on_resize(lv_event_t *e)
{
    (void)e;
    resizing = 1;
    enter_size(0);
    redraw();
}

static void on_resized(lv_event_t *e)
{
    (void)e;
    resizing = 0;
    redraw();
}

static void on_size_card(lv_event_t *e)
{
    enter_size((int)(intptr_t)lv_event_get_user_data(e));
    redraw();
}

/* The divider nearest to the finger follows it, between the least of the systems on its two sides. */
static void on_bar(lv_event_t *e)
{
    lv_point_t p;
    lv_indev_get_point(lv_indev_active(), &p);
    int all = total_gb(), at = (int)((int64_t)(p.x - M) * all / BAR_W), before = 0;
    if (lv_event_get_code(e) == LV_EVENT_PRESSED) {
        dragged = 0;
        if (shares == 3 && abs(at - share[0].gb - share[1].gb) < abs(at - share[0].gb))
            dragged = 1;
    }
    for (int i = 0; i < dragged; i++)
        before += share[i].gb;
    int pair = share[dragged].gb + share[dragged + 1].gb, gb = (at - before + SNAP_GB / 2) / SNAP_GB * SNAP_GB;
    if (gb > pair - share[dragged + 1].least)
        gb = pair - share[dragged + 1].least;
    if (gb < share[dragged].least)
        gb = share[dragged].least;
    share[dragged].gb = gb;
    share[dragged + 1].gb = pair - gb;
    enter_size(entered);
    show_sizes();
}

static void on_digit(lv_event_t *e)
{
    lv_obj_t *bm = lv_event_get_target(e);
    uint32_t id = lv_buttonmatrix_get_selected_button(bm);
    const char *k = id == LV_BUTTONMATRIX_BUTTON_NONE ? NULL : lv_buttonmatrix_get_button_text(bm, id);
    if (!k)
        return;
    if (!strcmp(k, "←"))
        entry /= 10;
    else if (entry_whole || entry < 1000)
        entry = (entry_whole ? 0 : entry * 10) + atoi(k);
    entry_whole = 0;
    if (entry_fits()) {
        share[shares - 1].gb += share[entered].gb - entry;
        share[entered].gb = entry;
    }
    show_sizes();
}

static lv_obj_t *keys(const char *const *map, const lv_buttonmatrix_ctrl_t *ctrl, int x, int y, int w, int h, lv_event_cb_t cb);

static void build_sizes(void)
{
    static const char *const DIGITS[] = { "1", "2", "3", "\n", "4", "5", "6", "\n", "7", "8", "9", "\n", "←", "0", "" };
    lv_obj_set_pos(text(root, T(S_RESIZE_TITLE), F96, C_FG, 0), M, 200);
    lv_obj_set_pos(text(root, T(S_RESIZE_NOTE), F44, C_MUTED, 0), M, 345);

    lv_obj_t *bar = box(root, M, BAR_Y, BAR_W, 200, C_WELL, -1, 0, 32);
    lv_obj_set_style_clip_corner(bar, true, 0);
    lv_obj_set_clickable(bar, true);
    lv_obj_set_ext_click_area(bar, 60);
    lv_obj_add_event_cb(bar, on_bar, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(bar, on_bar, LV_EVENT_PRESSING, NULL);
    int cw = (BAR_W - (shares - 1) * 48) / shares;
    for (int i = 0; i < shares; i++) {
        int sel = i == entered;
        part_bar[i] = box(bar, 0, 0, 0, 200, (int32_t)part_color(share[i].id), -1, 0, 0);
        lv_obj_set_clickable(part_bar[i], false);
        if (i < shares - 1) {
            divider[i] = box(root, 0, BAR_Y - 30, 40, 260, C_FG, C_BG, 8, 20);
            lv_obj_set_clickable(divider[i], false);
        }
        lv_obj_t *card = box(root, M + i * (cw + 48), 820, cw, 330, sel ? C_SEL : i < shares - 1 ? C_IDLE : -1,
                             sel ? C_BDR_SEL : C_BDR, sel ? 5 : 2, 32);
        if (i < shares - 1) {
            lv_obj_set_clickable(card, true);
            lv_obj_add_event_cb(card, on_size_card, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        }
        box(card, 56, 58, 36, 36, (int32_t)part_color(share[i].id), -1, 0, 18);
        lv_obj_set_pos(text(card, name_of(SYSTEM_NAMES, share[i].id), F44, C_FG, 0), 116, 44);
        part_number[i] = text(card, "", F96, C_FG, 0);
        lv_obj_set_pos(part_number[i], 56, 110);
        part_range[i] = text(card, "", F44, C_MUTED, 0);
        lv_obj_set_pos(part_range[i], 56, 238);
    }
    keys(DIGITS, NULL, W / 2 - 650, 1210, 1300, 720, on_digit);
    lv_obj_set_pos(button(root, 360, 150, T(S_BACK), 0, on_resized, NULL), M, 1990);
    size_go = button(root, 560, 150, T(S_CONTINUE), 1, on_layout_go, NULL);
    lv_obj_set_pos(size_go, W - M - 560, 1990);
    show_sizes();
}

static void build_layouts(const cJSON *m)
{
    char a[256], b[128];
    if (resizing) {
        build_sizes();
        return;
    }
    lv_obj_t *l = text(root, T(S_LAYOUT_TITLE), F96, C_FG, 0);
    lv_obj_set_pos(l, M, 200);

    int i = 0;
    const cJSON *opt;
    cJSON_ArrayForEach(opt, cJSON_GetObjectItemCaseSensitive(m, "options")) {
        const char *id = jstr(opt, "id");
        if (!id || i >= 4)
            continue;
        int sel = !strcmp(id, sel_layout);
        int cw = 1460, ch = 520;
        lv_obj_t *card = box(root, M + (i % 2) * (cw + 72), 400 + (i / 2) * (ch + 56), cw, ch,
                             sel ? C_SEL : C_IDLE, sel ? C_BDR_SEL : C_BDR, sel ? 5 : 2, 32);
        lv_obj_set_clickable(card, true);
        lv_obj_add_event_cb(card, on_layout, LV_EVENT_CLICKED, (void *)id);
        l = text(card, layout_text(id, b, sizeof b), F64, C_FG, 0);
        lv_obj_set_pos(l, 64, 56);

        const cJSON *parts = cJSON_GetObjectItemCaseSensitive(opt, "parts"), *p;
        double total = 0;
        a[0] = 0;
        int k = 0;
        cJSON_ArrayForEach(p, parts) {
            const cJSON *v = cJSON_GetArrayItem(p, 1);
            double gb = sel && k < shares ? share[k].gb : cJSON_IsNumber(v) ? v->valuedouble : 0;
            k++;
            total += gb;
            size_t len = strlen(a);
            const cJSON *pid = cJSON_GetArrayItem(p, 0);
            snprintf(a + len, sizeof a - len, "%s%s %d GB", len ? "  ·  " : "",
                     name_of(SYSTEM_NAMES, cJSON_IsString(pid) ? pid->valuestring : "?"), (int)gb);
        }
        l = text(card, a, F44, C_MUTED, 0);
        lv_obj_set_pos(l, 64, 170);

        int bw = cw - 128, x = 0, n = cJSON_GetArraySize(parts);
        k = 0;
        lv_obj_t *bar = box(card, 64, ch - 64 - 64, bw, 64, C_WELL, -1, 0, 32);
        lv_obj_set_style_clip_corner(bar, true, 0);
        cJSON_ArrayForEach(p, parts) {
            const cJSON *pid = cJSON_GetArrayItem(p, 0), *v = cJSON_GetArrayItem(p, 1);
            double gb = sel && k < shares ? share[k].gb : cJSON_IsNumber(v) ? v->valuedouble : 0;
            int w = (++k == n || total <= 0) ? bw - x : (int)(bw * gb / total);
            if (w > 8)
                box(bar, x, 0, w - (k == n ? 0 : 6), 64, part_color(cJSON_IsString(pid) ? pid->valuestring : NULL), -1, 0, 0);
            x += w;
        }
        i++;
    }

    l = text(root, T(S_REGION), F44, C_MUTED, 0);
    lv_obj_set_pos(l, M, 1580);
    lv_obj_t *row = stack(root, LV_FLEX_FLOW_ROW, 28);
    lv_obj_set_pos(row, M, 1660);
    const cJSON *r;
    cJSON_ArrayForEach(r, cJSON_GetObjectItemCaseSensitive(m, "regions")) {
        if (!cJSON_IsString(r))
            continue;
        int sel = !strcmp(r->valuestring, sel_region);
        lv_obj_t *chip = box(row, 0, 0, LV_SIZE_CONTENT, 128, sel ? C_SEL : C_IDLE, sel ? C_BDR_SEL : C_BDR, sel ? 4 : 2, 64);
        lv_obj_set_style_pad_hor(chip, 52, 0);
        lv_obj_set_clickable(chip, true);
        lv_obj_add_event_cb(chip, on_region, LV_EVENT_CLICKED, r->valuestring);
        lv_obj_center(text(chip, name_of(REGION_NAMES, r->valuestring), F44, sel ? C_FG : C_MUTED, 0));
    }

    lv_obj_t *bk = button(root, 360, 150, T(S_BACK), 0, on_action, "back");
    lv_obj_set_pos(bk, M, 1990);
    if (resizable)
        lv_obj_set_pos(button(root, 480, 150, T(S_RESIZE), 0, on_resize, NULL), W - M - 560 - 40 - 480, 1990);
    lv_obj_t *go = button(root, 560, 150, T(S_CONTINUE), 1, on_layout_go, NULL);
    lv_obj_set_pos(go, W - M - 560, 1990);
}

/* ---- wifi ---- */

#define KB_LOWER 0
#define KB_UPPER 1
#define KB_SYMBOL 2

static const char *const KB_MAP[3][50] = {
    { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
      "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
      "a", "s", "d", "f", "g", "h", "j", "k", "l", "\n",
      "⇧", "z", "x", "c", "v", "b", "n", "m", "←", "\n",
      "#+=", " ", ".", "-", "_", "" },
    { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
      "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n",
      "A", "S", "D", "F", "G", "H", "J", "K", "L", "\n",
      "⇧", "Z", "X", "C", "V", "B", "N", "M", "←", "\n",
      "#+=", " ", ".", "-", "_", "" },
    { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
      "!", "@", "#", "$", "%", "^", "&", "*", "(", ")", "\n",
      "-", "_", "=", "+", "[", "]", "{", "}", ";", ":", "\n",
      "'", "\"", ",", ".", "/", "?", "\\", "|", "~", "←", "\n",
      "ABC", " ", "<", ">", "`", "" },
};
#define WD(n) ((lv_buttonmatrix_ctrl_t)(n))
static const lv_buttonmatrix_ctrl_t KB_CTRL[3][45] = {
    { WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(3), WD(2), WD(2), WD(2), WD(2), WD(2), WD(2), WD(2), WD(3),
      WD(2), WD(7), WD(1), WD(1), WD(1) },
    { WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(3) | LV_BUTTONMATRIX_CTRL_CHECKED, WD(2), WD(2), WD(2), WD(2), WD(2), WD(2), WD(2), WD(3),
      WD(2), WD(7), WD(1), WD(1), WD(1) },
    { WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(2), WD(7), WD(1), WD(1), WD(1) },
};

static void on_key(lv_event_t *e)
{
    lv_obj_t *bm = lv_event_get_target(e);
    uint32_t id = lv_buttonmatrix_get_selected_button(bm);
    if (id == LV_BUTTONMATRIX_BUTTON_NONE)
        return;
    const char *k = lv_buttonmatrix_get_button_text(bm, id);
    if (!k)
        return;
    if (!strcmp(k, "⇧"))
        kb_mode = kb_mode == KB_UPPER ? KB_LOWER : KB_UPPER;
    else if (!strcmp(k, "#+="))
        kb_mode = KB_SYMBOL;
    else if (!strcmp(k, "ABC"))
        kb_mode = KB_LOWER;
    else if (!strcmp(k, "←"))
        lv_textarea_delete_char(focused_field);
    else
        lv_textarea_add_text(focused_field, k);
    lv_buttonmatrix_set_map(bm, KB_MAP[kb_mode]);
    lv_buttonmatrix_set_ctrl_map(bm, KB_CTRL[kb_mode]);
}

static void on_field_text(lv_event_t *e)
{
    snprintf(lv_event_get_user_data(e), FIELD_MAX, "%s", lv_textarea_get_text(lv_event_get_target(e)));
}

/* The keyboard types into the field tapped last. */
static void on_field_tap(lv_event_t *e)
{
    lv_obj_remove_state(focused_field, LV_STATE_FOCUSED);
    focused_field = lv_event_get_target(e);
    lv_obj_add_state(focused_field, LV_STATE_FOCUSED);
    typing_proxy = focused_field == proxy_ta;
}

/* A one-line text field over BUF, with a cursor while focused. Focus is set here, not by LVGL's click focus, which
 * a key tap would take away. */
static lv_obj_t *field(int x, int y, int w, char *buf, int focused)
{
    lv_obj_t *t = lv_textarea_create(root);
    lv_obj_set_pos(t, x, y);
    lv_obj_set_size(t, w, 140);
    lv_textarea_set_one_line(t, true);
    lv_obj_remove_flag(t, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_set_style_text_font(t, font[F52], 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_FG), 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_MUTED), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_bg_color(t, lv_color_hex(C_WELL), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(t, lv_color_hex(C_BDR), 0);
    lv_obj_set_style_border_width(t, 2, 0);
    lv_obj_set_style_radius(t, 24, 0);
    lv_obj_set_style_pad_hor(t, 36, 0);
    lv_obj_set_style_pad_ver(t, 36, 0);
    lv_obj_set_style_border_color(t, lv_color_hex(C_FG), LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_border_width(t, 4, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_border_side(t, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_anim_duration(t, 500, LV_PART_CURSOR);
    if (buf) {
        lv_textarea_set_text(t, buf);
        lv_obj_add_event_cb(t, on_field_text, LV_EVENT_VALUE_CHANGED, buf);
    }
    if (focused) {
        focused_field = t;
        lv_obj_add_state(t, LV_STATE_FOCUSED);
    }
    lv_obj_add_event_cb(t, on_field_tap, LV_EVENT_CLICKED, NULL);
    return t;
}

static void on_ssid(lv_event_t *e)
{
    const char *s = lv_event_get_user_data(e);
    if (strcmp(s, sel_ssid))
        psk[0] = 0;
    snprintf(sel_ssid, sizeof sel_ssid, "%s", s);
    redraw();
}

static void on_show(lv_event_t *e)
{
    (void)e;
    psk_shown ^= 1;
    redraw();
}

static void on_connect(lv_event_t *e)
{
    (void)e;
    if (!sel_ssid[0])
        return;
    snprintf(tried_ssid, sizeof tried_ssid, "%s", sel_ssid);
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "action", "wifi_connect");
    cJSON_AddStringToObject(m, "ssid", sel_ssid);
    cJSON_AddStringToObject(m, "psk", psk);
    cJSON_AddStringToObject(m, "proxy", proxy);
    ui_send(m);
}

static void signal_bars(lv_obj_t *p, int level)
{
    for (int i = 0; i < 4; i++)
        box(p, 48 + i * 18, 82 - (i + 1) * 14, 12, (i + 1) * 14, i < level ? C_FG : C_BDR, -1, 0, 3);
}

static void keyboard(void);

static void build_wifi(const cJSON *m)
{
    char a[256], size[32];
    const char *connecting = jstr(m, "connecting");
    const char *error = jstr(m, "error");
    if (connecting)
        snprintf(sel_ssid, sizeof sel_ssid, "%s", connecting);

    lv_obj_t *l = text(root, T(S_WIFI_TITLE), F96, C_FG, 0);
    lv_obj_set_pos(l, M, 190);
    double mib = jnum(m, "download_mib", 0);
    snprintf(size, sizeof size, mib < 1024 ? "%.0f MiB" : "%.1f GiB", mib < 1024 ? mib : mib / 1024);
    snprintf(a, sizeof a, T(S_WIFI_NEED), size);
    l = text(root, a, F44, C_MUTED, 0);
    lv_obj_set_pos(l, M, 330);
    lv_obj_t *scan = button(root, 300, 120, T(S_SCAN), 0, on_action, "wifi_scan");
    lv_obj_set_pos(scan, M + 1500 - 300, 200);
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "can_back"))) {
        lv_obj_t *bk = button(root, 300, 120, T(S_BACK), 0, on_action, "back");
        lv_obj_align_to(bk, scan, LV_ALIGN_OUT_LEFT_MID, -28, 0);
        if (connecting) {
            lv_obj_set_clickable(bk, false);
            lv_obj_set_style_opa(bk, LV_OPA_40, 0);
        }
    }

    lv_obj_t *list = box(root, M, 450, 1500, 760, C_IDLE, C_BDR, 2, 28);
    lv_obj_set_scrollable(list, true);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_style_pad_all(list, 16, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list, 8, 0);
    const cJSON *nets = cJSON_GetObjectItemCaseSensitive(m, "networks"), *n;
    if (cJSON_GetArraySize(nets) == 0)
        lv_obj_center(text(list, T(S_NO_NETWORKS), F44, C_MUTED, 0));
    cJSON_ArrayForEach(n, nets) {
        const char *ssid = jstr(n, "ssid");
        if (!ssid)
            continue;
        int sel = !strcmp(ssid, sel_ssid);
        lv_obj_t *row = box(list, 0, 0, 1464, 128, sel ? C_SEL : -1, sel ? C_BDR_SEL : -1, 3, 20);
        lv_obj_set_clickable(row, true);
        lv_obj_set_style_bg_color(row, lv_color_hex(C_SEL), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_add_event_cb(row, on_ssid, LV_EVENT_CLICKED, (void *)ssid);
        signal_bars(row, (int)jnum(n, "signal", 0));
        l = text(row, ssid, F52, C_FG, 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(l, 1080);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 160, 0);
        if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(n, "secure")))
            lv_obj_align(text(row, T(S_OPEN), F44, C_MUTED, 0), LV_ALIGN_RIGHT_MID, -40, 0);
    }

    int rx = 1820, rw = W - M - rx;
    l = text(root, T(S_NETWORK), F44, C_MUTED, 0);
    lv_obj_set_pos(l, rx, 200);
    l = text(root, sel_ssid[0] ? sel_ssid : T(S_PICK_NETWORK), F64, sel_ssid[0] ? C_FG : C_MUTED, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(l, rw);
    lv_obj_set_pos(l, rx, 260);
    l = text(root, T(S_PASSWORD), F44, C_MUTED, 0);
    lv_obj_set_pos(l, rx, 400);
    ta = field(rx, 470, rw - 300, psk, !typing_proxy);
    lv_textarea_set_password_bullet(ta, "•");
    lv_textarea_set_password_mode(ta, !psk_shown);
    lv_obj_t *show = button(root, 276, 140, T(psk_shown ? S_HIDE : S_SHOW), 0, on_show, NULL);
    lv_obj_set_pos(show, W - M - 276, 470);
    l = text(root, T(S_PROXY), F44, C_MUTED, 0);
    lv_obj_set_pos(l, rx, 650);
    proxy_ta = field(rx, 720, rw, proxy, typing_proxy);
    lv_textarea_set_placeholder_text(proxy_ta, T(S_PROXY_HINT));

    lv_obj_t *go = button(root, rw, 150, T(S_CONNECT), 1, on_connect, NULL);
    lv_obj_set_pos(go, rx, 910);
    if (!sel_ssid[0] || connecting)
        lv_obj_set_style_bg_opa(go, LV_OPA_40, 0);
    if (connecting)
        snprintf(a, sizeof a, T(S_CONNECTING), connecting);
    else if (error && !strcmp(sel_ssid, tried_ssid))
        snprintf(a, sizeof a, "%s", !strcmp(error, "auth") ? T(S_ERR_AUTH) : !strcmp(error, "dhcp") ? T(S_ERR_DHCP) :
                                     !strcmp(error, "dns") ? T(S_ERR_DNS) : !strcmp(error, "proxy") ? T(S_ERR_PROXY) :
                                     !strcmp(error, "timeout") ? T(S_ERR_TIMEOUT) : error);
    else
        a[0] = 0;
    l = text(root, a, F44, connecting ? C_FG : C_AMBER, rw);
    lv_obj_set_pos(l, rx, 1100);

    keyboard();
}

static lv_obj_t *keys(const char *const *map, const lv_buttonmatrix_ctrl_t *ctrl, int x, int y, int w, int h, lv_event_cb_t cb)
{
    lv_obj_t *k = lv_buttonmatrix_create(root);
    lv_obj_set_pos(k, x, y);
    lv_obj_set_size(k, w, h);
    lv_obj_set_style_pad_all(k, 0, 0);
    lv_obj_set_style_pad_row(k, 20, 0);
    lv_obj_set_style_pad_column(k, 20, 0);
    lv_obj_set_style_bg_opa(k, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(k, 0, 0);
    lv_obj_set_style_bg_color(k, lv_color_hex(C_IDLE), LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(k, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_border_color(k, lv_color_hex(C_BDR), LV_PART_ITEMS);
    lv_obj_set_style_border_width(k, 2, LV_PART_ITEMS);
    lv_obj_set_style_radius(k, 20, LV_PART_ITEMS);
    lv_obj_set_style_text_font(k, font[F64], LV_PART_ITEMS);
    lv_obj_set_style_text_color(k, lv_color_hex(C_FG), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(k, lv_color_hex(C_SEL), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(k, lv_color_hex(C_FG), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(k, lv_color_hex(C_BG), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_buttonmatrix_set_map(k, map);
    if (ctrl)
        lv_buttonmatrix_set_ctrl_map(k, ctrl);
    lv_obj_add_event_cb(k, cb, LV_EVENT_VALUE_CHANGED, NULL);
    return k;
}

static void keyboard(void)
{
    kb = keys(KB_MAP[kb_mode], KB_CTRL[kb_mode], M, 1250, W - 2 * M, 960, on_key);
}

static void on_account(lv_event_t *e)
{
    cJSON *m = cJSON_CreateObject();

    (void)e;
    cJSON_AddStringToObject(m, "action", "account");
    cJSON_AddStringToObject(m, "user", lv_textarea_get_text(username));
    cJSON_AddStringToObject(m, "password", lv_textarea_get_text(password));
    cJSON_AddStringToObject(m, "confirm", lv_textarea_get_text(repeat_password));
    ui_send(m);
}

static void build_account(const cJSON *m)
{
    const char *error = jstr(m, "error");
    int right = 1820, width = W - M - right;

    lv_obj_set_pos(text(root, T(S_ACCOUNT), F96, C_FG, 0), M, 200);
    lv_obj_set_pos(text(root, "erhai / yzddmr6", F64, C_FG, 0), M, 480);
    lv_obj_set_pos(text(root, T(S_PUBLIC), F44, C_AMBER, 1400), M, 590);
    lv_obj_set_pos(button(root, 800, 140, T(S_DEFAULT), 0, on_action, "default_account"), M, 760);
    lv_obj_set_pos(button(root, 360, 140, T(S_BACK), 0, on_action, "back"), M, 990);
    username = field(right, 200, width, NULL, 1);
    password = field(right, 400, width, NULL, 0);
    repeat_password = field(right, 600, width, NULL, 0);
    lv_textarea_set_placeholder_text(username, T(S_USER));
    lv_textarea_set_placeholder_text(password, T(S_PASSWORD));
    lv_textarea_set_placeholder_text(repeat_password, T(S_REPEAT));
    lv_textarea_set_password_mode(password, true);
    lv_textarea_set_password_mode(repeat_password, true);
    if (error)
        lv_obj_set_pos(text(root, T(!strcmp(error, "user") ? S_BAD_USER :
                                    !strcmp(error, "reserved") ? S_RESERVED : S_BAD_PASSWORD),
                            F44, C_AMBER, width), right, 780);
    lv_obj_set_pos(button(root, width, 140, T(S_CONTINUE), 1, on_account, NULL), right, 990);
    keyboard();
}

/* ---- confirm ---- */

static void hold_tick(lv_timer_t *t)
{
    (void)t;
    if (!hold_fill || hold_fired || !hold_start)
        return;
    uint32_t e = lv_tick_elaps(hold_start);
    int32_t full = lv_obj_get_width(lv_obj_get_parent(hold_fill));
    lv_obj_set_width(hold_fill, (int32_t)((int64_t)full * (e > 2000 ? 2000 : e) / 2000));
    if (e >= 2000) {
        hold_fired = 1;
        lv_label_set_text(hold_label, T(S_STARTING));
        send_action("confirm", NULL, NULL, NULL, NULL);
    }
}

static void on_hold(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (hold_fired)
        return;
    if (c == LV_EVENT_PRESSED) {
        hold_start = lv_tick_get();
        if (!hold_start)
            hold_start = 1;
    } else {
        hold_start = 0;
        lv_obj_set_width(hold_fill, 0);
    }
}

/* The Linux partitions this installation creates and leaves for the Linux project's own installer. */
static int reserves_linux(const cJSON *m)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(m, "reserved"))
        if (cJSON_IsString(it) && !strcmp(it->valuestring, "linux"))
            return 1;
    return 0;
}

static void list_items(lv_obj_t *p, const cJSON *arr, uint32_t color)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) if (cJSON_IsString(it)) {
        char a[160];
        snprintf(a, sizeof a, "•  %s", name_of(DATA_NAMES, it->valuestring));
        text(p, a, F52, color, 0);
    }
}

static int mode_is(const cJSON *m, const char *mode)
{
    const char *s = jstr(m, "mode");
    return s && !strcmp(s, mode);
}

static void build_confirm(const cJSON *m)
{
    char a[256];
    lv_obj_t *card = box(root, 0, 0, 1900, LV_SIZE_CONTENT, C_IDLE, C_BDR, 2, 40);
    lv_obj_set_style_pad_all(card, 96, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 24, 0);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 10);
    if (mode_is(m, "update-installer")) {
        snprintf(a, sizeof a, T(S_CONFIRM_INSTALLER), jstr(m, "target_version") ? jstr(m, "target_version") : "");
        text(card, a, F96, C_FG, 0);
    } else {
        text(card, T(mode_is(m, "restore-android") ? S_CONFIRM_RESTORE : S_CONFIRM_TITLE), F96, C_FG, 0);
    }
    box(card, 0, 0, 1, 20, -1, -1, 0, 0);
    const cJSON *erase = cJSON_GetObjectItemCaseSensitive(m, "erase");
    if (cJSON_GetArraySize(erase)) {
        text(card, T(S_ERASE), F44, C_AMBER, 0);
        list_items(card, erase, C_AMBER);
        box(card, 0, 0, 1, 12, -1, -1, 0, 0);
    }
    const cJSON *keep = cJSON_GetObjectItemCaseSensitive(m, "keep");
    if (cJSON_GetArraySize(keep)) {
        text(card, T(S_KEEP), F44, C_MUTED, 0);
        list_items(card, keep, C_FG);
        box(card, 0, 0, 1, 12, -1, -1, 0, 0);
    }
    char sizes[256] = "";
    const cJSON *p;
    cJSON_ArrayForEach(p, cJSON_GetObjectItemCaseSensitive(m, "sizes")) {
        const cJSON *id = cJSON_GetArrayItem(p, 0), *gb = cJSON_GetArrayItem(p, 1);
        size_t len = strlen(sizes);
        snprintf(sizes + len, sizeof sizes - len, "%s%s %d GB", len ? "  ·  " : "",
                 name_of(SYSTEM_NAMES, cJSON_IsString(id) ? id->valuestring : "?"), cJSON_IsNumber(gb) ? gb->valueint : 0);
    }
    if (*sizes) {
        snprintf(a, sizeof a, T(S_SIZES), sizes);
        text(card, a, F44, C_MUTED, 0);
    }
    if (change_text(m, a, sizeof a))
        text(card, a, F44, C_MUTED, 1708);
    if (reserves_linux(m))
        text(card, T(S_LINUX_LATER), F44, C_MUTED, 1708);
    snprintf(a, sizeof a, T(S_MINUTES), (int)jnum(m, "minutes", 0));
    text(card, a, F44, C_MUTED, 0);
    box(card, 0, 0, 1, 60, -1, -1, 0, 0);

    lv_obj_t *row = box(card, 0, 0, 1708, 150, -1, -1, 0, 0);
    lv_obj_t *bk = button(row, 400, 150, T(S_BACK), 0, on_action, "back");
    lv_obj_align(bk, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *hold = box(row, 0, 0, 820, 150, C_FG, -1, 0, 24);
    lv_obj_align(hold, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_clip_corner(hold, true, 0);
    lv_obj_set_clickable(hold, true);
    hold_fill = box(hold, 0, 0, 0, 150, C_AMBER, -1, 0, 0);
    lv_obj_set_clickable(hold_fill, false);
    hold_label = text(hold, T(hold_fired ? S_STARTING : S_HOLD), F52, C_BG, 0);
    lv_obj_center(hold_label);
    lv_obj_add_event_cb(hold, on_hold, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(hold, on_hold, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(hold, on_hold, LV_EVENT_PRESS_LOST, NULL);
}

/* ---- progress ---- */

static lv_obj_t *pg_pct, *pg_eta, *pg_bar, *pg_steps, *pg_battery, *pg_network;

static void on_change_network(lv_event_t *e)
{
    (void)e;
    mark_busy(pg_network, S_STOPPING_DOWNLOAD);
    send_action("change_network", NULL, NULL, NULL, NULL);
}

static void step_icon(lv_obj_t *row, const char *state)
{
    if (!strcmp(state, "done")) {
        lv_obj_t *c = box(row, 0, 0, 72, 72, C_FG, -1, 0, 36);
        lv_obj_align(c, LV_ALIGN_LEFT_MID, 0, 0);
        check(c, 72);
    } else if (!strcmp(state, "active")) {
        lv_obj_t *c = box(row, 0, 0, 72, 72, -1, C_FG, 5, 36);
        lv_obj_align(c, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_t *d = box(c, 0, 0, 28, 28, C_FG, -1, 0, 14);
        lv_obj_center(d);
    } else {
        lv_obj_t *c = box(row, 0, 0, 72, 72, -1, C_BDR, 4, 36);
        lv_obj_align(c, LV_ALIGN_LEFT_MID, 0, 0);
    }
}

static void fill_steps(const cJSON *m)
{
    lv_obj_clean(pg_steps);
    lv_obj_add_flag(pg_network, LV_OBJ_FLAG_HIDDEN);
    const cJSON *s;
    cJSON_ArrayForEach(s, cJSON_GetObjectItemCaseSensitive(m, "steps")) {
        const char *state = jstr(s, "state") ? jstr(s, "state") : "pending";
        lv_obj_t *row = box(pg_steps, 0, 0, 1132, 156, -1, -1, 0, 0);
        if (!strcmp(state, "active") && jstr(s, "id") && !strcmp(jstr(s, "id"), "download"))
            lv_obj_remove_flag(pg_network, LV_OBJ_FLAG_HIDDEN);
        step_icon(row, state);
        int pending = strcmp(state, "done") && strcmp(state, "active");
        lv_obj_t *l = text(row, name_of(STEP_NAMES, jstr(s, "id")), F52, pending ? C_MUTED : C_FG, 0);
        double total = jnum(s, "total_bytes", -1);
        if (!strcmp(state, "active") && total > 0) {
            char a[128], r[48] = "";
            double gib = 1024.0 * 1024 * 1024, rate = jnum(s, "rate_bps", -1);
            if (rate >= 1e6)
                snprintf(r, sizeof r, "  ·  %.0f MB/s", rate / 1e6);
            else if (rate >= 0)
                snprintf(r, sizeof r, "  ·  %.0f KB/s", rate / 1e3);
            snprintf(a, sizeof a, "%.1f / %.1f GiB%s", jnum(s, "done_bytes", 0) / gib, total / gib, r);
            lv_obj_align(l, LV_ALIGN_LEFT_MID, 120, -30);
            lv_obj_align(text(row, a, F44, C_MUTED, 0), LV_ALIGN_LEFT_MID, 120, 36);
        } else {
            lv_obj_align(l, LV_ALIGN_LEFT_MID, 120, 0);
        }
    }
}

static void update_progress(const cJSON *m)
{
    char a[128];
    int pct = (int)jnum(m, "percent", 0);
    snprintf(a, sizeof a, "%d%%", pct);
    lv_label_set_text(pg_pct, a);
    lv_bar_set_value(pg_bar, pct, LV_ANIM_OFF);
    double eta = jnum(m, "eta_s", -1);
    if (eta < 0)
        a[0] = 0;
    else if (eta < 60)
        snprintf(a, sizeof a, "%s", T(S_ETA_LESS));
    else
        snprintf(a, sizeof a, T(S_ETA_MIN), (int)((eta + 59) / 60));
    lv_label_set_text(pg_eta, a);
    battery_text(m, a, sizeof a);
    lv_label_set_text_fmt(pg_battery, "%s %s", T(S_BATTERY), a);
    fill_steps(m);
}

static void build_progress(const cJSON *m)
{
    int title = mode_is(m, "restore-android") ? S_RESTORING :
                (mode_is(m, "update") || mode_is(m, "update-installer")) ? S_UPDATING : S_INSTALLING;
    lv_obj_t *left = stack(root, LV_FLEX_FLOW_COLUMN, 24);
    lv_obj_align(left, LV_ALIGN_LEFT_MID, M, 0);
    text(left, T(title), F52, C_MUTED, 0);
    pg_pct = text(left, "", F300, C_FG, 0);
    pg_eta = text(left, "", F52, C_MUTED, 0);
    box(left, 0, 0, 1, 40, -1, -1, 0, 0);
    pg_bar = lv_bar_create(left);
    lv_obj_set_size(pg_bar, 1400, 24);
    lv_bar_set_range(pg_bar, 0, 100);
    lv_obj_set_style_radius(pg_bar, 12, 0);
    lv_obj_set_style_radius(pg_bar, 12, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(pg_bar, lv_color_hex(C_WELL), 0);
    lv_obj_set_style_bg_opa(pg_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(pg_bar, lv_color_hex(C_FG), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(pg_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    box(left, 0, 0, 1, 60, -1, -1, 0, 0);
    lv_obj_t *hint = box(left, 0, 0, 1400, LV_SIZE_CONTENT, -1, C_AMBER, 2, 24);
    lv_obj_set_style_pad_all(hint, 40, 0);
    text(hint, T(S_CHARGER), F44, C_AMBER, 1316);
    pg_battery = text(left, "", F44, C_FG, 0);

    pg_network = button(root, 1000, 140, T(S_CHANGE_NETWORK), 0, on_change_network, NULL);
    lv_obj_align(pg_network, LV_ALIGN_BOTTOM_LEFT, M, -M);
    pg_steps = box(root, 0, 0, 1232, LV_SIZE_CONTENT, C_IDLE, C_BDR, 2, 32);
    lv_obj_set_style_pad_all(pg_steps, 50, 0);
    lv_obj_set_flex_flow(pg_steps, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(pg_steps, 8, 0);
    lv_obj_align(pg_steps, LV_ALIGN_RIGHT_MID, -M, 0);
    update_progress(m);
}

/* ---- done ---- */

static void done_tick(lv_timer_t *t)
{
    (void)t;
    if (strcmp(cur_screen, "done") || countdown <= 0)
        return;
    if (--countdown == 0) {
        if (done_countdown)
            lv_label_set_text(done_countdown, "");
        if (done_reboot)
            mark_busy(done_reboot, S_REBOOTING);
        send_action("reboot", NULL, NULL, NULL, NULL);
        return;
    }
    if (done_countdown)
        lv_label_set_text_fmt(done_countdown, T(S_REBOOT_IN), countdown);
}

static void build_done(const cJSON *m)
{
    char a[128];
    int restored = mode_is(m, "restore-android");
    int installer = mode_is(m, "update-installer");
    lv_obj_t *col = stack(root, LV_FLEX_FLOW_COLUMN, 40);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_center(col);
    lv_obj_t *c = box(col, 0, 0, 200, 200, C_FG, -1, 0, 100);
    check(c, 200);
    box(col, 0, 0, 1, 20, -1, -1, 0, 0);
    text(col, T(restored ? S_RESTORED : installer ? S_DONE_INSTALLER : S_DONE), F128, C_FG, 0);
    if (installer) {
        lv_obj_t *l = text(col, T(S_INSTALLER_REBOOT_NOTE), F52, C_MUTED, 2400);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    }
    if (countdown > 0) {
        snprintf(a, sizeof a, T(S_REBOOT_IN), countdown);
        done_countdown = text(col, a, F52, C_MUTED, 0);
    }
    if (reserves_linux(m)) {
        lv_obj_t *l = text(col, T(S_LINUX_LATER), F44, C_MUTED, 2400);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    }
    const char *note = jstr(m, "note");
    int slot_b = note && !strcmp(note, "slot-b");
    if (note) {
        lv_obj_t *l = text(col, T(slot_b ? S_SLOT_B : S_UNMARKED), F44, C_AMBER, 2400);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    }
    box(col, 0, 0, 1, 60, -1, -1, 0, 0);
    done_reboot = button(col, 720, 150, T(slot_b || installer ? S_REBOOT_MENU : restored ? S_REBOOT_ANDROID : S_REBOOT),
                         1, on_reboot, NULL);
}

/* ---- error ---- */

static void build_error(const cJSON *m)
{
    char a[512];
    lv_obj_t *card = box(root, 0, 0, 2200, LV_SIZE_CONTENT, C_IDLE, C_BDR, 2, 40);
    lv_obj_set_style_pad_all(card, 96, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 28, 0);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 10);
    text(card, T(S_ERR_TITLE), F96, C_FG, 0);
    snprintf(a, sizeof a, T(S_ERR_STEP), name_of(STEP_NAMES, jstr(m, "step")));
    text(card, a, F52, C_AMBER, 0);
    const char *detail = jstr(m, "detail");
    if (detail && *detail) {
        lv_obj_t *d = box(card, 0, 0, 2008, LV_SIZE_CONTENT, C_WELL, -1, 0, 24);
        lv_obj_set_style_pad_all(d, 40, 0);
        text(d, detail, F44, C_FG, 1928);
    }
    const char *log = jstr(m, "log");
    if (log)
        snprintf(a, sizeof a, T(S_ERR_HELP_LOG), log);
    else
        snprintf(a, sizeof a, "%s", T(S_ERR_HELP));
    text(card, a, F44, C_MUTED, 2008);
    box(card, 0, 0, 1, 40, -1, -1, 0, 0);
    lv_obj_t *row = stack(card, LV_FLEX_FLOW_ROW, 40);
    button(row, 480, 150, T(S_RETRY), 1, on_action, "back");
    button(row, 400, 150, T(S_POWEROFF), 0, on_poweroff, NULL);
}

/* ---- host busy ---- */

static void build_host_busy(void)
{
    lv_obj_t *card = box(root, 0, 0, 2200, LV_SIZE_CONTENT, C_IDLE, C_BDR, 2, 40);
    lv_obj_set_style_pad_all(card, 96, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 28, 0);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 10);
    text(card, T(S_HOST_BUSY_TITLE), F96, C_FG, 2008);
    text(card, T(S_HOST_BUSY_NOTE), F52, C_MUTED, 2008);
}

/* ---- dispatch ---- */

static void draw(const cJSON *m, int entering)
{
    const char *s = jstr(m, "screen");
    if (!s)
        return;
    if (!entering && !strcmp(s, "progress") && pg_steps) {
        update_progress(m);
        return;
    }
    lv_obj_clean(root);
    pg_steps = NULL;
    hold_fill = NULL;
    done_reboot = done_countdown = NULL;
    ta = proxy_ta = kb = NULL;
    frame();
    if (!strcmp(s, "welcome"))
        build_welcome(m);
    else if (!strcmp(s, "layouts"))
        build_layouts(m);
    else if (!strcmp(s, "account"))
        build_account(m);
    else if (!strcmp(s, "wifi"))
        build_wifi(m);
    else if (!strcmp(s, "confirm"))
        build_confirm(m);
    else if (!strcmp(s, "progress"))
        build_progress(m);
    else if (!strcmp(s, "done"))
        build_done(m);
    else if (!strcmp(s, "error"))
        build_error(m);
    else if (!strcmp(s, "host_busy"))
        build_host_busy();
}

static void redraw_now(void *unused)
{
    (void)unused;
    if (cur)
        draw(cur, 1);
}

/* Rebuilding deletes the object whose event is running; do it after the event. */
static void redraw(void)
{
    lv_async_call_cancel(redraw_now, NULL);
    lv_async_call(redraw_now, NULL);
}

void ui_show(cJSON *m)
{
    const char *s = jstr(m, "screen");
    if (!s) {
        cJSON_Delete(m);
        return;
    }
    int entering = strcmp(s, cur_screen) != 0;
    if (!strcmp(s, "layouts")) {
        select_layout(m, jstr(m, "selected") ? jstr(m, "selected") : "");
        snprintf(sel_region, sizeof sel_region, "%s", jstr(m, "region") ? jstr(m, "region") : "");
    }
    if (entering) {
        if (!strcmp(s, "wifi") || !strcmp(s, "account")) {
            kb_mode = KB_LOWER;
            psk_shown = 0;
            typing_proxy = 0;
        } else if (!strcmp(s, "confirm")) {
            hold_fired = 0;
            hold_start = 0;
        }
    }
    if (!strcmp(s, "done")) {
        countdown = (int)jnum(m, "reboot_in", 0);
        lv_timer_reset(done_timer);
    }
    /* The old message stays alive until the new screen is built: callbacks hold pointers into it. */
    cJSON *old = cur;
    cur = m;
    snprintf(cur_screen, sizeof cur_screen, "%s", s);
    draw(m, entering);
    cJSON_Delete(old);
}

static int locate(lv_obj_t *o, const char *s, lv_point_t *pt)
{
    if (lv_obj_check_type(o, &lv_label_class) && !strcmp(lv_label_get_text(o), s)) {
        lv_area_t a;
        lv_obj_get_coords(o, &a);
        pt->x = (a.x1 + a.x2) / 2;
        pt->y = (a.y1 + a.y2) / 2;
        return 1;
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
        if (locate(lv_obj_get_child(o, (int32_t)i), s, pt))
            return 1;
    return 0;
}

int ui_locate(const char *s, lv_point_t *pt)
{
    lv_obj_update_layout(root);
    return locate(root, s, pt);
}

static unsigned char *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *d = n > 0 ? malloc((size_t)n) : NULL;
    if (d && fread(d, 1, (size_t)n, f) != (size_t)n) {
        free(d);
        d = NULL;
    }
    fclose(f);
    *size = (size_t)n;
    return d;
}

int ui_init(lv_display_t *disp, const char *font_path, int english)
{
    char path[4096];
    lang = english ? 1 : 0;
    if (!font_path)
        font_path = getenv("ERHAI_UI_FONT");
    if (!font_path) {
        ssize_t n = readlink("/proc/self/exe", path, sizeof path - 64);
        if (n > 0) {
            path[n] = 0;
            char *slash = strrchr(path, '/');
            strcpy(slash ? slash + 1 : path, "NotoSansCJKsc-Regular.otf");
            font_path = path;
        }
    }
    size_t size = 0;
    unsigned char *data = font_path ? read_file(font_path, &size) : NULL;
    if (!data) {
        fprintf(stderr, "cannot read font %s\n", font_path ? font_path : "(none)");
        return -1;
    }
    for (int i = 0; i < F_COUNT; i++)
        font[i] = lv_tiny_ttf_create_data_ex(data, size, FONT_PX[i], LV_FONT_KERNING_NORMAL, 256);

    root = lv_display_get_screen_active(disp);
    lv_obj_set_scrollable(root, false);
    lv_obj_set_style_bg_color(root, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(root, font[F52], 0);
    lv_obj_set_style_text_color(root, lv_color_hex(C_FG), 0);
    lv_timer_create(hold_tick, 30, NULL);
    done_timer = lv_timer_create(done_tick, 1000, NULL);
    frame();
    return 0;
}
