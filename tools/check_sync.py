#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
check_sync.py - Validador de paridad entre Windows y Linux para Itsuki.

Compara recursivamente las carpetas clave ('src', 'headers', 'lib') entre
las ramas 'windows/' y 'linux/', normalizando saltos de línea (CRLF vs LF)
para evitar falsos positivos causados por Git en Windows.

Uso:
    python tools/check_sync.py             # Resumen rápido del estado
    python tools/check_sync.py -v          # Modo detallado (lista cada archivo)
    python tools/check_sync.py --fix       # Sincroniza diferencias (Windows -> Linux)
"""

import sys
import shutil
import argparse
from pathlib import Path

# Raíz del repositorio (calculada dinámicamente según la ubicación del script)
REPO_ROOT = Path(__file__).resolve().parent.parent

# Carpetas que deben tener paridad 1:1
TRACKED_DIRS = ["src", "headers", "lib"]


def normalize_newlines(data: bytes) -> bytes:
    """Normaliza CRLF a LF para comparaciones de texto independientes de plataforma."""
    return data.replace(b"\r\n", b"\n")


def compare_trees(verbose: bool = False, fix: bool = False, from_linux: bool = False) -> int:
    source_name = "linux" if from_linux else "windows"
    target_name = "windows" if from_linux else "linux"

    src_root = REPO_ROOT / source_name
    tgt_root = REPO_ROOT / target_name

    if not src_root.is_dir() or not tgt_root.is_dir():
        print(f"[!] Error: No se encontraron los directorios base en '{REPO_ROOT}'.")
        return 2

    matches = 0
    diffs = []
    missing_in_target = []

    for folder in TRACKED_DIRS:
        src_folder = src_root / folder
        tgt_folder = tgt_root / folder

        if not src_folder.exists():
            continue

        for src_file in sorted(src_folder.rglob("*")):
            if not src_file.is_file():
                continue

            rel_path = src_file.relative_to(src_folder)
            tgt_file = tgt_folder / rel_path
            display_name = f"{folder}/{rel_path.as_posix()}"

            if not tgt_file.exists():
                missing_in_target.append(f"Falta en {target_name}: {display_name}")
                if fix:
                    tgt_file.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(src_file, tgt_file)
                    print(f"  [+] Copiado nuevo archivo: {display_name} -> {target_name}")
                continue

            try:
                src_bytes = src_file.read_bytes()
                tgt_bytes = tgt_file.read_bytes()
            except OSError as err:
                diffs.append(f"Error de lectura en {display_name}: {err}")
                continue

            # Comparación binaria directa o normalizada para texto
            is_equal = (src_bytes == tgt_bytes) or (
                normalize_newlines(src_bytes) == normalize_newlines(tgt_bytes)
            )

            if is_equal:
                matches += 1
                if verbose:
                    print(f"  [OK]    {display_name}")
            else:
                diffs.append(f"Contenido distinto: {display_name}")
                if fix:
                    shutil.copy2(src_file, tgt_file)
                    print(f"  [+] Sincronizado: {display_name} -> {target_name}")

    # Impresión del balance general
    print("\n" + "=" * 55)
    print(f"   Estado de Sincronización ({source_name} <-> {target_name})")
    print("=" * 55)
    print(f"   Archivos idénticos:   {matches}")
    print(f"   Diferencias:          {len(diffs)}")
    print(f"   Archivos faltantes:   {len(missing_in_target)}")
    print("-" * 55)

    if diffs or missing_in_target:
        if not fix:
            print("\n[!] Se detectaron discrepancias:")
            for issue in missing_in_target + diffs:
                print(f"   * {issue}")
            print("\nConsejo: Ejecuta 'python tools/check_sync.py --fix' para resolverlas automáticamente.\n")
            return 1
        else:
            print("\n[OK] Todas las diferencias fueron resueltas y sincronizadas correctamente.\n")
            return 0

    print("\n[OK] Sincronización perfecta: Ambos entornos están al 100% en paridad.\n")
    return 0


def main():
    parser = argparse.ArgumentParser(
        description="Verifica que las fuentes de Windows y Linux estén totalmente sincronizadas."
    )
    parser.add_argument(
        "-v", "--verbose",
        action="store_true",
        help="Imprime todos los archivos validados con éxito."
    )
    parser.add_argument(
        "--fix",
        action="store_true",
        help="Copia automáticamente los cambios pendientes al otro directorio."
    )
    parser.add_argument(
        "--from-linux",
        action="store_true",
        help="Usa 'linux/' como base de origen en vez de 'windows/' al sincronizar."
    )

    args = parser.parse_args()
    return compare_trees(verbose=args.verbose, fix=args.fix, from_linux=args.from_linux)


if __name__ == "__main__":
    sys.exit(main())
