#ifndef ITSUKI_PGO_H
#define ITSUKI_PGO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PGOFuncProfile {
    char name[128];
    int64_t call_count;
    struct PGOFuncProfile* next;
} PGOFuncProfile;

typedef struct {
    int enabled_generate;
    int enabled_use;
    char profile_path[512];
    PGOFuncProfile* funcs;
    int total_funcs_loaded;
    int hot_funcs_count;
    int cold_funcs_count;
    int64_t max_call_count;
} PGOContext;

void pgo_init(void);
void pgo_set_generate(int enabled, const char* path);
void pgo_set_use(int enabled, const char* path);
int pgo_is_generate_enabled(void);
int pgo_is_use_enabled(void);
const char* pgo_get_profile_path(void);

int pgo_load_profile(const char* filepath);
int64_t pgo_get_func_count(const char* func_name);
int pgo_is_func_hot(const char* func_name);
int pgo_is_func_cold(const char* func_name);

int pgo_get_loaded_func_count(void);
int pgo_get_hot_func_count(void);
int pgo_get_cold_func_count(void);

#ifdef __cplusplus
}
#endif

#endif // ITSUKI_PGO_H

