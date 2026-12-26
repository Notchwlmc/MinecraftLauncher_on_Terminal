#include "voxelterm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifndef _WIN32
#include <sys/stat.h>
#endif

const char *t(const char *zh, const char *en) {
    return (g_config.lang == 1) ? en : zh;
}

static void normalize_slashes(char *s) {
    for (char *p = s; *p; p++)
        if (*p == '\\') *p = '/';
}

static const char *home_dir(void) {
#ifdef _WIN32
    const char *h = getenv("USERPROFILE");
    if (!h) h = getenv("HOME");
#else
    const char *h = getenv("HOME");
#endif
    return h ? h : ".";
}

static void config_path(char *out, size_t sz) {
    snprintf(out, sz, "%s/.voxelterm.conf", home_dir());
    normalize_slashes(out);
}

static char *trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) *--end = '\0';
    return s;
}

int uuid_normalize(const char *in, char out[33]) {
    if (!in) return 0;
    char tmp[33];
    int n = 0;
    for (const char *p = in; *p && n < 32; p++) {
        if (*p == '-' || isspace((unsigned char)*p)) continue;
        if (!isxdigit((unsigned char)*p)) return 0;
        tmp[n++] = (char)tolower((unsigned char)*p);
    }
    if (n != 32) return 0;
    tmp[32] = '\0';
    strcpy(out, tmp);
    return 1;
}

void uuid_dashed(const char *raw32, char out[40]) {
    if (!raw32 || strlen(raw32) < 32) {
        snprintf(out, 40, "(invalid)");
        return;
    }
    snprintf(out, 40, "%.8s-%.4s-%.4s-%.4s-%.12s",
             raw32, raw32 + 8, raw32 + 12, raw32 + 16, raw32 + 20);
}

void config_sync_uuid(void) {
    if (g_config.use_custom_uuid) {
        char norm[33];
        if (uuid_normalize(g_config.uuid, norm)) {
            strcpy(g_config.uuid, norm);
            return;
        }
        g_config.use_custom_uuid = false;
    }
    if (!g_config.username[0])
        strcpy(g_config.username, "Steve");
    offline_uuid(g_config.username, g_config.uuid);
}

void config_add_recent(const char *version_id) {
    if (!version_id || !*version_id) return;

    int found = -1;
    for (int i = 0; i < g_config.recent_count; i++) {
        if (strcmp(g_config.recent[i], version_id) == 0) {
            found = i;
            break;
        }
    }

    if (found > 0) {
        char tmp[64];
        snprintf(tmp, sizeof(tmp), "%s", g_config.recent[found]);
        for (int i = found; i > 0; i--)
            snprintf(g_config.recent[i], sizeof(g_config.recent[i]), "%s", g_config.recent[i - 1]);
        snprintf(g_config.recent[0], sizeof(g_config.recent[0]), "%s", tmp);
    } else if (found < 0) {
        int limit = g_config.recent_count;
        if (limit < 16) {
            g_config.recent_count++;
            limit = g_config.recent_count;
        }
        for (int i = limit - 1; i > 0; i--)
            snprintf(g_config.recent[i], sizeof(g_config.recent[i]), "%s", g_config.recent[i - 1]);
        snprintf(g_config.recent[0], sizeof(g_config.recent[0]), "%s", version_id);
    }

    config_save();
}

