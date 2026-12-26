#include "voxelterm.h"
#include "auth.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <pthread.h>
#include <time.h>

#ifdef _WIN32
  #include <windows.h>
  #include <conio.h>
  #ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
    #define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
  #endif
#else
  #include <termios.h>
  #include <unistd.h>
  #include <fcntl.h>
  #include <sys/ioctl.h>
  #include <signal.h>
#endif

#define MODE_NORMAL  0
#define MODE_COMMAND 1
#define MODE_SEARCH  2

#define LOG_MAX       2048
#define LOG_LINE_LEN  512
#define HIST_MAX      32
#define VIS_MAX       4096

#define KEY_UP    1001
#define KEY_DOWN  1002
#define KEY_LEFT  1003
#define KEY_RIGHT 1004
#define KEY_PGUP  1005
#define KEY_PGDN  1006
#define KEY_HOME  1007
#define KEY_END   1008
#define KEY_DEL   1009

enum {
    CAT_RECENT = 0, CAT_RELEASE, CAT_SNAPSHOT, CAT_APRIL_FOOLS, CAT_LEGACY, CAT_ALL, CAT_COUNT
};

enum {
    VIEW_VERSIONS = 0, VIEW_MENU, VIEW_ACCOUNT, VIEW_LAUNCH
};

typedef struct {
    char msg[256];
    int  type;
    unsigned long long until_ms;
} Toast;

typedef struct {
    VersionEntry *entries;
    int entry_count;
    int vis[VIS_MAX];
    int vis_count;
    int selected, top;
    int active_pane, mode, category, view;
    int menu_sel, acct_sel, launch_sel, edit_field;
    char input_prompt[64];
    char cmdline[256];
    int cmdlen;
    int cmd_cursor;
    char search[128];
    char reg[128];
    int pending_g, pending_y, quit;
    unsigned long long quit_confirm_until;
    int cols, rows;
    char logs[LOG_MAX][LOG_LINE_LEN];
    int log_count, log_scroll;
    char hist[HIST_MAX][256];
    int hist_count, hist_pos;
    int tail_active;
    char tail_latest[1024], tail_jvm[1024], tail_current[1024];
    long long tail_offset;
    char tail_line[LOG_LINE_LEN];
    int tail_line_len;
    Toast toast;
} TuiState;

static TuiState g;
static int g_tui_active = 0;
static char g_frame[524288];
static int cat_counts[CAT_COUNT];

#ifndef _WIN32
static struct termios g_orig_tio;
static int g_have_orig_tio = 0;
static int g_orig_stdin_flags = -1;
static volatile sig_atomic_t g_winch_flag = 0;

static void on_sigwinch(int sig) {
    (void)sig;
    g_winch_flag = 1;
}
#endif

typedef struct {
    char version_id[64];
    char url[512];
    int  do_launch;
} JobArg;

static volatile int g_job_active = 0;
static volatile int g_job_done = 0;
static volatile int g_job_ok = 0;
static char g_job_error[256];
static char g_job_version[64];
static int  g_job_launch = 0;
static VersionDetail g_job_detail;
static pthread_t g_job_thread;
static pthread_mutex_t g_job_mutex = PTHREAD_MUTEX_INITIALIZER;

static unsigned long long now_ms(void) {
#ifdef _WIN32
    return (unsigned long long)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000ULL + (unsigned long long)ts.tv_nsec / 1000000ULL;
#endif
}

static void show_toast(int type, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g.toast.msg, sizeof(g.toast.msg), fmt, ap);
    va_end(ap);
    g.toast.type = type;
    g.toast.until_ms = now_ms() + 3000ULL;
}

static int utf8_char_width(const unsigned char *p, int *bytes) {
    if (p[0] < 0x80) { *bytes = 1; return (p[0] >= 32 && p[0] != 127) ? 1 : 0; }
    if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) { *bytes = 2; return 1; }
    if ((p[0] & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) { *bytes = 3; return 2; }
    if ((p[0] & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) { *bytes = 4; return 2; }
    *bytes = 1; return 1;
}

static int utf8_width(const char *s) {
    int w = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) { int b = 1; w += utf8_char_width(p, &b); p += b; }
    return w;
}

static int str_ieq(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

static const char *cat_key(int c) {
    switch (c) {
    case CAT_RECENT: return t("最近", "REC");
    case CAT_RELEASE: return t("正式", "REL");
    case CAT_SNAPSHOT: return t("快照", "SNAP");
    case CAT_APRIL_FOOLS: return t("愚人节", "APR");
    case CAT_LEGACY: return t("远古", "OLD");
    default: return t("全部", "ALL");
    }
}

static const char *cat_display(int c) {
    switch (c) {
    case CAT_RECENT: return t("最近启动", "Recent");
    case CAT_RELEASE: return t("正式版", "Release");
    case CAT_SNAPSHOT: return t("快照版", "Snapshot");
    case CAT_APRIL_FOOLS: return t("愚人节版", "April Fools");
    case CAT_LEGACY: return t("远古版 (Alpha/Beta)", "Legacy (Alpha/Beta)");
    default: return t("全部版本", "All");
    }
}

static int cat_from_arg(const char *s) {
    if (!s) return -1;
    if (str_ieq(s, "recent") || str_ieq(s, "rec") || str_ieq(s, "最近") || str_ieq(s, "1")) return CAT_RECENT;
    if (str_ieq(s, "release") || str_ieq(s, "rel") || str_ieq(s, "正式") || str_ieq(s, "2")) return CAT_RELEASE;
    if (str_ieq(s, "snapshot") || str_ieq(s, "snap") || str_ieq(s, "快照") || str_ieq(s, "3")) return CAT_SNAPSHOT;
    if (str_ieq(s, "april") || str_ieq(s, "aprilfools") || str_ieq(s, "愚人节") || str_ieq(s, "4")) return CAT_APRIL_FOOLS;
    if (str_ieq(s, "legacy") || str_ieq(s, "old") || str_ieq(s, "远古") || str_ieq(s, "5")) return CAT_LEGACY;
    if (str_ieq(s, "all") || str_ieq(s, "全部") || str_ieq(s, "6")) return CAT_ALL;
    return -1;
}

static int is_april_fools(const VersionEntry *e) {
    char low[128];
    size_t n = strlen(e->id);
    if (n >= sizeof(low)) n = sizeof(low) - 1;
    for (size_t i = 0; i < n; i++) low[i] = (char)tolower((unsigned char)e->id[i]);
    low[n] = '\0';
    static const char *known[] = {
        "15w14a", "1.rv-pre1", "3d shareware v1.34",
        "20w14infinite", "22w13oneblockatatime",
        "23w13a_or_b", "24w14potato", "25w14craftmine", NULL
    };
    for (int i = 0; known[i]; i++) if (strcmp(low, known[i]) == 0) return 1;
    if (strstr(low, "april") || strstr(low, "fool") || strstr(low, "potato") ||
        strstr(low, "craftmine") || strstr(low, "oneblockatatime") ||
        strstr(low, "shareware") || strstr(low, "20w14infinite") ||
        strstr(low, "15w14a") || strstr(low, "1.rv") ||
        strstr(low, "23w13a_or_b") || strstr(low, "24w14potato") ||
        strstr(low, "25w14craftmine")) return 1;
    if (e->release_time[0] && strstr(e->release_time, "-04-01")) return 1;
    return 0;
}

static int is_legacy(const VersionEntry *e) {
    if (strcmp(e->type, "old_beta") == 0 || strcmp(e->type, "old_alpha") == 0) return 1;
    if ((e->id[0] == 'a' || e->id[0] == 'b') && isdigit((unsigned char)e->id[1])) return 1;
    if (strncmp(e->id, "rd-", 3) == 0 || strncmp(e->id, "inf-", 4) == 0 ||
        strncmp(e->id, "c0.", 3) == 0) return 1;
    return 0;
}

static int classify_version(const VersionEntry *e) {
    if (is_april_fools(e)) return CAT_APRIL_FOOLS;
    if (is_legacy(e)) return CAT_LEGACY;
    if (strcmp(e->type, "release") == 0) return CAT_RELEASE;
    if (strcmp(e->type, "snapshot") == 0) return CAT_SNAPSHOT;
    return CAT_SNAPSHOT;
}

static int recent_rank(const char *id) {
    for (int i = 0; i < g_config.recent_count; i++)
        if (strcmp(g_config.recent[i], id) == 0) return i + 1;
    return 0;
}

static void push_log_raw(const char *line) {
    if (g.log_count >= LOG_MAX) {
        memmove(g.logs[0], g.logs[1], (LOG_MAX - 1) * LOG_LINE_LEN);
        g.log_count = LOG_MAX - 1;
    }
    snprintf(g.logs[g.log_count++], LOG_LINE_LEN, "%s", line);
    if (g.log_scroll > 0) g.log_scroll++;
}

static void strip_mc_ansi(const char *in, char *out, size_t out_size) {
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)in;
    while (*p && o + 1 < out_size) {
        if (*p == 0x1B) {
            p++;
            if (*p == '[') {
                p++;
                while (*p && !(*p >= '@' && *p <= '~')) p++;
                if (*p) p++;
            } else if (*p) p++;
            continue;
        }
        if (p[0] == 0xC2 && p[1] == 0xA7) { p += 2; if (*p) p++; continue; }
        if (*p == '\t') { out[o++] = ' '; p++; continue; }
        if (*p < 32 && *p != '\n') { p++; continue; }
        out[o++] = (char)*p++;
    }
    out[o] = '\0';
}

static int contains_ci(const char *hay, const char *needle) {
    if (!needle || !*needle) return 1;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nlen) return 1;
    }
    return 0;
}

static void recompute_counts(void) {
    memset(cat_counts, 0, sizeof(cat_counts));
    for (int i = 0; i < g.entry_count; i++) {
        int c = classify_version(&g.entries[i]);
        cat_counts[CAT_ALL]++;
        if (c >= 0 && c < CAT_COUNT) cat_counts[c]++;
    }
}

static void rebuild_filter(void) {
    g.vis_count = 0;
    unsigned char seen[VIS_MAX];
    memset(seen, 0, sizeof(seen));

    if (g.category == CAT_RECENT) {
        for (int r = 0; r < g_config.recent_count; r++) {
            for (int i = 0; i < g.entry_count && i < VIS_MAX; i++) {
                if (seen[i]) continue;
                if (strcmp(g.entries[i].id, g_config.recent[r]) == 0) {
                    seen[i] = 1;
                    if (contains_ci(g.entries[i].id, g.search) && g.vis_count < VIS_MAX)
                        g.vis[g.vis_count++] = i;
                    break;
                }
            }
        }
        for (int i = 0; i < g.entry_count && i < VIS_MAX; i++) {
            if (seen[i]) continue;
            if (contains_ci(g.entries[i].id, g.search) && g.vis_count < VIS_MAX)
                g.vis[g.vis_count++] = i;
        }
    } else {
        for (int i = 0; i < g.entry_count && i < VIS_MAX; i++) {
            int c = classify_version(&g.entries[i]);
            if (g.category != CAT_ALL && c != g.category) continue;
            if (!contains_ci(g.entries[i].id, g.search)) continue;
            g.vis[g.vis_count++] = i;
        }
    }

    if (g.selected >= g.vis_count) g.selected = g.vis_count > 0 ? g.vis_count - 1 : 0;
    if (g.selected < 0) g.selected = 0;
    if (g.top > g.selected) g.top = g.selected;
}

static void set_category(int cat) {
    if (cat < 0 || cat >= CAT_COUNT) return;
    g.category = cat;
    g.selected = 0;
    g.top = 0;
    rebuild_filter();
    vt_log("[OK ] %s: %s (%d/%d)",
           t("切换分类", "category"), cat_display(cat), g.vis_count, g.entry_count);
}

static void app(char **p, char *end, const char *fmt, ...) {
    if (*p >= end - 1) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(*p, (size_t)(end - *p), fmt, ap);
    va_end(ap);
    if (n > 0) { *p += n; if (*p > end) *p = end; }
}

