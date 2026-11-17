#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include "arena.h"
#include "lexer.h"
#include "parser.h"
#include "semantics.h"
#include "optimizer.h"
#include "generator.h"
#include "preprocessor.h"
#include "embedded_lib.h"
#include "formatter.h"
#include "package_manager.h"
#include "arch_config.h"
#include "diagnostics.h"
#include "ir.h"
#include "pgo.h"

#ifdef _WIN32
#include <io.h>
__declspec(dllimport) unsigned long __stdcall GetModuleFileNameA(void* hModule, char* lpFilename, unsigned long nSize);
#else
#include <unistd.h>
#include <dirent.h>
#endif

void print_indent(int level) {
    for (int i = 0; i < level; i++) printf("  ");
}

void print_ast(ASTNode* node, int level) {
    if (node == NULL) return;
    
    while (node != NULL) {
        print_indent(level);
        switch (node->type) {
            case AST_PROGRAM:
                printf("[Program]\n");
                print_ast(node->children, level + 1);
                break;
                
            case AST_IMPORT:
                printf("[Include] <%s>\n", node->name);
                break;
                
            case AST_NAMESPACE:
                printf("[Namespace] %s\n", node->name);
                print_ast(node->children, level + 1);
                break;
                
            case AST_USING:
                printf("[Using Namespace] %s\n", node->name);
                break;
                
            case AST_STRUCT:
                printf("[Struct] %s%s%s\n",
                       node->namespace_prefix ? node->namespace_prefix : "",
                       node->namespace_prefix ? "::" : "",
                       node->name);
                print_ast(node->fields, level + 1);
                break;

            case AST_CLASS:
                printf("[Class] %s%s%s%s%s\n",
                       node->namespace_prefix ? node->namespace_prefix : "",
                       node->namespace_prefix ? "::" : "",
                       node->name,
                       node->base_class ? " :-: " : "",
                       node->base_class ? node->base_class : "");
                if (node->fields) {
                    print_indent(level + 1);
                    printf("Fields:\n");
                    print_ast(node->fields, level + 2);
                }
                if (node->body) {
                    print_indent(level + 1);
                    printf("Methods:\n");
                    print_ast(node->body, level + 2);
                }
                break;

            case AST_UNION:
                printf("[Union] %s%s%s\n",
                       node->namespace_prefix ? node->namespace_prefix : "",
                       node->namespace_prefix ? "::" : "",
                       node->name);
                print_ast(node->fields, level + 1);
                break;

            case AST_TYPEDEF:
                printf("[Typedef] %s = %s\n", node->name, node->type_name ? node->type_name : "");
                if (node->children) print_ast(node->children, level + 1);
                break;

            case AST_ENUM:
                printf("[Enum] %s\n", node->name ? node->name : "(anon)");
                print_ast(node->fields, level + 1);
                break;

            case AST_ENUM_ITEM:
                printf("[EnumItem] %s = %lld\n", node->name, (long long)node->int_value);
                break;
                
            case AST_STRUCT_FIELD:
                printf("[Field] %s : %s\n", node->name, node->type_name);
                break;
                
            case AST_FUNCTION_DECLARATION:
                printf("[%sFunction] %s%s%s -> %s\n",
                       node->is_inline ? "Inline " : "",
                       node->namespace_prefix ? node->namespace_prefix : "",
                       node->namespace_prefix ? "::" : "",
                       node->name,
                       node->type_name ? node->type_name : "void");
                if (node->params) {
                    print_indent(level + 1);
                    printf("Params:\n");
                    print_ast(node->params, level + 2);
                }
                if (node->body) {
                    print_indent(level + 1);
                    printf("Body:\n");
                    print_ast(node->body->statements, level + 2);
                }
                break;
                
            case AST_PARAM:
                printf("[Param] %s%s : %s\n", node->is_const ? "const " : "var ", node->name, node->type_name ? node->type_name : "auto");
                break;
                
            case AST_VAR_DECLARATION:
                printf("[VarDecl] %s%s : %s\n", node->is_const ? "const " : "var ", node->name, node->type_name ? node->type_name : "auto");
                if (node->init_value) {
                    print_indent(level + 1);
                    printf("Init:\n");
                    print_ast(node->init_value, level + 2);
                }
                break;
                
            case AST_ASSIGNMENT:
                printf("[Assign]\n");
                print_ast(node->left, level + 1);
                print_ast(node->init_value, level + 1);
                break;
                
            case AST_RETURN_STATEMENT:
                printf("[Return]\n");
                if (node->return_value) {
                    print_ast(node->return_value, level + 1);
                }
                break;
                
            case AST_EXPR_STATEMENT:
                printf("[ExprStmt]\n");
                print_ast(node->expr, level + 1);
                break;
                
            case AST_CALL_EXPR:
                printf("[Call] %s()\n", node->callee->name);
                if (node->args) {
                    print_indent(level + 1);
                    printf("Args:\n");
                    print_ast(node->args, level + 2);
                }
                break;
                
            case AST_BLOCK:
                printf("[Block]\n");
                print_ast(node->statements, level + 1);
                break;
                
            case AST_IF:
                printf("[If]\n");
                print_indent(level + 1);
                printf("Cond:\n");
                print_ast(node->expr, level + 2);
                print_indent(level + 1);
                printf("Then:\n");
                print_ast(node->body, level + 2);
                if (node->else_branch) {
                    print_indent(level + 1);
                    printf("Else:\n");
                    print_ast(node->else_branch, level + 2);
                }
                break;
                
            case AST_WHILE:
                printf("[While]\n");
                print_indent(level + 1);
                printf("Cond:\n");
                print_ast(node->expr, level + 2);
                print_indent(level + 1);
                printf("Body:\n");
                print_ast(node->body, level + 2);
                break;
                
            case AST_FOR:
                printf("[For]\n");
                if (node->init_value) {
                    print_indent(level + 1);
                    printf("Init:\n");
                    print_ast(node->init_value, level + 2);
                }
                if (node->expr) {
                    print_indent(level + 1);
                    printf("Cond:\n");
                    print_ast(node->expr, level + 2);
                }
                if (node->update_expr) {
                    print_indent(level + 1);
                    printf("Update:\n");
                    print_ast(node->update_expr, level + 2);
                }
                print_indent(level + 1);
                printf("Body:\n");
                print_ast(node->body, level + 2);
                break;
                
            case AST_DO_WHILE:
                printf("[DoWhile]\n");
                print_indent(level + 1);
                printf("Body:\n");
                print_ast(node->body, level + 2);
                print_indent(level + 1);
                printf("Cond:\n");
                print_ast(node->expr, level + 2);
                break;

            case AST_BREAK:
                printf("[Break]\n");
                break;

            case AST_CONTINUE:
                printf("[Continue]\n");
                break;

            case AST_GOTO:
                printf("[Goto] %s\n", node->name ? node->name : "");
                break;

            case AST_LABEL:
                printf("[Label] %s:\n", node->name ? node->name : "");
                break;

            case AST_SWITCH:
                printf("[Switch]\n");
                print_indent(level + 1);
                printf("Expr:\n");
                print_ast(node->expr, level + 2);
                print_indent(level + 1);
                printf("Cases:\n");
                print_ast(node->body, level + 2);
                break;

            case AST_CASE:
                printf("[Case] %lld:\n", (long long)node->int_value);
                print_ast(node->body, level + 1);
                break;

            case AST_DEFAULT:
                printf("[Default]:\n");
                print_ast(node->body, level + 1);
                break;

            case AST_TERNARY:
                printf("[Ternary ?:]\n");
                print_indent(level + 1);
                printf("Cond:\n");
                print_ast(node->expr, level + 2);
                print_indent(level + 1);
                printf("Then:\n");
                print_ast(node->left, level + 2);
                print_indent(level + 1);
                printf("Else:\n");
                print_ast(node->right, level + 2);
                break;

            case AST_BINARY_EXPR:
                if (node->op_str[0] != '\0') {
                    printf("[BinaryOp] '%s'\n", node->op_str);
                } else {
                    printf("[BinaryOp] '%c'\n", node->op);
                }
                print_ast(node->left, level + 1);
                print_ast(node->right, level + 1);
                break;

            case AST_COMPOUND_ASSIGNMENT:
                printf("[CompoundAssign] '%s'\n", node->op_str);
                print_ast(node->left, level + 1);
                print_ast(node->init_value, level + 1);
                break;

            case AST_INC_DEC:
                printf("[IncDec] '%s' (%s)\n", node->op_str, node->int_value ? "postfix" : "prefix");
                print_ast(node->left, level + 1);
                break;
                
            case AST_INDEX_EXPR:
                printf("[IndexAccess]\n");
                print_indent(level + 1);
                printf("Array:\n");
                print_ast(node->left, level + 2);
                print_indent(level + 1);
                printf("Index:\n");
                print_ast(node->expr, level + 2);
                break;

            case AST_MEMBER_EXPR:
                printf("[MemberAccess] .%s\n", node->name);
                print_ast(node->left, level + 1);
                break;
                
            case AST_UNARY_EXPR:
                if (node->op_str[0] != '\0') {
                    printf("[UnaryOp] '%s'\n", node->op_str);
                } else {
                    printf("[UnaryOp] '%c'\n", node->op);
                }
                print_ast(node->left, level + 1);
                break;
                
            case AST_IDENTIFIER:
                printf("[Id] %s\n", node->name);
                break;
                
            case AST_SCOPED_IDENTIFIER:
                printf("[ScopedId] %s\n", node->name);
                break;
                
            case AST_NUMBER:
                printf("[Number] %lld\n", (long long)node->int_value);
                break;

            case AST_BOOLEAN:
                printf("[Boolean] %s\n", node->int_value ? "true" : "false");
                break;
                
            case AST_STRING:
                printf("[String] \"%s\"\n", node->string_value);
                break;
                
            case AST_NULL:
                printf("[Null] %s\n", node->name ? node->name : "null");
                break;

            case AST_THIS:
                printf("[This]\n");
                break;
                
            case AST_INLINE_ASM:
                printf("[Inline Asm] %s\n", node->string_value ? node->string_value : "");
                break;

            case AST_INLINE_C:
                printf("[Inline C] %s\n", node->string_value ? node->string_value : "");
                break;
                
            default:
                printf("[Node %d]\n", node->type);
                break;
        }
        node = node->next;
    }
}

