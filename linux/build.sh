#!/usr/bin/env bash
# ===========================================================
#        ITSUKI COMPILER - BUILD (LINUX)
# ===========================================================
set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

# Colores ANSI
CYAN='\033[0;36m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
RED='\033[0;31m'
NC='\033[0m'

echo ""
echo -e "${CYAN}=======================================================${NC}"
echo -e "${CYAN}         ITSUKI COMPILER - BUILD (LINUX)               ${NC}"
echo -e "${CYAN}=======================================================${NC}"
echo ""

# 25%
echo -e "${YELLOW} [====----------------]  25%  Detectando arquitectura y toolchain...${NC}"
HOST_ARCH=$(uname -m)
LLVM_VER=$(clang --version 2>/dev/null | head -n 1 || echo "desconocido")

# 50%
echo -e "${YELLOW} [========------------]  50%  Verificando archivos fuente...${NC}"
if [ ! -f "src/main.c" ]; then
    echo -e "${RED}[ERROR] No se encontraron los archivos fuente en src/${NC}"
    exit 1
fi

# 75%
echo -e "${YELLOW} [============--------]  75%  Compilando codigo C nativo con LLVM / Clang...${NC}"
if ! command -v clang >/dev/null 2>&1; then
    echo -e "${RED}[ERROR] Clang / LLVM no detectado en PATH.${NC}"
    echo -e "       Itsuki requiere LLVM / Clang como unico motor oficial."
    exit 1
fi
clang -Wall -Wextra -O2 -s -Wno-unused-command-line-argument -Iheaders src/*.c -o itsuki -lm

# 100%
echo -e "${GREEN} [====================] 100%  Compilacion exitosa.${NC}"
echo ""
echo -e "${GREEN}-------------------------------------------------------${NC}"
echo -e "${GREEN} [OK] ./itsuki generado exitosamente ($HOST_ARCH | LLVM Clang)${NC}"
echo -e "${GREEN}-------------------------------------------------------${NC}"
echo ""
echo "  Uso: ./itsuki run archivo.suki  o  ./itsuki --help"
echo ""
