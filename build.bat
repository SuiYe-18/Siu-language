@echo off
setlocal enabledelayedexpansion
cd /d "%~dp0"

if not exist build mkdir build

set "CC=gcc"
where gcc >nul 2>nul
if errorlevel 1 (
    where clang >nul 2>nul
    if errorlevel 1 (
        echo [build] ERROR: no C compiler found ^(need gcc or clang^)
        exit /b 1
    )
    set "CC=clang"
)

set "CFLAGS=-std=c11 -Wall -Wextra -Werror -O2 -I include"

set "CORE=array ast bytecode common compiler diag errors hashmap json_internal lexer main nativegen parser resolver stdlib strbuf tokens platform_win utf8 value vm pe"
set "MODS=mod_math mod_str mod_list mod_map mod_io mod_fs mod_path mod_json mod_time mod_rand mod_env mod_hash mod_re mod_os mod_fmt mod_test mod_diag mod_game mod_net mod_ws"

echo [build] compiler:
%CC% --version

rem Build the runtime image bin\run-time\exepc_runtime.bin needed for native EXE output (docs/09 route B).
rem Reuse the checked-in image unless it is missing or SIU_REBUILD_RUNTIME=1 is set;
rem rebuilding it on every build would churn a 350KB binary in git for no gain.
if exist "%~dp0bin\run-time\exepc_runtime.bin" if not "%SIU_REBUILD_RUNTIME%"=="1" goto siu_runtime_ready
echo [build] building runtime image (bin\run-time\exepc_runtime.bin)
call "%~dp0bat\build_runtime.bat"
if errorlevel 1 (
    echo [build] ERROR: runtime image build failed
    exit /b 1
)
:siu_runtime_ready

set "OBJS="
for %%n in (%CORE% %MODS%) do (
    echo [build] compiling %%n.c
    %CC% %CFLAGS% -c "src\%%n.c" -o "build\%%n.o"
    if errorlevel 1 (
        echo [build] ERROR: compile failed: src\%%n.c
        exit /b 1
    )
    set "OBJS=!OBJS! build\%%n.o"
)

echo [build] linking build\siu.exe
%CC% -static -o build\siu.exe !OBJS! -lwinmm -lwininet -lwinhttp -lws2_32
if errorlevel 1 (
    echo [build] WARN: static link failed, retrying dynamic
    %CC% -o build\siu.exe !OBJS! -lwinmm -lwininet -lwinhttp -lws2_32
    if errorlevel 1 (
        echo [build] ERROR: link failed: build\siu.exe
        exit /b 1
    )
)

if /i "%1"=="test-hooks" (
    echo [build] building build\siu_test.exe ^(test hooks^)
    set "TOBJS="
    for %%n in (%CORE% %MODS%) do (
        %CC% %CFLAGS% -DSIU_ENABLE_TEST_HOOKS -c "src\%%n.c" -o "build\th_%%n.o"
        if errorlevel 1 (
            echo [build] ERROR: compile failed with test hooks: src\%%n.c
            exit /b 1
        )
        set "TOBJS=!TOBJS! build\th_%%n.o"
    )
    %CC% -static -o build\siu_test.exe !TOBJS! -lwinmm -lwininet -lwinhttp -lws2_32
    if errorlevel 1 (
        echo [build] WARN: static link failed, retrying dynamic
        %CC% -o build\siu_test.exe !TOBJS! -lwinmm -lwininet -lwinhttp -lws2_32
        if errorlevel 1 (
            echo [build] ERROR: link failed: build\siu_test.exe
            exit /b 1
        )
    )
    echo [build] OK: build\siu_test.exe
)

copy /y "build\siu.exe" "bin\siu.exe" >nul
echo [build] OK: build\siu.exe (copied to bin\siu.exe)
exit /b 0