static char* read_file(const char* filepath) {
    if (strncmp(filepath, "embedded:", 9) == 0) {
        const char* em = get_embedded_file(filepath + 9, NULL);
        if (em) return strdup(em);
    }
    FILE* file = fopen(filepath, "rb");
    if (!file) {
        const char* em = get_embedded_file(filepath, NULL);
        if (em) return strdup(em);
        return NULL;
    }
    
    fseek(file, 0, SEEK_END);
    long length = ftell(file);
    fseek(file, 0, SEEK_SET);
    
    char* buffer = malloc(length + 1);
    if (!buffer) {
        fclose(file);
        return NULL;
    }
    
    fread(buffer, 1, length, file);
    buffer[length] = '\0';
    fclose(file);
    return buffer;
}

static char* load_and_preprocess_file(const char* filepath) {
    preprocessor_reset_unit();
    char* raw = read_file(filepath);
    if (!raw) return NULL;
    char* sc = preprocess_source(raw, filepath);
    free(raw);
    return sc;
}

static char* preprocessed_sources[64] = {0};

static void cleanup_preprocessed_sources(void) {
    for (int i = 0; i < 64; i++) {
        if (preprocessed_sources[i]) {
            free(preprocessed_sources[i]);
            preprocessed_sources[i] = NULL;
        }
    }
}

static char* get_preprocessed_source(int idx, const char* filepath) {
    if (idx >= 0 && idx < 64 && preprocessed_sources[idx] != NULL) {
        return preprocessed_sources[idx];
    }
    char* sc = load_and_preprocess_file(filepath);
    if (idx >= 0 && idx < 64) {
        preprocessed_sources[idx] = sc;
    }
    return sc;
}

typedef struct {
    char name[128];
    int is_void;
} TestFuncInfo;

static int collect_test_functions(ASTNode* root, TestFuncInfo* out_funcs, int max_funcs) {
    int count = 0;
    if (!root) return 0;
    ASTNode* curr = (root->type == AST_PROGRAM) ? root->children : root;
    while (curr) {
        if (curr->type == AST_FUNCTION_DECLARATION && curr->name) {
            if (strncmp(curr->name, "test_", 5) == 0 || strncmp(curr->name, "test", 4) == 0) {
                if (count < max_funcs) {
                    strncpy(out_funcs[count].name, curr->name, 127);
                    out_funcs[count].name[127] = '\0';
                    out_funcs[count].is_void = (curr->type_name && strcmp(curr->type_name, "void") == 0);
                    count++;
                }
            }
        }
        curr = curr->next;
    }
    return count;
}

static void rename_user_main(ASTNode* root) {
    if (!root) return;
    ASTNode* curr = (root->type == AST_PROGRAM) ? root->children : root;
    while (curr) {
        if (curr->type == AST_FUNCTION_DECLARATION && curr->name && strcmp(curr->name, "main") == 0) {
            curr->name = c_strdup("__user_main");
        }
        curr = curr->next;
    }
}

static void discover_test_files(char out_files[64][512], int* out_count) {
    FILE* f = fopen("test.suki", "rb");
    if (f) {
        fclose(f);
        if (*out_count < 64) {
            strncpy(out_files[(*out_count)++], "test.suki", 511);
        }
    }
#ifdef _WIN32
    struct _finddata_t c_file;
    intptr_t hFile = _findfirst("*_test.suki", &c_file);
    if (hFile != -1L) {
        do {
            int already = 0;
            for (int i = 0; i < *out_count; i++) {
                if (strcmp(out_files[i], c_file.name) == 0) { already = 1; break; }
            }
            if (!already && *out_count < 64) {
                strncpy(out_files[(*out_count)++], c_file.name, 511);
            }
        } while (_findnext(hFile, &c_file) == 0);
        _findclose(hFile);
    }
    hFile = _findfirst("test_*.suki", &c_file);
    if (hFile != -1L) {
        do {
            int already = 0;
            for (int i = 0; i < *out_count; i++) {
                if (strcmp(out_files[i], c_file.name) == 0) { already = 1; break; }
            }
            if (!already && *out_count < 64) {
                strncpy(out_files[(*out_count)++], c_file.name, 511);
            }
        } while (_findnext(hFile, &c_file) == 0);
        _findclose(hFile);
    }
#else
    DIR* dir = opendir(".");
    if (dir) {
        struct dirent* entry;
        while ((entry = readdir(dir)) != NULL) {
            size_t len = strlen(entry->d_name);
            if (len > 5 && strcmp(entry->d_name + len - 5, ".suki") == 0) {
                if (strncmp(entry->d_name, "test", 4) == 0 ||
                    (len > 10 && strcmp(entry->d_name + len - 10, "_test.suki") == 0)) {
                    int already = 0;
                    for (int i = 0; i < *out_count; i++) {
                        if (strcmp(out_files[i], entry->d_name) == 0) { already = 1; break; }
                    }
                    if (!already && *out_count < 64) {
                        strncpy(out_files[(*out_count)++], entry->d_name, 511);
                    }
                }
            }
        }
        closedir(dir);
    }
#endif
}

#ifdef _WIN32
#define ITSUKI_VERSION "6.0.0 (Native x86_64/x86 Win32)"
#else
#define ITSUKI_VERSION "6.0.0 (Native Linux x86_64/x86)"
#endif

static void print_banner(void) {
    const ArchConfig* arch = arch_get_current();
    printf("  %s Programming Language - Compiler v%s [%s %d-bit -> LLVM %s]\n",
           itsuki_name(), ITSUKI_VERSION, arch->host_arch, arch->os_bits,
           generator_get_target_bits() == 64 ? "x86_64" : "x86_32");
}

