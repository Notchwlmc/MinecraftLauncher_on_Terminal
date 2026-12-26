#include "auth.h"
#include "voxelterm.h"
#include <cjson/cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
  #include <windows.h>
#else
  #include <unistd.h>
#endif

#define AZURE_CLIENT_ID "68be8e0e-5348-41ef-8388-8afb1d697034"
#define DEVICE_CODE_URL "https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode"
#define TOKEN_URL       "https://login.microsoftonline.com/consumers/oauth2/v2.0/token"
#define XBL_URL         "https://user.auth.xboxlive.com/user/authenticate"
#define XSTS_URL        "https://xsts.auth.xboxlive.com/xsts/authorize"
#define MC_LOGIN_URL    "https://api.minecraftservices.com/authentication/login_with_xbox"
#define MC_PROFILE_URL  "https://api.minecraftservices.com/minecraft/profile"

static void sleep_sec(int s) {
#ifdef _WIN32
    Sleep((DWORD)s * 1000);
#else
    sleep((unsigned)s);
#endif
}

static const char *jstr(cJSON *o, const char *k) {
    cJSON *x = cJSON_GetObjectItem(o, k);
    return (x && cJSON_IsString(x)) ? x->valuestring : NULL;
}

static char *post_json(const char *url, const char *body, int *status) {
    return http_post(url, body, "application/json", status);
}

static char *post_form(const char *url, const char *body, int *status) {
    return http_post(url, body, "application/x-www-form-urlencoded", status);
}

typedef struct {
    char device_code[512];
    char user_code[32];
    char verification_uri[256];
    int interval;
    int expires_in;
} DeviceCode;

static int request_device_code(DeviceCode *out) {
    char body[512];
    snprintf(body, sizeof(body),
             "client_id=%s&scope=XboxLive.signin%%20offline_access",
             AZURE_CLIENT_ID);

    int status = 0;
    char *resp = post_form(DEVICE_CODE_URL, body, &status);
    if (!resp || status != 200) {
        vt_log("[ERR] %s (HTTP %d)", t("设备码请求失败", "Device code request failed"), status);
        free(resp);
        return -1;
    }

    cJSON *root = cJSON_Parse(resp);
    free(resp);
    if (!root) return -1;

    const char *dc = jstr(root, "device_code");
    const char *uc = jstr(root, "user_code");
    const char *vu = jstr(root, "verification_uri");
    cJSON *iv = cJSON_GetObjectItem(root, "interval");
    cJSON *ex = cJSON_GetObjectItem(root, "expires_in");
    if (!dc || !uc || !vu) {
        cJSON_Delete(root);
        return -1;
    }

    snprintf(out->device_code, sizeof(out->device_code), "%s", dc);
    snprintf(out->user_code, sizeof(out->user_code), "%s", uc);
    snprintf(out->verification_uri, sizeof(out->verification_uri), "%s", vu);
    out->interval = (iv && cJSON_IsNumber(iv)) ? iv->valueint : 5;
    out->expires_in = (ex && cJSON_IsNumber(ex)) ? ex->valueint : 900;
    cJSON_Delete(root);
    return 0;
}

static int poll_ms_token(DeviceCode *dc, char *access_out, size_t sz) {
    char body[1024];
    snprintf(body, sizeof(body),
             "grant_type=urn:ietf:params:oauth:grant-type:device_code"
             "&client_id=%s&device_code=%s",
             AZURE_CLIENT_ID, dc->device_code);

    int elapsed = 0;
    while (elapsed < dc->expires_in) {
        sleep_sec(dc->interval);
        elapsed += dc->interval;

        int status = 0;
        char *resp = post_form(TOKEN_URL, body, &status);
        if (!resp) continue;

        cJSON *root = cJSON_Parse(resp);
        free(resp);
        if (!root) continue;

        const char *at = jstr(root, "access_token");
        if (at) {
            snprintf(access_out, sz, "%s", at);
            cJSON_Delete(root);
            return 0;
        }

        const char *err = jstr(root, "error");
        cJSON_Delete(root);

        if (err && strcmp(err, "authorization_pending") == 0) continue;
        if (err && strcmp(err, "slow_down") == 0) { dc->interval += 5; continue; }

        vt_log("[ERR] %s: %s", t("令牌轮询失败", "token polling error"), err ? err : "unknown");
        return -1;
    }
    vt_log("[ERR] %s", t("设备码已过期", "device code expired"));
    return -1;
}

static int xbl_auth(const char *ms_access, char *xbl_out, size_t xbl_sz,
                    char *uhs_out, size_t uhs_sz) {
    char body[2048];
    snprintf(body, sizeof(body),
        "{\"Properties\":{\"AuthMethod\":\"RPS\","
        "\"SiteName\":\"user.auth.xboxlive.com\","
        "\"RpsTicket\":\"d=%s\"},"
        "\"RelyingParty\":\"http://auth.xboxlive.com\","
        "\"TokenType\":\"JWT\"}", ms_access);

    int status = 0;
    char *resp = post_json(XBL_URL, body, &status);
    if (!resp || status != 200) {
        vt_log("[ERR] %s (HTTP %d)", t("Xbox Live 认证失败", "Xbox Live auth failed"), status);
        free(resp);
        return -1;
    }

    cJSON *root = cJSON_Parse(resp);
    free(resp);
    if (!root) return -1;

    const char *token = jstr(root, "Token");
    cJSON *dc = cJSON_GetObjectItem(root, "DisplayClaims");
    cJSON *xui = dc ? cJSON_GetObjectItem(dc, "xui") : NULL;
    cJSON *first = xui ? cJSON_GetArrayItem(xui, 0) : NULL;
    const char *uhs = first ? jstr(first, "uhs") : NULL;

    if (!token || !uhs) { cJSON_Delete(root); return -1; }
    snprintf(xbl_out, xbl_sz, "%s", token);
    snprintf(uhs_out, uhs_sz, "%s", uhs);
    cJSON_Delete(root);
    return 0;
}

