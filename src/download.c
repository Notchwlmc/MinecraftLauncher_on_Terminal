#include "mclot.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <sys/stat.h>
#include <pthread.h>
#include <cjson/cJSON.h>

#ifdef _WIN32
  #include <windows.h>
  #include <direct.h>
  #include <process.h>
#endif

#define DL_THREADS 6
#define DL_LOGQ 1024

static pthread_mutex_t g_dl_mutex = PTHREAD_MUTEX_INITIALIZER;
static int g_dl_active = 0;
static int g_dl_total = 0;
static int g_dl_done = 0;
static int g_dl_failed = 0;
static char g_dl_current[256];

static pthread_mutex_t g_logq_mutex = PTHREAD_MUTEX_INITIALIZER;
static char g_logq[DL_LOGQ][256];
static int g_logq_head = 0, g_logq_tail = 0;

void download_progress_get(int *active, int *total, int *done,
                           char *current, size_t cur_sz) {
    pthread_mutex_lock(&g_dl_mutex);
    if (active) *active = g_dl_active;
    if (total)  *total = g_dl_total;
    if (done)   *done = g_dl_done;
    if (current && cur_sz) snprintf(current, cur_sz, "%s", g_dl_current);
    pthread_mutex_unlock(&g_dl_mutex);
}

void download_log_worker(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (!tui_is_active()) {
        pthread_mutex_lock(&g_logq_mutex);
        printf("%s\n", buf);
        fflush(stdout);
        pthread_mutex_unlock(&g_logq_mutex);
        return;
    }

    pthread_mutex_lock(&g_logq_mutex);
    int next = (g_logq_tail + 1) % DL_LOGQ;
    if (next != g_logq_head) {
        snprintf(g_logq[g_logq_tail], sizeof(g_logq[0]), "%s", buf);
        g_logq_tail = next;
    }
    pthread_mutex_unlock(&g_logq_mutex);
}

void download_log_poll(void) {
    char lines[64][256];
    int n = 0;
    pthread_mutex_lock(&g_logq_mutex);
    while (g_logq_head != g_logq_tail && n < 64) {
        snprintf(lines[n++], sizeof(lines[0]), "%s", g_logq[g_logq_head]);
        g_logq_head = (g_logq_head + 1) % DL_LOGQ;
    }
    pthread_mutex_unlock(&g_logq_mutex);
    for (int i = 0; i < n; i++) mclot_log("%s", lines[i]);
}

static void mkdir_p(const char *path) {
    char tmp[2048];
    snprintf(tmp, sizeof(tmp), "%s", path);
    size_t len = strlen(tmp);
    if (len == 0) return;
#ifdef _WIN32
    for (char *q = tmp; *q; q++) if (*q == '/') *q = '\\';
    char *start = tmp;
    if (len >= 2 && tmp[1] == ':') start = tmp + 2;
    for (char *p = start; *p; p++) {
        if (*p == '\\') {
            char saved = *p; *p = '\0';
            if (tmp[0]) CreateDirectoryA(tmp, NULL);
            *p = saved;
        }
    }
    CreateDirectoryA(tmp, NULL);
#else
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') { char saved = *p; *p = '\0'; mkdir(tmp, 0755); *p = saved; }
    }
    mkdir(tmp, 0755);
#endif
}

static void ensure_parent_dir(const char *file_path) {
    char tmp[2048];
    snprintf(tmp, sizeof(tmp), "%s", file_path);
    char *last = strrchr(tmp, '/');
#ifdef _WIN32
    char *last2 = strrchr(tmp, '\\');
    if (last2 && (!last || last2 > last)) last = last2;
#endif
    if (last) { *last = '\0'; mkdir_p(tmp); }
}