static void print_help(const char* prog_name) {
    print_banner();
    printf("\nUso: %s [comando] <archivo.suki|huki...> [opciones]\n\n", prog_name);
    printf("Comandos de Compilacion:\n");
    printf("  run   <archivos...>         Compila, enlaza con runtime nativo (LLVM) y ejecuta directamente\n");
    printf("  test  [archivos...]         Ejecuta el runner de pruebas integrado (busca funciones test_*)\n");
    printf("  build <archivos...> [-o exe] Compila multiples archivos .suki/.huki y genera un ejecutable nativo (LLVM)\n");
    printf("  asm   <archivos...> [-o asm] Genera el codigo fuente ensamblador x86/x86_64\n");
    printf("  cpp   <archivos...>         Ejecuta el preprocesador de C y muestra el codigo resultante\n\n");
    printf("Comandos de Gestor de Paquetes (Librerias Git/GitHub):\n");
    printf("  install   <url-git|usuario/repo>  Instala una libreria desde GitHub en el sistema (~/.itsuki/packages)\n");
    printf("  uninstall <nombre-libreria>       Desinstala una libreria instalada en el sistema\n");
    printf("  list                              Lista todas las librerias instaladas en el sistema\n\n");
    printf("Comandos de Diagnostico y Arquitectura:\n");
    printf("  clean                       Limpia archivos temporales y artefactos intermedios\n");
    printf("  doctor, info                Analiza y muestra la arquitectura de la PC, LLVM y compatibilidad\n");
    printf("  fmt   [archivos...] [--check] Formatea automaticamente el codigo (.suki / .huki)\n\n");
    printf("Opciones:\n");
    printf("  -E                          Ejecuta solo el preprocesador (equivalente al comando 'cpp')\n");
    printf("  -S                          Genera el codigo en ensamblador (.s) sin enlazar\n");
    printf("  -D<macro>[=valor]           Define una macro para el preprocesador\n");
    printf("  -m64                        Activa generacion de codigo nativo de 64 bits (x86_64 ABI)\n");
    printf("  -m32                        Activa generacion de codigo de 32 bits (x86 cdecl)\n");
    printf("  -l<lib>                     Enlaza bibliotecas de C/Windows (ej: -lws2_32, -lwinmm, -lm)\n");
    printf("  -L<dir>                     Agrega directorio de busqueda de bibliotecas\n");
    printf("  -I<dir>                     Agrega directorio de busqueda de cabeceras\n");
    printf("  -O0, -O1, -O2, -O3, -Os     Nivel de optimizacion\n");
    printf("  -o <salida>                 Nombre del archivo de salida\n");
    printf("  --backend=llvm, --llvm      Backend nativo LLVM / Clang (motor exclusivo)\n");
    printf("  --emit-llvm                 Genera codigo intermedio LLVM IR (.ll)\n");
    printf("  --emit-ir                   Genera codigo intermedio lineal SSA-like (.ir)\n");
    printf("  --profile-generate[=prof]   Instrumenta el binario para recopilar perfil de ejecucion (PGO)\n");
    printf("  --profile-use[=prof]        Optimiza guiado por perfil real de ejecucion (PGO)\n");
    printf("  -g, --debug                 Genera metadatos de depuracion DWARF nativa (GDB/LLDB)\n");
    printf("  --arch                      Muestra el diagnostico de arquitectura de la maquina y LLVM\n");
    printf("  -v, --version               Muestra la version del compilador\n");
    printf("  -h, --help                  Muestra esta ayuda\n\n");
}

static int emit_llvm_ir(const char* asm_path, const char* out_ll_path, const char* source_filename, int target_bits) {
    FILE* in = fopen(asm_path, "r");
    if (!in) return 0;
    FILE* out = fopen(out_ll_path, "w");
    if (!out) {
        fclose(in);
        return 0;
    }

    fprintf(out, "; ModuleID = \"%s\"\n", source_filename ? source_filename : "itsuki_module");
    fprintf(out, "source_filename = \"%s\"\n", source_filename ? source_filename : "itsuki_module");
#ifdef _WIN32
    if (target_bits == 64) {
        fprintf(out, "target datalayout = \"e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:128-n8:16:32:64-S128\"\n");
        fprintf(out, "target triple = \"x86_64-w64-windows-gnu\"\n\n");
    } else {
        fprintf(out, "target datalayout = \"e-m:x-p:32:32-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:32-n8:16:32-a:0:32-S32\"\n");
        fprintf(out, "target triple = \"i686-w64-windows-gnu\"\n\n");
    }
#else
    if (target_bits == 64) {
        fprintf(out, "target datalayout = \"e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:128-n8:16:32:64-S128\"\n");
        fprintf(out, "target triple = \"x86_64-pc-linux-gnu\"\n\n");
    } else {
        fprintf(out, "target datalayout = \"e-m:e-p:32:32-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:32-n8:16:32-a:0:32-S32\"\n");
        fprintf(out, "target triple = \"i686-pc-linux-gnu\"\n\n");
    }
#endif

    char line[4096];
    while (fgets(line, sizeof(line), in)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n')) {
            line[--len] = '\0';
        }
        char escaped[8192];
        size_t epos = 0;
        for (size_t k = 0; k < len && epos < sizeof(escaped) - 8; k++) {
            if (line[k] == '\\') {
                escaped[epos++] = '\\';
                escaped[epos++] = '5';
                escaped[epos++] = 'C';
            } else if (line[k] == '"') {
                escaped[epos++] = '\\';
                escaped[epos++] = '2';
                escaped[epos++] = '2';
            } else {
                escaped[epos++] = line[k];
            }
        }
        escaped[epos] = '\0';
        fprintf(out, "module asm \"%s\"\n", escaped);
    }

    fclose(in);
    fclose(out);
    return 1;
}

static void resolve_cached_runtime_obj(char* runtime_path, size_t max_len, const char* compiler_bin, int target_bits, int use_llvm) {
    if (!runtime_path || runtime_path[0] == '\0') return;

    const char* dot = strrchr(runtime_path, '.');
    if (!dot || (strcmp(dot, ".c") != 0 && strcmp(dot, ".s") != 0)) {
        return;
    }

    char obj_path[512];
    snprintf(obj_path, sizeof(obj_path), "%s", runtime_path);
    char* obj_dot = strrchr(obj_path, '.');
    if (obj_dot) {
        if (target_bits == 32) {
            strcpy(obj_dot, "32_llvm.o");
        } else {
            strcpy(obj_dot, "64_llvm.o");
        }
    } else {
        strncat(obj_path, target_bits == 32 ? "32_llvm.o" : "64_llvm.o", sizeof(obj_path) - strlen(obj_path) - 1);
    }

    struct stat st_src, st_obj;
    int src_stat = stat(runtime_path, &st_src);
    int obj_stat = stat(obj_path, &st_obj);

    int need_compile = 0;
    if (obj_stat != 0) {
        need_compile = 1;
    } else if (src_stat == 0 && st_src.st_mtime > st_obj.st_mtime) {
        need_compile = 1;
    }

    if (need_compile) {
        char cmd[1024];
        char comp_str[520];
        if (strchr(compiler_bin, ' ') != NULL && compiler_bin[0] != '"') {
            snprintf(comp_str, sizeof(comp_str), "\"%s\"", compiler_bin);
        } else {
            snprintf(comp_str, sizeof(comp_str), "%s", compiler_bin);
        }

#ifdef _WIN32
        const char* sysroot_flag = "";
        if (target_bits == 64) {
            if (access("C:/mingw64", 0) == 0) sysroot_flag = " --sysroot=C:/mingw64";
            else if (access("C:/msys64/mingw64", 0) == 0) sysroot_flag = " --sysroot=C:/msys64/mingw64";
            snprintf(cmd, sizeof(cmd), "%s --target=x86_64-w64-windows-gnu%s -m64 -O2 -ffunction-sections -fdata-sections -c \"%s\" -o \"%s\" 2>nul",
                     comp_str, sysroot_flag, runtime_path, obj_path);
        } else {
            if (access("C:/MinGW", 0) == 0) sysroot_flag = " --sysroot=C:/MinGW";
            else if (access("C:/mingw32", 0) == 0) sysroot_flag = " --sysroot=C:/mingw32";
            else if (access("C:/msys64/mingw32", 0) == 0) sysroot_flag = " --sysroot=C:/msys64/mingw32";
            snprintf(cmd, sizeof(cmd), "%s --target=i686-w64-windows-gnu%s -m32 -msse2 -O2 -ffunction-sections -fdata-sections -c \"%s\" -o \"%s\" 2>nul",
                     comp_str, sysroot_flag, runtime_path, obj_path);
        }
#else
        if (target_bits == 64) {
            snprintf(cmd, sizeof(cmd), "%s -m64 -O2 -ffunction-sections -fdata-sections -c \"%s\" -o \"%s\" 2>/dev/null",
                     comp_str, runtime_path, obj_path);
        } else {
            snprintf(cmd, sizeof(cmd), "%s -m32 -msse2 -O2 -ffunction-sections -fdata-sections -c \"%s\" -o \"%s\" 2>/dev/null",
                     comp_str, runtime_path, obj_path);
        }
#endif
        int ret = system(cmd);
        if (ret == 0 && stat(obj_path, &st_obj) == 0) {
            strncpy(runtime_path, obj_path, max_len - 1);
            runtime_path[max_len - 1] = '\0';
        }
    } else {
        strncpy(runtime_path, obj_path, max_len - 1);
        runtime_path[max_len - 1] = '\0';
    }
}

