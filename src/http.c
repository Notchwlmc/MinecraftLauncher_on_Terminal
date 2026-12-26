#include "voxelterm.h"
#include <curl/curl.h>
#include <cjson/cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

#ifdef _WIN32
  #include <io.h>
  #ifndef F_OK
    #define F_OK 0
  #endif
#else
  #include <unistd.h>
#endif

typedef struct {
    char  *data;
    size_t len;
} MemBuf;

static const char *MIRROR_HOSTS[] = {
    "https://bmclapi2.bangbang93.com",
    "https://bmclapi.bangbang93.com",
    "https://bsmirror.hkmc.online",
    NULL
};

static int file_exists(const char *path) {
    if (!path || !*path) return 0;
#ifdef _WIN32
    return _access(path, F_OK) == 0;
#else
    return access(path, F_OK) == 0;
#endif
}

static pthread_mutex_t g_ca_mutex = PTHREAD_MUTEX_INITIALIZER;
static int g_ca_initialized = 0;
static const char *g_ca_bundle = NULL;

static const char *find_ca_bundle(void) {
    pthread_mutex_lock(&g_ca_mutex);
    if (g_ca_initialized) {
        pthread_mutex_unlock(&g_ca_mutex);
        return g_ca_bundle;
    }
    g_ca_initialized = 1;

    const char *env = getenv("CURL_CA_BUNDLE");
    if (file_exists(env)) { g_ca_bundle = env; goto done; }
    env = getenv("SSL_CERT_FILE");
    if (file_exists(env)) { g_ca_bundle = env; goto done; }

    static const char *cands[] = {
        "C:/msys64/ucrt64/etc/ssl/certs/ca-bundle.crt",
        "C:/msys64/ucrt64/etc/ssl/cert.pem",
        "C:/msys64/etc/ssl/certs/ca-bundle.crt",
        "C:/msys64/etc/ssl/cert.pem",
        "/ucrt64/etc/ssl/certs/ca-bundle.crt",
        "/etc/ssl/certs/ca-certificates.crt",
        "/etc/ssl/certs/ca-bundle.crt",
        "/etc/pki/tls/certs/ca-bundle.crt",
        "/etc/ssl/cert.pem",
        NULL
    };
    for (int i = 0; cands[i]; i++) {
        if (file_exists(cands[i])) { g_ca_bundle = cands[i]; break; }
    }
done:
    pthread_mutex_unlock(&g_ca_mutex);
    return g_ca_bundle;
}

static int mirror_suffix(const char *url, const char **host_out, const char **rest_out) {
    const char *prefixes[] = {
        "https://piston-meta.mojang.com",
        "http://piston-meta.mojang.com",
        "https://launchermeta.mojang.com",
        "http://launchermeta.mojang.com",
        "https://piston-data.mojang.com",
        "http://piston-data.mojang.com",
        "https://launcher.mojang.com",
        "http://launcher.mojang.com",
        "https://libraries.minecraft.net",
        "http://libraries.minecraft.net",
        "https://resources.download.minecraft.net",
        "http://resources.download.minecraft.net",
        NULL
    };

    for (int i = 0; prefixes[i]; i++) {
        size_t plen = strlen(prefixes[i]);
        if (strncmp(url, prefixes[i], plen) == 0) {
            *host_out = NULL;
            if (strstr(prefixes[i], "libraries.minecraft.net"))
                *host_out = "/maven";
            else if (strstr(prefixes[i], "resources.download.minecraft.net"))
                *host_out = "/assets";
            else
                *host_out = "";
            *rest_out = url + plen;
            return 1;
        }
    }
    return 0;
}

static int build_candidates_raw(const char *url, char cands[][2048], int max_cands) {
    int n = 0;
    const char *suffix = NULL;
    const char *rest = NULL;

    if (mirror_suffix(url, &suffix, &rest)) {
        for (int i = 0; MIRROR_HOSTS[i] && n < max_cands - 1; i++) {
            snprintf(cands[n++], 2048, "%s%s%s", MIRROR_HOSTS[i], suffix, rest);
        }
    }
    if (n < max_cands)
        snprintf(cands[n++], 2048, "%s", url);
    return n;
}

int http_detect_type(const char *url) {
    if (!url) return HTTP_TYPE_META;
    if (strstr(url, "resources.download.minecraft.net")) return HTTP_TYPE_ASSET;
    if (strstr(url, "libraries.minecraft.net")) return HTTP_TYPE_LIB;
    if (strstr(url, "piston-data.mojang.com") ||
        strstr(url, "launcher.mojang.com")) return HTTP_TYPE_CLIENT;
    return HTTP_TYPE_META;
}