static void app_spaces(char **p, char *end, int count) {
    while (count-- > 0 && *p < end - 1) *(*p)++ = ' ';
}

static void app_fit(char **p, char *end, const char *s, int width) {
    if (width <= 0) return;
    if (!s) s = "";
    int total = utf8_width(s);
    if (total <= width) {
        while (*s && *p < end - 1) *(*p)++ = *s++;
        app_spaces(p, end, width - total);
        return;
    }
    int target = width - 3;
    if (target < 0) target = 0;
    const unsigned char *u = (const unsigned char *)s;
    int cur = 0;
    while (*u) {
        int b = 1;
        int cw = utf8_char_width(u, &b);
        if (cur + cw > target) break;
        for (int i = 0; i < b && *p < end - 1; i++) *(*p)++ = (char)u[i];
        u += b;
        cur += cw;
    }
    if (width >= 3) {
        if (*p < end - 1) *(*p)++ = '.';
        if (*p < end - 1) *(*p)++ = '.';
        if (*p < end - 1) *(*p)++ = '.';
    }
    app_spaces(p, end, width - cur - (width >= 3 ? 3 : 0));
}

static int is_installed(const char *id) {
    char path[2048];
    snprintf(path, sizeof(path), "%s/versions/%s/%s.jar", g_config.game_dir, id, id);
    FILE *fp = fopen(path, "rb");
    if (fp) { fclose(fp); return 1; }
    return 0;
}

static void do_save_config(void) {
    if (config_save() == 0)
        vt_log("[OK ] %s (~/.voxelterm.conf)", t("配置已保存", "Config saved"));
    else
        vt_log("[ERR] %s", t("保存配置失败", "Config save failed"));
}

static void try_quit(void) {
    unsigned long long now = now_ms();
    int dl_active = 0;
    download_progress_get(&dl_active, NULL, NULL, NULL, 0);
    if (dl_active || g_job_active) {
        if (now < g.quit_confirm_until) {
            g.quit = 1;
            return;
        }
        g.quit_confirm_until = now + 3000ULL;
        vt_log("[WARN] %s",
               t("下载正在进行，再按一次 Esc 或 q 确认退出",
                 "Download in progress; press Esc or q again to quit"));
        return;
    }
    g.quit = 1;
}

static void *job_thread_fn(void *arg) {
    JobArg *ja = (JobArg *)arg;
    char err[256] = {0};
    VersionDetail d;
    memset(&d, 0, sizeof(d));

    download_log_worker("[info] %s %s.json...", t("正在获取", "Fetching"), ja->version_id);
    char *json = http_get_to_memory(ja->url, NULL);
    if (!json) {
        snprintf(err, sizeof(err), "%s", t("获取版本 JSON 失败", "failed to fetch version json"));
        goto fail;
    }
    if (version_detail_parse(json, &d) != 0) {
        free(json);
        snprintf(err, sizeof(err), "%s", t("解析版本 JSON 失败", "failed to parse version json"));
        goto fail;
    }
    free(json);

    download_log_worker("[info] %s %s ...", t("开始下载版本", "Downloading version"), ja->version_id);
    if (download_version(&d, ja->version_id) != 0) {
        snprintf(err, sizeof(err), "%s", t("下载失败", "download failed"));
        version_detail_free(&d);
        goto fail;
    }

    pthread_mutex_lock(&g_job_mutex);
    g_job_detail = d;
    g_job_ok = 1;
    g_job_error[0] = '\0';
    g_job_done = 1;
    pthread_mutex_unlock(&g_job_mutex);
    free(ja);
    return NULL;

fail:
    pthread_mutex_lock(&g_job_mutex);
    g_job_ok = 0;
    snprintf(g_job_error, sizeof(g_job_error), "%s", err);
    g_job_done = 1;
    pthread_mutex_unlock(&g_job_mutex);
    free(ja);
    return NULL;
}

static void start_install_or_launch(const char *ver_id, int do_launch) {
    if (g_job_active) {
        vt_log("[WARN] %s", t("已有下载任务进行中", "download already running"));
        return;
    }
    if (do_launch && !g_config.owner_verified) {
        vt_log("[ERR] %s",
               t("必须先完成正版登录验证：:login 或 ./voxelterm --login",
                 "Microsoft ownership verification required first: :login or ./voxelterm --login"));
        return;
    }
    if (!ver_id || !*ver_id) {
        vt_log("[ERR] %s", t("未指定版本", "no version specified"));
        return;
    }
    char *url = manifest_get_url(g.entries, g.entry_count, ver_id);
    if (!url) {
        vt_log("[ERR] %s: %s", t("找不到版本", "version not found"), ver_id);
        return;
    }

    JobArg *ja = calloc(1, sizeof(JobArg));
    snprintf(ja->version_id, sizeof(ja->version_id), "%s", ver_id);
    snprintf(ja->url, sizeof(ja->url), "%s", url);
    ja->do_launch = do_launch;
    free(url);

    snprintf(g_job_version, sizeof(g_job_version), "%s", ver_id);
    g_job_launch = do_launch;
    g_job_active = 1;
    pthread_mutex_lock(&g_job_mutex);
    g_job_done = 0;
    g_job_ok = 0;
    g_job_error[0] = '\0';
    memset(&g_job_detail, 0, sizeof(g_job_detail));
    pthread_mutex_unlock(&g_job_mutex);

    pthread_create(&g_job_thread, NULL, job_thread_fn, ja);
    vt_log("[info] %s %s", t("已开始后台下载", "started background download"), ver_id);
}

static void poll_job(void) {
    if (!g_job_active) return;

    int done = 0, ok = 0;
    char err[256];
    VersionDetail d;
    memset(&d, 0, sizeof(d));

    pthread_mutex_lock(&g_job_mutex);
    done = g_job_done;
    if (done) {
        ok = g_job_ok;
        snprintf(err, sizeof(err), "%s", g_job_error);
        if (ok) {
            d = g_job_detail;
            memset(&g_job_detail, 0, sizeof(g_job_detail));
        }
    }
    pthread_mutex_unlock(&g_job_mutex);

    if (!done) return;
    g_job_active = 0;

    if (!ok) {
        vt_log("[ERR] %s: %s", t("任务失败", "task failed"), err);
        return;
    }

    vt_log("[OK ] %s: %s", t("下载完成", "Download complete"), g_job_version);
    if (g_job_launch) {
        vt_log("[info] %s %s (%s)...",
               t("正在启动", "Launching"), g_job_version, g_config.username);
        launch_game(g_job_version, &d);
        rebuild_filter();
        if (g_config.launcher_visibility == 2) g.quit = 1;
    }
    version_detail_free(&d);
}

static int g_cmdline_nonempty(void) {
    for (const char *p = g.cmdline; *p; p++)
        if (!isspace((unsigned char)*p)) return 1;
    vt_log("[ERR] %s", t("内容不能为空", "value cannot be empty"));
    return 0;
}

static void cmdline_reset(void) {
    g.cmdline[0] = '\0';
    g.cmdlen = 0;
    g.cmd_cursor = 0;
}

static void cmd_insert_char(int ch) {
    if (g.cmdlen >= (int)sizeof(g.cmdline) - 1) return;
    memmove(g.cmdline + g.cmd_cursor + 1,
            g.cmdline + g.cmd_cursor,
            (size_t)(g.cmdlen - g.cmd_cursor + 1));
    g.cmdline[g.cmd_cursor++] = (char)ch;
    g.cmdlen++;
}

static void cmd_backspace(void) {
    if (g.cmd_cursor <= 0) return;
    memmove(g.cmdline + g.cmd_cursor - 1,
            g.cmdline + g.cmd_cursor,
            (size_t)(g.cmdlen - g.cmd_cursor + 1));
    g.cmd_cursor--;
    g.cmdlen--;
}

static void cmd_delete(void) {
    if (g.cmd_cursor >= g.cmdlen) return;
    memmove(g.cmdline + g.cmd_cursor,
            g.cmdline + g.cmd_cursor + 1,
            (size_t)(g.cmdlen - g.cmd_cursor));
    g.cmdlen--;
}

static void cmd_move_left(void) {
    if (g.cmd_cursor <= 0) return;
    g.cmd_cursor--;
    while (g.cmd_cursor > 0 &&
           ((unsigned char)g.cmdline[g.cmd_cursor] & 0xC0) == 0x80)
        g.cmd_cursor--;
}

static void cmd_move_right(void) {
    if (g.cmd_cursor >= g.cmdlen) return;
    g.cmd_cursor++;
    while (g.cmd_cursor < g.cmdlen &&
           ((unsigned char)g.cmdline[g.cmd_cursor] & 0xC0) == 0x80)
        g.cmd_cursor++;
}

static void start_edit(int field, const char *initial, const char *prompt) {
    g.edit_field = field;
    g.mode = MODE_COMMAND;
    snprintf(g.input_prompt, sizeof(g.input_prompt), "%s", prompt);
    snprintf(g.cmdline, sizeof(g.cmdline), "%s", initial ? initial : "");
    g.cmdlen = (int)strlen(g.cmdline);
    g.cmd_cursor = g.cmdlen;
}

static void apply_edit(void) {
    if (g.edit_field < 0) return;

    if (g.edit_field == 0) {
        char tmp[64];
        snprintf(tmp, sizeof(tmp), "%s", g.cmdline);
        char *s = tmp;
        while (*s && isspace((unsigned char)*s)) s++;
        char *e = s + strlen(s);
        while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
        if (!*s) {
            vt_log("[ERR] %s", t("用户名不能为空", "username cannot be empty"));
            return;
        }
        snprintf(g_config.username, sizeof(g_config.username), "%s", s);
        config_sync_uuid();
        do_save_config();
        vt_log("[OK ] %s = %s", t("用户名", "username"), g_config.username);
    } else if (g.edit_field == 1) {
        char in[128];
        snprintf(in, sizeof(in), "%s", g.cmdline);
        char *s = in;
        while (*s && isspace((unsigned char)*s)) s++;
        char *e = s + strlen(s);
        while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
        if (!*s || str_ieq(s, "auto")) {
            g_config.use_custom_uuid = false;
            config_sync_uuid();
            do_save_config();
            vt_log("[OK ] %s", t("UUID 模式已设为自动 (离线 MD5)", "UUID mode = Auto (offline MD5)"));
        } else {
            char norm[33];
            if (!uuid_normalize(s, norm)) {
                vt_log("[ERR] %s", t("UUID 无效（需要 32 位十六进制，可带连字符）",
                                     "invalid UUID (need 32 hex chars, dashes optional)"));
                return;
            }
            strcpy(g_config.uuid, norm);
            g_config.use_custom_uuid = true;
            do_save_config();
            vt_log("[OK ] %s", t("自定义 UUID 已应用", "custom UUID applied"));
        }
    } else if (g.edit_field == 2) {
        int m = atoi(g.cmdline);
        if (m < 256 || m > 65536) {
            vt_log("[ERR] %s", t("最大内存必须在 256 到 65536 MB 之间",
                                 "max memory must be 256..65536 MB"));
            return;
        }
        if (m < g_config.min_memory_mb) g_config.min_memory_mb = m;
        g_config.max_memory_mb = m;
        do_save_config();
        vt_log("[OK ] %s = %d MB", t("最大内存", "max_memory"), m);
    } else if (g.edit_field == 3) {
        int m = atoi(g.cmdline);
        if (m < 128 || m > 65536) {
            vt_log("[ERR] %s", t("最小内存必须在 128 到 65536 MB 之间",
                                 "min memory must be 128..65536 MB"));
            return;
        }
        if (m > g_config.max_memory_mb) {
            vt_log("[ERR] %s", t("最小内存不能大于最大内存",
                                 "min memory cannot exceed max memory"));
            return;
        }
        g_config.min_memory_mb = m;
        do_save_config();
        vt_log("[OK ] %s = %d MB", t("最小内存", "min_memory"), m);
    } else if (g.edit_field == 5) {
        if (!g_cmdline_nonempty()) return;
        snprintf(g_config.window_title_custom, sizeof(g_config.window_title_custom), "%s", g.cmdline);
        do_save_config();
        vt_log("[OK ] %s = %s", t("窗口标题", "window title"), g_config.window_title_custom);
    } else if (g.edit_field == 6) {
        if (!g_cmdline_nonempty()) return;
        snprintf(g_config.custom_text, sizeof(g_config.custom_text), "%s", g.cmdline);
        do_save_config();
        vt_log("[OK ] %s = %s", t("自定义文本", "custom text"), g_config.custom_text);
    } else if (g.edit_field == 7) {
        int w = atoi(g.cmdline);
        if (w < 320 || w > 7680) {
            vt_log("[ERR] %s", t("宽度必须在 320 到 7680 之间", "width must be 320..7680"));
            return;
        }
        g_config.window_width = w;
        do_save_config();
        vt_log("[OK ] %s = %d", t("窗口宽度", "window width"), w);
    } else if (g.edit_field == 8) {
        int h = atoi(g.cmdline);
        if (h < 240 || h > 4320) {
            vt_log("[ERR] %s", t("高度必须在 240 到 4320 之间", "height must be 240..4320"));
            return;
        }
        g_config.window_height = h;
        do_save_config();
        vt_log("[OK ] %s = %d", t("窗口高度", "window height"), h);
    }

    g.edit_field = -1;
    g.mode = MODE_NORMAL;
    cmdline_reset();
}