static void get_runtime_path(char* out_path, size_t max_len, int use_llvm) {
    (void)use_llvm;
    const char* rt_name = "runtime64.c";
    char direct[64];
    snprintf(direct, sizeof(direct), "lib/%s", rt_name);
    FILE* f = fopen(direct, "rb");
    if (f) {
        fclose(f);
        strncpy(out_path, direct, max_len - 1);
        out_path[max_len - 1] = '\0';
        return;
    }
#ifdef _WIN32
    snprintf(direct, sizeof(direct), "lib\\%s", rt_name);
    f = fopen(direct, "rb");
    if (f) {
        fclose(f);
        strncpy(out_path, direct, max_len - 1);
        out_path[max_len - 1] = '\0';
        return;
    }

    char exe_dir[512] = {0};
    if (GetModuleFileNameA(NULL, exe_dir, sizeof(exe_dir)) > 0) {
        char* last_slash = strrchr(exe_dir, '\\');
        if (!last_slash) last_slash = strrchr(exe_dir, '/');
        if (last_slash) {
            *last_slash = '\0';
            snprintf(out_path, max_len, "%.490s\\lib\\%s", exe_dir, rt_name);
            f = fopen(out_path, "rb");
            if (f) {
                fclose(f);
                return;
            }
            snprintf(out_path, max_len, "%.490s\\..\\lib\\%s", exe_dir, rt_name);
            f = fopen(out_path, "rb");
            if (f) {
                fclose(f);
                return;
            }
        }
    }
    snprintf(out_path, max_len, "lib\\%s", rt_name);
    out_path[max_len - 1] = '\0';
#else
    char exe_dir[512] = {0};
    ssize_t len = readlink("/proc/self/exe", exe_dir, sizeof(exe_dir) - 1);
    if (len > 0) {
        exe_dir[len] = '\0';
        char* last_slash = strrchr(exe_dir, '/');
        if (last_slash) {
            *last_slash = '\0';
            snprintf(out_path, max_len, "%.490s/lib/%s", exe_dir, rt_name);
            f = fopen(out_path, "rb");
            if (f) {
                fclose(f);
                return;
            }
            snprintf(out_path, max_len, "%.490s/../lib/%s", exe_dir, rt_name);
            f = fopen(out_path, "rb");
            if (f) {
                fclose(f);
                return;
            }
        }
    }
    snprintf(out_path, max_len, "lib/%s", rt_name);
    out_path[max_len - 1] = '\0';
#endif
    // Si no se encuentra en disco, extraer el runtime embebido en el propio binario
    if (extract_embedded_runtime(out_path, max_len)) {
        return;
    }
}

static void get_base_name(const char* filepath, char* out_base, size_t max_len) {
    if (strncmp(filepath, "embedded:", 9) == 0) filepath += 9;
    const char* slash = strrchr(filepath, '/');
    const char* bslash = strrchr(filepath, '\\');
    const char* name = filepath;
    if (slash && slash >= name) name = slash + 1;
    if (bslash && bslash >= name) name = bslash + 1;
    
    strncpy(out_base, name, max_len - 1);
    out_base[max_len - 1] = '\0';
    
    char* dot = strrchr(out_base, '.');
    if (dot) *dot = '\0';
}

static int resolve_source_file(const char* raw, char* resolved, size_t max_len) {
    if (raw == NULL) return 0;
    if (strncmp(raw, "embedded:", 9) == 0) {
        strncpy(resolved, raw, max_len - 1);
        resolved[max_len - 1] = '\0';
        return 1;
    }
    FILE* f = fopen(raw, "rb");
    if (f) {
        fclose(f);
        strncpy(resolved, raw, max_len - 1);
        resolved[max_len - 1] = '\0';
        return 1;
    }
    snprintf(resolved, max_len, "%s.suki", raw);
    f = fopen(resolved, "rb");
    if (f) { fclose(f); return 1; }
    snprintf(resolved, max_len, "%s.huki", raw);
    f = fopen(resolved, "rb");
    if (f) { fclose(f); return 1; }
    snprintf(resolved, max_len, "%s.su", raw);
    f = fopen(resolved, "rb");
    if (f) { fclose(f); return 1; }
    snprintf(resolved, max_len, "%s.hu", raw);
    f = fopen(resolved, "rb");
    if (f) { fclose(f); return 1; }
    snprintf(resolved, max_len, "%s.it", raw);
    f = fopen(resolved, "rb");
    if (f) { fclose(f); return 1; }

    // Fallback a archivos embebidos
    if (has_embedded_file(raw)) {
        snprintf(resolved, max_len, "embedded:%.490s", raw);
        return 1;
    }
    char with_ext[512];
    snprintf(with_ext, sizeof(with_ext), "%.490s.suki", raw);
    if (has_embedded_file(with_ext)) {
        snprintf(resolved, max_len, "embedded:%.490s", with_ext);
        return 1;
    }
    snprintf(with_ext, sizeof(with_ext), "%.490s.huki", raw);
    if (has_embedded_file(with_ext)) {
        snprintf(resolved, max_len, "embedded:%.490s", with_ext);
        return 1;
    }
    snprintf(with_ext, sizeof(with_ext), "%.490s.su", raw);
    if (has_embedded_file(with_ext)) {
        snprintf(resolved, max_len, "embedded:%.490s", with_ext);
        return 1;
    }
    snprintf(with_ext, sizeof(with_ext), "%.490s.hu", raw);
    if (has_embedded_file(with_ext)) {
        snprintf(resolved, max_len, "embedded:%.490s", with_ext);
        return 1;
    }

    // Fallback a paquetes instalados en el sistema (~/.itsuki/packages/)
    if (pkg_resolve_include(raw, 1, resolved, max_len)) {
        return 1;
    }

    return 0;
}

