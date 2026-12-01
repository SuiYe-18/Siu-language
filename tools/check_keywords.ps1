# check_keywords.ps1 - 关键字预算门禁（docs/02 §1、docs/06 G1 第 6 条）
# 规则：不手写 13 这个常量。用两个独立来源交叉计数：
#   A) src\lexer.c 的 KW_TABLE 逐行真实计数（排除 docs/02 §1 明示的 6 个保留字 true/false/nil/and/or/not）
#   B) docs\02 §1「关键字」表的表格行数
# 断言：A == B；A == 13；A <= 30（预算）；无重复词/重复 kind；位运算符与 144-146 库函数名不得进表；
#       6 个保留字必须在 KW_TABLE 里但不得出现在关键字表。
# 退出码：0 全通过；1 任一项失败。

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$lexer = Join-Path $root 'src\lexer.c'
$doc = Join-Path $root 'docs\02-语言规范.md'
$budget = 30
$expect = 13
$reserved = @('true', 'false', 'nil', 'and', 'or', 'not')

foreach ($f in @($lexer, $doc)) {
    if (-not (Test-Path -LiteralPath $f)) { Write-Output "KEYWORDS: FAIL (missing $f)"; exit 1 }
}

$enc = New-Object Text.UTF8Encoding($false)
$lines = [IO.File]::ReadAllLines($lexer, $enc)

$start = -1; $end = -1
for ($i = 0; $i -lt $lines.Count; $i++) {
    if ($start -lt 0 -and $lines[$i] -match 'KW_TABLE\s*\[\s*\]\s*=\s*\{') { $start = $i }
    elseif ($start -ge 0 -and $lines[$i] -match '^\s*\}\s*;') { $end = $i; break }
}
if ($start -lt 0 -or $end -lt 0) { Write-Output 'KEYWORDS: FAIL (KW_TABLE not located)'; exit 1 }

$tableWords = @(); $tableKinds = @()
for ($i = $start + 1; $i -lt $end; $i++) {
    $line = $lines[$i]
    if ($line -match '^\s*//' -or $line.Trim() -eq '') { continue }
    if ($line -match '\{\s*"([^"]+)"\s*,\s*\d+\s*,\s*(TK_[A-Z0-9_]+)\s*\}') {
        $tableWords += $Matches[1]
        $tableKinds += $Matches[2]
    }
}

# A) 代码侧关键字 = KW_TABLE 去掉 6 个保留字
$codeKw = @($tableWords | Where-Object { $reserved -notcontains $_ })

# B) 文档侧关键字 = docs/02 §1 表格行（| 1 | `let` | ...）
$docLines = [IO.File]::ReadAllLines($doc, $enc)
$docKw = @()
for ($i = 0; $i -lt $docLines.Count; $i++) {
    if ($docLines[$i] -match '##\s*1\.\s*关键字') {
        for ($j = $i + 1; $j -lt [Math]::Min($i + 30, $docLines.Count); $j++) {
            if ($docLines[$j] -match '^\|\s*(\d+)\s*\|\s*`([a-z_]+)`\s*\|') {
                $docKw += $Matches[2]
            } elseif ($docKw.Count -gt 0) { break }
        }
        break
    }
}

$ok = $true
$ev = @()
$ev += "code=$($codeKw.Count)"
$ev += "doc=$($docKw.Count)"
$ev += "table_rows=$($tableWords.Count)"

if ($codeKw.Count -eq $expect) { $ev += 'count=13' } else { $ok = $false; $ev += "count=$($codeKw.Count) (expect $expect)" }
if ($codeKw.Count -le $budget) { $ev += 'budget<=30' } else { $ok = $false; $ev += "over budget($budget)" }
if ($codeKw.Count -eq $docKw.Count) { $ev += 'doc==code' } else { $ok = $false; $ev += 'doc/code mismatch' }

$diff = @(Compare-Object -ReferenceObject $codeKw -DifferenceObject $docKw)
if ($diff.Count -eq 0) { $ev += 'doc-list-identical' } else { $ok = $false; $ev += ('diff=' + (($diff | ForEach-Object { "$($_.InputObject)" }) -join ',')) }

$dupW = @($tableWords | Group-Object | Where-Object { $_.Count -gt 1 })
$dupK = @($tableKinds | Group-Object | Where-Object { $_.Count -gt 1 })
if ($dupW.Count -eq 0) { $ev += 'words-unique' } else { $ok = $false; $ev += 'dup-word' }
if ($dupK.Count -eq 0) { $ev += 'kinds-unique' } else { $ok = $false; $ev += 'dup-kind' }

$missingReserved = @($reserved | Where-Object { $tableWords -notcontains $_ })
if ($missingReserved.Count -eq 0) { $ev += 'reserved-present(6)' } else { $ok = $false; $ev += ('reserved-missing=' + ($missingReserved -join ',')) }

$forbidden = @('&', '|', '^', '~', '<<', '>>', 'write_bytes', 'ord', 'chr')
$hit = @($tableWords | Where-Object { $forbidden -contains $_ })
if ($hit.Count -eq 0) { $ev += 'no-operator-or-stdlib-in-table' } else { $ok = $false; $ev += ('forbidden=' + ($hit -join ',')) }

$ev += ('words=' + ($codeKw -join ' '))

if ($ok) {
    Write-Output ("KEYWORDS: " + $codeKw.Count + "/" + $budget + " PASS (" + ($ev -join ' / ') + ")")
    exit 0
}
Write-Output ("KEYWORDS: FAIL (" + ($ev -join ' / ') + ")")
exit 1