static void switch_language(int lang) {
    g_config.lang = (lang == 1) ? 1 : 0;
    do_save_config();
    vt_log("[OK ] %s", t("语言已切换为中文", "Language switched to English"));
}

static void cmd_help(void) {
    vt_log("== %s ==", t("VoxelTerm 帮助", "VoxelTerm Help"));
    vt_log("%s", t("声明: VoxelTerm 是独立第三方项目，与 Mojang Studios、Microsoft 及 Minecraft 官方无任何关联或认可关系。",
                   "Disclaimer: VoxelTerm is an independent third-party project. Not affiliated with, endorsed by, or approved by Mojang Studios or Microsoft."));
    vt_log(":login = %s", t("必须先完成微软正版登录验证", "Microsoft ownership verification is required first"));
    vt_log("%s", t("分类: 1=最近 2=正式 3=快照 4=愚人节 5=远古 6=全部  [ ] / h l 切换",
                   "Category: 1=Recent 2=Release 3=Snapshot 4=April 5=Legacy 6=All  [ ] / h l cycle"));
    vt_log("%s", t("普通模式: j/k 移动 | gg/G 顶/底 | Ctrl-D/U 半页 | Tab 切换面板",
                   "Normal: j/k move | gg/G top/bottom | Ctrl-D/U half-page | Tab switch pane"));
    vt_log("%s", t("          Enter 启动 | i 安装 | / 搜索 | n 下一个 | s 保存配置",
                   "        Enter launch | i install | / search | n next | s save config"));
    vt_log("%s", t("          : 命令 | yy 复制 ID | p 粘贴为 :launch | ? 帮助",
                   "        : command | yy yank id | p paste as :launch | ? help"));
    vt_log("%s", t("          r 重载清单 | Esc 返回/清空搜索/退出 | q 退出",
                   "        r reload manifest | Esc back/clear/quit | q quit"));
    vt_log("%s", t("命令: :login  :menu  :account  :launchopts  :language zh|en  :username <名>  :uuid <auto|hex>",
                   "Commands: :login  :menu  :account  :launchopts  :language zh|en  :username <name>  :uuid <auto|hex>"));
    vt_log("%s", t("      :cat recent|release|snapshot|april|legacy|all  :set k=v  :reload/:e  :clear  :w  :q",
                   "      :cat recent|release|snapshot|april|legacy|all  :set k=v  :reload/:e  :clear  :w  :q"));
    show_toast(4, "%s", t("帮助已输出到日志", "Help printed to log"));
}

static void execute_command(const char *raw) {
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", raw);
    char *argv[16];
    int argc = 0;
    for (char *tok = strtok(buf, " \t"); tok && argc < 16; tok = strtok(NULL, " \t"))
        argv[argc++] = tok;
    if (argc == 0) return;

    if (g.hist_count < HIST_MAX) snprintf(g.hist[g.hist_count++], 256, "%s", raw);
    else {
        memmove(g.hist[0], g.hist[1], (HIST_MAX - 1) * 256);
        snprintf(g.hist[HIST_MAX - 1], 256, "%s", raw);
    }
    g.hist_pos = g.hist_count;

    const char *c = argv[0];
    if (!strcmp(c, "q") || !strcmp(c, "quit") || !strcmp(c, "qa") || !strcmp(c, "q!")) {
        try_quit();
        return;
    }
    if (!strcmp(c, "help") || !strcmp(c, "h") || !strcmp(c, "?")) {
        cmd_help();
        return;
    }
    if (!strcmp(c, "login") || !strcmp(c, "auth")) {
        vt_log("[info] %s", t("开始微软设备码登录...", "Starting Microsoft device code login..."));
        AuthResult ar;
        if (auth_device_code_login(&ar) != 0) {
            vt_log("[ERR] %s", t("正版登录失败", "Microsoft login failed"));
        } else {
            g_config.owner_verified = true;
            g_config.login_method = 1;
            snprintf(g_config.mc_access_token, sizeof(g_config.mc_access_token), "%s", ar.access_token);
            snprintf(g_config.mc_uuid, sizeof(g_config.mc_uuid), "%s", ar.uuid);
            snprintf(g_config.mc_username, sizeof(g_config.mc_username), "%s", ar.username);
            snprintf(g_config.username, sizeof(g_config.username), "%s", ar.username);
            do_save_config();
            vt_log("[OK ] %s: %s", t("正版登录成功", "Microsoft login success"), ar.username);
            vt_log("[OK ] UUID: %s", ar.uuid);
        }
        return;
    }
    if (!strcmp(c, "lang") || !strcmp(c, "language")) {
        if (argc >= 2) {
            if (str_ieq(argv[1], "en") || !strcmp(argv[1], "1")) switch_language(1);
            else if (str_ieq(argv[1], "zh") || !strcmp(argv[1], "0")) switch_language(0);
            else vt_log("[ERR] %s: lang zh|en", t("用法错误", "usage"));
        } else switch_language(g_config.lang ? 0 : 1);
        return;
    }
    if (!strcmp(c, "menu") || !strcmp(c, "m")) {
        g.view = VIEW_MENU;
        g.menu_sel = 0;
        g.mode = MODE_NORMAL;
        vt_log("[OK ] %s", t("已打开控制中心菜单", "Opened Control Center"));
        return;
    }
    if (!strcmp(c, "launchopts") || !strcmp(c, "launch_options")) {
        g.view = VIEW_LAUNCH;
        g.launch_sel = 0;
        g.mode = MODE_NORMAL;
        vt_log("[OK ] %s", t("已打开启动设置", "Opened Launch Settings"));
        return;
    }
    if (!strcmp(c, "account") || !strcmp(c, "user") || !strcmp(c, "uuid")) {
        if (!strcmp(c, "account") || !strcmp(c, "user")) {
            g.view = VIEW_ACCOUNT;
            g.acct_sel = 0;
            g.mode = MODE_NORMAL;
            vt_log("[OK ] %s", t("已打开账号设置", "Opened Account Setup"));
            return;
        }
        if (argc < 2) {
            char dashed[40];
            uuid_dashed(g_config.uuid, dashed);
            vt_log("[info] UUID %s=%s %s", t("模式", "mode"),
                   g_config.use_custom_uuid ? t("自定义", "custom") : t("自动", "auto"), dashed);
            return;
        }
        if (!strcmp(argv[1], "auto")) {
            g_config.use_custom_uuid = false;
            config_sync_uuid();
            do_save_config();
            vt_log("[OK ] %s", t("UUID 模式 = 自动", "UUID mode = Auto"));
        } else {
            char norm[33];
            if (!uuid_normalize(argv[1], norm)) {
                vt_log("[ERR] %s", t("UUID 无效", "invalid UUID"));
                return;
            }
            strcpy(g_config.uuid, norm);
            g_config.use_custom_uuid = true;
            do_save_config();
            vt_log("[OK ] %s", t("自定义 UUID 已应用", "custom UUID applied"));
        }
        return;
    }
    if (!strcmp(c, "username")) {
        if (argc < 2) {
            vt_log("[info] %s = %s", t("用户名", "username"), g_config.username);
            return;
        }
        snprintf(g_config.username, sizeof(g_config.username), "%s", argv[1]);
        config_sync_uuid();
        do_save_config();
        vt_log("[OK ] %s = %s", t("用户名", "username"), g_config.username);
        return;
    }
    if (!strcmp(c, "cat") || !strcmp(c, "category") || !strcmp(c, "filter")) {
        if (argc < 2) {
            vt_log("[ERR] %s", t("用法: :cat recent|release|snapshot|april|legacy|all",
                                 "usage: :cat recent|release|snapshot|april|legacy|all"));
            return;
        }
        int cat = cat_from_arg(argv[1]);
        if (cat < 0) {
            vt_log("[ERR] %s: %s", t("未知分类", "unknown category"), argv[1]);
            return;
        }
        set_category(cat);
        return;
    }
    if (!strcmp(c, "clear") || !strcmp(c, "noh")) {
        g.search[0] = '\0';
        rebuild_filter();
        vt_log("[OK ] %s", t("已清除搜索", "search cleared"));
        return;
    }
    if (!strcmp(c, "w") || !strcmp(c, "write") || !strcmp(c, "save")) {
        do_save_config();
        return;
    }
    if (!strcmp(c, "e") || !strcmp(c, "reload")) {
        vt_log("[info] %s", t("正在重新加载版本清单...", "Reloading manifest..."));
        VersionEntry *ne = NULL;
        int nc = 0;
        if (manifest_fetch(&ne, &nc) == 0) {
            free(g.entries);
            g.entries = ne;
            g.entry_count = nc;
            recompute_counts();
            rebuild_filter();
            vt_log("[OK ] %s %d %s", t("已加载", "Loaded"), nc, t("个版本", "versions"));
        } else {
            vt_log("[ERR] %s", t("重载清单失败", "manifest reload failed"));
        }
        return;
    }
    if (!strcmp(c, "set")) {
        if (argc < 2) { vt_log("[ERR] %s", t("用法: set key=value", "usage: set key=value")); return; }
        char *eq = strchr(argv[1], '=');
        if (!eq) { vt_log("[ERR] %s", t("需要 key=value 格式", "expected key=value")); return; }
        *eq = '\0';
        const char *k = argv[1], *v = eq + 1;
        if (!strcmp(k, "max_memory")) {
            int m = atoi(v);
            if (m < 256 || m > 65536) { vt_log("[ERR] invalid max_memory"); return; }
            if (m < g_config.min_memory_mb) g_config.min_memory_mb = m;
            g_config.max_memory_mb = m;
            do_save_config();
            vt_log("[OK ] %s = %d MB", t("最大内存", "max_memory"), m);
        } else if (!strcmp(k, "min_memory")) {
            int m = atoi(v);
            if (m < 128 || m > g_config.max_memory_mb) { vt_log("[ERR] invalid min_memory"); return; }
            g_config.min_memory_mb = m;
            do_save_config();
            vt_log("[OK ] %s = %d MB", t("最小内存", "min_memory"), m);
        } else if (!strcmp(k, "java")) {
            snprintf(g_config.java_path, sizeof(g_config.java_path), "%s", v);
            do_save_config();
            vt_log("[OK ] java = %s", g_config.java_path);
        } else if (!strcmp(k, "username")) {
            snprintf(g_config.username, sizeof(g_config.username), "%s", v);
            config_sync_uuid();
            do_save_config();
            vt_log("[OK ] %s = %s", t("用户名", "username"), g_config.username);
        } else if (!strcmp(k, "game_dir")) {
            snprintf(g_config.game_dir, sizeof(g_config.game_dir), "%s", v);
            do_save_config();
            vt_log("[OK ] game_dir = %s", g_config.game_dir);
        } else {
            vt_log("[ERR] %s: %s", t("未知配置项", "unknown key"), k);
        }
        return;
    }
    if (!strcmp(c, "install") || !strcmp(c, "i")) {
        const char *id = (argc >= 2) ? argv[1] :
            (g.vis_count > 0 ? g.entries[g.vis[g.selected]].id : NULL);
        start_install_or_launch(id, 0);
        return;
    }
    if (!strcmp(c, "launch") || !strcmp(c, "l")) {
        const char *id = (argc >= 2) ? argv[1] :
            (g.vis_count > 0 ? g.entries[g.vis[g.selected]].id : NULL);
        start_install_or_launch(id, 1);
        return;
    }
    vt_log("[ERR] %s: %s", t("未知命令", "unknown command"), c);
}

