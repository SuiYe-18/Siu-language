@echo off
setlocal
rem build_variant.bat <tag> [test-hooks]
rem Isolated build for parallel agents: all objects and the exe go to build\v_<tag>\
rem usage: tools\build_variant.bat pe
cd /d "%~dp0.."

if "%~1"=="" (
    echo [variant] ERROR: missing tag
    exit /b 64
)
set "TAG=%~1"
set "OUT=build\v_%TAG%"
if not exist "%OUT%" mkdir "%OUT%"

set "CC=gcc"
where gcc >nul 2>nul
if errorlevel 1 (
    echo [variant] ERROR: gcc not found
    exit /b 1
)

set "CFLAGS=-std=c11 -Wall -Wextra -Werror -O2 -I include"
if /i "%~2"=="test-hooks" set "CFLAGS=%CFLAGS% -DSIU_ENABLE_TEST_HOOKS"

set "CORE=array ast bytecode common compiler diag errors hashmap json_internal lexer main nativegen parser resolver stdlib strbuf tokens utf8 value vm pe platform_win"
set "MODS=mod_math mod_str mod_list mod_map mod_io mod_fs mod_path mod_json mod_time mod_rand mod_env mod_hash mod_re mod_os mod_fmt mod_test mod_diag"

if exist "%OUT%\objs.rsp" del /q "%OUT%\objs.rsp"

for %%n in (%CORE% %MODS%) do (
    %CC% %CFLAGS% -c "src\%%n.c" -o "%OUT%\%%n.o"
    if errorlevel 1 (
        echo [variant] ERROR: compile failed: src\%%n.c
        exit /b 1
    )
    echo build/v_%TAG%/%%n.o>>"%OUT%\objs.rsp"
)

%CC% -static -o "%OUT%\siu.exe" @"%OUT%\objs.rsp"
if errorlevel 1 (
    %CC% -o "%OUT%\siu.exe" @"%OUT%\objs.rsp"
    if errorlevel 1 (
        echo [variant] ERROR: link failed: %OUT%\siu.exe
        exit /b 1
    )
)
echo [variant] OK: %OUT%\siu.exe
exit /b 0
