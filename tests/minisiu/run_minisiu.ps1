# run_minisiu.ps1 - stage0(C) 与 minisiu(stage1) 行为等价对比
# 用法: powershell -ExecutionPolicy Bypass -File tests\minisiu\run_minisiu.ps1
$ErrorActionPreference = "Continue"
$root = "D:\Siu"
$exe  = Join-Path $root "build\siu.exe"
$minisiu = Join-Path $root "tests\minisiu\minisiu.siu"
$corpusDir = Join-Path $root "tests\minisiu\corpus"
$refDir = Join-Path $root "build\minisiu\ref"
$st1Dir = Join-Path $root "build\minisiu\st1"
New-Item -ItemType Directory -Force $refDir | Out-Null
New-Item -ItemType Directory -Force $st1Dir | Out-Null

$corpus = @("hello","closure","loop","bits","import","error_div0")

function Run-Capture($argList) {
  $out = Join-Path $env:TEMP ("siu_" + [System.IO.Path]::GetRandomFileName() + ".txt")
  $err = Join-Path $env:TEMP ("siu_" + [System.IO.Path]::GetRandomFileName() + ".err")
  $p = Start-Process -FilePath $exe -ArgumentList $argList -NoNewWindow -Wait -PassThru `
        -RedirectStandardOutput $out -RedirectStandardError $err
  $stdout = (Get-Content $out -Raw -Encoding UTF8)
  $stderr = (Get-Content $err -Raw -Encoding UTF8)
  if ($null -eq $stdout) { $stdout = "" }
  if ($null -eq $stderr) { $stderr = "" }
  $code = ""
  if ($stderr -match "SIU-E\d+") { $code = $Matches[0] }
  Remove-Item $out,$err -Force -ErrorAction SilentlyContinue
  return @{ exit = $p.ExitCode; stdout = $stdout; stderr = $stderr; diag = $code }
}

$results = @()
foreach ($n in $corpus) {
  $src = Join-Path $corpusDir "$n.siu"
  $ref = Join-Path $refDir "$n.siuc"
  $st1 = Join-Path $st1Dir "$n.siuc"

  # stage0 产参考字节码
  & $exe build --emit=siuc --no-warn -o $ref $src 2>$null | Out-Null
  # minisiu 产字节码
  & $exe run $minisiu $src $st1 2>$null | Out-Null

  # 运行两份字节码
  $rRef = Run-Capture @("run","--bc",$ref)
  $rSt1 = Run-Capture @("run","--bc",$st1)

  # 逐字节比 stdout / 退出码 / 诊断码
  $outEq  = ($rRef.stdout -eq $rSt1.stdout)
  $exitEq = ($rRef.exit   -eq $rSt1.exit)
  $diagEq = ($rRef.diag   -eq $rSt1.diag)

  # 逐字节比 siuc
  $byteNote = ""
  if ((Test-Path $ref) -and (Test-Path $st1)) {
    $b1 = [System.IO.File]::ReadAllBytes($ref)
    $b2 = [System.IO.File]::ReadAllBytes($st1)
    if ($b1.Length -eq $b2.Length) {
      $d = 0
      for ($i=0; $i -lt $b1.Length; $i++) { if ($b1[$i] -ne $b2[$i]) { $d++ } }
      if ($d -eq 0) { $byteNote = "BYTE-IDENTICAL ($($b1.Length)B)" }
      else { $byteNote = "DIFF $d/$($b1.Length) bytes (whitelist: spans折叠/常量池顺序/header时间戳)" }
    } else {
      $byteNote = "DIFF length ref=$($b1.Length)B st1=$($b2.Length)B (whitelist: spans折叠/header/常量池顺序)"
    }
  } else { $byteNote = "siuc missing" }

  $ok = ($outEq -and $exitEq -and $diagEq)
  $results += [pscustomobject]@{
    case = $n
    exit_ref = $rRef.exit; exit_st1 = $rSt1.exit; exitEq = $exitEq
    diag_ref = $rRef.diag; diag_st1 = $rSt1.diag; diagEq = $diagEq
    stdoutEq = $outEq
    bytes = $byteNote
    PASS = $ok
  }
}

Write-Host ""
Write-Host "================ minisiu stage1 行为等价对比 ================"
$results | Format-Table -AutoSize | Out-String | Write-Host

# stdout 内容快照
Write-Host "---------------- stdout 快照 (stage0 vs minisiu) ----------------"
foreach ($n in $corpus) {
  $ref = Join-Path $refDir "$n.siuc"; $st1 = Join-Path $st1Dir "$n.siuc"
  $rRef = Run-Capture @("run","--bc",$ref); $rSt1 = Run-Capture @("run","--bc",$st1)
  Write-Host "[$n] exit ref=$($rRef.exit) st1=$($rSt1.exit) diag ref=$($rRef.diag) st1=$($rSt1.diag)"
  Write-Host "  stdout ref: " + $rRef.stdout.Trim()
  Write-Host "  stdout st1: " + $rSt1.stdout.Trim()
}

$passCount = ($results | Where-Object { $_.PASS }).Count
Write-Host ""
Write-Host "PASS: $passCount / $($results.Count)"