int main(int argc, char* argv[]) {
    compiler_arena_init();
    atexit(compiler_arena_free);
    atexit(cleanup_preprocessed_sources);
    diag_init();
    arch_init();

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_help(argv[0]);
            return 0;
        }
        if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) {
            const ArchConfig* arch = arch_get_current();
            printf("%s Compiler v%s [Host: %s %d-bit, Backend: LLVM/Clang (%s)]\n",
                   itsuki_name(),
                   ITSUKI_VERSION, arch->host_arch, arch->os_bits,
                   arch->llvm_available ? arch->clang_path : "no detectado");
            return 0;
        }
        if (strcmp(argv[i], "--arch") == 0) {
            arch_print_diagnostics();
            return 0;
        }
    }

    if (argc < 2) {
        printf("itsuki: fatal error: no input files\ncompilation terminated.\n");
        return 1;
    }

    // Comandos de Diagnostico y Arquitectura
    if (strcmp(argv[1], "fmt") == 0 || strcmp(argv[1], "format") == 0) {
        return run_formatter(argc, argv);
    }

    if (strcmp(argv[1], "clean") == 0) {
        printf("%s %s Clean %s Limpiando archivos temporales y artefactos de compilacion...\n", diag_bracket_l(), itsuki_name(), diag_bracket_r());
#ifdef _WIN32
        system("del /q /f *.tmp.s *.tmp.exe *.tmp.out *.tmp.c *.tmp.*.s 2>nul");
        system("del /q /f *~ *.o 2>nul");
        system("del /q /f .itsuki_cache\\* 2>nul & rmdir /q /s .itsuki_cache 2>nul");
#else
        system("rm -f *.tmp.s *.tmp.exe *.tmp.out *.tmp.c *.tmp.*.s *~ *.o 2>/dev/null");
        system("rm -rf .itsuki_cache 2>/dev/null");
#endif
        printf("%s %s Clean %s Limpieza completada exitosamente.\n", diag_bracket_l(), itsuki_name(), diag_bracket_r());
        return 0;
    }

    if (strcmp(argv[1], "doctor") == 0 || strcmp(argv[1], "info") == 0) {
        arch_print_diagnostics();
        return 0;
    }

    // Comandos de Gestor de Paquetes
    if (strcmp(argv[1], "install") == 0) {
        return pkg_install(argc > 2 ? argv[2] : NULL);
    }
    if (strcmp(argv[1], "uninstall") == 0 || strcmp(argv[1], "remove") == 0) {
        return pkg_uninstall(argc > 2 ? argv[2] : NULL);
    }
    if (strcmp(argv[1], "list") == 0) {
        return pkg_list();
    }

    const char* command = "run";
    int file_arg_idx = 1;

    if (strcmp(argv[1], "run") == 0 || strcmp(argv[1], "build") == 0 ||
        strcmp(argv[1], "asm") == 0 || strcmp(argv[1], "ast") == 0 ||
        strcmp(argv[1], "cpp") == 0 || strcmp(argv[1], "-E") == 0 ||
        strcmp(argv[1], "test") == 0) {
        command = argv[1];
        file_arg_idx = 2;
    }

    const char* custom_output = NULL;
    char source_files[64][512];
    int source_file_count = 0;
    char extra_c_files[64][512];
    int extra_c_file_count = 0;
    char linker_flags[64][256];
    int linker_flag_count = 0;
    int opt_level = 2;
    char opt_flag[32] = "-O2";
    int use_llvm_backend = 1;
    int emit_llvm = 0;
    int emit_ir = 0;
    int emit_debug_info = 0;
    int use_inc_cache = 0;
    int use_lto = 0;
    int use_pgo_gen = 0;
    int use_pgo_use = 0;
    int use_fast_math = 0;

    arch_init();
    pgo_init();
    int default_target_bits = arch_get_target_bits();
    arch_set_target_bits(default_target_bits);
    generator_set_target_bits(default_target_bits);

    for (int i = file_arg_idx; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            custom_output = argv[i + 1];
            i++;
        } else if (strcmp(argv[i], "--backend=llvm") == 0 || strcmp(argv[i], "--llvm") == 0) {
            use_llvm_backend = 1;
        } else if (strcmp(argv[i], "--backend=gcc") == 0 || strcmp(argv[i], "--gcc") == 0) {
            printf("%s %s Error %s El backend legacy GCC ha sido eliminado en Itsuki v6.0. El unico motor de compilacion soportado es LLVM / Clang.\n",
                   diag_bracket_l(), itsuki_name(), diag_bracket_r());
            return 1;
        } else if (strcmp(argv[i], "--emit-llvm") == 0) {
            emit_llvm = 1;
        } else if (strcmp(argv[i], "--emit-ir") == 0) {
            emit_ir = 1;
        } else if (strcmp(argv[i], "-g") == 0 || strcmp(argv[i], "--debug") == 0) {
            emit_debug_info = 1;
            generator_set_debug_info(1);
        } else if (strcmp(argv[i], "--cache") == 0) {
            use_inc_cache = 1;
        } else if (strcmp(argv[i], "--no-cache") == 0) {
            use_inc_cache = 0;
        } else if (strcmp(argv[i], "--lto") == 0 || strcmp(argv[i], "-flto") == 0) {
            use_lto = 1;
        } else if (strcmp(argv[i], "--profile-generate") == 0 ||
                   strncmp(argv[i], "--profile-generate=", 19) == 0 ||
                   strcmp(argv[i], "--pgo-gen") == 0 ||
                   strncmp(argv[i], "--pgo-gen=", 10) == 0 ||
                   strcmp(argv[i], "-fprofile-generate") == 0 ||
                   strncmp(argv[i], "-fprofile-generate=", 19) == 0) {
            use_pgo_gen = 1;
            const char* eq = strchr(argv[i], '=');
            const char* path = eq ? (eq + 1) : "itsuki.prof";
            pgo_set_generate(1, path);
        } else if (strcmp(argv[i], "--profile-use") == 0 ||
                   strncmp(argv[i], "--profile-use=", 14) == 0 ||
                   strcmp(argv[i], "--pgo-use") == 0 ||
                   strncmp(argv[i], "--pgo-use=", 10) == 0 ||
                   strcmp(argv[i], "-fprofile-use") == 0 ||
                   strncmp(argv[i], "-fprofile-use=", 14) == 0) {
            use_pgo_use = 1;
            const char* eq = strchr(argv[i], '=');
            const char* path = eq ? (eq + 1) : "itsuki.prof";
            pgo_set_use(1, path);
        } else if (strcmp(argv[i], "--fast-math") == 0 || strcmp(argv[i], "-ffast-math") == 0) {
            use_fast_math = 1;
        } else if (strcmp(argv[i], "-E") == 0) {
            command = "cpp";
        } else if (strcmp(argv[i], "-S") == 0) {
            command = "asm";
        } else if (strncmp(argv[i], "-O", 2) == 0) {
            strncpy(opt_flag, argv[i], 31);
            opt_flag[31] = '\0';
            if (strcmp(argv[i], "-O0") == 0) opt_level = 0;
            else if (strcmp(argv[i], "-O1") == 0) opt_level = 1;
            else if (strcmp(argv[i], "-O2") == 0) opt_level = 2;
            else if (strcmp(argv[i], "-O3") == 0) opt_level = 3;
            else if (strcmp(argv[i], "-Os") == 0) opt_level = 2;
            else if (strcmp(argv[i], "-Ofast") == 0) opt_level = 3;
            else opt_level = 2;
        } else if (strncmp(argv[i], "-D", 2) == 0) {
            const char* def_str = argv[i] + 2;
            if (*def_str == '\0' && i + 1 < argc) {
                def_str = argv[++i];
            }
            char d_name[128];
            char d_val[256] = "1";
            const char* eq = strchr(def_str, '=');
            if (eq) {
                size_t nlen = eq - def_str;
                if (nlen >= 127) nlen = 127;
                strncpy(d_name, def_str, nlen);
                d_name[nlen] = '\0';
                strncpy(d_val, eq + 1, 255);
                d_val[255] = '\0';
            } else {
                strncpy(d_name, def_str, 127);
                d_name[127] = '\0';
            }
            preprocessor_define(d_name, d_val);
        } else if (strcmp(argv[i], "-m32") == 0) {
            arch_set_target_bits(32);
            generator_set_target_bits(32);
        } else if (strcmp(argv[i], "-m64") == 0) {
            arch_set_target_bits(64);
            generator_set_target_bits(64);
        } else if (strncmp(argv[i], "-l", 2) == 0 || strncmp(argv[i], "-L", 2) == 0 || strncmp(argv[i], "-I", 2) == 0) {
            if (linker_flag_count < 64) {
                strncpy(linker_flags[linker_flag_count], argv[i], 255);
                linker_flags[linker_flag_count][255] = '\0';
                linker_flag_count++;
            }
        } else if (argv[i][0] != '-') {
            char res_path[512];
            if (resolve_source_file(argv[i], res_path, sizeof(res_path))) {
                const char* dot = strrchr(res_path, '.');
                if (dot != NULL && (strcmp(dot, ".c") == 0 || strcmp(dot, ".cpp") == 0 ||
                                   strcmp(dot, ".cc") == 0 || strcmp(dot, ".o") == 0 ||
                                   strcmp(dot, ".a") == 0 || strcmp(dot, ".obj") == 0 ||
                                   strcmp(dot, ".lib") == 0)) {
                    int exists = 0;
                    for (int j = 0; j < extra_c_file_count; j++) {
                        if (strcmp(extra_c_files[j], res_path) == 0) {
                            exists = 1;
                            break;
                        }
                    }
                    if (!exists && extra_c_file_count < 64) {
                        snprintf(extra_c_files[extra_c_file_count], sizeof(extra_c_files[extra_c_file_count]), "%s", res_path);
                        extra_c_files[extra_c_file_count][511] = '\0';
                        extra_c_file_count++;
                    }
                } else {
                    int exists = 0;
                    for (int j = 0; j < source_file_count; j++) {
                        if (strcmp(source_files[j], res_path) == 0) {
                            exists = 1;
                            break;
                        }
                    }
                    if (!exists && source_file_count < 64) {
                        snprintf(source_files[source_file_count], sizeof(source_files[source_file_count]), "%s", res_path);
                        source_files[source_file_count][511] = '\0';
                        source_file_count++;
                    }
                }
            } else {
                printf("%s %s Error %s No se pudo encontrar el archivo '%s'\n", diag_bracket_l(), itsuki_name(), diag_bracket_r(), argv[i]);
                return 1;
            }
        }
    }

    if (use_pgo_use) {
        int loaded = pgo_load_profile(pgo_get_profile_path());
        if (loaded > 0) {
            printf("%s %s PGO %s Perfil de ejecucion '%s' cargado: %d funciones analizadas (%d hot, %d cold)\n",
                   diag_bracket_l(), itsuki_name(), diag_bracket_r(),
                   pgo_get_profile_path(), loaded, pgo_get_hot_func_count(), pgo_get_cold_func_count());
        } else {
            printf("%s %s PGO %s Advertencia: No se pudo abrir o procesar el archivo de perfil '%s'\n",
                   diag_bracket_l(), itsuki_name(), diag_bracket_r(), pgo_get_profile_path());
        }
    }

    const ArchConfig* arch = arch_get_current();
    if (!arch->llvm_available) {
        printf("%s %s Error %s LLVM / Clang no esta disponible en el sistema. Itsuki requiere LLVM / Clang como unico motor de compilacion.\n", diag_bracket_l(), itsuki_name(), diag_bracket_r());
#ifdef _WIN32
        printf("               Por favor instala LLVM ejecutando en PowerShell: winget install LLVM.LLVM\n");
#else
        printf("               Por favor instala LLVM/Clang (ej: sudo apt install clang lld)\n");
#endif
        return 1;
    }

    if (strcmp(command, "test") == 0 && source_file_count == 0) {
        discover_test_files(source_files, &source_file_count);
    }

    if (source_file_count == 0) {
        if (strcmp(command, "test") == 0) {
            printf("%s %s Test Error %s No se encontraron archivos de prueba (*_test.suki, test_*.suki, test.suki).\n", diag_bracket_l(), itsuki_name(), diag_bracket_r());
        } else {
            printf("itsuki: fatal error: no input files\ncompilation terminated.\n");
        }
        return 1;
    }

    // Escanear recursivamente archivos fuente companeros (.suki) descubiertos a traves de .huki incluidos
    diag_suppress_warnings(1);
    int scanned_idx = 0;
    while (scanned_idx < source_file_count) {
        clear_discovered_sources();
        char* sc = get_preprocessed_source(scanned_idx, source_files[scanned_idx]);
        if (sc != NULL) {
            // Solo parsear si el codigo fuente podria contener la palabra clave 'import'
            if (strstr(sc, "import") != NULL) {
                parser_reset();
                Lexer* l = init_lexer(sc);
                Parser* p = init_parser(l);
                parser_set_context(p, source_files[scanned_idx], sc);
                ASTNode* a = parser_parse(p);
                (void)a;
            }
            
            int disc_count = get_discovered_source_count();
            for (int d = 0; d < disc_count; d++) {
                const char* disc = get_discovered_source(d);
                const char* dot = strrchr(disc, '.');
                if (dot != NULL && (strcmp(dot, ".c") == 0 || strcmp(dot, ".cpp") == 0 ||
                                    strcmp(dot, ".cc") == 0 || strcmp(dot, ".o") == 0 ||
                                    strcmp(dot, ".a") == 0 || strcmp(dot, ".obj") == 0 ||
                                    strcmp(dot, ".lib") == 0)) {
                    int already = 0;
                    for (int k = 0; k < extra_c_file_count; k++) {
                        if (strcmp(extra_c_files[k], disc) == 0) {
                            already = 1;
                            break;
                        }
                    }
                    if (!already && extra_c_file_count < 64) {
                        strncpy(extra_c_files[extra_c_file_count], disc, 511);
                        extra_c_files[extra_c_file_count][511] = '\0';
                        extra_c_file_count++;
                    }
                } else {
                    int already = 0;
                    for (int k = 0; k < source_file_count; k++) {
                        if (strcmp(source_files[k], disc) == 0) {
                            already = 1;
                            break;
                        }
                    }
                    if (!already && source_file_count < 64) {
                        strncpy(source_files[source_file_count], disc, 511);
                        source_files[source_file_count][511] = '\0';
                        source_file_count++;
                    }
                }
            }
        }
        scanned_idx++;
    }
    diag_suppress_warnings(0);

    if (strcmp(command, "cpp") == 0 || strcmp(command, "-E") == 0) {
        for (int i = 0; i < source_file_count; i++) {
            char* sc = get_preprocessed_source(i, source_files[i]);
            if (!sc) {
                printf("%s %s Error %s No se pudo leer '%s'\n", diag_bracket_l(), itsuki_name(), diag_bracket_r(), source_files[i]);
                return 1;
            }
            if (custom_output && source_file_count == 1) {
                FILE* out = fopen(custom_output, "w");
                if (out) {
                    fputs(sc, out);
                    fclose(out);
                }
            } else {
                fputs(sc, stdout);
            }
        }
        return 0;
    }

    if (strcmp(command, "ast") == 0) {
        for (int i = 0; i < source_file_count; i++) {
            char* sc = get_preprocessed_source(i, source_files[i]);
            parser_reset();
            Lexer* l = init_lexer(sc);
            Parser* p = init_parser(l);
            parser_set_context(p, source_files[i], sc);
            ASTNode* a = parser_parse(p);
            if (!a || parser_get_error_count(p) > 0) {
                return 1;
            }
            if (!semantics_check(a, source_files[i], sc)) {
                return 1;
            }
            if (opt_level >= 1) {
                a = optimize_ast(a);
            }
            if (emit_ir) {
                IRModule* ir_mod = ir_build_from_ast(a, generator_get_target_bits());
                if (ir_mod) {
                    if (opt_level > 0) ir_optimize(ir_mod);
                    char ir_path[512];
                    char fbase[256];
                    get_base_name(source_files[i], fbase, sizeof(fbase));
                    snprintf(ir_path, sizeof(ir_path), "%s.ir", fbase);
                    FILE* f_ir = fopen(ir_path, "w");
                    if (f_ir) {
                        ir_dump(ir_mod, f_ir);
                        fclose(f_ir);
                        printf("%s %s %s Codigo intermedio IR generado: %s\n", diag_bracket_l(), itsuki_name(), diag_bracket_r(), ir_path);
                    }
                    ir_module_free(ir_mod);
                }
            }
            printf("--- AST (%s) ---\n", source_files[i]);
            print_ast(a, 0);
        }
        return 0;
    }

    if (strcmp(command, "asm") == 0 || emit_llvm) {
        for (int i = 0; i < source_file_count; i++) {
            char base[256];
            get_base_name(source_files[i], base, sizeof(base));
            char out_target[512];
            char tmp_asm[512];
            if (emit_llvm) {
                if (custom_output && source_file_count == 1) {
                    snprintf(out_target, sizeof(out_target), "%s", custom_output);
                } else {
                    snprintf(out_target, sizeof(out_target), "%s.ll", base);
                }
                snprintf(tmp_asm, sizeof(tmp_asm), "%s.tmp_emit.s", base);
            } else {
                if (custom_output && source_file_count == 1) {
                    snprintf(out_target, sizeof(out_target), "%s", custom_output);
                } else {
                    snprintf(out_target, sizeof(out_target), "%s.s", base);
                }
            }
            char* sc = get_preprocessed_source(i, source_files[i]);
            parser_reset();
            Lexer* l = init_lexer(sc);
            Parser* p = init_parser(l);
            parser_set_context(p, source_files[i], sc);
            ASTNode* a = parser_parse(p);
            if (!a || parser_get_error_count(p) > 0) {
                return 1;
            }
            if (!semantics_check(a, source_files[i], sc)) {
                return 1;
            }
            if (opt_level >= 1) {
                a = optimize_ast(a);
            }
            if (emit_ir) {
                IRModule* ir_mod = ir_build_from_ast(a, generator_get_target_bits());
                if (ir_mod) {
                    if (opt_level > 0) ir_optimize(ir_mod);
                    char ir_path[512];
                    snprintf(ir_path, sizeof(ir_path), "%s.ir", base);
                    FILE* f_ir = fopen(ir_path, "w");
                    if (f_ir) {
                        ir_dump(ir_mod, f_ir);
                        fclose(f_ir);
                        printf("%s %s %s Codigo intermedio IR generado: %s\n", diag_bracket_l(), itsuki_name(), diag_bracket_r(), ir_path);
                    }
                    ir_module_free(ir_mod);
                }
            }
            generator_set_opt_level(opt_level);
            generator_set_context(source_files[i], sc);
            if (emit_llvm) {
                generate_code(a, tmp_asm);
                int opts = generator_get_peephole_optimizations_count() +
                           optimizer_get_folded_constants_count() +
                           optimizer_get_dead_code_eliminations_count() +
                           optimizer_get_unrolled_loops_count() +
                           optimizer_get_escape_promotions_count() +
                           optimizer_get_cse_eliminations_count();
                if (opts > 0 && opt_level >= 1) {
                    printf("%s %s optimizar %s Se aplicaron optimizaciones a tu code\n", diag_bracket_l(), itsuki_name_lower(), diag_bracket_r());
                }
                emit_llvm_ir(tmp_asm, out_target, source_files[i], generator_get_target_bits());
                remove(tmp_asm);
                printf("%s %s %s Codigo LLVM IR generado: %s\n", diag_bracket_l(), itsuki_name(), diag_bracket_r(), out_target);
            } else {
                generate_code(a, out_target);
                int opts = generator_get_peephole_optimizations_count() +
                           optimizer_get_folded_constants_count() +
                           optimizer_get_dead_code_eliminations_count() +
                           optimizer_get_unrolled_loops_count() +
                           optimizer_get_escape_promotions_count() +
                           optimizer_get_cse_eliminations_count();
                if (opts > 0 && opt_level >= 1) {
                    printf("%s %s optimizar %s Se aplicaron optimizaciones a tu code\n", diag_bracket_l(), itsuki_name_lower(), diag_bracket_r());
                }
                printf("%s %s %s Codigo ensamblador %s generado: %s\n", diag_bracket_l(), itsuki_name(), diag_bracket_r(), generator_get_target_bits() == 64 ? "x86_64" : "x86", out_target);
            }
        }
        return 0;
    }

    char main_base[256];
    get_base_name(source_files[0], main_base, sizeof(main_base));
    
    char runtime_path[512];
    get_runtime_path(runtime_path, sizeof(runtime_path), use_llvm_backend);

    char tmp_asm_files[64][512];
    int asm_count = 0;
    int total_opts = 0;

    generator_set_opt_level(opt_level);

    TestFuncInfo all_test_funcs[256];
    int total_test_funcs = 0;

    for (int i = 0; i < source_file_count; i++) {
        // Si el archivo es un .huki/.hu solo sin implementaciones y hay mas archivos, omitir ensamble
        if ((strstr(source_files[i], ".huki") != NULL || strstr(source_files[i], ".hu") != NULL) && source_file_count > 1) {
            continue;
        }
        char base[256];
        get_base_name(source_files[i], base, sizeof(base));
        snprintf(tmp_asm_files[asm_count], sizeof(tmp_asm_files[asm_count]), "%s.tmp.%d.s", base, i);
        
        char* sc = get_preprocessed_source(i, source_files[i]);
        if (!sc) {
            printf("%s %s Error %s No se pudo leer '%s'\n", diag_bracket_l(), itsuki_name(), diag_bracket_r(), source_files[i]);
            return 1;
        }
        parser_reset();
        Lexer* l = init_lexer(sc);
        Parser* p = init_parser(l);
        parser_set_context(p, source_files[i], sc);
        ASTNode* a = parser_parse(p);
        if (!a || parser_get_error_count(p) > 0) {
            return 1;
        }

        if (strcmp(command, "test") == 0) {
            total_test_funcs += collect_test_functions(a, all_test_funcs + total_test_funcs, 256 - total_test_funcs);
            rename_user_main(a);

            if (i == source_file_count - 1) {
                if (total_test_funcs == 0) {
                    printf("%s %s Test %s No se encontraron funciones de prueba (deben comenzar con 'test_' o 'test').\n", diag_bracket_l(), itsuki_name(), diag_bracket_r());
                    return 1;
                }

                char harness[16384];
                int hpos = 0;
                hpos += snprintf(harness + hpos, sizeof(harness) - hpos,
                    "#include <fundamental.huki>\n\n"
                    "func __itsuki_test_runner() -> int {\n"
                    "    println(\"\");\n"
                    "    println(\"====================================================\");\n"
                    "    println(\"           ITSUKI INTEGRATED TEST RUNNER            \");\n"
                    "    println(\"====================================================\");\n"
                    "    var total: int = 0;\n"
                    "    var passed: int = 0;\n"
                    "    var failed: int = 0;\n\n");

                for (int k = 0; k < total_test_funcs; k++) {
                    if (all_test_funcs[k].is_void) {
                        hpos += snprintf(harness + hpos, sizeof(harness) - hpos,
                            "    total = total + 1;\n"
                            "    print(\"  [TEST] %s ... \");\n"
                            "    %s();\n"
                            "    println(\"PASSED [OK]\");\n"
                            "    passed = passed + 1;\n\n",
                            all_test_funcs[k].name, all_test_funcs[k].name);
                    } else {
                        hpos += snprintf(harness + hpos, sizeof(harness) - hpos,
                            "    total = total + 1;\n"
                            "    print(\"  [TEST] %s ... \");\n"
                            "    var r_%d: int = %s();\n"
                            "    if (r_%d == 0) {\n"
                            "        println(\"PASSED [OK]\");\n"
                            "        passed = passed + 1;\n"
                            "    } else {\n"
                            "        println(\"FAILED [X]\");\n"
                            "        failed = failed + 1;\n"
                            "    }\n\n",
                            all_test_funcs[k].name, k, all_test_funcs[k].name, k);
                    }
                }

                hpos += snprintf(harness + hpos, sizeof(harness) - hpos,
                    "    println(\"----------------------------------------------------\");\n"
                    "    println(f\"  Resumen: {passed} pasados, {failed} fallidos de {total} total\");\n"
                    "    if (failed == 0) {\n"
                    "        println(\"  Estado:  TODOS LOS TESTS PASARON EXITOSAMENTE [OK]\");\n"
                    "    } else {\n"
                    "        println(\"  Estado:  HUBO FALLOS EN LA SUITE DE TESTS [FALLO]\");\n"
                    "    }\n"
                    "    println(\"====================================================\\n\");\n"
                    "    if (failed > 0) { return 1; }\n"
                    "    return 0;\n"
                    "}\n\n"
                    "func main() -> int {\n"
                    "    return __itsuki_test_runner();\n"
                    "}\n");

                Lexer* hl = init_lexer(harness);
                Parser* hp = init_parser(hl);
                parser_set_context(hp, "<test_runner>", harness);
                ASTNode* ha = parser_parse(hp);
                if (ha && ha->children) {
                    if (a->children == NULL) {
                        a->children = ha->children;
                    } else {
                        ASTNode* last = a->children;
                        while (last->next) last = last->next;
                        last->next = ha->children;
                    }
                }
            }
        }

        // Semantics Check Pass
        if (!semantics_check(a, source_files[i], sc)) {
            return 1;
        }

        // AST-Level Optimization Pass (Constant Folding & Dead Code Elimination)
        if (opt_level >= 1) {
            a = optimize_ast(a);
        }
        if (emit_ir) {
            IRModule* ir_mod = ir_build_from_ast(a, generator_get_target_bits());
            if (ir_mod) {
                if (opt_level > 0) ir_optimize(ir_mod);
                char ir_path[512];
                char fbase[256];
                get_base_name(source_files[i], fbase, sizeof(fbase));
                snprintf(ir_path, sizeof(ir_path), "%s.ir", fbase);
                FILE* f_ir = fopen(ir_path, "w");
                if (f_ir) {
                    ir_dump(ir_mod, f_ir);
                    fclose(f_ir);
                    printf("%s %s %s Codigo intermedio IR generado: %s\n", diag_bracket_l(), itsuki_name(), diag_bracket_r(), ir_path);
                }
                ir_module_free(ir_mod);
            }
        }

        generator_set_opt_level(opt_level);
        generator_set_context(source_files[i], sc);
        generate_code(a, tmp_asm_files[asm_count]);
        int opts = generator_get_peephole_optimizations_count() +
                   optimizer_get_folded_constants_count() +
                   optimizer_get_dead_code_eliminations_count() +
                   optimizer_get_unrolled_loops_count() +
                   optimizer_get_escape_promotions_count() +
                   optimizer_get_cse_eliminations_count();
        if (opts > 0) {
            total_opts += opts;
        }
        asm_count++;
    }

    if (total_opts > 0 && opt_level >= 1) {
        printf("%s %s optimizar %s Se aplicaron optimizaciones a tu code\n", diag_bracket_l(), itsuki_name_lower(), diag_bracket_r());
        fflush(stdout);
    }

    char target_exe[512];
    if (strcmp(command, "build") == 0) {
        if (custom_output) {
            snprintf(target_exe, sizeof(target_exe), "%s", custom_output);
        } else {
#ifdef _WIN32
            snprintf(target_exe, sizeof(target_exe), "%s.exe", main_base);
#else
            snprintf(target_exe, sizeof(target_exe), "%s", main_base);
#endif
        }
    } else {
#ifdef _WIN32
        snprintf(target_exe, sizeof(target_exe), "%s.tmp.exe", main_base);
#else
        snprintf(target_exe, sizeof(target_exe), "%s.tmp.out", main_base);
#endif
    }

    char build_cmd[4096];
    arch = arch_get_current();
    int pos = 0;
    int target_b = generator_get_target_bits();

    const char* clang_bin = (arch->clang_path[0] != '\0') ? arch->clang_path : "clang";
    char comp_str[520];
    if (strchr(clang_bin, ' ') != NULL && clang_bin[0] != '"') {
        snprintf(comp_str, sizeof(comp_str), "\"%s\"", clang_bin);
    } else {
        snprintf(comp_str, sizeof(comp_str), "%s", clang_bin);
    }
