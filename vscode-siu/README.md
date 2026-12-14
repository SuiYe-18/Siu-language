# Siu Language for VS Code

VSCode syntax extension bundled with the Siu compiler (`D:\Siu`): highlighting for `.siu` files, brackets/comments, and snippets.

## Features

- 13 keywords: `let fn if else while for in return break continue import export as`
- Reserved literals / logical words: `true false nil and or not`
- Bitwise operators: `& | ^ ~ << >>` (highlighted together with `+ - * / % .. == != < <= > >= !`)
- Numbers: decimal / hexadecimal / binary, underscore separators, floats and exponents
- Strings: single/double quotes, escapes (including `\u{XXXX}`), multiline strings
- Comments: `//`, `#`, `/* ... */`
- Built-in functions: `print println eprint eprintln len type str int float range assert error`
- Built-in module names: `math str list map io fs path json time rand env hash re os net ws audio input fmt test diag`
- Distinction between declaration names in `fn`/`let`/`for`, function calls, field access, and map keys
- Snippets: `fn` `fnx` `let` `if` `ife` `while` `forin` `import` `expfn` `map` `list`
- Comment toggling, automatic bracket closing, indentation rules

## Directory

```text
vscode-siu/
  package.json
  language-configuration.json
  syntaxes/siu.tmLanguage.json
  snippets/siu.json
  README.md
```

## Installation

### Option 1: VSIX

```powershell
code --install-extension D:\Siu\vscode-siu\siu-language-0.2.1.vsix
```

### Option 2: place directly in the extensions directory

Copy the entire `vscode-siu` folder to:

```text
%USERPROFILE%\.vscode\extensions\siu-language-0.2.1
```

Restart VSCode, open any `.siu` file, and the language mode in the lower-right corner should show `Siu`.

## Limits (no overclaiming)

- This is **TextMate syntax highlighting**, not a Language Server: no semantic analysis, go-to-definition, completion, or diagnostics.
- Module members (such as `str.split`, `math.sqrt`) are highlighted as ordinary properties; no per-method table is built.
- Lexical errors (invalid escapes, an identifier immediately following a number, etc.) are reported by `siu file.siu -check` and `siu file.siu`; the editor does not reimplement its own diagnostic set.
- Only `.siu` is registered currently; `.sgi` is a bytecode artifact and is not highlighted as source.
