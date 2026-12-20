#include "mclot.h"
#include <cjson/cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
  #include <windows.h>
#else
  #include <unistd.h>
#endif

#ifndef AZURE_CLIENT_ID
#define AZURE_CLIENT_ID "YOUR_AZURE_CLIENT_ID"
#endif

#define DEVICE_CODE_URL "https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode"
#define TOKEN_URL       "https://login.microsoftonline.com/consumers/oauth2/v2.0/token"
#define XBL_URL         "https://user.auth.xboxlive.com/user/authenticate"
#define XSTS_URL        "https://xsts.auth.xboxlive.com/xsts/authorize"
#define MC_LOGIN_URL    "https://api.minecraftservices.com/authentication/login_with_xbox"
#define MC_PROFILE_URL  "https://api.minecraftservices.com/minecraft/profile"

static void sleep_seconds(int sec) {
#ifdef _WIN32
    Sleep((DWORD)sec * 1000);
#else
    sleep((unsigned int)sec);
#endif
}

static const char *jstr(cJSON *o, const char *k) {
    cJSON *x = cJSON_GetObjectItem(o, k);
    return (x && cJSON_IsString(x)) ? x->valuestring : NULL;
}

static int request_device_code(char *device_code, size_t dc_sz,
                               char *user_code, size_t uc_sz,
                               char *uri, size_t uri_sz,
                               int *interval, int *expires_in) {
    char body[512];
    snprintf(body, sizeof(body),
             "client_id=%s&scope=XboxLive.signin%%20offline_access",
             AZURE_CLIENT_ID);

    int status = 0;
    char *resp = http_post(DEVICE_CODE_URL, body,
                           "application/x-www-form-urlencoded", &status);
    if (!resp) return -1;

    cJSON *root = cJSON_Parse(resp);
    free(resp);
    if (!root) return -1;

    const char *dc = jstr(root, "device_code");
    const char *uc = jstr(root, "user_code");
    const char *vu = jstr(root, "verification_uri");
    if (!dc || !uc || !vu) {
        cJSON_Delete(root);
        return -1;
    }

    snprintf(device_code, dc_sz, "%s", dc);
    snprintf(user_code, uc_sz, "%s", uc);
    snprintf(uri, uri_sz, "%s", vu);

    cJSON *iv = cJSON_GetObjectItem(root, "interval");
    cJSON *ex = cJSON_GetObjectItem(root, "expires_in");
    *interval = (iv && cJSON_IsNumber(iv)) ? iv->valueint : 5;
    *expires_in = (ex && cJSON_IsNumber(ex)) ? ex->valueint : 900;

    cJSON_Delete(root);
    return 0;
}

static int poll_ms_token(const char *device_code, int interval, int expires_in,
                         char *access_out, size_t out_sz) {
    char body[1024];
    snprintf(body, sizeof(body),
             "grant_type=urn:ietf:params:oauth:grant-type:device_code"
             "&client_id=%s&device_code=%s",
             AZURE_CLIENT_ID, device_code);

    int elapsed = 0;
    while (elapsed < expires_in) {
        sleep_seconds(interval);
        elapsed += interval;

        int status = 0;
        char *resp = http_post(TOKEN_URL, body,
                               "application/x-www-form-urlencoded", &status);
        if (!resp) continue;

        cJSON *root = cJSON_Parse(resp);
        free(resp);
        if (!root) continue;

        const char *at = jstr(root, "access_token");
        if (at) {
            snprintf(access_out, out_sz, "%s", at);
            cJSON_Delete(root);
            return 0;
        }

        const char *err = jstr(root, "error");
        cJSON_Delete(root);

        if (err && strcmp(err, "authorization_pending") == 0) continue;
        if (err && strcmp(err, "slow_down") == 0) {
            interval += 5;
            continue;
        }
        if (err) {
            mclot_log("[ERR] token: %s", err);
            return -1;
        }
    }
    mclot_log("[ERR] %s", t("设备码已过期", "device code expired"));
    return -1;
}

static int xbl_authenticate(const char *ms_access,
                            char *xbl_out, size_t xbl_sz,
                            char *uhs_out, size_t uhs_sz) {
    char body[4096];
    snprintf(body, sizeof(body),
        "{\"Properties\":{\"AuthMethod\":\"RPS\","
        "\"SiteName\":\"user.auth.xboxlive.com\","
        "\"RpsTicket\":\"d=%s\"},"
        "\"RelyingParty\":\"http://auth.xboxlive.com\","
        "\"TokenType\":\"JWT\"}", ms_access);

    int status = 0;
    char *resp = http_post(XBL_URL, body, "application/json", &status);
    if (!resp || status != 200) {
        if (resp) {
            mclot_log("[ERR] XBL %d: %.200s", status, resp);
            free(resp);
        }
        return -1;
    }

    cJSON *root = cJSON_Parse(resp);
    free(resp);
    if (!root) return -1;

    const char *token = jstr(root, "Token");
    cJSON *dc = cJSON_GetObjectItem(root, "DisplayClaims");
    cJSON *xui = cJSON_GetObjectItem(dc, "xui");
    cJSON *first = cJSON_GetArrayItem(xui, 0);
    const char *uhs = jstr(first, "uhs");

    int ok = (token && uhs);
    if (ok) {
        snprintf(xbl_out, xbl_sz, "%s", token);
        snprintf(uhs_out, uhs_sz, "%s", uhs);
    }
    cJSON_Delete(root);
    return ok ? 0 : -1;
}