static void curl_apply_common(CURL *curl) {
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "VoxelTerm/0.7");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 8L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPIDLE, 60L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPINTVL, 30L);
    curl_easy_setopt(curl, CURLOPT_MAXCONNECTS, 64L);
    curl_easy_setopt(curl, CURLOPT_FORBID_REUSE, 0L);

    const char *ca = find_ca_bundle();
    if (ca) {
        curl_easy_setopt(curl, CURLOPT_CAINFO, ca);
    } else {
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    }
}

static __thread CURL *t_curl = NULL;

static CURL *get_thread_curl(void) {
    if (!t_curl) t_curl = curl_easy_init();
    if (!t_curl) return NULL;
    curl_easy_reset(t_curl);
    curl_apply_common(t_curl);
    return t_curl;
}

static size_t write_mem_cb(void *ptr, size_t size, size_t nmemb, void *userdata) {
    MemBuf *buf = (MemBuf *)userdata;
    size_t total = size * nmemb;
    char *nd = realloc(buf->data, buf->len + total + 1);
    if (!nd) return 0;
    buf->data = nd;
    memcpy(buf->data + buf->len, ptr, total);
    buf->len += total;
    buf->data[buf->len] = '\0';
    return total;
}

static pthread_mutex_t g_fast_mutex = PTHREAD_MUTEX_INITIALIZER;
static int g_fast_ready[4] = {0};
static char g_fast_host[4][256];

typedef struct {
    const char *url;
    double bps;
} SpeedArg;

typedef struct {
    size_t bytes;
    size_t limit;
} SpeedBuf;

static size_t speed_write_cb(void *ptr, size_t size, size_t nmemb, void *userdata) {
    (void)ptr;
    SpeedBuf *b = (SpeedBuf *)userdata;
    size_t total = size * nmemb;
    b->bytes += total;
    if (b->bytes >= b->limit) return 0;
    return total;
}

static double measure_speed_url(const char *url) {
    CURL *curl = curl_easy_init();
    if (!curl) return -1.0;
    curl_apply_common(curl);

    SpeedBuf sb;
    sb.bytes = 0;
    sb.limit = 131072;

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_RANGE, "0-131071");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, speed_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sb);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 1500L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 2500L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 0L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 0L);

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    double total_time = 0.0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_getinfo(curl, CURLINFO_TOTAL_TIME, &total_time);
    curl_easy_cleanup(curl);

    if (sb.bytes == 0) return -1.0;
    if (res != CURLE_OK && res != CURLE_WRITE_ERROR) return -1.0;
    if (code >= 400) return -1.0;
    if (total_time < 0.001) total_time = 0.001;
    return (double)sb.bytes / total_time;
}

static void *speed_thread_fn(void *arg) {
    SpeedArg *a = (SpeedArg *)arg;
    a->bps = measure_speed_url(a->url);
    return NULL;
}

static const char *host_of_candidate(const char *cand) {
    for (int i = 0; MIRROR_HOSTS[i]; i++) {
        size_t l = strlen(MIRROR_HOSTS[i]);
        if (strncmp(cand, MIRROR_HOSTS[i], l) == 0)
            return MIRROR_HOSTS[i];
    }
    return "";
}

int http_benchmark_type(int type, const char *sample_url) {
    if (type < 0 || type >= 4 || !sample_url || !*sample_url) return -1;

    pthread_mutex_lock(&g_fast_mutex);
    int already = g_fast_ready[type];
    pthread_mutex_unlock(&g_fast_mutex);
    if (already) return 0;

    char cands[4][2048];
    int n = build_candidates_raw(sample_url, cands, 4);
    if (n <= 0) return -1;

    SpeedArg args[4];
    pthread_t th[4];
    int created[4] = {0};

    for (int i = 0; i < n; i++) {
        args[i].url = cands[i];
        args[i].bps = -1.0;
    }
    for (int i = 0; i < n; i++) {
        if (pthread_create(&th[i], NULL, speed_thread_fn, &args[i]) == 0)
            created[i] = 1;
    }
    for (int i = 0; i < n; i++) {
        if (created[i]) pthread_join(th[i], NULL);
    }

    int best = -1;
    double best_bps = -1.0;
    for (int i = 0; i < n; i++) {
        if (args[i].bps > best_bps) {
            best_bps = args[i].bps;
            best = i;
        }
    }
    if (best < 0 || best_bps <= 0.0) return -1;

    const char *h = host_of_candidate(cands[best]);

    pthread_mutex_lock(&g_fast_mutex);
    if (!g_fast_ready[type]) {
        snprintf(g_fast_host[type], sizeof(g_fast_host[type]), "%s", h);
        g_fast_ready[type] = 1;
    }
    pthread_mutex_unlock(&g_fast_mutex);
    return 0;
}

