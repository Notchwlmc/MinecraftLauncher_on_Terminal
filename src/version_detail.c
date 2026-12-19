#include "mclot.h"
#include <cjson/cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *current_os_name(void) {
#ifdef _WIN32
    return "windows";
#elif defined(__APPLE__)
    return "osx";
#else
    return "linux";
#endif
}

static int arch_matches(const char *rule_arch) {
    if (!rule_arch) return 1;
#if defined(_WIN64) || defined(__x86_64__) || defined(_M_X64)
    if (strcmp(rule_arch, "x86") == 0) return 0;
    if (strcmp(rule_arch, "arm64") == 0) return 0;
    return 1;
#elif defined(_M_ARM64) || defined(__aarch64__)
    return strcmp(rule_arch, "arm64") == 0;
#else
    return strcmp(rule_arch, "x86") == 0;
#endif
}

static int rules_allow(cJSON *rules) {
    if (!rules) return 1;
    const char *os = current_os_name();
    cJSON *r;
    cJSON_ArrayForEach(r, rules) {
        cJSON *action = cJSON_GetObjectItem(r, "action");
        cJSON *osobj  = cJSON_GetObjectItem(r, "os");
        if (!action) continue;
        int applies = 1;
        if (osobj) {
            cJSON *name = cJSON_GetObjectItem(osobj, "name");
            cJSON *arch = cJSON_GetObjectItem(osobj, "arch");
            if (name && strcmp(name->valuestring, os) != 0) applies = 0;
            if (arch && !arch_matches(arch->valuestring)) applies = 0;
        }
        if (!applies) continue;
        if (strcmp(action->valuestring, "allow") == 0) return 1;
        if (strcmp(action->valuestring, "disallow") == 0) return 0;
    }
    return 0;
}

static void add_task(VersionDetail *d, const char *url, const char *path,
                     const char *sha1, long long size, int is_native) {
    if (d->task_count >= d->task_cap) {
        int nc = d->task_cap ? d->task_cap * 2 : 64;
        d->tasks = realloc(d->tasks, (size_t)nc * sizeof(DownloadTask));
        d->task_cap = nc;
    }
    DownloadTask *tk = &d->tasks[d->task_count++];
    memset(tk, 0, sizeof(*tk));
    snprintf(tk->url, sizeof(tk->url), "%s", url ? url : "");
    snprintf(tk->path, sizeof(tk->path), "%s", path ? path : "");
    if (sha1) snprintf(tk->sha1, sizeof(tk->sha1), "%s", sha1);
    tk->size = size;
    tk->is_native = is_native;
}

static const char *jstr(cJSON *o, const char *k) {
    cJSON *x = cJSON_GetObjectItem(o, k);
    return (x && cJSON_IsString(x)) ? x->valuestring : NULL;
}

static long long jsize(cJSON *o) {
    cJSON *x = cJSON_GetObjectItem(o, "size");
    if (!x || !cJSON_IsNumber(x)) return 0;
    return (long long)x->valuedouble;
}

static void derive_asset_id_from_url(const char *url, char *out, size_t out_sz) {
    if (!url || !*url) return;
    const char *slash = strrchr(url, '/');
    const char *start = slash ? slash + 1 : url;
    const char *dot = strrchr(start, '.');
    size_t len = dot ? (size_t)(dot - start) : strlen(start);
    if (len >= out_sz) len = out_sz - 1;
    memcpy(out, start, len);
    out[len] = '\0';
}

int version_detail_parse(const char *json, VersionDetail *out) {
    memset(out, 0, sizeof(*out));
    cJSON *root = cJSON_Parse(json);
    if (!root) return -1;

    const char *mc = jstr(root, "mainClass");
    if (mc) snprintf(out->mainClass, sizeof(out->mainClass), "%s", mc);

    cJSON *jv = cJSON_GetObjectItem(root, "javaVersion");
    if (jv) {
        cJSON *maj = cJSON_GetObjectItem(jv, "majorVersion");
        if (maj && cJSON_IsNumber(maj)) out->javaMajor = maj->valueint;
    }

    /* assetIndex：兼容字符串和数字 id，兼容缺失 */
    cJSON *ai = cJSON_GetObjectItem(root, "assetIndex");
    if (ai) {
        cJSON *id = cJSON_GetObjectItem(ai, "id");
        if (id) {
            if (cJSON_IsString(id) && id->valuestring) {
                snprintf(out->assetIndexId, sizeof(out->assetIndexId), "%s", id->valuestring);
            } else if (cJSON_IsNumber(id)) {
                snprintf(out->assetIndexId, sizeof(out->assetIndexId), "%d", id->valueint);
            }
        }
        const char *url = jstr(ai, "url");
        if (url) snprintf(out->assetIndexUrl, sizeof(out->assetIndexUrl), "%s", url);
        const char *sha = jstr(ai, "sha1");
        if (sha) snprintf(out->assetIndexSha1, sizeof(out->assetIndexSha1), "%s", sha);
        out->assetIndexSize = jsize(ai);

        if (out->assetIndexUrl[0] && !out->assetIndexId[0]) {
            derive_asset_id_from_url(out->assetIndexUrl,
                                     out->assetIndexId, sizeof(out->assetIndexId));
        }
        if (out->assetIndexUrl[0] && !out->assetIndexId[0]) {
            snprintf(out->assetIndexId, sizeof(out->assetIndexId), "legacy");
        }
    }

    cJSON *downloads = cJSON_GetObjectItem(root, "downloads");
    if (downloads) {
        cJSON *client = cJSON_GetObjectItem(downloads, "client");
        if (client) {
            const char *url = jstr(client, "url");
            if (url) {
                const char *p = jstr(client, "path");
                add_task(out, url, p ? p : "client.jar",
                         jstr(client, "sha1"), jsize(client), 0);
            }
        }
    }

    cJSON *libs = cJSON_GetObjectItem(root, "libraries");
    if (libs) {
        cJSON *lib;
        cJSON_ArrayForEach(lib, libs) {
            cJSON *rules = cJSON_GetObjectItem(lib, "rules");
            if (!rules_allow(rules)) continue;

            cJSON *ld = cJSON_GetObjectItem(lib, "downloads");
            if (!ld) continue;

            cJSON *artifact = cJSON_GetObjectItem(ld, "artifact");
            if (artifact) {
                const char *url = jstr(artifact, "url");
                const char *path = jstr(artifact, "path");
                if (url && path) {
                    int native = strstr(path, "natives-") != NULL;
                    add_task(out, url, path, jstr(artifact, "sha1"),
                             jsize(artifact), native);
                }
            }

            cJSON *natives = cJSON_GetObjectItem(lib, "natives");
            cJSON *classifiers = cJSON_GetObjectItem(ld, "classifiers");
            if (natives && classifiers) {
                cJSON *os_key = cJSON_GetObjectItem(natives, current_os_name());
                if (os_key) {
                    cJSON *cls = cJSON_GetObjectItem(classifiers, os_key->valuestring);
                    if (cls) {
                        const char *url = jstr(cls, "url");
                        const char *path = jstr(cls, "path");
                        if (url && path)
                            add_task(out, url, path, jstr(cls, "sha1"),
                                     jsize(cls), 1);
                    }
                }
            }
        }
    }

    cJSON_Delete(root);
    return 0;
}

void version_detail_free(VersionDetail *d) {
    free(d->tasks);
    memset(d, 0, sizeof(*d));
}