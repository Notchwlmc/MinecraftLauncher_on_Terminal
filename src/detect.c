#include "voxelterm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifdef _WIN32
  #include <windows.h>
  #include <io.h>
  #define PATH_EXISTS(p) (_access((p), 0) == 0)
#else
  #include <unistd.h>
  #include <dirent.h>
  #include <sys/stat.h>
  #define PATH_EXISTS(p) (access((p), 0) == 0)
#endif

typedef struct {
    char path[512];
    int  major;
} JavaCand;

static JavaCand g_cands[64];
static int g_cand_count = 0;
static int g_collected = 0;
static int g_exec_count = 0;

static int file_ok(const char *p) {
    return p && *p && PATH_EXISTS(p);
}

static void normalize(char *s) {
    for (char *p = s; *p; p++) if (*p == '\\') *p = '/';
}

static int parse_major(const char *v) {
    while (*v && !isdigit((unsigned char)*v)) v++;
    if (!*v) return 0;
    if (v[0] == '1' && v[1] == '.') {
        v += 2;
        int m = 0;
        while (isdigit((unsigned char)*v)) { m = m * 10 + (*v - '0'); v++; }
        return m;
    }
    int m = 0;
    while (isdigit((unsigned char)*v)) { m = m * 10 + (*v - '0'); v++; }
    return m;
}

static int read_release_major(const char *exe, int *out) {
    char path[1024];
    snprintf(path, sizeof(path), "%s", exe);
    normalize(path);
    char *s1 = strrchr(path, '/');
    if (!s1) return 0;
    *s1 = '\0';
    char *s2 = strrchr(path, '/');
    if (!s2) return 0;
    *s2 = '\0';
    char rel[1100];
    snprintf(rel, sizeof(rel), "%s/release", path);
    FILE *fp = fopen(rel, "rb");
    if (!fp) return 0;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    char *k = strstr(buf, "JAVA_VERSION=");
    if (!k) return 0;
    k += strlen("JAVA_VERSION=");
    if (*k == '"') k++;
    char ver[128];
    int i = 0;
    while (*k && *k != '"' && *k != '\n' && *k != '\r' && i < 127)
        ver[i++] = *k++;
    ver[i] = '\0';
    *out = parse_major(ver);
    return *out > 0;
}

static int exec_java_major(const char *exe) {
    if (g_exec_count >= 16) return 0;
    g_exec_count++;
    char cmd[1200];
    snprintf(cmd, sizeof(cmd), "\"%s\" -version 2>&1", exe);
#ifdef _WIN32
    FILE *fp = _popen(cmd, "r");
#else
    FILE *fp = popen(cmd, "r");
#endif
    if (!fp) return 0;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
#ifdef _WIN32
    _pclose(fp);
#else
    pclose(fp);
#endif
    buf[n] = '\0';
    char *k = strstr(buf, "version \"");
    if (!k) return 0;
    k += strlen("version \"");
    return parse_major(k);
}

static int java_major_of(const char *exe) {
    int m = 0;
    if (read_release_major(exe, &m)) return m;
    return exec_java_major(exe);
}

static void add_cand(const char *exe) {
    if (!file_ok(exe)) return;
    char norm[512];
    snprintf(norm, sizeof(norm), "%s", exe);
    normalize(norm);
    for (int i = 0; i < g_cand_count; i++)
        if (strcmp(g_cands[i].path, norm) == 0) return;
    if (g_cand_count >= 64) return;
    int m = java_major_of(norm);
    snprintf(g_cands[g_cand_count].path, sizeof(g_cands[0].path), "%s", norm);
    g_cands[g_cand_count].major = m;
    g_cand_count++;
}

static void add_java_home(const char *home) {
#ifdef _WIN32
    char exe[1024];
    snprintf(exe, sizeof(exe), "%s/bin/java.exe", home);
    if (file_ok(exe)) { add_cand(exe); return; }
    snprintf(exe, sizeof(exe), "%s/bin/javaw.exe", home);
    if (file_ok(exe)) add_cand(exe);
#else
    char exe[1024];
    snprintf(exe, sizeof(exe), "%s/bin/java", home);
    if (file_ok(exe)) add_cand(exe);
#endif
}

#ifdef _WIN32
static void scan_base_dir(const char *base) {
    char pattern[1024];
    snprintf(pattern, sizeof(pattern), "%s/*", base);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        char home[1024];
        snprintf(home, sizeof(home), "%s/%s", base, fd.cFileName);
        add_java_home(home);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static void scan_registry_key(const char *keypath) {
    HKEY hKey;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, keypath, 0, KEY_READ, &hKey) != ERROR_SUCCESS)
        return;
    DWORD idx = 0;
    char sub[256];
    for (;;) {
        DWORD sublen = sizeof(sub);
        if (RegEnumKeyExA(hKey, idx++, sub, &sublen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        char subkey[512];
        snprintf(subkey, sizeof(subkey), "%s\\%s", keypath, sub);
        HKEY hSub;
        if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, subkey, 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
            char home[512];
            DWORD sz = sizeof(home);
            if (RegQueryValueExA(hSub, "JavaHome", NULL, NULL, (LPBYTE)home, &sz) == ERROR_SUCCESS)
                add_java_home(home);
            RegCloseKey(hSub);
        }
    }
    RegCloseKey(hKey);
}
#else
static void scan_base_dir(const char *base) {
    DIR *d = opendir(base);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        char home[1024];
        snprintf(home, sizeof(home), "%s/%s", base, ent->d_name);
        add_java_home(home);
    }
    closedir(d);
}
#endif

