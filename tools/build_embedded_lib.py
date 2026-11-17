#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
build_embedded_lib.py - Generador del módulo 'embedded_lib.c' para Itsuki.

Este script lee todos los archivos de la librería estándar (.huki, .suki) y los
runtimes en ensamblador y C (runtime.s, runtime64.c) de la carpeta 'lib/',
y los convierte en arrays constantes de bytes en C.

Esto permite que el binario de Itsuki sea 100% autónomo y no dependa de rutas
locales ni de variables de entorno para encontrar sus módulos básicos en tiempo
de compilación.

Uso:
    python tools/build_embedded_lib.py          # Regenera windows/ y linux/
    python tools/build_embedded_lib.py --check  # Valida si está al día sin escribir
"""

import sys
import argparse
from pathlib import Path

# Raíz del proyecto (calculada dinámicamente)
REPO_ROOT = Path(__file__).resolve().parent.parent

# Archivos base de la librería y nombres de variable asociados en C
LIB_RESOURCES = [
    ("runtime.s", "runtime_s_data"),
    ("runtime64.c", "runtime64_c_data"),
    ("fundamental.huki", "fundamental_huki_data"),
    ("fundamental.suki", "fundamental_suki_data"),
    ("math.huki", "math_huki_data"),
    ("math.suki", "math_suki_data"),
    ("string.huki", "string_huki_data"),
    ("string.suki", "string_suki_data"),
    ("c.huki", "c_huki_data"),
    ("ctypes.huki", "ctypes_huki_data"),
    ("ctypes.suki", "ctypes_suki_data"),
    ("setjmp.huki", "setjmp_huki_data"),
    ("setjmp.suki", "setjmp_suki_data"),
    ("time.huki", "time_huki_data"),
    ("time.suki", "time_suki_data"),
]

# Tabla de alias de búsqueda para soportar imports con o sin extensión
LOOKUP_ENTRIES = [
    # Módulo time
    ('{"time.huki", (const char*)time_huki_data, sizeof(time_huki_data) - 1},'),
    ('{"time.hu", (const char*)time_huki_data, sizeof(time_huki_data) - 1},'),
    ('{"time.suki", (const char*)time_suki_data, sizeof(time_suki_data) - 1},'),
    ('{"time.su", (const char*)time_suki_data, sizeof(time_suki_data) - 1},'),
    ('{"time", (const char*)time_huki_data, sizeof(time_huki_data) - 1},'),
    (''),
    # Módulo setjmp
    ('{"setjmp.huki", (const char*)setjmp_huki_data, sizeof(setjmp_huki_data) - 1},'),
    ('{"setjmp.hu", (const char*)setjmp_huki_data, sizeof(setjmp_huki_data) - 1},'),
    ('{"setjmp.suki", (const char*)setjmp_suki_data, sizeof(setjmp_suki_data) - 1},'),
    ('{"setjmp.su", (const char*)setjmp_suki_data, sizeof(setjmp_suki_data) - 1},'),
    ('{"setjmp", (const char*)setjmp_huki_data, sizeof(setjmp_huki_data) - 1},'),
    (''),
    # Módulo ctypes (incluyendo variantes singulares 'ctype')
    ('{"ctypes.huki", (const char*)ctypes_huki_data, sizeof(ctypes_huki_data) - 1},'),
    ('{"ctypes.hu", (const char*)ctypes_huki_data, sizeof(ctypes_huki_data) - 1},'),
    ('{"ctypes.suki", (const char*)ctypes_suki_data, sizeof(ctypes_suki_data) - 1},'),
    ('{"ctypes.su", (const char*)ctypes_suki_data, sizeof(ctypes_suki_data) - 1},'),
    ('{"ctypes", (const char*)ctypes_huki_data, sizeof(ctypes_huki_data) - 1},'),
    ('{"ctype.huki", (const char*)ctypes_huki_data, sizeof(ctypes_huki_data) - 1},'),
    ('{"ctype.hu", (const char*)ctypes_huki_data, sizeof(ctypes_huki_data) - 1},'),
    ('{"ctype.suki", (const char*)ctypes_suki_data, sizeof(ctypes_suki_data) - 1},'),
    ('{"ctype.su", (const char*)ctypes_suki_data, sizeof(ctypes_suki_data) - 1},'),
    ('{"ctype", (const char*)ctypes_huki_data, sizeof(ctypes_huki_data) - 1},'),
    (''),
    # Runtimes y módulos de lenguaje centrales
    ('{"runtime.s", (const char*)runtime_s_data, sizeof(runtime_s_data) - 1},'),
    ('{"runtime64.c", (const char*)runtime64_c_data, sizeof(runtime64_c_data) - 1},'),
    ('{"fundamental.huki", (const char*)fundamental_huki_data, sizeof(fundamental_huki_data) - 1},'),
    ('{"fundamental.hu", (const char*)fundamental_huki_data, sizeof(fundamental_huki_data) - 1},'),
    ('{"fundamental.suki", (const char*)fundamental_suki_data, sizeof(fundamental_suki_data) - 1},'),
    ('{"fundamental.su", (const char*)fundamental_suki_data, sizeof(fundamental_suki_data) - 1},'),
    ('{"math.huki", (const char*)math_huki_data, sizeof(math_huki_data) - 1},'),
    ('{"math.hu", (const char*)math_huki_data, sizeof(math_huki_data) - 1},'),
    ('{"math.suki", (const char*)math_suki_data, sizeof(math_suki_data) - 1},'),
    ('{"math.su", (const char*)math_suki_data, sizeof(math_suki_data) - 1},'),
    ('{"string.huki", (const char*)string_huki_data, sizeof(string_huki_data) - 1},'),
    ('{"string.hu", (const char*)string_huki_data, sizeof(string_huki_data) - 1},'),
    ('{"string.suki", (const char*)string_suki_data, sizeof(string_suki_data) - 1},'),
    ('{"string.su", (const char*)string_suki_data, sizeof(string_suki_data) - 1},'),
    ('{"c.huki", (const char*)c_huki_data, sizeof(c_huki_data) - 1},'),
    ('{"c.hu", (const char*)c_huki_data, sizeof(c_huki_data) - 1},'),
]


def format_hex_array(var_name: str, data: bytes, bytes_per_line: int = 16) -> str:
    """Convierte un stream de bytes en una declaración de array estático en C."""
    lines = [f"static const unsigned char {var_name}[] = {{"]
    chunk = []

    for byte in data:
        chunk.append(f"0x{byte:02x}")
        if len(chunk) == bytes_per_line:
            lines.append("    " + ", ".join(chunk) + ",")
            chunk = []

    # Se añade un byte nulo extra (0x00) al final por seguridad para cadenas de texto
    chunk.append("0x00")
    lines.append("    " + ", ".join(chunk))
    lines.append("};")
    return "\n".join(lines)


def build_c_source(lib_dir: Path) -> str:
    """Construye el contenido completo del archivo C para embedded_lib.c."""
    sections = []

    # 1. Cabeceras del sistema y estructuras
    sections.append("""#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "embedded_lib.h"