void tui_tail_game_log(const char *latest_log, const char *jvm_log) {
    g.tail_active = 1;
    snprintf(g.tail_latest, sizeof(g.tail_latest), "%s", latest_log ? latest_log : "");
    snprintf(g.tail_jvm, sizeof(g.tail_jvm), "%s", jvm_log ? jvm_log : "");
    g.tail_current[0] = '\0';
    g.tail_offset = 0;
    g.tail_line_len = 0;
    g.tail_line[0] = '\0';
}

void tui_stop_tail(void) {
    g.tail_active = 0;
}

static int read_tail_file(const char *path, char *out, size_t out_size, long long *offset) {
    if (!path || !*path) return 0;
#ifdef _WIN32
    HANDLE h = CreateFileA(path, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz)) { CloseHandle(h); return 0; }
    long long fsize = sz.QuadPart;
    if (fsize < *offset) { *offset = 0; g.tail_line_len = 0; }
    if (fsize <= *offset) { CloseHandle(h); return 0; }
    LARGE_INTEGER pos; pos.QuadPart = *offset;
    SetFilePointerEx(h, pos, NULL, FILE_BEGIN);
    long long remain = fsize - *offset;
    long long max_read = (long long)out_size - 1;
    DWORD to_read = (DWORD)(remain > max_read ? max_read : remain);
    DWORD got = 0;
    BOOL ok = ReadFile(h, out, to_read, &got, NULL);
    CloseHandle(h);
    if (!ok || got == 0) return 0;
    out[got] = '\0';
    *offset += got;
    return (int)got;
#else
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    fseek(fp, 0, SEEK_END);
    long fsize = ftell(fp);
    if (fsize < *offset) { *offset = 0; g.tail_line_len = 0; }
    if (fsize <= *offset) { fclose(fp); return 0; }
    fseek(fp, (long)*offset, SEEK_SET);
    long long remain = (long long)fsize - *offset;
    long long max_read = (long long)out_size - 1;
    size_t to_read = (size_t)(remain > max_read ? max_read : remain);
    size_t got = fread(out, 1, to_read, fp);
    fclose(fp);
    if (got == 0) return 0;
    out[got] = '\0';
    *offset += (long long)got;
    return (int)got;
#endif
}

static int tui_poll_game_log(void) {
    if (!g.tail_active) return 0;
    const char *chosen = NULL;
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (g.tail_latest[0] &&
        GetFileAttributesExA(g.tail_latest, GetFileExInfoStandard, &fad) &&
        (fad.nFileSizeHigh > 0 || fad.nFileSizeLow > 0))
        chosen = g.tail_latest;
    else if (g.tail_jvm[0] &&
        GetFileAttributesExA(g.tail_jvm, GetFileExInfoStandard, &fad) &&
        (fad.nFileSizeHigh > 0 || fad.nFileSizeLow > 0))
        chosen = g.tail_jvm;
#else
    FILE *fp = NULL;
    if (g.tail_latest[0] && (fp = fopen(g.tail_latest, "rb")) != NULL) {
        fseek(fp, 0, SEEK_END);
        if (ftell(fp) > 0) chosen = g.tail_latest;
        fclose(fp);
    }
    if (!chosen && g.tail_jvm[0] && (fp = fopen(g.tail_jvm, "rb")) != NULL) {
        fseek(fp, 0, SEEK_END);
        if (ftell(fp) > 0) chosen = g.tail_jvm;
        fclose(fp);
    }
#endif
    if (!chosen) return 0;
    if (strcmp(g.tail_current, chosen) != 0) {
        snprintf(g.tail_current, sizeof(g.tail_current), "%s", chosen);
        g.tail_offset = 0;
        g.tail_line_len = 0;
    }
    char buf[4096];
    int got = read_tail_file(chosen, buf, sizeof(buf), &g.tail_offset);
    if (got <= 0) return 0;
    int changed = 0;
    for (int i = 0; i < got; i++) {
        char c = buf[i];
        if (c == '\r') continue;
        if (c == '\n') {
            g.tail_line[g.tail_line_len] = '\0';
            if (g.tail_line_len > 0) {
                char clean[LOG_LINE_LEN];
                strip_mc_ansi(g.tail_line, clean, sizeof(clean));
                if (clean[0]) {
                    char out[LOG_LINE_LEN];
                    snprintf(out, sizeof(out), "[MC] %s", clean);
                    push_log_raw(out);
                    changed = 1;
                }
            }
            g.tail_line_len = 0;
        } else if (g.tail_line_len < LOG_LINE_LEN - 1) {
            g.tail_line[g.tail_line_len++] = c;
        }
    }
    return changed;
}

static int tui_getch(void) {
#ifdef _WIN32
    int c = _getch();
    if (c == 0 || c == 0xE0) {
        int c2 = _getch();
        switch (c2) {
        case 72: return KEY_UP;
        case 80: return KEY_DOWN;
        case 75: return KEY_LEFT;
        case 77: return KEY_RIGHT;
        case 73: return KEY_PGUP;
        case 81: return KEY_PGDN;
        case 71: return KEY_HOME;
        case 79: return KEY_END;
        case 83: return KEY_DEL;
        default: return 0;
        }
    }
    return c;
#else
    unsigned char c;
    ssize_t n = read(STDIN_FILENO, &c, 1);
    if (n <= 0) return 0;

    if (c == 27) {
        unsigned char s1, s2;
        if (read(STDIN_FILENO, &s1, 1) != 1) return 27;
        if (s1 != '[') return 27;
        if (read(STDIN_FILENO, &s2, 1) != 1) return 27;
        switch (s2) {
        case 'A': return KEY_UP;
        case 'B': return KEY_DOWN;
        case 'C': return KEY_RIGHT;
        case 'D': return KEY_LEFT;
        case 'H': return KEY_HOME;
        case 'F': return KEY_END;
        case '3': { unsigned char s3; (void)read(STDIN_FILENO, &s3, 1); return KEY_DEL; }
        case '5': { unsigned char s3; (void)read(STDIN_FILENO, &s3, 1); return KEY_PGUP; }
        case '6': { unsigned char s3; (void)read(STDIN_FILENO, &s3, 1); return KEY_PGDN; }
        default: return 0;
        }
    }
    return (int)c;
#endif
}

static void draw_box_top(char **p, char *end, int width, const char *title, int active) {
    char buf[160];
    snprintf(buf, sizeof(buf), "+-- %s ", title);
    int len = utf8_width(buf);
    app(p, end, "\x1b[%dm%s", active ? 36 : 33, buf);
    int dashes = width - len - 1;
    if (dashes < 0) dashes = 0;
    for (int i = 0; i < dashes; i++) app(p, end, "-");
    app(p, end, "+\x1b[0m");
}

static void draw_box_bottom(char **p, char *end, int width, int active) {
    app(p, end, "\x1b[%dm+", active ? 36 : 33);
    for (int i = 0; i < width - 2; i++) app(p, end, "-");
    app(p, end, "+\x1b[0m");
}

static void draw_main_view(char **p, char *end, int W, int H);
static void draw_menu_view(char **p, char *end, int W, int H);
static void draw_account_view(char **p, char *end, int W, int H);
static void draw_launch_view(char **p, char *end, int W, int H);

static void tui_redraw(void) {
    if (!g_tui_active) return;
#ifdef _WIN32
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (GetConsoleScreenBufferInfo(hOut, &csbi)) {
        g.cols = csbi.srWindow.Right - csbi.srWindow.Left + 1;
        g.rows = csbi.srWindow.Bottom - csbi.srWindow.Top + 1;
    }
#else
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 &&
        ws.ws_col > 0 && ws.ws_row > 0) {
        g.cols = ws.ws_col;
        g.rows = ws.ws_row;
    }
