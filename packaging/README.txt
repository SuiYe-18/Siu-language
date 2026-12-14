Siu 0.2.1 - Windows x64
======================

siu.exe                      compiler, interpreter, REPL
run-time\exepc_runtime.bin    runtime image used by --pc=exe
install.ps1                  copies both files and adds siu to the user PATH
uninstall.ps1                removes the PATH entry and the folder
LICENSE                      LGPL-3.0-only

Install (no admin required):

  powershell -ExecutionPolicy Bypass -File .\install.ps1

Default location: %LOCALAPPDATA%\Siu. Choose another with

  powershell -ExecutionPolicy Bypass -File .\install.ps1 -InstallDir D:\Tools\Siu

Skip the PATH change with -NoPath. After installing, open a new terminal:

  siu --version
  siu -repl
  siu examples\hello.siu -o hello --pc=nat

The runtime image is only needed for --pc=exe. Bytecode (.sgi), the
interpreter and the native backend work without it. If it goes missing,
siu recreates run-time\ next to the executable when it can find the image
nearby; otherwise it stops with exit code 74.

Uninstall:

  powershell -ExecutionPolicy Bypass -File .\uninstall.ps1

Use -KeepFiles to leave the folder in place.