#include "generator.h"

typedef struct {
    const char* name;
    const char* content;
    size_t length;
} EmbeddedEntry;""")

    # 2. Embeber cada archivo como un array de bytes
    for filename, var_name in LIB_RESOURCES:
        file_path = lib_dir / filename
        if not file_path.is_file():
            raise FileNotFoundError(f"No se encontró el archivo de librería requerido: '{file_path}'")

        raw_bytes = file_path.read_bytes()
        sections.append(format_hex_array(var_name, raw_bytes))

    # 3. Tabla de punteros y aliases
    table_lines = ["static const EmbeddedEntry embedded_table[] = {"]
    for row in LOOKUP_ENTRIES:
        if row:
            table_lines.append(f"    {row}")
        else:
            table_lines.append("")
    table_lines.append("    {NULL, NULL, 0}")
    table_lines.append("};")
    sections.append("\n".join(table_lines))

    # 4. Funciones de acceso en tiempo de ejecución
    sections.append("""const char* get_embedded_file(const char* name, size_t* out_len) {
    if (!name) return NULL;
    const char* p = strrchr(name, '/');
    if (p) name = p + 1;
    const char* p2 = strrchr(name, '\\\\');
    if (p2) name = p2 + 1;

    for (int i = 0; embedded_table[i].name != NULL; i++) {
        if (strcmp(embedded_table[i].name, name) == 0) {
            if (out_len) *out_len = embedded_table[i].length;
            return embedded_table[i].content;
        }
    }
    return NULL;
}

