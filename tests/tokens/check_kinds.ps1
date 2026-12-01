# check_kinds.ps1 -- assert `siu tokens --json`:
#   1) every kind in docs/08 1.10 appears at least once;
#   2) every JSONL line has the fixed field order kind,text,line,column,end_line,end_column,offset;
#   3) every line is valid JSON.
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File tests\tokens\check_kinds.ps1
#        override exe: $env:SIU_EXE=build\v_lex\siu.exe
$ErrorActionPreference = 'Continue'

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $here '..\..')).Path
$exe  = if ($env:SIU_EXE) { $env:SIU_EXE } else { Join-Path $root 'build\siu.exe' }
$file = Join-Path $here 'all_kinds.siu'

# Stable kind table from docs/08 1.10 (matches src/lexer.h TokenKind)
$expected = @(
    'EOF','ERROR','NEWLINE',
    'IDENT','INT','FLOAT','STR',
    'KW_LET','KW_FN','KW_IF','KW_ELSE','KW_WHILE','KW_FOR','KW_IN',
    'KW_RETURN','KW_BREAK','KW_CONTINUE','KW_IMPORT','KW_EXPORT','KW_AS',
    'LIT_TRUE','LIT_FALSE','LIT_NIL',
    'OP_AND','OP_OR','OP_NOT',
    'OP_PLUS','OP_MINUS','OP_STAR','OP_SLASH','OP_PERCENT','OP_DOTDOT',
    'OP_EQ','OP_NE','OP_LT','OP_LE','OP_GT','OP_GE',
    'OP_ASSIGN','OP_BANG',
    'PUNC_LPAREN','PUNC_RPAREN','PUNC_LBRACKET','PUNC_RBRACKET',
    'PUNC_LBRACE','PUNC_RBRACE',
    'PUNC_COMMA','PUNC_SEMI','PUNC_COLON','PUNC_DOT',
    'BITAND','BITOR','BXOR','BNOT','SHL','SHR'
)

# Fixed-order JSONL line: kind,text,line,column,end_line,end_column,offset
$rx = '^\{"kind":"[^"]*","text":"(?:\\.|[^"\\])*","line":-?\d+,"column":-?\d+,"end_line":-?\d+,"end_column":-?\d+,"offset":-?\d+\}$'

$out = & $exe tokens $file --json 2>$null

$kinds = @{}
$bad   = 0
$n     = 0
foreach ($line in $out) {
    if ([string]::IsNullOrEmpty($line)) { continue }
    $n++
    if ($line -notmatch $rx) {
        $bad++
        Write-Host "BADLINE: $line"
        continue
    }
    try {
        $o = $line | ConvertFrom-Json
        $kinds[$o.kind] = $true
    } catch {
        $bad++
        Write-Host "BADJSON: $line"
    }
}

$missing = @($expected | Where-Object { -not $kinds.ContainsKey($_) })
$extra   = @($kinds.Keys | Where-Object { $expected -notcontains $_ })

# 额外：<< >> 必须各占 2 个字符宽度（column 差 = 2）
$shlTok = $null; $shrTok = $null
foreach ($line in $out) {
    if ([string]::IsNullOrEmpty($line)) { continue }
    try { $o = $line | ConvertFrom-Json } catch { continue }
    if ($o.kind -eq 'SHL') { $shlTok = $o }
    if ($o.kind -eq 'SHR') { $shrTok = $o }
}
$widthBad = @()
if ($null -eq $shlTok) { $widthBad += 'SHL missing' }
elseif ($shlTok.text -ne '<<' -or ($shlTok.end_column - $shlTok.column) -ne 2) { $widthBad += "SHL width bad text='$($shlTok.text)' col=$($shlTok.column) end=$($shlTok.end_column)" }
if ($null -eq $shrTok) { $widthBad += 'SHR missing' }
elseif ($shrTok.text -ne '>>' -or ($shrTok.end_column - $shrTok.column) -ne 2) { $widthBad += "SHR width bad text='$($shrTok.text)' col=$($shrTok.column) end=$($shrTok.end_column)" }

if ($bad -ne 0 -or $missing.Count -ne 0 -or $widthBad.Count -ne 0) {
    Write-Host "FAIL badlines=$bad missing=[$($missing -join ', ')] extra=[$($extra -join ', ')] width=[$($widthBad -join '; ')]"
    exit 1
}
Write-Host ("TOKENS: {0}/{1} KINDS OK (SHL/SHR width=2 verified)" -f $n, $expected.Count)
exit 0
