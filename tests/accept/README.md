# tests\accept

The fixed input set for the native gate. These files are byte-sensitive: each
one is built with `--emit=native`, run, and compared against a captured
reference. Do not edit them; changing one byte invalidates the reference.

```
hello  ifelse  vars  t_add  t_sub  t_div  t_mod  t_mod2
t_concat  t_int  t_flt  t_vars  whileloop  recursion
bad_type  stack_error  forloop  closure  listmap  jsonrw
imports  os_run  mathstr  net_urlencode  net_loopback
```

`bad_type` and `stack_error` are negative tests: they must fail with exit code
65 and 70. `net_loopback` only talks to 127.0.0.1 (no internet needed); the
acceptance runner runs every case under the VM, so `net` is fair game there. `imports.siu` reads `lib/mathx.siu`, so keep that folder beside it.

Run the gate from the repository root:

```bat
powershell -ExecutionPolicy Bypass -File build\nativecore\v7\gate.ps1
```