static int hex_eq_ci(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

static int verify_sha1(const char *path, const char *expected) {
    if (!expected || !*expected) return 1;
    char got[41];
    if (!sha1_file(path, got)) return 0;
    return hex_eq_ci(got, expected);
}

static int file_ok_for_task(const char *dest, const DownloadTask *tk) {
    struct stat st;
    if (stat(dest, &st) != 0 || st.st_size <= 0) return 0;
    if (tk->size > 0 && (long long)st.st_size != tk->size) return 0;
    if (tk->sha1[0] && !verify_sha1(dest, tk->sha1)) return 0;
    return 1;
}

static void task_dest_path(const DownloadTask *tk, const char *version_id,
                           char *dest, size_t sz) {
    if (strcmp(tk->path, "client.jar") == 0) {
        snprintf(dest, sz, "%s/versions/%s/%s.jar",
                 g_config.game_dir, version_id, version_id);
    } else if (strncmp(tk->path, "assets/", 7) == 0 ||
               strncmp(tk->path, "libraries/", 10) == 0) {
        snprintf(dest, sz, "%s/%s", g_config.game_dir, tk->path);
    } else {
        snprintf(dest, sz, "%s/libraries/%s", g_config.game_dir, tk->path);
    }
}

static int extract_natives(const char *jar_path, const char *dest_dir) {
    mkdir_p(dest_dir);
#ifdef _WIN32
    const char *tar = "C:\\Windows\\System32\\tar.exe";
    const char *args[] = { tar, "-xf", jar_path, "-C", dest_dir, NULL };
    intptr_t rc = _spawnv(_P_WAIT, tar, args);
    return (int)rc;
#else
    char cmd[4096];
    snprintf(cmd, sizeof(cmd), "unzip -o -q \"%s\" -d \"%s\"", jar_path, dest_dir);
    return system(cmd);
#endif
}

static void vd_append(VersionDetail *d, const char *url, const char *path,
                      const char *sha1, long long size, int native) {
    if (d->task_count >= d->task_cap) {
        int nc = d->task_cap ? d->task_cap * 2 : 256;
        d->tasks = realloc(d->tasks, (size_t)nc * sizeof(DownloadTask));
        d->task_cap = nc;
    }
    DownloadTask *tk = &d->tasks[d->task_count++];
    memset(tk, 0, sizeof(*tk));
    snprintf(tk->url, sizeof(tk->url), "%s", url);
    snprintf(tk->path, sizeof(tk->path), "%s", path);
    if (sha1) snprintf(tk->sha1, sizeof(tk->sha1), "%s", sha1);
    tk->size = size;
    tk->is_native = native;
}

static char *read_file_all(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz < 0) { fclose(fp); return NULL; }
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(fp); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[n] = '\0';
    if (out_len) *out_len = n;
    return buf;
}

static int download_asset_index(VersionDetail *d) {
    if (!d->assetIndexUrl[0]) return 0;
    if (!d->assetIndexId[0]) snprintf(d->assetIndexId, sizeof(d->assetIndexId), "legacy");

    char dest[2048];
    snprintf(dest, sizeof(dest), "%s/assets/indexes/%s.json",
             g_config.game_dir, d->assetIndexId);

    int need = 1;
    if (d->assetIndexSha1[0]) {
        if (verify_sha1(dest, d->assetIndexSha1)) need = 0;
    } else {
        struct stat st;
        if (stat(dest, &st) == 0 && st.st_size > 0) need = 0;
    }

    if (need) {
        ensure_parent_dir(dest);
        char tmp[2048];
        snprintf(tmp, sizeof(tmp), "%s.tmp", dest);
        download_log_worker("[get ] assets/indexes/%s.json", d->assetIndexId);
        if (http_download_file(d->assetIndexUrl, tmp) != 0) {
            download_log_worker("[ERR] %s", t("资源索引下载失败", "asset index download failed"));
            remove(tmp);
            return -1;
        }
        if (d->assetIndexSha1[0] && !verify_sha1(tmp, d->assetIndexSha1)) {
            download_log_worker("[ERR] %s", t("资源索引 SHA1 校验失败", "asset index SHA1 mismatch"));
            remove(tmp);
            return -1;
        }
        remove(dest);
        rename(tmp, dest);
    } else {
        download_log_worker("[skip] assets/indexes/%s.json", d->assetIndexId);
    }
    return 0;
}

static int append_asset_tasks(VersionDetail *d) {
    char path[2048];
    snprintf(path, sizeof(path), "%s/assets/indexes/%s.json",
             g_config.game_dir, d->assetIndexId);
    char *json = read_file_all(path, NULL);
    if (!json) {
        download_log_worker("[ERR] %s: %s", t("无法读取资源索引", "cannot read asset index"), path);
        return -1;
    }

    cJSON *root = cJSON_Parse(json);
    free(json);
    if (!root) {
        download_log_worker("[ERR] %s: %s", t("资源索引 JSON 无效", "asset index JSON invalid"), path);
        return -1;
    }

    cJSON *objects = cJSON_GetObjectItem(root, "objects");
    if (objects) {
        cJSON *item;
        cJSON_ArrayForEach(item, objects) {
            cJSON *hash = cJSON_GetObjectItem(item, "hash");
            cJSON *size = cJSON_GetObjectItem(item, "size");
            if (!hash || !cJSON_IsString(hash)) continue;
            const char *h = hash->valuestring;
            if (strlen(h) < 2) continue;
            char url[512];
            snprintf(url, sizeof(url),
                     "https://resources.download.minecraft.net/%c%c/%s",
                     h[0], h[1], h);
            char rel[512];
            snprintf(rel, sizeof(rel), "assets/objects/%c%c/%s", h[0], h[1], h);
            long long sz = (size && cJSON_IsNumber(size)) ? (long long)size->valuedouble : 0;
            vd_append(d, url, rel, h, sz, 0);
        }
    }

    cJSON_Delete(root);
    return 0;
}

