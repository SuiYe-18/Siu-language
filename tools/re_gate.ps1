# re_gate.ps1 - re module native/VM byte-for-byte comparison (raw stdout bytes + exit code)
# Usage: pwsh -NoProfile -File .\tools\re_gate.ps1
$ErrorActionPreference='Stop'
Set-Location (Split-Path $PSScriptRoot -Parent)
$work='build\re_gate'
New-Item -ItemType Directory -Force -Path $work | Out-Null

$siu=(Resolve-Path 'build\siu.exe').Path
$cases=@(
  @{ f='build\game_check\p_re.siu';  n='re1' },
  @{ f='build\game_check\p_re2.siu'; n='re2' },
  @{ f='build\game_check\p_re3.siu'; n='re3' }
)

function Run-Raw([string]$exe,[string[]]$argv,[string]$out,[string]$err,[int]$ms=60000){
  $psi=New-Object Diagnostics.ProcessStartInfo
  $psi.FileName=$exe
  $psi.Arguments=($argv -join ' ')
  $psi.UseShellExecute=$false
  $psi.RedirectStandardOutput=$true
  $psi.RedirectStandardError=$true
  $p=[Diagnostics.Process]::Start($psi)
  $so=$p.StandardOutput.BaseStream
  $se=$p.StandardError.BaseStream
  $ms1=New-Object IO.MemoryStream
  $ms2=New-Object IO.MemoryStream
  $t1=$so.CopyToAsync($ms1); $t2=$se.CopyToAsync($ms2)
  if(-not $p.WaitForExit($ms)){ try{$p.Kill()}catch{}; return @{code=-99; out=$null; err=$null} }
  [Threading.Tasks.Task]::WaitAll(@($t1,$t2))
  [IO.File]::WriteAllBytes($out,$ms1.ToArray())
  [IO.File]::WriteAllBytes($err,$ms2.ToArray())
  return @{code=$p.ExitCode; out=$ms1.ToArray(); err=$ms2.ToArray()}
}

$pass=0; $fail=0
foreach($c in $cases){
  $vout="$work\v_$($c.n).out"; $verr="$work\v_$($c.n).err"
  $nout="$work\n_$($c.n).out"; $nerr="$work\n_$($c.n).err"
  $v=Run-Raw $siu @('run',$c.f) $vout $verr
  & $siu build $c.f -o "$work\bin_$($c.n)" --emit=native | Out-Null
  $exe=Join-Path (Get-Location) "$work\bin_$($c.n).exe"
  if(-not (Test-Path $exe)){ Write-Host ("FAIL {0} native build failed" -f $c.n); $fail++; continue }
  $n=Run-Raw $exe @() $nout $nerr
  $same=($v.code -eq $n.code) -and [Linq.Enumerable]::SequenceEqual($v.out,$n.out)
  $size=(Get-Item $exe).Length
  if($same){ $pass++ } else { $fail++ }
  Write-Host ("{0} {1,-6} exit vm={2} nat={3}  stdout vm={4}B nat={5}B  exe={6}B" -f `
    $(if($same){'PASS'}else{'FAIL'}),$c.n,$v.code,$n.code,$v.out.Length,$n.out.Length,$size)
  if(-not $same -and $v.out.Length -eq $n.out.Length){
    for($i=0;$i -lt $v.out.Length;$i++){ if($v.out[$i] -ne $n.out[$i]){ Write-Host ("     first differing byte #{0}: vm={1} nat={2}" -f $i,$v.out[$i],$n.out[$i]); break } }
  }
}
Write-Host '-----'
Write-Host ("PASS={0} FAIL={1}" -f $pass,$fail)

# ---- Invalid patterns: exit code + byte-for-byte stdout + first stderr line ----
$tpl=[IO.File]::ReadAllText('build\game_check\tpl_err.siu')
$bad=@('(','(a','[a-','(?i)','a{3,1}','*x','a**','a*?','[z-a]','x{','x{a}','x{3','(?<n>a)','a{1001}')
$ep=0; $ef=0
foreach($pat in $bad){
  $tmp=Join-Path (Get-Location) "$work\e_tmp.siu"
  [IO.File]::WriteAllText($tmp,$tpl.Replace('PATTERN',$pat),(New-Object Text.UTF8Encoding($false)))
  $v=Run-Raw $siu @('run',$tmp) "$work\ev.out" "$work\ev.err"
  & $siu build $tmp -o "$work\e_bin" --emit=native 2>$null | Out-Null
  $exe=Join-Path (Get-Location) "$work\e_bin.exe"
  if(-not (Test-Path $exe)){ Write-Host ("FAIL err[{0}] native exe not produced" -f $pat); $ef++; continue }
  $n=Run-Raw $exe @() "$work\en.out" "$work\en.err"
  $vl=([Text.Encoding]::UTF8.GetString($v.err) -split "`n")[0].TrimEnd("`r")
  $nl=([Text.Encoding]::UTF8.GetString($n.err) -split "`n")[0].TrimEnd("`r")
  $ok=($v.code -eq $n.code) -and [Linq.Enumerable]::SequenceEqual($v.out,$n.out) -and ($vl -eq $nl)
  if($ok){ $ep++ } else { $ef++ }
  Write-Host ("{0} err[{1,-8}] exit vm={2} nat={3}  stderr first line match={4}" -f `
    $(if($ok){'PASS'}else{'FAIL'}),$pat,$v.code,$n.code,$(if($vl -eq $nl){'yes'}else{"no: vm=$vl / nat=$nl"}))
  Remove-Item $exe -ErrorAction SilentlyContinue
}
Write-Host '-----'
Write-Host ("ERR-CASE PASS={0} FAIL={1}" -f $ep,$ef)
if(($fail + $ef) -gt 0){ exit 1 }