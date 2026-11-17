@echo off
setlocal EnableDelayedExpansion
pushd "%~dp0"

echo.
echo  =======================================================
echo          ITSUKI COMPILER - BUILD (WINDOWS)
echo  =======================================================
echo.

echo  [====----------------]  25%%  Detectando arquitectura y toolchain...
set "ARCH_NAME=x86"
set "ARCH_BITS=32"
if "%PROCESSOR_ARCHITECTURE%"=="AMD64" set "ARCH_NAME=x86_64" & set "ARCH_BITS=64"
if "%PROCESSOR_ARCHITEW6432%"=="AMD64" set "ARCH_NAME=x86_64" & set "ARCH_BITS=64"
if "%PROCESSOR_ARCHITECTURE%"=="ARM64" set "ARCH_NAME=arm64" & set "ARCH_BITS=64"
set "LLVM_VER=desconocido"
for /f "tokens=*" %%g in ('clang --version 2^>nul') do (
    if "!LLVM_VER!"=="desconocido" set "LLVM_VER=%%g"
)

echo  [========------------]  50%%  Verificando archivos fuente...
if not exist "src\main.c" (
    echo.
    echo  [ERROR] No se encontraron los archivos fuente en src\
    popd
    exit /b 1
)

echo  [============--------]  75%%  Compilando codigo C nativo con LLVM / Clang...
where clang >nul 2>&1
if !ERRORLEVEL! neq 0 (
    echo.
    echo  [ERROR] Clang / LLVM no detectado en PATH.
    echo         Itsuki requiere LLVM / Clang como unico motor oficial.
    popd
    exit /b 1
)
clang --target=x86_64-w64-windows-gnu -O2 -s -Wno-unused-command-line-argument -Iheaders src\*.c -o itsuki.exe -lkernel32
if !ERRORLEVEL! neq 0 (
    echo.
    echo  [ERROR] Fallo en la compilacion de itsuki.exe.
    popd
    exit /b 1
)

echo  [====================] 100%%  Compilacion exitosa.
if exist "%USERPROFILE%\.itsuki\bin" copy /y itsuki.exe "%USERPROFILE%\.itsuki\bin\itsuki.exe" >nul 2>&1
echo.
echo  -------------------------------------------------------
echo   [OK] itsuki.exe generado exitosamente (%ARCH_NAME% %ARCH_BITS%-bit ^| LLVM Clang)
echo  -------------------------------------------------------
echo.

if not "%~1"=="" (
    itsuki.exe run %*
) else (
    echo   Uso: itsuki run archivo.suki  o  itsuki --help
    echo.
)

popd
