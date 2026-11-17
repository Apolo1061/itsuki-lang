#include "arch_config.h"
#include "diagnostics.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0501
#endif
#include <windows.h>
#include <io.h>
#define popen _popen
#define pclose _pclose

#ifndef PROCESSOR_ARCHITECTURE_AMD64
#define PROCESSOR_ARCHITECTURE_AMD64 9
#endif
#ifndef PROCESSOR_ARCHITECTURE_ARM64
#define PROCESSOR_ARCHITECTURE_ARM64 12
#endif
#ifndef PROCESSOR_ARCHITECTURE_INTEL
#define PROCESSOR_ARCHITECTURE_INTEL 0
#endif
#else
#include <unistd.h>
#include <sys/utsname.h>
#endif

static ArchConfig active_config;
static int is_initialized = 0;

static void trim_whitespace(char* s) {
    if (!s) return;
    char* start = s;
    while (*start && isspace((unsigned char)*start)) start++;
    if (start != s) memmove(s, start, strlen(start) + 1);
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
}

static int file_exists(const char* path) {
    if (!path || path[0] == '\0') return 0;
    FILE* f = fopen(path, "rb");
    if (f) {
        fclose(f);
        return 1;
    }
    return 0;
}

static void get_default_config_path(char* out, size_t max_len) {
#ifdef _WIN32
    const char* user = getenv("USERPROFILE");
    if (!user) user = getenv("APPDATA");
    if (!user) user = ".";
    snprintf(out, max_len, "%s\\.itsuki\\arch.conf", user);
#else
    const char* home = getenv("HOME");
    if (!home) home = "/tmp";
    snprintf(out, max_len, "%s/.itsuki/arch.conf", home);
#endif
}

static int parse_config_file(const char* filepath, ArchConfig* cfg) {
    FILE* f = fopen(filepath, "r");
    if (!f) return 0;

    char line[512];
    while (fgets(line, sizeof(line), f)) {
        trim_whitespace(line);
        if (line[0] == '#' || line[0] == ';' || line[0] == '\0') continue;

        char* eq = strchr(line, '=');
        if (!eq) continue;

        *eq = '\0';
        char* key = line;
        char* val = eq + 1;
        trim_whitespace(key);
        trim_whitespace(val);

        if (strcmp(key, "os_name") == 0) {
            strncpy(cfg->os_name, val, sizeof(cfg->os_name) - 1);
            cfg->os_name[sizeof(cfg->os_name) - 1] = '\0';
        } else if (strcmp(key, "os_bits") == 0) {
            cfg->os_bits = atoi(val);
        } else if (strcmp(key, "host_arch") == 0) {
            strncpy(cfg->host_arch, val, sizeof(cfg->host_arch) - 1);
            cfg->host_arch[sizeof(cfg->host_arch) - 1] = '\0';
        } else if (strcmp(key, "gcc_path") == 0) {
            strncpy(cfg->gcc_path, val, sizeof(cfg->gcc_path) - 1);
            cfg->gcc_path[sizeof(cfg->gcc_path) - 1] = '\0';
        } else if (strcmp(key, "gcc_arch") == 0) {
            strncpy(cfg->gcc_arch, val, sizeof(cfg->gcc_arch) - 1);
            cfg->gcc_arch[sizeof(cfg->gcc_arch) - 1] = '\0';
        } else if (strcmp(key, "gcc_bits") == 0) {
            cfg->gcc_bits = atoi(val);
        } else if (strcmp(key, "multilib_supported") == 0) {
            cfg->multilib_supported = atoi(val);
        } else if (strcmp(key, "gcc_flags") == 0) {
            strncpy(cfg->gcc_flags, val, sizeof(cfg->gcc_flags) - 1);
            cfg->gcc_flags[sizeof(cfg->gcc_flags) - 1] = '\0';
        } else if (strcmp(key, "target_bits") == 0) {
            cfg->target_bits = atoi(val);
        } else if (strcmp(key, "clang_path") == 0) {
            strncpy(cfg->clang_path, val, sizeof(cfg->clang_path) - 1);
            cfg->clang_path[sizeof(cfg->clang_path) - 1] = '\0';
        } else if (strcmp(key, "llvm_version") == 0) {
            strncpy(cfg->llvm_version, val, sizeof(cfg->llvm_version) - 1);
            cfg->llvm_version[sizeof(cfg->llvm_version) - 1] = '\0';
        } else if (strcmp(key, "llvm_available") == 0) {
            cfg->llvm_available = atoi(val);
        }
    }

    fclose(f);
    if (cfg->target_bits != 32 && cfg->target_bits != 64) {
        cfg->target_bits = (cfg->os_bits == 64) ? 64 : 32;
    }
    cfg->is_loaded_from_file = 1;
    strncpy(cfg->config_file_path, filepath, sizeof(cfg->config_file_path) - 1);
    cfg->config_file_path[sizeof(cfg->config_file_path) - 1] = '\0';
    return 1;
}

