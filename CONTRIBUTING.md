# Contributing to Siu

Siu is experimental. Small, reviewable changes are preferred over broad rewrites.

## Build

Requirements: Windows x64, gcc or clang. The build script checks both.

```cmd
build.bat
```

The compiler lands at `build\siu.exe` and is copied to `bin\siu.exe`.

## Test

Run the checks CI runs:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\ci-smoke.ps1
```

Run a single example:

```powershell
build\siu.exe examples\tour.siu
```

CI also compares exit codes and checks the `-stdlib` listing. Do not weaken assertions to make a test pass.

## VS Code extension

The extension lives in `vscode-siu/`.

```powershell
cd vscode-siu
npx --yes @vscode/vsce@latest package --no-dependencies
code --install-extension .\siu-language-0.2.1.vsix --force
```

## Rules

- Keep the compiler dependency-free. No third-party runtime libraries.
- Match the interpreter and native backend byte for byte. If a feature exists in one backend, say which backend is missing it.
- Error text must stay stable unless a diagnostic ID changes.
- Do not describe planned work as shipped. Update `ROADMAP.md` instead.
- Keep author attribution as `SuiYe_TR`.

## Pull requests

Say what changed, what you ran, and what is still missing. A short honest PR is better than a long one with unverified claims.