static void collect_candidates(void) {
    if (g_collected) return;
    g_collected = 1;

#ifdef _WIN32
    scan_base_dir("C:/Program Files (x86)/Minecraft Launcher/runtime");
    scan_base_dir("C:/Program Files/Minecraft Launcher/runtime");

    const char *local = getenv("LOCALAPPDATA");
    if (local) {
        char rt[1024];
        snprintf(rt, sizeof(rt), "%s/Packages/Microsoft.4297127D64EC6_8wekyb3d8bbwe/LocalCache/Local/runtime", local);
        scan_base_dir(rt);
    }

    scan_registry_key("SOFTWARE\\JavaSoft\\Java Development Kit");
    scan_registry_key("SOFTWARE\\JavaSoft\\Java Runtime Environment");
    scan_registry_key("SOFTWARE\\Wow6432Node\\JavaSoft\\Java Development Kit");
    scan_registry_key("SOFTWARE\\Wow6432Node\\JavaSoft\\Java Runtime Environment");

    const char *jh = getenv("JAVA_HOME");
    if (jh) add_java_home(jh);

    scan_base_dir("C:/Program Files/Java");
    scan_base_dir("C:/Program Files/Eclipse Adoptium");
    scan_base_dir("C:/Program Files/Zulu");
    scan_base_dir("C:/Program Files/Microsoft");
    scan_base_dir("C:/Program Files/Amazon Corretto");
    scan_base_dir("C:/Program Files/BellSoft");
    scan_base_dir("C:/Program Files (x86)/Java");

    const char *path = getenv("PATH");
    if (path) {
        char buf[8192];
        snprintf(buf, sizeof(buf), "%s", path);
        char *p = buf;
        while (p && *p) {
            char *semi = strchr(p, ';');
            if (semi) *semi = '\0';
            char exe[1024];
            snprintf(exe, sizeof(exe), "%s/java.exe", p);
            if (file_ok(exe)) add_cand(exe);
            snprintf(exe, sizeof(exe), "%s/javaw.exe", p);
            if (file_ok(exe)) add_cand(exe);
            if (!semi) break;
            p = semi + 1;
        }
    }
#else
    const char *jh = getenv("JAVA_HOME");
    if (jh) add_java_home(jh);

    scan_base_dir("/usr/lib/jvm");
    scan_base_dir("/usr/lib64/jvm");
    scan_base_dir("/opt/java");
    scan_base_dir("/opt");

    add_cand("/usr/bin/java");
    add_cand("/usr/local/bin/java");
    add_cand("/bin/java");

    const char *path = getenv("PATH");
    if (path) {
        char buf[8192];
        snprintf(buf, sizeof(buf), "%s", path);
        char *p = buf;
        while (p && *p) {
            char *colon = strchr(p, ':');
            if (colon) *colon = '\0';
            char exe[1024];
            snprintf(exe, sizeof(exe), "%s/java", p);
            if (file_ok(exe)) add_cand(exe);
            if (!colon) break;
            p = colon + 1;
        }
    }
#endif
}

int detect_java_for_version(int required_major, char *out, size_t out_size) {
    collect_candidates();
    if (g_cand_count == 0) return 0;

    if (required_major > 0) {
        for (int i = 0; i < g_cand_count; i++) {
            if (g_cands[i].major == required_major) {
                snprintf(out, out_size, "%s", g_cands[i].path);
                return 1;
            }
        }
        int best = -1, best_major = 99999;
        for (int i = 0; i < g_cand_count; i++) {
            if (g_cands[i].major > required_major && g_cands[i].major < best_major) {
                best_major = g_cands[i].major;
                best = i;
            }
        }
        if (best >= 0) {
            snprintf(out, out_size, "%s", g_cands[best].path);
            return 1;
        }
    }

    snprintf(out, out_size, "%s", g_cands[0].path);
    return 1;
}

int detect_java(char *out, size_t out_size) {
    if (detect_java_for_version(0, out, out_size)) return 1;
    snprintf(out, out_size, "java");
    return 0;
}

int detect_official_game_dir(char *out, size_t out_size) {
#ifdef _WIN32
    const char *appdata = getenv("APPDATA");
    if (!file_ok(appdata)) return 0;
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s/.minecraft", appdata);
    normalize(dir);
    if (!PATH_EXISTS(dir)) return 0;
    snprintf(out, out_size, "%s", dir);
    return 1;
#else
    const char *home = getenv("HOME");
    if (!file_ok(home)) return 0;
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s/.minecraft", home);
    if (!PATH_EXISTS(dir)) return 0;
    snprintf(out, out_size, "%s", dir);
    return 1;
#endif
}