static int check_gcc_multilib(const char* gcc_path, int gcc_bits) {
    if (gcc_bits == 32) return 1;
    char cmd[512];
#ifdef _WIN32
    snprintf(cmd, sizeof(cmd), "%s -print-multi-lib 2>nul", (gcc_path && gcc_path[0]) ? gcc_path : "gcc");
#else
    snprintf(cmd, sizeof(cmd), "%s -print-multi-lib 2>/dev/null", (gcc_path && gcc_path[0]) ? gcc_path : "gcc");
#endif
    FILE* ml = popen(cmd, "r");
    if (!ml) return 0;
    char line[256];
    int supported = 0;
    while (fgets(line, sizeof(line), ml)) {
        if (strstr(line, "32") != NULL || strstr(line, "m32") != NULL) {
            supported = 1;
            break;
        }
    }
    pclose(ml);
    return supported;
}

int arch_find_standalone_32bit_gcc(char* out_path, size_t max_len) {
#ifdef _WIN32
    const char* candidates[] = {"mingw32-gcc", "i686-w64-mingw32-gcc", "C:\\MinGW\\bin\\gcc.exe", NULL};
    for (int i = 0; candidates[i]; i++) {
        char cmd[256];
        snprintf(cmd, sizeof(cmd), "%s --version >nul 2>&1", candidates[i]);
        if (system(cmd) == 0) {
            if (out_path && max_len > 0) {
                strncpy(out_path, candidates[i], max_len - 1);
                out_path[max_len - 1] = '\0';
            }
            return 1;
        }
    }
#else
    const char* candidates[] = {"i686-linux-gnu-gcc", "gcc-32", NULL};
    for (int i = 0; candidates[i]; i++) {
        char cmd[256];
        snprintf(cmd, sizeof(cmd), "%s --version >/dev/null 2>&1", candidates[i]);
        if (system(cmd) == 0) {
            if (out_path && max_len > 0) {
                strncpy(out_path, candidates[i], max_len - 1);
                out_path[max_len - 1] = '\0';
            }
            return 1;
        }
    }
#endif
    return 0;
}

int arch_detect_llvm(char* out_clang_path, size_t max_len, char* out_version, size_t v_len) {
    if (out_clang_path && max_len > 0) out_clang_path[0] = '\0';
    if (out_version && v_len > 0) out_version[0] = '\0';

    const char* candidates[] = {
        "clang",
#ifdef _WIN32
        "C:\\Program Files\\LLVM\\bin\\clang.exe",
        "C:\\LLVM\\bin\\clang.exe",
        "clang.exe",
#else
        "/usr/bin/clang",
        "/usr/local/bin/clang",
#endif
        NULL
    };

    for (int i = 0; candidates[i]; i++) {
        char cmd[512];
#ifdef _WIN32
        snprintf(cmd, sizeof(cmd), "\"%s\" --version 2>nul", candidates[i]);
#else
        snprintf(cmd, sizeof(cmd), "\"%s\" --version 2>/dev/null", candidates[i]);
#endif
        FILE* p = popen(cmd, "r");
        if (p) {
            char line[256] = {0};
            if (fgets(line, sizeof(line), p)) {
                trim_whitespace(line);
                if (strstr(line, "clang version") != NULL || strstr(line, "LLVM version") != NULL) {
                    if (out_clang_path && max_len > 0) {
                        strncpy(out_clang_path, candidates[i], max_len - 1);
                        out_clang_path[max_len - 1] = '\0';
                    }
                    if (out_version && v_len > 0) {
                        strncpy(out_version, line, v_len - 1);
                        out_version[v_len - 1] = '\0';
                    }
                    pclose(p);
                    return 1;
                }
            }
            pclose(p);
        }
    }
    return 0;
}

int arch_has_llvm(void) {
    const ArchConfig* cfg = arch_get_current();
    return cfg ? cfg->llvm_available : 0;
}

const char* arch_get_clang_path(void) {
    const ArchConfig* cfg = arch_get_current();
    if (cfg && cfg->llvm_available && cfg->clang_path[0]) {
        return cfg->clang_path;
    }
    return "clang";
}

