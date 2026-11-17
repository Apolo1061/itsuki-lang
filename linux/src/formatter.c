#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#include <direct.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif
#include "formatter.h"
#include "diagnostics.h"

// Buffer dinámico para acumulación de texto formateado
typedef struct {
    char* data;
    size_t size;
    size_t capacity;
} Buffer;

static void buf_init(Buffer* b) {
    b->capacity = 4096;
    b->size = 0;
    b->data = malloc(b->capacity);
    b->data[0] = '\0';
}

static void buf_append_char(Buffer* b, char c) {
    if (b->size + 2 >= b->capacity) {
        b->capacity *= 2;
        b->data = realloc(b->data, b->capacity);
    }
    b->data[b->size++] = c;
    b->data[b->size] = '\0';
}

static void buf_append_str(Buffer* b, const char* s) {
    if (!s) return;
    size_t len = strlen(s);
    while (b->size + len + 1 >= b->capacity) {
        b->capacity *= 2;
        b->data = realloc(b->data, b->capacity);
    }
    memcpy(b->data + b->size, s, len);
    b->size += len;
    b->data[b->size] = '\0';
}

static void buf_indent(Buffer* b, int level) {
    for (int i = 0; i < level; i++) {
        buf_append_str(b, "    ");
    }
}

// Formatea el código fuente de Itsuki
char* itsuki_format_code(const char* source) {
    if (!source) return NULL;

    Buffer out;
    buf_init(&out);

    int indent_level = 0;
    int in_block_comment = 0;
    int blank_lines = 0;

    const char* p = source;
    while (*p != '\0') {
        // Leer una línea completa
        const char* line_start = p;
        while (*p != '\0' && *p != '\n') {
            p++;
        }
        size_t raw_line_len = p - line_start;
        if (*p == '\n') p++; // saltar '\n'

        // Copiar y recortar la línea
        char* line = malloc(raw_line_len + 1);
        memcpy(line, line_start, raw_line_len);
        line[raw_line_len] = '\0';

        // Remover retorno de carro '\r'
        char* cr = strchr(line, '\r');
        if (cr) *cr = '\0';

        // Recortar espacios al inicio y al final
        char* start = line;
        while (*start && isspace((unsigned char)*start)) start++;
        char* end = start + strlen(start);
        while (end > start && isspace((unsigned char)*(end - 1))) {
            end--;
            *end = '\0';
        }

        // Línea vacía
        if (*start == '\0') {
            free(line);
            if (out.size > 0 && blank_lines == 0) {
                buf_append_char(&out, '\n');
                blank_lines++;
            }
            continue;
        }

        blank_lines = 0;

        // Comentarios multilínea /* ... */
        if (in_block_comment) {
            buf_indent(&out, indent_level);
            buf_append_str(&out, start);
            buf_append_char(&out, '\n');
            if (strstr(start, "*/") != NULL) {
                in_block_comment = 0;
            }
            free(line);
            continue;
        }

        if (strncmp(start, "/*", 2) == 0 && strstr(start, "*/") == NULL) {
            in_block_comment = 1;
            buf_indent(&out, indent_level);
            buf_append_str(&out, start);
            buf_append_char(&out, '\n');
            free(line);
            continue;
        }

        // Directivas de preprocesador (#include, #define, #pragma) quedan en columna 0
        if (*start == '#') {
            buf_append_str(&out, start);
            buf_append_char(&out, '\n');
            free(line);
            continue;
        }

        // Si la línea comienza con '}' o 'case' o 'default:', dedent temporal
        int line_indent = indent_level;
        if (*start == '}') {
            if (line_indent > 0) line_indent--;
        } else if (strncmp(start, "case ", 5) == 0 || strcmp(start, "case") == 0 ||
                   strncmp(start, "default:", 8) == 0 || strcmp(start, "default") == 0 ||
                   strcmp(start, "public:") == 0 || strcmp(start, "private:") == 0 ||
                   strcmp(start, "protected:") == 0) {
            if (line_indent > 0) line_indent--;
        }

        // Escribir indentación de la línea
        buf_indent(&out, line_indent);

        // Formatear tokens dentro de la línea
        const char* cur = start;
        int in_str = 0;
        char str_quote = '\0';

        while (*cur != '\0') {
            // Manejo de cadenas y caracteres literales
            if (in_str) {
                buf_append_char(&out, *cur);
                if (*cur == '\\' && *(cur + 1) != '\0') {
                    cur++;
                    buf_append_char(&out, *cur);
                } else if (*cur == str_quote) {
                    in_str = 0;
                }
                cur++;
                continue;
            }

            if (*cur == '"' || *cur == '\'') {
                in_str = 1;
                str_quote = *cur;
                buf_append_char(&out, *cur);
                cur++;
                continue;
            }

            // Interpolated string f"..." o $"..."
            if ((*cur == 'f' || *cur == '$') && *(cur + 1) == '"') {
                buf_append_char(&out, *cur);
                cur++;
                in_str = 1;
                str_quote = '"';
                buf_append_char(&out, *cur);
                cur++;
                continue;
            }

            // Comentario de una línea //
            if (*cur == '/' && *(cur + 1) == '/') {
                if (out.size > 0 && out.data[out.size - 1] != ' ' && out.data[out.size - 1] != '\t') {
                    buf_append_char(&out, ' ');
                }
                buf_append_str(&out, cur);
                break;
            }

            // Actualizar profundidad de llaves para siguientes líneas
            if (*cur == '{') {
                indent_level++;
                if (out.size > 0 && out.data[out.size - 1] != ' ' && out.data[out.size - 1] != '\n' && out.data[out.size - 1] != '(') {
                    buf_append_char(&out, ' ');
                }
                buf_append_char(&out, '{');
                cur++;
                if (*cur == ' ') cur++;
                continue;
            }

            if (*cur == '}') {
                if (indent_level > 0) indent_level--;
                buf_append_char(&out, '}');
                cur++;
                continue;
            }

            // Normalización de espacios alrededor de operadores
            if (*cur == '-' && *(cur + 1) == '>') { // ->
                if (out.size > 0 && out.data[out.size - 1] != ' ') buf_append_char(&out, ' ');
                buf_append_str(&out, "-> ");
                cur += 2;
                while (*cur == ' ') cur++;
                continue;
            }

            if (*cur == ':' && *(cur + 1) == ':') { // ::
                buf_append_str(&out, "::");
                cur += 2;
                continue;
            }

            if (*cur == '=' && *(cur + 1) == '=') { // ==
                if (out.size > 0 && out.data[out.size - 1] != ' ') buf_append_char(&out, ' ');
                buf_append_str(&out, "== ");
                cur += 2;
                while (*cur == ' ') cur++;
                continue;
            }

            if (*cur == '!' && *(cur + 1) == '=') { // !=
                if (out.size > 0 && out.data[out.size - 1] != ' ') buf_append_char(&out, ' ');
                buf_append_str(&out, "!= ");
                cur += 2;
                while (*cur == ' ') cur++;
                continue;
            }

            if (*cur == '<' && *(cur + 1) == '=') { // <=
                if (out.size > 0 && out.data[out.size - 1] != ' ') buf_append_char(&out, ' ');
                buf_append_str(&out, "<= ");
                cur += 2;
                while (*cur == ' ') cur++;
                continue;
            }

            if (*cur == '>' && *(cur + 1) == '=') { // >=
                if (out.size > 0 && out.data[out.size - 1] != ' ') buf_append_char(&out, ' ');
                buf_append_str(&out, ">= ");
                cur += 2;
                while (*cur == ' ') cur++;
                continue;
            }

            if (*cur == '&' && *(cur + 1) == '&') { // &&
                if (out.size > 0 && out.data[out.size - 1] != ' ') buf_append_char(&out, ' ');
                buf_append_str(&out, "&& ");
                cur += 2;
                while (*cur == ' ') cur++;
                continue;
            }

            if (*cur == '|' && *(cur + 1) == '|') { // ||
                if (out.size > 0 && out.data[out.size - 1] != ' ') buf_append_char(&out, ' ');
                buf_append_str(&out, "|| ");
                cur += 2;
                while (*cur == ' ') cur++;
                continue;
            }

            if (*cur == '+' && *(cur + 1) == '=') { // +=
                if (out.size > 0 && out.data[out.size - 1] != ' ') buf_append_char(&out, ' ');
                buf_append_str(&out, "+= ");
                cur += 2;
                while (*cur == ' ') cur++;
                continue;
            }

            if (*cur == '-' && *(cur + 1) == '=') { // -=
                if (out.size > 0 && out.data[out.size - 1] != ' ') buf_append_char(&out, ' ');
                buf_append_str(&out, "-= ");
                cur += 2;
                while (*cur == ' ') cur++;
                continue;
            }

            if (*cur == '*' && *(cur + 1) == '=') { // *=
                if (out.size > 0 && out.data[out.size - 1] != ' ') buf_append_char(&out, ' ');
                buf_append_str(&out, "*= ");
                cur += 2;
                while (*cur == ' ') cur++;
                continue;
            }

            if (*cur == '/' && *(cur + 1) == '=') { // /=
                if (out.size > 0 && out.data[out.size - 1] != ' ') buf_append_char(&out, ' ');
                buf_append_str(&out, "/= ");
                cur += 2;
                while (*cur == ' ') cur++;
                continue;
            }

            if (*cur == '+' && *(cur + 1) == '+') { // ++
                buf_append_str(&out, "++");
                cur += 2;
                continue;
            }

            if (*cur == '-' && *(cur + 1) == '-') { // --
                buf_append_str(&out, "--");
                cur += 2;
                continue;
            }

            // Operador de asignación simple '='
            if (*cur == '=') {
                if (out.size > 0 && out.data[out.size - 1] != ' ') buf_append_char(&out, ' ');
                buf_append_str(&out, "= ");
                cur++;
                while (*cur == ' ') cur++;
                continue;
            }

            // Coma ','
            if (*cur == ',') {
                buf_append_str(&out, ", ");
                cur++;
                while (*cur == ' ') cur++;
                continue;
            }

            // Dos puntos ':' en declaraciones (var x: int)
            if (*cur == ':' && *(cur + 1) != ':') {
                buf_append_str(&out, ": ");
                cur++;
                while (*cur == ' ') cur++;
                continue;
            }

            // Punto y coma ';'
            if (*cur == ';') {
                buf_append_char(&out, ';');
                cur++;
                if (*cur == ' ') {
                    buf_append_char(&out, ' ');
                    while (*cur == ' ') cur++;
                }
                continue;
            }

            // Espacios colapsados
            if (isspace((unsigned char)*cur)) {
                if (out.size > 0 && out.data[out.size - 1] != ' ' && out.data[out.size - 1] != '(') {
                    buf_append_char(&out, ' ');
                }
                while (isspace((unsigned char)*cur)) cur++;
                continue;
            }

            buf_append_char(&out, *cur);
            cur++;
        }

        buf_append_char(&out, '\n');
        free(line);
    }

    return out.data;
}

