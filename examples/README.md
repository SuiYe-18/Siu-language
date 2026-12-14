# examples

Twelve runnable Siu sources. Every file here compiles on both the VM and the
native backend, and the outputs match byte for byte (except the timer line in
`fibtimer.siu`, which is wall-clock dependent).

| File | What it shows | Native |
| --- | --- | --- |
| `tour.siu` | `str`, `fmt`, `list.all/any/each`, `fs`, `json` | yes |
| `fizzbuzz.siu` | function with early return, `while`, `%` | yes |
| `calc.siu` | float arithmetic, quantities, `fmt.fixed` | yes |
| `jsonconfig.siu` | `fs.read_text`, `json.parse`, list iteration | yes |
| `wordfreq.siu` | `str.split`, map insert/update, top word | yes |
| `csvsum.siu` | CSV lines, `int()`, min/max/mean | yes |
| `retry.siu` | bounded retry, backoff calculation, `break` | yes |
| `fibtimer.siu` | iterative Fibonacci plus `time.now_ms` | yes |
| `filelist.siu` | `fs.list_dir`, `str.ends_with` | yes |
| `matrix.siu` | nested lists, row sums, diagonal trace | yes |
| `bank.siu` | map ledger, deposits and withdrawals | yes |
| `logscan.siu` | `str.lines`, `str.starts_with`, level counts | yes |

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

The fixed 23-file acceptance gate no longer lives here. It moved to
`tests\accept\`, where the inputs can stay byte-exact without being mixed into
the example set.