static void detect_system_arch(ArchConfig* cfg) {
    memset(cfg, 0, sizeof(ArchConfig));

#ifdef _WIN32
    strcpy(cfg->os_name, "windows");
    SYSTEM_INFO si;
    memset(&si, 0, sizeof(si));
    typedef void (WINAPI *PGNSI)(LPSYSTEM_INFO);
    PGNSI pGNSI = (PGNSI)(void*)GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetNativeSystemInfo");
    if (pGNSI) {
        pGNSI(&si);
    } else {
        GetSystemInfo(&si);
    }

    if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64) {
        cfg->os_bits = 64;
        strcpy(cfg->host_arch, "x86_64");
    } else if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64) {
        cfg->os_bits = 64;
        strcpy(cfg->host_arch, "arm64");
    } else {
        cfg->os_bits = 32;
        strcpy(cfg->host_arch, "x86");
    }
#else
    strcpy(cfg->os_name, "linux");
    struct utsname u;
    if (uname(&u) == 0) {
        strncpy(cfg->host_arch, u.machine, sizeof(cfg->host_arch) - 1);
        if (strstr(u.machine, "64") != NULL) {
            cfg->os_bits = 64;
        } else {
            cfg->os_bits = 32;
        }
    } else {
        strcpy(cfg->host_arch, "unknown");
        cfg->os_bits = 64;
    }
#endif
    cfg->target_bits = (cfg->os_bits == 64) ? 64 : 32;

    // Detectar si LLVM / Clang esta disponible
    cfg->llvm_available = arch_detect_llvm(cfg->clang_path, sizeof(cfg->clang_path),
                                           cfg->llvm_version, sizeof(cfg->llvm_version));
}

void arch_init(void) {
    if (is_initialized) return;

    // 1. Probar ruta estandar en ~/.itsuki/arch.conf
    char std_path[512];
    get_default_config_path(std_path, sizeof(std_path));
    if (file_exists(std_path)) {
        if (parse_config_file(std_path, &active_config)) {
            if (active_config.gcc_bits == 64) active_config.multilib_supported = check_gcc_multilib(active_config.gcc_path, active_config.gcc_bits);
            if (!active_config.llvm_available) active_config.llvm_available = arch_detect_llvm(active_config.clang_path, sizeof(active_config.clang_path), active_config.llvm_version, sizeof(active_config.llvm_version));
            is_initialized = 1;
            return;
        }
    }

    // 2. Probar arch.conf junto al binario
    char local_path[512] = "arch.conf";
    if (file_exists(local_path)) {
        if (parse_config_file(local_path, &active_config)) {
            if (active_config.gcc_bits == 64) active_config.multilib_supported = check_gcc_multilib(active_config.gcc_path, active_config.gcc_bits);
            if (!active_config.llvm_available) active_config.llvm_available = arch_detect_llvm(active_config.clang_path, sizeof(active_config.clang_path), active_config.llvm_version, sizeof(active_config.llvm_version));
            is_initialized = 1;
            return;
        }
    }

#ifndef _WIN32
    // 3. Probar instalacion global en Linux (/usr/local/share/itsuki/arch.conf)
    const char* sys_path = "/usr/local/share/itsuki/arch.conf";
    if (file_exists(sys_path)) {
        if (parse_config_file(sys_path, &active_config)) {
            if (!active_config.llvm_available) active_config.llvm_available = arch_detect_llvm(active_config.clang_path, sizeof(active_config.clang_path), active_config.llvm_version, sizeof(active_config.llvm_version));
            is_initialized = 1;
            return;
        }
    }
#endif

    // 4. Si no hay archivo de configuracion previo, autodetectar en tiempo real
    detect_system_arch(&active_config);
    is_initialized = 1;
}

const ArchConfig* arch_get_current(void) {
    if (!is_initialized) {
        arch_init();
    }
    return &active_config;
}

void arch_set_target_bits(int bits) {
    if (!is_initialized) arch_init();
    if (bits == 32 || bits == 64) {
        active_config.target_bits = bits;
    }
}

int arch_get_target_bits(void) {
    if (!is_initialized) arch_init();
    return active_config.target_bits > 0 ? active_config.target_bits : ((active_config.os_bits == 64) ? 64 : 32);
}