// Procesa y formatea un archivo individual
static int format_file(const char* filepath, int check_only) {
    FILE* f = fopen(filepath, "rb");
    if (!f) {
        printf("%s %s fmt %s [ERROR] No se pudo abrir: %s\n", diag_bracket_l(), itsuki_name_lower(), diag_bracket_r(), filepath);
        return -1;
    }

    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);

    char* orig = malloc(sz + 1);
    size_t read_bytes = fread(orig, 1, sz, f);
    orig[read_bytes] = '\0';
    fclose(f);

    char* formatted = itsuki_format_code(orig);
    if (!formatted) {
        free(orig);
        return -1;
    }

    // Comparar contenido normalizando saltos de línea
    int changed = 0;
    const char* o = orig;
    const char* m = formatted;
    while (*o || *m) {
        if (*o == '\r') { o++; continue; }
        if (*m == '\r') { m++; continue; }
        if (*o != *m) {
            changed = 1;
            break;
        }
        if (*o) o++;
        if (*m) m++;
    }

    if (changed) {
        if (check_only) {
            printf("%s %s fmt %s Requiere formato: %s\n", diag_bracket_l(), itsuki_name_lower(), diag_bracket_r(), filepath);
        } else {
            FILE* out = fopen(filepath, "wb");
            if (out) {
                fputs(formatted, out);
                fclose(out);
                printf("%s %s fmt %s Formateado: %s\n", diag_bracket_l(), itsuki_name_lower(), diag_bracket_r(), filepath);
            } else {
                printf("%s %s fmt %s [ERROR] No se pudo escribir en: %s\n", diag_bracket_l(), itsuki_name_lower(), diag_bracket_r(), filepath);
            }
        }
    } else {
        printf("%s %s fmt %s Correcto: %s\n", diag_bracket_l(), itsuki_name_lower(), diag_bracket_r(), filepath);
    }

    free(orig);
    free(formatted);
    return changed ? 1 : 0;
}

