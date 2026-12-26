#include "voxelterm.h"
#include <cjson/cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int cmp_release_time_desc(const void *a, const void *b) {
    const VersionEntry *va = (const VersionEntry *)a;
    const VersionEntry *vb = (const VersionEntry *)b;
    int c = strcmp(vb->release_time, va->release_time);
    if (c != 0) return c;
    return strcmp(vb->id, va->id);
}

int manifest_fetch(VersionEntry **out, int *count) {
    char *json = http_get_to_memory(MANIFEST_URL, NULL);
    if (!json) return -1;

    cJSON *root = cJSON_Parse(json);
    free(json);
    if (!root) return -1;

    cJSON *versions = cJSON_GetObjectItem(root, "versions");
    int n = cJSON_GetArraySize(versions);
    VersionEntry *arr = calloc(n, sizeof(VersionEntry));
    if (!arr) { cJSON_Delete(root); return -1; }

    for (int i = 0; i < n; i++) {
        cJSON *v = cJSON_GetArrayItem(versions, i);
        cJSON *id   = cJSON_GetObjectItem(v, "id");
        cJSON *type = cJSON_GetObjectItem(v, "type");
        cJSON *rt   = cJSON_GetObjectItem(v, "releaseTime");
        cJSON *url  = cJSON_GetObjectItem(v, "url");
        if (id && cJSON_IsString(id))
            strncpy(arr[i].id, id->valuestring, sizeof(arr[i].id) - 1);
        if (type && cJSON_IsString(type))
            strncpy(arr[i].type, type->valuestring, sizeof(arr[i].type) - 1);
        if (rt && cJSON_IsString(rt))
            strncpy(arr[i].release_time, rt->valuestring, sizeof(arr[i].release_time) - 1);
        if (url && cJSON_IsString(url))
            strncpy(arr[i].url, url->valuestring, sizeof(arr[i].url) - 1);
    }

    qsort(arr, (size_t)n, sizeof(VersionEntry), cmp_release_time_desc);

    cJSON_Delete(root);
    *out = arr;
    *count = n;
    return 0;
}

char *manifest_get_url(const VersionEntry *entries, int count, const char *id) {
    for (int i = 0; i < count; i++)
        if (strcmp(entries[i].id, id) == 0)
            return strdup(entries[i].url);
    return NULL;
}