int has_embedded_file(const char* name) {
    return (get_embedded_file(name, NULL) != NULL);
}

int extract_embedded_runtime(char* out_path, size_t max_len) {
    const char* rt_file = (generator_get_target_bits() == 64) ? "runtime64.c" : "runtime.s";
    const char* content = get_embedded_file(rt_file, NULL);
    if (!content) content = get_embedded_file("runtime.s", NULL);
    if (!content) return 0;

    const char* tmp = getenv("TEMP");
    if (!tmp) tmp = getenv("TMP");
    if (!tmp) tmp = ".";
#ifdef _WIN32
    snprintf(out_path, max_len, "%s\\\\itsuki_%s", tmp, rt_file);
#else
    snprintf(out_path, max_len, "%s/itsuki_%s", tmp, rt_file);
#endif

    FILE* f = fopen(out_path, "wb");
    if (!f) return 0;
    fputs(content, f);
    fclose(f);
    return 1;
}""")

    return "\n\n".join(sections) + "\n"


def main():
    parser = argparse.ArgumentParser(
        description="Genera el código C que empaqueta la librería estándar de Itsuki en el binario."
    )
    parser.add_argument(
        "--lib-dir",
        type=Path,
        default=REPO_ROOT / "lib",
        help="Ruta hacia la carpeta con los archivos estándar (por defecto 'lib/')."
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="Comprueba si los archivos embebidos están sincronizados sin sobrescribir."
    )
    parser.add_argument(
        "--output",
        type=Path,
        nargs="*",
        help="Ruta(s) de salida personalizada(s). Si se omite, actualiza windows/ y linux/."
    )

    args = parser.parse_args()

    lib_dir = args.lib_dir.resolve()
    if not lib_dir.is_dir():
        print(f"[!] Error: La carpeta de librería '{lib_dir}' no existe.")
        return 1

    targets = args.output or [
        REPO_ROOT / "windows" / "src" / "embedded_lib.c",
        REPO_ROOT / "linux" / "src" / "embedded_lib.c",
    ]

    print(f"[*] Procesando recursos desde: {lib_dir.relative_to(REPO_ROOT)}")
    generated_code = build_c_source(lib_dir)

    for target in targets:
        target_path = Path(target).resolve()
        if args.check:
            if not target_path.exists():
                print(f"[!] Falta archivo destino: {target_path}")
                return 1
            current = target_path.read_text(encoding="utf-8")
            if current != generated_code:
                print(f"[!] Desactualizado: {target_path.relative_to(REPO_ROOT)}")
                return 1
            print(f"[OK] Al día: {target_path.relative_to(REPO_ROOT)}")
        else:
            target_path.parent.mkdir(parents=True, exist_ok=True)
            target_path.write_text(generated_code, encoding="utf-8")
            size_kb = target_path.stat().st_size / 1024
            print(f"[+] Generado: {target_path.relative_to(REPO_ROOT)} ({size_kb:.1f} KB)")

    if args.check:
        print("\n[OK] Todos los archivos embebidos están sincronizados y al día.")
    else:
        print("\n[OK] Generación completada con éxito.")

    return 0


if __name__ == "__main__":
    sys.exit(main())