typedef struct {
    VersionDetail *d;
    const char *version_id;
    int next;
} WorkCtx;

static pthread_mutex_t g_work_mutex = PTHREAD_MUTEX_INITIALIZER;

static void *worker_fn(void *arg) {
    WorkCtx *ctx = (WorkCtx *)arg;
    for (;;) {
        int idx;
        pthread_mutex_lock(&g_work_mutex);
        idx = ctx->next++;
        pthread_mutex_unlock(&g_work_mutex);
        if (idx >= ctx->d->task_count) break;

        DownloadTask *tk = &ctx->d->tasks[idx];
        char dest[2048];
        task_dest_path(tk, ctx->version_id, dest, sizeof(dest));

        pthread_mutex_lock(&g_dl_mutex);
        snprintf(g_dl_current, sizeof(g_dl_current), "%s", tk->path);
        pthread_mutex_unlock(&g_dl_mutex);

        int ok = 0;
        if (file_ok_for_task(dest, tk)) {
            ok = 1;
        } else {
            ensure_parent_dir(dest);
            for (int attempt = 0; attempt < 3 && !ok; attempt++) {
                if (attempt > 0) {
#ifdef _WIN32
                    Sleep(150 * attempt);
#else
                    usleep(150000 * attempt);
#endif
                }
                if (http_download_file(tk->url, dest) == 0) {
                    if (verify_sha1(dest, tk->sha1)) {
                        ok = 1;
                    } else {
                        remove(dest);
                    }
                }
            }
        }

        if (!ok) {
            download_log_worker("[ERR] %s: %s",
                                t("下载或校验失败", "download/verify failed"), tk->path);
            pthread_mutex_lock(&g_dl_mutex);
            g_dl_failed++;
            g_dl_done++;
            pthread_mutex_unlock(&g_dl_mutex);
        } else {
            pthread_mutex_lock(&g_dl_mutex);
            g_dl_done++;
            pthread_mutex_unlock(&g_dl_mutex);
        }
    }
    return NULL;
}

int download_version(VersionDetail *d, const char *version_id) {
    if (d->assetIndexUrl[0]) {
        if (download_asset_index(d) != 0) return -1;
        if (append_asset_tasks(d) != 0) return -1;
    } else {
        download_log_worker("[WARN] %s",
                            t("此版本没有资源索引，跳过资源下载",
                              "no assetIndex, skipping assets"));
    }

    pthread_mutex_lock(&g_dl_mutex);
    g_dl_active = 1;
    g_dl_total = d->task_count;
    g_dl_done = 0;
    g_dl_failed = 0;
    g_dl_current[0] = '\0';
    pthread_mutex_unlock(&g_dl_mutex);

    WorkCtx ctx;
    ctx.d = d;
    ctx.version_id = version_id;
    ctx.next = 0;

    int nthreads = DL_THREADS;
    if (d->task_count < nthreads) nthreads = d->task_count;
    if (nthreads < 1) nthreads = 1;

    pthread_t th[DL_THREADS];
    for (int i = 0; i < nthreads; i++)
        pthread_create(&th[i], NULL, worker_fn, &ctx);
    for (int i = 0; i < nthreads; i++)
        pthread_join(th[i], NULL);

    int failed;
    pthread_mutex_lock(&g_dl_mutex);
    failed = g_dl_failed;
    g_dl_active = 0;
    g_dl_current[0] = '\0';
    pthread_mutex_unlock(&g_dl_mutex);

    char natives_dir[2048];
    snprintf(natives_dir, sizeof(natives_dir), "%s/natives/%s",
             g_config.game_dir, version_id);
    for (int i = 0; i < d->task_count; i++) {
        DownloadTask *tk = &d->tasks[i];
        if (!tk->is_native) continue;
        char dest[2048];
        task_dest_path(tk, version_id, dest, sizeof(dest));
        struct stat st;
        if (stat(dest, &st) != 0 || st.st_size <= 0) continue;
        extract_natives(dest, natives_dir);
    }

    if (failed > 0) {
        download_log_worker("[ERR] %d %s", failed, t("个文件失败", "files failed"));
        return -1;
    }
    return 0;
}