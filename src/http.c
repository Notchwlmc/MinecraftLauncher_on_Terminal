#include "mclot.h"
#include <curl/curl.h>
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
        "/etc/ssl/certs/ca-bundle.crt",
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

static int build_url_candidates(const char *url, char cands[][2048], int max_cands) {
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

static void curl_apply_common(CURL *curl) {
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "MCLOT/0.5");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 15L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPIDLE, 60L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPINTVL, 30L);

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

char *http_get_to_memory(const char *url, size_t *out_len) {
    char cands[4][2048];
    int n = build_url_candidates(url, cands, 4);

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
    int n = build_url_candidates(url, cands, 4);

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

typedef struct {
    char  *data;
    size_t len;
} AuthMemBuf;

static size_t auth_write_cb(void *ptr, size_t size, size_t nmemb, void *userdata) {
    AuthMemBuf *buf = (AuthMemBuf *)userdata;
    size_t total = size * nmemb;
    char *nd = realloc(buf->data, buf->len + total + 1);
    if (!nd) return 0;
    buf->data = nd;
    memcpy(buf->data + buf->len, ptr, total);
    buf->len += total;
    buf->data[buf->len] = '\0';
    return total;
}

char *http_post(const char *url, const char *body,
                const char *content_type, int *out_status) {
    CURL *curl = curl_easy_init();
    if (!curl) return NULL;

    AuthMemBuf buf = {0};
    struct curl_slist *headers = NULL;
    if (content_type) {
        char ct[256];
        snprintf(ct, sizeof(ct), "Content-Type: %s", content_type);
        headers = curl_slist_append(headers, ct);
    }

    curl_apply_common(curl);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, auth_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (out_status) *out_status = (int)code;
    if (res != CURLE_OK) {
        free(buf.data);
        return NULL;
    }
    return buf.data;
}

char *http_get_with_auth(const char *url, const char *bearer, int *out_status) {
    CURL *curl = curl_easy_init();
    if (!curl) return NULL;

    AuthMemBuf buf = {0};
    struct curl_slist *headers = NULL;
    char auth[8192];
    snprintf(auth, sizeof(auth), "Authorization: Bearer %s", bearer);
    headers = curl_slist_append(headers, auth);

    curl_apply_common(curl);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, auth_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (out_status) *out_status = (int)code;
    if (res != CURLE_OK) {
        free(buf.data);
        return NULL;
    }
    return buf.data;
}