#endif
    if (g.cols < 70 || g.rows < 14) {
        char *p = g_frame, *end = g_frame + sizeof(g_frame);
        app(&p, end, "\x1b[2J\x1b[H");
        app(&p, end, "%s (%dx%d)\r\n",
            t("VoxelTerm: 终端太小，至少需要 70x14", "VoxelTerm: terminal too small. Need at least 70x14"),
            g.cols, g.rows);
        app(&p, end, "\x1b[?25l");
        fwrite(g_frame, 1, (size_t)(p - g_frame), stdout);
        fflush(stdout);
        return;
    }

    char *p = g_frame, *end = g_frame + sizeof(g_frame);
    int W = g.cols, H = g.rows;
    app(&p, end, "\x1b[?25l\x1b[H");

    int toast_active = (g.toast.type != 0 && now_ms() < g.toast.until_ms);
    int toast_w = 0;
    char toast_line[320] = "";
    if (toast_active) {
        const char *icon = g.toast.type == 1 ? "OK" :
                           g.toast.type == 2 ? "ERR" :
                           g.toast.type == 3 ? "!" : "i";
        snprintf(toast_line, sizeof(toast_line), " %s %s ", icon, g.toast.msg);
        toast_w = utf8_width(toast_line) + 2;
        if (toast_w > W / 2) toast_w = W / 2;
    }

    int title_w = toast_active ? (W - toast_w) : W;
    app(&p, end, "\x1b[36;1m");
    if (g.view == VIEW_MENU) {
        app_fit(&p, end, t(" VoxelTerm | 控制中心菜单 ", " VoxelTerm | Control Center "), title_w);
    } else if (g.view == VIEW_ACCOUNT) {
        app_fit(&p, end, t(" VoxelTerm | 账号与 UUID 设置 ", " VoxelTerm | Account & UUID Setup "), title_w);
    } else if (g.view == VIEW_LAUNCH) {
        app_fit(&p, end, t(" VoxelTerm | 启动设置 ", " VoxelTerm | Launch Options "), title_w);
    } else {
        char tbuf[512];
        snprintf(tbuf, sizeof(tbuf), " VoxelTerm %s (unofficial) | Java: %s ",
                 VOXELTERM_VERSION, g_config.java_path);
        app_fit(&p, end, tbuf, title_w);
    }
    app(&p, end, "\x1b[0m");

    if (toast_active) {
        int bg = g.toast.type == 1 ? 42 :
                 g.toast.type == 2 ? 41 :
                 g.toast.type == 3 ? 43 : 46;
        int fg = g.toast.type == 2 ? 97 : 30;
        app(&p, end, "\x1b[%d;%d;1m", bg, fg);
        app_fit(&p, end, toast_line, toast_w);
        app(&p, end, "\x1b[0m");
    }
    app(&p, end, "\x1b[K\r\n");

    if (g.view == VIEW_MENU) draw_menu_view(&p, end, W, H);
    else if (g.view == VIEW_ACCOUNT) draw_account_view(&p, end, W, H);
    else if (g.view == VIEW_LAUNCH) draw_launch_view(&p, end, W, H);
    else draw_main_view(&p, end, W, H);

    int dl_active = 0, dl_total = 0, dl_done = 0;
    char dl_cur[256] = {0};
    download_progress_get(&dl_active, &dl_total, &dl_done, dl_cur, sizeof(dl_cur));

    if (dl_active || g_job_active) app(&p, end, "\x1b[42;30;1m");
    else if (g.mode == MODE_NORMAL && g.edit_field < 0) app(&p, end, "\x1b[44;97;1m");
    else app(&p, end, "\x1b[43;30;1m");

    if (dl_active) {
        int barw = W - 82;
        if (barw < 8) barw = 8;
        if (barw > 40) barw = 40;
        int fill = dl_total > 0 ? (int)((long long)dl_done * barw / dl_total) : 0;
        char bar[64];
        for (int i = 0; i < barw; i++) bar[i] = (i < fill) ? '#' : '-';
        bar[barw] = '\0';
        int pct = dl_total > 0 ? dl_done * 100 / dl_total : 0;

        double sp = download_speed_bps();
        char spbuf[64] = "";
        if (sp > 0.0)
            snprintf(spbuf, sizeof(spbuf), " %.1f MB/s", sp / 1048576.0);

        char line[512];
        snprintf(line, sizeof(line), " %s [%s] %d/%d %d%%%s %s ",
                 t("下载中", "Downloading"), bar, dl_done, dl_total, pct, spbuf, dl_cur);
        app_fit(&p, end, line, W);
    } else if (g_job_active) {
        char line[128];
        snprintf(line, sizeof(line), " %s %s ...", t("准备中", "Preparing"), g_job_version);
        app_fit(&p, end, line, W);
    } else {
        const char *mode_str = (g.edit_field >= 0) ? t("编辑", "EDIT") :
                               g.mode == MODE_NORMAL ? t("普通", "NORMAL") :
                               g.mode == MODE_COMMAND ? t("命令", "COMMAND") : t("搜索", "SEARCH");
        const char *view_str = g.view == VIEW_MENU ? t("菜单", "MENU") :
                               g.view == VIEW_ACCOUNT ? t("账号", "ACCOUNT") :
                               g.view == VIEW_LAUNCH ? t("启动", "LAUNCH") :
                               (g.active_pane == 0 ? t("版本", "VER") :
                                g.active_pane == 1 ? t("详情", "DET") : t("日志", "LOG"));
        char status[512];
        snprintf(status, sizeof(status), " %s | %s:%s | %s:%s | %s:%d..%dM | %s:%s %d/%d ",
                 mode_str, t("视图", "View"), view_str,
                 t("用户", "User"), g_config.username,
                 t("内存", "Mem"), g_config.min_memory_mb, g_config.max_memory_mb,
                 t("分类", "Cat"), cat_key(g.category), g.vis_count, g.entry_count);
        app_fit(&p, end, status, W);
    }
    app(&p, end, "\x1b[0m\x1b[K\r\n");

    if (g.edit_field >= 0) {
        app(&p, end, "%s%s", g.input_prompt, g.cmdline);
    } else if (g.mode == MODE_COMMAND) {
        app(&p, end, ":%s", g.cmdline);
    } else if (g.mode == MODE_SEARCH) {
        app(&p, end, "/%s", g.cmdline);
    } else {
        const char *hint;
        if (g.view == VIEW_VERSIONS) {
            if (g.active_pane == 2)
                hint = t(" 日志: j/k 滚动 | G 跟随底部 | Tab 切换面板 | Esc/q 退出",
                         " Log: j/k scroll | G tail | Tab switch pane | Esc/q quit");
            else
                hint = t(" j/k 选择 | Enter 启动 | i 安装 | m 菜单 | :login 登录 | / 搜索 | s 保存 | ? 帮助 | q/Esc 退出",
                         " j/k move | Enter launch | i install | m menu | :login verify | / search | s save | ? help | q/Esc quit");
        } else if (g.view == VIEW_MENU) {
            hint = t(" j/k 选择 | Enter 打开 | 1-7 快速选择 | s 保存配置 | Esc 返回",
                     " j/k select | Enter open | 1-7 quick select | s save | Esc back");
        } else if (g.view == VIEW_ACCOUNT) {
            hint = t(" j/k 选择 | Enter 编辑/切换 | s 保存配置 | Esc 返回",
                     " j/k select | Enter edit/toggle | s save | Esc back");
        } else {
            hint = t(" j/k 选择 | Enter/左右 修改 | s 保存配置 | Esc 返回",
                     " j/k select | Enter/Left-Right change | s save | Esc back");
        }
        app(&p, end, "\x1b[90m");
        app_fit(&p, end, hint, W);
        app(&p, end, "\x1b[0m");
    }
    app(&p, end, "\x1b[K");

    if (g.mode == MODE_NORMAL && g.edit_field < 0) {
        app(&p, end, "\x1b[?25l");
    } else {
        char before[256];
        int n = g.cmd_cursor;
        if (n > (int)sizeof(before) - 1) n = (int)sizeof(before) - 1;
        memcpy(before, g.cmdline, (size_t)n);
        before[n] = '\0';
        int col = 1 + utf8_width(before);
        if (g.edit_field >= 0) col += utf8_width(g.input_prompt);
        else if (g.mode == MODE_COMMAND || g.mode == MODE_SEARCH) col += 1;
        app(&p, end, "\x1b[%d;%dH\x1b[?25h", H, col);
    }

    fwrite(g_frame, 1, (size_t)(p - g_frame), stdout);
    fflush(stdout);
}

static void draw_main_view(char **p, char *end, int W, int H) {
    int main_h = H - 3;
    int left_w = W * 40 / 100;
    if (left_w < 34) left_w = 34;
    if (left_w > 52) left_w = 52;
    int right_w = W - left_w;
    int top_h = main_h / 2;
    int bot_h = main_h - top_h;
    int content_h = main_h - 2;
    if (g.selected < g.top) g.top = g.selected;
    if (g.selected >= g.top + content_h) g.top = g.selected - content_h + 1;
    if (g.top < 0) g.top = 0;

    for (int r = 0; r < main_h; r++) {
        int left_active = (g.active_pane == 0);
        if (r == 0) {
            const char *tabs_zh_full[CAT_COUNT] = { "1:最近", "2:正式", "3:快照", "4:愚人", "5:远古", "6:全部" };
            const char *tabs_en_full[CAT_COUNT] = { "1:Rec", "2:Rel", "3:Snp", "4:Apr", "5:Old", "6:All" };
            const char *tabs_zh_short[CAT_COUNT] = { "1近", "2正", "3快", "4愚", "5远", "6全" };
            const char *tabs_en_short[CAT_COUNT] = { "1R", "2L", "3S", "4A", "5O", "6A" };
            const char **tabs = (left_w >= 50) ?
                ((g_config.lang == 1) ? tabs_en_full : tabs_zh_full) :
                ((g_config.lang == 1) ? tabs_en_short : tabs_zh_short);
            app(p, end, "\x1b[%dm+-- ", left_active ? 36 : 33);
            int used = 4;
            for (int c = 0; c < CAT_COUNT; c++) {
                int sel = (c == g.category);
                if (sel) app(p, end, "\x1b[46;30;1m");
                else app(p, end, "\x1b[%dm", left_active ? 36 : 33);
                app(p, end, "%s", tabs[c]);
                if (sel) app(p, end, "\x1b[%dm", left_active ? 36 : 33);
                used += utf8_width(tabs[c]);
                if (c + 1 < CAT_COUNT) { app(p, end, " "); used++; }
            }
            int dashes = left_w - used - 1;
            if (dashes < 0) dashes = 0;
            for (int i = 0; i < dashes; i++) app(p, end, "-");
            app(p, end, "+\x1b[0m");
        } else if (r == main_h - 1) {
            draw_box_bottom(p, end, left_w, left_active);
        } else {
            int row_idx = g.top + (r - 1);
            app(p, end, "\x1b[%dm|\x1b[0m", left_active ? 36 : 33);
            if (row_idx < g.vis_count) {
                VersionEntry *e = &g.entries[g.vis[row_idx]];
                int sel = (row_idx == g.selected);
                int cat = classify_version(e);
                int rank = recent_rank(e->id);
                if (sel) app(p, end, "\x1b[46;30;1m");
                else if (cat == CAT_APRIL_FOOLS) app(p, end, "\x1b[35m");
                app(p, end, " ");
                app_fit(p, end, e->id, 18);
                app(p, end, " ");
                app_fit(p, end, e->type, 8);
                app(p, end, "%c", is_installed(e->id) ? '*' : (rank ? '+' : ' '));
                if (sel || cat == CAT_APRIL_FOOLS) app(p, end, "\x1b[0m");
                int used = 1 + 18 + 1 + 8 + 1;
                app_spaces(p, end, left_w - 2 - used);
            } else {
                app_spaces(p, end, left_w - 2);
            }
            app(p, end, "\x1b[%dm|\x1b[0m", left_active ? 36 : 33);
        }

        if (r < top_h) {
            int det_active = (g.active_pane == 1);
            if (r == 0) draw_box_top(p, end, right_w, t("详情", "Detail"), det_active);
            else if (r == top_h - 1) draw_box_bottom(p, end, right_w, det_active);
            else {
                app(p, end, "\x1b[%dm|\x1b[0m", det_active ? 36 : 33);
                char line[256] = "";
                int inner = right_w - 2;
                if (g.vis_count > 0) {
                    VersionEntry *e = &g.entries[g.vis[g.selected]];
                    int rank = recent_rank(e->id);
                    switch (r - 1) {
                    case 0: snprintf(line, sizeof(line), " %s: %s", t("ID", "ID"), e->id); break;
                    case 1: snprintf(line, sizeof(line), " %s: %s", t("类型", "Type"), e->type); break;
                    case 2: snprintf(line, sizeof(line), " %s: %s", t("分类", "Category"), cat_display(classify_version(e))); break;
                    case 3: snprintf(line, sizeof(line), " %s: %d / %d (%d)", t("序号", "Index"), g.selected + 1, g.vis_count, g.entry_count); break;
                    case 4: snprintf(line, sizeof(line), " %s: %s", t("已安装", "Installed"), is_installed(e->id) ? t("是", "yes") : t("否", "no")); break;
                    case 5:
                        if (rank) snprintf(line, sizeof(line), " %s: #%d", t("最近启动", "Last played"), rank);
                        else snprintf(line, sizeof(line), " %s: %s", t("最近启动", "Last played"), t("无", "never"));
                        break;
                    case 6: snprintf(line, sizeof(line), " %s: %s %s", t("账号", "Account"), g_config.username,
                                     g_config.use_custom_uuid ? t("(自定义 UUID)", "(custom UUID)") : t("(离线 UUID)", "(offline UUID)")); break;
                    case 7: snprintf(line, sizeof(line), " %s: %d..%d MB", t("内存", "Memory"), g_config.min_memory_mb, g_config.max_memory_mb); break;
                    case 8: snprintf(line, sizeof(line), " %s: %.100s", t("游戏目录", "GameDir"), g_config.game_dir); break;
                    case 9: snprintf(line, sizeof(line), " %s: %s", t("搜索", "Search"), g.search[0] ? g.search : t("(无)", "(none)")); break;
                    case 10: snprintf(line, sizeof(line), " %s: %s", t("寄存器", "Register"), g.reg[0] ? g.reg : t("(空)", "(empty)")); break;
                    default:
                        if (r - 1 == 12)
                            snprintf(line, sizeof(line), " %s",
                                     t("m:菜单 | 1-6 分类 | Enter 启动 | i 安装 | / 搜索",
                                       "m:Menu | 1-6 cat | Enter launch | i install | / search"));
                        break;
                    }
                } else if (r == 1) {
                    snprintf(line, sizeof(line), " %s", t("当前分类下没有匹配的版本", "No matching versions"));
                }
                app_fit(p, end, line, inner);
                app(p, end, "\x1b[%dm|\x1b[0m", det_active ? 36 : 33);
            }
        } else {
            int log_active = (g.active_pane == 2);
            int lr = r - top_h;
            if (lr == 0) {
                char title[80];
                snprintf(title, sizeof(title), "%s (%d)%s%s", t("日志", "Log"), g.log_count,
                         g.tail_active ? t(" [实时]", " [LIVE]") : "",
                         g.log_scroll > 0 ? t(" [已滚动]", " [SCROLL]") : "");
                draw_box_top(p, end, right_w, title, log_active);
            } else if (lr == bot_h - 1) {
                draw_box_bottom(p, end, right_w, log_active);
            } else {
                int visible = bot_h - 2;
                int bottom = g.log_count - g.log_scroll;
                int start = bottom > visible ? bottom - visible : 0;
                if (start < 0) start = 0;
                int li = start + (lr - 1);
                app(p, end, "\x1b[%dm|\x1b[0m", log_active ? 36 : 33);
                if (li >= 0 && li < g.log_count) {
                    const char *l = g.logs[li];
                    int color = 0;
                    if (!strncmp(l, "[ERR", 4) || strstr(l, "ERROR") || strstr(l, "Exception") || strstr(l, "FATAL")) color = 31;
                    else if (!strncmp(l, "[OK", 3)) color = 32;
                    else if (!strncmp(l, "[get", 4) || !strncmp(l, "[unzip", 6) || !strncmp(l, "[MC]", 4)) color = 36;
                    else if (!strncmp(l, "[skip", 5)) color = 90;
                    else if (strstr(l, "WARN")) color = 33;
                    if (color) app(p, end, "\x1b[%dm", color);
                    app_fit(p, end, l, right_w - 2);
                    if (color) app(p, end, "\x1b[0m");
                } else app_spaces(p, end, right_w - 2);
                app(p, end, "\x1b[%dm|\x1b[0m", log_active ? 36 : 33);
            }
        }
        app(p, end, "\x1b[K\r\n");
    }
}

