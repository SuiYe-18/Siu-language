@echo off
rem build_runtime.bat - dev-time build of bin\run-time\exepc_runtime.bin
rem A legal PE32+ containing VM/value/diag/errors/stdlib/mod_*/bytecode reader/
rem json_internal/utf8/strbuf/array/hashmap/common + rt_main + pe.
rem Excludes lexer/parser/resolver/compiler/ast/main.c.
rem siu build only reads this bin at runtime; it never invokes gcc/link/ld.
setlocal enabledelayedexpansion
cd /d "%~dp0.."

set "CC=gcc"
where gcc >nul 2>nul
if errorlevel 1 (
    echo [runtime] ERROR: gcc not found
    exit /b 1
)

set "CFLAGS=-std=c11 -Wall -Wextra -Werror -O2 -I include"

set "RTCORE=array common bytecode diag errors hashmap json_internal strbuf utf8 value vm stdlib pe"
set "MODS=mod_math mod_str mod_list mod_map mod_io mod_fs mod_path mod_json mod_time mod_rand mod_env mod_hash mod_re mod_os mod_fmt mod_test mod_diag mod_game mod_net mod_ws"

if not exist "bin\run-time" mkdir "bin\run-time"
if not exist build\rt mkdir build\rt

echo [runtime] compiler:
%CC% --version

set "OBJS="
for %%n in (%RTCORE% %MODS%) do (
    echo [runtime] compiling %%n.c
    %CC% %CFLAGS% -c "src\%%n.c" -o "build\rt\%%n.o"
    if errorlevel 1 (
        echo [runtime] ERROR: compile failed: src\%%n.c
        exit /b 1
    )
    set "OBJS=!OBJS! build\rt\%%n.o"
)

echo [runtime] compiling rt_main.c
%CC% %CFLAGS% -c "src\rt_main.c" -o "build\rt\rt_main.o"
if errorlevel 1 (
    echo [runtime] ERROR: compile failed: src\rt_main.c
    exit /b 1
)

echo [runtime] linking bin\run-time\exepc_runtime.exe
%CC% -static -o "bin\run-time\exepc_runtime.exe" !OBJS! "build\rt\rt_main.o" -lwinmm -lwininet -lwinhttp -lws2_32
if errorlevel 1 (
    echo [runtime] WARN: static link failed, retrying dynamic
    %CC% -o "bin\run-time\exepc_runtime.exe" !OBJS! "build\rt\rt_main.o" -lwinmm -lwininet -lwinhttp -lws2_32
    if errorlevel 1 (
        echo [runtime] ERROR: link failed
        exit /b 1
    )
)

copy /y "bin\run-time\exepc_runtime.exe" "bin\run-time\exepc_runtime.bin" >nul
if errorlevel 1 (
    echo [runtime] ERROR: copy to exepc_runtime.bin failed
    exit /b 1
)

echo [runtime] OK: bin\run-time\exepc_runtime.bin
exit /b 0