#ifdef _WIN32
    const char* sysroot_flag = "";
    if (target_b == 64) {
        if (access("C:/mingw64", 0) == 0) sysroot_flag = " --sysroot=C:/mingw64";
        else if (access("C:/msys64/mingw64", 0) == 0) sysroot_flag = " --sysroot=C:/msys64/mingw64";
        pos = snprintf(build_cmd, sizeof(build_cmd), "%s --target=x86_64-w64-windows-gnu%s -m64 -mconsole", comp_str, sysroot_flag);
    } else {
        if (access("C:/MinGW", 0) == 0) sysroot_flag = " --sysroot=C:/MinGW";
        else if (access("C:/mingw32", 0) == 0) sysroot_flag = " --sysroot=C:/mingw32";
        else if (access("C:/msys64/mingw32", 0) == 0) sysroot_flag = " --sysroot=C:/msys64/mingw32";
        pos = snprintf(build_cmd, sizeof(build_cmd), "%s --target=i686-w64-windows-gnu%s -m32 -mconsole", comp_str, sysroot_flag);
    }
#else
    if (target_b == 64) {
        pos = snprintf(build_cmd, sizeof(build_cmd), "%s -m64", comp_str);
    } else {
        pos = snprintf(build_cmd, sizeof(build_cmd), "%s -m32", comp_str);
    }
