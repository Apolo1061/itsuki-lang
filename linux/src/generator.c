#ifndef __USE_MINGW_ANSI_STDIO
#define __USE_MINGW_ANSI_STDIO 1
#endif
#include "generator.h"
#include "parser.h"
#include "diagnostics.h"
#include "pgo.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

#define MAX_PGO_TRACKED_FUNCS 1024
static char pgo_tracked_func_names[MAX_PGO_TRACKED_FUNCS][128];
static int pgo_tracked_func_count = 0;

static void pgo_track_func(const char* name) {
    if (!name) return;
    for (int i = 0; i < pgo_tracked_func_count; i++) {
        if (strcmp(pgo_tracked_func_names[i], name) == 0) return;
    }
    if (pgo_tracked_func_count < MAX_PGO_TRACKED_FUNCS) {
        strncpy(pgo_tracked_func_names[pgo_tracked_func_count], name, 127);
        pgo_tracked_func_names[pgo_tracked_func_count][127] = '\0';
        pgo_tracked_func_count++;
    }
}

static const char* generator_current_filename = NULL;
static const char* generator_current_source = NULL;

void generator_set_context(const char* filename, const char* source_code) {
    generator_current_filename = filename;
    generator_current_source = source_code;
}

typedef struct DeclaredFunc DeclaredFunc;
static DeclaredFunc* find_declared_func(const char* target_func);

static int target_bits = 32;
static int peephole_opts_count = 0;
static int emit_debug_info = 0;

void generator_set_debug_info(int enabled) {
    emit_debug_info = enabled;
}

int generator_get_debug_info(void) {
    return emit_debug_info;
}

void generator_set_target_bits(int bits) {
    target_bits = (bits == 64) ? 64 : 32;
}

int generator_get_target_bits(void) {
    return target_bits;
}

int generator_get_peephole_optimizations_count(void) {
    return peephole_opts_count;
}

typedef struct {
    char* value;
    int id;
} StringLiteral;

typedef struct FloatLiteral {
    double value;
    int id;
    int is_double; // 1 = double (8 bytes), 0 = float (4 bytes)
} FloatLiteral;

#define MAX_FLOAT_LITERALS 1024
static FloatLiteral float_table[MAX_FLOAT_LITERALS];
static int float_count = 0;

static int get_or_add_float_literal(double val, int is_double) {
    for (int i = 0; i < float_count; i++) {
        if (float_table[i].is_double == is_double && float_table[i].value == val) {
            return float_table[i].id;
        }
    }
    if (float_count < MAX_FLOAT_LITERALS) {
        int id = float_count;
        float_table[id].value = val;
        float_table[id].id = id;
        float_table[id].is_double = is_double;
        float_count++;
        return id;
    }
    return 0;
}

typedef struct Symbol {
    char* name;
    int stack_offset;
    int is_param;
    char* type_name;
    int is_string;
    int is_array;
    int array_size;
    int is_const;
    int is_static;
    int is_float;
    int is_double;
    int is_64bit;
    int is_unsigned;
    char* asm_name;
    int is_used;
    int line;
    int col;
    int is_stack_promoted;          // 1 si la asignación fue promovida al stack frame
    int stack_promoted_buf_offset;  // Offset en la pila del búfer promovido
    int assigned_reg;               // Registro asignado (1=%r12, 2=%r13, 3=%r14, 4=%r15, 5=%rbx)
    char* concrete_type;            // Tipo concreto rastreado para devirtualización estática
    struct Symbol* next;
} Symbol;

typedef enum {
    REG_NONE = 0,
    REG_R12 = 1,
    REG_R13 = 2,
    REG_R14 = 3,
    REG_R15 = 4,
    REG_RBX = 5
} CalleeSavedReg;

static const char* callee_reg_names_64[] = { "", "%r12", "%r13", "%r14", "%r15", "%rbx" };
static const char* callee_reg_names_32[] = { "", "%r12d", "%r13d", "%r14d", "%r15d", "%ebx" };
static const char* callee_reg_names_x86_32[] = { "", "%ebx", "%esi", "%edi", "", "" };
static int current_func_used_callee_regs[6] = {0};

static const char* get_symbol_reg_name(int assigned_reg, int is_64bit) {
    if (assigned_reg <= 0) return "";
    if (target_bits == 64) {
        if (is_64bit) return callee_reg_names_64[assigned_reg];
        return callee_reg_names_32[assigned_reg];
    } else {
        if (assigned_reg >= 1 && assigned_reg <= 3) return callee_reg_names_x86_32[assigned_reg];
        return "";
    }
}

typedef struct StaticLocalVar {
    char* asm_name;
    int int_val;
    char* string_val;
    int is_string;
    int is_array;
    int array_size;
    int element_size;
    int is_float;
    int is_double;
    int is_64bit;
    int is_unsigned;
    double double_val;
    struct StaticLocalVar* next;
} StaticLocalVar;

static StaticLocalVar* declared_static_locals = NULL;
static int static_local_counter = 0;

typedef struct GlobalVar {
    char* name;
    char* namespace_prefix;
    char* full_name;
    char* asm_name;
    char* type_name;
    int is_const;
    int is_extern;
    int is_static;
    int is_string;
    int is_array;
    int array_size;
    int int_val;
    char* string_val;
    int is_float;
    int is_double;
    int is_64bit;
    int is_unsigned;
    double double_val;
    ASTNode* init_node;
    struct GlobalVar* next;
} GlobalVar;

static GlobalVar* declared_globals = NULL;
static GlobalVar* find_global_var(const char* name);

typedef struct UsingNS {
    char* name;
    struct UsingNS* next;
} UsingNS;

typedef struct NamespaceAlias {
    char* alias;
    char* target;
    struct NamespaceAlias* next;
} NamespaceAlias;

typedef struct UsingSymbol {
    char* symbol_name;
    char* namespace_name;
    char* full_scoped_name;
    struct UsingSymbol* next;
} UsingSymbol;

static UsingNS* active_usings = NULL;
static NamespaceAlias* active_namespace_aliases = NULL;
static UsingSymbol* active_using_symbols = NULL;

static void register_namespace_alias(const char* alias, const char* target) {
    if (!alias || !target) return;
    NamespaceAlias* curr = active_namespace_aliases;
    while (curr != NULL) {
        if (strcmp(curr->alias, alias) == 0) {
            free(curr->target);
            curr->target = strdup(target);
            return;
        }
        curr = curr->next;
    }
    NamespaceAlias* na = malloc(sizeof(NamespaceAlias));
    na->alias = strdup(alias);
    na->target = strdup(target);
    na->next = active_namespace_aliases;
    active_namespace_aliases = na;
}

static const char* resolve_namespace_alias(const char* name) {
    if (!name) return NULL;
    NamespaceAlias* curr = active_namespace_aliases;
    while (curr != NULL) {
        if (strcmp(curr->alias, name) == 0) {
            return resolve_namespace_alias(curr->target);
        }
        curr = curr->next;
    }
    return name;
}

static char* resolve_scoped_namespace_aliases(const char* scoped_name) {
    if (!scoped_name) return NULL;
    const char* colons = strstr(scoped_name, "::");
    if (!colons) {
        const char* res = resolve_namespace_alias(scoped_name);
        return strdup(res ? res : scoped_name);
    }
    int prefix_len = colons - scoped_name;
    char prefix[256];
    if (prefix_len >= 250) prefix_len = 250;
    strncpy(prefix, scoped_name, prefix_len);
    prefix[prefix_len] = '\0';
    
    const char* resolved_prefix = resolve_namespace_alias(prefix);
    const char* rest = colons + 2;
    
    char* buf = malloc(strlen(resolved_prefix) + 2 + strlen(rest) + 1);
    sprintf(buf, "%s::%s", resolved_prefix, rest);
    return buf;
}

static void register_using_namespace(const char* ns) {
    if (!ns) return;
    const char* real_ns = resolve_namespace_alias(ns);
    UsingNS* curr = active_usings;
    while (curr != NULL) {
        if (strcmp(curr->name, real_ns) == 0) return;
        curr = curr->next;
    }
    UsingNS* uns = malloc(sizeof(UsingNS));
    uns->name = strdup(real_ns);
    uns->next = active_usings;
    active_usings = uns;
}

static void register_using_symbol(const char* scoped_target) {
    if (!scoped_target) return;
    char* resolved = resolve_scoped_namespace_aliases(scoped_target);
    const char* last_colon = NULL;
    const char* p = resolved;
    while ((p = strstr(p, "::")) != NULL) {
        last_colon = p;
        p += 2;
    }
    if (!last_colon) {
        register_using_namespace(resolved);
        free(resolved);
        return;
    }
    int ns_len = last_colon - resolved;
    char ns_buf[256];
    if (ns_len >= 250) ns_len = 250;
    strncpy(ns_buf, resolved, ns_len);
    ns_buf[ns_len] = '\0';
    const char* sym = last_colon + 2;
    
    UsingSymbol* curr = active_using_symbols;
    while (curr != NULL) {
        if (strcmp(curr->symbol_name, sym) == 0 && strcmp(curr->namespace_name, ns_buf) == 0) {
            free(resolved);
            return;
        }
        curr = curr->next;
    }
    
    UsingSymbol* us = malloc(sizeof(UsingSymbol));
    us->symbol_name = strdup(sym);
    us->namespace_name = strdup(ns_buf);
    us->full_scoped_name = strdup(resolved);
    us->next = active_using_symbols;
    active_using_symbols = us;
    
    free(resolved);
}

static UsingSymbol* find_using_symbol(const char* name) {
    if (!name) return NULL;
    UsingSymbol* curr = active_using_symbols;
    while (curr != NULL) {
        if (strcmp(curr->symbol_name, name) == 0) {
            return curr;
        }
        curr = curr->next;
    }
    return NULL;
}

typedef struct DeclaredFunc {
    char* name;
    char* namespace_prefix;
    int is_inline;
    ASTNode* node;
    struct DeclaredFunc* next;
} DeclaredFunc;

static int current_inline_exit_label = 0;
static int inlining_depth = 0;

static int generator_opt_level = 0;

void generator_set_opt_level(int level) {
    generator_opt_level = level;
}

int generator_get_opt_level(void) {
    return generator_opt_level;
}

static char inline_c_file_path[512] = {0};
static int inline_c_count = 0;
static char* inline_c_buffer = NULL;
static size_t inline_c_cap = 0;
static size_t inline_c_len = 0;

const char* generator_get_inline_c_file(void) {
    if (inline_c_count > 0) return inline_c_file_path;
    return NULL;
}

static void append_inline_c_raw(const char* text) {
    if (!text) return;
    size_t tlen = strlen(text);
    if (inline_c_len + tlen + 2 >= inline_c_cap) {
        inline_c_cap = (inline_c_len + tlen + 2048) * 2;
        inline_c_buffer = realloc(inline_c_buffer, inline_c_cap);
    }
    strcpy(inline_c_buffer + inline_c_len, text);
    inline_c_len += tlen;
}

static void emit_inline_asm(const char* asm_str, FILE* out) {
    if (!asm_str) return;
    const char* p = asm_str;
    while (*p) {
        char line_buf[512];
        int li = 0;
        while (*p && *p != '\n' && li < 510) {
            line_buf[li++] = *p++;
        }
        if (*p == '\n') p++;
        line_buf[li] = '\0';
        char* trimmed = line_buf;
        while (*trimmed == ' ' || *trimmed == '\t') trimmed++;
        if (*trimmed == '\0') continue;
        if (strchr(trimmed, ':') != NULL && strchr(trimmed, ' ') == NULL) {
            fprintf(out, "%s\n", trimmed);
        } else {
            fprintf(out, "    %s\n", trimmed);
        }
    }
}

static void peephole_optimize_file(const char* filepath) {
    FILE* in = fopen(filepath, "r");
    if (!in) return;
    
    char** lines = NULL;
    int line_count = 0;
    int line_cap = 512;
    lines = malloc(line_cap * sizeof(char*));
    if (!lines) { fclose(in); return; }
    
    char buf[2048];
    while (fgets(buf, sizeof(buf), in)) {
        size_t l = strlen(buf);
        while (l > 0 && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) {
            buf[--l] = '\0';
        }
        if (line_count >= line_cap) {
            line_cap *= 2;
            lines = realloc(lines, line_cap * sizeof(char*));
        }
        lines[line_count++] = strdup(buf);
    }
    fclose(in);
    
    int changed = 1;
    int max_passes = 12;
    while (changed && max_passes-- > 0) {
        changed = 0;
        for (int i = 0; i < line_count; i++) {
            if (lines[i] == NULL) continue;
            
            char* t1 = lines[i];
            while (*t1 == ' ' || *t1 == '\t') t1++;
            if (*t1 == '\0') continue;
            
            // 1. Instrucciones identidad que no hacen nada (32-bit, 64-bit y SSE2)
            if (strcmp(t1, "movl %eax, %eax") == 0 ||
                strcmp(t1, "movl %ebx, %ebx") == 0 ||
                strcmp(t1, "movl %ecx, %ecx") == 0 ||
                strcmp(t1, "movl %edx, %edx") == 0 ||
                strcmp(t1, "movl %esi, %esi") == 0 ||
                strcmp(t1, "movl %edi, %edi") == 0 ||
                strcmp(t1, "movq %rax, %rax") == 0 ||
                strcmp(t1, "movq %rbx, %rbx") == 0 ||
                strcmp(t1, "movq %rcx, %rcx") == 0 ||
                strcmp(t1, "movq %rdx, %rdx") == 0 ||
                strcmp(t1, "movq %rsi, %rsi") == 0 ||
                strcmp(t1, "movq %rdi, %rdi") == 0 ||
                strcmp(t1, "movss %xmm0, %xmm0") == 0 ||
                strcmp(t1, "movss %xmm1, %xmm1") == 0 ||
                strcmp(t1, "movsd %xmm0, %xmm0") == 0 ||
                strcmp(t1, "movsd %xmm1, %xmm1") == 0 ||
                strcmp(t1, "addl $0, %eax") == 0 ||
                strcmp(t1, "addl $0, %ebx") == 0 ||
                strcmp(t1, "addl $0, %ecx") == 0 ||
                strcmp(t1, "addl $0, %edx") == 0 ||
                strcmp(t1, "addl $0, %esp") == 0 ||
                strcmp(t1, "subl $0, %eax") == 0 ||
                strcmp(t1, "subl $0, %ebx") == 0 ||
                strcmp(t1, "subl $0, %ecx") == 0 ||
                strcmp(t1, "subl $0, %edx") == 0 ||
                strcmp(t1, "subl $0, %esp") == 0 ||
                strcmp(t1, "addq $0, %rax") == 0 ||
                strcmp(t1, "addq $0, %rsp") == 0 ||
                strcmp(t1, "subq $0, %rax") == 0 ||
                strcmp(t1, "subq $0, %rsp") == 0) {
                free(lines[i]);
                lines[i] = NULL;
                changed = 1;
                peephole_opts_count++;
                continue;
            }
            
            // 2. Optimización de tamaño de instrucción: mov $0, %reg -> xor %reg, %reg
            if (strcmp(t1, "movl $0, %eax") == 0) {
                free(lines[i]); lines[i] = strdup("    xorl %eax, %eax");
                changed = 1; peephole_opts_count++; t1 = lines[i] + 4;
            } else if (strcmp(t1, "movl $0, %ebx") == 0) {
                free(lines[i]); lines[i] = strdup("    xorl %ebx, %ebx");
                changed = 1; peephole_opts_count++; t1 = lines[i] + 4;
            } else if (strcmp(t1, "movl $0, %ecx") == 0) {
                free(lines[i]); lines[i] = strdup("    xorl %ecx, %ecx");
                changed = 1; peephole_opts_count++; t1 = lines[i] + 4;
            } else if (strcmp(t1, "movl $0, %edx") == 0) {
                free(lines[i]); lines[i] = strdup("    xorl %edx, %edx");
                changed = 1; peephole_opts_count++; t1 = lines[i] + 4;
            } else if (strcmp(t1, "movl $0, %esi") == 0) {
                free(lines[i]); lines[i] = strdup("    xorl %esi, %esi");
                changed = 1; peephole_opts_count++; t1 = lines[i] + 4;
            } else if (strcmp(t1, "movl $0, %edi") == 0) {
                free(lines[i]); lines[i] = strdup("    xorl %edi, %edi");
                changed = 1; peephole_opts_count++; t1 = lines[i] + 4;
            } else if (strcmp(t1, "movq $0, %rax") == 0 || strcmp(t1, "xorq %rax, %rax") == 0) {
                free(lines[i]); lines[i] = strdup("    xorl %eax, %eax");
                changed = 1; peephole_opts_count++; t1 = lines[i] + 4;
            } else if (strcmp(t1, "movq $0, %rcx") == 0 || strcmp(t1, "xorq %rcx, %rcx") == 0) {
                free(lines[i]); lines[i] = strdup("    xorl %ecx, %ecx");
                changed = 1; peephole_opts_count++; t1 = lines[i] + 4;
            } else if (strcmp(t1, "movq $0, %rdx") == 0 || strcmp(t1, "xorq %rdx, %rdx") == 0) {
                free(lines[i]); lines[i] = strdup("    xorl %edx, %edx");
                changed = 1; peephole_opts_count++; t1 = lines[i] + 4;
            }
            
            // 3. Incrementos y decrementos: add $1 / sub $1 -> inc / dec
            if (strcmp(t1, "addl $1, %eax") == 0) { free(lines[i]); lines[i] = strdup("    incl %eax"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "subl $1, %eax") == 0) { free(lines[i]); lines[i] = strdup("    decl %eax"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "addl $1, %edx") == 0) { free(lines[i]); lines[i] = strdup("    incl %edx"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "subl $1, %edx") == 0) { free(lines[i]); lines[i] = strdup("    decl %edx"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "addl $1, %ecx") == 0) { free(lines[i]); lines[i] = strdup("    incl %ecx"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "subl $1, %ecx") == 0) { free(lines[i]); lines[i] = strdup("    decl %ecx"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "addl $1, %ebx") == 0) { free(lines[i]); lines[i] = strdup("    incl %ebx"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "subl $1, %ebx") == 0) { free(lines[i]); lines[i] = strdup("    decl %ebx"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "addq $1, %rax") == 0) { free(lines[i]); lines[i] = strdup("    incq %rax"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "subq $1, %rax") == 0) { free(lines[i]); lines[i] = strdup("    decq %rax"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            
            // 4. Comparación con cero: cmp $0, %reg -> test %reg, %reg
            if (strcmp(t1, "cmpl $0, %eax") == 0) { free(lines[i]); lines[i] = strdup("    testl %eax, %eax"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "cmpl $0, %edx") == 0) { free(lines[i]); lines[i] = strdup("    testl %edx, %edx"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "cmpl $0, %ecx") == 0) { free(lines[i]); lines[i] = strdup("    testl %ecx, %ecx"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "cmpl $0, %ebx") == 0) { free(lines[i]); lines[i] = strdup("    testl %ebx, %ebx"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "cmpq $0, %rax") == 0) { free(lines[i]); lines[i] = strdup("    testq %rax, %rax"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }

            // 4b. Multiplicaciones por potencias de 2 -> Desplazamientos binarios (Instruction Scheduling / Strength Reduction)
            if (strcmp(t1, "imull $2, %eax") == 0) { free(lines[i]); lines[i] = strdup("    addl %eax, %eax"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "imull $4, %eax") == 0) { free(lines[i]); lines[i] = strdup("    shll $2, %eax"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "imull $8, %eax") == 0) { free(lines[i]); lines[i] = strdup("    shll $3, %eax"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "imull $16, %eax") == 0) { free(lines[i]); lines[i] = strdup("    shll $4, %eax"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "imulq $2, %rax") == 0) { free(lines[i]); lines[i] = strdup("    addq %rax, %rax"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "imulq $4, %rax") == 0) { free(lines[i]); lines[i] = strdup("    shlq $2, %rax"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "imulq $8, %rax") == 0) { free(lines[i]); lines[i] = strdup("    shlq $3, %rax"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "imulq $16, %rax") == 0) { free(lines[i]); lines[i] = strdup("    shlq $4, %rax"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "imull $0, %eax") == 0) { free(lines[i]); lines[i] = strdup("    xorl %eax, %eax"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "imulq $0, %rax") == 0) { free(lines[i]); lines[i] = strdup("    xorq %rax, %rax"); changed = 1; peephole_opts_count++; t1 = lines[i] + 4; }
            else if (strcmp(t1, "imull $1, %eax") == 0 || strcmp(t1, "imulq $1, %rax") == 0) {
                free(lines[i]); lines[i] = NULL; changed = 1; peephole_opts_count++; continue;
            }

            // 5. Eliminar código inalcanzable tras ret o jmp incondicional
            if (strcmp(t1, "ret") == 0 || (strncmp(t1, "jmp .L", 6) == 0 && t1[strlen(t1) - 1] != ':')) {
                for (int k = i + 1; k < line_count; k++) {
                    if (lines[k] == NULL) continue;
                    char* tk = lines[k];
                    while (*tk == ' ' || *tk == '\t') tk++;
                    if (*tk == '\0') continue;
                    if (strchr(tk, ':') != NULL || *tk == '.') break;
                    free(lines[k]);
                    lines[k] = NULL;
                    changed = 1;
                    peephole_opts_count++;
                }
            }
            
            // Encontrar la siguiente instrucción no nula
            int next_idx = -1;
            for (int k = i + 1; k < line_count; k++) {
                if (lines[k] != NULL) {
                    char* tk = lines[k];
                    while (*tk == ' ' || *tk == '\t') tk++;
                    if (*tk != '\0') {
                        next_idx = k;
                        break;
                    }
                }
            }
            if (next_idx < 0) continue;
            
            char* t2 = lines[next_idx];
            while (*t2 == ' ' || *t2 == '\t') t2++;

            // 6. Fusión de ajustes a %esp / %rsp
            if (strncmp(t1, "addl $", 6) == 0 && strstr(t1, ", %esp") != NULL &&
                strncmp(t2, "addl $", 6) == 0 && strstr(t2, ", %esp") != NULL) {
                int v1 = atoi(t1 + 6);
                int v2 = atoi(t2 + 6);
                if (v1 > 0 && v2 > 0) {
                    char new_esp[64];
                    snprintf(new_esp, sizeof(new_esp), "    addl $%d, %%esp", v1 + v2);
                    free(lines[i]);
                    lines[i] = strdup(new_esp);
                    free(lines[next_idx]);
                    lines[next_idx] = NULL;
                    changed = 1;
                    peephole_opts_count++;
                    continue;
                }
            }
            if (strncmp(t1, "addq $", 6) == 0 && strstr(t1, ", %rsp") != NULL &&
                strncmp(t2, "addq $", 6) == 0 && strstr(t2, ", %rsp") != NULL) {
                int v1 = atoi(t1 + 6);
                int v2 = atoi(t2 + 6);
                if (v1 > 0 && v2 > 0) {
                    char new_rsp[64];
                    snprintf(new_rsp, sizeof(new_rsp), "    addq $%d, %%rsp", v1 + v2);
                    free(lines[i]);
                    lines[i] = strdup(new_rsp);
                    free(lines[next_idx]);
                    lines[next_idx] = NULL;
                    changed = 1;
                    peephole_opts_count++;
                    continue;
                }
            }

            // 7. push %reg seguido de pop %reg -> ninguno (32 y 64 bits)
            if ((strcmp(t1, "pushl %eax") == 0 && strcmp(t2, "popl %eax") == 0) ||
                (strcmp(t1, "pushl %ebx") == 0 && strcmp(t2, "popl %ebx") == 0) ||
                (strcmp(t1, "pushl %ecx") == 0 && strcmp(t2, "popl %ecx") == 0) ||
                (strcmp(t1, "pushl %edx") == 0 && strcmp(t2, "popl %edx") == 0) ||
                (strcmp(t1, "pushl %esi") == 0 && strcmp(t2, "popl %esi") == 0) ||
                (strcmp(t1, "pushl %edi") == 0 && strcmp(t2, "popl %edi") == 0) ||
                (strcmp(t1, "pushq %rax") == 0 && strcmp(t2, "popq %rax") == 0) ||
                (strcmp(t1, "pushq %rbx") == 0 && strcmp(t2, "popq %rbx") == 0) ||
                (strcmp(t1, "pushq %rcx") == 0 && strcmp(t2, "popq %rcx") == 0) ||
                (strcmp(t1, "pushq %rdx") == 0 && strcmp(t2, "popq %rdx") == 0) ||
                (strcmp(t1, "pushq %rsi") == 0 && strcmp(t2, "popq %rsi") == 0) ||
                (strcmp(t1, "pushq %rdi") == 0 && strcmp(t2, "popq %rdi") == 0)) {
                free(lines[i]);
                lines[i] = NULL;
                free(lines[next_idx]);
                lines[next_idx] = NULL;
                changed = 1;
                peephole_opts_count++;
                continue;
            }

            // 8. test redundante tras xor
            if ((strcmp(t1, "xorl %eax, %eax") == 0 && strcmp(t2, "testl %eax, %eax") == 0) ||
                (strcmp(t1, "xorl %edx, %edx") == 0 && strcmp(t2, "testl %edx, %edx") == 0) ||
                (strcmp(t1, "xorl %ecx, %ecx") == 0 && strcmp(t2, "testl %ecx, %ecx") == 0) ||
                (strcmp(t1, "xorl %ebx, %ebx") == 0 && strcmp(t2, "testl %ebx, %ebx") == 0) ||
                (strcmp(t1, "xorq %rax, %rax") == 0 && strcmp(t2, "testq %rax, %rax") == 0)) {
                free(lines[next_idx]);
                lines[next_idx] = NULL;
                changed = 1;
                peephole_opts_count++;
                continue;
            }
            
            // 9. Store seguido de Load redundante a la misma ubicación
            if ((strncmp(t1, "movl %eax, ", 11) == 0 && strncmp(t2, "movl ", 5) == 0) ||
                (strncmp(t1, "movq %rax, ", 11) == 0 && strncmp(t2, "movq ", 5) == 0)) {
                int is_q = (t1[3] == 'q');
                const char* loc1 = t1 + 11;
                const char* rest2 = t2 + 5;
                const char* comma2 = strstr(rest2, is_q ? ", %rax" : ", %eax");
                if (comma2 != NULL && comma2[6] == '\0') {
                    size_t loc2_len = (size_t)(comma2 - rest2);
                    if (strlen(loc1) == loc2_len && strncmp(loc1, rest2, loc2_len) == 0) {
                        free(lines[next_idx]);
                        lines[next_idx] = NULL;
                        changed = 1;
                        peephole_opts_count++;
                        continue;
                    }
                }
            }

            // 10. Movimientos de rebote (ping-pong)
            if ((strcmp(t1, "movl %eax, %edx") == 0 && strcmp(t2, "movl %edx, %eax") == 0) ||
                (strcmp(t1, "movl %eax, %ecx") == 0 && strcmp(t2, "movl %ecx, %eax") == 0) ||
                (strcmp(t1, "movl %eax, %ebx") == 0 && strcmp(t2, "movl %ebx, %eax") == 0) ||
                (strcmp(t1, "movq %rax, %rdx") == 0 && strcmp(t2, "movq %rdx, %rax") == 0) ||
                (strcmp(t1, "movq %rax, %rcx") == 0 && strcmp(t2, "movq %rcx, %rax") == 0)) {
                free(lines[next_idx]);
                lines[next_idx] = NULL;
                changed = 1;
                peephole_opts_count++;
                continue;
            }

            // 11. Salto a la etiqueta inmediatamente siguiente
            if (strncmp(t1, "jmp .L", 6) == 0 && t2[0] == '.') {
                const char* target_lbl = t1 + 4;
                size_t tlen = strlen(target_lbl);
                if (strncmp(t2, target_lbl, tlen) == 0 && t2[tlen] == ':' && t2[tlen + 1] == '\0') {
                    free(lines[i]);
                    lines[i] = NULL;
                    changed = 1;
                    peephole_opts_count++;
                    continue;
                }
            }

            // 11b. Salto condicional a la etiqueta inmediatamente siguiente (redundante)
            if ((strncmp(t1, "je .L", 5) == 0 || strncmp(t1, "jne .L", 6) == 0 ||
                 strncmp(t1, "jg .L", 5) == 0 || strncmp(t1, "jge .L", 6) == 0 ||
                 strncmp(t1, "jl .L", 5) == 0 || strncmp(t1, "jle .L", 6) == 0 ||
                 strncmp(t1, "jz .L", 5) == 0 || strncmp(t1, "jnz .L", 6) == 0) && t2[0] == '.') {
                const char* sp = strchr(t1, ' ');
                if (sp != NULL) {
                    const char* target_lbl = sp + 1;
                    size_t tlen = strlen(target_lbl);
                    if (strncmp(t2, target_lbl, tlen) == 0 && t2[tlen] == ':' && t2[tlen + 1] == '\0') {
                        free(lines[i]);
                        lines[i] = NULL;
                        changed = 1;
                        peephole_opts_count++;
                        continue;
                    }
                }
            }

            // 11c. testl redundante cuando la instruccion previa ya afecto los flags ZF/SF
            if ((strncmp(t1, "incl %", 6) == 0 || strncmp(t1, "decl %", 6) == 0 ||
                 strncmp(t1, "addl ", 5) == 0 || strncmp(t1, "subl ", 5) == 0) &&
                strncmp(t2, "testl %", 7) == 0) {
                const char* reg_t2 = t2 + 7;
                char reg_buf[16] = {0};
                const char* comma = strchr(reg_t2, ',');
                if (comma) {
                    size_t rlen = comma - reg_t2;
                    if (rlen < sizeof(reg_buf)) {
                        strncpy(reg_buf, reg_t2, rlen);
                        reg_buf[rlen] = '\0';
                        if (strstr(t1, reg_buf) != NULL && strcmp(comma + 2, reg_buf) == 0) {
                            free(lines[next_idx]);
                            lines[next_idx] = NULL;
                            changed = 1;
                            peephole_opts_count++;
                            continue;
                        }
                    }
                }
            }

            // 12. Conversión push/pop a mov directo (elimina 2 accesos a memoria en stack)
            if (strcmp(t1, "pushq %rax") == 0 && strcmp(t2, "popq %rcx") == 0) {
                free(lines[i]); lines[i] = strdup("    movq %rax, %rcx");
                free(lines[next_idx]); lines[next_idx] = NULL;
                changed = 1; peephole_opts_count++;
                continue;
            } else if (strcmp(t1, "pushq %rax") == 0 && strcmp(t2, "popq %rdx") == 0) {
                free(lines[i]); lines[i] = strdup("    movq %rax, %rdx");
                free(lines[next_idx]); lines[next_idx] = NULL;
                changed = 1; peephole_opts_count++;
                continue;
            } else if (strcmp(t1, "pushl %eax") == 0 && strcmp(t2, "popl %ecx") == 0) {
                free(lines[i]); lines[i] = strdup("    movl %eax, %ecx");
                free(lines[next_idx]); lines[next_idx] = NULL;
                changed = 1; peephole_opts_count++;
                continue;
            } else if (strcmp(t1, "pushl %eax") == 0 && strcmp(t2, "popl %edx") == 0) {
                free(lines[i]); lines[i] = strdup("    movl %eax, %edx");
                free(lines[next_idx]); lines[next_idx] = NULL;
                changed = 1; peephole_opts_count++;
                continue;
            }

            // 13. Eliminación de pares addq/subq redundantes en shadow space de llamadas
            if (strcmp(t1, "addq $32, %rsp") == 0 && strcmp(t2, "subq $32, %rsp") == 0) {
                free(lines[i]); lines[i] = NULL;
                free(lines[next_idx]); lines[next_idx] = NULL;
                changed = 1; peephole_opts_count += 2;
                continue;
            }

            // 14. Dead Store Elimination (almacenamiento sobrescrito inmediatamente en el stack)
            if ((strncmp(t1, "movl %", 6) == 0 && strncmp(t2, "movl %", 6) == 0) ||
                (strncmp(t1, "movq %", 6) == 0 && strncmp(t2, "movq %", 6) == 0)) {
                const char* comma1 = strchr(t1, ',');
                const char* comma2 = strchr(t2, ',');
                if (comma1 && comma2 && comma1[1] == ' ' && comma2[1] == ' ') {
                    const char* dst1 = comma1 + 2;
                    const char* dst2 = comma2 + 2;
                    if (strchr(dst1, '(') != NULL && strcmp(dst1, dst2) == 0) {
                        free(lines[i]);
                        lines[i] = NULL;
                        changed = 1;
                        peephole_opts_count++;
                        continue;
                    }
                }
            }
        }
    }
    
    FILE* out = fopen(filepath, "w");
    if (out) {
        for (int i = 0; i < line_count; i++) {
            if (lines[i] != NULL) {
                fprintf(out, "%s\n", lines[i]);
                free(lines[i]);
            }
        }
        fclose(out);
    } else {
        for (int i = 0; i < line_count; i++) {
            if (lines[i] != NULL) free(lines[i]);
        }
    }
    free(lines);
}

typedef struct LoopContext {
    int break_label;
    int continue_label;
} LoopContext;

#define MAX_LOOP_DEPTH 64
static LoopContext loop_stack[MAX_LOOP_DEPTH];
static int loop_depth = 0;
static int global_loop_counter = 0;

static void push_loop(int break_label, int continue_label) {
    if (loop_depth < MAX_LOOP_DEPTH) {
        loop_stack[loop_depth].break_label = break_label;
        loop_stack[loop_depth].continue_label = continue_label;
        loop_depth++;
    }
}

static void pop_loop() {
    if (loop_depth > 0) {
        loop_depth--;
    }
}

typedef struct StructFieldInfo {
    char* name;
    char* type_name;
    int offset;
    int size;
    int is_string;
    int is_const;
    int access_level;
} StructFieldInfo;

#define MAX_STRING_LITERALS 4096
#define MAX_STRUCT_FIELDS 64
#define MAX_VTABLE_METHODS 64

typedef struct StructDef {
    char* name;             // "Perfil"
    char* namespace_prefix; // "usuario"
    char* full_name;        // "usuario::Perfil"
    char* base_class;       // Nombre de clase base heredada
    int is_class;           // 1 si es class, 0 si struct
    int total_size;
    int alignment;
    int field_count;
    StructFieldInfo fields[MAX_STRUCT_FIELDS];
    int is_polymorphic;
    int vtable_count;
    char* vtable_methods[MAX_VTABLE_METHODS];
    char* vtable_impls[MAX_VTABLE_METHODS];
    struct StructDef* next;
} StructDef;

static StructDef* find_struct_def(const char* type_name);
static int compute_type_size(const char* type_name);
static int compute_type_alignment(const char* type_name);
static void register_declared_functions(ASTNode* decl);
static void generate_declarations(ASTNode* decl, FILE* out);

static StringLiteral string_table[MAX_STRING_LITERALS];
static int string_count = 0;
static Symbol* current_symbols = NULL;
static DeclaredFunc* declared_functions = NULL;
static StructDef* declared_structs = NULL;
static const char* current_func_namespace = NULL;
static const char* current_func_name = NULL;
static char current_func_mangled[512] = {0};

static int compute_type_alignment(const char* type_name) {
    if (!type_name) return (target_bits == 64) ? 8 : 4;
    while (strncmp(type_name, "const ", 6) == 0) type_name += 6;
    while (*type_name && isspace((unsigned char)*type_name)) type_name++;
    if (strchr(type_name, '*') != NULL) {
        return (target_bits == 64) ? 8 : 4;
    }
    if (strcmp(type_name, "char") == 0 || strcmp(type_name, "int8") == 0 ||
        strcmp(type_name, "uint8") == 0 || strcmp(type_name, "bool") == 0) {
        return 1;
    }
    if (strcmp(type_name, "int16") == 0 || strcmp(type_name, "uint16") == 0 ||
        strcmp(type_name, "short") == 0) {
        return 2;
    }
    if (strcmp(type_name, "int64") == 0 || strcmp(type_name, "uint64") == 0 ||
        strcmp(type_name, "double") == 0 || strcmp(type_name, "long long") == 0 ||
        (target_bits == 64 && strcmp(type_name, "usize") == 0)) {
        return (target_bits == 64) ? 8 : 4;
    }
    StructDef* sd = find_struct_def(type_name);
    if (sd != NULL && sd->alignment > 0) {
        return sd->alignment;
    }
    return 4;
}

static void register_struct_node(ASTNode* s_node) {
    if (s_node == NULL || (s_node->type != AST_STRUCT && s_node->type != AST_UNION && s_node->type != AST_CLASS)) return;
    StructDef* sd = calloc(1, sizeof(StructDef));
    sd->name = strdup(s_node->name);
    sd->namespace_prefix = s_node->namespace_prefix ? strdup(s_node->namespace_prefix) : NULL;
    sd->base_class = s_node->base_class ? strdup(s_node->base_class) : NULL;
    sd->is_class = (s_node->type == AST_CLASS) ? 1 : 0;
    if (s_node->namespace_prefix) {
        char full[256];
        sprintf(full, "%s::%s", s_node->namespace_prefix, s_node->name);
        sd->full_name = strdup(full);
    } else {
        sd->full_name = strdup(s_node->name);
    }
    sd->field_count = 0;
    sd->vtable_count = 0;
    int curr_offset = 0;
    int max_field_size = 4;

    // Detectar si la clase es polimórfica (tiene o hereda métodos virtual/override)
    int is_poly = 0;
    if (s_node->base_class != NULL) {
        StructDef* bsd = find_struct_def(s_node->base_class);
        if (bsd != NULL && bsd->is_polymorphic) {
            is_poly = 1;
        }
    }
    if (!is_poly && s_node->type == AST_CLASS && s_node->body != NULL) {
        ASTNode* m = s_node->body;
        while (m != NULL) {
            if (m->is_virtual || m->is_override) {
                is_poly = 1;
                break;
            }
            m = m->next;
        }
    }
    sd->is_polymorphic = is_poly;
    int max_alignment = is_poly ? ((target_bits == 64) ? 8 : 4) : 4;

    // Herencia: heredar campos y vtable de la clase base
    if (s_node->base_class != NULL) {
        StructDef* base_sd = find_struct_def(s_node->base_class);
        if (base_sd != NULL) {
            for (int i = 0; i < base_sd->field_count && sd->field_count < MAX_STRUCT_FIELDS; i++) {
                sd->fields[sd->field_count].name = strdup(base_sd->fields[i].name);
                sd->fields[sd->field_count].type_name = strdup(base_sd->fields[i].type_name);
                sd->fields[sd->field_count].offset = base_sd->fields[i].offset;
                sd->fields[sd->field_count].size = base_sd->fields[i].size;
                sd->fields[sd->field_count].is_string = base_sd->fields[i].is_string;
                sd->fields[sd->field_count].is_const = base_sd->fields[i].is_const;
                sd->fields[sd->field_count].access_level = base_sd->fields[i].access_level;
                sd->field_count++;
            }
            curr_offset = base_sd->total_size;
            if (base_sd->alignment > max_alignment) max_alignment = base_sd->alignment;

            // Heredar slots de VTable de la clase base
            sd->vtable_count = base_sd->vtable_count;
            for (int i = 0; i < base_sd->vtable_count; i++) {
                sd->vtable_methods[i] = strdup(base_sd->vtable_methods[i]);
                sd->vtable_impls[i] = strdup(base_sd->vtable_impls[i]);
            }
        }
    } else if (is_poly) {
        // Clase base polimórfica: reservar __vptr en offset 0
        int ptr_sz = (target_bits == 64) ? 8 : 4;
        sd->fields[0].name = strdup("__vptr");
        sd->fields[0].type_name = strdup("void*");
        sd->fields[0].offset = 0;
        sd->fields[0].size = ptr_sz;
        sd->fields[0].is_string = 0;
        sd->fields[0].is_const = 0;
        sd->fields[0].access_level = ACCESS_PRIVATE;
        sd->field_count = 1;
        curr_offset = ptr_sz;
    }

    ASTNode* f = s_node->fields;
    while (f != NULL && sd->field_count < MAX_STRUCT_FIELDS) {
        sd->fields[sd->field_count].name = strdup(f->name);
        sd->fields[sd->field_count].type_name = f->type_name ? strdup(f->type_name) : strdup("int");
        int is_str = (f->type_name && strstr(f->type_name, "string") != NULL && strchr(f->type_name, '*') == NULL) ? 1 : 0;
        sd->fields[sd->field_count].is_string = is_str;
        sd->fields[sd->field_count].is_const = f->is_const || (f->type_name && strstr(f->type_name, "const") != NULL);
        sd->fields[sd->field_count].access_level = (s_node->type == AST_CLASS) ? f->access_level : ACCESS_PUBLIC;
        
        int fsize = 4;
        if (is_str) {
            fsize = 256;
        } else if (f->type_name && strstr(f->type_name, "[") != NULL) {
            char* b = strchr(f->type_name, '[');
            int asz = atoi(b + 1);
            if (asz <= 0) asz = 1;
            char base_t[128];
            int tlen = (int)(b - f->type_name);
            if (tlen >= 127) tlen = 127;
            strncpy(base_t, f->type_name, tlen);
            base_t[tlen] = '\0';
            int el_size = compute_type_size(base_t);
            fsize = asz * (el_size > 0 ? el_size : 4);
        } else {
            fsize = compute_type_size(f->type_name);
        }
        
        int falign = compute_type_alignment(f->type_name);
        if (falign > max_alignment) max_alignment = falign;

        if (s_node->type == AST_UNION) {
            sd->fields[sd->field_count].offset = 0;
            if (fsize > max_field_size) max_field_size = fsize;
        } else {
            if (curr_offset % falign != 0) {
                curr_offset += (falign - (curr_offset % falign));
            }
            sd->fields[sd->field_count].offset = curr_offset;
            curr_offset += fsize;
        }
        sd->fields[sd->field_count].size = fsize;
        sd->field_count++;
        f = f->next;
    }
    if (s_node->type == AST_UNION) {
        sd->total_size = max_field_size;
    } else {
        if (curr_offset % max_alignment != 0) {
            curr_offset += (max_alignment - (curr_offset % max_alignment));
        }
        sd->total_size = curr_offset > 0 ? curr_offset : 4;
    }
    sd->alignment = max_alignment;

    // Actualizar slots de VTable si la clase define o sobreescribe métodos virtuales
    if (s_node->type == AST_CLASS && s_node->body != NULL) {
        ASTNode* m = s_node->body;
        while (m != NULL) {
            if (m->is_virtual || m->is_override) {
                int found_slot = -1;
                for (int i = 0; i < sd->vtable_count; i++) {
                    if (strcmp(sd->vtable_methods[i], m->name) == 0) {
                        found_slot = i;
                        break;
                    }
                }
                char m_impl[256];
                sprintf(m_impl, "%s_%s", sd->name, m->name);
                if (found_slot >= 0) {
                    free(sd->vtable_impls[found_slot]);
                    sd->vtable_impls[found_slot] = strdup(m_impl);
                } else if (sd->vtable_count < MAX_VTABLE_METHODS) {
                    sd->vtable_methods[sd->vtable_count] = strdup(m->name);
                    sd->vtable_impls[sd->vtable_count] = strdup(m_impl);
                    sd->vtable_count++;
                }
            }
            m = m->next;
        }
    }
    sd->next = declared_structs;
    declared_structs = sd;

    if (s_node->type == AST_CLASS && s_node->body != NULL) {
        register_declared_functions(s_node->body);
    }
}

static void register_declared_structs(ASTNode* decl) {
    while (decl != NULL) {
        if (decl->type == AST_STRUCT || decl->type == AST_UNION || decl->type == AST_CLASS) {
            register_struct_node(decl);
        } else if (decl->type == AST_TYPEDEF) {
            if (decl->children != NULL && (decl->children->type == AST_STRUCT || decl->children->type == AST_UNION)) {
                register_struct_node(decl->children);
                StructDef* orig = declared_structs;
                if (orig != NULL) {
                    StructDef* alias_sd = malloc(sizeof(StructDef));
                    *alias_sd = *orig;
                    alias_sd->name = strdup(decl->name);
                    alias_sd->full_name = strdup(decl->name);
                    alias_sd->next = declared_structs;
                    declared_structs = alias_sd;
                }
            }
        } else if (decl->type == AST_NAMESPACE) {
            register_declared_structs(decl->children);
        } else if (decl->type == AST_IMPORT) {
            if (decl->children != NULL) {
                register_declared_structs(decl->children);
            }
        } else if (decl->type == AST_FUNCTION_DECLARATION) {
            if (decl->body && decl->body->statements) {
                register_declared_structs(decl->body->statements);
            }
        }
        decl = decl->next;
    }
}

static StructDef* find_struct_def(const char* type_name) {
    if (type_name == NULL) return NULL;
    
    if (strncmp(type_name, "const ", 6) == 0) type_name += 6;
    if (strncmp(type_name, "struct ", 7) == 0) type_name += 7;
    else if (strncmp(type_name, "union ", 6) == 0) type_name += 6;
    else if (strncmp(type_name, "class ", 6) == 0) type_name += 6;
    
    char* aliased_type = resolve_scoped_namespace_aliases(type_name);
    const char* eff_type = aliased_type ? aliased_type : type_name;
    
    const char* resolved = resolve_typedef(eff_type);
    if (resolved != NULL) {
        if (strncmp(resolved, "const ", 6) == 0) resolved += 6;
        if (strncmp(resolved, "struct ", 7) == 0) resolved += 7;
        else if (strncmp(resolved, "union ", 6) == 0) resolved += 6;
        else if (strncmp(resolved, "class ", 6) == 0) resolved += 6;
    }
    
    StructDef* curr = declared_structs;
    while (curr != NULL) {
        if (strcmp(curr->full_name, eff_type) == 0 || strcmp(curr->name, eff_type) == 0 ||
            (resolved && (strcmp(curr->full_name, resolved) == 0 || strcmp(curr->name, resolved) == 0))) {
            if (aliased_type) free(aliased_type);
            return curr;
        }
        curr = curr->next;
    }
    if (strstr(eff_type, "::") == NULL) {
        if (current_func_namespace != NULL) {
            char qualified[256];
            sprintf(qualified, "%s::%s", current_func_namespace, eff_type);
            curr = declared_structs;
            while (curr != NULL) {
                if (strcmp(curr->full_name, qualified) == 0) {
                    if (aliased_type) free(aliased_type);
                    return curr;
                }
                curr = curr->next;
            }
        }
        UsingSymbol* us = find_using_symbol(eff_type);
        if (us != NULL) {
            curr = declared_structs;
            while (curr != NULL) {
                if (strcmp(curr->full_name, us->full_scoped_name) == 0) {
                    if (aliased_type) free(aliased_type);
                    return curr;
                }
                curr = curr->next;
            }
        }
        UsingNS* u = active_usings;
        while (u != NULL) {
            char qualified[256];
            sprintf(qualified, "%s::%s", u->name, eff_type);
            curr = declared_structs;
            while (curr != NULL) {
                if (strcmp(curr->full_name, qualified) == 0 ||
                    (resolved && strcmp(curr->name, resolved) == 0)) {
                    if (aliased_type) free(aliased_type);
                    return curr;
                }
                curr = curr->next;
            }
            u = u->next;
        }
    }
    if (aliased_type) free(aliased_type);
    return NULL;
}

static StructFieldInfo* find_struct_field(StructDef* sd, const char* field_name) {
    if (sd == NULL || field_name == NULL) return NULL;
    for (int i = 0; i < sd->field_count; i++) {
        if (strcmp(sd->fields[i].name, field_name) == 0) {
            return &sd->fields[i];
        }
    }
    if (sd->base_class != NULL) {
        StructDef* base_sd = find_struct_def(sd->base_class);
        if (base_sd != NULL) {
            return find_struct_field(base_sd, field_name);
        }
    }
    return NULL;
}

static int add_string_literal(const char* value) {
    for (int i = 0; i < string_count; i++) {
        if (strcmp(string_table[i].value, value) == 0) {
            return string_table[i].id;
        }
    }
    if (string_count >= MAX_STRING_LITERALS) {
        printf("Error fatal del compilador: limite de literales de cadena excedido (%d)\n", MAX_STRING_LITERALS);
        exit(1);
    }
    int id = string_count;
    string_table[id].value = strdup(value);
    string_table[id].id = id;
    string_count++;
    return id;
}

static void collect_strings(ASTNode* node) {
    if (node == NULL) return;
    
    if (node->type == AST_STRING && node->string_value != NULL) {
        node->int_value = add_string_literal(node->string_value);
    }
    
    collect_strings(node->next);
    collect_strings(node->children);
    collect_strings(node->fields);
    collect_strings(node->params);
    collect_strings(node->body);
    collect_strings(node->else_branch);
    collect_strings(node->statements);
    collect_strings(node->init_value);
    collect_strings(node->update_expr);
    collect_strings(node->return_value);
    collect_strings(node->expr);
    collect_strings(node->callee);
    collect_strings(node->args);
    collect_strings(node->left);
    collect_strings(node->right);
}

static void collect_floats(ASTNode* node) {
    if (node == NULL) return;
    if (node->type == AST_FLOAT_LITERAL) {
        get_or_add_float_literal(node->double_value, node->is_double);
    }
    collect_floats(node->next);
    collect_floats(node->children);
    collect_floats(node->fields);
    collect_floats(node->params);
    collect_floats(node->body);
    collect_floats(node->else_branch);
    collect_floats(node->statements);
    collect_floats(node->init_value);
    collect_floats(node->update_expr);
    collect_floats(node->return_value);
    collect_floats(node->expr);
    collect_floats(node->callee);
    collect_floats(node->args);
    collect_floats(node->left);
    collect_floats(node->right);
}

static DeclaredFunc* find_exact_declared_function(const char* name, const char* ns) {
    DeclaredFunc* curr = declared_functions;
    while (curr != NULL) {
        if (strcmp(curr->name, name) == 0) {
            if ((curr->namespace_prefix == NULL && ns == NULL) ||
                (curr->namespace_prefix && ns && strcmp(curr->namespace_prefix, ns) == 0)) {
                return curr;
            }
        }
        curr = curr->next;
    }
    return NULL;
}

static void register_declared_functions(ASTNode* decl) {
    while (decl != NULL) {
        if (decl->type == AST_FUNCTION_DECLARATION) {
            DeclaredFunc* existing = find_exact_declared_function(decl->name, decl->namespace_prefix);
            if (existing != NULL) {
                if (decl->body != NULL) {
                    existing->node = decl;
                    existing->is_inline = decl->is_inline;
                }
            } else {
                DeclaredFunc* df = malloc(sizeof(DeclaredFunc));
                df->name = strdup(decl->name);
                df->namespace_prefix = decl->namespace_prefix ? strdup(decl->namespace_prefix) : NULL;
                df->is_inline = decl->is_inline;
                df->node = decl;
                df->next = declared_functions;
                declared_functions = df;
            }
        } else if (decl->type == AST_NAMESPACE) {
            register_declared_functions(decl->children);
        } else if (decl->type == AST_CLASS) {
            register_declared_functions(decl->body);
        } else if (decl->type == AST_IMPORT) {
            if (decl->children != NULL) {
                register_declared_functions(decl->children);
            }
        }
        decl = decl->next;
    }
}

static void register_global_var_node(ASTNode* node) {
    if (node == NULL || node->type != AST_VAR_DECLARATION) return;
    GlobalVar* gv = malloc(sizeof(GlobalVar));
    gv->name = strdup(node->name);
    gv->namespace_prefix = node->namespace_prefix ? strdup(node->namespace_prefix) : NULL;
    gv->type_name = node->type_name ? strdup(node->type_name) : NULL;
    gv->is_const = node->is_const;
    gv->is_extern = node->is_extern;
    gv->is_static = node->is_static;
    gv->is_array = node->is_array;
    gv->array_size = node->array_size;
    gv->is_string = (node->type_name && strstr(node->type_name, "string") != NULL && strchr(node->type_name, '*') == NULL) ? 1 : 0;
    gv->is_float = (node->type_name && strcmp(node->type_name, "float") == 0) ? 1 : 0;
    gv->is_double = (node->type_name && strcmp(node->type_name, "double") == 0) ? 1 : 0;
    gv->is_64bit = (node->type_name && (strcmp(node->type_name, "int64") == 0 || strcmp(node->type_name, "uint64") == 0 || strcmp(node->type_name, "long long") == 0 || (target_bits == 64 && strstr(node->type_name, "*") != NULL))) ? 1 : 0;
    gv->is_unsigned = (node->type_name && (strncmp(node->type_name, "uint", 4) == 0 || strstr(node->type_name, "unsigned") != NULL)) ? 1 : 0;
    gv->double_val = 0.0;
    gv->init_node = node->init_value;
    gv->int_val = 0;
    gv->string_val = NULL;
    
    if (node->namespace_prefix != NULL && strlen(node->namespace_prefix) > 0) {
        char full[256];
        sprintf(full, "%s::%s", node->namespace_prefix, node->name);
        gv->full_name = strdup(full);
        
        char clean_ns[256];
        int c_idx = 0;
        for (int i = 0; node->namespace_prefix[i] != '\0' && c_idx < 250; i++) {
            if (node->namespace_prefix[i] == ':' && node->namespace_prefix[i+1] == ':') {
                clean_ns[c_idx++] = '_';
                clean_ns[c_idx++] = '_';
                i++;
            } else {
                clean_ns[c_idx++] = node->namespace_prefix[i];
            }
        }
        clean_ns[c_idx] = '\0';
        char asm_buf[300];
        sprintf(asm_buf, "%s__%s", clean_ns, node->name);
        gv->asm_name = strdup(asm_buf);
    } else {
        gv->full_name = strdup(node->name);
        gv->asm_name = strdup(node->name);
    }
    
    if (node->init_value != NULL) {
        int val = 0;
        if (eval_const_expr(node->init_value, &val)) {
            gv->int_val = val;
        } else if (node->init_value->type == AST_NUMBER) {
            gv->int_val = node->init_value->int_value;
        } else if (node->init_value->type == AST_NULL) {
            gv->int_val = 0;
        }
        if (node->init_value->type == AST_FLOAT_LITERAL) {
            gv->double_val = node->init_value->double_value;
        }
        if (node->init_value->type == AST_STRING && node->init_value->string_value != NULL) {
            gv->string_val = strdup(node->init_value->string_value);
        }
    }
    
    gv->next = declared_globals;
    declared_globals = gv;
}

static void register_declared_variables(ASTNode* decl) {
    while (decl != NULL) {
        if (decl->type == AST_VAR_DECLARATION) {
            register_global_var_node(decl);
        } else if (decl->type == AST_NAMESPACE) {
            register_declared_variables(decl->children);
        } else if (decl->type == AST_IMPORT) {
            if (decl->children != NULL) {
                register_declared_variables(decl->children);
            }
        }
        decl = decl->next;
    }
}

static GlobalVar* find_global_var(const char* name) {
    if (name == NULL) return NULL;
    char* aliased = resolve_scoped_namespace_aliases(name);
    const char* check_name = aliased ? aliased : name;
    
    GlobalVar* curr = declared_globals;
    while (curr != NULL) {
        if (strcmp(curr->full_name, check_name) == 0 || strcmp(curr->name, check_name) == 0) {
            if (aliased) free(aliased);
            return curr;
        }
        curr = curr->next;
    }
    
    if (strstr(check_name, "::") == NULL) {
        if (current_func_namespace != NULL) {
            char qualified[256];
            sprintf(qualified, "%s::%s", current_func_namespace, check_name);
            curr = declared_globals;
            while (curr != NULL) {
                if (strcmp(curr->full_name, qualified) == 0) {
                    if (aliased) free(aliased);
                    return curr;
                }
                curr = curr->next;
            }
        }
        UsingSymbol* us = find_using_symbol(check_name);
        if (us != NULL) {
            curr = declared_globals;
            while (curr != NULL) {
                if (strcmp(curr->full_name, us->full_scoped_name) == 0) {
                    if (aliased) free(aliased);
                    return curr;
                }
                curr = curr->next;
            }
        }
        UsingNS* u = active_usings;
        while (u != NULL) {
            char qualified[256];
            sprintf(qualified, "%s::%s", u->name, check_name);
            curr = declared_globals;
            while (curr != NULL) {
                if (strcmp(curr->full_name, qualified) == 0) {
                    if (aliased) free(aliased);
                    return curr;
                }
                curr = curr->next;
            }
            u = u->next;
        }
    }
    if (aliased) free(aliased);
    return NULL;
}

static void add_symbol(const char* name, int offset, int is_param, const char* type_name, int is_string, int is_array, int array_size, int is_const, int line, int col) {
    Symbol* sym = calloc(1, sizeof(Symbol));
    sym->name = strdup(name);
    sym->stack_offset = offset;
    sym->is_param = is_param;
    sym->type_name = type_name ? strdup(type_name) : NULL;
    sym->is_string = is_string;
    sym->is_array = is_array;
    sym->array_size = array_size;
    sym->is_const = is_const;
    sym->is_static = 0;
    sym->is_float = (type_name && strcmp(type_name, "float") == 0) ? 1 : 0;
    sym->is_double = (type_name && strcmp(type_name, "double") == 0) ? 1 : 0;
    sym->is_64bit = (type_name && (strcmp(type_name, "int64") == 0 || strcmp(type_name, "uint64") == 0 || strcmp(type_name, "long long") == 0 || (target_bits == 64 && strstr(type_name, "*") != NULL))) ? 1 : 0;
    sym->is_unsigned = (type_name && (strncmp(type_name, "uint", 4) == 0 || strstr(type_name, "unsigned") != NULL)) ? 1 : 0;
    sym->asm_name = NULL;
    sym->is_used = 0;
    sym->line = line;
    sym->col = col;
    sym->next = current_symbols;
    current_symbols = sym;
}

static void add_static_symbol(const char* name, const char* asm_name, const char* type_name, int is_string, int is_array, int array_size, int is_const, int line, int col) {
    Symbol* sym = calloc(1, sizeof(Symbol));
    sym->name = strdup(name);
    sym->stack_offset = 0;
    sym->is_param = 0;
    sym->type_name = type_name ? strdup(type_name) : NULL;
    sym->is_string = is_string;
    sym->is_array = is_array;
    sym->array_size = array_size;
    sym->is_const = is_const;
    sym->is_static = 1;
    sym->is_float = (type_name && strcmp(type_name, "float") == 0) ? 1 : 0;
    sym->is_double = (type_name && strcmp(type_name, "double") == 0) ? 1 : 0;
    sym->is_64bit = (type_name && (strcmp(type_name, "int64") == 0 || strcmp(type_name, "uint64") == 0 || strcmp(type_name, "long long") == 0 || (target_bits == 64 && strstr(type_name, "*") != NULL))) ? 1 : 0;
    sym->is_unsigned = (type_name && (strncmp(type_name, "uint", 4) == 0 || strstr(type_name, "unsigned") != NULL)) ? 1 : 0;
    sym->asm_name = strdup(asm_name);
    sym->is_used = 0;
    sym->line = line;
    sym->col = col;
    sym->next = current_symbols;
    current_symbols = sym;
}

static void check_unused_symbols(void) {
    if (generator_current_filename && (strstr(generator_current_filename, "embedded:") != NULL || strstr(generator_current_filename, "fundamental.") != NULL)) {
        return;
    }
    Symbol* curr = current_symbols;
    while (curr != NULL) {
        if (!curr->is_used && !curr->is_param && !curr->is_static && curr->name && curr->name[0] != '_') {
            char msg[256];
            snprintf(msg, sizeof(msg), "variable local '%s' declarada pero nunca utilizada", curr->name);
            diag_warning(generator_current_filename, generator_current_source, curr->line, curr->col > 0 ? curr->col : 1, (int)strlen(curr->name), msg);
        }
        curr = curr->next;
    }
}

static int is_float_expr(ASTNode* node);
static int is_double_expr(ASTNode* node);
static int is_any_float_expr(ASTNode* node);
static int is_64bit_expr(ASTNode* node);

static Symbol* find_symbol(const char* name) {
    Symbol* curr = current_symbols;
    while (curr != NULL) {
        if (strcmp(curr->name, name) == 0) {
            return curr;
        }
        curr = curr->next;
    }
    return NULL;
}

static void free_symbols() {
    Symbol* curr = current_symbols;
    while (curr != NULL) {
        Symbol* next = curr->next;
        free(curr->name);
        if (curr->type_name) free(curr->type_name);
        if (curr->asm_name) free(curr->asm_name);
        if (curr->concrete_type) free(curr->concrete_type);
        free(curr);
        curr = next;
    }
    current_symbols = NULL;
}

static int is_float_expr(ASTNode* node) {
    if (!node) return 0;
    if (node->type == AST_FLOAT_LITERAL) return node->is_float;
    if (node->type == AST_IDENTIFIER || node->type == AST_SCOPED_IDENTIFIER) {
        Symbol* s = find_symbol(node->name);
        if (s && s->is_float) return 1;
        GlobalVar* g = find_global_var(node->name);
        if (g && g->is_float) return 1;
        return 0;
    }
    if (node->type == AST_CALL_EXPR && node->callee && node->callee->name) {
        DeclaredFunc* df = find_declared_func(node->callee->name);
        if (df && df->node && df->node->type_name && strcmp(df->node->type_name, "float") == 0) return 1;
    }
    if (node->type == AST_BINARY_EXPR) {
        return (is_float_expr(node->left) || is_float_expr(node->right)) && !is_double_expr(node);
    }
    return 0;
}

static int is_double_expr(ASTNode* node) {
    if (!node) return 0;
    if (node->type == AST_FLOAT_LITERAL) return node->is_double;
    if (node->type == AST_IDENTIFIER || node->type == AST_SCOPED_IDENTIFIER) {
        Symbol* s = find_symbol(node->name);
        if (s && s->is_double) return 1;
        GlobalVar* g = find_global_var(node->name);
        if (g && g->is_double) return 1;
        return 0;
    }
    if (node->type == AST_CALL_EXPR && node->callee && node->callee->name) {
        DeclaredFunc* df = find_declared_func(node->callee->name);
        if (df && df->node && df->node->type_name && strcmp(df->node->type_name, "double") == 0) return 1;
    }
    if (node->type == AST_BINARY_EXPR) {
        return (is_double_expr(node->left) || is_double_expr(node->right));
    }
    return 0;
}

static int is_any_float_expr(ASTNode* node) {
    return is_float_expr(node) || is_double_expr(node);
}

static void print_assembly_string(FILE* out, const char* str) {
    fprintf(out, "\"");
    for (int i = 0; str[i] != '\0'; i++) {
        if (str[i] == '\n') fprintf(out, "\\n");
        else if (str[i] == '\t') fprintf(out, "\\t");
        else if (str[i] == '\r') fprintf(out, "\\r");
        else if (str[i] == '\\') fprintf(out, "\\\\");
        else if (str[i] == '\"') fprintf(out, "\\\"");
        else fputc(str[i], out);
    }
    fprintf(out, "\"");
}

static void generate_expression(ASTNode* node, FILE* out);
static void generate_statement(ASTNode* node, FILE* out);

typedef struct {
    int is_pointer;     // 1 si la base está cargada en %eax, 0 si está en el stack (%ebp)
    int stack_offset;   // si !is_pointer: offset respecto a %ebp
    int ptr_offset;     // si is_pointer: offset respecto a %eax
    int is_string;
    int is_const;
    char type_name[256];
} MemberResolution;

static int resolve_member_access(ASTNode* node, MemberResolution* res, FILE* out, int load_pointer) {
    if (node == NULL || node->type != AST_MEMBER_EXPR) return 0;
    
    // Recopilar cadena de campos de hoja a raíz
    const char* field_chain[16];
    int chain_len = 0;
    ASTNode* curr = node;
    while (curr != NULL && curr->type == AST_MEMBER_EXPR && chain_len < 16) {
        field_chain[chain_len++] = curr->name;
        curr = curr->left;
    }
    
    char curr_type[256] = {0};
    int total_offset = 0;
    int is_ptr = 0;
    int is_root_const = 0;
    
    if (curr != NULL && (curr->type == AST_IDENTIFIER || curr->type == AST_THIS)) {
        Symbol* sym = find_symbol(curr->name);
        if (sym == NULL || sym->type_name == NULL) return 0;
        sym->is_used = 1;
        strcpy(curr_type, sym->type_name);
        if (strchr(curr_type, '*') != NULL) {
            char* star = strchr(curr_type, '*');
            if (star) *star = '\0';
            while (strlen(curr_type) > 0 && curr_type[strlen(curr_type)-1] == ' ') {
                curr_type[strlen(curr_type)-1] = '\0';
            }
            if (load_pointer && out != NULL) {
                if (sym->assigned_reg != 0) {
                    if (target_bits == 64) {
                        fprintf(out, "    movq %s, %%rax\n", callee_reg_names_64[sym->assigned_reg]);
                    } else {
                        fprintf(out, "    movl %s, %%eax\n", callee_reg_names_x86_32[sym->assigned_reg]);
                    }
                } else if (target_bits == 64) {
                    fprintf(out, "    movq %d(%%rbp), %%rax\n", sym->stack_offset);
                } else {
                    fprintf(out, "    movl %d(%%ebp), %%eax\n", sym->stack_offset);
                }
            }
            total_offset = 0;
            is_ptr = 1;
        } else {
            total_offset = sym->stack_offset;
            is_ptr = 0;
        }
        if (sym->is_const || (sym->type_name && strstr(sym->type_name, "const") != NULL)) {
            is_root_const = 1;
        }
    } else if (curr != NULL && curr->type == AST_UNARY_EXPR && curr->op == '*') {
        if (curr->left->type == AST_IDENTIFIER || curr->left->type == AST_THIS) {
            Symbol* sym = find_symbol(curr->left->name);
            if (sym == NULL || sym->type_name == NULL) return 0;
            strcpy(curr_type, sym->type_name);
            char* star = strchr(curr_type, '*');
            if (star) *star = '\0';
            while (strlen(curr_type) > 0 && curr_type[strlen(curr_type)-1] == ' ') {
                curr_type[strlen(curr_type)-1] = '\0';
            }
            if (load_pointer && out != NULL) {
                generate_expression(curr->left, out); // Carga puntero en %eax
            }
            total_offset = 0;
            is_ptr = 1;
            if (sym->is_const || (sym->type_name && strstr(sym->type_name, "const") != NULL)) {
                is_root_const = 1;
            }
        } else {
            return 0;
        }
    } else {
        return 0;
    }
    
    int is_str = 0;
    int is_const_field = is_root_const;
    for (int i = chain_len - 1; i >= 0; i--) {
        StructDef* sd = find_struct_def(curr_type);
        if (sd == NULL) return 0;
        StructFieldInfo* f = find_struct_field(sd, field_chain[i]);
        if (f == NULL) return 0;

        // Comprobación de encapsulamiento (private / protected)
        if (sd->is_class && f->access_level == ACCESS_PRIVATE) {
            if (current_func_namespace == NULL || strcmp(current_func_namespace, sd->name) != 0) {
                printf("Error semántico: el miembro '%s' de la clase '%s' es privado en la línea %d\n", f->name, sd->name, node->line);
                exit(1);
            }
        } else if (sd->is_class && f->access_level == ACCESS_PROTECTED) {
            int allowed = 0;
            if (current_func_namespace != NULL) {
                if (strcmp(current_func_namespace, sd->name) == 0) allowed = 1;
                else {
                    StructDef* cur_sd = find_struct_def(current_func_namespace);
                    if (cur_sd && cur_sd->base_class && strcmp(cur_sd->base_class, sd->name) == 0) {
                        allowed = 1;
                    }
                }
            }
            if (!allowed) {
                printf("Error semántico: el miembro '%s' de la clase '%s' es protegido en la línea %d\n", f->name, sd->name, node->line);
                exit(1);
            }
        }

        total_offset += f->offset;
        strcpy(curr_type, f->type_name);
        is_str = f->is_string;
        if (f->is_const) is_const_field = 1;
    }
    
    res->is_pointer = is_ptr;
    if (is_ptr) {
        res->ptr_offset = total_offset;
        res->stack_offset = 0;
    } else {
        res->stack_offset = total_offset;
        res->ptr_offset = 0;
    }
    res->is_string = is_str;
    res->is_const = is_const_field;
    strcpy(res->type_name, curr_type);
    return 1;
}

static int is_64bit_expr(ASTNode* node) {
    if (!node) return 0;
    if (node->is_64bit) return 1;
    if (node->type == AST_NUMBER) {
        if (node->int_value > 2147483647LL || node->int_value < -2147483648LL) return 1;
    }
    if (node->type == AST_IDENTIFIER || node->type == AST_SCOPED_IDENTIFIER) {
        Symbol* s = find_symbol(node->name);
        if (s && (s->is_64bit || (target_bits == 64 && s->type_name && (strchr(s->type_name, '*') != NULL || strchr(s->type_name, '[') != NULL)))) return 1;
        GlobalVar* g = find_global_var(node->name);
        if (g && (g->is_64bit || (target_bits == 64 && g->type_name && (strchr(g->type_name, '*') != NULL || strchr(g->type_name, '[') != NULL)))) return 1;
    }
    if (node->type == AST_MEMBER_EXPR) {
        MemberResolution mres;
        if (resolve_member_access(node, &mres, NULL, 0)) {
            if (strcmp(mres.type_name, "int64") == 0 ||
                strcmp(mres.type_name, "uint64") == 0 ||
                strcmp(mres.type_name, "long long") == 0 ||
                (target_bits == 64 && (strstr(mres.type_name, "*") != NULL || strstr(mres.type_name, "[") != NULL))) {
                return 1;
            }
        }
    }
    return 0;
}

static int is_string_expression(ASTNode* expr) {
    if (expr == NULL) return 0;
    if (expr->type == AST_STRING) return 1;
    if (expr->type == AST_IDENTIFIER) {
        Symbol* sym = find_symbol(expr->name);
        if (sym != NULL) {
            if (sym->is_string) return 1;
            if (sym->type_name && (strstr(sym->type_name, "string") != NULL || strstr(sym->type_name, "char*") != NULL)) return 1;
        }
    }
    if (expr->type == AST_MEMBER_EXPR) {
        MemberResolution res;
        if (resolve_member_access(expr, &res, NULL, 0)) {
            return res.is_string;
        }
        if (expr->name && strstr(expr->name, "nombre") != NULL) return 1;
    }
    return 0;
}

static int get_expression_element_size(ASTNode* node) {
    if (node == NULL) return 4;
    if (node->type == AST_SIZEOF) return 4;
    if (node->type == AST_STRING) return 1;
    if (node->type == AST_IDENTIFIER) {
        Symbol* sym = find_symbol(node->name);
        if (sym != NULL && sym->type_name != NULL) {
            if (strstr(sym->type_name, "char") != NULL || strstr(sym->type_name, "int8") != NULL) {
                return 1;
            }
        }
        GlobalVar* gv = find_global_var(node->name);
        if (gv != NULL && gv->type_name != NULL) {
            if (strstr(gv->type_name, "char") != NULL || strstr(gv->type_name, "int8") != NULL) {
                return 1;
            }
        }
    } else if (node->type == AST_MEMBER_EXPR) {
        MemberResolution res;
        if (resolve_member_access(node, &res, NULL, 0)) {
            if (strstr(res.type_name, "char") != NULL || strstr(res.type_name, "int8") != NULL) {
                return 1;
            }
        }
    }
    if (node->type_name != NULL) {
        if (strstr(node->type_name, "char") != NULL || strstr(node->type_name, "int8") != NULL) {
            return 1;
        }
    }
    return 4;
}

static int get_identifier_memory_ref(ASTNode* node, char* out_ref) {
    if (node == NULL || node->type != AST_IDENTIFIER) return 0;
    Symbol* sym = find_symbol(node->name);
    if (sym != NULL && !sym->is_string && !sym->is_array) {
        sym->is_used = 1;
        if (sym->assigned_reg != 0) {
            sprintf(out_ref, "%s", get_symbol_reg_name(sym->assigned_reg, sym->is_64bit));
            return 1;
        }
        if (sym->is_static && sym->asm_name != NULL) {
            sprintf(out_ref, "%s", sym->asm_name);
            return 1;
        }
        if (target_bits == 64) {
            sprintf(out_ref, "%d(%%rbp)", sym->stack_offset);
        } else {
            sprintf(out_ref, "%d(%%ebp)", sym->stack_offset);
        }
        return 1;
    }
    GlobalVar* gv = find_global_var(node->name);
    if (gv != NULL && !gv->is_string && !gv->is_array && !gv->is_const) {
        sprintf(out_ref, "%s", gv->asm_name);
        return 1;
    }
    return 0;
}

static void push_arg_efficiently(ASTNode* arg, FILE* out) {
    if (target_bits == 64) {
        if (arg->type == AST_NUMBER) {
            fprintf(out, "    pushq $%lld\n", (long long)arg->int_value);
        } else if (arg->type == AST_NULL) {
            fprintf(out, "    pushq $0\n");
        } else if (arg->type == AST_THIS) {
            Symbol* this_sym = find_symbol("this");
            int this_off = this_sym ? this_sym->stack_offset : 16;
            fprintf(out, "    pushq %d(%%rbp)\n", this_off);
        } else if (arg->type == AST_STRING) {
            fprintf(out, "    leaq .LC%d(%%rip), %%rax\n", arg->int_value);
            fprintf(out, "    pushq %%rax\n");
        } else if (arg->type == AST_IDENTIFIER) {
            Symbol* sym = find_symbol(arg->name);
            if (sym != NULL) {
                sym->is_used = 1;
                if (sym->is_static && sym->asm_name != NULL) {
                    if (sym->is_string || sym->is_array) {
                        fprintf(out, "    leaq %s(%%rip), %%rax\n", sym->asm_name);
                        fprintf(out, "    pushq %%rax\n");
                    } else {
                        fprintf(out, "    pushq %s(%%rip)\n", sym->asm_name);
                    }
                } else if (!(sym->is_string && !sym->is_param) && !sym->is_array) {
                    if (sym->assigned_reg != 0) {
                        fprintf(out, "    pushq %s\n", callee_reg_names_64[sym->assigned_reg]);
                    } else {
                        fprintf(out, "    pushq %d(%%rbp)\n", sym->stack_offset);
                    }
                } else {
                    generate_expression(arg, out);
                    fprintf(out, "    pushq %%rax\n");
                }
            } else {
                GlobalVar* gv = find_global_var(arg->name);
                if (gv != NULL) {
                    if (gv->is_string || gv->is_array) {
                        fprintf(out, "    leaq %s(%%rip), %%rax\n", gv->asm_name);
                        fprintf(out, "    pushq %%rax\n");
                    } else if (gv->is_const && gv->string_val == NULL && (gv->init_node == NULL || gv->init_node->type == AST_NUMBER)) {
                        fprintf(out, "    pushq $%lld\n", (long long)gv->int_val);
                    } else {
                        fprintf(out, "    pushq %s(%%rip)\n", gv->asm_name);
                    }
                } else {
                    int eval = 0;
                    if (find_constant(arg->name, &eval)) {
                        fprintf(out, "    pushq $%lld\n", (long long)eval);
                    } else {
                        generate_expression(arg, out);
                        fprintf(out, "    pushq %%rax\n");
                    }
                }
            }
        } else if (arg->type == AST_MEMBER_EXPR) {
            MemberResolution res;
            if (resolve_member_access(arg, &res, NULL, 0) && !res.is_pointer && !res.is_string) {
                fprintf(out, "    pushq %d(%%rbp)\n", res.stack_offset);
            } else {
                generate_expression(arg, out);
                fprintf(out, "    pushq %%rax\n");
            }
        } else {
            generate_expression(arg, out);
            fprintf(out, "    pushq %%rax\n");
        }
        return;
    }
    if (arg->type == AST_NUMBER) {
        fprintf(out, "    pushl $%d\n", arg->int_value);
    } else if (arg->type == AST_NULL) {
        fprintf(out, "    pushl $0\n");
    } else if (arg->type == AST_THIS) {
        Symbol* this_sym = find_symbol("this");
        int this_off = this_sym ? this_sym->stack_offset : 8;
        fprintf(out, "    pushl %d(%%ebp)\n", this_off);
    } else if (arg->type == AST_STRING) {
        fprintf(out, "    pushl $.LC%d\n", arg->int_value);
    } else if (arg->type == AST_IDENTIFIER) {
        Symbol* sym = find_symbol(arg->name);
        if (sym != NULL) {
            sym->is_used = 1;
            if (sym->is_static && sym->asm_name != NULL) {
                if (sym->is_string || sym->is_array) {
                    fprintf(out, "    pushl $%s\n", sym->asm_name);
                } else {
                    fprintf(out, "    pushl %s\n", sym->asm_name);
                }
            } else if (!(sym->is_string && !sym->is_param) && !sym->is_array) {
                if (sym->assigned_reg != 0) {
                    fprintf(out, "    pushl %s\n", callee_reg_names_x86_32[sym->assigned_reg]);
                } else {
                    fprintf(out, "    pushl %d(%%ebp)\n", sym->stack_offset);
                }
            } else {
                generate_expression(arg, out);
                fprintf(out, "    pushl %%eax\n");
            }
        } else {
            GlobalVar* gv = find_global_var(arg->name);
            if (gv != NULL) {
                if (gv->is_string || gv->is_array) {
                    fprintf(out, "    pushl $%s\n", gv->asm_name);
                } else if (gv->is_const && gv->string_val == NULL && (gv->init_node == NULL || gv->init_node->type == AST_NUMBER)) {
                    fprintf(out, "    pushl $%d\n", gv->int_val);
                } else {
                    fprintf(out, "    pushl %s\n", gv->asm_name);
                }
            } else {
                int eval = 0;
                if (find_constant(arg->name, &eval)) {
                    fprintf(out, "    pushl $%d\n", eval);
                } else {
                    generate_expression(arg, out);
                    fprintf(out, "    pushl %%eax\n");
                }
            }
        }
    } else if (arg->type == AST_MEMBER_EXPR) {
        MemberResolution res;
        if (resolve_member_access(arg, &res, NULL, 0) && !res.is_pointer && !res.is_string) {
            fprintf(out, "    pushl %d(%%ebp)\n", res.stack_offset);
        } else {
            generate_expression(arg, out);
            fprintf(out, "    pushl %%eax\n");
        }
    } else {
        generate_expression(arg, out);
        fprintf(out, "    pushl %%eax\n");
    }
}

static int current_inline_base_slot = -1;

static DeclaredFunc* find_declared_func(const char* target_func) {
    if (target_func == NULL) return NULL;
    
    // Si tiene '::', separar namespace y nombre de función (resolviendo alias)
    if (strstr(target_func, "::") != NULL) {
        char* resolved_call = resolve_scoped_namespace_aliases(target_func);
        const char* last_colon = NULL;
        const char* p = resolved_call;
        while ((p = strstr(p, "::")) != NULL) {
            last_colon = p;
            p += 2;
        }
        int ns_len = last_colon - resolved_call;
        char ns_buf[256];
        if (ns_len >= 250) ns_len = 250;
        strncpy(ns_buf, resolved_call, ns_len);
        ns_buf[ns_len] = '\0';
        const char* fname = last_colon + 2;
        
        DeclaredFunc* df = declared_functions;
        while (df != NULL) {
            if (df->name && strcmp(df->name, fname) == 0 &&
                df->namespace_prefix && strcmp(df->namespace_prefix, ns_buf) == 0) {
                free(resolved_call);
                return df;
            }
            df = df->next;
        }
        free(resolved_call);
        return NULL;
    }
    
    // 1. Revisar si pertenece al propio namespace de la función invocante
    if (current_func_namespace != NULL) {
        DeclaredFunc* df = declared_functions;
        while (df != NULL) {
            if (strcmp(df->name, target_func) == 0 && df->namespace_prefix != NULL &&
                strcmp(df->namespace_prefix, current_func_namespace) == 0) {
                return df;
            }
            df = df->next;
        }
    }
    
    // 2. Revisar si existe un 'using' explícito para este símbolo (ej. using geometria::sumar)
    UsingSymbol* us = find_using_symbol(target_func);
    if (us != NULL) {
        DeclaredFunc* df = declared_functions;
        while (df != NULL) {
            if (strcmp(df->name, us->symbol_name) == 0 && df->namespace_prefix != NULL &&
                strcmp(df->namespace_prefix, us->namespace_name) == 0) {
                return df;
            }
            df = df->next;
        }
    }
    
    // 3. Revisar si existe global
    DeclaredFunc* df = declared_functions;
    while (df != NULL) {
        if (strcmp(df->name, target_func) == 0 && df->namespace_prefix == NULL) {
            return df;
        }
        df = df->next;
    }
    
    // 4. Revisar en los namespaces con 'using'
    UsingNS* u = active_usings;
    while (u != NULL) {
        df = declared_functions;
        while (df != NULL) {
            if (strcmp(df->name, target_func) == 0 && df->namespace_prefix != NULL &&
                strcmp(df->namespace_prefix, u->name) == 0) {
                return df;
            }
            df = df->next;
        }
        u = u->next;
    }
    
    return NULL;
}

static int compute_type_size(const char* type_name) {
    if (!type_name) return (target_bits == 64) ? 8 : 4;
    while (strncmp(type_name, "const ", 6) == 0) type_name += 6;
    while (*type_name && isspace((unsigned char)*type_name)) type_name++;
    
    if (strchr(type_name, '*') != NULL) {
        return (target_bits == 64) ? 8 : 4;
    }
    if (strcmp(type_name, "char") == 0 || strcmp(type_name, "int8") == 0 ||
        strcmp(type_name, "uint8") == 0 || strcmp(type_name, "bool") == 0) {
        return 1;
    }
    if (strcmp(type_name, "int16") == 0 || strcmp(type_name, "uint16") == 0 ||
        strcmp(type_name, "short") == 0) {
        return 2;
    }
    if (strcmp(type_name, "int") == 0 || strcmp(type_name, "uint32") == 0 ||
        strcmp(type_name, "int32") == 0 || strcmp(type_name, "float") == 0) {
        return 4;
    }
    if (strcmp(type_name, "double") == 0 || strcmp(type_name, "int64") == 0 ||
        strcmp(type_name, "uint64") == 0 || strcmp(type_name, "long long") == 0) {
        return 8;
    }
    if (strcmp(type_name, "void") == 0) {
        return 0;
    }
    StructDef* sd = find_struct_def(type_name);
    if (sd != NULL) {
        return sd->total_size > 0 ? sd->total_size : 4;
    }
    return 4;
}

static int compute_expr_size(ASTNode* expr) {
    if (!expr) return 4;
    if (expr->type == AST_NUMBER || expr->type == AST_BOOLEAN || expr->type == AST_SIZEOF) {
        return 4;
    }
    if (expr->type == AST_FLOAT_LITERAL) {
        return expr->is_float ? 4 : 8;
    }
    if (expr->type == AST_STRING) {
        return (int)strlen(expr->string_value) + 1;
    }
    if (expr->type == AST_IDENTIFIER) {
        Symbol* sym = find_symbol(expr->name);
        if (sym != NULL) {
            sym->is_used = 1;
            if (sym->is_array && sym->array_size > 0) {
                return sym->array_size * compute_type_size(sym->type_name);
            }
            return compute_type_size(sym->type_name);
        }
        GlobalVar* gv = find_global_var(expr->name);
        if (gv != NULL) {
            if (gv->is_array && gv->array_size > 0) {
                return gv->array_size * compute_type_size(gv->type_name);
            }
            return compute_type_size(gv->type_name);
        }
    }
    if (expr->type_name) {
        return compute_type_size(expr->type_name);
    }
    return 4;
}

static int get_param_or_var_size(ASTNode* node) {
    if (node == NULL) return (target_bits == 64) ? 8 : 4;
    StructDef* sd = find_struct_def(node->type_name);
    int is_arr = node->is_array;
    int arr_sz = node->array_size;
    if (is_arr && arr_sz > 0) {
        int elem_sz = compute_type_size(node->type_name);
        if (elem_sz <= 0) elem_sz = 1;
        return arr_sz * elem_sz;
    }
    if (sd != NULL) {
        return sd->total_size;
    }
    if (node->type_name && strstr(node->type_name, "string") != NULL && strchr(node->type_name, '*') == NULL) {
        if (node->type == AST_PARAM) {
            return (target_bits == 64) ? 8 : 4;
        } else {
            return 256;
        }
    }
    int var_size = 4;
    if (node->type_name) {
        if (strcmp(node->type_name, "double") == 0 ||
            strcmp(node->type_name, "int64") == 0 ||
            strcmp(node->type_name, "uint64") == 0 ||
            strcmp(node->type_name, "long long") == 0 ||
            (target_bits == 64 && (strcmp(node->type_name, "usize") == 0 || strstr(node->type_name, "*") != NULL))) {
            var_size = 8;
        }
    }
    return var_size;
}

static void scan_local_vars_sizes(ASTNode* node, int* current_offset) {
    while (node != NULL) {
        if (node->type == AST_VAR_DECLARATION) {
            if (!node->is_static) {
                int var_size = get_param_or_var_size(node);
                if (target_bits == 64 && var_size >= 8 && (*current_offset % 8) != 0) {
                    *current_offset += (8 - (*current_offset % 8));
                }
                *current_offset += var_size;
                if (node->is_stack_promoted && node->stack_promoted_size > 0) {
                    int bsz = node->stack_promoted_size;
                    if (target_bits == 64 && (bsz % 8) != 0) {
                        bsz += (8 - (bsz % 8));
                    }
                    *current_offset += bsz;
                }
            }
        } else if (node->type == AST_BLOCK) {
            scan_local_vars_sizes(node->statements, current_offset);
        } else if (node->type == AST_IF) {
            scan_local_vars_sizes(node->body, current_offset);
            if (node->else_branch) scan_local_vars_sizes(node->else_branch, current_offset);
        } else if (node->type == AST_WHILE) {
            scan_local_vars_sizes(node->body, current_offset);
        } else if (node->type == AST_FOR) {
            if (node->init_value) scan_local_vars_sizes(node->init_value, current_offset);
            scan_local_vars_sizes(node->body, current_offset);
        } else if (node->type == AST_DO_WHILE) {
            scan_local_vars_sizes(node->body, current_offset);
        } else if (node->type == AST_SWITCH) {
            ASTNode* c = node->body;
            while (c != NULL) {
                scan_local_vars_sizes(c->body, current_offset);
                c = c->next;
            }
        }
        node = node->next;
    }
}

#define MAX_INLINE_STACK 32
static const char* inline_call_stack[MAX_INLINE_STACK];
static int inline_call_stack_depth = 0;

static int is_in_inline_stack(const char* name) {
    if (!name) return 0;
    if (current_func_name && strcmp(current_func_name, name) == 0) return 1;
    for (int i = 0; i < inline_call_stack_depth; i++) {
        if (inline_call_stack[i] && strcmp(inline_call_stack[i], name) == 0) {
            return 1;
        }
    }
    return 0;
}

static int ast_contains_loops_or_calls(ASTNode* node, const char* func_name) {
    if (node == NULL) return 0;
    if (node->type == AST_FOR || node->type == AST_WHILE || node->type == AST_DO_WHILE) return 1;
    if (node->type == AST_CALL_EXPR && node->callee && node->callee->name && func_name) {
        if (strcmp(node->callee->name, func_name) == 0) return 1;
    }
    if (ast_contains_loops_or_calls(node->left, func_name)) return 1;
    if (ast_contains_loops_or_calls(node->right, func_name)) return 1;
    if (ast_contains_loops_or_calls(node->expr, func_name)) return 1;
    if (ast_contains_loops_or_calls(node->init_value, func_name)) return 1;
    if (ast_contains_loops_or_calls(node->update_expr, func_name)) return 1;
    if (ast_contains_loops_or_calls(node->return_value, func_name)) return 1;
    if (ast_contains_loops_or_calls(node->body, func_name)) return 1;
    if (ast_contains_loops_or_calls(node->else_branch, func_name)) return 1;
    if (ast_contains_loops_or_calls(node->statements, func_name)) return 1;
    if (ast_contains_loops_or_calls(node->args, func_name)) return 1;
    if (ast_contains_loops_or_calls(node->next, func_name)) return 1;
    return 0;
}

static int ast_has_any_calls(ASTNode* node) {
    if (node == NULL) return 0;
    if (node->type == AST_CALL_EXPR) return 1;
    if (ast_has_any_calls(node->left)) return 1;
    if (ast_has_any_calls(node->right)) return 1;
    if (ast_has_any_calls(node->expr)) return 1;
    if (ast_has_any_calls(node->init_value)) return 1;
    if (ast_has_any_calls(node->update_expr)) return 1;
    if (ast_has_any_calls(node->return_value)) return 1;
    if (ast_has_any_calls(node->body)) return 1;
    if (ast_has_any_calls(node->else_branch)) return 1;
    if (ast_has_any_calls(node->statements)) return 1;
    if (ast_has_any_calls(node->args)) return 1;
    if (ast_has_any_calls(node->next)) return 1;
    return 0;
}

static int should_inline_function(DeclaredFunc* df, int depth) {
    if (df == NULL || df->node == NULL || df->node->body == NULL) return 0;
    int max_depth = (generator_opt_level >= 2 ? 8 : 4);
    if (depth >= max_depth) return 0;
    if (is_in_inline_stack(df->name)) return 0;
    
    int is_trivial = 0;
    if (generator_opt_level >= 2) {
        ASTNode* stmts = df->node->body->statements;
        if (stmts != NULL && stmts->next == NULL &&
            (stmts->type == AST_RETURN_STATEMENT || stmts->type == AST_EXPR_STATEMENT) &&
            !ast_contains_loops_or_calls(df->node->body, df->name)) {
            is_trivial = 1;
        }
    }
    
    if (df->is_inline) {
        return !ast_contains_loops_or_calls(df->node->body, df->name);
    }
    return is_trivial;
}

static int compute_inlined_size(DeclaredFunc* df, int depth);

static void scan_inlines_size(ASTNode* node, int* total, int depth) {
    if (node == NULL || depth >= (generator_opt_level >= 2 ? 8 : 4)) return;
    if (node->type == AST_CALL_EXPR && node->callee && node->callee->name) {
        DeclaredFunc* df = find_declared_func(node->callee->name);
        if (should_inline_function(df, depth)) {
            *total += compute_inlined_size(df, depth + 1);
        }
    }
    scan_inlines_size(node->left, total, depth);
    scan_inlines_size(node->right, total, depth);
    scan_inlines_size(node->expr, total, depth);
    scan_inlines_size(node->init_value, total, depth);
    scan_inlines_size(node->update_expr, total, depth);
    scan_inlines_size(node->return_value, total, depth);
    scan_inlines_size(node->body, total, depth);
    scan_inlines_size(node->else_branch, total, depth);
    scan_inlines_size(node->statements, total, depth);
    scan_inlines_size(node->args, total, depth);
    scan_inlines_size(node->children, total, depth);
    scan_inlines_size(node->next, total, depth);
}

static int compute_inlined_size(DeclaredFunc* df, int depth) {
    if (depth >= (generator_opt_level >= 2 ? 8 : 4) || df == NULL || df->node == NULL || df->node->body == NULL) return 0;
    if (is_in_inline_stack(df->name)) return 0;
    if (ast_contains_loops_or_calls(df->node->body, df->name)) return 0;

    if (inline_call_stack_depth < MAX_INLINE_STACK) {
        inline_call_stack[inline_call_stack_depth++] = df->name;
    }
    int total = 0;
    ASTNode* p = df->node->params;
    while (p != NULL) {
        int psz = get_param_or_var_size(p);
        if (target_bits == 64 && psz >= 8 && (total % 8) != 0) {
            total += (8 - (total % 8));
        }
        total += psz;
        p = p->next;
    }
    scan_local_vars_sizes(df->node->body, &total);
    scan_inlines_size(df->node->body, &total, depth + 1);
    if (inline_call_stack_depth > 0) {
        inline_call_stack_depth--;
    }
    return total;
}

static void scan_inlines(ASTNode* node, int* current_offset, int depth) {
    if (node == NULL || depth >= (generator_opt_level >= 2 ? 8 : 4)) return;
    
    if (node->type == AST_CALL_EXPR && node->callee && node->callee->name) {
        DeclaredFunc* df = find_declared_func(node->callee->name);
        if (should_inline_function(df, depth)) {
            node->inline_slot_offset = *current_offset;
            int needed = compute_inlined_size(df, depth);
            *current_offset += needed;
        }
    }
    
    scan_inlines(node->left, current_offset, depth);
    scan_inlines(node->right, current_offset, depth);
    scan_inlines(node->expr, current_offset, depth);
    scan_inlines(node->init_value, current_offset, depth);
    scan_inlines(node->update_expr, current_offset, depth);
    scan_inlines(node->return_value, current_offset, depth);
    scan_inlines(node->body, current_offset, depth);
    scan_inlines(node->else_branch, current_offset, depth);
    scan_inlines(node->statements, current_offset, depth);
    scan_inlines(node->args, current_offset, depth);
    scan_inlines(node->children, current_offset, depth);
    scan_inlines(node->next, current_offset, depth);
}

static void add_inlined_local_symbols(ASTNode* node, int* slot_offset) {
    while (node != NULL) {
        if (node->type == AST_VAR_DECLARATION) {
            int sz = get_param_or_var_size(node);
            if (target_bits == 64 && sz >= 8 && (*slot_offset % 8) != 0) {
                *slot_offset += (8 - (*slot_offset % 8));
            }
            *slot_offset += sz;
            int is_str = (node->type_name && strstr(node->type_name, "string") && !strchr(node->type_name, '*')) ? 1 : 0;
            add_symbol(node->name, -(*slot_offset), 0, node->type_name, is_str, node->is_array, node->array_size, node->is_const, node->line, node->column);
        } else if (node->type == AST_TUPLE_VAR_DECL) {
            ASTNode* item = node->params;
            while (item) {
                int sz = (target_bits == 64) ? 8 : 4;
                if (item->type_name) {
                    int csz = compute_type_size(item->type_name);
                    if (csz > 0) sz = csz;
                }
                if (target_bits == 64 && sz >= 8 && (*slot_offset % 8) != 0) {
                    *slot_offset += (8 - (*slot_offset % 8));
                }
                *slot_offset += sz;
                add_symbol(item->name, -(*slot_offset), 0, item->type_name ? item->type_name : "int", 0, 0, 0, 0, item->line, item->column);
                item = item->next;
            }
        } else if (node->type == AST_BLOCK) {
            add_inlined_local_symbols(node->statements, slot_offset);
        } else if (node->type == AST_IF) {
            add_inlined_local_symbols(node->body, slot_offset);
            if (node->else_branch) add_inlined_local_symbols(node->else_branch, slot_offset);
        } else if (node->type == AST_WHILE) {
            add_inlined_local_symbols(node->body, slot_offset);
        } else if (node->type == AST_FOR) {
            if (node->init_value) add_inlined_local_symbols(node->init_value, slot_offset);
            add_inlined_local_symbols(node->body, slot_offset);
        } else if (node->type == AST_DO_WHILE) {
            add_inlined_local_symbols(node->body, slot_offset);
        } else if (node->type == AST_SWITCH) {
            ASTNode* c = node->body;
            while (c != NULL) {
                add_inlined_local_symbols(c->body, slot_offset);
                c = c->next;
            }
        }
        node = node->next;
    }
}

static void validate_function_call_args(const char* func_display_name,
                                        const char* scope_name,
                                        DeclaredFunc* df,
                                        int arg_count,
                                        ASTNode* call_node) {
    if (df == NULL || df->node == NULL) return;
    
    int expected_params = 0;
    int is_var = 0;
    ASTNode* p = df->node->params;
    
    // Si el primer parámetro es 'this' (método de clase), se omite para la llamada del usuario
    if (p != NULL && p->name != NULL && strcmp(p->name, "this") == 0) {
        p = p->next;
    }
    
    while (p != NULL) {
        if ((p->name && strcmp(p->name, "...") == 0) ||
            (p->type_name && strcmp(p->type_name, "...") == 0)) {
            is_var = 1;
            break;
        }
        expected_params++;
        p = p->next;
    }
    
    // Funciones estándar conocidas que son variádicas
    if (func_display_name != NULL) {
        if (strcmp(func_display_name, "fundamental::printf") == 0 ||
            strcmp(func_display_name, "printf") == 0 ||
            strcmp(func_display_name, "sprintf") == 0 ||
            strcmp(func_display_name, "snprintf") == 0 ||
            strcmp(func_display_name, "fprintf") == 0 ||
            strcmp(func_display_name, "scanf") == 0 ||
            strcmp(func_display_name, "sscanf") == 0) {
            is_var = 1;
            if (expected_params == 0) expected_params = 1;
        }
    }
    
    int line = call_node ? call_node->line : 1;
    int col = (call_node && call_node->column > 0) ? call_node->column : 1;
    int tlen = func_display_name ? (int)strlen(func_display_name) : 1;
    
    if (is_var) {
        if (arg_count < expected_params) {
            char msg[512];
            if (scope_name && strlen(scope_name) > 0) {
                snprintf(msg, sizeof(msg),
                         "el método '%s' de la clase '%s' espera al menos %d argumento(s), pero se proporcionaron %d",
                         func_display_name ? func_display_name : "anónimo",
                         scope_name, expected_params, arg_count);
            } else {
                snprintf(msg, sizeof(msg),
                         "la función '%s' espera al menos %d argumento(s), pero se proporcionaron %d",
                         func_display_name ? func_display_name : "anónima",
                         expected_params, arg_count);
            }
            diag_error(generator_current_filename, generator_current_source,
                       line, col, tlen, msg,
                       "proporcione los argumentos requeridos para invocar la función");
            exit(1);
        }
    } else {
        if (arg_count != expected_params) {
            char msg[512];
            char sugg[256];
            if (scope_name && strlen(scope_name) > 0) {
                snprintf(msg, sizeof(msg),
                         "el método '%s' de la clase '%s' espera %d argumento(s), pero se proporcionaron %d",
                         func_display_name ? func_display_name : "anónimo",
                         scope_name, expected_params, arg_count);
            } else {
                snprintf(msg, sizeof(msg),
                         "la función '%s' espera %d argumento(s), pero se proporcionaron %d",
                         func_display_name ? func_display_name : "anónima",
                         expected_params, arg_count);
            }
            snprintf(sugg, sizeof(sugg),
                     arg_count < expected_params ?
                     "faltan argumentos; verifique la firma declarada" :
                     "demasiados argumentos; verifique la firma declarada");
            diag_error(generator_current_filename, generator_current_source,
                       line, col, tlen, msg, sugg);
            exit(1);
        }
    }
}

static void generate_call(ASTNode* node, FILE* out) {
    // Recopilar argumentos
    ASTNode* arg_array[64];
    int arg_count = 0;
    ASTNode* curr_arg = node->args;
    while (curr_arg != NULL && arg_count < 64) {
        arg_array[arg_count++] = curr_arg;
        curr_arg = curr_arg->next;
    }
    
    // 0. Llamada a método de objeto: obj.metodo(args) o ptr->metodo(args)
    if (node->callee != NULL && node->callee->type == AST_MEMBER_EXPR) {
        ASTNode* obj_expr = node->callee->left;
        char* method_name = node->callee->name;
        char class_name[256] = {0};
        int is_obj_ptr = 0;
        Symbol* obj_sym = NULL;

        if (obj_expr->type == AST_IDENTIFIER || obj_expr->type == AST_THIS) {
            obj_sym = find_symbol(obj_expr->name);
            if (obj_sym != NULL && obj_sym->type_name != NULL) {
                obj_sym->is_used = 1;
                strcpy(class_name, obj_sym->type_name);
                if (strchr(class_name, '*') != NULL) {
                    is_obj_ptr = 1;
                    char* star = strchr(class_name, '*');
                    if (star) *star = '\0';
                }
            } else {
                GlobalVar* gv = find_global_var(obj_expr->name);
                if (gv != NULL && gv->type_name != NULL) {
                    strcpy(class_name, gv->type_name);
                    if (strchr(class_name, '*') != NULL) {
                        is_obj_ptr = 1;
                        char* star = strchr(class_name, '*');
                        if (star) *star = '\0';
                    }
                }
            }
        } else if (obj_expr->type == AST_UNARY_EXPR && obj_expr->op == '*') {
            if (obj_expr->left->type == AST_IDENTIFIER || obj_expr->left->type == AST_THIS) {
                obj_sym = find_symbol(obj_expr->left->name);
                if (obj_sym != NULL && obj_sym->type_name != NULL) {
                    obj_sym->is_used = 1;
                    strcpy(class_name, obj_sym->type_name);
                    char* star = strchr(class_name, '*');
                    if (star) *star = '\0';
                    is_obj_ptr = 1;
                } else {
                    GlobalVar* gv = find_global_var(obj_expr->left->name);
                    if (gv != NULL && gv->type_name != NULL) {
                        strcpy(class_name, gv->type_name);
                        char* star = strchr(class_name, '*');
                        if (star) *star = '\0';
                        is_obj_ptr = 1;
                    }
                }
            }
        }

        while (strlen(class_name) > 0 && class_name[strlen(class_name)-1] == ' ') {
            class_name[strlen(class_name)-1] = '\0';
        }

        StructDef* sd = find_struct_def(class_name);
        int vtable_slot = -1;
        if (sd != NULL && sd->is_polymorphic) {
            for (int i = 0; i < sd->vtable_count; i++) {
                if (strcmp(sd->vtable_methods[i], method_name) == 0) {
                    vtable_slot = i;
                    break;
                }
            }
        }

        int is_devirtualized = 0;
        char concrete_class[256] = {0};
        if (!is_obj_ptr) {
            if (sd != NULL) {
                strcpy(concrete_class, sd->name);
                is_devirtualized = 1;
            }
        } else if (obj_sym != NULL && obj_sym->concrete_type != NULL) {
            strcpy(concrete_class, obj_sym->concrete_type);
            is_devirtualized = 1;
        }

        DeclaredFunc* df = NULL;
        if (is_devirtualized && strlen(concrete_class) > 0) {
            df = find_exact_declared_function(method_name, concrete_class);
            StructDef* search_sd = find_struct_def(concrete_class);
            while (df == NULL && search_sd != NULL && search_sd->base_class != NULL) {
                search_sd = find_struct_def(search_sd->base_class);
                if (search_sd != NULL) {
                    df = find_exact_declared_function(method_name, search_sd->name);
                }
            }
        }
        if (df == NULL && sd != NULL) {
            df = find_exact_declared_function(method_name, sd->name);
            StructDef* search_sd = sd;
            while (df == NULL && search_sd != NULL && search_sd->base_class != NULL) {
                search_sd = find_struct_def(search_sd->base_class);
                if (search_sd != NULL) {
                    df = find_exact_declared_function(method_name, search_sd->name);
                }
            }
        }

        if (df != NULL) {
            validate_function_call_args(method_name, df->namespace_prefix ? df->namespace_prefix : class_name, df, arg_count, node);
            if (df->node != NULL) {
                if (df->node->access_level == ACCESS_PRIVATE) {
                    if (current_func_namespace == NULL || strcmp(current_func_namespace, df->namespace_prefix) != 0) {
                        printf("Error semántico: el método '%s' de la clase '%s' es privado en la línea %d\n", method_name, df->namespace_prefix, node->line);
                        exit(1);
                    }
                } else if (df->node->access_level == ACCESS_PROTECTED) {
                    int allowed = 0;
                    if (current_func_namespace != NULL) {
                        if (strcmp(current_func_namespace, df->namespace_prefix) == 0) allowed = 1;
                        else {
                            StructDef* cur_sd = find_struct_def(current_func_namespace);
                            if (cur_sd && cur_sd->base_class && strcmp(cur_sd->base_class, df->namespace_prefix) == 0) {
                                allowed = 1;
                            }
                        }
                    }
                    if (!allowed) {
                        printf("Error semántico: el método '%s' de la clase '%s' es protegido en la línea %d\n", method_name, df->namespace_prefix, node->line);
                        exit(1);
                    }
                }
            }

            char asm_call[512];
            char clean_mname[256];
            int n_idx = 0;
            for (int i = 0; df->name[i] != '\0' && n_idx < 250; i++) {
                if (df->name[i] == '~') {
                    clean_mname[n_idx++] = 'd';
                    clean_mname[n_idx++] = 't';
                    clean_mname[n_idx++] = 'o';
                    clean_mname[n_idx++] = 'r';
                    clean_mname[n_idx++] = '_';
                } else {
                    clean_mname[n_idx++] = df->name[i];
                }
            }
            clean_mname[n_idx] = '\0';
            #if defined(__linux__) || defined(__ELF__)
            sprintf(asm_call, "%s_%s", df->namespace_prefix, clean_mname);
#else
            if (target_bits == 64) {
                sprintf(asm_call, "%s_%s", df->namespace_prefix, clean_mname);
            } else {
                sprintf(asm_call, "_%s_%s", df->namespace_prefix, clean_mname);
            }
#endif

            if (target_bits == 64) {
                for (int i = 0; i < arg_count; i++) {
                    generate_expression(arg_array[i], out);
                    fprintf(out, "    pushq %%rax\n");
                }
                if (is_obj_ptr) {
                    if (obj_sym != NULL) {
                        if (obj_sym->assigned_reg != 0) {
                            fprintf(out, "    movq %s, %%rax\n", callee_reg_names_64[obj_sym->assigned_reg]);
                        } else if (obj_sym->is_static && obj_sym->asm_name != NULL) {
                            fprintf(out, "    movq %s(%%rip), %%rax\n", obj_sym->asm_name);
                        } else {
                            fprintf(out, "    movq %d(%%rbp), %%rax\n", obj_sym->stack_offset);
                        }
                    } else {
                        ASTNode* ptr_node = (obj_expr->type == AST_UNARY_EXPR && obj_expr->op == '*') ? obj_expr->left : obj_expr;
                        GlobalVar* gv = (ptr_node->type == AST_IDENTIFIER) ? find_global_var(ptr_node->name) : NULL;
                        if (gv != NULL) {
                            fprintf(out, "    movq %s(%%rip), %%rax\n", gv->asm_name);
                        } else {
                            generate_expression(ptr_node, out);
                        }
                    }
                } else {
                    if (obj_sym != NULL) {
                        if (obj_sym->is_static && obj_sym->asm_name != NULL) {
                            fprintf(out, "    leaq %s(%%rip), %%rax\n", obj_sym->asm_name);
                        } else {
                            fprintf(out, "    leaq %d(%%rbp), %%rax\n", obj_sym->stack_offset);
                        }
                    } else {
                        GlobalVar* gv = (obj_expr->type == AST_IDENTIFIER) ? find_global_var(obj_expr->name) : NULL;
                        if (gv != NULL) {
                            fprintf(out, "    leaq %s(%%rip), %%rax\n", gv->asm_name);
                        } else {
                            generate_expression(obj_expr, out);
                        }
                    }
                }
                fprintf(out, "    pushq %%rax\n"); // this on top of stack

                int total_args = arg_count + 1;
#ifdef _WIN32
                fprintf(out, "    popq %%rcx\n");
                if (arg_count >= 1) fprintf(out, "    popq %%rdx\n");
                if (arg_count >= 2) fprintf(out, "    popq %%r8\n");
                if (arg_count >= 3) fprintf(out, "    popq %%r9\n");
                int extra = (total_args > 4 ? total_args - 4 : 0);
                int alloc = 32 + extra * 8;
                if (alloc % 16 != 0) alloc += (16 - (alloc % 16));
                fprintf(out, "    subq $%d, %%rsp\n", alloc);
                if (vtable_slot >= 0 && !is_devirtualized) {
                    fprintf(out, "    # Dynamic Dispatch vía VTable (slot %d: %s)\n", vtable_slot, method_name);
                    fprintf(out, "    movq 0(%%rcx), %%rax\n");
                    fprintf(out, "    call *(%d)(%%rax)\n", vtable_slot * 8);
                } else {
                    if (is_devirtualized && vtable_slot >= 0) {
                        fprintf(out, "    # Devirtualización Estática a %s (costo indirecto 0 ns)\n", asm_call);
                    }
                    fprintf(out, "    call %s\n", asm_call);
                }
                fprintf(out, "    addq $%d, %%rsp\n", alloc);
#else
                fprintf(out, "    popq %%rdi\n");
                if (arg_count >= 1) fprintf(out, "    popq %%rsi\n");
                if (arg_count >= 2) fprintf(out, "    popq %%rdx\n");
                if (arg_count >= 3) fprintf(out, "    popq %%rcx\n");
                if (arg_count >= 4) fprintf(out, "    popq %%r8\n");
                if (arg_count >= 5) fprintf(out, "    popq %%r9\n");
                if (vtable_slot >= 0 && !is_devirtualized) {
                    fprintf(out, "    # Dynamic Dispatch vía VTable (slot %d: %s)\n", vtable_slot, method_name);
                    fprintf(out, "    movq 0(%%rdi), %%rax\n");
                    fprintf(out, "    call *(%d)(%%rax)\n", vtable_slot * 8);
                } else {
                    if (is_devirtualized && vtable_slot >= 0) {
                        fprintf(out, "    # Devirtualización Estática a %s (costo indirecto 0 ns)\n", asm_call);
                    }
                    fprintf(out, "    xorq %%rax, %%rax\n");
                    fprintf(out, "    call %s\n", asm_call);
                }
#endif
                return;
            } else {
                for (int i = arg_count - 1; i >= 0; i--) {
                    push_arg_efficiently(arg_array[i], out);
                }

                if (is_obj_ptr) {
                    if (obj_sym != NULL) {
                        if (obj_sym->is_static && obj_sym->asm_name != NULL) {
                            fprintf(out, "    pushl %s\n", obj_sym->asm_name);
                        } else {
                            fprintf(out, "    pushl %d(%%ebp)\n", obj_sym->stack_offset);
                        }
                    } else {
                        ASTNode* ptr_node = (obj_expr->type == AST_UNARY_EXPR && obj_expr->op == '*') ? obj_expr->left : obj_expr;
                        GlobalVar* gv = (ptr_node->type == AST_IDENTIFIER) ? find_global_var(ptr_node->name) : NULL;
                        if (gv != NULL) {
                            fprintf(out, "    pushl %s\n", gv->asm_name);
                        } else {
                            generate_expression(ptr_node, out);
                            fprintf(out, "    pushl %%eax\n");
                        }
                    }
                } else {
                    if (obj_sym != NULL) {
                        if (obj_sym->is_static && obj_sym->asm_name != NULL) {
                            fprintf(out, "    leal %s, %%eax\n", obj_sym->asm_name);
                        } else {
                            fprintf(out, "    leal %d(%%ebp), %%eax\n", obj_sym->stack_offset);
                        }
                        fprintf(out, "    pushl %%eax\n");
                    } else {
                        GlobalVar* gv = (obj_expr->type == AST_IDENTIFIER) ? find_global_var(obj_expr->name) : NULL;
                        if (gv != NULL) {
                            fprintf(out, "    leal %s, %%eax\n", gv->asm_name);
                            fprintf(out, "    pushl %%eax\n");
                        } else {
                            generate_expression(obj_expr, out);
                            fprintf(out, "    pushl %%eax\n");
                        }
                    }
                }

                if (vtable_slot >= 0 && !is_devirtualized) {
                    fprintf(out, "    # Dynamic Dispatch vía VTable (slot %d: %s)\n", vtable_slot, method_name);
                    fprintf(out, "    movl (%%esp), %%eax\n");
                    fprintf(out, "    movl 0(%%eax), %%eax\n");
                    fprintf(out, "    call *(%d)(%%eax)\n", vtable_slot * 4);
                } else {
                    if (is_devirtualized && vtable_slot >= 0) {
                        fprintf(out, "    # Devirtualización Estática a %s (costo indirecto 0 ns)\n", asm_call);
                    }
                    fprintf(out, "    call %s\n", asm_call);
                }
                fprintf(out, "    addl $%d, %%esp\n", (arg_count + 1) * 4);
                return;
            }
        }
    }
    
    if (node->callee == NULL || node->callee->name == NULL) {
        return;
    }
    char* target_func = node->callee->name;

    if (strcmp(target_func, "free") == 0 || strcmp(target_func, "fundamental::free") == 0) {
        if (arg_count == 1 && arg_array[0]->type == AST_IDENTIFIER) {
            Symbol* sym = find_symbol(arg_array[0]->name);
            if (sym != NULL && sym->is_stack_promoted) {
                fprintf(out, "    # escape analysis: free(%s) omitido (buffer promovido al stack)\n", sym->name);
                if (target_bits == 64) fprintf(out, "    xorq %%rax, %%rax\n");
                else fprintf(out, "    xorl %%eax, %%eax\n");
                return;
            }
        }
    }

    // CPU Hardware Intrinsics
    if (strcmp(target_func, "__builtin_popcount") == 0) {
        if (arg_count >= 1) {
            generate_expression(arg_array[0], out);
            fprintf(out, "    popcntl %%eax, %%eax\n");
            return;
        }
    }
    if (strcmp(target_func, "__builtin_bswap32") == 0) {
        if (arg_count >= 1) {
            generate_expression(arg_array[0], out);
            fprintf(out, "    bswapl %%eax\n");
            return;
        }
    }
    if (strcmp(target_func, "__builtin_bswap64") == 0) {
        if (arg_count >= 1) {
            generate_expression(arg_array[0], out);
            fprintf(out, "    bswapq %%rax\n");
            return;
        }
    }
    if (strcmp(target_func, "__builtin_clz") == 0) {
        if (arg_count >= 1) {
            generate_expression(arg_array[0], out);
            fprintf(out, "    bsrl %%eax, %%edx\n");
            fprintf(out, "    movl $31, %%eax\n");
            fprintf(out, "    subl %%edx, %%eax\n");
            return;
        }
    }
    if (strcmp(target_func, "__builtin_ctz") == 0) {
        if (arg_count >= 1) {
            generate_expression(arg_array[0], out);
            fprintf(out, "    bsfl %%eax, %%eax\n");
            return;
        }
    }
    if (strcmp(target_func, "__builtin_sqrt") == 0 || strcmp(target_func, "sqrt") == 0) {
        if (arg_count >= 1) {
            generate_expression(arg_array[0], out);
            if (!is_any_float_expr(arg_array[0])) {
                fprintf(out, "    cvtsi2sd %%eax, %%xmm0\n");
            } else if (!is_double_expr(arg_array[0])) {
                fprintf(out, "    cvtss2sd %%xmm0, %%xmm0\n");
            }
            fprintf(out, "    sqrtsd %%xmm0, %%xmm0\n");
            return;
        }
    }
    if (strcmp(target_func, "__builtin_prefetch") == 0) {
        if (arg_count >= 1) {
            generate_expression(arg_array[0], out);
            if (target_bits == 64) {
                fprintf(out, "    prefetcht0 (%%rax)\n");
            } else {
                fprintf(out, "    prefetcht0 (%%eax)\n");
            }
            return;
        }
    }
    if (strcmp(target_func, "__builtin_expect") == 0) {
        if (arg_count >= 1) {
            generate_expression(arg_array[0], out);
            return;
        }
    }
    if (strcmp(target_func, "likely") == 0 || strcmp(target_func, "unlikely") == 0) {
        if (arg_count >= 1) {
            generate_expression(arg_array[0], out);
            return;
        }
    }

    // SIMD 128-bit Intrinsics: Operaciones vectoriales enteros y flotantes (SSE2/AVX)
    if (strcmp(target_func, "__builtin_simd_vec4_add") == 0 || strcmp(target_func, "__builtin_simd_add4") == 0) {
        if (arg_count >= 3) {
            generate_expression(arg_array[0], out);
            if (target_bits == 64) fprintf(out, "    pushq %%rax\n");
            else fprintf(out, "    pushl %%eax\n");
            generate_expression(arg_array[1], out);
            if (target_bits == 64) fprintf(out, "    pushq %%rax\n");
            else fprintf(out, "    pushl %%eax\n");
            generate_expression(arg_array[2], out);
            if (target_bits == 64) {
                fprintf(out, "    popq %%rdx\n");
                fprintf(out, "    popq %%rcx\n");
                fprintf(out, "    movdqu (%%rdx), %%xmm0\n");
                fprintf(out, "    movdqu (%%rax), %%xmm1\n");
                fprintf(out, "    paddd %%xmm1, %%xmm0\n");
                fprintf(out, "    movdqu %%xmm0, (%%rcx)\n");
            } else {
                fprintf(out, "    popl %%edx\n");
                fprintf(out, "    popl %%ecx\n");
                fprintf(out, "    movdqu (%%edx), %%xmm0\n");
                fprintf(out, "    movdqu (%%eax), %%xmm1\n");
                fprintf(out, "    paddd %%xmm1, %%xmm0\n");
                fprintf(out, "    movdqu %%xmm0, (%%ecx)\n");
            }
            return;
        }
    }
    if (strcmp(target_func, "__builtin_simd_vec4_sub") == 0 || strcmp(target_func, "__builtin_simd_sub4") == 0) {
        if (arg_count >= 3) {
            generate_expression(arg_array[0], out);
            if (target_bits == 64) fprintf(out, "    pushq %%rax\n");
            else fprintf(out, "    pushl %%eax\n");
            generate_expression(arg_array[1], out);
            if (target_bits == 64) fprintf(out, "    pushq %%rax\n");
            else fprintf(out, "    pushl %%eax\n");
            generate_expression(arg_array[2], out);
            if (target_bits == 64) {
                fprintf(out, "    popq %%rdx\n");
                fprintf(out, "    popq %%rcx\n");
                fprintf(out, "    movdqu (%%rdx), %%xmm0\n");
                fprintf(out, "    movdqu (%%rax), %%xmm1\n");
                fprintf(out, "    psubd %%xmm1, %%xmm0\n");
                fprintf(out, "    movdqu %%xmm0, (%%rcx)\n");
            } else {
                fprintf(out, "    popl %%edx\n");
                fprintf(out, "    popl %%ecx\n");
                fprintf(out, "    movdqu (%%edx), %%xmm0\n");
                fprintf(out, "    movdqu (%%eax), %%xmm1\n");
                fprintf(out, "    psubd %%xmm1, %%xmm0\n");
                fprintf(out, "    movdqu %%xmm0, (%%ecx)\n");
            }
            return;
        }
    }
    if (strcmp(target_func, "__builtin_simd_vec4_mul") == 0 || strcmp(target_func, "__builtin_simd_mul4") == 0) {
        if (arg_count >= 3) {
            generate_expression(arg_array[0], out);
            if (target_bits == 64) fprintf(out, "    pushq %%rax\n");
            else fprintf(out, "    pushl %%eax\n");
            generate_expression(arg_array[1], out);
            if (target_bits == 64) fprintf(out, "    pushq %%rax\n");
            else fprintf(out, "    pushl %%eax\n");
            generate_expression(arg_array[2], out);
            if (target_bits == 64) {
                fprintf(out, "    popq %%rdx\n");
                fprintf(out, "    popq %%rcx\n");
                fprintf(out, "    movdqu (%%rdx), %%xmm0\n");
                fprintf(out, "    movdqu (%%rax), %%xmm1\n");
                fprintf(out, "    pmulld %%xmm1, %%xmm0\n");
                fprintf(out, "    movdqu %%xmm0, (%%rcx)\n");
            } else {
                fprintf(out, "    popl %%edx\n");
                fprintf(out, "    popl %%ecx\n");
                fprintf(out, "    movdqu (%%edx), %%xmm0\n");
                fprintf(out, "    movdqu (%%eax), %%xmm1\n");
                fprintf(out, "    pmulld %%xmm1, %%xmm0\n");
                fprintf(out, "    movdqu %%xmm0, (%%ecx)\n");
            }
            return;
        }
    }
    if (strcmp(target_func, "__builtin_simd_vec4_add_f32") == 0 || strcmp(target_func, "__builtin_simd_add4f") == 0) {
        if (arg_count >= 3) {
            generate_expression(arg_array[0], out);
            if (target_bits == 64) fprintf(out, "    pushq %%rax\n");
            else fprintf(out, "    pushl %%eax\n");
            generate_expression(arg_array[1], out);
            if (target_bits == 64) fprintf(out, "    pushq %%rax\n");
            else fprintf(out, "    pushl %%eax\n");
            generate_expression(arg_array[2], out);
            if (target_bits == 64) {
                fprintf(out, "    popq %%rdx\n");
                fprintf(out, "    popq %%rcx\n");
                fprintf(out, "    movups (%%rdx), %%xmm0\n");
                fprintf(out, "    movups (%%rax), %%xmm1\n");
                fprintf(out, "    addps %%xmm1, %%xmm0\n");
                fprintf(out, "    movups %%xmm0, (%%rcx)\n");
            } else {
                fprintf(out, "    popl %%edx\n");
                fprintf(out, "    popl %%ecx\n");
                fprintf(out, "    movups (%%edx), %%xmm0\n");
                fprintf(out, "    movups (%%eax), %%xmm1\n");
                fprintf(out, "    addps %%xmm1, %%xmm0\n");
                fprintf(out, "    movups %%xmm0, (%%ecx)\n");
            }
            return;
        }
    }
    if (strcmp(target_func, "__builtin_simd_vec4_sub_f32") == 0 || strcmp(target_func, "__builtin_simd_sub4f") == 0) {
        if (arg_count >= 3) {
            generate_expression(arg_array[0], out);
            if (target_bits == 64) fprintf(out, "    pushq %%rax\n");
            else fprintf(out, "    pushl %%eax\n");
            generate_expression(arg_array[1], out);
            if (target_bits == 64) fprintf(out, "    pushq %%rax\n");
            else fprintf(out, "    pushl %%eax\n");
            generate_expression(arg_array[2], out);
            if (target_bits == 64) {
                fprintf(out, "    popq %%rdx\n");
                fprintf(out, "    popq %%rcx\n");
                fprintf(out, "    movups (%%rdx), %%xmm0\n");
                fprintf(out, "    movups (%%rax), %%xmm1\n");
                fprintf(out, "    subps %%xmm1, %%xmm0\n");
                fprintf(out, "    movups %%xmm0, (%%rcx)\n");
            } else {
                fprintf(out, "    popl %%edx\n");
                fprintf(out, "    popl %%ecx\n");
                fprintf(out, "    movups (%%edx), %%xmm0\n");
                fprintf(out, "    movups (%%eax), %%xmm1\n");
                fprintf(out, "    subps %%xmm1, %%xmm0\n");
                fprintf(out, "    movups %%xmm0, (%%ecx)\n");
            }
            return;
        }
    }
    if (strcmp(target_func, "__builtin_simd_vec4_mul_f32") == 0 || strcmp(target_func, "__builtin_simd_mul4f") == 0) {
        if (arg_count >= 3) {
            generate_expression(arg_array[0], out);
            if (target_bits == 64) fprintf(out, "    pushq %%rax\n");
            else fprintf(out, "    pushl %%eax\n");
            generate_expression(arg_array[1], out);
            if (target_bits == 64) fprintf(out, "    pushq %%rax\n");
            else fprintf(out, "    pushl %%eax\n");
            generate_expression(arg_array[2], out);
            if (target_bits == 64) {
                fprintf(out, "    popq %%rdx\n");
                fprintf(out, "    popq %%rcx\n");
                fprintf(out, "    movups (%%rdx), %%xmm0\n");
                fprintf(out, "    movups (%%rax), %%xmm1\n");
                fprintf(out, "    mulps %%xmm1, %%xmm0\n");
                fprintf(out, "    movups %%xmm0, (%%rcx)\n");
            } else {
                fprintf(out, "    popl %%edx\n");
                fprintf(out, "    popl %%ecx\n");
                fprintf(out, "    movups (%%edx), %%xmm0\n");
                fprintf(out, "    movups (%%eax), %%xmm1\n");
                fprintf(out, "    mulps %%xmm1, %%xmm0\n");
                fprintf(out, "    movups %%xmm0, (%%ecx)\n");
            }
            return;
        }
    }
    
    // 1. Manejo nativo e independiente de fundamental::print y fundamental::println
    int is_print = (strcmp(target_func, "fundamental::print") == 0 || strcmp(target_func, "print") == 0);
    int is_println = (strcmp(target_func, "fundamental::println") == 0 || strcmp(target_func, "println") == 0);
    
    if (is_print || is_println) {
        if (arg_count == 0) {
            if (is_println) {
                if (target_bits == 64) {
#ifdef _WIN32
                    fprintf(out, "    subq $32, %%rsp\n");
                    fprintf(out, "    call fundamental_println_empty\n");
                    fprintf(out, "    addq $32, %%rsp\n");
#else
                    fprintf(out, "    call fundamental_println_empty\n");
#endif
                } else {
#if defined(__linux__) || defined(__ELF__)
                    fprintf(out, "    call fundamental_println_empty\n");
#else
                    fprintf(out, "    call _fundamental_println_empty\n");
#endif
                }
            }
            return;
        }
        for (int i = 0; i < arg_count; i++) {
            if (arg_array[i]->type == AST_INTERPOLATED_STRING) {
                ASTNode* part = arg_array[i]->children;
                while (part) {
                    if (is_any_float_expr(part)) {
                        generate_expression(part, out);
                        if (is_float_expr(part) && !is_double_expr(part)) {
                            fprintf(out, "    cvtss2sd %%xmm0, %%xmm0\n");
                        }
                        if (target_bits == 64) {
#ifdef _WIN32
                            fprintf(out, "    subq $32, %%rsp\n");
                            fprintf(out, "    call fundamental_print_float\n");
                            fprintf(out, "    addq $32, %%rsp\n");
#else
                            fprintf(out, "    call fundamental_print_float\n");
#endif
                        } else {
                            fprintf(out, "    subl $8, %%esp\n");
                            fprintf(out, "    movsd %%xmm0, (%%esp)\n");
#if defined(__linux__) || defined(__ELF__)
                            fprintf(out, "    call fundamental_print_float\n");
#else
                            fprintf(out, "    call _fundamental_print_float\n");
#endif
                            fprintf(out, "    addl $8, %%esp\n");
                        }
                    } else if (is_string_expression(part) || part->type == AST_STRING) {
                        if (target_bits == 64) {
#ifdef _WIN32
                            generate_expression(part, out);
                            fprintf(out, "    movq %%rax, %%rcx\n");
                            fprintf(out, "    subq $32, %%rsp\n");
                            fprintf(out, "    call fundamental_print_str\n");
                            fprintf(out, "    addq $32, %%rsp\n");
#else
                            generate_expression(part, out);
                            fprintf(out, "    movq %%rax, %%rdi\n");
                            fprintf(out, "    call fundamental_print_str\n");
#endif
                        } else {
                            push_arg_efficiently(part, out);
#if defined(__linux__) || defined(__ELF__)
                            fprintf(out, "    call fundamental_print_str\n");
#else
                            fprintf(out, "    call _fundamental_print_str\n");
#endif
                            fprintf(out, "    addl $4, %%esp\n");
                        }
                    } else {
                        if (target_bits == 64) {
#ifdef _WIN32
                            generate_expression(part, out);
                            fprintf(out, "    movq %%rax, %%rcx\n");
                            fprintf(out, "    subq $32, %%rsp\n");
                            fprintf(out, "    call fundamental_print_int\n");
                            fprintf(out, "    addq $32, %%rsp\n");
#else
                            generate_expression(part, out);
                            fprintf(out, "    movq %%rax, %%rdi\n");
                            fprintf(out, "    call fundamental_print_int\n");
#endif
                        } else {
                            push_arg_efficiently(part, out);
#if defined(__linux__) || defined(__ELF__)
                            fprintf(out, "    call fundamental_print_int\n");
#else
                            fprintf(out, "    call _fundamental_print_int\n");
#endif
                            fprintf(out, "    addl $4, %%esp\n");
                        }
                    }
                    part = part->next;
                }
                continue;
            }

            if (is_any_float_expr(arg_array[i])) {
                generate_expression(arg_array[i], out);
                if (is_float_expr(arg_array[i]) && !is_double_expr(arg_array[i])) {
                    fprintf(out, "    cvtss2sd %%xmm0, %%xmm0\n");
                }
                if (target_bits == 64) {
#ifdef _WIN32
                    fprintf(out, "    subq $32, %%rsp\n");
                    fprintf(out, "    call fundamental_print_float\n");
                    fprintf(out, "    addq $32, %%rsp\n");
#else
                    fprintf(out, "    call fundamental_print_float\n");
#endif
                } else {
                    fprintf(out, "    subl $8, %%esp\n");
                    fprintf(out, "    movsd %%xmm0, (%%esp)\n");
#if defined(__linux__) || defined(__ELF__)
                    fprintf(out, "    call fundamental_print_float\n");
#else
                    fprintf(out, "    call _fundamental_print_float\n");
#endif
                    fprintf(out, "    addl $8, %%esp\n");
                }
            } else if (is_string_expression(arg_array[i]) || arg_array[i]->type == AST_STRING) {
                if (target_bits == 64) {
#ifdef _WIN32
                    generate_expression(arg_array[i], out);
                    fprintf(out, "    movq %%rax, %%rcx\n");
                    fprintf(out, "    subq $32, %%rsp\n");
                    fprintf(out, "    call fundamental_print_str\n");
                    fprintf(out, "    addq $32, %%rsp\n");
#else
                    generate_expression(arg_array[i], out);
                    fprintf(out, "    movq %%rax, %%rdi\n");
                    fprintf(out, "    call fundamental_print_str\n");
#endif
                } else {
                    push_arg_efficiently(arg_array[i], out);
#if defined(__linux__) || defined(__ELF__)
                    fprintf(out, "    call fundamental_print_str\n");
#else
                    fprintf(out, "    call _fundamental_print_str\n");
#endif
                    fprintf(out, "    addl $4, %%esp\n");
                }
            } else {
                if (target_bits == 64) {
#ifdef _WIN32
                    generate_expression(arg_array[i], out);
                    fprintf(out, "    movq %%rax, %%rcx\n");
                    fprintf(out, "    subq $32, %%rsp\n");
                    fprintf(out, "    call fundamental_print_int\n");
                    fprintf(out, "    addq $32, %%rsp\n");
#else
                    generate_expression(arg_array[i], out);
                    fprintf(out, "    movq %%rax, %%rdi\n");
                    fprintf(out, "    call fundamental_print_int\n");
#endif
                } else {
                    push_arg_efficiently(arg_array[i], out);
#if defined(__linux__) || defined(__ELF__)
                    fprintf(out, "    call fundamental_print_int\n");
#else
                    fprintf(out, "    call _fundamental_print_int\n");
#endif
                    fprintf(out, "    addl $4, %%esp\n");
                }
            }
        }
        if (is_println) {
            if (target_bits == 64) {
#ifdef _WIN32
                fprintf(out, "    subq $32, %%rsp\n");
                fprintf(out, "    call fundamental_println_empty\n");
                fprintf(out, "    addq $32, %%rsp\n");
#else
                fprintf(out, "    call fundamental_println_empty\n");
#endif
            } else {
#if defined(__linux__) || defined(__ELF__)
                fprintf(out, "    call fundamental_println_empty\n");
#else
                fprintf(out, "    call _fundamental_println_empty\n");
#endif
            }
        }
        return;
    }
    
    // 2. Manejo nativo e independiente de fundamental::scanf, fundamental::read y stdints
    if (strcmp(target_func, "fundamental::scanf") == 0 || strcmp(target_func, "scanf") == 0 ||
        strcmp(target_func, "fundamental::read") == 0 || strcmp(target_func, "read") == 0 ||
        strcmp(target_func, "fundamental::stdints") == 0 || strcmp(target_func, "stdints") == 0) {
        if (arg_count > 0) {
            ASTNode* target_arg = arg_array[0];
            if (target_arg->type == AST_UNARY_EXPR && target_arg->op == '&') {
                target_arg = target_arg->left;
            }
            int is_int = 0;
            if (target_arg->type == AST_IDENTIFIER) {
                Symbol* sym = find_symbol(target_arg->name);
                if (sym != NULL && sym->type_name != NULL && strstr(sym->type_name, "int") != NULL) {
                    is_int = 1;
                }
            }
            generate_expression(arg_array[0], out);
            if (target_bits == 64) {
                fprintf(out, "    pushq %%rax\n");
            } else {
                fprintf(out, "    pushl %%eax\n");
            }
            if (is_int) {
                if (target_bits == 64) {
                    fprintf(out, "    call fundamental_read_int\n");
                } else {
#if defined(__linux__) || defined(__ELF__)
                    fprintf(out, "    call fundamental_read_int\n");
#else
                    fprintf(out, "    call _fundamental_read_int\n");
#endif
                }
            } else {
                if (target_bits == 64) {
                    fprintf(out, "    call fundamental_read_str\n");
                } else {
#if defined(__linux__) || defined(__ELF__)
                    fprintf(out, "    call fundamental_read_str\n");
#else
                    fprintf(out, "    call _fundamental_read_str\n");
#endif
                }
            }
            if (target_bits == 64) {
                fprintf(out, "    addq $8, %%rsp\n");
            } else {
                fprintf(out, "    addl $4, %%esp\n");
            }
        }
        return;
    }
    
    DeclaredFunc* df = find_declared_func(target_func);

    // Si no es función global, comprobar si es método implícito de la clase actual
    if (df == NULL && current_func_namespace != NULL) {
        StructDef* cur_sd = find_struct_def(current_func_namespace);
        if (cur_sd != NULL) {
            DeclaredFunc* m = find_exact_declared_function(target_func, cur_sd->name);
            StructDef* s_sd = cur_sd;
            while (m == NULL && s_sd && s_sd->base_class) {
                s_sd = find_struct_def(s_sd->base_class);
                if (s_sd) m = find_exact_declared_function(target_func, s_sd->name);
            }
            if (m != NULL) {
                validate_function_call_args(target_func, m->namespace_prefix ? m->namespace_prefix : cur_sd->name, m, arg_count, node);
                char asm_call[512];
                char clean_mname[256];
                int n_idx = 0;
                for (int i = 0; m->name[i] != '\0' && n_idx < 250; i++) {
                    if (m->name[i] == '~') {
                        clean_mname[n_idx++] = 'd';
                        clean_mname[n_idx++] = 't';
                        clean_mname[n_idx++] = 'o';
                        clean_mname[n_idx++] = 'r';
                        clean_mname[n_idx++] = '_';
                    } else {
                        clean_mname[n_idx++] = m->name[i];
                    }
                }
                clean_mname[n_idx] = '\0';
                #if defined(__linux__) || defined(__ELF__)
                sprintf(asm_call, "%s_%s", m->namespace_prefix, clean_mname);
#else
                if (target_bits == 64) {
                    sprintf(asm_call, "%s_%s", m->namespace_prefix, clean_mname);
                } else {
                    sprintf(asm_call, "_%s_%s", m->namespace_prefix, clean_mname);
                }
#endif

                if (target_bits == 64) {
                    for (int i = 0; i < arg_count; i++) {
                        generate_expression(arg_array[i], out);
                        fprintf(out, "    pushq %%rax\n");
                    }
                    Symbol* this_sym = find_symbol("this");
                    int this_off = this_sym ? this_sym->stack_offset : 16;
                    fprintf(out, "    pushq %d(%%rbp)\n", this_off);

                    int total_args = arg_count + 1;
#ifdef _WIN32
                    fprintf(out, "    popq %%rcx\n");
                    if (arg_count >= 1) fprintf(out, "    popq %%rdx\n");
                    if (arg_count >= 2) fprintf(out, "    popq %%r8\n");
                    if (arg_count >= 3) fprintf(out, "    popq %%r9\n");
                    int extra = (total_args > 4 ? total_args - 4 : 0);
                    int alloc = 32 + extra * 8;
                    if (alloc % 16 != 0) alloc += (16 - (alloc % 16));
                    fprintf(out, "    subq $%d, %%rsp\n", alloc);
                    fprintf(out, "    call %s\n", asm_call);
                    fprintf(out, "    addq $%d, %%rsp\n", alloc);
#else
                    fprintf(out, "    popq %%rdi\n");
                    if (arg_count >= 1) fprintf(out, "    popq %%rsi\n");
                    if (arg_count >= 2) fprintf(out, "    popq %%rdx\n");
                    if (arg_count >= 3) fprintf(out, "    popq %%rcx\n");
                    if (arg_count >= 4) fprintf(out, "    popq %%r8\n");
                    if (arg_count >= 5) fprintf(out, "    popq %%r9\n");
                    fprintf(out, "    xorq %%rax, %%rax\n");
                    fprintf(out, "    call %s\n", asm_call);
#endif
                    return;
                } else {
                    for (int i = arg_count - 1; i >= 0; i--) {
                        push_arg_efficiently(arg_array[i], out);
                    }
                    Symbol* this_sym = find_symbol("this");
                    int this_off = this_sym ? this_sym->stack_offset : 8;
                    fprintf(out, "    pushl %d(%%ebp)\n", this_off);
                    fprintf(out, "    call %s\n", asm_call);
                    fprintf(out, "    addl $%d, %%esp\n", (arg_count + 1) * 4);
                    return;
                }
            }
        }
    }
    
    if (df != NULL) {
        validate_function_call_args(target_func, df->namespace_prefix, df, arg_count, node);
    }
    
    // 3. Expansión INLINE cuando la función está marcada con inline o en optimización -O2/-O3
    int should_inline = should_inline_function(df, inlining_depth);
    if (should_inline) {
        int max_caller_slot = 0;
        Symbol* s = current_symbols;
        while (s != NULL) {
            if (!s->is_param && !s->is_static) {
                int off = -s->stack_offset;
                if (off > max_caller_slot) max_caller_slot = off;
            }
            s = s->next;
        }
        int base_slot = (current_inline_base_slot >= 0) ? current_inline_base_slot : node->inline_slot_offset;
        if (base_slot < max_caller_slot) {
            base_slot = max_caller_slot;
        }
        if (target_bits == 64 && (base_slot % 8) != 0) {
            base_slot += (8 - (base_slot % 8));
        } else if (target_bits == 32 && (base_slot % 4) != 0) {
            base_slot += (4 - (base_slot % 4));
        }
        
        // Evaluar cada argumento en el scope del llamador y almacenarlo en la ranura del parámetro
        int curr_slot = base_slot;
        ASTNode* param = df->node->params;
        int arg_idx = 0;
        while (param != NULL && arg_idx < arg_count) {
            int psz = get_param_or_var_size(param);
            if (target_bits == 64 && psz >= 8 && (curr_slot % 8) != 0) {
                curr_slot += (8 - (curr_slot % 8));
            }
            curr_slot += psz;
            int param_offset = -curr_slot;
            generate_expression(arg_array[arg_idx], out);
            const char* bp = (target_bits == 64) ? "rbp" : "ebp";
            if (target_bits == 64 && (psz >= 8 || is_64bit_expr(arg_array[arg_idx]))) {
                fprintf(out, "    movq %%rax, %d(%%%s)\n", param_offset, bp);
            } else {
                fprintf(out, "    movl %%eax, %d(%%%s)\n", param_offset, bp);
            }
            param = param->next;
            arg_idx++;
        }
        
        // Guardar estado de símbolos
        Symbol* saved_symbols = current_symbols;
        
        // Añadir parámetros de la función inline
        curr_slot = base_slot;
        param = df->node->params;
        while (param != NULL) {
            int psz = get_param_or_var_size(param);
            if (target_bits == 64 && psz >= 8 && (curr_slot % 8) != 0) {
                curr_slot += (8 - (curr_slot % 8));
            }
            curr_slot += psz;
            int param_offset = -curr_slot;
            int is_str = (param->type_name && strstr(param->type_name, "string") && !strchr(param->type_name, '*')) ? 1 : 0;
            add_symbol(param->name, param_offset, 1, param->type_name, is_str, 0, 0, param->is_const, param->line, param->column);
            param = param->next;
        }
        
        // Añadir variables locales de la función inline
        add_inlined_local_symbols(df->node->body, &curr_slot);
        
        // Configurar salto de retorno y anidamiento
        static int inline_counter = 0;
        int inline_id = ++inline_counter;
        int saved_exit = current_inline_exit_label;
        int saved_base_slot = current_inline_base_slot;
        current_inline_exit_label = inline_id;
        current_inline_base_slot = curr_slot;
        inlining_depth++;
        
        if (inline_call_stack_depth < MAX_INLINE_STACK) {
            inline_call_stack[inline_call_stack_depth++] = df->name;
        }

        // Generar cuerpo de la función inlined
        generate_statement(df->node->body, out);

        if (inline_call_stack_depth > 0) {
            inline_call_stack_depth--;
        }
        
        // Etiqueta de salida de la llamada inlined
        fprintf(out, ".Linline_exit_%d:\n", inline_id);
        
        // Restaurar estado de retorno, inlining y símbolos
        current_inline_exit_label = saved_exit;
        current_inline_base_slot = saved_base_slot;
        inlining_depth--;
        
        while (current_symbols != saved_symbols) {
            Symbol* next = current_symbols->next;
            free(current_symbols->name);
            if (current_symbols->type_name) free(current_symbols->type_name);
            free(current_symbols);
            current_symbols = next;
        }
        return;
    }
    
    // 4. Llamada regular a función normal (no inline o límite de recursión)
    if (target_bits != 64) {
        for (int i = arg_count - 1; i >= 0; i--) {
            push_arg_efficiently(arg_array[i], out);
        }
    } else {
        for (int i = 0; i < arg_count; i++) {
            generate_expression(arg_array[i], out);
            fprintf(out, "    pushq %%rax\n");
        }
    }
    
    char asm_call_name[512];
    if (target_bits == 64) {
        if (strcmp(target_func, "fundamental::printf") == 0) {
            strcpy(asm_call_name, "fundamental_printf");
        } else if (strcmp(target_func, "printf") == 0) {
            strcpy(asm_call_name, "printf");
        } else if (strcmp(target_func, "fundamental::puts") == 0) {
            strcpy(asm_call_name, "fundamental_puts");
        } else if (strcmp(target_func, "puts") == 0) {
            strcpy(asm_call_name, "puts");
        } else if (df != NULL) {
            if (df->namespace_prefix != NULL) {
                char clean_ns[256];
                int c_idx = 0;
                for (int i = 0; df->namespace_prefix[i] != '\0' && c_idx < 250; i++) {
                    if (df->namespace_prefix[i] == ':' && df->namespace_prefix[i+1] == ':') {
                        clean_ns[c_idx++] = '_';
                        i++;
                    } else {
                        clean_ns[c_idx++] = df->namespace_prefix[i];
                    }
                }
                clean_ns[c_idx] = '\0';
                sprintf(asm_call_name, "%s_%s", clean_ns, df->name);
            } else {
                sprintf(asm_call_name, "%s", df->name);
            }
        } else {
            char* resolved_tf = resolve_scoped_namespace_aliases(target_func);
            UsingSymbol* us = find_using_symbol(resolved_tf);
            if (us != NULL) {
                free(resolved_tf);
                resolved_tf = strdup(us->full_scoped_name);
            }
            char mangled[256];
            int m_idx = 0;
            for (int i = 0; resolved_tf[i] != '\0' && m_idx < 250; i++) {
                if (resolved_tf[i] == ':' && resolved_tf[i+1] == ':') {
                    mangled[m_idx++] = '_';
                    i++;
                } else {
                    mangled[m_idx++] = resolved_tf[i];
                }
            }
            mangled[m_idx] = '\0';
            sprintf(asm_call_name, "%s", mangled);
            free(resolved_tf);
        }
    } else {
        if (strcmp(target_func, "fundamental::printf") == 0) {
#if defined(__linux__) || defined(__ELF__)
            strcpy(asm_call_name, "fundamental_printf");
#else
            strcpy(asm_call_name, "_fundamental_printf");
#endif
        } else if (strcmp(target_func, "printf") == 0) {
#if defined(__linux__) || defined(__ELF__)
            strcpy(asm_call_name, "printf");
#else
            strcpy(asm_call_name, "_printf");
#endif
        } else if (strcmp(target_func, "fundamental::puts") == 0) {
#if defined(__linux__) || defined(__ELF__)
            strcpy(asm_call_name, "fundamental_puts");
#else
            strcpy(asm_call_name, "_fundamental_puts");
#endif
        } else if (strcmp(target_func, "puts") == 0) {
#if defined(__linux__) || defined(__ELF__)
            strcpy(asm_call_name, "puts");
#else
            strcpy(asm_call_name, "_puts");
#endif
        } else if (df != NULL) {
            if (df->namespace_prefix != NULL) {
                char clean_ns[256];
                int c_idx = 0;
                for (int i = 0; df->namespace_prefix[i] != '\0' && c_idx < 250; i++) {
                    if (df->namespace_prefix[i] == ':' && df->namespace_prefix[i+1] == ':') {
                        clean_ns[c_idx++] = '_';
                        i++;
                    } else {
                        clean_ns[c_idx++] = df->namespace_prefix[i];
                    }
                }
                clean_ns[c_idx] = '\0';
#if defined(__linux__) || defined(__ELF__)
                sprintf(asm_call_name, "%s_%s", clean_ns, df->name);
#else
                sprintf(asm_call_name, "_%s_%s", clean_ns, df->name);
#endif
            } else {
#if defined(__linux__) || defined(__ELF__)
                sprintf(asm_call_name, "%s", df->name);
#else
                sprintf(asm_call_name, "_%s", df->name);
#endif
            }
        } else {
            char* resolved_tf = resolve_scoped_namespace_aliases(target_func);
            UsingSymbol* us = find_using_symbol(resolved_tf);
            if (us != NULL) {
                free(resolved_tf);
                resolved_tf = strdup(us->full_scoped_name);
            }
            char mangled[256];
            int m_idx = 0;
            for (int i = 0; resolved_tf[i] != '\0' && m_idx < 250; i++) {
                if (resolved_tf[i] == ':' && resolved_tf[i+1] == ':') {
                    mangled[m_idx++] = '_';
                    i++;
                } else {
                    mangled[m_idx++] = resolved_tf[i];
                }
            }
            mangled[m_idx] = '\0';
#if defined(__linux__) || defined(__ELF__)
            sprintf(asm_call_name, "%s", mangled);
#else
            sprintf(asm_call_name, "_%s", mangled);
#endif
            free(resolved_tf);
        }
    }
    
    if (target_bits == 64) {
#ifdef _WIN32
        // Microsoft x64 Calling Convention:
        // Los primeros 4 argumentos van en RCX, RDX, R8, R9
        if (arg_count >= 4) {
            fprintf(out, "    popq %%r9\n");
            fprintf(out, "    popq %%r8\n");
            fprintf(out, "    popq %%rdx\n");
            fprintf(out, "    popq %%rcx\n");
        } else if (arg_count == 3) {
            fprintf(out, "    popq %%r8\n");
            fprintf(out, "    popq %%rdx\n");
            fprintf(out, "    popq %%rcx\n");
        } else if (arg_count == 2) {
            fprintf(out, "    popq %%rdx\n");
            fprintf(out, "    popq %%rcx\n");
        } else if (arg_count == 1) {
            fprintf(out, "    popq %%rcx\n");
        }
        // Shadow space obligatorio de 32 bytes en Windows x64
        fprintf(out, "    subq $32, %%rsp\n");
        fprintf(out, "    call %s\n", asm_call_name);
        int stack_cleanup = 32 + (arg_count > 4 ? (arg_count - 4) * 8 : 0);
        fprintf(out, "    addq $%d, %%rsp\n", stack_cleanup);
#else
        // System V AMD64 Calling Convention (Linux):
        // Los primeros 6 argumentos van en RDI, RSI, RDX, RCX, R8, R9
        if (arg_count >= 6) {
            fprintf(out, "    popq %%r9\n");
            fprintf(out, "    popq %%r8\n");
            fprintf(out, "    popq %%rcx\n");
            fprintf(out, "    popq %%rdx\n");
            fprintf(out, "    popq %%rsi\n");
            fprintf(out, "    popq %%rdi\n");
        } else if (arg_count == 5) {
            fprintf(out, "    popq %%r8\n");
            fprintf(out, "    popq %%rcx\n");
            fprintf(out, "    popq %%rdx\n");
            fprintf(out, "    popq %%rsi\n");
            fprintf(out, "    popq %%rdi\n");
        } else if (arg_count == 4) {
            fprintf(out, "    popq %%rcx\n");
            fprintf(out, "    popq %%rdx\n");
            fprintf(out, "    popq %%rsi\n");
            fprintf(out, "    popq %%rdi\n");
        } else if (arg_count == 3) {
            fprintf(out, "    popq %%rdx\n");
            fprintf(out, "    popq %%rsi\n");
            fprintf(out, "    popq %%rdi\n");
        } else if (arg_count == 2) {
            fprintf(out, "    popq %%rsi\n");
            fprintf(out, "    popq %%rdi\n");
        } else if (arg_count == 1) {
            fprintf(out, "    popq %%rdi\n");
        }
        fprintf(out, "    xorq %%rax, %%rax\n");
        fprintf(out, "    call %s\n", asm_call_name);
        if (arg_count > 6) {
            fprintf(out, "    addq $%d, %%rsp\n", (arg_count - 6) * 8);
        }
#endif
    } else {
        fprintf(out, "    call %s\n", asm_call_name);
        if (arg_count > 0) {
            fprintf(out, "    addl $%d, %%esp\n", arg_count * 4);
        }
    }
}

typedef struct {
    int32_t M;
    int s;
    int add_n;
} MagicSigned32;

static MagicSigned32 compute_magic_signed32(int32_t d) {
    MagicSigned32 mg;
    int32_t ad = (d < 0) ? -d : d;
    uint32_t t = 0x80000000u + ((uint32_t)d >> 31);
    uint32_t anc = t - 1 - (t % (uint32_t)ad);
    int p = 31;
    uint32_t q1 = 0x80000000u / anc;
    uint32_t r1 = 0x80000000u - q1 * anc;
    uint32_t q2 = 0x7FFFFFFFu / (uint32_t)ad;
    uint32_t r2 = 0x7FFFFFFFu - q2 * (uint32_t)ad + 1;
    uint32_t delta;

    do {
        p = p + 1;
        q1 = 2 * q1;
        r1 = 2 * r1;
        if (r1 >= anc) {
            q1 = q1 + 1;
            r1 = r1 - anc;
        }
        q2 = 2 * q2;
        r2 = 2 * r2;
        if (r2 >= (uint32_t)ad) {
            q2 = q2 + 1;
            r2 = r2 - (uint32_t)ad;
        }
        delta = (uint32_t)ad - r2;
    } while (q1 < delta || (q1 == delta && r1 == 0));

    uint64_t mag = (uint64_t)(q2 + 1);
    mg.s = p - 32;
    mg.add_n = 0;
    if (mag >= 0x80000000ULL) {
        mg.M = (int32_t)mag;
        mg.add_n = 1;
    } else {
        mg.M = (int32_t)mag;
        mg.add_n = 0;
    }
    return mg;
}

static void emit_fast_div_const(int imm, FILE* out) {
    if (imm == 0) return;
    if (imm == 1) return;
    if (imm == -1) {
        fprintf(out, "    negl %%eax\n");
        return;
    }
    if (imm == 2) {
        fprintf(out, "    movl %%eax, %%edx\n");
        fprintf(out, "    shrl $31, %%edx\n");
        fprintf(out, "    addl %%edx, %%eax\n");
        fprintf(out, "    sarl $1, %%eax\n");
        return;
    }
    if (imm > 0 && (imm & (imm - 1)) == 0) {
        int k = 0;
        while ((1 << k) < imm) k++;
        fprintf(out, "    movl %%eax, %%edx\n");
        fprintf(out, "    sarl $31, %%edx\n");
        fprintf(out, "    shrl $%d, %%edx\n", 32 - k);
        fprintf(out, "    addl %%edx, %%eax\n");
        fprintf(out, "    sarl $%d, %%eax\n", k);
        return;
    }
    if (imm < 0 && ((-imm) & ((-imm) - 1)) == 0) {
        int pos = -imm;
        int k = 0;
        while ((1 << k) < pos) k++;
        fprintf(out, "    movl %%eax, %%edx\n");
        fprintf(out, "    sarl $31, %%edx\n");
        fprintf(out, "    shrl $%d, %%edx\n", 32 - k);
        fprintf(out, "    addl %%edx, %%eax\n");
        fprintf(out, "    sarl $%d, %%eax\n", k);
        fprintf(out, "    negl %%eax\n");
        return;
    }

    // Algoritmo Granlund-Montgomery (Hacker's Delight): multiplicador reciproco magico
    int32_t ad = (imm < 0) ? -imm : imm;
    MagicSigned32 mg = compute_magic_signed32(ad);

    fprintf(out, "    movl %%eax, %%ecx\n");
    fprintf(out, "    movl $%d, %%edx\n", (int)mg.M);
    fprintf(out, "    imull %%edx\n");
    if (mg.add_n) {
        fprintf(out, "    addl %%ecx, %%edx\n");
    }
    if (mg.s > 0) {
        fprintf(out, "    sarl $%d, %%edx\n", mg.s);
    }
    fprintf(out, "    movl %%ecx, %%eax\n");
    fprintf(out, "    shrl $31, %%eax\n");
    fprintf(out, "    addl %%edx, %%eax\n");
    if (imm < 0) {
        fprintf(out, "    negl %%eax\n");
    }
}

static void emit_fast_mod_const(int imm, FILE* out) {
    if (imm == 0) return;
    if (imm == 1 || imm == -1) {
        fprintf(out, "    xorl %%eax, %%eax\n");
        return;
    }
    if (imm == 2) {
        fprintf(out, "    movl %%eax, %%edx\n");
        fprintf(out, "    shrl $31, %%edx\n");
        fprintf(out, "    addl %%edx, %%eax\n");
        fprintf(out, "    andl $1, %%eax\n");
        fprintf(out, "    subl %%edx, %%eax\n");
        return;
    }
    if (imm > 0 && (imm & (imm - 1)) == 0) {
        int k = 0;
        while ((1 << k) < imm) k++;
        fprintf(out, "    movl %%eax, %%edx\n");
        fprintf(out, "    sarl $31, %%edx\n");
        fprintf(out, "    shrl $%d, %%edx\n", 32 - k);
        fprintf(out, "    addl %%edx, %%eax\n");
        fprintf(out, "    andl $%d, %%eax\n", imm - 1);
        fprintf(out, "    subl %%edx, %%eax\n");
        return;
    }

    // Residuo sin idivl: r = n - (q * imm)
    if (target_bits == 64) {
        fprintf(out, "    pushq %%rax\n");
        emit_fast_div_const(imm, out);
        fprintf(out, "    imull $%d, %%eax\n", imm);
        fprintf(out, "    popq %%rdx\n");
        fprintf(out, "    subl %%eax, %%edx\n");
        fprintf(out, "    movl %%edx, %%eax\n");
    } else {
        fprintf(out, "    pushl %%eax\n");
        emit_fast_div_const(imm, out);
        fprintf(out, "    imull $%d, %%eax\n", imm);
        fprintf(out, "    popl %%edx\n");
        fprintf(out, "    subl %%eax, %%edx\n");
        fprintf(out, "    movl %%edx, %%eax\n");
    }
}

static void generate_expression(ASTNode* node, FILE* out) {
    if (node == NULL) return;
    
    switch (node->type) {
        case AST_FLOAT_LITERAL: {
            int fid = get_or_add_float_literal(node->double_value, node->is_double);
            if (node->is_double) {
                if (target_bits == 64) {
                    fprintf(out, "    movsd .LC_DBL_%d(%%rip), %%xmm0\n", fid);
                } else {
                    fprintf(out, "    movsd .LC_DBL_%d, %%xmm0\n", fid);
                }
            } else {
                if (target_bits == 64) {
                    fprintf(out, "    movss .LC_FLT_%d(%%rip), %%xmm0\n", fid);
                } else {
                    fprintf(out, "    movss .LC_FLT_%d, %%xmm0\n", fid);
                }
            }
            break;
        }

        case AST_NUMBER:
            if (node->int_value == 0) {
                fprintf(out, "    xorl %%eax, %%eax\n");
            } else {
                if (target_bits == 64 && node->is_64bit) {
                    fprintf(out, "    movabsq $%lld, %%rax\n", (long long)node->int_value);
                } else {
                    fprintf(out, "    movl $%d, %%eax\n", node->int_value);
                }
            }
            break;
            
        case AST_BOOLEAN:
            if (node->int_value) {
                fprintf(out, "    movl $1, %%eax\n");
            } else {
                fprintf(out, "    xorl %%eax, %%eax\n");
            }
            break;

        case AST_NULL:
            if (target_bits == 64) fprintf(out, "    xorq %%rax, %%rax\n");
            else fprintf(out, "    xorl %%eax, %%eax\n");
            break;

        case AST_STRING:
            if (target_bits == 64) {
#if defined(__linux__) || defined(__ELF__)
                fprintf(out, "    leaq .LC%d(%%rip), %%rax\n", node->int_value);
#else
                fprintf(out, "    leaq .LC%d(%%rip), %%rax\n", node->int_value);
#endif
            } else {
                fprintf(out, "    movl $.LC%d, %%eax\n", node->int_value);
            }
            break;
            
        case AST_THIS: {
            Symbol* this_sym = find_symbol("this");
            int this_off = this_sym ? this_sym->stack_offset : ((target_bits == 64) ? 16 : 8);
            if (target_bits == 64) fprintf(out, "    movq %d(%%rbp), %%rax\n", this_off);
            else fprintf(out, "    movl %d(%%ebp), %%eax\n", this_off);
            break;
        }

        case AST_IDENTIFIER: {
            Symbol* sym = find_symbol(node->name);
            const char* bp = (target_bits == 64) ? "rbp" : "ebp";
            if (sym != NULL) {
                sym->is_used = 1;
                if (sym->assigned_reg != 0) {
                    if (target_bits == 64) {
                        if (sym->is_64bit) {
                            fprintf(out, "    movq %s, %%rax\n", callee_reg_names_64[sym->assigned_reg]);
                        } else {
                            fprintf(out, "    movl %s, %%eax\n", callee_reg_names_32[sym->assigned_reg]);
                        }
                    } else {
                        fprintf(out, "    movl %s, %%eax\n", callee_reg_names_x86_32[sym->assigned_reg]);
                    }
                } else if (sym->is_float) {
                    if (sym->is_static && sym->asm_name != NULL) {
                        fprintf(out, "    movss %s, %%xmm0\n", sym->asm_name);
                    } else {
                        fprintf(out, "    movss %d(%%%s), %%xmm0\n", sym->stack_offset, bp);
                    }
                } else if (sym->is_double) {
                    if (sym->is_static && sym->asm_name != NULL) {
                        fprintf(out, "    movsd %s, %%xmm0\n", sym->asm_name);
                    } else {
                        fprintf(out, "    movsd %d(%%%s), %%xmm0\n", sym->stack_offset, bp);
                    }
                } else if (sym->is_64bit) {
                    if (target_bits == 64) {
                        if (sym->is_static && sym->asm_name != NULL) {
                            fprintf(out, "    movq %s, %%rax\n", sym->asm_name);
                        } else {
                            fprintf(out, "    movq %d(%%%s), %%rax\n", sym->stack_offset, bp);
                        }
                    } else {
                        if (sym->is_static && sym->asm_name != NULL) {
                            fprintf(out, "    movl %s, %%eax\n", sym->asm_name);
                            fprintf(out, "    movl %s+4, %%edx\n", sym->asm_name);
                        } else {
                            fprintf(out, "    movl %d(%%%s), %%eax\n", sym->stack_offset, bp);
                            fprintf(out, "    movl %d(%%%s), %%edx\n", sym->stack_offset + 4, bp);
                        }
                    }
                } else if (sym->is_static && sym->asm_name != NULL) {
                    if (sym->is_string || sym->is_array) {
                        if (target_bits == 64) fprintf(out, "    leaq %s, %%rax\n", sym->asm_name);
                        else fprintf(out, "    leal %s, %%eax\n", sym->asm_name);
                    } else {
                        fprintf(out, "    movl %s, %%eax\n", sym->asm_name);
                    }
                } else if ((sym->is_string && !sym->is_param) || sym->is_array) {
                    if (target_bits == 64) fprintf(out, "    leaq %d(%%%s), %%rax\n", sym->stack_offset, bp);
                    else fprintf(out, "    leal %d(%%%s), %%eax\n", sym->stack_offset, bp);
                } else {
                    fprintf(out, "    movl %d(%%%s), %%eax\n", sym->stack_offset, bp);
                }
            } else {
                StructDef* cur_sd = (current_func_namespace != NULL) ? find_struct_def(current_func_namespace) : NULL;
                StructFieldInfo* f = cur_sd ? find_struct_field(cur_sd, node->name) : NULL;
                if (f != NULL) {
                    Symbol* this_sym = find_symbol("this");
                    int this_off = this_sym ? this_sym->stack_offset : ((target_bits == 64) ? 16 : 8);
                    if (target_bits == 64) {
                        fprintf(out, "    movq %d(%%rbp), %%rdx\n", this_off);
                        if (f->is_string) {
                            fprintf(out, "    leaq %d(%%rdx), %%rax\n", f->offset);
                        } else {
                            fprintf(out, "    movl %d(%%rdx), %%eax\n", f->offset);
                        }
                    } else {
                        fprintf(out, "    movl %d(%%ebp), %%edx\n", this_off);
                        if (f->is_string) {
                            fprintf(out, "    leal %d(%%edx), %%eax\n", f->offset);
                        } else {
                            fprintf(out, "    movl %d(%%edx), %%eax\n", f->offset);
                        }
                    }
                } else {
                    GlobalVar* gv = find_global_var(node->name);
                    if (gv != NULL) {
                        if (gv->is_float) {
                            fprintf(out, "    movss %s, %%xmm0\n", gv->asm_name);
                        } else if (gv->is_double) {
                            fprintf(out, "    movsd %s, %%xmm0\n", gv->asm_name);
                        } else if (gv->is_64bit) {
                            if (target_bits == 64) {
                                fprintf(out, "    movq %s, %%rax\n", gv->asm_name);
                            } else {
                                fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                                fprintf(out, "    movl %s+4, %%edx\n", gv->asm_name);
                            }
                        } else if (gv->is_string || gv->is_array) {
                            if (target_bits == 64) fprintf(out, "    leaq %s, %%rax\n", gv->asm_name);
                            else fprintf(out, "    leal %s, %%eax\n", gv->asm_name);
                        } else if (gv->is_const && gv->string_val == NULL && (gv->init_node == NULL || gv->init_node->type == AST_NUMBER)) {
                            fprintf(out, "    movl $%d, %%eax\n", gv->int_val);
                        } else {
                            fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                        }
                    } else {
                        int eval = 0;
                        if (find_constant(node->name, &eval)) {
                            if (eval == 0) fprintf(out, "    xorl %%eax, %%eax\n");
                            else fprintf(out, "    movl $%d, %%eax\n", eval);
                        } else {
                            fprintf(out, "    xorl %%eax, %%eax\n");
                        }
                    }
                }
            }
            break;
        }

        case AST_INDEX_EXPR: {
            char idx_mem[64];
            int esz = get_expression_element_size(node->left);
            int scale = (esz == 1) ? 1 : 4;
            
            // Caso 1: Índice es constante inmediata (arr[0], arr[1], etc.)
            if (node->expr->type == AST_NUMBER) {
                int idx = node->expr->int_value;
                generate_expression(node->left, out);
                if (target_bits == 64) {
                    if (esz == 1) {
                        fprintf(out, "    movzbl %d(%%rax), %%eax\n", idx * scale);
                    } else if (esz == 8) {
                        fprintf(out, "    movq %d(%%rax), %%rax\n", idx * 8);
                    } else {
                        fprintf(out, "    movl %d(%%rax), %%eax\n", idx * 4);
                    }
                } else {
                    if (esz == 1) {
                        fprintf(out, "    movzbl %d(%%eax), %%eax\n", idx * scale);
                    } else {
                        fprintf(out, "    movl %d(%%eax), %%eax\n", idx * scale);
                    }
                }
                break;
            }
            
            // Caso 2: Índice es una variable en memoria (arr[i], arr[j], etc.)
            if (get_identifier_memory_ref(node->expr, idx_mem)) {
                generate_expression(node->left, out);
                if (target_bits == 64) {
                    fprintf(out, "    movslq %s, %%rcx\n", idx_mem);
                    if (esz == 1) {
                        fprintf(out, "    movzbl (%%rax, %%rcx, 1), %%eax\n");
                    } else if (esz == 8) {
                        fprintf(out, "    movq (%%rax, %%rcx, 8), %%rax\n");
                    } else {
                        fprintf(out, "    movl (%%rax, %%rcx, 4), %%eax\n");
                    }
                } else {
                    fprintf(out, "    movl %s, %%ecx\n", idx_mem);
                    if (esz == 1) {
                        fprintf(out, "    movzbl (%%eax, %%ecx, 1), %%eax\n");
                    } else {
                        fprintf(out, "    movl (%%eax, %%ecx, 4), %%eax\n");
                    }
                }
                break;
            }
            
            // Caso general
            if (target_bits == 64) {
                generate_expression(node->expr, out);
                fprintf(out, "    pushq %%rax\n");
                generate_expression(node->left, out);
                fprintf(out, "    popq %%rcx\n");
                if (esz == 1) {
                    fprintf(out, "    movzbl (%%rax, %%rcx, 1), %%eax\n");
                } else if (esz == 8) {
                    fprintf(out, "    movq (%%rax, %%rcx, 8), %%rax\n");
                } else {
                    fprintf(out, "    movl (%%rax, %%rcx, 4), %%eax\n");
                }
            } else {
                generate_expression(node->expr, out);
                fprintf(out, "    pushl %%eax\n");
                generate_expression(node->left, out);
                fprintf(out, "    movl (%%esp), %%ecx\n");
                fprintf(out, "    addl $4, %%esp\n");
                if (esz == 1) {
                    fprintf(out, "    movzbl (%%eax, %%ecx, 1), %%eax\n");
                } else {
                    fprintf(out, "    movl (%%eax, %%ecx, 4), %%eax\n");
                }
            }
            break;
        }

        case AST_INC_DEC: {
            if (node->left->type == AST_IDENTIFIER) {
                Symbol* sym = find_symbol(node->left->name);
                if (sym != NULL) {
                    if (sym->is_const) {
                        printf("Error semántico: no se puede modificar la variable constante '%s' en la línea %d\n", sym->name, node->line);
                        exit(1);
                    }
                    char target[64];
                    if (sym->assigned_reg != 0) {
                        strcpy(target, get_symbol_reg_name(sym->assigned_reg, sym->is_64bit));
                    } else if (sym->is_static && sym->asm_name != NULL) {
                        strcpy(target, sym->asm_name);
                    } else {
                        sprintf(target, "%d(%%%s)", sym->stack_offset, (target_bits == 64) ? "rbp" : "ebp");
                    }
                    int is_inc = (strstr(node->op_str, "++") != NULL);
                    if (node->int_value == 1) { // Postfix
                        if (target_bits == 64 && sym->is_64bit) {
                            fprintf(out, "    movq %s, %%rax\n", target);
                            if (is_inc) fprintf(out, "    incq %s\n", target);
                            else fprintf(out, "    decq %s\n", target);
                        } else {
                            fprintf(out, "    movl %s, %%eax\n", target);
                            if (is_inc) fprintf(out, "    incl %s\n", target);
                            else fprintf(out, "    decl %s\n", target);
                        }
                    } else { // Prefix
                        if (target_bits == 64 && sym->is_64bit) {
                            if (is_inc) fprintf(out, "    incq %s\n", target);
                            else fprintf(out, "    decq %s\n", target);
                            fprintf(out, "    movq %s, %%rax\n", target);
                        } else {
                            if (is_inc) fprintf(out, "    incl %s\n", target);
                            else fprintf(out, "    decl %s\n", target);
                            fprintf(out, "    movl %s, %%eax\n", target);
                        }
                    }
                } else {
                    GlobalVar* gv = find_global_var(node->left->name);
                    if (gv != NULL) {
                        if (gv->is_const) {
                            printf("Error semántico: no se puede modificar la variable constante '%s' en la línea %d\n", gv->name, node->line);
                            exit(1);
                        }
                        int is_inc = (strstr(node->op_str, "++") != NULL);
                        if (node->int_value == 1) { // Postfix
                            fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                            if (is_inc) fprintf(out, "    incl %s\n", gv->asm_name);
                            else fprintf(out, "    decl %s\n", gv->asm_name);
                        } else { // Prefix
                            if (is_inc) fprintf(out, "    incl %s\n", gv->asm_name);
                            else fprintf(out, "    decl %s\n", gv->asm_name);
                            fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                        }
                    } else if (current_func_namespace != NULL) {
                        StructDef* cdef = find_struct_def(current_func_namespace);
                        if (cdef != NULL) {
                            StructFieldInfo* f_info = find_struct_field(cdef, node->left->name);
                            if (f_info != NULL) {
                                int f_offset = f_info->offset;
                                if (f_info->is_const) {
                                    printf("Error semántico: no se puede modificar el miembro constante '%s' en la línea %d\n", node->left->name, node->line);
                                    exit(1);
                                }
                                int is_inc = (strstr(node->op_str, "++") != NULL);
                                if (target_bits == 64) {
                                    fprintf(out, "    movq 16(%%rbp), %%rdx\n");
                                } else {
                                    fprintf(out, "    movl 8(%%ebp), %%edx\n");
                                }
                                if (node->int_value == 1) { // Postfix
                                    fprintf(out, "    movl %d(%%edx), %%eax\n", f_offset);
                                    if (is_inc) fprintf(out, "    incl %d(%%edx)\n", f_offset);
                                    else fprintf(out, "    decl %d(%%edx)\n", f_offset);
                                } else { // Prefix
                                    if (is_inc) fprintf(out, "    incl %d(%%edx)\n", f_offset);
                                    else fprintf(out, "    decl %d(%%edx)\n", f_offset);
                                    fprintf(out, "    movl %d(%%edx), %%eax\n", f_offset);
                                }
                            }
                        }
                    }
                }
            } else if (node->left->type == AST_SCOPED_IDENTIFIER) {
                GlobalVar* gv = find_global_var(node->left->name);
                if (gv != NULL) {
                    if (gv->is_const) {
                        printf("Error semántico: no se puede modificar la variable constante '%s' en la línea %d\n", gv->name, node->line);
                        exit(1);
                    }
                    int is_inc = (strstr(node->op_str, "++") != NULL);
                    if (node->int_value == 1) { // Postfix
                        fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                        if (is_inc) fprintf(out, "    incl %s\n", gv->asm_name);
                        else fprintf(out, "    decl %s\n", gv->asm_name);
                    } else { // Prefix
                        if (is_inc) fprintf(out, "    incl %s\n", gv->asm_name);
                        else fprintf(out, "    decl %s\n", gv->asm_name);
                        fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                    }
                }
            } else if (node->left->type == AST_INDEX_EXPR) {
                int is_inc = (strstr(node->op_str, "++") != NULL);
                if (target_bits == 64) {
                    generate_expression(node->left->expr, out);
                    fprintf(out, "    pushq %%rax\n");
                    generate_expression(node->left->left, out);
                    fprintf(out, "    popq %%rcx\n");
                    fprintf(out, "    leaq (%%rax, %%rcx, 4), %%rdx\n");
                    if (node->int_value == 1) { // Postfix
                        fprintf(out, "    movl (%%rdx), %%eax\n");
                        if (is_inc) fprintf(out, "    incl (%%rdx)\n");
                        else fprintf(out, "    decl (%%rdx)\n");
                    } else { // Prefix
                        if (is_inc) fprintf(out, "    incl (%%rdx)\n");
                        else fprintf(out, "    decl (%%rdx)\n");
                        fprintf(out, "    movl (%%rdx), %%eax\n");
                    }
                } else {
                    generate_expression(node->left->expr, out);
                    fprintf(out, "    pushl %%eax\n");
                    generate_expression(node->left->left, out);
                    fprintf(out, "    movl (%%esp), %%ecx\n");
                    fprintf(out, "    addl $4, %%esp\n");
                    fprintf(out, "    leal (%%eax, %%ecx, 4), %%edx\n");
                    if (node->int_value == 1) { // Postfix
                        fprintf(out, "    movl (%%edx), %%eax\n");
                        if (is_inc) fprintf(out, "    incl (%%edx)\n");
                        else fprintf(out, "    decl (%%edx)\n");
                    } else { // Prefix
                        if (is_inc) fprintf(out, "    incl (%%edx)\n");
                        else fprintf(out, "    decl (%%edx)\n");
                        fprintf(out, "    movl (%%edx), %%eax\n");
                    }
                }
            } else if (node->left->type == AST_MEMBER_EXPR) {
                MemberResolution res;
                if (resolve_member_access(node->left, &res, out, 1)) {
                    if (res.is_const) {
                        printf("Error semántico: no se puede modificar el miembro constante '%s' en la línea %d\n", node->left->name, node->line);
                        exit(1);
                    }
                    int is_inc = (strstr(node->op_str, "++") != NULL);
                    if (res.is_pointer) {
                        const char* rp = (target_bits == 64) ? "rax" : "eax";
                        if (node->int_value == 1) { // Postfix
                            fprintf(out, "    movl %d(%%%s), %%edx\n", res.ptr_offset, rp);
                            if (is_inc) fprintf(out, "    incl %d(%%%s)\n", res.ptr_offset, rp);
                            else fprintf(out, "    decl %d(%%%s)\n", res.ptr_offset, rp);
                            fprintf(out, "    movl %%edx, %%eax\n");
                        } else { // Prefix
                            if (is_inc) fprintf(out, "    incl %d(%%%s)\n", res.ptr_offset, rp);
                            else fprintf(out, "    decl %d(%%%s)\n", res.ptr_offset, rp);
                            fprintf(out, "    movl %d(%%%s), %%eax\n", res.ptr_offset, rp);
                        }
                    } else {
                        const char* bp = (target_bits == 64) ? "rbp" : "ebp";
                        if (node->int_value == 1) { // Postfix
                            fprintf(out, "    movl %d(%%%s), %%eax\n", res.stack_offset, bp);
                            if (is_inc) fprintf(out, "    incl %d(%%%s)\n", res.stack_offset, bp);
                            else fprintf(out, "    decl %d(%%%s)\n", res.stack_offset, bp);
                        } else { // Prefix
                            if (is_inc) fprintf(out, "    incl %d(%%%s)\n", res.stack_offset, bp);
                            else fprintf(out, "    decl %d(%%%s)\n", res.stack_offset, bp);
                            fprintf(out, "    movl %d(%%%s), %%eax\n", res.stack_offset, bp);
                        }
                    }
                }
            } else if (node->left->type == AST_UNARY_EXPR && node->left->op == '*') {
                if (node->left->left->type == AST_IDENTIFIER) {
                    Symbol* psym = find_symbol(node->left->left->name);
                    if (psym != NULL && psym->type_name != NULL && strstr(psym->type_name, "const") != NULL) {
                        printf("Error semántico: no se puede modificar el valor apuntado por un puntero a constante '%s' en la línea %d\n", psym->name, node->line);
                        exit(1);
                    }
                }
                generate_expression(node->left->left, out);
                int is_inc = (strstr(node->op_str, "++") != NULL);
                const char* rp = (target_bits == 64) ? "rax" : "eax";
                if (node->int_value == 1) {
                    fprintf(out, "    movl (%%%s), %%edx\n", rp);
                    if (is_inc) fprintf(out, "    incl (%%%s)\n", rp);
                    else fprintf(out, "    decl (%%%s)\n", rp);
                    fprintf(out, "    movl %%edx, %%eax\n");
                } else {
                    if (is_inc) fprintf(out, "    incl (%%%s)\n", rp);
                    else fprintf(out, "    decl (%%%s)\n", rp);
                    fprintf(out, "    movl (%%%s), %%eax\n", rp);
                }
            }
            break;
        }

        case AST_COMPOUND_ASSIGNMENT: {
            if (node->left->type == AST_IDENTIFIER) {
                Symbol* sym = find_symbol(node->left->name);
                if (sym != NULL) {
                    if (sym->is_const) {
                        printf("Error semántico: no se puede modificar la variable constante '%s' en la línea %d\n", sym->name, node->line);
                        exit(1);
                    }
                    char target[64];
                    if (sym->assigned_reg != 0) {
                        strcpy(target, get_symbol_reg_name(sym->assigned_reg, sym->is_64bit));
                    } else if (sym->is_static && sym->asm_name != NULL) {
                        strcpy(target, sym->asm_name);
                    } else {
                        sprintf(target, "%d(%%%s)", sym->stack_offset, (target_bits == 64) ? "rbp" : "ebp");
                    }
                    generate_expression(node->init_value, out);
                    if (strcmp(node->op_str, "+=") == 0) {
                        fprintf(out, "    addl %%eax, %s\n", target);
                        fprintf(out, "    movl %s, %%eax\n", target);
                    } else if (strcmp(node->op_str, "-=") == 0) {
                        fprintf(out, "    subl %%eax, %s\n", target);
                        fprintf(out, "    movl %s, %%eax\n", target);
                    } else if (strcmp(node->op_str, "*=") == 0) {
                        fprintf(out, "    imull %s, %%eax\n", target);
                        fprintf(out, "    movl %%eax, %s\n", target);
                    } else if (strcmp(node->op_str, "/=") == 0) {
                        if (node->init_value && node->init_value->type == AST_NUMBER) {
                            fprintf(out, "    movl %s, %%eax\n", target);
                            emit_fast_div_const(node->init_value->int_value, out);
                            fprintf(out, "    movl %%eax, %s\n", target);
                        } else {
                            fprintf(out, "    movl %%eax, %%ecx\n");
                            fprintf(out, "    movl %s, %%eax\n", target);
                            fprintf(out, "    cltd\n");
                            fprintf(out, "    idivl %%ecx\n");
                            fprintf(out, "    movl %%eax, %s\n", target);
                        }
                    } else if (strcmp(node->op_str, "%=") == 0) {
                        if (node->init_value && node->init_value->type == AST_NUMBER) {
                            fprintf(out, "    movl %s, %%eax\n", target);
                            emit_fast_mod_const(node->init_value->int_value, out);
                            fprintf(out, "    movl %%eax, %s\n", target);
                        } else {
                            fprintf(out, "    movl %%eax, %%ecx\n");
                            fprintf(out, "    movl %s, %%eax\n", target);
                            fprintf(out, "    cltd\n");
                            fprintf(out, "    idivl %%ecx\n");
                            fprintf(out, "    movl %%edx, %s\n", target);
                            fprintf(out, "    movl %%edx, %%eax\n");
                        }
                    } else if (strcmp(node->op_str, "&=") == 0) {
                        fprintf(out, "    andl %%eax, %s\n", target);
                        fprintf(out, "    movl %s, %%eax\n", target);
                    } else if (strcmp(node->op_str, "|=") == 0) {
                        fprintf(out, "    orl %%eax, %s\n", target);
                        fprintf(out, "    movl %s, %%eax\n", target);
                    } else if (strcmp(node->op_str, "^=") == 0) {
                        fprintf(out, "    xorl %%eax, %s\n", target);
                        fprintf(out, "    movl %s, %%eax\n", target);
                    } else if (strcmp(node->op_str, "<<=") == 0) {
                        fprintf(out, "    movl %%eax, %%ecx\n");
                        fprintf(out, "    shll %%cl, %s\n", target);
                        fprintf(out, "    movl %s, %%eax\n", target);
                    } else if (strcmp(node->op_str, ">>=") == 0) {
                        fprintf(out, "    movl %%eax, %%ecx\n");
                        fprintf(out, "    sarl %%cl, %s\n", target);
                        fprintf(out, "    movl %s, %%eax\n", target);
                    }
                } else {
                    GlobalVar* gv = find_global_var(node->left->name);
                    if (gv != NULL) {
                        if (gv->is_const) {
                            printf("Error semántico: no se puede modificar la variable constante '%s' en la línea %d\n", gv->name, node->line);
                            exit(1);
                        }
                        generate_expression(node->init_value, out);
                        if (strcmp(node->op_str, "+=") == 0) {
                            fprintf(out, "    addl %%eax, %s\n", gv->asm_name);
                            fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                        } else if (strcmp(node->op_str, "-=") == 0) {
                            fprintf(out, "    subl %%eax, %s\n", gv->asm_name);
                            fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                        } else if (strcmp(node->op_str, "*=") == 0) {
                            fprintf(out, "    imull %s, %%eax\n", gv->asm_name);
                            fprintf(out, "    movl %%eax, %s\n", gv->asm_name);
                        } else if (strcmp(node->op_str, "/=") == 0) {
                            fprintf(out, "    movl %%eax, %%ecx\n");
                            fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                            fprintf(out, "    cltd\n");
                            fprintf(out, "    idivl %%ecx\n");
                            fprintf(out, "    movl %%eax, %s\n", gv->asm_name);
                        } else if (strcmp(node->op_str, "%=") == 0) {
                            fprintf(out, "    movl %%eax, %%ecx\n");
                            fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                            fprintf(out, "    cltd\n");
                            fprintf(out, "    idivl %%ecx\n");
                            fprintf(out, "    movl %%edx, %s\n", gv->asm_name);
                            fprintf(out, "    movl %%edx, %%eax\n");
                        } else if (strcmp(node->op_str, "&=") == 0) {
                            fprintf(out, "    andl %%eax, %s\n", gv->asm_name);
                            fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                        } else if (strcmp(node->op_str, "|=") == 0) {
                            fprintf(out, "    orl %%eax, %s\n", gv->asm_name);
                            fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                        } else if (strcmp(node->op_str, "^=") == 0) {
                            fprintf(out, "    xorl %%eax, %s\n", gv->asm_name);
                            fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                        } else if (strcmp(node->op_str, "<<=") == 0) {
                            fprintf(out, "    movl %%eax, %%ecx\n");
                            fprintf(out, "    shll %%cl, %s\n", gv->asm_name);
                            fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                        } else if (strcmp(node->op_str, ">>=") == 0) {
                            fprintf(out, "    movl %%eax, %%ecx\n");
                            fprintf(out, "    sarl %%cl, %s\n", gv->asm_name);
                            fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                        }
                    } else if (current_func_namespace != NULL) {
                        StructDef* cdef = find_struct_def(current_func_namespace);
                        if (cdef != NULL) {
                            StructFieldInfo* f_info = find_struct_field(cdef, node->left->name);
                            if (f_info != NULL) {
                                int f_offset = f_info->offset;
                                if (f_info->is_const) {
                                    printf("Error semántico: no se puede modificar el miembro constante '%s' en la línea %d\n", node->left->name, node->line);
                                    exit(1);
                                }
                                generate_expression(node->init_value, out);
                                if (target_bits == 64) {
                                    fprintf(out, "    movq 16(%%rbp), %%rdx\n");
                                } else {
                                    fprintf(out, "    movl 8(%%ebp), %%edx\n");
                                }
                                if (strcmp(node->op_str, "+=") == 0) {
                                    fprintf(out, "    addl %%eax, %d(%%edx)\n", f_offset);
                                    fprintf(out, "    movl %d(%%edx), %%eax\n", f_offset);
                                } else if (strcmp(node->op_str, "-=") == 0) {
                                    fprintf(out, "    subl %%eax, %d(%%edx)\n", f_offset);
                                    fprintf(out, "    movl %d(%%edx), %%eax\n", f_offset);
                                } else if (strcmp(node->op_str, "*=") == 0) {
                                    fprintf(out, "    imull %d(%%edx), %%eax\n", f_offset);
                                    fprintf(out, "    movl %%eax, %d(%%edx)\n", f_offset);
                                } else if (strcmp(node->op_str, "/=") == 0) {
                                    fprintf(out, "    movl %%eax, %%ecx\n");
                                    fprintf(out, "    movl %d(%%edx), %%eax\n", f_offset);
                                    fprintf(out, "    cltd\n");
                                    fprintf(out, "    idivl %%ecx\n");
                                    fprintf(out, "    movl %%eax, %d(%%edx)\n", f_offset);
                                } else if (strcmp(node->op_str, "%=") == 0) {
                                    fprintf(out, "    movl %%eax, %%ecx\n");
                                    fprintf(out, "    movl %d(%%edx), %%eax\n", f_offset);
                                    fprintf(out, "    cltd\n");
                                    fprintf(out, "    idivl %%ecx\n");
                                    fprintf(out, "    movl %%edx, %d(%%edx)\n", f_offset);
                                    fprintf(out, "    movl %%edx, %%eax\n");
                                } else if (strcmp(node->op_str, "&=") == 0) {
                                    fprintf(out, "    andl %%eax, %d(%%edx)\n", f_offset);
                                    fprintf(out, "    movl %d(%%edx), %%eax\n", f_offset);
                                } else if (strcmp(node->op_str, "|=") == 0) {
                                    fprintf(out, "    orl %%eax, %d(%%edx)\n", f_offset);
                                    fprintf(out, "    movl %d(%%edx), %%eax\n", f_offset);
                                } else if (strcmp(node->op_str, "^=") == 0) {
                                    fprintf(out, "    xorl %%eax, %d(%%edx)\n", f_offset);
                                    fprintf(out, "    movl %d(%%edx), %%eax\n", f_offset);
                                } else if (strcmp(node->op_str, "<<=") == 0) {
                                    fprintf(out, "    movl %%eax, %%ecx\n");
                                    fprintf(out, "    shll %%cl, %d(%%edx)\n", f_offset);
                                    fprintf(out, "    movl %d(%%edx), %%eax\n", f_offset);
                                } else if (strcmp(node->op_str, ">>=") == 0) {
                                    fprintf(out, "    movl %%eax, %%ecx\n");
                                    fprintf(out, "    sarl %%cl, %d(%%edx)\n", f_offset);
                                    fprintf(out, "    movl %d(%%edx), %%eax\n", f_offset);
                                }
                            }
                        }
                    }
                }
            } else if (node->left->type == AST_SCOPED_IDENTIFIER) {
                GlobalVar* gv = find_global_var(node->left->name);
                if (gv != NULL) {
                    if (gv->is_const) {
                        printf("Error semántico: no se puede modificar la variable constante '%s' en la línea %d\n", gv->name, node->line);
                        exit(1);
                    }
                    generate_expression(node->init_value, out);
                    if (strcmp(node->op_str, "+=") == 0) {
                        fprintf(out, "    addl %%eax, %s\n", gv->asm_name);
                        fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                    } else if (strcmp(node->op_str, "-=") == 0) {
                        fprintf(out, "    subl %%eax, %s\n", gv->asm_name);
                        fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                    } else if (strcmp(node->op_str, "*=") == 0) {
                        fprintf(out, "    imull %s, %%eax\n", gv->asm_name);
                        fprintf(out, "    movl %%eax, %s\n", gv->asm_name);
                    } else if (strcmp(node->op_str, "/=") == 0) {
                        fprintf(out, "    movl %%eax, %%ecx\n");
                        fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                        fprintf(out, "    cltd\n");
                        fprintf(out, "    idivl %%ecx\n");
                        fprintf(out, "    movl %%eax, %s\n", gv->asm_name);
                    } else if (strcmp(node->op_str, "%=") == 0) {
                        fprintf(out, "    movl %%eax, %%ecx\n");
                        fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                        fprintf(out, "    cltd\n");
                        fprintf(out, "    idivl %%ecx\n");
                        fprintf(out, "    movl %%edx, %s\n", gv->asm_name);
                        fprintf(out, "    movl %%edx, %%eax\n");
                    } else if (strcmp(node->op_str, "&=") == 0) {
                        fprintf(out, "    andl %%eax, %s\n", gv->asm_name);
                        fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                    } else if (strcmp(node->op_str, "|=") == 0) {
                        fprintf(out, "    orl %%eax, %s\n", gv->asm_name);
                        fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                    } else if (strcmp(node->op_str, "^=") == 0) {
                        fprintf(out, "    xorl %%eax, %s\n", gv->asm_name);
                        fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                    } else if (strcmp(node->op_str, "<<=") == 0) {
                        fprintf(out, "    movl %%eax, %%ecx\n");
                        fprintf(out, "    shll %%cl, %s\n", gv->asm_name);
                        fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                    } else if (strcmp(node->op_str, ">>=") == 0) {
                        fprintf(out, "    movl %%eax, %%ecx\n");
                        fprintf(out, "    sarl %%cl, %s\n", gv->asm_name);
                        fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                    }
                }
            } else if (node->left->type == AST_INDEX_EXPR) {
                int esz = get_expression_element_size(node->left->left);
                int scale = (esz == 1) ? 1 : ((esz == 8) ? 8 : 4);
                if (target_bits == 64) {
                    generate_expression(node->left->expr, out);
                    fprintf(out, "    pushq %%rax\n");
                    generate_expression(node->left->left, out);
                    fprintf(out, "    pushq %%rax\n");
                    generate_expression(node->init_value, out);
                    fprintf(out, "    popq %%rdx\n");
                    fprintf(out, "    popq %%rcx\n");
                    fprintf(out, "    leaq (%%rdx, %%rcx, %d), %%rdx\n", scale);
                } else {
                    generate_expression(node->left->expr, out);
                    fprintf(out, "    pushl %%eax\n");
                    generate_expression(node->left->left, out);
                    fprintf(out, "    pushl %%eax\n");
                    generate_expression(node->init_value, out);
                    fprintf(out, "    movl (%%esp), %%edx\n");
                    fprintf(out, "    movl 4(%%esp), %%ecx\n");
                    fprintf(out, "    addl $8, %%esp\n");
                    fprintf(out, "    leal (%%edx, %%ecx, %d), %%edx\n", scale);
                }
                if (strcmp(node->op_str, "+=") == 0) {
                    fprintf(out, "    addl %%eax, (%%edx)\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                } else if (strcmp(node->op_str, "-=") == 0) {
                    fprintf(out, "    subl %%eax, (%%edx)\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                } else if (strcmp(node->op_str, "*=") == 0) {
                    fprintf(out, "    imull (%%edx), %%eax\n");
                    fprintf(out, "    movl %%eax, (%%edx)\n");
                } else if (strcmp(node->op_str, "/=") == 0) {
                    fprintf(out, "    movl %%eax, %%ecx\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                    fprintf(out, "    cltd\n");
                    fprintf(out, "    idivl %%ecx\n");
                    fprintf(out, "    movl %%eax, (%%edx)\n");
                } else if (strcmp(node->op_str, "%=") == 0) {
                    fprintf(out, "    movl %%eax, %%ecx\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                    fprintf(out, "    cltd\n");
                    fprintf(out, "    idivl %%ecx\n");
                    fprintf(out, "    movl %%edx, (%%edx)\n");
                    fprintf(out, "    movl %%edx, %%eax\n");
                } else if (strcmp(node->op_str, "&=") == 0) {
                    fprintf(out, "    andl %%eax, (%%edx)\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                } else if (strcmp(node->op_str, "|=") == 0) {
                    fprintf(out, "    orl %%eax, (%%edx)\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                } else if (strcmp(node->op_str, "^=") == 0) {
                    fprintf(out, "    xorl %%eax, (%%edx)\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                } else if (strcmp(node->op_str, "<<=") == 0) {
                    fprintf(out, "    movl %%eax, %%ecx\n");
                    fprintf(out, "    shll %%cl, (%%edx)\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                } else if (strcmp(node->op_str, ">>=") == 0) {
                    fprintf(out, "    movl %%eax, %%ecx\n");
                    fprintf(out, "    sarl %%cl, (%%edx)\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                }
            } else if (node->left->type == AST_MEMBER_EXPR) {
                MemberResolution res;
                if (resolve_member_access(node->left, &res, out, 1)) {
                    if (res.is_const) {
                        printf("Error semántico: no se puede modificar el miembro constante '%s' en la línea %d\n", node->left->name, node->line);
                        exit(1);
                    }
                    if (res.is_pointer) {
                        if (target_bits == 64) {
                            fprintf(out, "    pushq %%rax\n");
                            generate_expression(node->init_value, out);
                            fprintf(out, "    popq %%rdx\n");
                        } else {
                            fprintf(out, "    pushl %%eax\n");
                            generate_expression(node->init_value, out);
                            fprintf(out, "    movl (%%esp), %%edx\n");
                            fprintf(out, "    addl $4, %%esp\n");
                        }
                        if (strcmp(node->op_str, "+=") == 0) {
                            fprintf(out, "    addl %%eax, %d(%%edx)\n", res.ptr_offset);
                            fprintf(out, "    movl %d(%%edx), %%eax\n", res.ptr_offset);
                        } else if (strcmp(node->op_str, "-=") == 0) {
                            fprintf(out, "    subl %%eax, %d(%%edx)\n", res.ptr_offset);
                            fprintf(out, "    movl %d(%%edx), %%eax\n", res.ptr_offset);
                        } else if (strcmp(node->op_str, "*=") == 0) {
                            fprintf(out, "    imull %d(%%edx), %%eax\n", res.ptr_offset);
                            fprintf(out, "    movl %%eax, %d(%%edx)\n", res.ptr_offset);
                        } else if (strcmp(node->op_str, "/=") == 0) {
                            fprintf(out, "    movl %%eax, %%ecx\n");
                            fprintf(out, "    movl %d(%%edx), %%eax\n", res.ptr_offset);
                            fprintf(out, "    cltd\n");
                            fprintf(out, "    idivl %%ecx\n");
                            fprintf(out, "    movl %%eax, %d(%%edx)\n", res.ptr_offset);
                        } else if (strcmp(node->op_str, "%=") == 0) {
                            fprintf(out, "    movl %%eax, %%ecx\n");
                            fprintf(out, "    movl %d(%%edx), %%eax\n", res.ptr_offset);
                            fprintf(out, "    cltd\n");
                            fprintf(out, "    idivl %%ecx\n");
                            fprintf(out, "    movl %%edx, %d(%%edx)\n", res.ptr_offset);
                            fprintf(out, "    movl %%edx, %%eax\n");
                        } else if (strcmp(node->op_str, "&=") == 0) {
                            fprintf(out, "    andl %%eax, %d(%%edx)\n", res.ptr_offset);
                            fprintf(out, "    movl %d(%%edx), %%eax\n", res.ptr_offset);
                        } else if (strcmp(node->op_str, "|=") == 0) {
                            fprintf(out, "    orl %%eax, %d(%%edx)\n", res.ptr_offset);
                            fprintf(out, "    movl %d(%%edx), %%eax\n", res.ptr_offset);
                        } else if (strcmp(node->op_str, "^=") == 0) {
                            fprintf(out, "    xorl %%eax, %d(%%edx)\n", res.ptr_offset);
                            fprintf(out, "    movl %d(%%edx), %%eax\n", res.ptr_offset);
                        } else if (strcmp(node->op_str, "<<=") == 0) {
                            fprintf(out, "    movl %%eax, %%ecx\n");
                            fprintf(out, "    shll %%cl, %d(%%edx)\n", res.ptr_offset);
                            fprintf(out, "    movl %d(%%edx), %%eax\n", res.ptr_offset);
                        } else if (strcmp(node->op_str, ">>=") == 0) {
                            fprintf(out, "    movl %%eax, %%ecx\n");
                            fprintf(out, "    sarl %%cl, %d(%%edx)\n", res.ptr_offset);
                            fprintf(out, "    movl %d(%%edx), %%eax\n", res.ptr_offset);
                        }
                    } else {
                        const char* bp = (target_bits == 64) ? "rbp" : "ebp";
                        generate_expression(node->init_value, out);
                        if (strcmp(node->op_str, "+=") == 0) {
                            fprintf(out, "    addl %%eax, %d(%%%s)\n", res.stack_offset, bp);
                            fprintf(out, "    movl %d(%%%s), %%eax\n", res.stack_offset, bp);
                        } else if (strcmp(node->op_str, "-=") == 0) {
                            fprintf(out, "    subl %%eax, %d(%%%s)\n", res.stack_offset, bp);
                            fprintf(out, "    movl %d(%%%s), %%eax\n", res.stack_offset, bp);
                        } else if (strcmp(node->op_str, "*=") == 0) {
                            fprintf(out, "    imull %d(%%%s), %%eax\n", res.stack_offset, bp);
                            fprintf(out, "    movl %%eax, %d(%%%s)\n", res.stack_offset, bp);
                        } else if (strcmp(node->op_str, "/=") == 0) {
                            fprintf(out, "    movl %%eax, %%ecx\n");
                            fprintf(out, "    movl %d(%%%s), %%eax\n", res.stack_offset, bp);
                            fprintf(out, "    cltd\n");
                            fprintf(out, "    idivl %%ecx\n");
                            fprintf(out, "    movl %%eax, %d(%%%s)\n", res.stack_offset, bp);
                        } else if (strcmp(node->op_str, "%=") == 0) {
                            fprintf(out, "    movl %%eax, %%ecx\n");
                            fprintf(out, "    movl %d(%%%s), %%eax\n", res.stack_offset, bp);
                            fprintf(out, "    cltd\n");
                            fprintf(out, "    idivl %%ecx\n");
                            fprintf(out, "    movl %%edx, %d(%%%s)\n", res.stack_offset, bp);
                            fprintf(out, "    movl %%edx, %%eax\n");
                        } else if (strcmp(node->op_str, "&=") == 0) {
                            fprintf(out, "    andl %%eax, %d(%%%s)\n", res.stack_offset, bp);
                            fprintf(out, "    movl %d(%%%s), %%eax\n", res.stack_offset, bp);
                        } else if (strcmp(node->op_str, "|=") == 0) {
                            fprintf(out, "    orl %%eax, %d(%%%s)\n", res.stack_offset, bp);
                            fprintf(out, "    movl %d(%%%s), %%eax\n", res.stack_offset, bp);
                        } else if (strcmp(node->op_str, "^=") == 0) {
                            fprintf(out, "    xorl %%eax, %d(%%%s)\n", res.stack_offset, bp);
                            fprintf(out, "    movl %d(%%%s), %%eax\n", res.stack_offset, bp);
                        } else if (strcmp(node->op_str, "<<=") == 0) {
                            fprintf(out, "    movl %%eax, %%ecx\n");
                            fprintf(out, "    shll %%cl, %d(%%%s)\n", res.stack_offset, bp);
                            fprintf(out, "    movl %d(%%%s), %%eax\n", res.stack_offset, bp);
                        } else if (strcmp(node->op_str, ">>=") == 0) {
                            fprintf(out, "    movl %%eax, %%ecx\n");
                            fprintf(out, "    sarl %%cl, %d(%%%s)\n", res.stack_offset, bp);
                            fprintf(out, "    movl %d(%%%s), %%eax\n", res.stack_offset, bp);
                        }
                    }
                }
            } else if (node->left->type == AST_UNARY_EXPR && node->left->op == '*') {
                if (node->left->left->type == AST_IDENTIFIER) {
                    Symbol* psym = find_symbol(node->left->left->name);
                    if (psym != NULL && psym->type_name != NULL && strstr(psym->type_name, "const") != NULL) {
                        printf("Error semántico: no se puede modificar el valor apuntado por un puntero a constante '%s' en la línea %d\n", psym->name, node->line);
                        exit(1);
                    }
                }
                generate_expression(node->left->left, out);
                if (target_bits == 64) {
                    fprintf(out, "    pushq %%rax\n");
                    generate_expression(node->init_value, out);
                    fprintf(out, "    popq %%rdx\n");
                } else {
                    fprintf(out, "    pushl %%eax\n");
                    generate_expression(node->init_value, out);
                    fprintf(out, "    movl (%%esp), %%edx\n");
                    fprintf(out, "    addl $4, %%esp\n");
                }
                if (strcmp(node->op_str, "+=") == 0) {
                    fprintf(out, "    addl %%eax, (%%edx)\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                } else if (strcmp(node->op_str, "-=") == 0) {
                    fprintf(out, "    subl %%eax, (%%edx)\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                } else if (strcmp(node->op_str, "*=") == 0) {
                    fprintf(out, "    imull (%%edx), %%eax\n");
                    fprintf(out, "    movl %%eax, (%%edx)\n");
                } else if (strcmp(node->op_str, "/=") == 0) {
                    fprintf(out, "    movl %%eax, %%ecx\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                    fprintf(out, "    cltd\n");
                    fprintf(out, "    idivl %%ecx\n");
                    fprintf(out, "    movl %%eax, (%%edx)\n");
                } else if (strcmp(node->op_str, "%=") == 0) {
                    fprintf(out, "    movl %%eax, %%ecx\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                    fprintf(out, "    cltd\n");
                    fprintf(out, "    idivl %%ecx\n");
                    fprintf(out, "    movl %%edx, (%%edx)\n");
                    fprintf(out, "    movl %%edx, %%eax\n");
                } else if (strcmp(node->op_str, "&=") == 0) {
                    fprintf(out, "    andl %%eax, (%%edx)\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                } else if (strcmp(node->op_str, "|=") == 0) {
                    fprintf(out, "    orl %%eax, (%%edx)\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                } else if (strcmp(node->op_str, "^=") == 0) {
                    fprintf(out, "    xorl %%eax, (%%edx)\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                } else if (strcmp(node->op_str, "<<=") == 0) {
                    fprintf(out, "    movl %%eax, %%ecx\n");
                    fprintf(out, "    shll %%cl, (%%edx)\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                } else if (strcmp(node->op_str, ">>=") == 0) {
                    fprintf(out, "    movl %%eax, %%ecx\n");
                    fprintf(out, "    sarl %%cl, (%%edx)\n");
                    fprintf(out, "    movl (%%edx), %%eax\n");
                }
            }
            break;
        }

        case AST_UNARY_EXPR:
            if (node->op == '&') {
                if (node->left->type == AST_IDENTIFIER) {
                    Symbol* sym = find_symbol(node->left->name);
                    if (sym != NULL) {
                        sym->is_used = 1;
                        if (sym->is_static && sym->asm_name != NULL) {
                            if (target_bits == 64) {
                                fprintf(out, "    leaq %s(%%rip), %%rax\n", sym->asm_name);
                            } else {
                                fprintf(out, "    leal %s, %%eax\n", sym->asm_name);
                            }
                        } else {
                            if (target_bits == 64) {
                                fprintf(out, "    leaq %d(%%rbp), %%rax\n", sym->stack_offset);
                            } else {
                                fprintf(out, "    leal %d(%%ebp), %%eax\n", sym->stack_offset);
                            }
                        }
                    } else {
                        GlobalVar* gv = find_global_var(node->left->name);
                        if (gv != NULL) {
                            if (target_bits == 64) {
                                fprintf(out, "    leaq %s(%%rip), %%rax\n", gv->asm_name);
                            } else {
                                fprintf(out, "    leal %s, %%eax\n", gv->asm_name);
                            }
                        } else {
                            if (target_bits == 64) {
                                fprintf(out, "    xorq %%rax, %%rax\n");
                            } else {
                                fprintf(out, "    xorl %%eax, %%eax\n");
                            }
                        }
                    }
                } else if (node->left->type == AST_SCOPED_IDENTIFIER) {
                    GlobalVar* gv = find_global_var(node->left->name);
                    if (gv != NULL) {
                        if (target_bits == 64) {
                            fprintf(out, "    leaq %s(%%rip), %%rax\n", gv->asm_name);
                        } else {
                            fprintf(out, "    leal %s, %%eax\n", gv->asm_name);
                        }
                    } else {
                        if (target_bits == 64) {
                            fprintf(out, "    xorq %%rax, %%rax\n");
                        } else {
                            fprintf(out, "    xorl %%eax, %%eax\n");
                        }
                    }
                } else if (node->left->type == AST_MEMBER_EXPR) {
                    MemberResolution res;
                    if (resolve_member_access(node->left, &res, out, 1)) {
                        if (res.is_pointer) {
                            if (res.ptr_offset > 0) {
                                if (target_bits == 64) fprintf(out, "    addq $%d, %%rax\n", res.ptr_offset);
                                else fprintf(out, "    addl $%d, %%eax\n", res.ptr_offset);
                            }
                        } else {
                            if (target_bits == 64) fprintf(out, "    leaq %d(%%rbp), %%rax\n", res.stack_offset);
                            else fprintf(out, "    leal %d(%%ebp), %%eax\n", res.stack_offset);
                        }
                        break;
                    }
                    if (target_bits == 64) fprintf(out, "    xorq %%rax, %%rax\n");
                    else fprintf(out, "    xorl %%eax, %%eax\n");
                } else if (node->left->type == AST_INDEX_EXPR) {
                    ASTNode* arr_node = node->left->left;
                    ASTNode* idx_node = node->left->expr;
                    if (idx_node->type == AST_NUMBER) {
                        int idx = (int)idx_node->int_value;
                        generate_expression(arr_node, out);
                        if (target_bits == 64) {
                            if (idx * 4 != 0) fprintf(out, "    addq $%d, %%rax\n", idx * 4);
                        } else {
                            if (idx * 4 != 0) fprintf(out, "    addl $%d, %%eax\n", idx * 4);
                        }
                    } else {
                        generate_expression(arr_node, out);
                        if (target_bits == 64) fprintf(out, "    pushq %%rax\n");
                        else fprintf(out, "    pushl %%eax\n");
                        generate_expression(idx_node, out);
                        if (target_bits == 64) {
                            fprintf(out, "    movslq %%eax, %%rcx\n");
                            fprintf(out, "    popq %%rax\n");
                            fprintf(out, "    leaq (%%rax, %%rcx, 4), %%rax\n");
                        } else {
                            fprintf(out, "    movl %%eax, %%ecx\n");
                            fprintf(out, "    popl %%eax\n");
                            fprintf(out, "    leal (%%eax, %%ecx, 4), %%eax\n");
                        }
                    }
                } else if (node->left->type == AST_UNARY_EXPR && node->left->op == '*') {
                    generate_expression(node->left->left, out);
                } else {
                    generate_expression(node->left, out);
                }
            } else if (node->op == '*') {
                generate_expression(node->left, out);
                if (target_bits == 64) {
                    if (is_64bit_expr(node)) {
                        fprintf(out, "    movq (%%rax), %%rax\n");
                    } else {
                        fprintf(out, "    movl (%%rax), %%eax\n");
                    }
                } else {
                    fprintf(out, "    movl (%%eax), %%eax\n");
                }
            } else if (node->op == '-') {
                generate_expression(node->left, out);
                fprintf(out, "    negl %%eax\n");
            } else if (node->op == '!') {
                generate_expression(node->left, out);
                fprintf(out, "    testl %%eax, %%eax\n");
                fprintf(out, "    sete %%al\n");
                fprintf(out, "    movzbl %%al, %%eax\n");
            } else if (node->op == '~') {
                generate_expression(node->left, out);
                fprintf(out, "    notl %%eax\n");
            }
            break;
            
        case AST_SCOPED_IDENTIFIER: {
            GlobalVar* gv = find_global_var(node->name);
            if (gv != NULL) {
                if (gv->is_string || gv->is_array) {
                    fprintf(out, "    leal %s, %%eax\n", gv->asm_name);
                } else if (gv->is_const && gv->string_val == NULL && (gv->init_node == NULL || gv->init_node->type == AST_NUMBER)) {
                    fprintf(out, "    movl $%d, %%eax\n", gv->int_val);
                } else {
                    fprintf(out, "    movl %s, %%eax\n", gv->asm_name);
                }
            } else {
                int eval = 0;
                if (find_constant(node->name, &eval)) {
                    if (eval == 0) fprintf(out, "    xorl %%eax, %%eax\n");
                    else fprintf(out, "    movl $%d, %%eax\n", eval);
                } else {
                    fprintf(out, "    xorl %%eax, %%eax\n");
                }
            }
            break;
        }
            
        case AST_MEMBER_EXPR: {
            MemberResolution res;
            if (resolve_member_access(node, &res, out, 1)) {
                if (res.is_pointer) {
                    if (res.is_string || strstr(res.type_name, "[") != NULL) {
                        if (res.ptr_offset > 0) {
                            if (target_bits == 64) fprintf(out, "    addq $%d, %%rax\n", res.ptr_offset);
                            else fprintf(out, "    addl $%d, %%eax\n", res.ptr_offset);
                        }
                    } else {
                        if (target_bits == 64) {
                            if (is_64bit_expr(node)) fprintf(out, "    movq %d(%%rax), %%rax\n", res.ptr_offset);
                            else fprintf(out, "    movl %d(%%rax), %%eax\n", res.ptr_offset);
                        } else {
                            fprintf(out, "    movl %d(%%eax), %%eax\n", res.ptr_offset);
                        }
                    }
                } else {
                    const char* bp = (target_bits == 64) ? "rbp" : "ebp";
                    if (res.is_string || strstr(res.type_name, "[") != NULL) {
                        if (target_bits == 64) fprintf(out, "    leaq %d(%%rbp), %%rax\n", res.stack_offset);
                        else fprintf(out, "    leal %d(%%ebp), %%eax\n", res.stack_offset);
                    } else {
                        if (target_bits == 64 && is_64bit_expr(node)) fprintf(out, "    movq %d(%%rbp), %%rax\n", res.stack_offset);
                        else fprintf(out, "    movl %d(%%%s), %%eax\n", res.stack_offset, bp);
                    }
                }
                break;
            }
            generate_expression(node->left, out);
            break;
        }

        case AST_TUPLE: {
            ASTNode* first = node->args;
            if (first) {
                generate_expression(first, out);
                ASTNode* second = first->next;
                if (second) {
                    if (target_bits == 64) {
                        fprintf(out, "    pushq %%rax\n");
                        generate_expression(second, out);
                        fprintf(out, "    movq %%rax, %%rdx\n");
                        fprintf(out, "    popq %%rax\n");
                    } else {
                        fprintf(out, "    pushl %%eax\n");
                        generate_expression(second, out);
                        fprintf(out, "    movl %%eax, %%edx\n");
                        fprintf(out, "    popl %%eax\n");
                    }
                }
            }
            break;
        }
            
        case AST_BINARY_EXPR: {
            if (is_any_float_expr(node)) {
                int is_dbl = is_double_expr(node);
                int left_flt = is_any_float_expr(node->left);
                int right_flt = is_any_float_expr(node->right);

                generate_expression(node->left, out);
                if (!left_flt) {
                    if (is_dbl) fprintf(out, "    cvtsi2sd %%eax, %%xmm0\n");
                    else fprintf(out, "    cvtsi2ss %%eax, %%xmm0\n");
                } else if (is_dbl && !is_double_expr(node->left)) {
                    fprintf(out, "    cvtss2sd %%xmm0, %%xmm0\n");
                }

                if (target_bits == 64) {
                    fprintf(out, "    subq $16, %%rsp\n");
                    fprintf(out, "    movsd %%xmm0, (%%rsp)\n");
                } else {
                    fprintf(out, "    subl $8, %%esp\n");
                    fprintf(out, "    movsd %%xmm0, (%%esp)\n");
                }

                generate_expression(node->right, out);
                if (!right_flt) {
                    if (is_dbl) fprintf(out, "    cvtsi2sd %%eax, %%xmm0\n");
                    else fprintf(out, "    cvtsi2ss %%eax, %%xmm0\n");
                } else if (is_dbl && !is_double_expr(node->right)) {
                    fprintf(out, "    cvtss2sd %%xmm0, %%xmm0\n");
                }

                if (is_dbl) fprintf(out, "    movsd %%xmm0, %%xmm1\n");
                else fprintf(out, "    movss %%xmm0, %%xmm1\n");

                if (target_bits == 64) {
                    fprintf(out, "    movsd (%%rsp), %%xmm0\n");
                    fprintf(out, "    addq $16, %%rsp\n");
                } else {
                    fprintf(out, "    movsd (%%esp), %%xmm0\n");
                    fprintf(out, "    addl $8, %%esp\n");
                }

                if (node->op == '+') {
                    if (is_dbl) fprintf(out, "    addsd %%xmm1, %%xmm0\n");
                    else fprintf(out, "    addss %%xmm1, %%xmm0\n");
                } else if (node->op == '-') {
                    if (is_dbl) fprintf(out, "    subsd %%xmm1, %%xmm0\n");
                    else fprintf(out, "    subss %%xmm1, %%xmm0\n");
                } else if (node->op == '*') {
                    if (is_dbl) fprintf(out, "    mulsd %%xmm1, %%xmm0\n");
                    else fprintf(out, "    mulss %%xmm1, %%xmm0\n");
                } else if (node->op == '/') {
                    if (is_dbl) fprintf(out, "    divsd %%xmm1, %%xmm0\n");
                    else fprintf(out, "    divss %%xmm1, %%xmm0\n");
                } else if (node->op == '<' || node->op == '>' || node->op == 'L' ||
                           node->op == 'G' || node->op == 'E' || node->op == 'N') {
                    if (is_dbl) fprintf(out, "    ucomisd %%xmm1, %%xmm0\n");
                    else fprintf(out, "    ucomiss %%xmm1, %%xmm0\n");
                    if (node->op == '<') fprintf(out, "    setb %%al\n");
                    else if (node->op == '>') fprintf(out, "    seta %%al\n");
                    else if (node->op == 'L') fprintf(out, "    setbe %%al\n");
                    else if (node->op == 'G') fprintf(out, "    setae %%al\n");
                    else if (node->op == 'E') fprintf(out, "    sete %%al\n");
                    else if (node->op == 'N') fprintf(out, "    setne %%al\n");
                    fprintf(out, "    movzbl %%al, %%eax\n");
                }
                break;
            }

            // Constant Folding si ambos operandos son números o NULL
            if ((node->left->type == AST_NUMBER || node->left->type == AST_NULL) &&
                (node->right->type == AST_NUMBER || node->right->type == AST_NULL)) {
                int lv = (node->left->type == AST_NULL) ? 0 : node->left->int_value;
                int rv = (node->right->type == AST_NULL) ? 0 : node->right->int_value;
                int res = 0;
                int folded = 1;
                if (node->op == '+') res = lv + rv;
                else if (node->op == '-') res = lv - rv;
                else if (node->op == '*') res = lv * rv;
                else if (node->op == '/' && rv != 0) res = lv / rv;
                else if (node->op == '%' && rv != 0) res = lv % rv;
                else if (node->op == '&') res = lv & rv;
                else if (node->op == '|') res = lv | rv;
                else if (node->op == '^') res = lv ^ rv;
                else if (node->op == 'S') res = lv << rv;
                else if (node->op == 'R') res = lv >> rv;
                else if (node->op == '<') res = (lv < rv);
                else if (node->op == '>') res = (lv > rv);
                else if (node->op == 'L') res = (lv <= rv);
                else if (node->op == 'G') res = (lv >= rv);
                else if (node->op == 'E') res = (lv == rv);
                else if (node->op == 'N') res = (lv != rv);
                else if (node->op == 'A') res = (lv && rv);
                else if (node->op == 'O') res = (lv || rv);
                else folded = 0;
                
                if (folded) {
                    if (res == 0) fprintf(out, "    xorl %%eax, %%eax\n");
                    else fprintf(out, "    movl $%d, %%eax\n", res);
                    break;
                }
            }
            
            // Reordenar para conmutativos
            ASTNode* left_op = node->left;
            ASTNode* right_op = node->right;
            if (((left_op->type == AST_NUMBER || left_op->type == AST_NULL) && (right_op->type != AST_NUMBER && right_op->type != AST_NULL)) ||
                (left_op->type == AST_IDENTIFIER && right_op->type != AST_IDENTIFIER && right_op->type != AST_NUMBER && right_op->type != AST_NULL)) {
                if (node->op == '+' || node->op == '*' || node->op == '&' || node->op == '|' || node->op == '^') {
                    left_op = node->right;
                    right_op = node->left;
                }
            }
            
            // Operación directa con constante inmediata para aritmética simple y bitwise
            if ((right_op->type == AST_NUMBER || right_op->type == AST_NULL) && (node->op == '+' || node->op == '-' || node->op == '*' || node->op == '/' ||
                                                 node->op == '%' ||
                                                 node->op == '&' || node->op == '|' || node->op == '^' ||
                                                 node->op == 'S' || node->op == 'R')) {
                generate_expression(left_op, out);
                int imm = (right_op->type == AST_NULL) ? 0 : right_op->int_value;
                if (node->op == '+') {
                    if (imm == 1) fprintf(out, "    incl %%eax\n");
                    else if (imm == -1) fprintf(out, "    decl %%eax\n");
                    else if (imm != 0) fprintf(out, "    addl $%d, %%eax\n", imm);
                } else if (node->op == '-') {
                    if (imm == 1) fprintf(out, "    decl %%eax\n");
                    else if (imm == -1) fprintf(out, "    incl %%eax\n");
                    else if (imm != 0) fprintf(out, "    subl $%d, %%eax\n", imm);
                } else if (node->op == '*') {
                    if (imm == 0) fprintf(out, "    xorl %%eax, %%eax\n");
                    else if (imm == 1) { /* no-op */ }
                    else if (imm == -1) fprintf(out, "    negl %%eax\n");
                    else if (imm == 2) fprintf(out, "    addl %%eax, %%eax\n");
                    else if (imm == 3) fprintf(out, "    leal (%%eax, %%eax, 2), %%eax\n");
                    else if (imm == 5) fprintf(out, "    leal (%%eax, %%eax, 4), %%eax\n");
                    else if (imm == 6) {
                        fprintf(out, "    leal (%%eax, %%eax, 2), %%eax\n");
                        fprintf(out, "    addl %%eax, %%eax\n");
                    } else if (imm == 9) fprintf(out, "    leal (%%eax, %%eax, 8), %%eax\n");
                    else if (imm == 10) {
                        fprintf(out, "    leal (%%eax, %%eax, 4), %%eax\n");
                        fprintf(out, "    addl %%eax, %%eax\n");
                    } else if (imm > 0 && (imm & (imm - 1)) == 0) {
                        int shift = 0;
                        while ((1 << shift) < imm) shift++;
                        fprintf(out, "    shll $%d, %%eax\n", shift);
                    } else fprintf(out, "    imull $%d, %%eax\n", imm);
                } else if (node->op == '/') {
                    emit_fast_div_const(imm, out);
                } else if (node->op == '%') {
                    emit_fast_mod_const(imm, out);
                } else if (node->op == '&') {
                    if (imm == 0) fprintf(out, "    xorl %%eax, %%eax\n");
                    else if (imm != -1) fprintf(out, "    andl $%d, %%eax\n", imm);
                } else if (node->op == '|') {
                    if (imm != 0) fprintf(out, "    orl $%d, %%eax\n", imm);
                } else if (node->op == '^') {
                    if (imm == -1) fprintf(out, "    notl %%eax\n");
                    else if (imm != 0) fprintf(out, "    xorl $%d, %%eax\n", imm);
                } else if (node->op == 'S') { // <<
                    if (imm > 0) fprintf(out, "    shll $%d, %%eax\n", imm);
                } else if (node->op == 'R') { // >>
                    if (imm > 0) fprintf(out, "    sarl $%d, %%eax\n", imm);
                }
                break;
            }

            // Operación directa con operando en memoria (variables sin stack push/pop)
            char mem_ref[64];
            int is_left_64 = (target_bits == 64 && is_64bit_expr(left_op));
            int is_right_64 = (target_bits == 64 && is_64bit_expr(right_op));
            if (get_identifier_memory_ref(right_op, mem_ref) &&
                (node->op == '+' || node->op == '-' || node->op == '*' ||
                 node->op == '/' || node->op == '%' ||
                 node->op == '&' || node->op == '|' || node->op == '^')) {
                // Si el operando izquierdo es puntero/64-bit y el derecho es entero de 32 bits en registro/memoria,
                // no podemos hacer addq con un registro de 32-bits (e.g. addq %r12d, %rax es inválido).
                if (target_bits == 64 && is_left_64 && !is_right_64) {
                    // Caer al caso general que maneja la promoción correctamente
                } else {
                    int is_mem_64 = is_left_64 || is_right_64;
                    generate_expression(left_op, out);
                    if (node->op == '+') {
                        if (is_mem_64) fprintf(out, "    addq %s, %%rax\n", mem_ref);
                        else fprintf(out, "    addl %s, %%eax\n", mem_ref);
                    } else if (node->op == '-') {
                        if (is_mem_64) fprintf(out, "    subq %s, %%rax\n", mem_ref);
                        else fprintf(out, "    subl %s, %%eax\n", mem_ref);
                    } else if (node->op == '*') {
                        if (is_mem_64) fprintf(out, "    imulq %s, %%rax\n", mem_ref);
                        else fprintf(out, "    imull %s, %%eax\n", mem_ref);
                    } else if (node->op == '/') {
                        if (is_mem_64) {
                            fprintf(out, "    cqto\n");
                            fprintf(out, "    idivq %s\n", mem_ref);
                        } else {
                            fprintf(out, "    cltd\n");
                            fprintf(out, "    idivl %s\n", mem_ref);
                        }
                    } else if (node->op == '%') {
                        if (is_mem_64) {
                            fprintf(out, "    cqto\n");
                            fprintf(out, "    idivq %s\n", mem_ref);
                            fprintf(out, "    movq %%rdx, %%rax\n");
                        } else {
                            fprintf(out, "    cltd\n");
                            fprintf(out, "    idivl %s\n", mem_ref);
                            fprintf(out, "    movl %%edx, %%eax\n");
                        }
                    } else if (node->op == '&') {
                        if (is_mem_64) fprintf(out, "    andq %s, %%rax\n", mem_ref);
                        else fprintf(out, "    andl %s, %%eax\n", mem_ref);
                    } else if (node->op == '|') {
                        if (is_mem_64) fprintf(out, "    orq %s, %%rax\n", mem_ref);
                        else fprintf(out, "    orl %s, %%eax\n", mem_ref);
                    } else if (node->op == '^') {
                        if (is_mem_64) fprintf(out, "    xorq %s, %%rax\n", mem_ref);
                        else fprintf(out, "    xorl %s, %%eax\n", mem_ref);
                    }
                    break;
                }
            }

            // Operación directa con constante inmediata para comparaciones
            char cmp_op = node->op;
            ASTNode* cmp_left = node->left;
            ASTNode* cmp_right = node->right;
            int is_cmp = (cmp_op == '<' || cmp_op == '>' || cmp_op == 'L' || cmp_op == 'G' || cmp_op == 'E' || cmp_op == 'N');
            if (is_cmp) {
                if (cmp_right->type == AST_NUMBER || cmp_right->type == AST_NULL) {
                    generate_expression(cmp_left, out);
                    int imm = (cmp_right->type == AST_NULL) ? 0 : cmp_right->int_value;
                    if (imm == 0 && (cmp_op == 'E' || cmp_op == 'N')) {
                        fprintf(out, "    testl %%eax, %%eax\n");
                    } else {
                        fprintf(out, "    cmpl $%d, %%eax\n", imm);
                    }
                    if (cmp_op == '<') fprintf(out, "    setl %%al\n");
                    else if (cmp_op == '>') fprintf(out, "    setg %%al\n");
                    else if (cmp_op == 'L') fprintf(out, "    setle %%al\n");
                    else if (cmp_op == 'G') fprintf(out, "    setge %%al\n");
                    else if (cmp_op == 'E') fprintf(out, "    sete %%al\n");
                    else if (cmp_op == 'N') fprintf(out, "    setne %%al\n");
                    fprintf(out, "    movzbl %%al, %%eax\n");
                    break;
                } else if (cmp_left->type == AST_NUMBER || cmp_left->type == AST_NULL) {
                    generate_expression(cmp_right, out);
                    int imm = (cmp_left->type == AST_NULL) ? 0 : cmp_left->int_value;
                    if (imm == 0 && (cmp_op == 'E' || cmp_op == 'N')) {
                        fprintf(out, "    testl %%eax, %%eax\n");
                    } else {
                        fprintf(out, "    cmpl $%d, %%eax\n", imm);
                    }
                    if (cmp_op == '<') fprintf(out, "    setg %%al\n");
                    else if (cmp_op == '>') fprintf(out, "    setl %%al\n");
                    else if (cmp_op == 'L') fprintf(out, "    setge %%al\n");
                    else if (cmp_op == 'G') fprintf(out, "    setle %%al\n");
                    else if (cmp_op == 'E') fprintf(out, "    sete %%al\n");
                    else if (cmp_op == 'N') fprintf(out, "    setne %%al\n");
                    fprintf(out, "    movzbl %%al, %%eax\n");
                    break;
                } else if (get_identifier_memory_ref(cmp_right, mem_ref)) {
                    generate_expression(cmp_left, out);
                    if (target_bits == 64 && (is_64bit_expr(cmp_left) || is_64bit_expr(cmp_right))) {
                        fprintf(out, "    cmpq %s, %%rax\n", mem_ref);
                    } else {
                        fprintf(out, "    cmpl %s, %%eax\n", mem_ref);
                    }
                    if (cmp_op == '<') fprintf(out, "    setl %%al\n");
                    else if (cmp_op == '>') fprintf(out, "    setg %%al\n");
                    else if (cmp_op == 'L') fprintf(out, "    setle %%al\n");
                    else if (cmp_op == 'G') fprintf(out, "    setge %%al\n");
                    else if (cmp_op == 'E') fprintf(out, "    sete %%al\n");
                    else if (cmp_op == 'N') fprintf(out, "    setne %%al\n");
                    fprintf(out, "    movzbl %%al, %%eax\n");
                    break;
                }
            }
            
            // Cortocircuito para operadores lógicos && y ||
            if (node->op == 'A') { // && (Short-circuit AND)
                static int sc_and_counter = 0;
                int id = sc_and_counter++;
                generate_expression(node->left, out);
                fprintf(out, "    testl %%eax, %%eax\n");
                fprintf(out, "    jz .Lsc_and_false_%d\n", id);
                generate_expression(node->right, out);
                fprintf(out, "    testl %%eax, %%eax\n");
                fprintf(out, "    jz .Lsc_and_false_%d\n", id);
                fprintf(out, "    movl $1, %%eax\n");
                fprintf(out, "    jmp .Lsc_and_end_%d\n", id);
                fprintf(out, ".Lsc_and_false_%d:\n", id);
                fprintf(out, "    xorl %%eax, %%eax\n");
                fprintf(out, ".Lsc_and_end_%d:\n", id);
                break;
            }
            if (node->op == 'O') { // || (Short-circuit OR)
                static int sc_or_counter = 0;
                int id = sc_or_counter++;
                generate_expression(node->left, out);
                fprintf(out, "    testl %%eax, %%eax\n");
                fprintf(out, "    jnz .Lsc_or_true_%d\n", id);
                generate_expression(node->right, out);
                fprintf(out, "    testl %%eax, %%eax\n");
                fprintf(out, "    jnz .Lsc_or_true_%d\n", id);
                fprintf(out, "    xorl %%eax, %%eax\n");
                fprintf(out, "    jmp .Lsc_or_end_%d\n", id);
                fprintf(out, ".Lsc_or_true_%d:\n", id);
                fprintf(out, "    movl $1, %%eax\n");
                fprintf(out, ".Lsc_or_end_%d:\n", id);
                break;
            }
            
            // Caso general: evaluar izquierdo en edx, derecho en eax
            int is_bin_64 = (target_bits == 64 && (is_64bit_expr(node->left) || is_64bit_expr(node->right)));
            if (target_bits == 64) {
                generate_expression(node->left, out);
                fprintf(out, "    pushq %%rax\n");
                generate_expression(node->right, out);
                fprintf(out, "    popq %%rdx\n");
            } else {
                generate_expression(node->left, out);
                fprintf(out, "    pushl %%eax\n");
                generate_expression(node->right, out);
                fprintf(out, "    movl (%%esp), %%edx\n");
                fprintf(out, "    addl $4, %%esp\n");
            }
            
            if (node->op == '+') {
                if (is_bin_64) fprintf(out, "    addq %%rdx, %%rax\n");
                else fprintf(out, "    addl %%edx, %%eax\n");
            } else if (node->op == '-') {
                if (is_bin_64) {
                    fprintf(out, "    subq %%rax, %%rdx\n");
                    fprintf(out, "    movq %%rdx, %%rax\n");
                } else {
                    fprintf(out, "    subl %%eax, %%edx\n");
                    fprintf(out, "    movl %%edx, %%eax\n");
                }
            } else if (node->op == '*') {
                if (is_bin_64) fprintf(out, "    imulq %%rdx, %%rax\n");
                else fprintf(out, "    imull %%edx, %%eax\n");
            } else if (node->op == '/') {
                if (is_bin_64) {
                    fprintf(out, "    movq %%rax, %%rcx\n");
                    fprintf(out, "    movq %%rdx, %%rax\n");
                    fprintf(out, "    cqto\n");
                    fprintf(out, "    idivq %%rcx\n");
                } else {
                    fprintf(out, "    movl %%eax, %%ecx\n");
                    fprintf(out, "    movl %%edx, %%eax\n");
                    fprintf(out, "    cltd\n");
                    fprintf(out, "    idivl %%ecx\n");
                }
            } else if (node->op == '%') {
                if (is_bin_64) {
                    fprintf(out, "    movq %%rax, %%rcx\n");
                    fprintf(out, "    movq %%rdx, %%rax\n");
                    fprintf(out, "    cqto\n");
                    fprintf(out, "    idivq %%rcx\n");
                    fprintf(out, "    movq %%rdx, %%rax\n");
                } else {
                    fprintf(out, "    movl %%eax, %%ecx\n");
                    fprintf(out, "    movl %%edx, %%eax\n");
                    fprintf(out, "    cltd\n");
                    fprintf(out, "    idivl %%ecx\n");
                    fprintf(out, "    movl %%edx, %%eax\n");
                }
            } else if (node->op == '&') {
                if (is_bin_64) fprintf(out, "    andq %%rdx, %%rax\n");
                else fprintf(out, "    andl %%edx, %%eax\n");
            } else if (node->op == '|') {
                if (is_bin_64) fprintf(out, "    orq %%rdx, %%rax\n");
                else fprintf(out, "    orl %%edx, %%eax\n");
            } else if (node->op == '^') {
                if (is_bin_64) fprintf(out, "    xorq %%rdx, %%rax\n");
                else fprintf(out, "    xorl %%edx, %%eax\n");
            } else if (node->op == 'S') { // <<
                if (is_bin_64) {
                    fprintf(out, "    movq %%rax, %%rcx\n");
                    fprintf(out, "    shlq %%cl, %%rdx\n");
                    fprintf(out, "    movq %%rdx, %%rax\n");
                } else {
                    fprintf(out, "    movl %%eax, %%ecx\n");
                    fprintf(out, "    shll %%cl, %%edx\n");
                    fprintf(out, "    movl %%edx, %%eax\n");
                }
            } else if (node->op == 'R') { // >>
                if (is_bin_64) {
                    fprintf(out, "    movq %%rax, %%rcx\n");
                    fprintf(out, "    sarq %%cl, %%rdx\n");
                    fprintf(out, "    movq %%rdx, %%rax\n");
                } else {
                    fprintf(out, "    movl %%eax, %%ecx\n");
                    fprintf(out, "    sarl %%cl, %%edx\n");
                    fprintf(out, "    movl %%edx, %%eax\n");
                }
            }
            int is_cmp_64 = (target_bits == 64 && (is_64bit_expr(node->left) || is_64bit_expr(node->right)));
            if (node->op == '<') {
                if (is_cmp_64) fprintf(out, "    cmpq %%rax, %%rdx\n");
                else fprintf(out, "    cmpl %%eax, %%edx\n");
                fprintf(out, "    setl %%al\n");
                fprintf(out, "    movzbl %%al, %%eax\n");
            } else if (node->op == '>') {
                if (is_cmp_64) fprintf(out, "    cmpq %%rax, %%rdx\n");
                else fprintf(out, "    cmpl %%eax, %%edx\n");
                fprintf(out, "    setg %%al\n");
                fprintf(out, "    movzbl %%al, %%eax\n");
            } else if (node->op == 'L') { // <=
                if (is_cmp_64) fprintf(out, "    cmpq %%rax, %%rdx\n");
                else fprintf(out, "    cmpl %%eax, %%edx\n");
                fprintf(out, "    setle %%al\n");
                fprintf(out, "    movzbl %%al, %%eax\n");
            } else if (node->op == 'G') { // >=
                if (is_cmp_64) fprintf(out, "    cmpq %%rax, %%rdx\n");
                else fprintf(out, "    cmpl %%eax, %%edx\n");
                fprintf(out, "    setge %%al\n");
                fprintf(out, "    movzbl %%al, %%eax\n");
            } else if (node->op == 'E') { // ==
                if (is_cmp_64) fprintf(out, "    cmpq %%rax, %%rdx\n");
                else fprintf(out, "    cmpl %%eax, %%edx\n");
                fprintf(out, "    sete %%al\n");
                fprintf(out, "    movzbl %%al, %%eax\n");
            } else if (node->op == 'N') { // !=
                if (is_cmp_64) fprintf(out, "    cmpq %%rax, %%rdx\n");
                else fprintf(out, "    cmpl %%eax, %%edx\n");
                fprintf(out, "    setne %%al\n");
                fprintf(out, "    movzbl %%al, %%eax\n");
            }
            break;
        }

        case AST_TERNARY: {
            static int ternary_counter = 0;
            int id = ternary_counter++;
            generate_expression(node->expr, out);
            fprintf(out, "    testl %%eax, %%eax\n");
            fprintf(out, "    jz .Lternary_else_%d\n", id);
            generate_expression(node->left, out);
            fprintf(out, "    jmp .Lternary_end_%d\n", id);
            fprintf(out, ".Lternary_else_%d:\n", id);
            generate_expression(node->right, out);
            fprintf(out, ".Lternary_end_%d:\n", id);
            break;
        }
            
        case AST_SIZEOF: {
            int sz = 4;
            if (node->type_name != NULL) {
                sz = compute_type_size(node->type_name);
            } else if (node->expr != NULL) {
                sz = compute_expr_size(node->expr);
            }
            if (target_bits == 64) {
                fprintf(out, "    movq $%d, %%rax\n", sz);
            } else {
                fprintf(out, "    movl $%d, %%eax\n", sz);
            }
            break;
        }

        case AST_CALL_EXPR:
            generate_call(node, out);
            break;
            
        case AST_ASSIGNMENT:
        case AST_TUPLE_ASSIGNMENT:
            generate_statement(node, out);
            break;
            
        default:
            break;
    }
}

static void generate_condition_jump(ASTNode* cond, int jump_if_true, const char* target_label, FILE* out) {
    if (cond == NULL) return;
    
    // Caso 1: Negación lógica !expr
    if (cond->type == AST_UNARY_EXPR && cond->op == '!') {
        generate_condition_jump(cond->left, !jump_if_true, target_label, out);
        return;
    }
    
    // Caso 2: Operador de comparación binario (<, >, <=, >=, ==, !=)
    if (cond->type == AST_BINARY_EXPR) {
        char cmp_op = cond->op;
        int is_cmp = (cmp_op == '<' || cmp_op == '>' || cmp_op == 'L' || cmp_op == 'G' || cmp_op == 'E' || cmp_op == 'N');
        
        if (is_cmp) {
            if (is_any_float_expr(cond)) {
                generate_expression(cond, out);
                fprintf(out, "    testl %%eax, %%eax\n");
                if (jump_if_true) {
                    fprintf(out, "    jnz %s\n", target_label);
                } else {
                    fprintf(out, "    jz %s\n", target_label);
                }
                return;
            }
            char mem_ref[64];
            
            // Subcaso A: Comparación con constante inmediata a la derecha (expr OP imm)
            if (cond->right->type == AST_NUMBER || cond->right->type == AST_NULL) {
                int imm = (cond->right->type == AST_NULL) ? 0 : cond->right->int_value;
                
                // Optimización crítica: expr % (potencia_de_2) == 0 ó != 0
                // En complemento a dos, X % 2^k == 0 <===> (X & (2^k - 1)) == 0 para todo X positivo o negativo.
                // Reemplaza un idivl de 30-45 ciclos por un testb/testl de 1 ciclo.
                if (imm == 0 && (cmp_op == 'E' || cmp_op == 'N') &&
                    cond->left->type == AST_BINARY_EXPR && cond->left->op == '%' &&
                    cond->left->right->type == AST_NUMBER &&
                    cond->left->right->int_value > 0 &&
                    (cond->left->right->int_value & (cond->left->right->int_value - 1)) == 0) {
                    int mod_val = cond->left->right->int_value;
                    generate_expression(cond->left->left, out);
                    if (mod_val <= 128) {
                        fprintf(out, "    testb $%d, %%al\n", mod_val - 1);
                    } else {
                        fprintf(out, "    testl $%d, %%eax\n", mod_val - 1);
                    }
                    if (cmp_op == 'E') { // == 0
                        if (jump_if_true) fprintf(out, "    jz %s\n", target_label);
                        else fprintf(out, "    jnz %s\n", target_label);
                    } else { // != 0
                        if (jump_if_true) fprintf(out, "    jnz %s\n", target_label);
                        else fprintf(out, "    jz %s\n", target_label);
                    }
                    return;
                }
                
                generate_expression(cond->left, out);
                if (imm == 0 && (cmp_op == 'E' || cmp_op == 'N')) {
                    fprintf(out, "    testl %%eax, %%eax\n");
                } else {
                    fprintf(out, "    cmpl $%d, %%eax\n", imm);
                }
            }
            // Subcaso B: Comparación con constante inmediata a la izquierda (imm OP expr)
            else if (cond->left->type == AST_NUMBER || cond->left->type == AST_NULL) {
                generate_expression(cond->right, out);
                int imm = (cond->left->type == AST_NULL) ? 0 : cond->left->int_value;
                if (imm == 0 && (cmp_op == 'E' || cmp_op == 'N')) {
                    fprintf(out, "    testl %%eax, %%eax\n");
                } else {
                    fprintf(out, "    cmpl $%d, %%eax\n", imm);
                }
                if (cmp_op == '<') cmp_op = '>';
                else if (cmp_op == '>') cmp_op = '<';
                else if (cmp_op == 'L') cmp_op = 'G';
                else if (cmp_op == 'G') cmp_op = 'L';
            }
            // Subcaso C: Comparación con operando derecho en memoria (expr OP var)
            else if (get_identifier_memory_ref(cond->right, mem_ref)) {
                generate_expression(cond->left, out);
                if (target_bits == 64 && (is_64bit_expr(cond->left) || is_64bit_expr(cond->right))) {
                    fprintf(out, "    cmpq %s, %%rax\n", mem_ref);
                } else {
                    fprintf(out, "    cmpl %s, %%eax\n", mem_ref);
                }
            }
            // Subcaso D: Caso general (evaluar ambos con stack)
            else {
                if (target_bits == 64) {
                    generate_expression(cond->left, out);
                    fprintf(out, "    pushq %%rax\n");
                    generate_expression(cond->right, out);
                    fprintf(out, "    popq %%rdx\n");
                    if (is_64bit_expr(cond->left) || is_64bit_expr(cond->right)) {
                        fprintf(out, "    cmpq %%rax, %%rdx\n");
                    } else {
                        fprintf(out, "    cmpl %%eax, %%edx\n");
                    }
                } else {
                    generate_expression(cond->left, out);
                    fprintf(out, "    pushl %%eax\n");
                    generate_expression(cond->right, out);
                    fprintf(out, "    movl (%%esp), %%edx\n");
                    fprintf(out, "    addl $4, %%esp\n");
                    fprintf(out, "    cmpl %%eax, %%edx\n");
                }
            }
            
            // Emitir el salto condicional directo sobre los flags de CPU
            if (jump_if_true) {
                if (cmp_op == '<') fprintf(out, "    jl %s\n", target_label);
                else if (cmp_op == '>') fprintf(out, "    jg %s\n", target_label);
                else if (cmp_op == 'L') fprintf(out, "    jle %s\n", target_label);
                else if (cmp_op == 'G') fprintf(out, "    jge %s\n", target_label);
                else if (cmp_op == 'E') fprintf(out, "    je %s\n", target_label);
                else if (cmp_op == 'N') fprintf(out, "    jne %s\n", target_label);
            } else {
                if (cmp_op == '<') fprintf(out, "    jge %s\n", target_label);
                else if (cmp_op == '>') fprintf(out, "    jle %s\n", target_label);
                else if (cmp_op == 'L') fprintf(out, "    jg %s\n", target_label);
                else if (cmp_op == 'G') fprintf(out, "    jl %s\n", target_label);
                else if (cmp_op == 'E') fprintf(out, "    jne %s\n", target_label);
                else if (cmp_op == 'N') fprintf(out, "    je %s\n", target_label);
            }
            return;
        }
        
        // Operador lógico && ('A') con cortocircuito
        if (cond->op == 'A') {
            static int and_counter = 0;
            int aid = and_counter++;
            char skip_lbl[64];
            sprintf(skip_lbl, ".Land_skip_%d", aid);
            
            if (!jump_if_true) {
                generate_condition_jump(cond->left, 0, target_label, out);
                generate_condition_jump(cond->right, 0, target_label, out);
            } else {
                generate_condition_jump(cond->left, 0, skip_lbl, out);
                generate_condition_jump(cond->right, 1, target_label, out);
                fprintf(out, "%s:\n", skip_lbl);
            }
            return;
        }
        
        // Operador lógico || ('O') con cortocircuito
        if (cond->op == 'O') {
            static int or_counter = 0;
            int oid = or_counter++;
            char skip_lbl[64];
            sprintf(skip_lbl, ".Lor_skip_%d", oid);
            
            if (jump_if_true) {
                generate_condition_jump(cond->left, 1, target_label, out);
                generate_condition_jump(cond->right, 1, target_label, out);
            } else {
                generate_condition_jump(cond->left, 1, skip_lbl, out);
                generate_condition_jump(cond->right, 0, target_label, out);
                fprintf(out, "%s:\n", skip_lbl);
            }
            return;
        }
    }
    
    // Caso general booleano
    generate_expression(cond, out);
    fprintf(out, "    testl %%eax, %%eax\n");
    if (jump_if_true) {
        fprintf(out, "    jnz %s\n", target_label);
    } else {
        fprintf(out, "    jz %s\n", target_label);
    }
}

static void emit_user_label_name(char* buf, size_t max_len, const char* label_name) {
    const char* ns = current_func_namespace ? current_func_namespace : "";
    const char* fn = current_func_name ? current_func_name : "main";
    char clean_prefix[256];
    int ci = 0;
    for (int i = 0; ns[i] != '\0' && ci < 240; i++) {
        if (ns[i] == ':') clean_prefix[ci++] = '_';
        else if (isalnum((unsigned char)ns[i]) || ns[i] == '_') clean_prefix[ci++] = ns[i];
    }
    clean_prefix[ci] = '\0';
    if (ci > 0) {
        snprintf(buf, max_len, ".Luser_lbl_%s_%s_%s", clean_prefix, fn, label_name);
    } else {
        snprintf(buf, max_len, ".Luser_lbl_%s_%s", fn, label_name);
    }
}

static int ast_has_cold_call(ASTNode* node) {
    if (!node) return 0;
    if (node->type == AST_CALL_EXPR) {
        const char* cname = NULL;
        if (node->callee && node->callee->name) cname = node->callee->name;
        else if (node->name) cname = node->name;
        if (cname && pgo_is_func_cold(cname)) return 1;
    }
    if (ast_has_cold_call(node->children)) return 1;
    if (ast_has_cold_call(node->body)) return 1;
    if (ast_has_cold_call(node->statements)) return 1;
    if (ast_has_cold_call(node->expr)) return 1;
    if (ast_has_cold_call(node->left)) return 1;
    if (ast_has_cold_call(node->right)) return 1;
    if (ast_has_cold_call(node->args)) return 1;
    if (ast_has_cold_call(node->next)) return 1;
    return 0;
}

static int is_unlikely_condition(ASTNode* expr, ASTNode** out_inner) {
    if (expr == NULL) return 0;
    if (expr->type == AST_CALL_EXPR && expr->callee != NULL && expr->callee->type == AST_IDENTIFIER) {
        if (strcmp(expr->callee->name, "unlikely") == 0 && expr->args != NULL) {
            if (out_inner) *out_inner = expr->args;
            return 1;
        }
        if (strcmp(expr->callee->name, "__builtin_expect") == 0 && expr->args != NULL && expr->args->next != NULL) {
            if (expr->args->next->type == AST_NUMBER && expr->args->next->int_value == 0) {
                if (out_inner) *out_inner = expr->args;
                return 1;
            }
        }
    }
    return 0;
}

static int is_likely_condition(ASTNode* expr, ASTNode** out_inner) {
    if (expr == NULL) return 0;
    if (expr->type == AST_CALL_EXPR && expr->callee != NULL && expr->callee->type == AST_IDENTIFIER) {
        if (strcmp(expr->callee->name, "likely") == 0 && expr->args != NULL) {
            if (out_inner) *out_inner = expr->args;
            return 1;
        }
        if (strcmp(expr->callee->name, "__builtin_expect") == 0 && expr->args != NULL && expr->args->next != NULL) {
            if (expr->args->next->type == AST_NUMBER && expr->args->next->int_value != 0) {
                if (out_inner) *out_inner = expr->args;
                return 1;
            }
        }
    }
    return 0;
}

static void generate_statement(ASTNode* node, FILE* out) {
    if (node == NULL) return;
    if (emit_debug_info && node->line > 0 && node->type != AST_BLOCK) {
        fprintf(out, "    .loc 1 %d %d\n", node->line, node->column > 0 ? node->column : 1);
    }
    
    switch (node->type) {
        case AST_BLOCK: {
            ASTNode* stmt = node->statements;
            while (stmt != NULL) {
                generate_statement(stmt, out);
                if (generator_opt_level >= 1 && (stmt->type == AST_RETURN_STATEMENT || stmt->type == AST_BREAK || stmt->type == AST_CONTINUE)) {
                    break;
                }
                stmt = stmt->next;
            }
            break;
        }

        case AST_IF: {
            int const_cond = 0;
            if (generator_opt_level >= 1 && eval_const_expr(node->expr, &const_cond)) {
                if (const_cond != 0) {
                    generate_statement(node->body, out);
                } else if (node->else_branch != NULL) {
                    generate_statement(node->else_branch, out);
                }
                break;
            }

            ASTNode* inner_cond = NULL;
            int is_unlikely = is_unlikely_condition(node->expr, &inner_cond);
            int is_likely = is_likely_condition(node->expr, &inner_cond);
            if (!is_unlikely && !is_likely && pgo_is_use_enabled()) {
                if (ast_has_cold_call(node->body)) {
                    is_unlikely = 1;
                }
            }
            ASTNode* cond_expr = (inner_cond != NULL) ? inner_cond : node->expr;

            static int if_counter = 0;
            int id = if_counter++;
            char target_lbl[64];
            
            if (is_unlikely) {
                // Hint unlikely: el camino hot es NO ejecutar node->body (o ejecutar else).
                // Reordenamos para que el camino caliente sea fall-through secuencial sin salto.
                if (node->else_branch != NULL) {
                    sprintf(target_lbl, ".Lcold_then_%d", id);
                    generate_condition_jump(cond_expr, 1, target_lbl, out);
                    generate_statement(node->else_branch, out);
                    fprintf(out, "    jmp .Lif_end_%d\n", id);
                    fprintf(out, ".Lcold_then_%d:\n", id);
                    generate_statement(node->body, out);
                    fprintf(out, ".Lif_end_%d:\n", id);
                } else {
                    sprintf(target_lbl, ".Lcold_then_%d", id);
                    generate_condition_jump(cond_expr, 1, target_lbl, out);
                    fprintf(out, "    jmp .Lhot_cont_%d\n", id);
                    fprintf(out, ".Lcold_then_%d:\n", id);
                    generate_statement(node->body, out);
                    fprintf(out, ".Lhot_cont_%d:\n", id);
                }
            } else {
                if (node->else_branch != NULL) {
                    sprintf(target_lbl, ".Lelse_%d", id);
                    generate_condition_jump(cond_expr, 0, target_lbl, out);
                    generate_statement(node->body, out);
                    fprintf(out, "    jmp .Lif_end_%d\n", id);
                    fprintf(out, ".Lelse_%d:\n", id);
                    generate_statement(node->else_branch, out);
                    fprintf(out, ".Lif_end_%d:\n", id);
                } else {
                    sprintf(target_lbl, ".Lif_end_%d", id);
                    generate_condition_jump(cond_expr, 0, target_lbl, out);
                    generate_statement(node->body, out);
                    fprintf(out, ".Lif_end_%d:\n", id);
                }
            }
            break;
        }

        case AST_WHILE: {
            int const_cond = 0;
            if (generator_opt_level >= 1 && eval_const_expr(node->expr, &const_cond) && const_cond == 0) {
                // while (0) es completamente código muerto: no generar nada
                break;
            }

            int id = global_loop_counter++;
            
            push_loop(id, id);
            
            // Loop Inversion (Bottom-Tested Loop):
            fprintf(out, "    jmp .Lwhile_test_%d\n", id);
            fprintf(out, ".Lwhile_body_%d:\n", id);
            
            generate_statement(node->body, out);
            
            fprintf(out, ".Lloop_continue_%d:\n", id);
            fprintf(out, ".Lwhile_test_%d:\n", id);
            
            char body_lbl[64];
            sprintf(body_lbl, ".Lwhile_body_%d", id);
            generate_condition_jump(node->expr, 1, body_lbl, out);
            
            fprintf(out, ".Lloop_break_%d:\n", id);
            fprintf(out, ".Lwhile_end_%d:\n", id);
            
            pop_loop();
            break;
        }

        case AST_FOR: {
            int id = global_loop_counter++;
            
            if (node->init_value != NULL) {
                generate_statement(node->init_value, out);
            }
            
            push_loop(id, id);
            
            // Loop Inversion (Bottom-Tested Loop):
            fprintf(out, "    jmp .Lfor_test_%d\n", id);
            fprintf(out, ".Lfor_body_%d:\n", id);
            
            generate_statement(node->body, out);
            
            fprintf(out, ".Lloop_continue_%d:\n", id);
            if (node->update_expr != NULL) {
                generate_expression(node->update_expr, out);
            }
            
            fprintf(out, ".Lfor_test_%d:\n", id);
            if (node->expr != NULL) {
                char body_lbl[64];
                sprintf(body_lbl, ".Lfor_body_%d", id);
                generate_condition_jump(node->expr, 1, body_lbl, out);
            } else {
                fprintf(out, "    jmp .Lfor_body_%d\n", id);
            }
            
            fprintf(out, ".Lloop_break_%d:\n", id);
            fprintf(out, ".Lfor_end_%d:\n", id);
            
            pop_loop();
            break;
        }

        case AST_DO_WHILE: {
            int id = global_loop_counter++;
            
            push_loop(id, id);
            
            fprintf(out, ".Ldo_start_%d:\n", id);
            generate_statement(node->body, out);
            
            fprintf(out, ".Lloop_continue_%d:\n", id);
            char start_lbl[64];
            sprintf(start_lbl, ".Ldo_start_%d", id);
            generate_condition_jump(node->expr, 1, start_lbl, out);
            
            fprintf(out, ".Lloop_break_%d:\n", id);
            
            pop_loop();
            break;
        }

        case AST_BREAK:
            if (loop_depth > 0) {
                fprintf(out, "    jmp .Lloop_break_%d\n", loop_stack[loop_depth - 1].break_label);
            }
            break;

        case AST_CONTINUE:
            if (loop_depth > 0) {
                for (int i = loop_depth - 1; i >= 0; i--) {
                    if (loop_stack[i].continue_label >= 0) {
                        fprintf(out, "    jmp .Lloop_continue_%d\n", loop_stack[i].continue_label);
                        break;
                    }
                }
            }
            break;

        case AST_SWITCH: {
            int id = global_loop_counter++;
            
            generate_expression(node->expr, out);
            fprintf(out, "    movl %%eax, %%ecx\n");
            
            // Loop de comparación para cada case
            ASTNode* c = node->body;
            int case_idx = 0;
            int has_default = 0;
            while (c != NULL) {
                if (c->type == AST_CASE) {
                    fprintf(out, "    cmpl $%d, %%ecx\n", c->int_value);
                    fprintf(out, "    je .Lswitch_%d_case_%d\n", id, case_idx);
                } else if (c->type == AST_DEFAULT) {
                    has_default = 1;
                }
                case_idx++;
                c = c->next;
            }
            
            if (has_default) {
                fprintf(out, "    jmp .Lswitch_%d_default\n", id);
            } else {
                fprintf(out, "    jmp .Lloop_break_%d\n", id);
            }
            
            // Switch puede recibir break (continue_label = -1 para ignorar switch en continue)
            push_loop(id, -1);
            
            // Generar el código de cada rama
            c = node->body;
            case_idx = 0;
            while (c != NULL) {
                if (c->type == AST_CASE) {
                    fprintf(out, ".Lswitch_%d_case_%d:\n", id, case_idx);
                    generate_statement(c->body, out);
                } else if (c->type == AST_DEFAULT) {
                    fprintf(out, ".Lswitch_%d_default:\n", id);
                    generate_statement(c->body, out);
                }
                case_idx++;
                c = c->next;
            }
            
            fprintf(out, ".Lloop_break_%d:\n", id);
            pop_loop();
            break;
        }

        case AST_TUPLE_VAR_DECL:
        case AST_TUPLE_ASSIGNMENT: {
            if (node->init_value) {
                generate_expression(node->init_value, out);
                const char* bp = (target_bits == 64) ? "rbp" : "ebp";
                if (target_bits == 64) {
                    fprintf(out, "    pushq %%rax\n");
                    fprintf(out, "    pushq %%rdx\n");
                } else {
                    fprintf(out, "    pushl %%eax\n");
                    fprintf(out, "    pushl %%edx\n");
                }
                ASTNode* item = node->params;
                int idx = 0;
                while (item) {
                    Symbol* sym = find_symbol(item->name);
                    if (sym != NULL) {
                        sym->is_used = 1;
                        char dest[64];
                        if (sym->assigned_reg != 0) {
                            strcpy(dest, get_symbol_reg_name(sym->assigned_reg, sym->is_64bit));
                        } else {
                            sprintf(dest, "%d(%%%s)", sym->stack_offset, bp);
                        }
                        if (target_bits == 64) {
                            int off = (idx == 0) ? 8 : 0;
                            if (sym->is_64bit) {
                                fprintf(out, "    movq %d(%%rsp), %%rax\n", off);
                                fprintf(out, "    movq %%rax, %s\n", dest);
                            } else {
                                fprintf(out, "    movl %d(%%rsp), %%eax\n", off);
                                fprintf(out, "    movl %%eax, %s\n", dest);
                            }
                        } else {
                            int off = (idx == 0) ? 4 : 0;
                            fprintf(out, "    movl %d(%%esp), %%eax\n", off);
                            fprintf(out, "    movl %%eax, %s\n", dest);
                        }
                    }
                    idx++;
                    item = item->next;
                }
                if (target_bits == 64) {
                    fprintf(out, "    addq $16, %%rsp\n");
                } else {
                    fprintf(out, "    addl $8, %%esp\n");
                }
            }
            break;
        }

        case AST_VAR_DECLARATION: {
            if (node->is_static) {
                break; // Las variables estáticas locales ya están ubicadas e inicializadas en .data
            }
            Symbol* sym = find_symbol(node->name);
            if (sym != NULL) {
                if (node->is_unrolled) {
                    sym->is_used = 1;
                }
                if (sym->is_stack_promoted) {
                    const char* bp = (target_bits == 64) ? "rbp" : "ebp";
                    if (target_bits == 64) {
                        fprintf(out, "    # escape analysis: %s promovido al stack frame (%d bytes)\n", sym->name, node->stack_promoted_size);
                        fprintf(out, "    leaq %d(%%%s), %%rax\n", sym->stack_promoted_buf_offset, bp);
                        fprintf(out, "    movq %%rax, %d(%%%s)\n", sym->stack_offset, bp);
                    } else {
                        fprintf(out, "    # escape analysis: %s promovido al stack frame (%d bytes)\n", sym->name, node->stack_promoted_size);
                        fprintf(out, "    leal %d(%%%s), %%eax\n", sym->stack_promoted_buf_offset, bp);
                        fprintf(out, "    movl %%eax, %d(%%%s)\n", sym->stack_offset, bp);
                    }
                    break;
                }
                StructDef* sd = find_struct_def(sym->type_name);
                if (sd != NULL && sd->is_class) {
                    sym->concrete_type = strdup(sd->name);
                    if (sd->is_polymorphic) {
                        if (target_bits == 64) {
                            fprintf(out, "    leaq _VTable_%s(%%rip), %%rax\n", sd->name);
                            fprintf(out, "    movq %%rax, %d(%%rbp)\n", sym->stack_offset);
                        } else {
                            fprintf(out, "    movl $_VTable_%s, %d(%%ebp)\n", sd->name, sym->stack_offset);
                        }
                    }
                    if (node->init_value != NULL && node->init_value->type == AST_CALL_EXPR) {
                        ASTNode* call = node->init_value;
                        ASTNode* cargs[64];
                        int carg_count = 0;
                        ASTNode* ca = call->args;
                        while (ca != NULL && carg_count < 64) {
                            cargs[carg_count++] = ca;
                            ca = ca->next;
                        }
                        DeclaredFunc* d_ctor = find_exact_declared_function(sd->name, sd->name);
                        if (!d_ctor) d_ctor = find_exact_declared_function("constructor", sd->name);
                        if (d_ctor != NULL) {
                            validate_function_call_args(sd->name, sd->name, d_ctor, carg_count, call);
                        }

                        char ctor_label[512];
                        #if defined(__linux__) || defined(__ELF__)
                        sprintf(ctor_label, "%s_%s", sd->name, d_ctor ? d_ctor->name : "constructor");
#else
                        if (target_bits == 64) {
                            sprintf(ctor_label, "%s_%s", sd->name, d_ctor ? d_ctor->name : "constructor");
                        } else {
                            sprintf(ctor_label, "_%s_%s", sd->name, d_ctor ? d_ctor->name : "constructor");
                        }
#endif

                        if (target_bits == 64) {
                            for (int i = 0; i < carg_count; i++) {
                                generate_expression(cargs[i], out);
                                fprintf(out, "    pushq %%rax\n");
                            }
                            fprintf(out, "    leaq %d(%%rbp), %%rax\n", sym->stack_offset);
                            fprintf(out, "    pushq %%rax\n");

                            int total_args = carg_count + 1;
#ifdef _WIN32
                            fprintf(out, "    popq %%rcx\n");
                            if (carg_count >= 1) fprintf(out, "    popq %%rdx\n");
                            if (carg_count >= 2) fprintf(out, "    popq %%r8\n");
                            if (carg_count >= 3) fprintf(out, "    popq %%r9\n");
                            int extra = (total_args > 4 ? total_args - 4 : 0);
                            int alloc = 32 + extra * 8;
                            if (alloc % 16 != 0) alloc += (16 - (alloc % 16));
                            fprintf(out, "    subq $%d, %%rsp\n", alloc);
                            if (d_ctor != NULL) fprintf(out, "    call %s\n", ctor_label);
                            fprintf(out, "    addq $%d, %%rsp\n", alloc);
#else
                            fprintf(out, "    popq %%rdi\n");
                            if (carg_count >= 1) fprintf(out, "    popq %%rsi\n");
                            if (carg_count >= 2) fprintf(out, "    popq %%rdx\n");
                            if (carg_count >= 3) fprintf(out, "    popq %%rcx\n");
                            if (carg_count >= 4) fprintf(out, "    popq %%r8\n");
                            if (carg_count >= 5) fprintf(out, "    popq %%r9\n");
                            fprintf(out, "    xorq %%rax, %%rax\n");
                            if (d_ctor != NULL) fprintf(out, "    call %s\n", ctor_label);
#endif
                        } else {
                            for (int i = carg_count - 1; i >= 0; i--) {
                                push_arg_efficiently(cargs[i], out);
                            }
                            fprintf(out, "    leal %d(%%ebp), %%eax\n", sym->stack_offset);
                            fprintf(out, "    pushl %%eax\n");

                            if (d_ctor != NULL) {
                                fprintf(out, "    call %s\n", ctor_label);
                                fprintf(out, "    addl $%d, %%esp\n", (carg_count + 1) * 4);
                            } else {
                                fprintf(out, "    addl $4, %%esp\n");
                            }
                        }
                        break;
                    } else if (node->init_value == NULL) {
                        DeclaredFunc* d_ctor = find_exact_declared_function(sd->name, sd->name);
                        if (!d_ctor) d_ctor = find_exact_declared_function("constructor", sd->name);
                        if (d_ctor != NULL && d_ctor->node && (d_ctor->node->params == NULL || d_ctor->node->params->next == NULL)) {
                            char ctor_label[512];
                            #if defined(__linux__) || defined(__ELF__)
                            sprintf(ctor_label, "%s_%s", sd->name, d_ctor->name);
#else
                            if (target_bits == 64) {
                                sprintf(ctor_label, "%s_%s", sd->name, d_ctor->name);
                            } else {
                                sprintf(ctor_label, "_%s_%s", sd->name, d_ctor->name);
                            }
#endif
                            if (target_bits == 64) {
#ifdef _WIN32
                                fprintf(out, "    leaq %d(%%rbp), %%rcx\n", sym->stack_offset);
                                fprintf(out, "    subq $32, %%rsp\n");
                                fprintf(out, "    call %s\n", ctor_label);
                                fprintf(out, "    addq $32, %%rsp\n");
#else
                                fprintf(out, "    leaq %d(%%rbp), %%rdi\n", sym->stack_offset);
                                fprintf(out, "    xorq %%rax, %%rax\n");
                                fprintf(out, "    call %s\n", ctor_label);
#endif
                            } else {
                                fprintf(out, "    leal %d(%%ebp), %%eax\n", sym->stack_offset);
                                fprintf(out, "    pushl %%eax\n");
                                fprintf(out, "    call %s\n", ctor_label);
                                fprintf(out, "    addl $4, %%esp\n");
                            }
                            break;
                        }
                        break;
                    }
                }
                if (node->init_value != NULL && node->init_value->type == AST_UNARY_EXPR && node->init_value->op == '&' && node->init_value->left != NULL && node->init_value->left->type == AST_IDENTIFIER) {
                    Symbol* rhs_sym = find_symbol(node->init_value->left->name);
                    if (rhs_sym != NULL) {
                        sym->concrete_type = strdup(rhs_sym->concrete_type ? rhs_sym->concrete_type : rhs_sym->type_name);
                    }
                }
                if (sym->assigned_reg != 0) {
                    const char* rname = get_symbol_reg_name(sym->assigned_reg, sym->is_64bit);
                    if (node->init_value != NULL) {
                        generate_expression(node->init_value, out);
                        if (target_bits == 64 && sym->is_64bit) {
                            fprintf(out, "    movq %%rax, %s\n", rname);
                        } else {
                            fprintf(out, "    movl %%eax, %s\n", rname);
                        }
                    } else {
                        if (target_bits == 64 && sym->is_64bit) {
                            fprintf(out, "    xorq %s, %s\n", rname, rname);
                        } else {
                            fprintf(out, "    xorl %s, %s\n", rname, rname);
                        }
                    }
                    break;
                }
                const char* bp = (target_bits == 64) ? "rbp" : "ebp";
                if (node->init_value != NULL) {
                    generate_expression(node->init_value, out);
                    if (sym->is_float) {
                        if (!is_any_float_expr(node->init_value)) {
                            fprintf(out, "    cvtsi2ss %%eax, %%xmm0\n");
                        } else if (is_double_expr(node->init_value)) {
                            fprintf(out, "    cvtsd2ss %%xmm0, %%xmm0\n");
                        }
                        fprintf(out, "    movss %%xmm0, %d(%%%s)\n", sym->stack_offset, bp);
                    } else if (sym->is_double) {
                        if (!is_any_float_expr(node->init_value)) {
                            fprintf(out, "    cvtsi2sd %%eax, %%xmm0\n");
                        } else if (!is_double_expr(node->init_value)) {
                            fprintf(out, "    cvtss2sd %%xmm0, %%xmm0\n");
                        }
                        fprintf(out, "    movsd %%xmm0, %d(%%%s)\n", sym->stack_offset, bp);
                    } else if (sym->is_64bit) {
                        if (target_bits == 64) {
                            fprintf(out, "    movq %%rax, %d(%%%s)\n", sym->stack_offset, bp);
                        } else {
                            fprintf(out, "    movl %%eax, %d(%%%s)\n", sym->stack_offset, bp);
                            fprintf(out, "    movl %%edx, %d(%%%s)\n", sym->stack_offset + 4, bp);
                        }
                    } else {
                        fprintf(out, "    movl %%eax, %d(%%%s)\n", sym->stack_offset, bp);
                    }
                } else if (sym->is_string) {
                    fprintf(out, "    movb $0, %d(%%%s)\n", sym->stack_offset, bp);
                } else if (sym->is_float) {
                    fprintf(out, "    movl $0, %d(%%%s)\n", sym->stack_offset, bp);
                } else if (sym->is_double || sym->is_64bit) {
                    if (target_bits == 64) {
                        fprintf(out, "    movq $0, %d(%%%s)\n", sym->stack_offset, bp);
                    } else {
                        fprintf(out, "    movl $0, %d(%%%s)\n", sym->stack_offset, bp);
                        fprintf(out, "    movl $0, %d(%%%s)\n", sym->stack_offset + 4, bp);
                    }
                } else if (!sym->is_array) {
                    fprintf(out, "    movl $0, %d(%%%s)\n", sym->stack_offset, bp);
                }
            }
            break;
        }
        
        case AST_ASSIGNMENT: {
            if (node->left->type == AST_IDENTIFIER) {
                Symbol* sym = find_symbol(node->left->name);
                if (sym != NULL) {
                    if (sym->is_const) {
                        printf("Error semantico: no se puede modificar la variable constante '%s' en la linea %d\n", sym->name, node->line);
                        exit(1);
                    }
                    const char* bp = (target_bits == 64) ? "rbp" : "ebp";
                    char dest[64];
                    if (sym->assigned_reg != 0) {
                        strcpy(dest, get_symbol_reg_name(sym->assigned_reg, sym->is_64bit));
                    } else if (sym->is_static && sym->asm_name != NULL) {
                        strcpy(dest, sym->asm_name);
                    } else {
                        sprintf(dest, "%d(%%%s)", sym->stack_offset, bp);
                    }
                    if (node->init_value != NULL && node->init_value->type == AST_UNARY_EXPR && node->init_value->op == '&' && node->init_value->left != NULL && node->init_value->left->type == AST_IDENTIFIER) {
                        Symbol* rhs_sym = find_symbol(node->init_value->left->name);
                        if (rhs_sym != NULL) {
                            if (sym->concrete_type) free(sym->concrete_type);
                            sym->concrete_type = strdup(rhs_sym->concrete_type ? rhs_sym->concrete_type : rhs_sym->type_name);
                        }
                    } else if (node->init_value != NULL && node->init_value->type == AST_IDENTIFIER) {
                        Symbol* rhs_sym = find_symbol(node->init_value->name);
                        if (rhs_sym != NULL && rhs_sym->concrete_type != NULL) {
                            if (sym->concrete_type) free(sym->concrete_type);
                            sym->concrete_type = strdup(rhs_sym->concrete_type);
                        } else {
                            if (sym->concrete_type) { free(sym->concrete_type); sym->concrete_type = NULL; }
                        }
                    } else {
                        if (sym->concrete_type) { free(sym->concrete_type); sym->concrete_type = NULL; }
                    }
                    if (sym->is_float) {
                        generate_expression(node->init_value, out);
                        if (!is_any_float_expr(node->init_value)) {
                            fprintf(out, "    cvtsi2ss %%eax, %%xmm0\n");
                        } else if (is_double_expr(node->init_value)) {
                            fprintf(out, "    cvtsd2ss %%xmm0, %%xmm0\n");
                        }
                        fprintf(out, "    movss %%xmm0, %s\n", dest);
                        break;
                    } else if (sym->is_double) {
                        generate_expression(node->init_value, out);
                        if (!is_any_float_expr(node->init_value)) {
                            fprintf(out, "    cvtsi2sd %%eax, %%xmm0\n");
                        } else if (!is_double_expr(node->init_value)) {
                            fprintf(out, "    cvtss2sd %%xmm0, %%xmm0\n");
                        }
                        fprintf(out, "    movsd %%xmm0, %s\n", dest);
                        break;
                    } else if (sym->is_64bit) {
                        generate_expression(node->init_value, out);
                        if (target_bits == 64) {
                            fprintf(out, "    movq %%rax, %s\n", dest);
                        } else {
                            if (sym->assigned_reg != 0) {
                                fprintf(out, "    movl %%eax, %s\n", dest);
                            } else if (sym->is_static && sym->asm_name != NULL) {
                                fprintf(out, "    movl %%eax, %s\n", sym->asm_name);
                                fprintf(out, "    movl %%edx, %s+4\n", sym->asm_name);
                            } else {
                                fprintf(out, "    movl %%eax, %d(%%%s)\n", sym->stack_offset, bp);
                                fprintf(out, "    movl %%edx, %d(%%%s)\n", sym->stack_offset + 4, bp);
                            }
                        }
                        break;
                    }
                    // Optimización de auto-asignación directa: dest = dest OP imm
                    if (node->init_value->type == AST_BINARY_EXPR &&
                        node->init_value->left->type == AST_IDENTIFIER &&
                        strcmp(node->init_value->left->name, node->left->name) == 0 &&
                        node->init_value->right->type == AST_NUMBER) {
                        int imm = node->init_value->right->int_value;
                        char op = node->init_value->op;
                        if (op == '+') {
                            if (imm == 1) fprintf(out, "    incl %s\n", dest);
                            else if (imm == -1) fprintf(out, "    decl %s\n", dest);
                            else if (imm != 0) fprintf(out, "    addl $%d, %s\n", imm, dest);
                            break;
                        } else if (op == '-') {
                            if (imm == 1) fprintf(out, "    decl %s\n", dest);
                            else if (imm == -1) fprintf(out, "    incl %s\n", dest);
                            else if (imm != 0) fprintf(out, "    subl $%d, %s\n", imm, dest);
                            break;
                        } else if (op == '&') {
                            if (imm == 0) fprintf(out, "    movl $0, %s\n", dest);
                            else if (imm != -1) fprintf(out, "    andl $%d, %s\n", imm, dest);
                            break;
                        } else if (op == '|') {
                            if (imm != 0) fprintf(out, "    orl $%d, %s\n", imm, dest);
                            break;
                        } else if (op == '^') {
                            if (imm == -1) fprintf(out, "    notl %s\n", dest);
                            else if (imm != 0) fprintf(out, "    xorl $%d, %s\n", imm, dest);
                            break;
                        } else if (op == 'S' && imm > 0) {
                            fprintf(out, "    shll $%d, %s\n", imm, dest);
                            break;
                        } else if (op == 'R' && imm > 0) {
                            fprintf(out, "    sarl $%d, %s\n", imm, dest);
                            break;
                        }
                    }
                    if (node->init_value->type == AST_NUMBER) {
                        fprintf(out, "    movl $%d, %s\n", node->init_value->int_value, dest);
                    } else if (node->init_value->type == AST_NULL) {
                        fprintf(out, "    movl $0, %s\n", dest);
                    } else if (node->init_value->type == AST_IDENTIFIER) {
                        int eval = 0;
                        if (find_constant(node->init_value->name, &eval)) {
                            fprintf(out, "    movl $%d, %s\n", eval, dest);
                        } else {
                            generate_expression(node->init_value, out);
                            fprintf(out, "    movl %%eax, %s\n", dest);
                        }
                    } else {
                        generate_expression(node->init_value, out);
                        fprintf(out, "    movl %%eax, %s\n", dest);
                    }
                } else {
                    GlobalVar* gv = find_global_var(node->left->name);
                    if (gv != NULL) {
                        if (gv->is_const) {
                            printf("Error semantico: no se puede modificar la variable constante '%s' en la linea %d\n", gv->name, node->line);
                            exit(1);
                        }
                        if (gv->is_float) {
                            generate_expression(node->init_value, out);
                            if (!is_any_float_expr(node->init_value)) fprintf(out, "    cvtsi2ss %%eax, %%xmm0\n");
                            else if (is_double_expr(node->init_value)) fprintf(out, "    cvtsd2ss %%xmm0, %%xmm0\n");
                            fprintf(out, "    movss %%xmm0, %s\n", gv->asm_name);
                            break;
                        } else if (gv->is_double) {
                            generate_expression(node->init_value, out);
                            if (!is_any_float_expr(node->init_value)) fprintf(out, "    cvtsi2sd %%eax, %%xmm0\n");
                            else if (!is_double_expr(node->init_value)) fprintf(out, "    cvtss2sd %%xmm0, %%xmm0\n");
                            fprintf(out, "    movsd %%xmm0, %s\n", gv->asm_name);
                            break;
                        } else if (gv->is_64bit) {
                            generate_expression(node->init_value, out);
                            if (target_bits == 64) {
                                fprintf(out, "    movq %%rax, %s\n", gv->asm_name);
                            } else {
                                fprintf(out, "    movl %%eax, %s\n", gv->asm_name);
                                fprintf(out, "    movl %%edx, %s+4\n", gv->asm_name);
                            }
                            break;
                        }
                        if (node->init_value->type == AST_BINARY_EXPR &&
                            node->init_value->left->type == AST_IDENTIFIER &&
                            strcmp(node->init_value->left->name, node->left->name) == 0 &&
                            node->init_value->right->type == AST_NUMBER) {
                            int imm = node->init_value->right->int_value;
                            char op = node->init_value->op;
                            if (op == '+') {
                                if (imm == 1) fprintf(out, "    incl %s\n", gv->asm_name);
                                else if (imm == -1) fprintf(out, "    decl %s\n", gv->asm_name);
                                else if (imm != 0) fprintf(out, "    addl $%d, %s\n", imm, gv->asm_name);
                                break;
                            } else if (op == '-') {
                                if (imm == 1) fprintf(out, "    decl %s\n", gv->asm_name);
                                else if (imm == -1) fprintf(out, "    incl %s\n", gv->asm_name);
                                else if (imm != 0) fprintf(out, "    subl $%d, %s\n", imm, gv->asm_name);
                                break;
                            }
                        }
                        if (node->init_value->type == AST_NUMBER) {
                            fprintf(out, "    movl $%d, %s\n", node->init_value->int_value, gv->asm_name);
                        } else if (node->init_value->type == AST_NULL) {
                            fprintf(out, "    movl $0, %s\n", gv->asm_name);
                        } else {
                            generate_expression(node->init_value, out);
                            fprintf(out, "    movl %s, %s\n", "%eax", gv->asm_name);
                        }
                    } else if (current_func_namespace != NULL) {
                        StructDef* cdef = find_struct_def(current_func_namespace);
                        if (cdef != NULL) {
                            StructFieldInfo* f_info = find_struct_field(cdef, node->left->name);
                            if (f_info != NULL) {
                                int f_offset = f_info->offset;
                                if (f_info->is_const) {
                                    printf("Error semántico: no se puede modificar el miembro constante '%s' en la línea %d\n", node->left->name, node->line);
                                    exit(1);
                                }
                                if (f_info->is_string) {
                                    generate_expression(node->init_value, out);
                                    static int str_copy_counter = 0;
                                    int cid = str_copy_counter++;
                                    if (target_bits == 64) {
                                        fprintf(out, "    movq %%rax, %%rdx\n");
                                        fprintf(out, "    movq 16(%%rbp), %%rcx\n");
                                        if (f_offset > 0) fprintf(out, "    addq $%d, %%rcx\n", f_offset);
                                        fprintf(out, ".Lcopy_str_impl_%d:\n", cid);
                                        fprintf(out, "    movb (%%rdx), %%al\n");
                                        fprintf(out, "    movb %%al, (%%rcx)\n");
                                        fprintf(out, "    incq %%rdx\n");
                                        fprintf(out, "    incq %%rcx\n");
                                        fprintf(out, "    testb %%al, %%al\n");
                                        fprintf(out, "    jnz .Lcopy_str_impl_%d\n", cid);
                                    } else {
                                        fprintf(out, "    movl %%eax, %%edx\n");
                                        fprintf(out, "    movl 8(%%ebp), %%ecx\n");
                                        if (f_offset > 0) fprintf(out, "    addl $%d, %%ecx\n", f_offset);
                                        fprintf(out, ".Lcopy_str_impl_%d:\n", cid);
                                        fprintf(out, "    movb (%%edx), %%al\n");
                                        fprintf(out, "    movb %%al, (%%ecx)\n");
                                        fprintf(out, "    incl %%edx\n");
                                        fprintf(out, "    incl %%ecx\n");
                                        fprintf(out, "    testb %%al, %%al\n");
                                        fprintf(out, "    jnz .Lcopy_str_impl_%d\n", cid);
                                    }
                                } else {
                                    generate_expression(node->init_value, out);
                                    if (target_bits == 64) {
                                        fprintf(out, "    movq 16(%%rbp), %%rdx\n");
                                        fprintf(out, "    movl %%eax, %d(%%rdx)\n", f_offset);
                                    } else {
                                        fprintf(out, "    movl 8(%%ebp), %%edx\n");
                                        fprintf(out, "    movl %%eax, %d(%%edx)\n", f_offset);
                                    }
                                }
                            }
                        }
                    }
                }
            } else if (node->left->type == AST_SCOPED_IDENTIFIER) {
                GlobalVar* gv = find_global_var(node->left->name);
                if (gv != NULL) {
                    if (gv->is_const) {
                        printf("Error semántico: no se puede modificar la variable constante '%s' en la línea %d\n", gv->name, node->line);
                        exit(1);
                    }
                    if (node->init_value->type == AST_NUMBER) {
                        fprintf(out, "    movl $%d, %s\n", node->init_value->int_value, gv->asm_name);
                    } else if (node->init_value->type == AST_NULL) {
                        fprintf(out, "    movl $0, %s\n", gv->asm_name);
                    } else {
                        generate_expression(node->init_value, out);
                        fprintf(out, "    movl %%eax, %s\n", gv->asm_name);
                    }
                }
            } else if (node->left->type == AST_INDEX_EXPR) {
                ASTNode* arr_node = node->left->left;
                ASTNode* idx_node = node->left->expr;
                char arr_mem[64];
                char idx_mem[64];
                int esz = get_expression_element_size(arr_node);
                int scale = (esz == 1) ? 1 : 4;
                
                // Si el array base está en memoria (variable local o global)
                if (get_identifier_memory_ref(arr_node, arr_mem)) {
                    if (idx_node->type == AST_NUMBER) {
                        int idx = idx_node->int_value;
                        generate_expression(node->init_value, out);
                        if (target_bits == 64) {
                            fprintf(out, "    movq %s, %%rdx\n", arr_mem);
                            if (esz == 1) {
                                fprintf(out, "    movb %%al, %d(%%rdx)\n", idx * scale);
                            } else if (esz == 8) {
                                fprintf(out, "    movq %%rax, %d(%%rdx)\n", idx * scale);
                            } else {
                                fprintf(out, "    movl %%eax, %d(%%rdx)\n", idx * scale);
                            }
                        } else {
                            fprintf(out, "    movl %s, %%edx\n", arr_mem);
                            if (esz == 1) {
                                fprintf(out, "    movb %%al, %d(%%edx)\n", idx * scale);
                            } else {
                                fprintf(out, "    movl %%eax, %d(%%edx)\n", idx * scale);
                            }
                        }
                        break;
                    } else if (get_identifier_memory_ref(idx_node, idx_mem)) {
                        generate_expression(node->init_value, out);
                        if (target_bits == 64) {
                            fprintf(out, "    movq %s, %%rdx\n", arr_mem);
                            fprintf(out, "    movslq %s, %%rcx\n", idx_mem);
                            if (esz == 1) {
                                fprintf(out, "    movb %%al, (%%rdx, %%rcx, 1)\n");
                            } else if (esz == 8) {
                                fprintf(out, "    movq %%rax, (%%rdx, %%rcx, 8)\n");
                            } else {
                                fprintf(out, "    movl %%eax, (%%rdx, %%rcx, 4)\n");
                            }
                        } else {
                            fprintf(out, "    movl %s, %%edx\n", arr_mem);
                            fprintf(out, "    movl %s, %%ecx\n", idx_mem);
                            if (esz == 1) {
                                fprintf(out, "    movb %%al, (%%edx, %%ecx, 1)\n");
                            } else {
                                fprintf(out, "    movl %%eax, (%%edx, %%ecx, 4)\n");
                            }
                        }
                        break;
                    }
                }
                
                // Caso general
                if (target_bits == 64) {
                    generate_expression(node->left->expr, out);
                    fprintf(out, "    pushq %%rax\n");
                    generate_expression(node->left->left, out);
                    fprintf(out, "    pushq %%rax\n");
                    generate_expression(node->init_value, out);
                    fprintf(out, "    popq %%rdx\n");
                    fprintf(out, "    popq %%rcx\n");
                    if (esz == 1) {
                        fprintf(out, "    movb %%al, (%%rdx, %%rcx, 1)\n");
                    } else if (esz == 8) {
                        fprintf(out, "    movq %%rax, (%%rdx, %%rcx, 8)\n");
                    } else {
                        fprintf(out, "    movl %%eax, (%%rdx, %%rcx, 4)\n");
                    }
                } else {
                    generate_expression(node->left->expr, out);
                    fprintf(out, "    pushl %%eax\n");
                    generate_expression(node->left->left, out);
                    fprintf(out, "    pushl %%eax\n");
                    generate_expression(node->init_value, out);
                    fprintf(out, "    movl (%%esp), %%edx\n");
                    fprintf(out, "    movl 4(%%esp), %%ecx\n");
                    fprintf(out, "    addl $8, %%esp\n");
                    if (esz == 1) {
                        fprintf(out, "    movb %%al, (%%edx, %%ecx, 1)\n");
                    } else {
                        fprintf(out, "    movl %%eax, (%%edx, %%ecx, 4)\n");
                    }
                }
            } else if (node->left->type == AST_MEMBER_EXPR) {
                MemberResolution res;
                if (resolve_member_access(node->left, &res, out, 1)) {
                    if (res.is_const) {
                        printf("Error semántico: no se puede modificar el miembro constante '%s' en la línea %d\n", node->left->name, node->line);
                        exit(1);
                    }
                    if (res.is_pointer) {
                        if (res.is_string) {
                            if (target_bits == 64) {
                                fprintf(out, "    pushq %%rax\n"); // guardar base del puntero
                                generate_expression(node->init_value, out);
                                static int str_copy_counter = 0;
                                int cid = str_copy_counter++;
                                fprintf(out, "    movq %%rax, %%rdx\n");
                                fprintf(out, "    popq %%rcx\n");
                                if (res.ptr_offset > 0) {
                                    fprintf(out, "    addq $%d, %%rcx\n", res.ptr_offset);
                                }
                                fprintf(out, ".Lcopy_str_ptr_%d:\n", cid);
                                fprintf(out, "    movb (%%rdx), %%al\n");
                                fprintf(out, "    movb %%al, (%%rcx)\n");
                                fprintf(out, "    incq %%rdx\n");
                                fprintf(out, "    incq %%rcx\n");
                                fprintf(out, "    testb %%al, %%al\n");
                                fprintf(out, "    jnz .Lcopy_str_ptr_%d\n", cid);
                            } else {
                                fprintf(out, "    pushl %%eax\n"); // guardar base del puntero
                                generate_expression(node->init_value, out);
                                static int str_copy_counter = 0;
                                int cid = str_copy_counter++;
                                fprintf(out, "    movl %%eax, %%edx\n");
                                fprintf(out, "    movl (%%esp), %%ecx\n");
                                fprintf(out, "    addl $4, %%esp\n");
                                if (res.ptr_offset > 0) {
                                    fprintf(out, "    addl $%d, %%ecx\n", res.ptr_offset);
                                }
                                fprintf(out, ".Lcopy_str_ptr_%d:\n", cid);
                                fprintf(out, "    movb (%%edx), %%al\n");
                                fprintf(out, "    movb %%al, (%%ecx)\n");
                                fprintf(out, "    incl %%edx\n");
                                fprintf(out, "    incl %%ecx\n");
                                fprintf(out, "    testb %%al, %%al\n");
                                fprintf(out, "    jnz .Lcopy_str_ptr_%d\n", cid);
                            }
                        } else if (node->init_value->type == AST_NUMBER) {
                            int is_64 = (target_bits == 64 && (strcmp(res.type_name, "int64") == 0 ||
                                                               strcmp(res.type_name, "uint64") == 0 ||
                                                               strcmp(res.type_name, "long long") == 0 ||
                                                               strchr(res.type_name, '*') != NULL ||
                                                               node->init_value->int_value > 2147483647LL ||
                                                               node->init_value->int_value < -2147483648LL));
                            if (is_64) {
                                fprintf(out, "    movabsq $%lld, %%rdx\n", (long long)node->init_value->int_value);
                                fprintf(out, "    movq %%rdx, %d(%%rax)\n", res.ptr_offset);
                            } else if (target_bits == 64) {
                                fprintf(out, "    movl $%lld, %d(%%rax)\n", (long long)node->init_value->int_value, res.ptr_offset);
                            } else {
                                fprintf(out, "    movl $%lld, %d(%%eax)\n", (long long)node->init_value->int_value, res.ptr_offset);
                            }
                        } else if (node->init_value->type == AST_NULL) {
                            if (target_bits == 64) fprintf(out, "    movq $0, %d(%%rax)\n", res.ptr_offset);
                            else fprintf(out, "    movl $0, %d(%%eax)\n", res.ptr_offset);
                        } else {
                            if (target_bits == 64) {
                                fprintf(out, "    pushq %%rax\n");
                                generate_expression(node->init_value, out);
                                fprintf(out, "    popq %%rdx\n");
                                int is_dest_64 = (target_bits == 64 && (strcmp(res.type_name, "int64") == 0 ||
                                                                        strcmp(res.type_name, "uint64") == 0 ||
                                                                        strcmp(res.type_name, "long long") == 0 ||
                                                                        strchr(res.type_name, '*') != NULL ||
                                                                        is_64bit_expr(node->init_value)));
                                if (is_dest_64) {
                                    fprintf(out, "    movq %%rax, %d(%%rdx)\n", res.ptr_offset);
                                } else {
                                    fprintf(out, "    movl %%eax, %d(%%rdx)\n", res.ptr_offset);
                                }
                            } else {
                                fprintf(out, "    pushl %%eax\n");
                                generate_expression(node->init_value, out);
                                fprintf(out, "    movl (%%esp), %%edx\n");
                                fprintf(out, "    addl $4, %%esp\n");
                                fprintf(out, "    movl %%eax, %d(%%edx)\n", res.ptr_offset);
                            }
                        }
                    } else {
                        const char* bp = (target_bits == 64) ? "rbp" : "ebp";
                        if (res.is_string) {
                            generate_expression(node->init_value, out);
                            static int str_copy_counter = 0;
                            int cid = str_copy_counter++;
                            if (target_bits == 64) {
                                fprintf(out, "    movq %%rax, %%rdx\n");
                                fprintf(out, "    leaq %d(%%rbp), %%rcx\n", res.stack_offset);
                                fprintf(out, ".Lcopy_str_%d:\n", cid);
                                fprintf(out, "    movb (%%rdx), %%al\n");
                                fprintf(out, "    movb %%al, (%%rcx)\n");
                                fprintf(out, "    incq %%rdx\n");
                                fprintf(out, "    incq %%rcx\n");
                                fprintf(out, "    testb %%al, %%al\n");
                                fprintf(out, "    jnz .Lcopy_str_%d\n", cid);
                            } else {
                                fprintf(out, "    movl %%eax, %%edx\n");
                                fprintf(out, "    leal %d(%%ebp), %%ecx\n", res.stack_offset);
                                fprintf(out, ".Lcopy_str_%d:\n", cid);
                                fprintf(out, "    movb (%%edx), %%al\n");
                                fprintf(out, "    movb %%al, (%%ecx)\n");
                                fprintf(out, "    incl %%edx\n");
                                fprintf(out, "    incl %%ecx\n");
                                fprintf(out, "    testb %%al, %%al\n");
                                fprintf(out, "    jnz .Lcopy_str_%d\n", cid);
                            }
                        } else {
                            if (node->init_value->type == AST_NUMBER) {
                                int is_64 = (target_bits == 64 && (strcmp(res.type_name, "int64") == 0 ||
                                                                   strcmp(res.type_name, "uint64") == 0 ||
                                                                   strcmp(res.type_name, "long long") == 0 ||
                                                                   strchr(res.type_name, '*') != NULL ||
                                                                   node->init_value->int_value > 2147483647LL ||
                                                                   node->init_value->int_value < -2147483648LL));
                                if (is_64) {
                                    fprintf(out, "    movabsq $%lld, %%rax\n", (long long)node->init_value->int_value);
                                    fprintf(out, "    movq %%rax, %d(%%%s)\n", res.stack_offset, bp);
                                } else {
                                    fprintf(out, "    movl $%lld, %d(%%%s)\n", (long long)node->init_value->int_value, res.stack_offset, bp);
                                }
                            } else if (node->init_value->type == AST_NULL) {
                                if (target_bits == 64) fprintf(out, "    movq $0, %d(%%rbp)\n", res.stack_offset);
                                else fprintf(out, "    movl $0, %d(%%ebp)\n", res.stack_offset);
                            } else if (node->init_value->type == AST_IDENTIFIER) {
                                int eval = 0;
                                if (find_constant(node->init_value->name, &eval)) {
                                    fprintf(out, "    movl $%d, %d(%%%s)\n", eval, res.stack_offset, bp);
                                } else {
                                    generate_expression(node->init_value, out);
                                    int is_dest_64 = (target_bits == 64 && (strcmp(res.type_name, "int64") == 0 ||
                                                                            strcmp(res.type_name, "uint64") == 0 ||
                                                                            strcmp(res.type_name, "long long") == 0 ||
                                                                            strchr(res.type_name, '*') != NULL ||
                                                                            is_64bit_expr(node->init_value)));
                                    if (is_dest_64) {
                                        fprintf(out, "    movq %%rax, %d(%%%s)\n", res.stack_offset, bp);
                                    } else {
                                        fprintf(out, "    movl %%eax, %d(%%%s)\n", res.stack_offset, bp);
                                    }
                                }
                            } else {
                                generate_expression(node->init_value, out);
                                int is_dest_64 = (target_bits == 64 && (strcmp(res.type_name, "int64") == 0 ||
                                                                        strcmp(res.type_name, "uint64") == 0 ||
                                                                        strcmp(res.type_name, "long long") == 0 ||
                                                                        strchr(res.type_name, '*') != NULL ||
                                                                        is_64bit_expr(node->init_value)));
                                if (is_dest_64) {
                                    fprintf(out, "    movq %%rax, %d(%%%s)\n", res.stack_offset, bp);
                                } else {
                                    fprintf(out, "    movl %%eax, %d(%%%s)\n", res.stack_offset, bp);
                                }
                            }
                        }
                    }
                }
            } else if (node->left->type == AST_UNARY_EXPR && node->left->op == '*') {
                if (node->left->left->type == AST_IDENTIFIER) {
                    Symbol* psym = find_symbol(node->left->left->name);
                    if (psym != NULL && psym->type_name != NULL && strstr(psym->type_name, "const") != NULL) {
                        printf("Error semántico: no se puede modificar el valor apuntado por un puntero a constante '%s' en la línea %d\n", psym->name, node->line);
                        exit(1);
                    }
                }
                if (target_bits == 64) {
                    if (node->init_value->type == AST_NUMBER) {
                        generate_expression(node->left->left, out);
                        fprintf(out, "    movl $%lld, (%%rax)\n", (long long)node->init_value->int_value);
                    } else if (node->init_value->type == AST_NULL) {
                        generate_expression(node->left->left, out);
                        fprintf(out, "    movq $0, (%%rax)\n");
                    } else {
                        generate_expression(node->left->left, out);
                        fprintf(out, "    pushq %%rax\n");
                        generate_expression(node->init_value, out);
                        fprintf(out, "    popq %%rdx\n");
                        if (is_64bit_expr(node->init_value)) {
                            fprintf(out, "    movq %%rax, (%%rdx)\n");
                        } else {
                            fprintf(out, "    movl %%eax, (%%rdx)\n");
                        }
                    }
                } else {
                    if (node->init_value->type == AST_NUMBER) {
                        generate_expression(node->left->left, out);
                        fprintf(out, "    movl $%lld, (%%eax)\n", (long long)node->init_value->int_value);
                    } else if (node->init_value->type == AST_NULL) {
                        generate_expression(node->left->left, out);
                        fprintf(out, "    movl $0, (%%eax)\n");
                    } else {
                        generate_expression(node->left->left, out);
                        fprintf(out, "    pushl %%eax\n");
                        generate_expression(node->init_value, out);
                        fprintf(out, "    movl (%%esp), %%edx\n");
                        fprintf(out, "    addl $4, %%esp\n");
                        fprintf(out, "    movl %%eax, (%%edx)\n");
                    }
                }
            }
            break;
        }

        case AST_INC_DEC: {
            if (node->left->type == AST_IDENTIFIER) {
                Symbol* sym = find_symbol(node->left->name);
                if (sym != NULL) {
                    if (sym->is_const) {
                        printf("Error semántico: no se puede modificar la variable constante '%s' en la línea %d\n", sym->name, node->line);
                        exit(1);
                    }
                    int is_inc = (strstr(node->op_str, "++") != NULL);
                    if (sym->assigned_reg != 0) {
                        const char* rname = get_symbol_reg_name(sym->assigned_reg, sym->is_64bit);
                        if (target_bits == 64 && sym->is_64bit) {
                            if (is_inc) fprintf(out, "    incq %s\n", rname);
                            else fprintf(out, "    decq %s\n", rname);
                        } else {
                            if (is_inc) fprintf(out, "    incl %s\n", rname);
                            else fprintf(out, "    decl %s\n", rname);
                        }
                    } else if (sym->is_static && sym->asm_name != NULL) {
                        if (is_inc) fprintf(out, "    incl %s\n", sym->asm_name);
                        else fprintf(out, "    decl %s\n", sym->asm_name);
                    } else {
                        const char* bp = (target_bits == 64) ? "rbp" : "ebp";
                        if (is_inc) fprintf(out, "    incl %d(%%%s)\n", sym->stack_offset, bp);
                        else fprintf(out, "    decl %d(%%%s)\n", sym->stack_offset, bp);
                    }
                    break;
                }
                GlobalVar* gv = find_global_var(node->left->name);
                if (gv != NULL) {
                    if (gv->is_const) {
                        printf("Error semántico: no se puede modificar la variable constante '%s' en la línea %d\n", gv->name, node->line);
                        exit(1);
                    }
                    int is_inc = (strstr(node->op_str, "++") != NULL);
                    if (is_inc) fprintf(out, "    incl %s\n", gv->asm_name);
                    else fprintf(out, "    decl %s\n", gv->asm_name);
                    break;
                }
            }
            generate_expression(node, out);
            break;
        }

        case AST_COMPOUND_ASSIGNMENT:
            generate_expression(node, out);
            break;
        
        case AST_RETURN_STATEMENT:
            if (node->return_value != NULL) {
                // Tail Call Optimization (TCO) para llamadas recursivas directas
                if (node->return_value->type == AST_CALL_EXPR &&
                    current_func_name != NULL &&
                    node->return_value->callee != NULL &&
                    node->return_value->callee->type == AST_IDENTIFIER &&
                    strcmp(node->return_value->callee->name, current_func_name) == 0 &&
                    current_inline_exit_label <= 0) {
                    ASTNode* arg = node->return_value->args;
                    int tco_arg_count = 0;
                    while (arg != NULL) {
                        generate_expression(arg, out);
                        if (target_bits == 64) {
                            fprintf(out, "    pushq %%rax\n");
                        } else {
                            fprintf(out, "    pushl %%eax\n");
                        }
                        tco_arg_count++;
                        arg = arg->next;
                    }
                    for (int ai = tco_arg_count - 1; ai >= 0; ai--) {
                        int slot_size = (target_bits == 64) ? 8 : 4;
                        int base_off = (target_bits == 64) ? 16 : 8;
                        int p_off = base_off + (ai * slot_size);
                        if (target_bits == 64) {
                            fprintf(out, "    popq %%rax\n");
                            fprintf(out, "    movq %%rax, %d(%%rbp)\n", p_off);
                        } else {
                            fprintf(out, "    popl %%eax\n");
                            fprintf(out, "    movl %%eax, %d(%%ebp)\n", p_off);
                        }
                    }
                    fprintf(out, "    jmp .Ltco_start_%s\n", current_func_mangled);
                    break;
                }
                generate_expression(node->return_value, out);
            } else {
                fprintf(out, "    xorl %%eax, %%eax\n");
            }
            if (current_inline_exit_label > 0) {
                fprintf(out, "    jmp .Linline_exit_%d\n", current_inline_exit_label);
            } else {
                fprintf(out, "    jmp .Lfunc_epilogue_%s\n", current_func_mangled);
            }
            break;
            
        case AST_EXPR_STATEMENT:
            if (node->expr != NULL) {
                if (node->expr->type == AST_ASSIGNMENT ||
                    node->expr->type == AST_TUPLE_ASSIGNMENT) {
                    generate_statement(node->expr, out);
                } else {
                    generate_expression(node->expr, out);
                }
            }
            break;

        case AST_INLINE_ASM:
            emit_inline_asm(node->string_value, out);
            break;

        case AST_INLINE_C:
            if (node->string_value != NULL) {
                int c_id = ++inline_c_count;
                char c_fname[64];
                sprintf(c_fname, "c_snippet_%d", c_id);
                char func_def[2048];
                snprintf(func_def, sizeof(func_def), "\nvoid %s(void) {\n    %s\n}\n", c_fname, node->string_value);
                append_inline_c_raw(func_def);
                #if defined(__linux__) || defined(__ELF__)
                fprintf(out, "    call %s\n", c_fname);
#else
                fprintf(out, "    call _%s\n", c_fname);
#endif
            }
            break;
            
        case AST_USING: {
            if (node->int_value == 1) {
                register_using_namespace(node->name);
            } else {
                register_using_symbol(node->name);
            }
            break;
        }

        case AST_NAMESPACE: {
            if (node->int_value == 1) {
                register_namespace_alias(node->name, node->type_name);
            } else {
                generate_declarations(node->children, out);
            }
            break;
        }

        case AST_LABEL: {
            if (node->name != NULL) {
                char lbl[256];
                emit_user_label_name(lbl, sizeof(lbl), node->name);
                fprintf(out, "%s:\n", lbl);
            }
            break;
        }

        case AST_GOTO: {
            if (node->name != NULL) {
                char lbl[256];
                emit_user_label_name(lbl, sizeof(lbl), node->name);
                fprintf(out, "    jmp %s\n", lbl);
            }
            break;
        }

        default:
            break;
    }
}

static void scan_local_variables(ASTNode* node, int* current_offset) {
    while (node != NULL) {
        if (node->type == AST_VAR_DECLARATION) {
            if (node->is_static) {
                char asm_lbl[128];
                #if defined(__linux__) || defined(__ELF__)
                sprintf(asm_lbl, "static_%s_%d", node->name, ++static_local_counter);
#else
                sprintf(asm_lbl, "_static_%s_%d", node->name, ++static_local_counter);
#endif
                
                int is_str = (node->type_name && strstr(node->type_name, "string") != NULL && strchr(node->type_name, '*') == NULL) ? 1 : 0;
                int is_arr = node->is_array;
                int arr_sz = node->array_size;
                
                int int_v = 0;
                char* str_v = NULL;
                if (node->init_value != NULL) {
                    int val = 0;
                    if (eval_const_expr(node->init_value, &val)) {
                        int_v = val;
                    } else if (node->init_value->type == AST_NUMBER) {
                        int_v = node->init_value->int_value;
                    } else if (node->init_value->type == AST_NULL) {
                        int_v = 0;
                    }
                    if (node->init_value->type == AST_STRING && node->init_value->string_value != NULL) {
                        str_v = node->init_value->string_value;
                    }
                }
                
                StaticLocalVar* slv = malloc(sizeof(StaticLocalVar));
                slv->asm_name = strdup(asm_lbl);
                slv->int_val = int_v;
                slv->string_val = str_v ? strdup(str_v) : NULL;
                slv->is_string = is_str;
                slv->is_array = is_arr;
                slv->array_size = arr_sz;
                slv->element_size = compute_type_size(node->type_name);
                slv->next = declared_static_locals;
                declared_static_locals = slv;
                
                add_static_symbol(node->name, asm_lbl, node->type_name, is_str, is_arr, arr_sz, node->is_const, node->line, node->column);
            } else {
                int var_size = get_param_or_var_size(node);
                int is_str = (node->type_name && strstr(node->type_name, "string") != NULL && strchr(node->type_name, '*') == NULL) ? 1 : 0;
                int is_arr = node->is_array;
                int arr_sz = node->array_size;
                if (target_bits == 64 && var_size >= 8 && (*current_offset % 8) != 0) {
                    *current_offset += (8 - (*current_offset % 8));
                }
                *current_offset += var_size;
                int offset = -(*current_offset);
                add_symbol(node->name, offset, 0, node->type_name, is_str, is_arr, arr_sz, node->is_const, node->line, node->column);
                if (node->is_stack_promoted && node->stack_promoted_size > 0) {
                    int bsz = node->stack_promoted_size;
                    if (target_bits == 64 && (bsz % 8) != 0) {
                        bsz += (8 - (bsz % 8));
                    }
                    *current_offset += bsz;
                    Symbol* s = find_symbol(node->name);
                    if (s != NULL) {
                        s->is_stack_promoted = 1;
                        s->stack_promoted_buf_offset = -(*current_offset);
                    }
                }
            }
        } else if (node->type == AST_TUPLE_VAR_DECL) {
            ASTNode* item = node->params;
            while (item) {
                int var_size = (target_bits == 64) ? 8 : 4;
                if (item->type_name) {
                    int sz = compute_type_size(item->type_name);
                    if (sz > 0) var_size = sz;
                }
                if (target_bits == 64 && var_size >= 8 && (*current_offset % 8) != 0) {
                    *current_offset += (8 - (*current_offset % 8));
                } else if (target_bits == 32 && var_size >= 4 && (*current_offset % 4) != 0) {
                    *current_offset += (4 - (*current_offset % 4));
                }
                *current_offset += var_size;
                int offset = -(*current_offset);
                add_symbol(item->name, offset, 0, item->type_name ? item->type_name : "int", 0, 0, 0, 0, item->line, item->column);
                item = item->next;
            }
        } else if (node->type == AST_BLOCK) {
            scan_local_variables(node->statements, current_offset);
        } else if (node->type == AST_IF) {
            if (generator_opt_level >= 1) {
                int base_off = *current_offset;
                int off_then = base_off;
                scan_local_variables(node->body, &off_then);
                int off_else = base_off;
                if (node->else_branch) scan_local_variables(node->else_branch, &off_else);
                *current_offset = (off_then > off_else) ? off_then : off_else;
            } else {
                scan_local_variables(node->body, current_offset);
                if (node->else_branch) scan_local_variables(node->else_branch, current_offset);
            }
        } else if (node->type == AST_WHILE) {
            scan_local_variables(node->body, current_offset);
        } else if (node->type == AST_FOR) {
            if (node->init_value) scan_local_variables(node->init_value, current_offset);
            scan_local_variables(node->body, current_offset);
        } else if (node->type == AST_DO_WHILE) {
            scan_local_variables(node->body, current_offset);
        } else if (node->type == AST_SWITCH) {
            if (generator_opt_level >= 1) {
                int base_off = *current_offset;
                int max_c_off = base_off;
                ASTNode* c = node->body;
                while (c != NULL) {
                    int off_c = base_off;
                    scan_local_variables(c->body, &off_c);
                    if (off_c > max_c_off) max_c_off = off_c;
                    c = c->next;
                }
                *current_offset = max_c_off;
            } else {
                ASTNode* c = node->body;
                while (c != NULL) {
                    scan_local_variables(c->body, current_offset);
                    c = c->next;
                }
            }
        }
        node = node->next;
    }
}

static void register_function_local_usings_and_aliases(ASTNode* node) {
    while (node != NULL) {
        if (node->type == AST_USING) {
            if (node->int_value == 1) {
                register_using_namespace(node->name);
            } else {
                register_using_symbol(node->name);
            }
        } else if (node->type == AST_NAMESPACE && node->int_value == 1) {
            register_namespace_alias(node->name, node->type_name);
        } else if (node->type == AST_BLOCK) {
            register_function_local_usings_and_aliases(node->statements);
        } else if (node->type == AST_IF) {
            register_function_local_usings_and_aliases(node->body);
            if (node->else_branch) register_function_local_usings_and_aliases(node->else_branch);
        } else if (node->type == AST_WHILE || node->type == AST_FOR || node->type == AST_DO_WHILE) {
            register_function_local_usings_and_aliases(node->body);
        }
        node = node->next;
    }
}

static void register_all_namespace_aliases(ASTNode* decl) {
    while (decl != NULL) {
        if (decl->type == AST_NAMESPACE) {
            if (decl->int_value == 1) {
                register_namespace_alias(decl->name, decl->type_name);
            } else {
                register_all_namespace_aliases(decl->children);
            }
        } else if (decl->type == AST_IMPORT) {
            if (decl->children != NULL) {
                register_all_namespace_aliases(decl->children);
            }
        }
        decl = decl->next;
    }
}

static void scan_address_taken(ASTNode* node, const char* blacklist[64], int* blacklist_count) {
    if (node == NULL || *blacklist_count >= 64) return;
    if (node->type == AST_UNARY_EXPR && node->op == '&' && node->left != NULL && node->left->type == AST_IDENTIFIER) {
        for (int i = 0; i < *blacklist_count; i++) {
            if (strcmp(blacklist[i], node->left->name) == 0) return;
        }
        blacklist[(*blacklist_count)++] = node->left->name;
    }
    scan_address_taken(node->children, blacklist, blacklist_count);
    scan_address_taken(node->fields, blacklist, blacklist_count);
    scan_address_taken(node->params, blacklist, blacklist_count);
    scan_address_taken(node->body, blacklist, blacklist_count);
    scan_address_taken(node->else_branch, blacklist, blacklist_count);
    scan_address_taken(node->statements, blacklist, blacklist_count);
    scan_address_taken(node->init_value, blacklist, blacklist_count);
    scan_address_taken(node->update_expr, blacklist, blacklist_count);
    scan_address_taken(node->return_value, blacklist, blacklist_count);
    scan_address_taken(node->expr, blacklist, blacklist_count);
    scan_address_taken(node->callee, blacklist, blacklist_count);
    scan_address_taken(node->args, blacklist, blacklist_count);
    scan_address_taken(node->left, blacklist, blacklist_count);
    scan_address_taken(node->right, blacklist, blacklist_count);
    scan_address_taken(node->next, blacklist, blacklist_count);
}

static void count_symbol_usage_score(ASTNode* node, int loop_weight, const char* var_name, int* score) {
    if (node == NULL) return;
    if (node->type == AST_IDENTIFIER && node->name != NULL && strcmp(node->name, var_name) == 0) {
        *score += loop_weight;
    }
    int next_weight = loop_weight;
    if (node->type == AST_WHILE || node->type == AST_FOR || node->type == AST_DO_WHILE) {
        next_weight *= 10;
    }
    count_symbol_usage_score(node->children, next_weight, var_name, score);
    count_symbol_usage_score(node->fields, next_weight, var_name, score);
    count_symbol_usage_score(node->params, next_weight, var_name, score);
    count_symbol_usage_score(node->body, next_weight, var_name, score);
    count_symbol_usage_score(node->else_branch, next_weight, var_name, score);
    count_symbol_usage_score(node->statements, next_weight, var_name, score);
    count_symbol_usage_score(node->init_value, next_weight, var_name, score);
    count_symbol_usage_score(node->update_expr, next_weight, var_name, score);
    count_symbol_usage_score(node->return_value, next_weight, var_name, score);
    count_symbol_usage_score(node->expr, next_weight, var_name, score);
    count_symbol_usage_score(node->callee, next_weight, var_name, score);
    count_symbol_usage_score(node->args, next_weight, var_name, score);
    count_symbol_usage_score(node->left, next_weight, var_name, score);
    count_symbol_usage_score(node->right, next_weight, var_name, score);
    count_symbol_usage_score(node->next, loop_weight, var_name, score);
}

static void scan_symbol_liveness_rec(ASTNode* node, int* current_tick, const char* var_name, int* start_tick, int* end_tick, int depth) {
    if (node == NULL || depth > 500) return;
    (*current_tick)++;
    if ((node->type == AST_IDENTIFIER || node->type == AST_VAR_DECLARATION) && node->name != NULL && strcmp(node->name, var_name) == 0) {
        if (*start_tick == -1 || *current_tick < *start_tick) {
            *start_tick = *current_tick;
        }
        if (*current_tick > *end_tick) {
            *end_tick = *current_tick;
        }
    }
    int is_loop = (node->type == AST_WHILE || node->type == AST_FOR || node->type == AST_DO_WHILE);
    int loop_start = *current_tick;

    scan_symbol_liveness_rec(node->children, current_tick, var_name, start_tick, end_tick, depth + 1);
    scan_symbol_liveness_rec(node->fields, current_tick, var_name, start_tick, end_tick, depth + 1);
    scan_symbol_liveness_rec(node->params, current_tick, var_name, start_tick, end_tick, depth + 1);
    scan_symbol_liveness_rec(node->body, current_tick, var_name, start_tick, end_tick, depth + 1);
    scan_symbol_liveness_rec(node->else_branch, current_tick, var_name, start_tick, end_tick, depth + 1);
    scan_symbol_liveness_rec(node->statements, current_tick, var_name, start_tick, end_tick, depth + 1);
    scan_symbol_liveness_rec(node->init_value, current_tick, var_name, start_tick, end_tick, depth + 1);
    scan_symbol_liveness_rec(node->update_expr, current_tick, var_name, start_tick, end_tick, depth + 1);
    scan_symbol_liveness_rec(node->return_value, current_tick, var_name, start_tick, end_tick, depth + 1);
    scan_symbol_liveness_rec(node->expr, current_tick, var_name, start_tick, end_tick, depth + 1);
    scan_symbol_liveness_rec(node->callee, current_tick, var_name, start_tick, end_tick, depth + 1);
    scan_symbol_liveness_rec(node->args, current_tick, var_name, start_tick, end_tick, depth + 1);
    scan_symbol_liveness_rec(node->left, current_tick, var_name, start_tick, end_tick, depth + 1);
    scan_symbol_liveness_rec(node->right, current_tick, var_name, start_tick, end_tick, depth + 1);

    if (is_loop) {
        int loop_end = *current_tick;
        if (*start_tick != -1 && *start_tick <= loop_end && *end_tick >= loop_start) {
            if (loop_start < *start_tick) *start_tick = loop_start;
            if (loop_end > *end_tick) *end_tick = loop_end;
        }
    }
    scan_symbol_liveness_rec(node->next, current_tick, var_name, start_tick, end_tick, depth + 1);
}

static void scan_symbol_liveness(ASTNode* node, int* current_tick, const char* var_name, int* start_tick, int* end_tick) {
    scan_symbol_liveness_rec(node, current_tick, var_name, start_tick, end_tick, 0);
}

static void run_global_register_allocator(ASTNode* body) {
    memset(current_func_used_callee_regs, 0, sizeof(current_func_used_callee_regs));
    if (generator_opt_level < 1 || body == NULL) return;
    
    const char* blacklist[64];
    int blacklist_count = 0;
    scan_address_taken(body, blacklist, &blacklist_count);

    Symbol* candidates[64];
    int candidate_scores[64];
    int candidate_count = 0;

    Symbol* s = current_symbols;
    while (s != NULL && candidate_count < 64) {
        if (!s->is_param && !s->is_string && !s->is_array && !s->is_static &&
            !s->is_float && !s->is_double && !s->is_stack_promoted &&
            (s->type_name == NULL || strchr(s->type_name, '*') == NULL) &&
            find_struct_def(s->type_name) == NULL) {
            int is_bl = 0;
            for (int i = 0; i < blacklist_count; i++) {
                if (strcmp(blacklist[i], s->name) == 0) {
                    is_bl = 1;
                    break;
                }
            }
            if (!is_bl) {
                int sc = 0;
                count_symbol_usage_score(body, 1, s->name, &sc);
                if (sc >= 2) {
                    candidates[candidate_count] = s;
                    candidate_scores[candidate_count] = sc;
                    candidate_count++;
                }
            }
        }
        s = s->next;
    }

    for (int i = 0; i < candidate_count - 1; i++) {
        for (int j = i + 1; j < candidate_count; j++) {
            if (candidate_scores[j] > candidate_scores[i]) {
                int t_sc = candidate_scores[i];
                candidate_scores[i] = candidate_scores[j];
                candidate_scores[j] = t_sc;
                Symbol* t_s = candidates[i];
                candidates[i] = candidates[j];
                candidates[j] = t_s;
            }
        }
    }

    // Análisis de intervalos activos (Live-Range Interval Analysis)
    int cand_start[64];
    int cand_end[64];
    for (int i = 0; i < candidate_count; i++) {
        cand_start[i] = -1;
        cand_end[i] = -1;
        int tick = 0;
        scan_symbol_liveness(body, &tick, candidates[i]->name, &cand_start[i], &cand_end[i]);
    }

    int max_regs = (target_bits == 64) ? 5 : 3;
    // Asignación de registros por intervalos no superpuestos (Linear Scan Register Allocation)
    int reg_assigned_count[6] = {0};
    int reg_assigned_indices[6][64];

    for (int i = 0; i < candidate_count; i++) {
        int assigned = 0;
        if (cand_start[i] < 0 || cand_end[i] < 0) {
            candidates[i]->assigned_reg = 0;
            continue;
        }
        for (int r = 1; r <= max_regs; r++) {
            int conflict = 0;
            for (int k = 0; k < reg_assigned_count[r]; k++) {
                int other = reg_assigned_indices[r][k];
                if (cand_start[other] < 0 || cand_end[other] < 0) {
                    conflict = 1;
                    break;
                }
                if (!(cand_end[i] < cand_start[other] || cand_end[other] < cand_start[i])) {
                    conflict = 1;
                    break;
                }
            }
            if (!conflict) {
                candidates[i]->assigned_reg = r;
                current_func_used_callee_regs[r] = 1;
                reg_assigned_indices[r][reg_assigned_count[r]++] = i;
                assigned = 1;
                break;
            }
        }
        if (!assigned) {
            candidates[i]->assigned_reg = 0;
        }
    }
}

static void emit_pgo_main_init(FILE* out) {
    if (!pgo_is_generate_enabled()) return;
    const char* prof_file = pgo_get_profile_path();
    int str_id = add_string_literal(prof_file);

    if (target_bits == 64) {
#ifdef _WIN32
        fprintf(out, "    leaq .LC%d(%%rip), %%rcx\n", str_id);
        fprintf(out, "    subq $32, %%rsp\n");
        fprintf(out, "    call itsuki_pgo_set_file\n");
        fprintf(out, "    addq $32, %%rsp\n");
#else
        fprintf(out, "    leaq .LC%d(%%rip), %%rdi\n", str_id);
        fprintf(out, "    call itsuki_pgo_set_file\n");
#endif
    } else {
        fprintf(out, "    pushl $.LC%d\n", str_id);
#if defined(__linux__) || defined(__ELF__)
        fprintf(out, "    call itsuki_pgo_set_file\n");
#else
        fprintf(out, "    call _itsuki_pgo_set_file\n");
#endif
        fprintf(out, "    addl $4, %%esp\n");
    }

    for (int i = 0; i < pgo_tracked_func_count; i++) {
        const char* fname = pgo_tracked_func_names[i];
        int name_id = add_string_literal(fname);
        if (target_bits == 64) {
#ifdef _WIN32
            fprintf(out, "    leaq .LC%d(%%rip), %%rcx\n", name_id);
            fprintf(out, "    leaq __pgo_cnt_%s(%%rip), %%rdx\n", fname);
            fprintf(out, "    movl $1, %%r8d\n");
            fprintf(out, "    subq $32, %%rsp\n");
            fprintf(out, "    call itsuki_pgo_register\n");
            fprintf(out, "    addq $32, %%rsp\n");
#else
            fprintf(out, "    leaq .LC%d(%%rip), %%rdi\n", name_id);
            fprintf(out, "    leaq __pgo_cnt_%s(%%rip), %%rsi\n", fname);
            fprintf(out, "    movl $1, %%edx\n");
            fprintf(out, "    call itsuki_pgo_register\n");
#endif
        } else {
            fprintf(out, "    pushl $0\n");
            fprintf(out, "    pushl $__pgo_cnt_%s\n", fname);
            fprintf(out, "    pushl $.LC%d\n", name_id);
#if defined(__linux__) || defined(__ELF__)
            fprintf(out, "    call itsuki_pgo_register\n");
#else
            fprintf(out, "    call _itsuki_pgo_register\n");
#endif
            fprintf(out, "    addl $12, %%esp\n");
        }
    }
}

static void collect_pgo_functions(ASTNode* node) {
    if (!node) return;
    if (node->type == AST_FUNCTION_DECLARATION && node->name) {
        char mangled[128];
        snprintf(mangled, sizeof(mangled), "%s", node->name);
        pgo_track_func(mangled);
    }
    if (node->children) collect_pgo_functions(node->children);
    if (node->body) collect_pgo_functions(node->body);
    if (node->next) collect_pgo_functions(node->next);
}

static void generate_function(ASTNode* node, FILE* out) {
    if (node->body == NULL) return; // Prototipo o función externa en runtime
    current_func_namespace = node->namespace_prefix;
    current_func_name = node->name;
    free_symbols();
    
    UsingNS* saved_active_usings = active_usings;
    UsingSymbol* saved_active_using_symbols = active_using_symbols;
    NamespaceAlias* saved_active_namespace_aliases = active_namespace_aliases;
    
    if (node->body != NULL) {
        register_function_local_usings_and_aliases(node->body);
    }
    
    // Determinar nombre ensamblador (con namespace mangling)
    char mangled_name[512];
    if (node->namespace_prefix != NULL && strlen(node->namespace_prefix) > 0) {
        char clean_ns[256];
        int c_idx = 0;
        for (int i = 0; node->namespace_prefix[i] != '\0' && c_idx < 250; i++) {
            if (node->namespace_prefix[i] == ':' && node->namespace_prefix[i+1] == ':') {
                clean_ns[c_idx++] = '_';
                i++;
            } else {
                clean_ns[c_idx++] = node->namespace_prefix[i];
            }
        }
        clean_ns[c_idx] = '\0';
        char clean_name[256];
        int n_idx = 0;
        for (int i = 0; node->name[i] != '\0' && n_idx < 250; i++) {
            if (node->name[i] == '~') {
                clean_name[n_idx++] = 'd';
                clean_name[n_idx++] = 't';
                clean_name[n_idx++] = 'o';
                clean_name[n_idx++] = 'r';
                clean_name[n_idx++] = '_';
            } else {
                clean_name[n_idx++] = node->name[i];
            }
        }
        clean_name[n_idx] = '\0';
        sprintf(mangled_name, "%s_%s", clean_ns, clean_name);
    } else {
        char clean_name[256];
        int n_idx = 0;
        for (int i = 0; node->name[i] != '\0' && n_idx < 250; i++) {
            if (node->name[i] == '~') {
                clean_name[n_idx++] = 'd';
                clean_name[n_idx++] = 't';
                clean_name[n_idx++] = 'o';
                clean_name[n_idx++] = 'r';
                clean_name[n_idx++] = '_';
            } else {
                clean_name[n_idx++] = node->name[i];
            }
        }
        clean_name[n_idx] = '\0';
        strcpy(mangled_name, clean_name);
    }
    strncpy(current_func_mangled, mangled_name, sizeof(current_func_mangled) - 1);
    
    // Registrar parámetros: 8(%ebp) o 16(%rbp)
    ASTNode* param = node->params;
    int param_idx = 0;
    while (param != NULL) {
        int slot_size = (target_bits == 64) ? 8 : 4;
        int base_off = (target_bits == 64) ? 16 : 8;
        int offset = base_off + (param_idx * slot_size);
        int is_str = (param->type_name && strstr(param->type_name, "string") != NULL && strchr(param->type_name, '*') == NULL) ? 1 : 0;
        add_symbol(param->name, offset, 1, param->type_name, is_str, 0, 0, param->is_const, param->line, param->column);
        param_idx++;
        param = param->next;
    }
    
    // Escanear variables locales y asignar espacio en la pila
    int current_offset = 0;
    if (node->body != NULL) {
        scan_local_variables(node->body, &current_offset);
        run_global_register_allocator(node->body);
        
        int num_saved = 0;
        int reg_slot_sz = (target_bits == 64) ? 8 : 4;
        int max_check = (target_bits == 64) ? 5 : 3;
        for (int r = 1; r <= max_check; r++) {
            if (current_func_used_callee_regs[r]) num_saved++;
        }
        if (num_saved > 0) {
            Symbol* cur = current_symbols;
            while (cur != NULL) {
                if (!cur->is_param && !cur->is_static) {
                    cur->stack_offset -= (reg_slot_sz * num_saved);
                    if (cur->is_stack_promoted && cur->stack_promoted_buf_offset != 0) {
                        cur->stack_promoted_buf_offset -= (reg_slot_sz * num_saved);
                    }
                }
                cur = cur->next;
            }
            current_offset += (reg_slot_sz * num_saved);
        }
        
        scan_inlines(node->body, &current_offset, 0);
    }
    
    // Generar etiquetas de la función
    if (pgo_is_use_enabled() && pgo_is_func_hot(mangled_name)) {
        fprintf(out, ".align 32\n");
    }
    if (strcmp(node->name, "main") == 0) {
        fprintf(out, "\n.text\n");
    } else if (node->is_static) {
        fprintf(out, "\n.text\n");
    } else {
#if defined(__linux__) || defined(__ELF__)
        fprintf(out, "\n.text\n");
        fprintf(out, ".weak %s\n", mangled_name);
#else
        fprintf(out, "\n.section .text$%s,\"x\"\n", mangled_name);
        fprintf(out, ".linkonce discard\n");
#endif
    }
    if (!node->is_static) {
        if (target_bits == 32) {
#ifdef _WIN32
            fprintf(out, ".globl _%s\n", mangled_name);
#endif
        }
        fprintf(out, ".globl %s\n", mangled_name);
#if defined(__linux__) || defined(__ELF__)
        fprintf(out, ".type %s, @function\n", mangled_name);
#endif
    }
    if (target_bits == 32) {
#ifdef _WIN32
        fprintf(out, "_%s:\n", mangled_name);
#endif
    }
    fprintf(out, "%s:\n", mangled_name);
    if (emit_debug_info) {
        fprintf(out, "    .cfi_startproc\n");
    }
    
    // Prólogo (alineado a 16 bytes con preservación de registros callee-saved)
    int num_saved = 0;
    int reg_slot_sz = (target_bits == 64) ? 8 : 4;
    int max_check = (target_bits == 64) ? 5 : 3;
    for (int r = 1; r <= max_check; r++) {
        if (current_func_used_callee_regs[r]) num_saved++;
    }
    int frame_size = current_offset + 32;
    if (frame_size % 16 != 0) frame_size += (16 - (frame_size % 16));
    int stack_alloc = frame_size - (reg_slot_sz * num_saved);
    if (stack_alloc < 0) stack_alloc = 0;

    int is_pure_leaf = (generator_opt_level >= 1 &&
                        node->params == NULL &&
                        current_offset == 0 &&
                        num_saved == 0 &&
                        !ast_has_any_calls(node->body));

    if (!is_pure_leaf) {
        if (target_bits == 64) {
            fprintf(out, "    pushq %%rbp\n");
            fprintf(out, "    movq %%rsp, %%rbp\n");
            for (int r = 1; r <= 5; r++) {
                if (current_func_used_callee_regs[r]) {
                    fprintf(out, "    pushq %s\n", callee_reg_names_64[r]);
                }
            }
            if (stack_alloc > 0) {
                if (stack_alloc > 4096) {
                    static int probe_counter_64 = 0;
                    probe_counter_64++;
                    fprintf(out, "    movq %%rsp, %%r11\n");
                    fprintf(out, "    subq $%d, %%r11\n", stack_alloc);
                    fprintf(out, ".Lprobe_loop_64_%s_%d:\n", mangled_name, probe_counter_64);
                    fprintf(out, "    subq $4096, %%rsp\n");
                    fprintf(out, "    testq %%rsp, (%%rsp)\n");
                    fprintf(out, "    leaq -4096(%%rsp), %%rax\n");
                    fprintf(out, "    cmpq %%r11, %%rax\n");
                    fprintf(out, "    jae .Lprobe_loop_64_%s_%d\n", mangled_name, probe_counter_64);
                    fprintf(out, "    movq %%r11, %%rsp\n");
                    fprintf(out, "    testq %%rsp, (%%rsp)\n");
                } else {
                    fprintf(out, "    subq $%d, %%rsp\n", stack_alloc);
                }
            }
#ifdef _WIN32
            fprintf(out, "    movq %%rcx, 16(%%rbp)\n");
            fprintf(out, "    movq %%rdx, 24(%%rbp)\n");
            fprintf(out, "    movq %%r8,  32(%%rbp)\n");
            fprintf(out, "    movq %%r9,  40(%%rbp)\n");
#else
            fprintf(out, "    movq %%rdi, 16(%%rbp)\n");
            fprintf(out, "    movq %%rsi, 24(%%rbp)\n");
            fprintf(out, "    movq %%rdx, 32(%%rbp)\n");
            fprintf(out, "    movq %%rcx, 40(%%rbp)\n");
            fprintf(out, "    movq %%r8,  48(%%rbp)\n");
            fprintf(out, "    movq %%r9,  56(%%rbp)\n");
#endif
        } else {
            fprintf(out, "    pushl %%ebp\n");
            fprintf(out, "    movl %%esp, %%ebp\n");
            for (int r = 1; r <= 3; r++) {
                if (current_func_used_callee_regs[r]) {
                    fprintf(out, "    pushl %s\n", callee_reg_names_x86_32[r]);
                }
            }
            if (stack_alloc > 0) {
                if (stack_alloc > 4096) {
                    static int probe_counter_32 = 0;
                    probe_counter_32++;
                    fprintf(out, "    movl %%esp, %%ecx\n");
                    fprintf(out, "    subl $%d, %%ecx\n", stack_alloc);
                    fprintf(out, ".Lprobe_loop_32_%s_%d:\n", mangled_name, probe_counter_32);
                    fprintf(out, "    subl $4096, %%esp\n");
                    fprintf(out, "    testl %%esp, (%%esp)\n");
                    fprintf(out, "    leal -4096(%%esp), %%eax\n");
                    fprintf(out, "    cmpl %%ecx, %%eax\n");
                    fprintf(out, "    jae .Lprobe_loop_32_%s_%d\n", mangled_name, probe_counter_32);
                    fprintf(out, "    movl %%ecx, %%esp\n");
                    fprintf(out, "    testl %%esp, (%%esp)\n");
                } else {
                    fprintf(out, "    subl $%d, %%esp\n", stack_alloc);
                }
            }
        }
    }
    if (pgo_is_generate_enabled()) {
        pgo_track_func(mangled_name);
        if (target_bits == 64) {
            fprintf(out, "    incq __pgo_cnt_%s(%%rip)\n", mangled_name);
        } else {
            fprintf(out, "    incl __pgo_cnt_%s\n", mangled_name);
        }
    }
    if (strcmp(node->name, "main") == 0) {
        emit_pgo_main_init(out);
    }
    fprintf(out, ".Ltco_start_%s:\n", mangled_name);
    
    // Generar sentencias del cuerpo
    if (node->body != NULL) {
        generate_statement(node->body, out);
    }
    
    // Epílogo unificado (restaura registros callee-saved y alinea el stack frame)
    fprintf(out, ".Lfunc_epilogue_%s:\n", mangled_name);
    if (!is_pure_leaf) {
        if (target_bits == 64 && num_saved > 0) {
            fprintf(out, "    leaq -%d(%%rbp), %%rsp\n", 8 * num_saved);
            for (int r = 5; r >= 1; r--) {
                if (current_func_used_callee_regs[r]) {
                    fprintf(out, "    popq %s\n", callee_reg_names_64[r]);
                }
            }
        } else if (target_bits == 32 && num_saved > 0) {
            fprintf(out, "    leal -%d(%%ebp), %%esp\n", 4 * num_saved);
            for (int r = 3; r >= 1; r--) {
                if (current_func_used_callee_regs[r]) {
                    fprintf(out, "    popl %s\n", callee_reg_names_x86_32[r]);
                }
            }
        }
        if (target_bits == 64) {
            fprintf(out, "    movq %%rbp, %%rsp\n");
            fprintf(out, "    popq %%rbp\n");
        } else {
            fprintf(out, "    movl %%ebp, %%esp\n");
            fprintf(out, "    popl %%ebp\n");
        }
    }
    fprintf(out, "    ret\n");
    if (emit_debug_info) {
        fprintf(out, "    .cfi_endproc\n");
    }
    check_unused_symbols();
    free_symbols();
    active_usings = saved_active_usings;
    active_using_symbols = saved_active_using_symbols;
    active_namespace_aliases = saved_active_namespace_aliases;
    current_func_namespace = NULL;
    current_func_name = NULL;
}

static void generate_declarations(ASTNode* decl, FILE* out) {
    while (decl != NULL) {
        if (decl->type == AST_USING) {
            if (decl->int_value == 1) {
                register_using_namespace(decl->name);
            } else {
                register_using_symbol(decl->name);
            }
        } else if (decl->type == AST_CLASS) {
            ASTNode* m = decl->body;
            while (m != NULL) {
                if (m->type == AST_FUNCTION_DECLARATION) {
                    if (!m->is_extern && m->body != NULL) {
                        generate_function(m, out);
                    }
                }
                m = m->next;
            }
        } else if (decl->type == AST_FUNCTION_DECLARATION) {
            if (!decl->is_extern && decl->body != NULL) {
                generate_function(decl, out);
            }
        } else if (decl->type == AST_NAMESPACE) {
            if (decl->int_value == 1) {
                register_namespace_alias(decl->name, decl->type_name);
            } else {
                generate_declarations(decl->children, out);
            }
        } else if (decl->type == AST_IMPORT) {
            if (decl->children != NULL) {
                generate_declarations(decl->children, out);
            }
        } else if (decl->type == AST_VAR_DECLARATION) {
            // Ya registrado y emitido en .data o .rdata
        } else if (decl->type == AST_INLINE_ASM) {
            emit_inline_asm(decl->string_value, out);
        } else if (decl->type == AST_INLINE_C) {
            if (decl->string_value != NULL) {
                inline_c_count++;
                append_inline_c_raw("\n");
                append_inline_c_raw(decl->string_value);
                append_inline_c_raw("\n");
            }
        }
        decl = decl->next;
    }
}

void generate_code(ASTNode* node, const char* output_filename) {
    inline_c_count = 0;
    inline_c_len = 0;
    float_count = 0;
    peephole_opts_count = 0;
    if (inline_c_buffer) inline_c_buffer[0] = '\0';
    snprintf(inline_c_file_path, sizeof(inline_c_file_path), "%s.inline_c.c", output_filename);

    FILE* out = fopen(output_filename, "w");
    if (!out) {
        printf("Error al crear el archivo ensamblador %s\n", output_filename);
        exit(1);
    }
    if (emit_debug_info && generator_current_filename) {
        fprintf(out, "    .file 1 \"%s\"\n", generator_current_filename);
    }
    
    // 1. Recolectar literales de cadena y de punto flotante
    string_count = 0;
    collect_strings(node);
    collect_floats(node);
    if (pgo_is_generate_enabled()) {
        pgo_tracked_func_count = 0;
        collect_pgo_functions(node);
    }
    
    // 2. Liberar listas previas y registrar structs, funciones y variables globales declaradas
    while (declared_structs) { StructDef* n = declared_structs->next; free(declared_structs->name); free(declared_structs); declared_structs = n; }
    while (declared_functions) { DeclaredFunc* n = declared_functions->next; free(declared_functions->name); free(declared_functions); declared_functions = n; }
    while (declared_globals) { GlobalVar* n = declared_globals->next; free(declared_globals->name); free(declared_globals); declared_globals = n; }
    while (declared_static_locals) { StaticLocalVar* n = declared_static_locals->next; free(declared_static_locals); declared_static_locals = n; }
    while (active_usings) { UsingNS* n = active_usings->next; free(active_usings->name); free(active_usings); active_usings = n; }
    while (active_namespace_aliases) { NamespaceAlias* n = active_namespace_aliases->next; free(active_namespace_aliases->alias); free(active_namespace_aliases->target); free(active_namespace_aliases); active_namespace_aliases = n; }
    while (active_using_symbols) { UsingSymbol* n = active_using_symbols->next; free(active_using_symbols->symbol_name); free(active_using_symbols->namespace_name); free(active_using_symbols->full_scoped_name); free(active_using_symbols); active_using_symbols = n; }
    declared_structs = NULL;
    declared_functions = NULL;
    declared_globals = NULL;
    declared_static_locals = NULL;
    static_local_counter = 0;
    active_usings = NULL;
    active_namespace_aliases = NULL;
    active_using_symbols = NULL;
    if (node->type == AST_PROGRAM) {
        register_all_namespace_aliases(node->children);
        register_declared_structs(node->children);
        register_declared_functions(node->children);
        register_declared_variables(node->children);
    }
    
    // 3. Sección de constantes / rdata
    #if defined(__linux__) || defined(__ELF__)
    fprintf(out, ".section .rodata\n");
#else
    fprintf(out, ".section .rdata\n");
#endif
    int emitted_strings = 0;
    for (int i = 0; i < string_count; i++) {
        fprintf(out, ".LC%d:\n    .asciz ", string_table[i].id);
        print_assembly_string(out, string_table[i].value);
        fprintf(out, "\n");
    }
    emitted_strings = string_count;

    // Formatos de punto flotante para fundamental::print / printf
    fprintf(out, ".align 4\n.LC_FMT_FLT:\n    .asciz \"%%f\"\n");
    fprintf(out, ".align 4\n.LC_FMT_FLT_NL:\n    .asciz \"%%f\\n\"\n");

    // Emitir tabla inicial de constantes flotantes
    int emitted_floats = 0;
    for (int i = 0; i < float_count; i++) {
        if (float_table[i].is_double) {
            fprintf(out, ".align 8\n.LC_DBL_%d:\n    .double %.17g\n", i, float_table[i].value);
        } else {
            fprintf(out, ".align 4\n.LC_FLT_%d:\n    .float %.9g\n", i, (float)float_table[i].value);
        }
    }
    emitted_floats = float_count;
    
    // Emitir constantes globales en .rdata
    GlobalVar* gv = declared_globals;
    while (gv != NULL) {
        if (gv->is_const) {
            fprintf(out, ".align %d\n", (gv->is_double || gv->is_64bit) ? 8 : 4);
            fprintf(out, "%s:\n", gv->asm_name);
            if (gv->string_val != NULL) {
                fprintf(out, "    .asciz ");
                print_assembly_string(out, gv->string_val);
                fprintf(out, "\n");
            } else if (gv->is_array && gv->array_size > 0) {
                int esz = compute_type_size(gv->type_name);
                if (esz <= 0) esz = (gv->is_double || gv->is_64bit) ? 8 : 4;
                fprintf(out, "    .space %d\n", gv->array_size * esz);
            } else if (gv->is_float) {
                fprintf(out, "    .float %.9g\n", (float)gv->double_val);
            } else if (gv->is_double) {
                fprintf(out, "    .double %.17g\n", gv->double_val);
            } else if (gv->is_64bit) {
                fprintf(out, "    .quad %lld\n", (long long)gv->int_val);
            } else {
                fprintf(out, "    .long %d\n", gv->int_val);
            }
        }
        gv = gv->next;
    }
    
    // Emitir Tablas Virtuales (VTables) para clases polimórficas
    StructDef* vsd = declared_structs;
    int has_vtable = 0;
    while (vsd != NULL) {
        if (vsd->is_polymorphic && vsd->vtable_count > 0) {
            if (!has_vtable) {
#if defined(__linux__) || defined(__ELF__)
                fprintf(out, "\n.section .rodata\n");
#else
                fprintf(out, "\n.section .rdata,\"dr\"\n");
#endif
                has_vtable = 1;
            }
            fprintf(out, ".align %d\n", (target_bits == 64) ? 8 : 4);
#if defined(__linux__) || defined(__ELF__)
            fprintf(out, ".globl _VTable_%s\n", vsd->name);
            fprintf(out, "_VTable_%s:\n", vsd->name);
#else
            if (target_bits == 64) {
                fprintf(out, ".globl _VTable_%s\n", vsd->name);
                fprintf(out, "_VTable_%s:\n", vsd->name);
            } else {
                fprintf(out, ".globl _VTable_%s\n", vsd->name);
                fprintf(out, "_VTable_%s:\n", vsd->name);
            }
#endif
            for (int vi = 0; vi < vsd->vtable_count; vi++) {
#if defined(__linux__) || defined(__ELF__)
                fprintf(out, "    .quad %s\n", vsd->vtable_impls[vi]);
#else
                if (target_bits == 64) {
                    fprintf(out, "    .quad %s\n", vsd->vtable_impls[vi]);
                } else {
                    fprintf(out, "    .long _%s\n", vsd->vtable_impls[vi]);
                }
#endif
            }
        }
        vsd = vsd->next;
    }
    
    // Emitir variables globales mutables en .data si las hay (omitiendo externs)
    int has_mutable = 0;
    gv = declared_globals;
    while (gv != NULL) {
        if (!gv->is_const && !gv->is_extern) {
            if (!has_mutable) {
                fprintf(out, "\n.section .data\n");
                has_mutable = 1;
            }
            if (!gv->is_static) {
                fprintf(out, ".globl %s\n", gv->asm_name);
            }
            fprintf(out, ".align %d\n", (gv->is_double || gv->is_64bit) ? 8 : 4);
            fprintf(out, "%s:\n", gv->asm_name);
            if (gv->string_val != NULL) {
                fprintf(out, "    .asciz ");
                print_assembly_string(out, gv->string_val);
                fprintf(out, "\n");
            } else if (gv->is_array && gv->array_size > 0) {
                int esz = compute_type_size(gv->type_name);
                if (esz <= 0) esz = (gv->is_double || gv->is_64bit) ? 8 : 4;
                fprintf(out, "    .space %d\n", gv->array_size * esz);
            } else if (gv->is_float) {
                fprintf(out, "    .float %.9g\n", (float)gv->double_val);
            } else if (gv->is_double) {
                fprintf(out, "    .double %.17g\n", gv->double_val);
            } else if (gv->is_64bit) {
                fprintf(out, "    .quad %lld\n", (long long)gv->int_val);
            } else {
                fprintf(out, "    .long %d\n", gv->int_val);
            }
        }
        gv = gv->next;
    }
    
    // 4. Sección de código (.text)
    fprintf(out, "\n.text\n");
    
    // 5. Generar funciones del programa Itsuki
    if (node->type == AST_PROGRAM) {
        generate_declarations(node->children, out);
    }
    
    // 6. Emitir variables estáticas locales acumuladas en .data
    if (declared_static_locals != NULL) {
        fprintf(out, "\n.section .data\n");
        StaticLocalVar* slv = declared_static_locals;
        while (slv != NULL) {
            fprintf(out, ".align 4\n");
            fprintf(out, "%s:\n", slv->asm_name);
            if (slv->string_val != NULL) {
                fprintf(out, "    .asciz ");
                print_assembly_string(out, slv->string_val);
                fprintf(out, "\n");
            } else if (slv->is_array && slv->array_size > 0) {
                int esz = slv->element_size > 0 ? slv->element_size : 4;
                fprintf(out, "    .space %d\n", slv->array_size * esz);
            } else {
                fprintf(out, "    .long %d\n", slv->int_val);
            }
            slv = slv->next;
        }
    }

    // 7. Emitir cualquier constante flotante o literal de cadena restante creado dinamicamente
    if (string_count > emitted_strings) {
#if defined(__linux__) || defined(__ELF__)
        fprintf(out, "\n.section .rodata\n");
#else
        fprintf(out, "\n.section .rdata\n");
#endif
        for (int i = emitted_strings; i < string_count; i++) {
            fprintf(out, ".LC%d:\n    .asciz ", string_table[i].id);
            print_assembly_string(out, string_table[i].value);
            fprintf(out, "\n");
        }
        emitted_strings = string_count;
    }

    if (float_count > emitted_floats) {
#if defined(__linux__) || defined(__ELF__)
        fprintf(out, "\n.section .rodata\n");
#else
        fprintf(out, "\n.section .rdata\n");
#endif
        for (int i = emitted_floats; i < float_count; i++) {
            if (float_table[i].is_double) {
                fprintf(out, ".align 8\n.LC_DBL_%d:\n    .double %.17g\n", i, float_table[i].value);
            } else {
                fprintf(out, ".align 4\n.LC_FLT_%d:\n    .float %.9g\n", i, (float)float_table[i].value);
            }
        }
    }

    // 8. Seccion de contadores PGO con linkonce/comdat (para evitar simbolos duplicados al linkear multiples .o)
    if (pgo_is_generate_enabled()) {
        for (int i = 0; i < pgo_tracked_func_count; i++) {
            const char* fname = pgo_tracked_func_names[i];
#if defined(__linux__) || defined(__ELF__)
            fprintf(out, ".section .bss.__pgo_cnt_%s,\"awG\",@nobits,__pgo_cnt_%s,comdat\n", fname, fname);
#else
            fprintf(out, ".section .bss$__pgo_cnt_%s,\"w\"\n", fname);
            fprintf(out, ".linkonce discard\n");
#endif
            fprintf(out, ".globl __pgo_cnt_%s\n", fname);
            fprintf(out, ".align 8\n");
            fprintf(out, "__pgo_cnt_%s:\n", fname);
            if (target_bits == 64) {
                fprintf(out, "    .quad 0\n");
            } else {
                fprintf(out, "    .long 0\n");
            }
        }
    }
    
    fclose(out);

    // Si se recopilaron fragmentos de C en línea, escribirlos en el archivo compañero
    if (inline_c_count > 0 && inline_c_buffer != NULL && inline_c_len > 0) {
        FILE* cf = fopen(inline_c_file_path, "w");
        if (cf) {
            fprintf(cf, "#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n");
            fputs(inline_c_buffer, cf);
            fclose(cf);
        }
    }

    // Optimizador peephole si opt_level >= 1
    if (generator_opt_level >= 1) {
        peephole_optimize_file(output_filename);
    }
}
