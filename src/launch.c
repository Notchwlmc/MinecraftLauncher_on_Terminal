#include "voxelterm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
  #include <windows.h>
  extern int win32_spawn_ex(char *const argv[], const char *work_dir,
                            const char *log_path, int wait_exit, int priority,
                            unsigned long *out_pid, int *exit_code);
  extern void win32_apply_window_opts(unsigned long pid,
                                      const char *title, int set_title,
                                      int width, int height,
                                      int fullscreen, int set_size);
#else
  #include <unistd.h>
  #include <sys/stat.h>
#endif

static char *build_classpath(const VersionDetail *d, const char *version_id) {
    size_t cap = 4096;
    char *cp = malloc(cap);
    if (!cp) return NULL;
    cp[0] = '\0';
    size_t len = 0;

    for (int i = 0; i < d->task_count; i++) {
        if (d->tasks[i].is_native) continue;
        if (strcmp(d->tasks[i].path, "client.jar") == 0) continue;
        if (strncmp(d->tasks[i].path, "assets/", 7) == 0) continue;

        char entry[2048];
        if (strncmp(d->tasks[i].path, "libraries/", 10) == 0) {
            snprintf(entry, sizeof(entry), "%s/%s%s",
                     g_config.game_dir, d->tasks[i].path, CLASSPATH_SEP);
        } else {
            snprintf(entry, sizeof(entry), "%s/libraries/%s%s",
                     g_config.game_dir, d->tasks[i].path, CLASSPATH_SEP);
        }

        size_t elen = strlen(entry);
        if (len + elen + 1 > cap) {
            while (len + elen + 1 > cap) cap *= 2;
            char *nd = realloc(cp, cap);
            if (!nd) { free(cp); return NULL; }
            cp = nd;
        }
        strcpy(cp + len, entry);
        len += elen;
    }

    char client_entry[2048];
    snprintf(client_entry, sizeof(client_entry), "%s/versions/%s/%s.jar",
             g_config.game_dir, version_id, version_id);
    size_t elen = strlen(client_entry);
    if (len + elen + 1 > cap) {
        cap = len + elen + 2;
        char *nd = realloc(cp, cap);
        if (!nd) { free(cp); return NULL; }
        cp = nd;
    }
    strcpy(cp + len, client_entry);
    return cp;
}