#endif
    // Resolver runtime precompilado (.o) en cache con Clang
    resolve_cached_runtime_obj(runtime_path, sizeof(runtime_path), clang_bin, target_b, 1);

    for (int i = 0; i < asm_count; i++) {
        pos += snprintf(build_cmd + pos, sizeof(build_cmd) - pos, " \"%s\"", tmp_asm_files[i]);
    }
    for (int i = 0; i < extra_c_file_count; i++) {
        pos += snprintf(build_cmd + pos, sizeof(build_cmd) - pos, " \"%s\"", extra_c_files[i]);
    }
    const char* inline_c_f = generator_get_inline_c_file();
    if (inline_c_f != NULL) {
        FILE* chk = fopen(inline_c_f, "r");
        if (chk) {
            fclose(chk);
            pos += snprintf(build_cmd + pos, sizeof(build_cmd) - pos, " \"%s\"", inline_c_f);
        }
    }
    pos += snprintf(build_cmd + pos, sizeof(build_cmd) - pos, " -Qunused-arguments -ffunction-sections -fdata-sections");
    if (use_lto || opt_level >= 3) {
        pos += snprintf(build_cmd + pos, sizeof(build_cmd) - pos, " -flto");
    }
    // Nota: El PGO de Itsuki es 100% nativo (instrumentacion en generador de ensamblador y runtime64.c),
    // por lo que no depende de libclang_rt.profile.a de LLVM ni ensucia la invocacion de clang.
    if (use_fast_math) {
        pos += snprintf(build_cmd + pos, sizeof(build_cmd) - pos, " -ffast-math");
    }
    if (opt_flag[0] != '\0') {
        pos += snprintf(build_cmd + pos, sizeof(build_cmd) - pos, " %s", opt_flag);
    }
    if (emit_debug_info) {
        pos += snprintf(build_cmd + pos, sizeof(build_cmd) - pos, " -g");
    }