// Verifica si un archivo tiene extensión .suki o .huki
static int is_itsuki_file(const char* name) {
    size_t len = strlen(name);
    if (len >= 5 && strcmp(name + len - 5, ".suki") == 0) return 1;
    if (len >= 5 && strcmp(name + len - 5, ".huki") == 0) return 1;
    return 0;
}

// Recorre recursivamente un directorio formateando todos los .suki y .huki
#ifdef _WIN32
static int format_directory(const char* dirpath, int check_only) {
    char pattern[512];
    snprintf(pattern, sizeof(pattern), "%s\\*.*", dirpath);

    struct _finddata_t fileinfo;
    intptr_t handle = _findfirst(pattern, &fileinfo);
    if (handle == -1) return 0;

    int total_changed = 0;
    do {
        if (strcmp(fileinfo.name, ".") == 0 || strcmp(fileinfo.name, "..") == 0) continue;
        char fullpath[1024];
        snprintf(fullpath, sizeof(fullpath), "%s\\%s", dirpath, fileinfo.name);

        if (fileinfo.attrib & _A_SUBDIR) {
            if (strcmp(fileinfo.name, ".git") != 0 && strcmp(fileinfo.name, ".gemini") != 0) {
                total_changed += format_directory(fullpath, check_only);
            }
        } else if (is_itsuki_file(fileinfo.name)) {
            int res = format_file(fullpath, check_only);
            if (res > 0) total_changed += res;
        }
    } while (_findnext(handle, &fileinfo) == 0);

    _findclose(handle);
    return total_changed;
}
#else
static int format_directory(const char* dirpath, int check_only) {
    DIR* d = opendir(dirpath);
    if (!d) return 0;

    struct dirent* entry;
    int total_changed = 0;
    while ((entry = readdir(d)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        char fullpath[1024];
        snprintf(fullpath, sizeof(fullpath), "%s/%s", dirpath, entry->d_name);

        struct stat st;
        if (stat(fullpath, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                if (strcmp(entry->d_name, ".git") != 0 && strcmp(entry->d_name, ".gemini") != 0) {
                    total_changed += format_directory(fullpath, check_only);
                }
            } else if (is_itsuki_file(entry->d_name)) {
                int res = format_file(fullpath, check_only);
                if (res > 0) total_changed += res;
            }
        }
    }
    closedir(d);
    return total_changed;
}
#endif

int run_formatter(int argc, char* argv[]) {
    int check_only = 0;
    int files_given = 0;
    int total_changed = 0;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--check") == 0) {
            check_only = 1;
        } else {
            files_given++;
        }
    }

    if (files_given == 0) {
        printf("%s %s fmt %s Analizando directorio actual...\n", diag_bracket_l(), itsuki_name_lower(), diag_bracket_r());
        total_changed = format_directory(".", check_only);
    } else {
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--check") == 0) continue;
            struct stat st;
            if (stat(argv[i], &st) == 0 && (st.st_mode & S_IFDIR)) {
                total_changed += format_directory(argv[i], check_only);
            } else {
                int res = format_file(argv[i], check_only);
                if (res > 0) total_changed += res;
            }
        }
    }

    printf("-------------------------------------------------------\n");
    if (check_only) {
        if (total_changed > 0) {
            printf("%s %s fmt %s %d archivo(s) requieren formato.\n", diag_bracket_l(), itsuki_name_lower(), diag_bracket_r(), total_changed);
            return 1;
        } else {
            printf("%s %s fmt %s Todos los archivos cumplen con el formato oficial.\n", diag_bracket_l(), itsuki_name_lower(), diag_bracket_r());
            return 0;
        }
    } else {
        printf("%s %s fmt %s Finalizado. %d archivo(s) modificados.\n", diag_bracket_l(), itsuki_name_lower(), diag_bracket_r(), total_changed);
        return 0;
    }
}