int launch_game(const char *version_id, const VersionDetail *d) {
    if (!g_config.owner_verified) {
        vt_log("[ERR] %s",
               t("必须先完成正版登录验证才能启动游戏",
                 "Microsoft ownership verification is required before launching"));
        return -1;
    }

    char *classpath = build_classpath(d, version_id);
    if (!classpath) {
        vt_log("[ERR] %s", t("无法构建 classpath", "cannot build classpath"));
        return -1;
    }

    config_add_recent(version_id);

    char uuid_arg[64];
    const char *access_arg = "0";
    const char *user_type_arg = "legacy";

    if (g_config.login_method != 0 &&
        g_config.mc_access_token[0] &&
        g_config.mc_uuid[0]) {
        snprintf(uuid_arg, sizeof(uuid_arg), "%s", g_config.mc_uuid);
        access_arg = g_config.mc_access_token;
        user_type_arg = "msa";
    } else {
        if (g_config.use_custom_uuid) {
            if (!uuid_normalize(g_config.uuid, uuid_arg))
                offline_uuid(g_config.username, uuid_arg);
        } else {
            offline_uuid(g_config.username, uuid_arg);
        }
    }

    char natives_dir[2048];
    snprintf(natives_dir, sizeof(natives_dir), "%s/natives/%s",
             g_config.game_dir, version_id);

    char assets_dir[2048];
    snprintf(assets_dir, sizeof(assets_dir), "%s/assets", g_config.game_dir);

    char game_dir_arg[2048];
    if (g_config.instance_isolation) {
        snprintf(game_dir_arg, sizeof(game_dir_arg), "%s/versions/%s",
                 g_config.game_dir, version_id);
    } else {
        snprintf(game_dir_arg, sizeof(game_dir_arg), "%s", g_config.game_dir);
    }

    char jvm_lib[2048];
    snprintf(jvm_lib, sizeof(jvm_lib), "-Djava.library.path=%s", natives_dir);

    char xmx[64], xms[64];
    snprintf(xmx, sizeof(xmx), "-Xmx%dM", g_config.max_memory_mb);
    int min_mem = g_config.min_memory_mb;
    if (min_mem <= 0 || min_mem > g_config.max_memory_mb)
        min_mem = g_config.max_memory_mb > 512 ? 512 : g_config.max_memory_mb;
    snprintf(xms, sizeof(xms), "-Xms%dM", min_mem);

    const char *brand = g_config.custom_text[0] ? g_config.custom_text : "VoxelTerm";
    char brand_arg[160];
    snprintf(brand_arg, sizeof(brand_arg), "-Dminecraft.launcher.brand=%s", brand);

    char brand_ver[128];
    snprintf(brand_ver, sizeof(brand_ver), "-Dminecraft.launcher.version=%s", VOXELTERM_VERSION);

    char java_buf[512];
    snprintf(java_buf, sizeof(java_buf), "%s", g_config.java_path);
    if (d->javaMajor > 0) {
        char matched[512];
        if (detect_java_for_version(d->javaMajor, matched, sizeof(matched))) {
            snprintf(java_buf, sizeof(java_buf), "%s", matched);
            vt_log("[info] Java %d -> %s", d->javaMajor, java_buf);
        } else {
            vt_log("[WARN] %s %d", t("未找到匹配 Java，回退", "no matching Java, fallback"), d->javaMajor);
        }
    }

    char *argv[160];
    int argc = 0;

    argv[argc++] = java_buf;
    argv[argc++] = xms;
    argv[argc++] = xmx;
    argv[argc++] = jvm_lib;
    argv[argc++] = brand_arg;
    argv[argc++] = brand_ver;

    if (g_config.ip_protocol == 1) argv[argc++] = "-Djava.net.preferIPv4Stack=true";
    else if (g_config.ip_protocol == 2) argv[argc++] = "-Djava.net.preferIPv6Addresses=true";

    argv[argc++] = "-cp";
    argv[argc++] = classpath;
    argv[argc++] = (char *)d->mainClass;

    argv[argc++] = "--username";    argv[argc++] = g_config.username;
    argv[argc++] = "--version";     argv[argc++] = (char *)version_id;
    argv[argc++] = "--gameDir";     argv[argc++] = game_dir_arg;
    argv[argc++] = "--assetsDir";   argv[argc++] = assets_dir;
    argv[argc++] = "--assetIndex";  argv[argc++] = (char *)d->assetIndexId;
    argv[argc++] = "--uuid";        argv[argc++] = uuid_arg;
    argv[argc++] = "--accessToken"; argv[argc++] = (char *)access_arg;
    argv[argc++] = "--userType";    argv[argc++] = (char *)user_type_arg;

    if (g_config.custom_text[0]) {
        argv[argc++] = "--versionType";
        argv[argc++] = g_config.custom_text;
    }

    char wbuf[32], hbuf[32];
    int want_w = 0, want_h = 0, want_fullscreen = 0;
    if (g_config.window_size_mode == 1) { want_w = 1280; want_h = 720; }
    else if (g_config.window_size_mode == 2) { want_w = 1920; want_h = 1080; }
    else if (g_config.window_size_mode == 3) {
        want_w = g_config.window_width > 0 ? g_config.window_width : 1280;
        want_h = g_config.window_height > 0 ? g_config.window_height : 720;
    } else if (g_config.window_size_mode == 4) want_fullscreen = 1;

    if (want_fullscreen) {
        argv[argc++] = "--fullscreen";
    } else if (want_w > 0 && want_h > 0) {
        snprintf(wbuf, sizeof(wbuf), "%d", want_w);
        snprintf(hbuf, sizeof(hbuf), "%d", want_h);
        argv[argc++] = "--width";  argv[argc++] = wbuf;
        argv[argc++] = "--height"; argv[argc++] = hbuf;
    }

    argv[argc] = NULL;

    int exit_code = 0;
#ifdef _WIN32
    unsigned long pid = 0;
    if (tui_is_active()) {
        char logs_dir[2048], latest_log[2048], jvm_log[2048];
        snprintf(logs_dir, sizeof(logs_dir), "%s/logs", g_config.game_dir);
        CreateDirectoryA(logs_dir, NULL);
        snprintf(latest_log, sizeof(latest_log), "%s/logs/latest.log", g_config.game_dir);
        snprintf(jvm_log, sizeof(jvm_log), "%s/logs/voxelterm-jvm.log", g_config.game_dir);
        DeleteFileA(latest_log);

        int rc = win32_spawn_ex(argv, game_dir_arg, jvm_log, 0,
                                g_config.process_priority, &pid, &exit_code);
        free(classpath);
        if (rc != 0) {
            vt_log("[ERR] %s (rc=%d)", t("启动失败", "spawn failed"), rc);
            return -1;
        }

        const char *title = NULL;
        int set_title = 0;
        if (g_config.window_title_mode == 1 && g_config.window_title_custom[0]) {
            title = g_config.window_title_custom;
            set_title = 1;
        } else if (g_config.window_title_mode == 2) {
            title = "";
            set_title = 1;
        }

        win32_apply_window_opts(pid, title, set_title, 0, 0, 0, 0);

        if (g_config.launcher_visibility == 0) {
            vt_log("[OK ] %s", t("游戏已启动，正在实时追踪 logs/latest.log ...",
                                 "Game launched. Streaming logs/latest.log ..."));
            tui_tail_game_log(latest_log, jvm_log);
        } else {
            tui_stop_tail();
            vt_log("[OK ] %s", t("游戏已启动", "Game launched"));
        }
        return 0;
    } else {
        int rc = win32_spawn_ex(argv, game_dir_arg, NULL, 1,
                                g_config.process_priority, &pid, &exit_code);
        free(classpath);
        if (rc != 0) {
            fprintf(stderr, "%s (rc=%d)\n", t("启动失败", "spawn failed"), rc);
            return -1;
        }
        printf("%s %d\n", t("游戏已退出，返回码:", "game exited with code"), exit_code);
        return exit_code;
    }
#else
    unsigned long pid = 0;
    if (tui_is_active()) {
        char logs_dir[2048], latest_log[2048], jvm_log[2048];
        snprintf(logs_dir, sizeof(logs_dir), "%s/logs", g_config.game_dir);
        mkdir(logs_dir, 0755);
        snprintf(latest_log, sizeof(latest_log), "%s/logs/latest.log", g_config.game_dir);
        snprintf(jvm_log, sizeof(jvm_log), "%s/logs/voxelterm-jvm.log", g_config.game_dir);
        unlink(latest_log);

        int rc = posix_spawn_ex(argv, game_dir_arg, jvm_log, 0,
                                g_config.process_priority, &pid, &exit_code);
        free(classpath);
        if (rc != 0) {
            vt_log("[ERR] %s (rc=%d)", t("启动失败", "spawn failed"), rc);
            return -1;
        }

        if (g_config.launcher_visibility == 0) {
            vt_log("[OK ] %s", t("游戏已启动，正在实时追踪 logs/latest.log ...",
                                 "Game launched. Streaming logs/latest.log ..."));
            tui_tail_game_log(latest_log, jvm_log);
        } else {
            tui_stop_tail();
            vt_log("[OK ] %s", t("游戏已启动", "Game launched"));
        }
        return 0;
    } else {
        int rc = posix_spawn_ex(argv, game_dir_arg, NULL, 1,
                                g_config.process_priority, &pid, &exit_code);
        free(classpath);
        if (rc != 0) {
            fprintf(stderr, "%s (rc=%d)\n", t("启动失败", "spawn failed"), rc);
            return -1;
        }
        printf("%s %d\n", t("游戏已退出，返回码:", "game exited with code"), exit_code);
        return exit_code;
    }
#endif
}