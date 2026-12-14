# examples

Two kinds of files live here. Both are real Siu source.

## 1. Acceptance inputs

These 23 files are the fixed input set for the native gate. Each one is built,
run, and compared against a captured reference. Do not edit them: changing a
byte invalidates the reference.

```
hello  ifelse  vars  t_add  t_sub  t_div  t_mod  t_mod2
t_concat  t_int  t_flt  t_vars  whileloop  recursion
bad_type  stack_error  forloop  closure  listmap  jsonrw
imports  os_run  mathstr
```

`bad_type` and `stack_error` are negative tests. They are expected to fail,
with exit code 65 and 70 respectively.

`imports.siu` reads `lib/mathx.siu`, so keep that folder beside it.

## 2. Runnable examples

| File | What it shows | Native |
| --- | --- | --- |
| `tour.siu` | 0.2.1 tour: `str`, `fmt`, `list.all/any/each`, `fs`, `json` | yes |
| `fizzbuzz.siu` | `while`, `else if`, `str` | yes |
| `calc.siu` | int/float arithmetic, `fmt.fixed`, cross-type compare | yes |
| `jsonconfig.siu` | `fs.read_text`, `json.parse`, field access | yes |
| `wordfreq.siu` | `str.split`, map insert/update, `for k in map` | yes |
| `csvsum.siu` | `fs.read_text`, `str.lines`, `str.split`, `int()` | yes |
| `retry.siu` | `os.run`, status object, `while`, `break` | yes |
| `fibtimer.siu` | recursion plus `time.now_ms` | yes |
| `filelist.siu` | `fs.list_dir`, `str.ends_with` | yes |

`jsonconfig.siu` reads `config.json`; `csvsum.siu` reads `data.csv`.

Run one on the VM:

```bat
siu examples\tour.siu
```

Build one as a native PE:

```bat
siu examples\tour.siu -o tour --pc=nat
dists\tour\dist\tour.exe
```

The native backend is the default target for examples that do not need the
handful of functions still listed in `docs\04-usage.md`. If a build fails with
`SIU-E0405`, the message names the missing function; plain `siu` still runs it
through the VM.
