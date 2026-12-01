# gen_limits.ps1 - generate compiler limit/performance cases to build\gen\
$ErrorActionPreference = 'Stop'
$root = 'D:\Siu'
$gen = Join-Path $root 'build\gen'
New-Item -ItemType Directory -Force $gen | Out-Null
$utf8 = New-Object System.Text.UTF8Encoding($false)

# E0401: 66000 lets in one function (limit 65535)
$p = Join-Path $gen 'E0401.siu'
$sw = New-Object System.IO.StreamWriter([System.IO.File]::Open($p, [System.IO.FileMode]::Create), $utf8)
for ($i=0; $i -lt 66000; $i++) { $sw.WriteLine("let v$i = $i") }
$sw.WriteLine('print(v0)'); $sw.Close()

# E0402: 1,100,000 distinct integer constants
$p = Join-Path $gen 'E0402.siu'
$sw = New-Object System.IO.StreamWriter([System.IO.File]::Open($p, [System.IO.FileMode]::Create), $utf8)
$sw.Write('let xs = [')
for ($i=1; $i -le 1100000; $i++) { if ($i -gt 1) { $sw.Write(',') }; $sw.Write($i) }
$sw.WriteLine(']'); $sw.WriteLine('print(len(xs))'); $sw.Close()

# E0403: 1,100,000 statements
$p = Join-Path $gen 'E0403.siu'
$sw = New-Object System.IO.StreamWriter([System.IO.File]::Open($p, [System.IO.FileMode]::Create), $utf8)
$sw.WriteLine('let x = 0')
for ($i=0; $i -lt 1100000; $i++) { $sw.WriteLine('x = x + 1') }
$sw.WriteLine('print(x)'); $sw.Close()

# PERF: 100,000 statements (baseline 238ms)
$p = Join-Path $gen 'perf100k.siu'
$sw = New-Object System.IO.StreamWriter([System.IO.File]::Open($p, [System.IO.FileMode]::Create), $utf8)
$sw.WriteLine('let x = 0')
for ($i=0; $i -lt 100000; $i++) { $sw.WriteLine('x = x + 1') }
$sw.WriteLine('print(x)'); $sw.Close()

# PERF: 1,000,000 lines
$p = Join-Path $gen 'perf1m.siu'
$sw = New-Object System.IO.StreamWriter([System.IO.File]::Open($p, [System.IO.FileMode]::Create), $utf8)
$sw.WriteLine('let x = 0')
for ($i=0; $i -lt 1000000; $i++) { $sw.WriteLine('x = x + 1') }
$sw.WriteLine('print(x)'); $sw.Close()

# deep nesting: 300-level expression
$p = Join-Path $gen 'deep300.siu'
$sw = New-Object System.IO.StreamWriter([System.IO.File]::Open($p, [System.IO.FileMode]::Create), $utf8)
$expr = '1'
for ($i=0; $i -lt 300; $i++) { $expr = "($expr + 1)" }
$sw.WriteLine("let r = $expr"); $sw.WriteLine('print(r)'); $sw.Close()

# 200 nested functions
$p = Join-Path $gen 'closure200.siu'
$sw = New-Object System.IO.StreamWriter([System.IO.File]::Open($p, [System.IO.FileMode]::Create), $utf8)
$sw.WriteLine('fn f0() { return 1 }')
for ($i=1; $i -lt 200; $i++) {
  $sw.WriteLine("fn f$i() { let c = f$($i-1)(); return c + 1 }")
}
$sw.WriteLine('let g = f199()'); $sw.WriteLine('print(g)'); $sw.Close()

# 5000 lets in same scope
$p = Join-Path $gen 'lets5000.siu'
$sw = New-Object System.IO.StreamWriter([System.IO.File]::Open($p, [System.IO.FileMode]::Create), $utf8)
for ($i=0; $i -lt 5000; $i++) { $sw.WriteLine("let v$i = $i") }
$sw.WriteLine('print(v4999)'); $sw.Close()

Write-Host "gen_limits: wrote to $gen"
Get-ChildItem $gen | ForEach-Object { Write-Host ("  {0}  {1:N0} bytes" -f $_.Name, $_.Length) }
