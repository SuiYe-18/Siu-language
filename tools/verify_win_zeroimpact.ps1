# 验证改动对 Windows 构建零影响：用 mingw gcc 以 -D_WIN32 编译改过的文件
$ErrorActionPreference = "Continue"
Set-Location D:\Siu
$cc = "D:\mingw64\bin\gcc.exe"
$cflags = @("-std=c11","-Wall","-Wextra","-Werror","-O2","-I","include","-D_WIN32")
$files = @("src/resolver.c","src/mod_os.c","src/mod_path.c","src/mod_fs.c","src/bytecode.c","src/main.c")
$fail = 0
foreach ($f in $files) {
    Write-Host "=== $f ==="
    & $cc @cflags -c $f -o "build/posixenv/wincheck.o" 2>&1
    if ($LASTEXITCODE -ne 0) { Write-Host "FAIL: $f"; $fail = 1 }
    else { Write-Host "OK" }
}
Write-Host "=== zero-impact check fail=$fail ==="
exit $fail
