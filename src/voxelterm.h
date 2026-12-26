#ifndef VOXELTERM_H
#define VOXELTERM_H

#include <stdbool.h>
#include <stddef.h>

#ifdef _WIN32
  #define PATH_SEP '\\'
  #define CLASSPATH_SEP ";"
#else
  #define PATH_SEP '/'
  #define CLASSPATH_SEP ":"
#endif

#define VOXELTERM_DIR_NAME ".voxelterm"
#define VOXELTERM_VERSION  "0.7.0"
#define MANIFEST_URL "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json"

#define HTTP_TYPE_META   0
#define HTTP_TYPE_LIB    1
#define HTTP_TYPE_ASSET  2
#define HTTP_TYPE_CLIENT 3

typedef struct {
    char id[64];
    char type[32];
    char release_time[32];
    char url[512];
} VersionEntry;

typedef struct {
    char url[512];
    char path[512];
    char sha1[41];
    long long size;
    int  is_native;
} DownloadTask;

typedef struct {
    char mainClass[256];
    char assetIndexId[32];
    char assetIndexUrl[512];
    char assetIndexSha1[41];
    long long assetIndexSize;
    int  javaMajor;
    DownloadTask *tasks;
    int  task_count;
    int  task_cap;
} VersionDetail;

typedef struct {
    char access_token[4096];
    char username[64];
    char uuid[64];
    char refresh_token[4096];
} AuthResult;

typedef struct {
    char game_dir[1024];
    char java_path[512];
    char username[64];
    char uuid[64];
    bool use_custom_uuid;
    int  max_memory_mb;
    int  min_memory_mb;
    int  lang;
    char recent[16][64];
    int  recent_count;

    int  instance_isolation;
    int  window_title_mode;
    char window_title_custom[128];
    char custom_text[64];
    int  launcher_visibility;
    int  process_priority;
    int  window_size_mode;
    int  window_width;
    int  window_height;
    int  login_method;
    int  ip_protocol;

    bool owner_verified;
    char mc_access_token[4096];
    char mc_uuid[64];
    char mc_username[64];
} Config;

extern Config g_config;

const char *t(const char *zh, const char *en);

char *http_get_to_memory(const char *url, size_t *out_len);
int   http_download_file(const char *url, const char *dest_path);
char *http_post(const char *url, const char *body,
                const char *content_type, int *out_status);
char *http_get_with_auth(const char *url, const char *bearer, int *out_status);
int   http_build_url_candidates(const char *url, char cands[][2048], int max_cands);
int   http_detect_type(const char *url);
int   http_benchmark_type(int type, const char *sample_url);
double http_aria2_get_speed(void);

int   manifest_fetch(VersionEntry **out, int *count);
char *manifest_get_url(const VersionEntry *entries, int count, const char *id);

int  version_detail_parse(const char *json, VersionDetail *out);
void version_detail_free(VersionDetail *d);

int  download_version(VersionDetail *d, const char *version_id);
void download_log_worker(const char *fmt, ...);
void download_log_poll(void);
void download_progress_get(int *active, int *total, int *done,
                           char *current, size_t cur_sz);
double download_speed_bps(void);
void   download_set_speed(double bps);

int  launch_game(const char *version_id, const VersionDetail *d);

void md5_buffer(const unsigned char *data, size_t len, unsigned char digest[16]);
void md5_string(const char *input, unsigned char digest[16]);
void offline_uuid(const char *username, char uuid_out[33]);

int  sha1_file(const char *path, char out_hex[41]);

void config_load(void);
int  config_save(void);
void config_sync_uuid(void);
void config_add_recent(const char *version_id);
int  uuid_normalize(const char *in, char out[33]);
void uuid_dashed(const char *raw32, char out[40]);

int  detect_java(char *out, size_t out_size);
int  detect_java_for_version(int required_major, char *out, size_t out_size);
int  detect_official_game_dir(char *out, size_t out_size);

int  auth_device_code_login(AuthResult *out);
int  auth_restore_or_login(AuthResult *out);
int  auth_verify_token(void);

int  tui_run(void);
void vt_log(const char *fmt, ...);
int  tui_is_active(void);
void tui_tail_game_log(const char *latest_log, const char *jvm_log);
void tui_stop_tail(void);

#ifndef _WIN32
int posix_spawn_ex(char *const argv[], const char *work_dir,
                   const char *log_path, int wait_exit, int priority,
                   unsigned long *out_pid, int *exit_code);
#endif

#endif