#ifdef _WIN32
    const char* img_base = (target_b == 32) ? " -Wl,--image-base=0x400000" : "";
    pos += snprintf(build_cmd + pos, sizeof(build_cmd) - pos, " \"%s\" -o \"%s\" %s -Wl,--gc-sections%s -Wl,--nxcompat -lkernel32 -lm",
                    runtime_path, target_exe, emit_debug_info ? "" : "-s", img_base);
#else
    pos += snprintf(build_cmd + pos, sizeof(build_cmd) - pos, " \"%s\" -o \"%s\" %s -Wl,--gc-sections -lm",
                    runtime_path, target_exe, emit_debug_info ? "" : "-s");
#endif
    for (int i = 0; i < linker_flag_count; i++) {
        pos += snprintf(build_cmd + pos, sizeof(build_cmd) - pos, " %s", linker_flags[i]);
    }

    int build_ret = system(build_cmd);

    for (int i = 0; i < asm_count; i++) {
        remove(tmp_asm_files[i]);
    }
    if (inline_c_f != NULL) {
        remove(inline_c_f);
    }

    if (build_ret != 0) {
        printf("\n%s %s Error %s Fallo al compilar y enlazar el ejecutable '%s' con backend LLVM/Clang\n", diag_bracket_l(), itsuki_name(), diag_bracket_r(), target_exe);
        arch_print_linker_troubleshooting();
        return 1;
    }

    if (strcmp(command, "build") == 0) {
        printf("%s %s %s %s LLVM %s -> %s\n", diag_bracket_l(), itsuki_name(), diag_bracket_r(), diag_bracket_l(), diag_bracket_r(), target_exe);
        return 0;
    }

    if (strcmp(command, "run") == 0 || strcmp(command, "test") == 0) {
        char run_cmd[1024];
#ifdef _WIN32
        snprintf(run_cmd, sizeof(run_cmd), "\"%s\"", target_exe);
#else
        snprintf(run_cmd, sizeof(run_cmd), "./\"%s\"", target_exe);
#endif
        int run_ret = system(run_cmd);
        remove(target_exe);
        return run_ret;
    }

    return 0;
}