int http_build_url_candidates(const char *url, char cands[][2048], int max_cands) {
    int n = build_candidates_raw(url, cands, max_cands);
    int type = http_detect_type(url);

    if (type >= 0 && type < 4 && n > 1) {
        pthread_mutex_lock(&g_fast_mutex);
        int ready = g_fast_ready[type];
        char fh[256];
        fh[0] = '\0';
        if (ready) snprintf(fh, sizeof(fh), "%s", g_fast_host[type]);
        pthread_mutex_unlock(&g_fast_mutex);

        if (ready) {
            int match = -1;
            for (int i = 0; i < n; i++) {
                if (fh[0] == '\0') {
                    if (strcmp(cands[i], url) == 0) { match = i; break; }
                } else {
                    size_t l = strlen(fh);
                    if (strncmp(cands[i], fh, l) == 0) { match = i; break; }
                }
            }
            if (match > 0) {
                char tmp[2048];
                snprintf(tmp, sizeof(tmp), "%s", cands[0]);
                snprintf(cands[0], 2048, "%s", cands[match]);
                snprintf(cands[match], 2048, "%s", tmp);
            }
        }
    }
    return n;
}

char *http_get_to_memory(const char *url, size_t *out_len) {
    if (strstr(url, "piston-meta.mojang.com")) {
        pthread_mutex_lock(&g_fast_mutex);
        int ready = g_fast_ready[HTTP_TYPE_META];
        pthread_mutex_unlock(&g_fast_mutex);
        if (!ready) http_benchmark_type(HTTP_TYPE_META, url);
    }

    char cands[4][2048];
    int n = http_build_url_candidates(url, cands, 4);

    for (int i = 0; i < n; i++) {
        CURL *curl = get_thread_curl();
        if (!curl) return NULL;

        MemBuf buf = {0};
        curl_easy_setopt(curl, CURLOPT_URL, cands[i]);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_mem_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);

        CURLcode res = curl_easy_perform(curl);
        long code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);

        if (res == CURLE_OK && code < 400) {
            if (out_len) *out_len = buf.len;
            return buf.data;
        }
        free(buf.data);
    }
    return NULL;
}

int http_download_file(const char *url, const char *dest_path) {
    char cands[4][2048];
    int n = http_build_url_candidates(url, cands, 4);

    for (int i = 0; i < n; i++) {
        FILE *fp = fopen(dest_path, "wb");
        if (!fp) return -1;

        CURL *curl = get_thread_curl();
        if (!curl) {
            fclose(fp);
            return -1;
        }

        curl_easy_setopt(curl, CURLOPT_URL, cands[i]);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, fp);

        CURLcode res = curl_easy_perform(curl);
        long code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
        fclose(fp);

        if (res == CURLE_OK && code < 400) return 0;
        remove(dest_path);
    }
    return -1;
}

char *http_post(const char *url, const char *body,
                const char *content_type, int *out_status) {
    CURL *curl = curl_easy_init();
    if (!curl) return NULL;

    MemBuf buf = {0};
    struct curl_slist *headers = NULL;
    char ct[128];
    snprintf(ct, sizeof(ct), "Content-Type: %s", content_type);
    headers = curl_slist_append(headers, ct);

    curl_apply_common(curl);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_mem_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 60L);

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (out_status) *out_status = (int)code;
    if (res != CURLE_OK || code >= 400) {
        free(buf.data);
        return NULL;
    }
    return buf.data;
}

char *http_get_with_auth(const char *url, const char *bearer, int *out_status) {
    CURL *curl = curl_easy_init();
    if (!curl) return NULL;

    MemBuf buf = {0};
    char auth[4096];
    snprintf(auth, sizeof(auth), "Authorization: Bearer %s", bearer);
    struct curl_slist *headers = curl_slist_append(NULL, auth);

    curl_apply_common(curl);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_mem_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 60L);

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (out_status) *out_status = (int)code;
    if (res != CURLE_OK || code >= 400) {
        free(buf.data);
        return NULL;
    }
    return buf.data;
}

double http_aria2_get_speed(void) {
    CURL *curl = curl_easy_init();
    if (!curl) return 0.0;

    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "Content-Type: application/json");

    MemBuf buf = {0};
    const char *body =
        "{\"jsonrpc\":\"2.0\",\"id\":\"1\","
        "\"method\":\"aria2.getGlobalStat\","
        "\"params\":[\"token:voxelterm\"]}";

    curl_easy_setopt(curl, CURLOPT_URL, "http://127.0.0.1:6800/jsonrpc");
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_mem_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 300L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 800L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK || code >= 400 || !buf.data) {
        free(buf.data);
        return 0.0;
    }

    cJSON *root = cJSON_Parse(buf.data);
    free(buf.data);
    if (!root) return 0.0;

    double bps = 0.0;
    cJSON *result = cJSON_GetObjectItem(root, "result");
    cJSON *speed = result ? cJSON_GetObjectItem(result, "downloadSpeed") : NULL;
    if (speed) {
        if (cJSON_IsString(speed) && speed->valuestring)
            bps = atof(speed->valuestring);
        else if (cJSON_IsNumber(speed))
            bps = speed->valuedouble;
    }

    cJSON_Delete(root);
    return bps;
}