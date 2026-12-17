# Native ELF standard-library coverage

Registry: Siu 0.2.1, 175 functions, 4 constants.

A function is **named** when the native dispatcher has a branch for it. Named is not the same as verified: examples and acceptance tests are the behavioural gate. Anything not named fails with `SIU-E0405` under `--pc=elf`.

| Module | Listed | Named | Missing |
| --- | ---: | ---: | --- |
| `diag` | 2 | 2 | — |
| `env` | 4 | 4 | — |
| `fmt` | 5 | 5 | — |
| `fs` | 14 | 14 | — |
| `global` | 12 | 12 | — |
| `hash` | 6 | 6 | — |
| `io` | 4 | 4 | — |
| `json` | 3 | 3 | — |
| `list` | 20 | 20 | — |
| `map` | 10 | 10 | — |
| `math` | 20 | 20 | — |
| `net` | 26 | 0 | `download`, `get`, `headers`, `post`, `post_json`, `request`, `set_insecure`, `set_proxy`, `set_timeout`, `status`, `tcp_accept`, `tcp_close`, `tcp_connect`, `tcp_listen`, `tcp_ping`, `tcp_recv`, `tcp_send`, `udp_bind`, `udp_close`, `udp_recvfrom`, `udp_sendto`, `url_encode`, `ws_close`, `ws_connect`, `ws_recv`, `ws_send` |
| `os` | 5 | 5 | — |
| `path` | 7 | 7 | — |
| `rand` | 5 | 5 | — |
| `re` | 4 | 4 | — |
| `str` | 20 | 20 | — |
| `test` | 3 | 3 | — |
| `time` | 5 | 5 | — |

Total missing: **26**.

Regenerate with `./scripts/native-stdlib-audit.py --write docs/native-coverage.md`.
