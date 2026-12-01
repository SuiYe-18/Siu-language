#!/usr/bin/env bash
# tools/msys2_bootstrap.sh — 在已解包的 D:\msys64 内完成首次 pacman 初始化与工具链安装。
# 由 PowerShell 调用：
#   D:\msys64\usr\bin\bash.exe --login -c "bash /d/Siu/tools/msys2_bootstrap.sh"
# 日志输出到 stdout（PowerShell 侧重定向到 build/posixenv/03_pacman.log）。
set -x

# 1) 把清华镜像放到 msys 仓库 mirrorlist 最前面（默认 repo.msys2.org 慢）。
ML=/etc/pacman.d/mirrorlist.msys
if [ -f "$ML" ]; then
    if ! head -n 3 "$ML" | grep -q 'mirrors.tuna.tsinghua.edu.cn'; then
        cp -n "$ML" "${ML}.orig" 2>/dev/null || true
        sed -i '1i Server = https://mirrors.tuna.tsinghua.edu.cn/msys2/msys/$arch/' "$ML"
    fi
fi

echo "=== mirrorlist.msys head ==="
head -n 6 "$ML"

# 2) 刷新包数据库
echo "=== pacman -Sy ==="
pacman -Sy --noconfirm --noprogressbar
echo "pacman -Sy exit=$?"

# 3) 安装工具链
echo "=== pacman -S gcc make binutils diffutils ==="
pacman -S --needed --noconfirm --noprogressbar gcc make binutils diffutils
echo "pacman -S exit=$?"

# 4) 验证
echo "=== versions ==="
which gcc
gcc --version
which make
make --version | head -n 1
uname -a
gcc -dumpmachine

echo "=== bootstrap done ==="