static const char *MENU_ITEMS_ZH[] = {
    "账号与 UUID 设置", "启动设置 (内存 / 窗口 / 优先级)", "切换语言 (中文 / English)",
    "浏览版本列表", "重新加载版本清单", "保存配置", "退出 VoxelTerm"
};
static const char *MENU_ITEMS_EN[] = {
    "Account & UUID Setup", "Launch Settings (Memory / Window / Priority)",
    "Switch Language (中文 / English)", "Version Browser", "Reload Version Manifest",
    "Save Configuration", "Quit VoxelTerm"
};
#define MENU_COUNT 7
#define ACCT_COUNT 6
#define LAUNCH_COUNT 15

static void draw_menu_view(char **p, char *end, int W, int H) {
    const char **items = (g_config.lang == 1) ? MENU_ITEMS_EN : MENU_ITEMS_ZH;
    int main_h = H - 3;
    int left_w = W * 42 / 100;
    if (left_w < 36) left_w = 36;
    if (left_w > 54) left_w = 54;
    int right_w = W - left_w;
    for (int r = 0; r < main_h; r++) {
        if (r == 0) draw_box_top(p, end, left_w, t("导航", "Navigation"), 1);
        else if (r == main_h - 1) draw_box_bottom(p, end, left_w, 1);
        else {
            int idx = r - 1;
            app(p, end, "\x1b[36m|\x1b[0m");
            if (idx < MENU_COUNT) {
                int sel = (idx == g.menu_sel);
                if (sel) app(p, end, "\x1b[46;30;1m");
                char line[160];
                snprintf(line, sizeof(line), " %d. %s", idx + 1, items[idx]);
                app_fit(p, end, line, left_w - 2);
                if (sel) app(p, end, "\x1b[0m");
            } else app_spaces(p, end, left_w - 2);
            app(p, end, "\x1b[36m|\x1b[0m");
        }
        if (r == 0) draw_box_top(p, end, right_w, t("当前配置", "Current Profile"), 0);
        else if (r == main_h - 1) draw_box_bottom(p, end, right_w, 0);
        else {
            app(p, end, "\x1b[33m|\x1b[0m");
            char line[256] = "";
            int idx = r - 1;
            switch (idx) {
            case 0: snprintf(line, sizeof(line), " %s: %s", t("用户名", "Username"), g_config.username); break;
            case 1: snprintf(line, sizeof(line), " %s: %s", t("UUID 模式", "UUID Mode"),
                             g_config.use_custom_uuid ? t("自定义", "Custom") : t("自动 (离线 MD5)", "Auto (Offline MD5)")); break;
            case 2: { char dashed[40]; uuid_dashed(g_config.uuid, dashed);
                      snprintf(line, sizeof(line), " %s: %s", t("UUID", "UUID"), dashed); break; }
            case 3: snprintf(line, sizeof(line), " %s: %d..%d MB", t("内存", "Memory"), g_config.min_memory_mb, g_config.max_memory_mb); break;
            case 4: snprintf(line, sizeof(line), " %s: %s", t("语言", "Language"), g_config.lang == 1 ? "English" : "中文"); break;
            case 5: snprintf(line, sizeof(line), " %s: %.75s", t("Java", "Java"), g_config.java_path); break;
            case 6: snprintf(line, sizeof(line), " %s: %.75s", t("游戏目录", "GameDir"), g_config.game_dir); break;
            default:
                if (idx == main_h - 3)
                    snprintf(line, sizeof(line), " %s", t("j/k 选择 | Enter 确认 | s 保存 | Esc 返回",
                                                           "j/k select | Enter open | s save | Esc back"));
                break;
            }
            app_fit(p, end, line, right_w - 2);
            app(p, end, "\x1b[33m|\x1b[0m");
        }
        app(p, end, "\x1b[K\r\n");
    }
}

static void draw_account_view(char **p, char *end, int W, int H) {
    int main_h = H - 3;
    int box_w = W - 2;
    if (box_w < 52) box_w = 52;
    for (int r = 0; r < main_h; r++) {
        if (r == 0) draw_box_top(p, end, box_w, t("账号设置", "Account Settings"), 1);
        else if (r == main_h - 1) draw_box_bottom(p, end, box_w, 1);
        else {
            int idx = r - 1;
            app(p, end, "\x1b[36m|\x1b[0m");
            if (idx < ACCT_COUNT) {
                int sel = (idx == g.acct_sel);
                if (sel) app(p, end, "\x1b[46;30;1m");
                char line[256] = "";
                switch (idx) {
                case 0: snprintf(line, sizeof(line), " %s : %s", t("用户名", "Username"), g_config.username); break;
                case 1: snprintf(line, sizeof(line), " %s : %s  [Enter %s]", t("UUID 模式", "UUID Mode"),
                                 g_config.use_custom_uuid ? t("自定义", "Custom") : t("自动 (离线 MD5)", "Auto (Offline MD5)"),
                                 t("切换", "toggle")); break;
                case 2: { char dashed[40]; uuid_dashed(g_config.uuid, dashed);
                          snprintf(line, sizeof(line), " %s : %s", t("UUID 值", "UUID Value"), dashed); break; }
                case 3: snprintf(line, sizeof(line), " %s", t("按用户名重新生成自动离线 UUID", "Regenerate Auto Offline UUID")); break;
                case 4: snprintf(line, sizeof(line), " %s", t("保存配置", "Save Configuration")); break;
                case 5: snprintf(line, sizeof(line), " %s", t("返回菜单", "Back to Menu")); break;
                }
                app_fit(p, end, line, box_w - 2);
                if (sel) app(p, end, "\x1b[0m");
            } else app_spaces(p, end, box_w - 2);
            app(p, end, "\x1b[36m|\x1b[0m");
        }
        app(p, end, "\x1b[K\r\n");
    }
}

static void draw_launch_view(char **p, char *end, int W, int H) {
    int main_h = H - 3;
    int box_w = W - 2;
    if (box_w < 58) box_w = 58;
    for (int r = 0; r < main_h; r++) {
        if (r == 0) draw_box_top(p, end, box_w, t("启动选项（仿 PCL CE）", "Launch Options (PCL CE style)"), 1);
        else if (r == main_h - 1) draw_box_bottom(p, end, box_w, 1);
        else {
            int idx = r - 1;
            app(p, end, "\x1b[36m|\x1b[0m");
            if (idx < LAUNCH_COUNT) {
                int sel = (idx == g.launch_sel);
                if (sel) app(p, end, "\x1b[46;30;1m");
                char line[256] = "";
                switch (idx) {
                case 0: snprintf(line, sizeof(line), " %s: %s", t("实例隔离", "Instance isolation"),
                                 g_config.instance_isolation ? t("按版本隔离所有实例", "Isolate per version") : t("共享游戏目录", "Shared game directory")); break;
                case 1: snprintf(line, sizeof(line), " %s: %s", t("窗口标题", "Window title"),
                                 g_config.window_title_mode == 0 ? t("默认", "Default") :
                                 g_config.window_title_mode == 1 ? t("自定义", "Custom") : t("无标题", "None")); break;
                case 2: snprintf(line, sizeof(line), " %s: %s", t("自定义窗口标题", "Custom title"),
                                 g_config.window_title_custom[0] ? g_config.window_title_custom : t("(空)", "(empty)")); break;
                case 3: snprintf(line, sizeof(line), " %s: %s", t("自定义文本 (Brand)", "Custom text (Brand)"),
                                 g_config.custom_text[0] ? g_config.custom_text : "VoxelTerm"); break;
                case 4: snprintf(line, sizeof(line), " %s: %s", t("启动器可见性", "Launcher visibility"),
                                 g_config.launcher_visibility == 0 ? t("保持并追踪日志", "Keep + tail log") :
                                 g_config.launcher_visibility == 1 ? t("保持不追踪日志", "Keep unchanged") : t("启动后关闭启动器", "Close after launch")); break;
                case 5: snprintf(line, sizeof(line), " %s: %s", t("进程优先级", "Process priority"),
                                 g_config.process_priority == 0 ? t("空闲", "Idle") :
                                 g_config.process_priority == 1 ? t("低于正常", "Below Normal") :
                                 g_config.process_priority == 2 ? t("正常 (均衡)", "Normal (balanced)") :
                                 g_config.process_priority == 3 ? t("高于正常", "Above Normal") : t("高", "High")); break;
                case 6: snprintf(line, sizeof(line), " %s: %s", t("窗口大小", "Window size"),
                                 g_config.window_size_mode == 0 ? t("默认", "Default") :
                                 g_config.window_size_mode == 1 ? "1280x720" :
                                 g_config.window_size_mode == 2 ? "1920x1080" :
                                 g_config.window_size_mode == 3 ? t("自定义", "Custom") : t("全屏", "Fullscreen")); break;
                case 7: snprintf(line, sizeof(line), " %s: %d", t("自定义窗口宽度", "Custom window width"), g_config.window_width); break;
                case 8: snprintf(line, sizeof(line), " %s: %d", t("自定义窗口高度", "Custom window height"), g_config.window_height); break;
                case 9: snprintf(line, sizeof(line), " %s: %d MB", t("最大内存", "Max memory"), g_config.max_memory_mb); break;
                case 10: snprintf(line, sizeof(line), " %s: %d MB", t("最小内存", "Min memory"), g_config.min_memory_mb); break;
                case 11: snprintf(line, sizeof(line), " %s: %s", t("微软登录方式", "Microsoft login method"),
                                  g_config.login_method == 0 ? t("离线模式", "Offline") :
                                  g_config.login_method == 1 ? "Device Code Flow" : t("浏览器", "Browser")); break;
                case 12: snprintf(line, sizeof(line), " %s: %s", t("IP 协议首选项", "IP protocol preference"),
                                  g_config.ip_protocol == 0 ? t("Java 默认", "Java default") :
                                  g_config.ip_protocol == 1 ? t("优先 IPv4", "Prefer IPv4") : t("优先 IPv6", "Prefer IPv6")); break;
                case 13: snprintf(line, sizeof(line), " %s", t("保存配置", "Save Configuration")); break;
                case 14: snprintf(line, sizeof(line), " %s", t("返回菜单", "Back to Menu")); break;
                }
                app_fit(p, end, line, box_w - 2);
                if (sel) app(p, end, "\x1b[0m");
            } else app_spaces(p, end, box_w - 2);
            app(p, end, "\x1b[36m|\x1b[0m");
        }
        app(p, end, "\x1b[K\r\n");
    }
}

