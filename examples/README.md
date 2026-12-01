# examples

Two kinds of files live in this folder. Both are real Siu source; they differ in what they are for.

## 1. Acceptance inputs

These 23 files are the input set for `build/nativecore/v7/gate.ps1`. Each one is built with `--emit=native`, run, and compared byte for byte against a captured reference in `build/nativecore/v7/ctr/`.

Do not edit them. Changing a byte in here invalidates the reference output and the gate stops meaning anything.

```
hello  ifelse  vars  t_add  t_sub  t_div  t_mod  t_mod2
t_concat  t_int  t_flt  t_vars  whileloop  recursion
bad_type  stack_error  forloop  closure  listmap  jsonrw
imports  os_run  mathstr
```

`bad_type` and `stack_error` are negative tests: they are expected to fail, with exit code 65 and 70 respectively.

## 2. Examples

These are written to be read, not measured.

| File | What it shows | Builds native |
| --- | --- | --- |
| `fizzbuzz.siu` | `while`, `else if`, `str` | yes |
| `calc.siu` | arithmetic on ints, `fmt.fixed`, cross-type compare | yes |
| `jsonconfig.siu` | `json.parse` over `fs.read_text`, field access | yes |
| `wordfreq.siu` | `str.split`, `map.has/get/set`, `for k in map` | no |
| `csvsum.siu` | `fs.read_text`, `str.lines`, `str.split`, `int()` | no |
| `retry.siu` | `os.run` status object, `while`, `break` | no |
| `fibtimer.siu` | recursion plus `time.now_ms` | no |
| `filelist.siu` | `fs.list_dir`, `str.ends_with` | no |

`jsonconfig.siu` reads `config.json` from this folder.

The "no" entries are not broken code. They use standard library functions the native backend has not wired yet, so they need the bytecode route:

```bat
siu run examples\wordfreq.siu
```

Native backend coverage today: `print`/`len`/`str`/`int`/`float`/`range`/`type`/`assert`, plus most of `str`, `list`, `map`, `math`, `os`, `json`, `fs`, `fmt`. Still missing on the native route: `list.push`, `map.from_entries`, empty map literals `{}`, `str.lines`, `fs.list_dir`, and all of `time`, `rand`, `hash`, `re`, `env`, `path`.
