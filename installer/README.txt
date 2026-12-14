# Siu 0.2.1 — Windows x64

Two files do the work: `siu.exe` and `run-time\exepc_runtime.bin`. The installer
copies both into a per-user folder and adds that folder to PATH.

## Install

Double-click `install.cmd`, or:

    powershell -ExecutionPolicy Bypass -File .\install.ps1

Default target: `%LOCALAPPDATA%\Siu`. It writes only there and to the user PATH
entry — no admin rights, no registry keys, no services.

Options:

    .\install.ps1 -Prefix D:\Siu     install elsewhere
    .\install.ps1 -NoPath            do not touch PATH
    .\install.ps1 -Force             overwrite without the upgrade notice

Open a new terminal afterwards. Then:

    siu --version
    siu examples\hello.siu
    siu -repl

## Remove

    powershell -ExecutionPolicy Bypass -File .\uninstall.ps1

Deletes the install folder and the PATH entry it added. `-KeepPath` keeps PATH.
It does not delete programs you built with Siu.

## Why the .bin is separate

`--pc=exe` embeds the runtime image into the output. Plain `siu`, `-repl` and
`--pc=sgi` do not need it. If the image goes missing, `siu` recreates
`run-time\` next to the executable or one level up when it can find a copy;
otherwise it exits 74 with `cannot find the runtime image`.

## Unpacked layout

    siu.exe
    run-time\exepc_runtime.bin
    install.ps1 / install.cmd
    uninstall.ps1 / uninstall.cmd
    LICENSE, COPYING, COPYING.LESSER, COPYING.RUNTIME
    README.txt
