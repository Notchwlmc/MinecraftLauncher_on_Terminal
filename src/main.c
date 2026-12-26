#include "voxelterm.h"
#include "auth.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <locale.h>
#include <curl/curl.h>

Config g_config;

static void init_default_config(void) {
#ifdef _WIN32
    const char *home = getenv("USERPROFILE");
    if (!home) home = getenv("HOME");
#else
    const char *home = getenv("HOME");
#endif
    if (!home) home = ".";

    char official_dir[1024] = {0};
    if (detect_official_game_dir(official_dir, sizeof(official_dir))) {
        strncpy(g_config.game_dir, official_dir, sizeof(g_config.game_dir) - 1);
        g_config.game_dir[sizeof(g_config.game_dir) - 1] = '\0';
    } else {
        snprintf(g_config.game_dir, sizeof(g_config.game_dir), "%s/%s", home, VOXELTERM_DIR_NAME);
    }
    for (char *p = g_config.game_dir; *p; p++)
        if (*p == '\\') *p = '/';

    char java_exe[1024] = {0};
    if (detect_java(java_exe, sizeof(java_exe))) {
        strncpy(g_config.java_path, java_exe, sizeof(g_config.java_path) - 1);
        g_config.java_path[sizeof(g_config.java_path) - 1] = '\0';
    } else {
        strcpy(g_config.java_path, "java");
    }

    strcpy(g_config.username, "Steve");
    g_config.use_custom_uuid = false;
    g_config.uuid[0] = '\0';
    g_config.max_memory_mb = 2048;
    g_config.min_memory_mb = 512;
    g_config.lang = 0;
    g_config.recent_count = 0;

    g_config.instance_isolation = 0;
    g_config.window_title_mode = 0;
    g_config.window_title_custom[0] = '\0';
    strcpy(g_config.custom_text, "VoxelTerm");
    g_config.launcher_visibility = 0;
    g_config.process_priority = 2;
    g_config.window_size_mode = 0;
    g_config.window_width = 1280;
    g_config.window_height = 720;
    g_config.login_method = 1;
    g_config.ip_protocol = 0;

    g_config.owner_verified = false;
    g_config.mc_access_token[0] = '\0';
    g_config.mc_uuid[0] = '\0';
    g_config.mc_username[0] = '\0';
}

static int run_main(int argc, char **argv) {
    init_default_config();
    config_load();
    config_sync_uuid();

    if (argc >= 2 && strcmp(argv[1], "--version") == 0) {
        printf("VoxelTerm %s (unofficial third-party launcher)\n", VOXELTERM_VERSION);
        printf("%s\n",
               t("声明: VoxelTerm 为独立第三方项目，与 Mojang Studios、Microsoft 及 Minecraft 官方无任何关联或认可关系。",
                 "Disclaimer: VoxelTerm is an independent third-party project, not affiliated with, endorsed by, or approved by Mojang Studios or Microsoft."));
        return 0;
    }

    if (argc >= 2 && strcmp(argv[1], "--login") == 0) {
        printf("%s\n",
               t("VoxelTerm 为独立第三方项目，与 Mojang Studios、Microsoft 及 Minecraft 官方无关联。",
                 "VoxelTerm is an independent third-party project, not affiliated with Mojang Studios or Microsoft."));
        AuthResult ar;
        if (auth_device_code_login(&ar) != 0) {
            fprintf(stderr, "%s\n", t("正版登录失败", "login failed"));
            return 1;
        }
        g_config.owner_verified = true;
        g_config.login_method = 1;
        snprintf(g_config.mc_access_token, sizeof(g_config.mc_access_token), "%s", ar.access_token);
        snprintf(g_config.mc_uuid, sizeof(g_config.mc_uuid), "%s", ar.uuid);
        snprintf(g_config.mc_username, sizeof(g_config.mc_username), "%s", ar.username);
        snprintf(g_config.username, sizeof(g_config.username), "%s", ar.username);
        config_save();
        printf("%s: %s\n", t("登录成功", "Login success"), ar.username);
        printf("UUID: %s\n", ar.uuid);
        return 0;
    }

    if (argc < 2 || strcmp(argv[1], "--tui") == 0) {
        return tui_run();
    }

    if (!g_config.owner_verified) {
        fprintf(stderr, "%s\n",
                t("必须先完成正版登录验证：./voxelterm --login 或在 TUI 中执行 :login",
                  "Microsoft ownership verification required. Run ./voxelterm --login or :login in TUI first."));
        return 1;
    }

    const char *target_version = argv[1];
    if (argc >= 3) {
        strncpy(g_config.username, argv[2], 63);
        g_config.username[63] = '\0';
        config_sync_uuid();
    }
    if (argc >= 4) {
        strncpy(g_config.java_path, argv[3], 511);
        g_config.java_path[511] = '\0';
    }

    VersionEntry *entries = NULL;
    int count = 0;
    if (manifest_fetch(&entries, &count) != 0) {
        fprintf(stderr, "%s\n", t("获取版本清单失败", "manifest fetch failed"));
        return 1;
    }

    char *ver_url = manifest_get_url(entries, count, target_version);
    if (!ver_url) {
        fprintf(stderr, "%s: %s\n", t("找不到版本", "version not found"), target_version);
        free(entries);
        return 1;
    }

    char *ver_json = http_get_to_memory(ver_url, NULL);
    free(ver_url);
    free(entries);
    if (!ver_json) {
        fprintf(stderr, "%s\n", t("获取版本 JSON 失败", "version json fetch failed"));
        return 1;
    }

    VersionDetail detail;
    if (version_detail_parse(ver_json, &detail) != 0) {
        fprintf(stderr, "%s\n", t("解析版本 JSON 失败", "parse failed"));
        free(ver_json);
        return 1;
    }
    free(ver_json);

    if (download_version(&detail, target_version) != 0) {
        fprintf(stderr, "%s\n", t("下载失败", "download failed"));
        version_detail_free(&detail);
        return 1;
    }

    int rc = launch_game(target_version, &detail);
    version_detail_free(&detail);
    return rc == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    setlocale(LC_ALL, "");
#ifdef SIGPIPE
    signal(SIGPIPE, SIG_IGN);
#endif
    curl_global_init(CURL_GLOBAL_DEFAULT);
    int rc = run_main(argc, argv);
    curl_global_cleanup();
    return rc;
}