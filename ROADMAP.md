# Siu roadmap

This is a direction, not a contract. Items move only when they are built and tested.

## Now

- Keep `0.2.1` stable on Windows x64.
- CI: build, run the suite, package the VS Code extension, keep snapshot artifacts.
- Document the diagnostics already exposed by `siu file.siu -check --json`.

## Next

- **Minimal LSP**: use the JSON diagnostics stream for squiggles, hover signatures, completion, and go-to-definition. Until it exists, the extension stays syntax-only.
- **Snapshots**: publish CI artifacts as temporary builds; never call them stable.
- **Docs site**: bilingual (Chinese / English), download status, changelog, snapshots.
- **Error experience**: keep source spans and labels consistent across interpreter and native backends.

## Later

- A real browser playground, only if the compiler can run in WebAssembly. Do not fake execution in the browser.
- A package registry only after the language surface stops moving.
- Linux / macOS only after the PE writer is abstracted; do not promise it before that.

## Explicitly not planned

- Threads or async in the language runtime.
- A second standard library with overlapping names.
- Marketing claims that Siu is production-ready.