int tui_is_active(void) { return g_tui_active; }

void vt_log(const char *fmt, ...) {
    char buf[LOG_LINE_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (!g_tui_active) {
        printf("%s\n", buf);
        fflush(stdout);
        return;
    }

    push_log_raw(buf);

    const char *msg = buf;
    if (!strncmp(msg, "[OK ]", 5)) {
        msg += 5;
        while (*msg == ' ') msg++;
        show_toast(1, "%s", msg);
    } else if (!strncmp(msg, "[ERR]", 5)) {
        msg += 5;
        while (*msg == ' ') msg++;
        show_toast(2, "%s", msg);
    } else if (!strncmp(msg, "[WARN]", 6)) {
        msg += 6;
        while (*msg == ' ') msg++;
        show_toast(3, "%s", msg);
    }

    tui_redraw();
}

static void tui_init(void) {
#ifdef _WIN32
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(hOut, &mode)) {
        mode |= ENABLE_VIRTUAL_TERMINAL_PROCESSING;
        SetConsoleMode(hOut, mode);
    }
    SetConsoleOutputCP(CP_UTF8);
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    DWORD inMode = 0;
    if (GetConsoleMode(hIn, &inMode)) {
        inMode &= ~ENABLE_QUICK_EDIT_MODE;
        inMode |= ENABLE_EXTENDED_FLAGS;
        SetConsoleMode(hIn, inMode);
    }
#else
    if (tcgetattr(0, &g_orig_tio) == 0) {
        g_have_orig_tio = 1;
        struct termios tio = g_orig_tio;
        tio.c_lflag &= ~(ICANON | ECHO);
        tcsetattr(0, TCSANOW, &tio);
    }
    g_orig_stdin_flags = fcntl(0, F_GETFL);
    if (g_orig_stdin_flags >= 0)
        fcntl(0, F_SETFL, g_orig_stdin_flags | O_NONBLOCK);
    signal(SIGWINCH, on_sigwinch);
#endif
    fputs("\x1b[?1049h\x1b[?25l\x1b[2J\x1b[H", stdout);
    fflush(stdout);
    g_tui_active = 1;
    g.cols = 100;
    g.rows = 30;
    g.mode = MODE_NORMAL;
    g.category = CAT_RECENT;
    g.view = VIEW_VERSIONS;
    g.edit_field = -1;
    g.selected = 0;
    g.top = 0;
}

static void tui_deinit(void) {
    g_tui_active = 0;
    fputs("\x1b[0m\x1b[?25h\x1b[?1049l", stdout);
    fflush(stdout);
#ifndef _WIN32
    if (g_orig_stdin_flags >= 0) fcntl(0, F_SETFL, g_orig_stdin_flags);
    if (g_have_orig_tio) tcsetattr(0, TCSANOW, &g_orig_tio);
    signal(SIGWINCH, SIG_DFL);
#endif
}

static void menu_action(void) {
    switch (g.menu_sel) {
    case 0:
        g.view = VIEW_ACCOUNT;
        g.acct_sel = 0;
        break;
    case 1:
        g.view = VIEW_LAUNCH;
        g.launch_sel = 0;
        break;
    case 2:
        switch_language(g_config.lang ? 0 : 1);
        break;
    case 3:
        g.view = VIEW_VERSIONS;
        break;
    case 4:
        execute_command("reload");
        break;
    case 5:
        do_save_config();
        break;
    case 6:
        try_quit();
        break;
    }
}

static void account_action(void) {
    switch (g.acct_sel) {
    case 0:
        start_edit(0, g_config.username, t("用户名: ", "Username: "));
        break;
    case 1:
        g_config.use_custom_uuid = !g_config.use_custom_uuid;
        config_sync_uuid();
        do_save_config();
        vt_log("[OK ] %s = %s", t("UUID 模式", "UUID mode"),
               g_config.use_custom_uuid ? t("自定义", "Custom") : t("自动 (离线 MD5)", "Auto (Offline MD5)"));
        break;
    case 2:
        if (!g_config.use_custom_uuid)
            vt_log("[WARN] %s", t("当前为自动模式，请先切换到自定义模式再编辑 UUID",
                                  "currently Auto mode; switch UUID Mode to Custom to edit"));
        else
            start_edit(1, g_config.uuid, "UUID: ");
        break;
    case 3:
        g_config.use_custom_uuid = false;
        config_sync_uuid();
        do_save_config();
        vt_log("[OK ] %s %s", t("已为", "regenerated offline UUID for"), g_config.username);
        break;
    case 4:
        do_save_config();
        break;
    case 5:
        g.view = VIEW_MENU;
        vt_log("[OK ] %s", t("已返回菜单", "Back to menu"));
        break;
    }
}

static void launch_action_dir(int dir) {
    char num[64];
    switch (g.launch_sel) {
    case 0:
        g_config.instance_isolation = !g_config.instance_isolation;
        do_save_config();
        vt_log("[OK ] %s: %s", t("实例隔离", "Instance isolation"),
               g_config.instance_isolation ? t("按版本隔离", "Isolate per version") : t("共享目录", "Shared"));
        break;
    case 1: {
        int m = g_config.window_title_mode;
        m = (m + (dir > 0 ? 1 : 2)) % 3;
        g_config.window_title_mode = m;
        do_save_config();
        vt_log("[OK ] %s: %s", t("窗口标题", "Window title"),
               m == 0 ? t("默认", "Default") : m == 1 ? t("自定义", "Custom") : t("无标题", "None"));
        break;
    }
    case 2:
        if (g_config.window_title_mode != 1)
            vt_log("[WARN] %s", t("请先将窗口标题模式切换到“自定义”", "switch Window title to Custom first"));
        else
            start_edit(5, g_config.window_title_custom, t("自定义窗口标题: ", "Window title: "));
        break;
    case 3:
        start_edit(6, g_config.custom_text, t("自定义文本 (Brand): ", "Custom text (Brand): "));
        break;
    case 4:
        g_config.launcher_visibility = (g_config.launcher_visibility + (dir > 0 ? 1 : 2)) % 3;
        do_save_config();
        vt_log("[OK ] %s: %s", t("启动器可见性", "Launcher visibility"),
               g_config.launcher_visibility == 0 ? t("保持并追踪日志", "Keep + tail") :
               g_config.launcher_visibility == 1 ? t("保持不追踪", "Keep") : t("启动后关闭", "Close after launch"));
        break;
    case 5:
        g_config.process_priority = (g_config.process_priority + (dir > 0 ? 1 : 4)) % 5;
        do_save_config();
        vt_log("[OK ] %s: %d", t("进程优先级", "Process priority"), g_config.process_priority);
        break;
    case 6:
        g_config.window_size_mode = (g_config.window_size_mode + (dir > 0 ? 1 : 4)) % 5;
        do_save_config();
        vt_log("[OK ] %s: %s", t("窗口大小", "Window size"),
               g_config.window_size_mode == 0 ? t("默认", "Default") :
               g_config.window_size_mode == 1 ? "1280x720" :
               g_config.window_size_mode == 2 ? "1920x1080" :
               g_config.window_size_mode == 3 ? t("自定义", "Custom") : t("全屏", "Fullscreen"));
        break;
    case 7:
        if (g_config.window_size_mode != 3)
            vt_log("[WARN] %s", t("请先将窗口大小模式切换到“自定义”", "switch Window size to Custom first"));
        else {
            snprintf(num, sizeof(num), "%d", g_config.window_width);
            start_edit(7, num, t("窗口宽度: ", "Window width: "));
        }
        break;
    case 8:
        if (g_config.window_size_mode != 3)
            vt_log("[WARN] %s", t("请先将窗口大小模式切换到“自定义”", "switch Window size to Custom first"));
        else {
            snprintf(num, sizeof(num), "%d", g_config.window_height);
            start_edit(8, num, t("窗口高度: ", "Window height: "));
        }
        break;
    case 9:
        snprintf(num, sizeof(num), "%d", g_config.max_memory_mb);
        start_edit(2, num, t("最大内存 (MB): ", "Max memory (MB): "));
        break;
    case 10:
        snprintf(num, sizeof(num), "%d", g_config.min_memory_mb);
        start_edit(3, num, t("最小内存 (MB): ", "Min memory (MB): "));
        break;
    case 11:
        g_config.login_method = (g_config.login_method + (dir > 0 ? 1 : 2)) % 3;
        do_save_config();
        vt_log("[OK ] %s: %s", t("微软登录方式", "Microsoft login method"),
               g_config.login_method == 0 ? t("离线模式", "Offline") :
               g_config.login_method == 1 ? "Device Code Flow" : t("浏览器", "Browser"));
        break;
    case 12:
        g_config.ip_protocol = (g_config.ip_protocol + (dir > 0 ? 1 : 2)) % 3;
        do_save_config();
        vt_log("[OK ] %s: %s", t("IP 协议首选项", "IP protocol preference"),
               g_config.ip_protocol == 0 ? t("Java 默认", "Java default") :
               g_config.ip_protocol == 1 ? t("优先 IPv4", "Prefer IPv4") : t("优先 IPv6", "Prefer IPv6"));
        break;
    case 13:
        do_save_config();
        break;
    case 14:
        g.view = VIEW_MENU;
        vt_log("[OK ] %s", t("已返回菜单", "Back to menu"));
        break;
    }
}

