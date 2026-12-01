# perf_run.ps1 — 性能基线（修正版 v2）
#  - StreamWriter 生成大文件
#  - 热态 3 次取中位数
#  - build/run 分开计时
#  - 用 & 直接调用（避免 Start-Process ~700ms 开销）
$ErrorActionPreference = 'Continue'
$siu = 'D:\Siu\build\siu.exe'
$work = 'D:\Siu\build\perf'
New-Item -ItemType Directory -Force -Path $work | Out-Null

function Gen-Println([int]$n, [string]$path) {
    $fs = [System.IO.File]::Create($path)
    $sw = New-Object System.IO.StreamWriter($fs, (New-Object System.Text.UTF8Encoding($false)))
    for ($i=0; $i -lt $n; $i++) { $sw.WriteLine("println($i)") }
    $sw.Close(); $fs.Close()
}

function Med3([scriptblock]$sb) {
    $times = @()
    for ($r=0; $r -lt 3; $r++) {
        $t = Measure-Command { & $sb 2>$null | Out-Null }
        $times += $t.TotalMilliseconds
    }
    return ($times | Sort-Object)[1]
}

$log = New-Object System.Text.StringBuilder
[void]$log.AppendLine("# perf run (corrected v2)")
[void]$log.AppendLine("# exe: $siu")
[void]$log.AppendLine("# date: $(Get-Date -Format o)")
[void]$log.AppendLine("# method: StreamWriter gen, & direct call, warm 3x median, --no-warn")
[void]$log.AppendLine("")

Write-Host 'warmup...'
& $siu run D:\Siu\examples\hello.siu --no-warn 2>$null | Out-Null

foreach ($n in @(1000, 100000, 1000000)) {
    $src = Join-Path $work "perf_$n.siu"
    $siuc = Join-Path $work "perf_$n.siuc"
    Write-Host "generating $n println lines..."
    $genSw = [System.Diagnostics.Stopwatch]::StartNew()
    Gen-Println $n $src
    $genSw.Stop()
    $srcSize = (Get-Item $src).Length

    if (Test-Path $siuc) { Remove-Item $siuc -Force }
    & $siu build $src -o $siuc --no-warn 2>$null | Out-Null
    $buildMed = Med3 {
        if (Test-Path $siuc) { Remove-Item $siuc -Force }
        & $siu build $src -o $siuc --no-warn
    }
    if (Test-Path $siuc) {
        $runMed = Med3 { & $siu run --bc $siuc --no-warn }
    } else {
        $runMed = -1
    }
    [void]$log.AppendLine("LINES $n (src=$srcSize bytes, gen=$([math]::Round($genSw.Elapsed.TotalMilliseconds)) ms)")
    [void]$log.AppendLine("  build median: $([math]::Round($buildMed,1)) ms")
    [void]$log.AppendLine("  run   median: $([math]::Round($runMed,1)) ms")
    [void]$log.AppendLine("  TOTAL:        $([math]::Round($buildMed + $runMed,1)) ms")
    [void]$log.AppendLine("")
    Write-Host ("  {0} lines: build={1}ms run={2}ms" -f $n, [math]::Round($buildMed), [math]::Round($runMed))
}

function Write-Siu([string]$name, [string]$text) {
    $p = Join-Path $work $name
    [System.IO.File]::WriteAllText($p, $text, (New-Object System.Text.UTF8Encoding($false)))
    return $p
}

$cases = @(
    @{ Name='list_1m'; Src=@'
import list
let xs = []
for i in range(0, 1000000) {
    list.push(xs, i)
}
println("len=" .. str(list.len(xs)))
'@ },
    @{ Name='map_100k'; Src=@'
import map
let m = {}
for i in range(0, 100000) {
    m["k" .. str(i)] = i
}
println("len=" .. str(map.len(m)))
println("has50000=" .. str(map.has(m, "k50000")))
'@ },
    @{ Name='fib32'; Src=@'
fn fib(n) {
    if n < 2 { return n }
    return fib(n-1) + fib(n-2)
}
println("fib(32)=" .. str(fib(32)))
'@ },
    @{ Name='loop_1m'; Src=@'
let x = 0
for i in range(0, 1000000) {
    x = x + 1
}
println(x)
'@ }
)

foreach ($c in $cases) {
    $src = Write-Siu ($c.Name + '.siu') $c.Src
    $siuc = Join-Path $work ($c.Name + '.siuc')
    if (Test-Path $siuc) { Remove-Item $siuc -Force }
    $wb = Measure-Command { & $siu build $src -o $siuc --no-warn 2>$null | Out-Null }
    $rb = Measure-Command { & $siu run --bc $siuc --no-warn 2>$null | Out-Null }
    $rbOut = & $siu run --bc $siuc --no-warn 2>$null
    [void]$log.AppendLine("DATA $($c.Name): build=$([math]::Round($wb.TotalMilliseconds,1))ms run=$([math]::Round($rb.TotalMilliseconds,1))ms out='$rbOut'")
    Write-Host ("$($c.Name): build={0}ms run={1}ms out='{2}'" -f [math]::Round($wb.TotalMilliseconds), [math]::Round($rb.TotalMilliseconds), $rbOut)
}

[System.IO.File]::WriteAllText('D:\Siu\build\perf_run.txt', $log.ToString(), (New-Object System.Text.UTF8Encoding($false)))
Write-Host 'PERF DONE'