static int xsts_authorize(const char *xbl_token,
                          char *xsts_out, size_t xsts_sz,
                          char *uhs_out, size_t uhs_sz) {
    char body[8192];
    snprintf(body, sizeof(body),
        "{\"Properties\":{\"SandboxId\":\"RETAIL\","
        "\"UserTokens\":[\"%s\"]},"
        "\"RelyingParty\":\"rp://api.minecraftservices.com/\","
        "\"TokenType\":\"JWT\"}", xbl_token);

    int status = 0;
    char *resp = http_post(XSTS_URL, body, "application/json", &status);
    if (!resp || status != 200) {
        if (resp) {
            mclot_log("[ERR] XSTS %d: %.300s", status, resp);
            free(resp);
        }
        return -1;
    }

    cJSON *root = cJSON_Parse(resp);
    free(resp);
    if (!root) return -1;

    const char *token = jstr(root, "Token");
    cJSON *dc = cJSON_GetObjectItem(root, "DisplayClaims");
    cJSON *xui = cJSON_GetObjectItem(dc, "xui");
    cJSON *first = cJSON_GetArrayItem(xui, 0);
    const char *uhs = jstr(first, "uhs");

    int ok = (token && uhs);
    if (ok) {
        snprintf(xsts_out, xsts_sz, "%s", token);
        snprintf(uhs_out, uhs_sz, "%s", uhs);
    }
    cJSON_Delete(root);
    return ok ? 0 : -1;
}

int auth_login_xbox(char *name_out, size_t name_sz,
                    char *uuid_out, size_t uuid_sz,
                    char *token_out, size_t token_sz) {
    char device_code[512];
    char user_code[64];
    char verification_uri[256];
    int interval = 5, expires_in = 900;

    if (request_device_code(device_code, sizeof(device_code),
                            user_code, sizeof(user_code),
                            verification_uri, sizeof(verification_uri),
                            &interval, &expires_in) != 0) {
        mclot_log("[ERR] %s", t("申请设备码失败", "device code request failed"));
        return -1;
    }

    mclot_log("[info] %s", t("请在浏览器打开以下网址并输入代码：",
                             "Open this URL in browser and enter code:"));
    mclot_log("[info] URL : %s", verification_uri);
    mclot_log("[info] CODE: %s", user_code);
    mclot_log("[info] %s", t("等待 Microsoft 授权...", "Waiting for Microsoft auth..."));

    char ms_access[4096] = {0};
    if (poll_ms_token(device_code, interval, expires_in,
                      ms_access, sizeof(ms_access)) != 0) {
        return -1;
    }

    char xbl_token[8192] = {0};
    char xbl_uhs[256] = {0};
    if (xbl_authenticate(ms_access, xbl_token, sizeof(xbl_token),
                         xbl_uhs, sizeof(xbl_uhs)) != 0) {
        mclot_log("[ERR] %s", t("Xbox Live 认证失败", "Xbox Live auth failed"));
        return -1;
    }

    char xsts_token[8192] = {0};
    char xsts_uhs[256] = {0};
    if (xsts_authorize(xbl_token, xsts_token, sizeof(xsts_token),
                       xsts_uhs, sizeof(xsts_uhs)) != 0) {
        mclot_log("[ERR] %s", t("XSTS 认证失败", "XSTS auth failed"));
        return -1;
    }

    char identity[10240];
    snprintf(identity, sizeof(identity), "XBL3.0 x=%s;%s",
             xsts_uhs, xsts_token);

    char body[12000];
    snprintf(body, sizeof(body), "{\"identityToken\":\"%s\"}", identity);

    int status = 0;
    char *resp = http_post(MC_LOGIN_URL, body, "application/json", &status);
    if (!resp || status != 200) {
        if (resp) {
            mclot_log("[ERR] MC login %d: %.300s", status, resp);
            free(resp);
        }
        mclot_log("[ERR] %s", t("Minecraft Services 登录失败", "Minecraft login failed"));
        return -1;
    }

    cJSON *root = cJSON_Parse(resp);
    free(resp);
    if (!root) return -1;

    const char *mc_token = jstr(root, "access_token");
    if (!mc_token) {
        cJSON_Delete(root);
        return -1;
    }
    snprintf(token_out, token_sz, "%s", mc_token);
    cJSON_Delete(root);

    int pstatus = 0;
    char *prof = http_get_with_auth(MC_PROFILE_URL, token_out, &pstatus);
    if (!prof || pstatus != 200) {
        if (prof) free(prof);
        mclot_log("[ERR] %s %d", t("获取正版档案失败", "profile fetch failed"), pstatus);
        return -1;
    }

    cJSON *proot = cJSON_Parse(prof);
    free(prof);
    if (!proot) return -1;

    const char *id = jstr(proot, "id");
    const char *name = jstr(proot, "name");
    if (!id || !name) {
        cJSON_Delete(proot);
        return -1;
    }

    snprintf(uuid_out, uuid_sz, "%s", id);
    snprintf(name_out, name_sz, "%s", name);
    cJSON_Delete(proot);

    g_config.online = true;
    g_config.login_method = 1;
    g_config.use_custom_uuid = true;
    snprintf(g_config.username, sizeof(g_config.username), "%s", name_out);
    snprintf(g_config.uuid, sizeof(g_config.uuid), "%s", uuid_out);
    snprintf(g_config.access_token, sizeof(g_config.access_token), "%s", token_out);
    config_save();

    mclot_log("[OK ] %s: %s", t("正版登录成功", "Microsoft login success"), name_out);
    return 0;
}