static int xsts_auth(const char *xbl_token, char *xsts_out, size_t xsts_sz,
                     char *uhs_out, size_t uhs_sz) {
    char body[2048];
    snprintf(body, sizeof(body),
        "{\"Properties\":{\"SandboxId\":\"RETAIL\","
        "\"UserTokens\":[\"%s\"]},"
        "\"RelyingParty\":\"rp://api.minecraftservices.com/\","
        "\"TokenType\":\"JWT\"}", xbl_token);

    int status = 0;
    char *resp = post_json(XSTS_URL, body, &status);
    if (!resp || status != 200) {
        vt_log("[ERR] %s (HTTP %d)", t("XSTS 认证失败", "XSTS auth failed"), status);
        free(resp);
        return -1;
    }

    cJSON *root = cJSON_Parse(resp);
    free(resp);
    if (!root) return -1;

    const char *token = jstr(root, "Token");
    cJSON *dc = cJSON_GetObjectItem(root, "DisplayClaims");
    cJSON *xui = dc ? cJSON_GetObjectItem(dc, "xui") : NULL;
    cJSON *first = xui ? cJSON_GetArrayItem(xui, 0) : NULL;
    const char *uhs = first ? jstr(first, "uhs") : NULL;

    if (!token || !uhs) { cJSON_Delete(root); return -1; }
    snprintf(xsts_out, xsts_sz, "%s", token);
    snprintf(uhs_out, uhs_sz, "%s", uhs);
    cJSON_Delete(root);
    return 0;
}

int auth_device_code_login(AuthResult *out) {
    memset(out, 0, sizeof(*out));

    DeviceCode dc;
    memset(&dc, 0, sizeof(dc));
    if (request_device_code(&dc) != 0) return -1;

    vt_log("%s %s", t("请打开浏览器访问", "Open this URL in your browser:"), dc.verification_uri);
    vt_log("%s %s", t("输入代码", "Enter code:"), dc.user_code);
    vt_log("%s", t("等待授权中...", "Waiting for authorization..."));

    char ms_access[4096] = {0};
    if (poll_ms_token(&dc, ms_access, sizeof(ms_access)) != 0) return -1;

    char xbl_token[4096] = {0}, uhs[128] = {0};
    if (xbl_auth(ms_access, xbl_token, sizeof(xbl_token), uhs, sizeof(uhs)) != 0)
        return -1;

    char xsts_token[4096] = {0}, xsts_uhs[128] = {0};
    if (xsts_auth(xbl_token, xsts_token, sizeof(xsts_token), xsts_uhs, sizeof(xsts_uhs)) != 0)
        return -1;

    char body[16384];
    snprintf(body, sizeof(body),
             "{\"identityToken\":\"XBL3.0 x=%s;%s\"}", xsts_uhs, xsts_token);

    int status = 0;
    char *resp = post_json(MC_LOGIN_URL, body, &status);
    if (!resp || status != 200) {
        vt_log("[ERR] %s (HTTP %d)", t("Minecraft 登录失败", "Minecraft login failed"), status);
        if (resp) vt_log("%s", resp);
        free(resp);
        return -1;
    }

    cJSON *root = cJSON_Parse(resp);
    free(resp);
    if (!root) return -1;

    const char *mc_at = jstr(root, "access_token");
    if (!mc_at) { cJSON_Delete(root); return -1; }
    snprintf(out->access_token, sizeof(out->access_token), "%s", mc_at);
    cJSON_Delete(root);

    char *prof = http_get_with_auth(MC_PROFILE_URL, out->access_token, &status);
    if (!prof || status != 200) {
        vt_log("[ERR] %s (HTTP %d)", t("获取 Minecraft 档案失败", "profile fetch failed"), status);
        free(prof);
        return -1;
    }

    cJSON *p = cJSON_Parse(prof);
    free(prof);
    if (!p) return -1;

    const char *id = jstr(p, "id");
    const char *name = jstr(p, "name");
    if (id) snprintf(out->uuid, sizeof(out->uuid), "%s", id);
    if (name) snprintf(out->username, sizeof(out->username), "%s", name);
    cJSON_Delete(p);

    return (out->uuid[0] && out->username[0]) ? 0 : -1;
}

int auth_verify_token(void) {
    if (!g_config.mc_access_token[0]) return -1;

    int status = 0;
    char *prof = http_get_with_auth(MC_PROFILE_URL, g_config.mc_access_token, &status);
    if (!prof || status != 200) {
        free(prof);
        return -1;
    }

    cJSON *p = cJSON_Parse(prof);
    free(prof);
    if (!p) return -1;

    const char *id = jstr(p, "id");
    const char *name = jstr(p, "name");
    if (!id || !name) {
        cJSON_Delete(p);
        return -1;
    }

    snprintf(g_config.mc_uuid, sizeof(g_config.mc_uuid), "%s", id);
    snprintf(g_config.mc_username, sizeof(g_config.mc_username), "%s", name);
    snprintf(g_config.username, sizeof(g_config.username), "%s", name);
    cJSON_Delete(p);

    config_save();
    return 0;
}

int auth_restore_or_login(AuthResult *out) {
    memset(out, 0, sizeof(*out));

    if (auth_verify_token() == 0) {
        snprintf(out->access_token, sizeof(out->access_token), "%s", g_config.mc_access_token);
        snprintf(out->username, sizeof(out->username), "%s", g_config.mc_username);
        snprintf(out->uuid, sizeof(out->uuid), "%s", g_config.mc_uuid);
        return 0;
    }

    return auth_device_code_login(out);
}