static void handle_normal(int ch) {
    if (g.view == VIEW_MENU) {
        if (ch == 'j' || ch == KEY_DOWN) g.menu_sel = (g.menu_sel + 1) % MENU_COUNT;
        else if (ch == 'k' || ch == KEY_UP) g.menu_sel = (g.menu_sel + MENU_COUNT - 1) % MENU_COUNT;
        else if (ch == 'h' || ch == KEY_LEFT || ch == 27 || ch == 'b') {
            g.view = VIEW_VERSIONS;
            vt_log("[OK ] %s", t("已返回版本列表", "Back to versions"));
        }
        else if (ch == 'q') {
            g.view = VIEW_VERSIONS;
            vt_log("[OK ] %s", t("已返回版本列表", "Back to versions"));
        }
        else if (ch == '\r' || ch == '\n' || ch == 'l' || ch == KEY_RIGHT) menu_action();
        else if (ch == 's') do_save_config();
        else if (ch >= '1' && ch <= '7') {
            g.menu_sel = ch - '1';
            menu_action();
        }
        return;
    }
    if (g.view == VIEW_ACCOUNT) {
        if (ch == 'j' || ch == KEY_DOWN) g.acct_sel = (g.acct_sel + 1) % ACCT_COUNT;
        else if (ch == 'k' || ch == KEY_UP) g.acct_sel = (g.acct_sel + ACCT_COUNT - 1) % ACCT_COUNT;
        else if (ch == 'h' || ch == KEY_LEFT || ch == 27 || ch == 'b' || ch == 'q') {
            g.view = VIEW_MENU;
            vt_log("[OK ] %s", t("已返回菜单", "Back to menu"));
        }
        else if (ch == '\r' || ch == '\n' || ch == ' ' || ch == 'l' || ch == KEY_RIGHT) account_action();
        else if (ch == 's') do_save_config();
        return;
    }
    if (g.view == VIEW_LAUNCH) {
        if (ch == 'j' || ch == KEY_DOWN) g.launch_sel = (g.launch_sel + 1) % LAUNCH_COUNT;
        else if (ch == 'k' || ch == KEY_UP) g.launch_sel = (g.launch_sel + LAUNCH_COUNT - 1) % LAUNCH_COUNT;
        else if (ch == 'h' || ch == KEY_LEFT) {
            if (g.launch_sel == 0) { g.view = VIEW_MENU; }
            else launch_action_dir(-1);
        }
        else if (ch == 27 || ch == 'b' || ch == 'q') {
            g.view = VIEW_MENU;
            vt_log("[OK ] %s", t("已返回菜单", "Back to menu"));
        }
        else if (ch == '\r' || ch == '\n' || ch == ' ' || ch == 'l' || ch == KEY_RIGHT) launch_action_dir(1);
        else if (ch == 's') do_save_config();
        return;
    }

    int pg = (g.rows - 5) / 2;
    if (pg < 1) pg = 1;

    if (g.active_pane == 2) {
        if (ch == 'j' || ch == KEY_DOWN) {
            if (g.log_scroll < g.log_count) g.log_scroll++;
            return;
        }
        if (ch == 'k' || ch == KEY_UP) {
            if (g.log_scroll > 0) g.log_scroll--;
            return;
        }
        if (ch == 'G' || ch == KEY_END) {
            g.log_scroll = 0;
            vt_log("[OK ] %s", t("日志已恢复跟随底部", "Log tail resumed"));
            return;
        }
        if (ch == 'g' && g.pending_g) {
            g.log_scroll = g.log_count;
            g.pending_g = 0;
            return;
        }
    }

    if (ch != 'g') g.pending_g = 0;
    if (ch != 'y') g.pending_y = 0;

    switch (ch) {
    case 27:
        if (g.search[0]) {
            g.search[0] = '\0';
            rebuild_filter();
            vt_log("[OK ] %s", t("已清除搜索", "Search cleared"));
        } else if (g.pending_g || g.pending_y) {
            g.pending_g = 0;
            g.pending_y = 0;
        } else {
            try_quit();
        }
        break;
    case 'q':
        try_quit();
        break;
    case 'm':
        g.view = VIEW_MENU;
        g.menu_sel = 0;
        vt_log("[OK ] %s", t("已打开控制中心菜单", "Opened Control Center"));
        break;
    case 'h': case KEY_LEFT:
        if (g.active_pane != 2) set_category((g.category + CAT_COUNT - 1) % CAT_COUNT);
        break;
    case 'l': case KEY_RIGHT:
        if (g.active_pane != 2) set_category((g.category + 1) % CAT_COUNT);
        break;
    case '1': set_category(CAT_RECENT); break;
    case '2': set_category(CAT_RELEASE); break;
    case '3': set_category(CAT_SNAPSHOT); break;
    case '4': set_category(CAT_APRIL_FOOLS); break;
    case '5': set_category(CAT_LEGACY); break;
    case '6': set_category(CAT_ALL); break;
    case '[': set_category((g.category + CAT_COUNT - 1) % CAT_COUNT); break;
    case ']': set_category((g.category + 1) % CAT_COUNT); break;

    case 'j': case KEY_DOWN: if (g.selected < g.vis_count - 1) g.selected++; break;
    case 'k': case KEY_UP: if (g.selected > 0) g.selected--; break;
    case KEY_PGDN: g.selected += pg; if (g.selected >= g.vis_count) g.selected = g.vis_count > 0 ? g.vis_count - 1 : 0; break;
    case KEY_PGUP: g.selected -= pg; if (g.selected < 0) g.selected = 0; break;
    case 4: g.selected += pg; if (g.selected >= g.vis_count) g.selected = g.vis_count > 0 ? g.vis_count - 1 : 0; break;
    case 21: g.selected -= pg; if (g.selected < 0) g.selected = 0; break;
    case KEY_HOME: g.selected = 0; break;
    case KEY_END: g.selected = g.vis_count > 0 ? g.vis_count - 1 : 0; break;
    case 'g':
        if (g.pending_g) { g.selected = 0; g.pending_g = 0; }
        else g.pending_g = 1;
        break;
    case 'G': if (g.active_pane != 2) g.selected = g.vis_count > 0 ? g.vis_count - 1 : 0; break;
    case 'y':
        if (g.pending_y) {
            if (g.vis_count > 0) {
                snprintf(g.reg, sizeof(g.reg), "%s", g.entries[g.vis[g.selected]].id);
                vt_log("[OK ] %s: %s", t("已复制", "yanked"), g.reg);
            }
            g.pending_y = 0;
        } else g.pending_y = 1;
        break;
    case 'p':
        if (g.reg[0]) {
            g.mode = MODE_COMMAND;
            snprintf(g.cmdline, sizeof(g.cmdline), "launch %s", g.reg);
            g.cmdlen = (int)strlen(g.cmdline);
            g.cmd_cursor = g.cmdlen;
        } else vt_log("[ERR] %s", t("寄存器为空", "register is empty"));
        break;
    case ':':
        g.mode = MODE_COMMAND;
        cmdline_reset();
        break;
    case '/':
        g.mode = MODE_SEARCH;
        cmdline_reset();
        break;
    case 's':
        do_save_config();
        break;
    case 'n':
        if (g.search[0] && g.vis_count > 0)
            g.selected = (g.selected + 1) % g.vis_count;
        break;
    case '\r': case '\n':
        if (g.vis_count > 0)
            start_install_or_launch(g.entries[g.vis[g.selected]].id, 1);
        break;
    case 'i':
        if (g.vis_count > 0)
            start_install_or_launch(g.entries[g.vis[g.selected]].id, 0);
        break;
    case 'r':
        execute_command("reload");
        break;
    case '?':
        cmd_help();
        break;
    case '\t':
        g.active_pane = (g.active_pane + 1) % 3;
        vt_log("[OK ] %s: %s", t("当前面板", "Pane"),
               g.active_pane == 0 ? t("版本列表", "Versions") :
               g.active_pane == 1 ? t("详情", "Detail") : t("日志", "Log"));
        break;
    default: break;
    }
}

static void handle_cmdline(int ch) {
    if (ch == 27 || ch == 3) {
        if (g.edit_field >= 0) {
            g.edit_field = -1;
            vt_log("[OK ] %s", t("已取消编辑", "Edit cancelled"));
        } else {
            vt_log("[OK ] %s", g.mode == MODE_SEARCH ?
                   t("已取消搜索", "Search cancelled") :
                   t("已取消命令", "Command cancelled"));
        }
        cmdline_reset();
        g.mode = MODE_NORMAL;
        return;
    }
    if (ch == '\r' || ch == '\n') {
        if (g.edit_field >= 0) {
            apply_edit();
            return;
        }
        if (g.mode == MODE_COMMAND) {
            char tmp[256];
            snprintf(tmp, sizeof(tmp), "%s", g.cmdline);
            g.mode = MODE_NORMAL;
            cmdline_reset();
            execute_command(tmp);
        } else {
            snprintf(g.search, sizeof(g.search), "%s", g.cmdline);
            rebuild_filter();
            g.mode = MODE_NORMAL;
            cmdline_reset();
            vt_log("[OK ] %s: %s (%d)", t("搜索已应用", "Search applied"),
                   g.search[0] ? g.search : t("(空)", "(empty)"), g.vis_count);
        }
        return;
    }
    if (ch == KEY_LEFT) { cmd_move_left(); return; }
    if (ch == KEY_RIGHT) { cmd_move_right(); return; }
    if (ch == KEY_HOME) { g.cmd_cursor = 0; return; }
    if (ch == KEY_END) { g.cmd_cursor = g.cmdlen; return; }
    if (ch == KEY_DEL) { cmd_delete(); return; }
    if (ch == 8 || ch == 127) { cmd_backspace(); return; }
    if (g.edit_field < 0 && ch == KEY_UP && g.mode == MODE_COMMAND) {
        if (g.hist_count > 0) {
            if (g.hist_pos > 0) g.hist_pos--;
            snprintf(g.cmdline, sizeof(g.cmdline), "%s", g.hist[g.hist_pos]);
            g.cmdlen = (int)strlen(g.cmdline);
            g.cmd_cursor = g.cmdlen;
        }
        return;
    }
    if (g.edit_field < 0 && ch == KEY_DOWN && g.mode == MODE_COMMAND) {
        if (g.hist_pos < g.hist_count - 1) {
            g.hist_pos++;
            snprintf(g.cmdline, sizeof(g.cmdline), "%s", g.hist[g.hist_pos]);
            g.cmdlen = (int)strlen(g.cmdline);
            g.cmd_cursor = g.cmdlen;
        } else {
            g.hist_pos = g.hist_count;
            cmdline_reset();
        }
        return;
    }
    if (g.edit_field < 0 && ch == 18 && g.reg[0]) {
        int n = (int)strlen(g.reg);
        if (g.cmdlen + n < (int)sizeof(g.cmdline) - 1) {
            memmove(g.cmdline + g.cmd_cursor + n, g.cmdline + g.cmd_cursor,
                    (size_t)(g.cmdlen - g.cmd_cursor + 1));
            memcpy(g.cmdline + g.cmd_cursor, g.reg, (size_t)n);
            g.cmdlen += n;
            g.cmd_cursor += n;
        }
        return;
    }
    if (ch >= 32 && ch < 127) cmd_insert_char(ch);
}

int tui_run(void) {
    memset(&g, 0, sizeof(g));
    tui_init();

    if (g_config.owner_verified) {
        if (auth_verify_token() == 0) {
            vt_log("[OK ] %s", t("正版验证有效", "Microsoft ownership verified"));
        } else {
            g_config.owner_verified = false;
            config_save();
            vt_log("[WARN] %s",
                   t("正版令牌已失效，请 :login 重新登录",
                     "Microsoft token expired; run :login again"));
        }
    }

    vt_log("[OK ] VoxelTerm %s TUI %s", VOXELTERM_VERSION, t("已启动", "started"));
    vt_log("[info] %s",
           t("VoxelTerm 是独立第三方项目，与 Mojang Studios、Microsoft 及 Minecraft 官方无任何关联或认可关系。",
             "VoxelTerm is an independent third-party project. Not affiliated with, endorsed by, or approved by Mojang Studios or Microsoft."));
    vt_log("[info] %s: %s", t("游戏目录", "game_dir"), g_config.game_dir);
    vt_log("[info] %s: %s", t("Java", "Java"), g_config.java_path);
    vt_log("[info] %s: %s | %s: %d..%d MB",
           t("用户", "user"), g_config.username,
           t("内存", "mem"), g_config.min_memory_mb, g_config.max_memory_mb);
    vt_log("[info] %s", t("必须先 :login 完成正版验证后才能启动游戏",
                          "You must run :login for Microsoft ownership verification before launching"));

    if (manifest_fetch(&g.entries, &g.entry_count) == 0) {
        recompute_counts();
        rebuild_filter();
        vt_log("[OK ] %s %d %s", t("已加载", "Loaded"), g.entry_count, t("个版本", "versions"));
    } else {
        vt_log("[ERR] %s", t("获取版本清单失败（按 r 重试）", "manifest fetch failed (press r to retry)"));
    }

    int dirty = 1;
    while (!g.quit) {
#ifndef _WIN32
        if (g_winch_flag) { g_winch_flag = 0; dirty = 1; }
#endif
        download_log_poll();
        poll_job();
        if (tui_poll_game_log()) dirty = 1;

        int dl_active = 0, dl_total = 0, dl_done = 0;
        download_progress_get(&dl_active, &dl_total, &dl_done, NULL, 0);
        if (dl_active || g_job_active) dirty = 1;

        if (g.toast.type && now_ms() >= g.toast.until_ms) {
            g.toast.type = 0;
            dirty = 1;
        }

        if (dirty) { tui_redraw(); dirty = 0; }

#ifdef _WIN32
        if (_kbhit()) {
            int ch = tui_getch();
            if (ch != 0) {
                if (g.mode == MODE_NORMAL) handle_normal(ch);
                else handle_cmdline(ch);
                dirty = 1;
            }
        } else Sleep(30);
#else
        int ch = tui_getch();
        if (ch > 0) {
            if (g.mode == MODE_NORMAL) handle_normal(ch);
            else handle_cmdline(ch);
            dirty = 1;
        } else usleep(30000);
#endif
    }

    tui_deinit();
    free(g.entries);
    return 0;
}