void arch_print_diagnostics(void) {
    const ArchConfig* cfg = arch_get_current();
    printf("===========================================================\n");
    printf("         ITSUKI - DIAGNOSTICO DE ARQUITECTURA              \n");
    printf("===========================================================\n");
    printf("  Sistema Operativo   : %s (%d bits)\n", cfg->os_name, cfg->os_bits);
    printf("  Arquitectura Host   : %s\n", cfg->host_arch);
    printf("  Backend Exclusivo   : LLVM / Clang (%s)%s\n", cfg->llvm_available ? cfg->clang_path : "No detectado",
           cfg->llvm_available ? " [Activo]" : "");
    if (cfg->llvm_available && cfg->llvm_version[0]) {
        printf("  LLVM Version        : %s\n", cfg->llvm_version);
    }
    printf("  Arquitectura Target : %s (%d bits)\n", cfg->target_bits == 64 ? "x86_64" : "x86", cfg->target_bits == 64 ? 64 : 32);
    printf("  Origen Configuracion: %s\n", cfg->is_loaded_from_file ? cfg->config_file_path : "Autodetectado en tiempo real");
    printf("  Salida de Ejecutable: Binario nativo %s (%d bits)\n", cfg->target_bits == 64 ? "x86_64" : "x86", cfg->target_bits == 64 ? 64 : 32);
    printf("===========================================================\n");
    if (cfg->target_bits == 64) {
        printf("  [INFO] Modo nativo x86_64 (64 bits) con LLVM Clang.\n");
        printf("         Compilacion y enlace directo con LLVM.\n");
    } else if (cfg->os_bits == 64) {
        printf("  [INFO] Modo nativo x86_32 (32 bits) con LLVM Clang.\n");
        printf("         Compilacion cruzada multilib nativa via LLVM.\n");
    }
    printf("===========================================================\n\n");
}

void arch_print_linker_troubleshooting(void) {
    const ArchConfig* cfg = arch_get_current();
    printf("-----------------------------------------------------------\n");
    printf(" %s %s Ayuda - Diagnostico de Enlace LLVM %s\n", diag_bracket_l(), itsuki_name(), diag_bracket_r());
    printf(" Arquitectura de tu maquina: %s (%d bits)\n", cfg->host_arch, cfg->os_bits);
    printf(" Estado de LLVM / Clang    : %s\n", cfg->llvm_available ? "Detectado" : "No encontrado en PATH");
    printf("-----------------------------------------------------------\n");

#ifdef _WIN32
    printf(" Solucion recomendada en Windows:\n");
    printf("  Instala LLVM / Clang ejecutando en PowerShell:\n");
    printf("     winget install LLVM.LLVM\n");
    printf("  O descargalo desde: https://github.com/llvm/llvm-project/releases\n");
#else
    printf(" Solucion recomendada en Linux:\n");
    printf("  Instala LLVM / Clang ejecutando el comando correspondiente:\n\n");
    printf("   Ubuntu / Debian / Linux Mint:\n");
    printf("     sudo apt update && sudo apt install clang lld\n\n");
    printf("   Fedora / RHEL / CentOS:\n");
    printf("     sudo dnf install clang lld\n\n");
    printf("   Arch Linux / Manjaro:\n");
    printf("     sudo pacman -S clang lld\n\n");
    printf("   openSUSE:\n");
    printf("     sudo zypper install clang lld\n");
#endif
    printf("-----------------------------------------------------------\n");
}

int arch_save_config(const char* filepath, const ArchConfig* cfg) {
    if (!filepath || !cfg) return 0;
    FILE* f = fopen(filepath, "w");
    if (!f) return 0;

    fprintf(f, "# ===========================================================\n");
    fprintf(f, "#      ITSUKI PROGRAMMING LANGUAGE - ARCH CONFIG            \n");
    fprintf(f, "#   Generado durante la instalacion / configuracion del PC  \n");
    fprintf(f, "# ===========================================================\n\n");
    fprintf(f, "os_name=%s\n", cfg->os_name);
    fprintf(f, "os_bits=%d\n", cfg->os_bits);
    fprintf(f, "host_arch=%s\n", cfg->host_arch);
    fprintf(f, "gcc_path=%s\n", cfg->gcc_path);
    fprintf(f, "gcc_arch=%s\n", cfg->gcc_arch);
    fprintf(f, "gcc_bits=%d\n", cfg->gcc_bits);
    fprintf(f, "multilib_supported=%d\n", cfg->multilib_supported);
    fprintf(f, "gcc_flags=%s\n", cfg->gcc_flags);
    fprintf(f, "clang_path=%s\n", cfg->clang_path);
    fprintf(f, "llvm_version=%s\n", cfg->llvm_version);
    fprintf(f, "llvm_available=%d\n", cfg->llvm_available);

    fclose(f);
    return 1;
}
