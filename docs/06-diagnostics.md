# Diagnostics for editors and CI

`-check` type-checks without producing an output file. Add `--json` to get one JSON object per line on **stderr**. This is the interface an editor or CI job should consume; the human-readable renderer is for terminals.

```cmd
siu file.siu -check --json
```

## Shape

```json
{"schema_version":1,"severity":"error","phase":"compile","code":"SIU-E0405","message":"...","primary":{"file":"file.siu","line":12,"column":9,"end_line":12,"end_column":17,"label":"this call is not available on the native backend"},"secondary":[],"help":"...","notes":[],"trace":[],"extra":{}}
```

Fields:

| Field | Meaning |
|---|---|
| `schema_version` | Currently `1`. |
| `severity` | `error` or `warning`. |
| `phase` | Compiler phase that produced it: `lex`, `parse`, `resolve`, `compile`, `runtime`, `io`, `cli`, `bytecode`, `internal`. |
| `code` | Stable diagnostic ID, e.g. `SIU-E0101`. |
| `message` | One-line summary. |
| `primary` | The main span: `file`, 1-based `line` / `column`, `end_line` / `end_column`, `label`. |
| `secondary` | Additional spans, same shape. Always an array, may be empty. |
| `help` | Suggested fix; may be `null`. |
| `notes` | Up to three extra strings. Always an array. |
| `trace` | Call frames with `function`, `file`, `line`, `column`. |
| `extra` | Backend-specific object; may be empty. |

Tabs and wide characters are handled by the text renderer; treat columns as code-point columns.

## Contract

- One JSON object per line, no wrapping array.
- Diagnostics go to stderr; program output stays on stdout.
- `--no-warn` hides warnings.
- `--max-errors=N` stops after `N` errors.
- Exit code stays `65` for compile errors, even when `--json` is on.

The VS Code extension in `vscode-siu/` is syntax-only today. A minimal LSP can map these fields straight to `textDocument/publishDiagnostics`.