void config_load(void) {
    char path[1024];
    config_path(path, sizeof(path));

    FILE *fp = fopen(path, "r");
    if (!fp) {
        config_sync_uuid();
        return;
    }

    char line[8192];
    while (fgets(line, sizeof(line), fp)) {
        char *s = trim(line);
        if (!*s || *s == '#') continue;

        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim(s);
        char *v = trim(eq + 1);

        if (!strcmp(k, "username")) {
            snprintf(g_config.username, sizeof(g_config.username), "%s", v);
        } else if (!strcmp(k, "use_custom_uuid")) {
            g_config.use_custom_uuid = (atoi(v) != 0);
        } else if (!strcmp(k, "uuid")) {
            snprintf(g_config.uuid, sizeof(g_config.uuid), "%s", v);
        } else if (!strcmp(k, "max_memory_mb")) {
            int m = atoi(v);
            if (m >= 256 && m <= 65536) g_config.max_memory_mb = m;
        } else if (!strcmp(k, "min_memory_mb")) {
            int m = atoi(v);
            if (m >= 128 && m <= 65536) g_config.min_memory_mb = m;
        } else if (!strcmp(k, "java_path")) {
            snprintf(g_config.java_path, sizeof(g_config.java_path), "%s", v);
        } else if (!strcmp(k, "game_dir")) {
            snprintf(g_config.game_dir, sizeof(g_config.game_dir), "%s", v);
            normalize_slashes(g_config.game_dir);
        } else if (!strcmp(k, "lang")) {
            g_config.lang = (!strcmp(v, "en") || !strcmp(v, "1") || !strcmp(v, "English")) ? 1 : 0;
        } else if (!strcmp(k, "instance_isolation")) {
            g_config.instance_isolation = atoi(v) ? 1 : 0;
        } else if (!strcmp(k, "window_title_mode")) {
            g_config.window_title_mode = atoi(v);
        } else if (!strcmp(k, "window_title_custom")) {
            snprintf(g_config.window_title_custom, sizeof(g_config.window_title_custom), "%s", v);
        } else if (!strcmp(k, "custom_text")) {
            snprintf(g_config.custom_text, sizeof(g_config.custom_text), "%s", v);
        } else if (!strcmp(k, "launcher_visibility")) {
            g_config.launcher_visibility = atoi(v);
        } else if (!strcmp(k, "process_priority")) {
            g_config.process_priority = atoi(v);
        } else if (!strcmp(k, "window_size_mode")) {
            g_config.window_size_mode = atoi(v);
        } else if (!strcmp(k, "window_width")) {
            g_config.window_width = atoi(v);
        } else if (!strcmp(k, "window_height")) {
            g_config.window_height = atoi(v);
        } else if (!strcmp(k, "login_method")) {
            g_config.login_method = atoi(v);
        } else if (!strcmp(k, "ip_protocol")) {
            g_config.ip_protocol = atoi(v);
        } else if (!strcmp(k, "owner_verified")) {
            g_config.owner_verified = atoi(v) != 0;
        } else if (!strcmp(k, "mc_access_token")) {
            snprintf(g_config.mc_access_token, sizeof(g_config.mc_access_token), "%s", v);
        } else if (!strcmp(k, "mc_uuid")) {
            snprintf(g_config.mc_uuid, sizeof(g_config.mc_uuid), "%s", v);
        } else if (!strcmp(k, "mc_username")) {
            snprintf(g_config.mc_username, sizeof(g_config.mc_username), "%s", v);
        } else if (!strcmp(k, "recent")) {
            g_config.recent_count = 0;
            char *p = v;
            while (*p && g_config.recent_count < 16) {
                char *comma = strchr(p, ',');
                if (comma) *comma = '\0';
                char *item = trim(p);
                if (*item)
                    snprintf(g_config.recent[g_config.recent_count++],
                             sizeof(g_config.recent[0]), "%s", item);
                if (!comma) break;
                p = comma + 1;
            }
        }
    }
    fclose(fp);

    if (!g_config.username[0])
        strcpy(g_config.username, "Steve");
    if (!g_config.custom_text[0])
        strcpy(g_config.custom_text, "VoxelTerm");
    config_sync_uuid();
}

int config_save(void) {
    char path[1024];
    config_path(path, sizeof(path));

    FILE *fp = fopen(path, "w");
    if (!fp) return -1;

    fprintf(fp, "username=%s\n", g_config.username);
    fprintf(fp, "use_custom_uuid=%d\n", g_config.use_custom_uuid ? 1 : 0);
    fprintf(fp, "uuid=%s\n", g_config.uuid);
    fprintf(fp, "max_memory_mb=%d\n", g_config.max_memory_mb);
    fprintf(fp, "min_memory_mb=%d\n", g_config.min_memory_mb);
    fprintf(fp, "java_path=%s\n", g_config.java_path);
    fprintf(fp, "game_dir=%s\n", g_config.game_dir);
    fprintf(fp, "lang=%s\n", g_config.lang == 1 ? "en" : "zh");

    fprintf(fp, "instance_isolation=%d\n", g_config.instance_isolation);
    fprintf(fp, "window_title_mode=%d\n", g_config.window_title_mode);
    fprintf(fp, "window_title_custom=%s\n", g_config.window_title_custom);
    fprintf(fp, "custom_text=%s\n", g_config.custom_text);
    fprintf(fp, "launcher_visibility=%d\n", g_config.launcher_visibility);
    fprintf(fp, "process_priority=%d\n", g_config.process_priority);
    fprintf(fp, "window_size_mode=%d\n", g_config.window_size_mode);
    fprintf(fp, "window_width=%d\n", g_config.window_width);
    fprintf(fp, "window_height=%d\n", g_config.window_height);
    fprintf(fp, "login_method=%d\n", g_config.login_method);
    fprintf(fp, "ip_protocol=%d\n", g_config.ip_protocol);

    fprintf(fp, "owner_verified=%d\n", g_config.owner_verified ? 1 : 0);
    fprintf(fp, "mc_access_token=%s\n", g_config.mc_access_token);
    fprintf(fp, "mc_uuid=%s\n", g_config.mc_uuid);
    fprintf(fp, "mc_username=%s\n", g_config.mc_username);

    fprintf(fp, "recent=");
    for (int i = 0; i < g_config.recent_count; i++) {
        if (i > 0) fprintf(fp, ",");
        fprintf(fp, "%s", g_config.recent[i]);
    }
    fprintf(fp, "\n");

    fclose(fp);

#ifndef _WIN32
    chmod(path, 0600);
#endif

    return 0;
}