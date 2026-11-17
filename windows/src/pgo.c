#include "pgo.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static PGOContext g_pgo = {0};

void pgo_init(void) {
    g_pgo.enabled_generate = 0;
    g_pgo.enabled_use = 0;
    strcpy(g_pgo.profile_path, "itsuki.prof");
    g_pgo.funcs = NULL;
    g_pgo.total_funcs_loaded = 0;
    g_pgo.hot_funcs_count = 0;
    g_pgo.cold_funcs_count = 0;
    g_pgo.max_call_count = 0;
}

void pgo_set_generate(int enabled, const char* path) {
    g_pgo.enabled_generate = enabled;
    if (path && path[0] != '\0') {
        strncpy(g_pgo.profile_path, path, sizeof(g_pgo.profile_path) - 1);
        g_pgo.profile_path[sizeof(g_pgo.profile_path) - 1] = '\0';
    }
}

void pgo_set_use(int enabled, const char* path) {
    g_pgo.enabled_use = enabled;
    if (path && path[0] != '\0') {
        strncpy(g_pgo.profile_path, path, sizeof(g_pgo.profile_path) - 1);
        g_pgo.profile_path[sizeof(g_pgo.profile_path) - 1] = '\0';
    }
}

int pgo_is_generate_enabled(void) {
    return g_pgo.enabled_generate;
}

int pgo_is_use_enabled(void) {
    return g_pgo.enabled_use;
}

const char* pgo_get_profile_path(void) {
    return g_pgo.profile_path;
}

int pgo_load_profile(const char* filepath) {
    const char* path = (filepath && filepath[0] != '\0') ? filepath : g_pgo.profile_path;
    FILE* f = fopen(path, "r");
    if (!f) return 0;

    char line[512];
    int section = 0; // 1 = FUNCTIONS

    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n')) {
            line[--len] = '\0';
        }
        if (len == 0 || line[0] == '#') continue;

        if (strcmp(line, "[FUNCTIONS]") == 0) {
            section = 1;
            continue;
        }

        if (section == 1) {
            char name[128];
            long long cnt = 0;
            if (sscanf(line, "%127s %lld", name, &cnt) == 2) {
                PGOFuncProfile* p = (PGOFuncProfile*)malloc(sizeof(PGOFuncProfile));
                strncpy(p->name, name, sizeof(p->name) - 1);
                p->name[sizeof(p->name) - 1] = '\0';
                p->call_count = cnt;
                p->next = g_pgo.funcs;
                g_pgo.funcs = p;
                g_pgo.total_funcs_loaded++;

                if (cnt > g_pgo.max_call_count) {
                    g_pgo.max_call_count = cnt;
                }
                if (cnt == 0) {
                    g_pgo.cold_funcs_count++;
                }
            }
        }
    }
    fclose(f);

    // Consideramos "hot" las funciones que representan al menos el 5% del max_call_count (o >= 50 llamadas)
    int64_t hot_thresh = (g_pgo.max_call_count / 20 > 50) ? (g_pgo.max_call_count / 20) : 50;
    PGOFuncProfile* cur = g_pgo.funcs;
    while (cur != NULL) {
        if (cur->call_count >= hot_thresh) {
            g_pgo.hot_funcs_count++;
        }
        cur = cur->next;
    }

    return g_pgo.total_funcs_loaded;
}

int64_t pgo_get_func_count(const char* func_name) {
    if (!func_name) return -1;
    PGOFuncProfile* cur = g_pgo.funcs;
    while (cur != NULL) {
        if (strcmp(cur->name, func_name) == 0) {
            return cur->call_count;
        }
        cur = cur->next;
    }
    return -1; // Desconocida
}

int pgo_is_func_hot(const char* func_name) {
    if (!g_pgo.enabled_use) return 0;
    int64_t cnt = pgo_get_func_count(func_name);
    if (cnt < 0) return 0;
    int64_t hot_thresh = (g_pgo.max_call_count / 20 > 50) ? (g_pgo.max_call_count / 20) : 50;
    return (cnt >= hot_thresh);
}

int pgo_is_func_cold(const char* func_name) {
    if (!g_pgo.enabled_use) return 0;
    int64_t cnt = pgo_get_func_count(func_name);
    if (cnt < 0) return 0;
    return (cnt == 0);
}

int pgo_get_loaded_func_count(void) {
    return g_pgo.total_funcs_loaded;
}

int pgo_get_hot_func_count(void) {
    return g_pgo.hot_funcs_count;
}

int pgo_get_cold_func_count(void) {
    return g_pgo.cold_funcs_count;
}

