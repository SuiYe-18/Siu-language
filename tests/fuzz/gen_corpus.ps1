# gen_corpus.ps1 — 生成 fuzz 语料（确定性，可重复运行）
# 输出：tests\fuzz\corpus\{raw,siuc,siu}\*
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path   # tests\fuzz
$corpus = Join-Path $root 'corpus'
$rawDir = Join-Path $corpus 'raw'
$siucDir = Join-Path $corpus 'siuc'
$siuDir = Join-Path $corpus 'siu'
foreach ($d in $rawDir,$siucDir,$siuDir) {
    if (Test-Path $d) { Remove-Item "$d\*" -Force -ErrorAction SilentlyContinue }
    New-Item -ItemType Directory -Force -Path $d | Out-Null
}

# ---------- CRC32 (poly 0xEDB88320) ----------
$script:crcTable = New-Object 'uint32[]' 256
$poly = [uint32]3988268064
for ($i = 0; $i -lt 256; $i++) {
    $c = [uint32]$i
    for ($k = 0; $k -lt 8; $k++) {
        if ($c -band 1) { $c = [uint32]($poly -bxor ($c -shr 1)) } else { $c = [uint32]($c -shr 1) }
    }
    $script:crcTable[$i] = $c
}
function Get-Crc32([byte[]]$data) {
    $c = [uint32]::MaxValue
    foreach ($b in $data) {
        $idx = [byte](($c -bxor $b) -band 0xFF)
        $c = [uint32]($script:crcTable[$idx] -bxor ($c -shr 8))
    }
    return [uint32]($c -bxor [uint32]::MaxValue)
}

function Save-Bytes([byte[]]$bytes, [string]$path) {
    [System.IO.File]::WriteAllBytes($path, $bytes)
}
function Save-Siu([string]$name, [string]$text) {
    [System.IO.File]::WriteAllText((Join-Path $siuDir $name), $text, (New-Object System.Text.UTF8Encoding($false)))
}

# 构造一个 siuc：header + payload + CRC
function Build-Siuc([string]$headerJson, [string]$payloadJson, [uint16]$flags) {
    if (-not $PSBoundParameters.ContainsKey('flags')) { $flags = 0 }
    $h = [System.Text.Encoding]::UTF8.GetBytes($headerJson)
    $p = [System.Text.Encoding]::UTF8.GetBytes($payloadJson)
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    $bw.Write([byte[]](0x53,0x49,0x55,0x43))   # "SIUC"
    $bw.Write([uint16]1)
    $bw.Write([uint16]$flags)
    $bw.Write([uint32]$h.Length)
    $bw.Write($h)
    $bw.Write([uint32]$p.Length)
    $bw.Write($p)
    $pre = $ms.ToArray()
    $bw.Write([uint32](Get-Crc32 $pre))
    $bw.Flush()
    return ,$ms.ToArray()
}

# ---------- 读取基线 hello.siuc，供变异 ----------
$basePath = 'D:\Siu\build\hello.siuc'
if (-not (Test-Path $basePath)) { throw "missing baseline $basePath" }
$base = [System.IO.File]::ReadAllBytes($basePath)
$baseHlen = [BitConverter]::ToUInt32($base, 8)
$basePlen = [BitConverter]::ToUInt32($base, 12 + $baseHlen)
Write-Host ("base hlen={0} plen={1}" -f $baseHlen, $basePlen)

function Patch-Bytes([byte[]]$src, [int]$off, [byte[]]$new) {
    $c = $src.Clone()
    [Array]::Copy($new, 0, $c, $off, $new.Length)
    return ,$c
}
function Replace-U32([byte[]]$src, [int]$off, [uint32]$v) {
    return ,(Patch-Bytes $src $off ([BitConverter]::GetBytes($v)))
}

# ============================================================
# A) 随机字节文件 30 个
# ============================================================
$rng = New-Object System.Random 20261108
$lengths = @(1, 4, 64, 1024, 65536)
function New-RawBytes([int]$len, [int]$theme, [System.Random]$r) {
    $b = New-Object byte[] $len
    switch ($theme) {
        0 { for ($i=0;$i -lt $len;$i++){ $b[$i]=0 } }
        1 { for ($i=0;$i -lt $len;$i++){ $b[$i]=0xFF } }
        2 { $r.NextBytes($b) }
        3 {
            for ($i=0;$i -lt $len;$i++){
                $pick = $r.Next(6)
                if ($pick -lt 3) { $b[$i] = 0xE0 }
                elseif ($pick -lt 5) { $b[$i] = 0xC0 }
                else { $b[$i] = 0xF0 }
            }
        }
        4 { for ($i=0;$i -lt $len;$i++){ $b[$i] = [byte](32 + $r.Next(94)) } }
        5 {
            for ($i=0;$i -lt $len;$i++){
                $pick = $r.Next(10)
                if ($pick -lt 2) { $b[$i]=0 }
                elseif ($pick -lt 4) { $b[$i]=0xFF }
                elseif ($pick -lt 6) { $b[$i]=0xE4 }
                else { $b[$i] = [byte]$r.Next(256) }
            }
        }
    }
    return ,$b
}
$ri = 0
foreach ($L in $lengths) {
    for ($t = 0; $t -lt 6; $t++) {
        $ri++
        $bytes = New-RawBytes $L $t $rng
        $name = ('raw_{0:d2}_L{1}_t{2}.bin' -f $ri, $L, $t)
        Save-Bytes $bytes (Join-Path $rawDir $name)
    }
}
Write-Host "raw files: $ri"

# ============================================================
# B) 结构畸形 .siuc 20 个
# ============================================================
$HDR = '{"format":"siuc","version":1,"entry":"main"}'
$P_BASE = '{"spans":[],"protos":[{"name":"main","arity":0,"nlocals":0,"max_stack":1,"code":[{"op":35,"arg":-1,"span":-1}]}],"modules":[{"path":"a.siu","name":"main","proto":0,"is_entry":true}]}'

# B01 魔数错
Save-Bytes (Patch-Bytes $base 0 ([byte[]](0x58,0x58,0x58,0x58))) (Join-Path $siucDir 's01_bad_magic.siuc')
# B02 版本=2
Save-Bytes (Patch-Bytes $base 4 ([BitConverter]::GetBytes([uint16]2))) (Join-Path $siucDir 's02_version2.siuc')
# B03 header_len 巨大
Save-Bytes (Replace-U32 $base 8 0x7FFFFFFF) (Join-Path $siucDir 's03_huge_hdrlen.siuc')
# B04 payload_len = 0
Save-Bytes (Build-Siuc $HDR '{}') (Join-Path $siucDir 's04_zero_payload.siuc')
# B05 payload_len 超 256MiB（字段写 256MiB+1）
Save-Bytes (Replace-U32 $base (12 + $baseHlen) ([uint32]268435457)) (Join-Path $siucDir 's05_huge_payload.siuc')
# B06 CRC 错：翻转 payload 第一字节
$c = $base.Clone()
$pOff = 12 + 4 + $baseHlen
$c[$pOff] = $c[$pOff] -bxor 0xFF
Save-Bytes $c (Join-Path $siucDir 's06_bad_crc.siuc')
# B07 header JSON 截断
Save-Bytes (Build-Siuc '{"format":"siuc","version":1,"entr' '{"spans":[],"protos":[],"modules":[]}') (Join-Path $siucDir 's07_truncated_json.siuc')
# B08 缺 protos 字段
Save-Bytes (Build-Siuc $HDR '{"spans":[],"modules":[]}') (Join-Path $siucDir 's08_no_protos.siuc')
# B09 opcode 99
$p09 = '{"spans":[],"protos":[{"name":"main","arity":0,"nlocals":0,"max_stack":1,"code":[{"op":99,"arg":-1,"span":-1}]}],"modules":[{"path":"a.siu","name":"main","proto":0,"is_entry":true}]}'
Save-Bytes (Build-Siuc $HDR $p09) (Join-Path $siucDir 's09_opcode99.siuc')
# B10 跳转越界
$p10 = '{"spans":[],"protos":[{"name":"main","arity":0,"nlocals":0,"max_stack":1,"code":[{"op":30,"arg":9999,"span":-1},{"op":35,"arg":-1,"span":-1}]}],"modules":[{"path":"a.siu","name":"main","proto":0,"is_entry":true}]}'
Save-Bytes (Build-Siuc $HDR $p10) (Join-Path $siucDir 's10_jump_oob.siuc')
# B11 常量下标越界
$p11 = '{"spans":[],"protos":[{"name":"main","arity":0,"nlocals":0,"max_stack":1,"consts":[],"code":[{"op":1,"arg":5,"span":-1},{"op":35,"arg":-1,"span":-1}]}],"modules":[{"path":"a.siu","name":"main","proto":0,"is_entry":true}]}'
Save-Bytes (Build-Siuc $HDR $p11) (Join-Path $siucDir 's11_const_oob.siuc')
# B12 modules 空数组
$p12 = '{"spans":[],"protos":[{"name":"main","arity":0,"nlocals":0,"max_stack":1,"code":[{"op":35,"arg":-1,"span":-1}]}],"modules":[]}'
Save-Bytes (Build-Siuc $HDR $p12) (Join-Path $siucDir 's12_no_modules.siuc')
# B13 entry 指向不存在模块
Save-Bytes (Build-Siuc '{"format":"siuc","version":1,"entry":"nope"}' $P_BASE) (Join-Path $siucDir 's13_bad_entry.siuc')
# B14 文件过短
Save-Bytes ([byte[]](0x53,0x49,0x55,0x43,0x01,0x00)) (Join-Path $siucDir 's14_too_short.siuc')
# B15 header 不是合法 JSON
Save-Bytes (Build-Siuc '{not json' '{"spans":[],"protos":[],"modules":[]}') (Join-Path $siucDir 's15_header_badjson.siuc')
# B16 payload 不是合法 JSON
Save-Bytes (Build-Siuc $HDR '{{{{oops') (Join-Path $siucDir 's16_payload_badjson.siuc')
# B17 缺 spans 数组
Save-Bytes (Build-Siuc $HDR '{"protos":[],"modules":[]}') (Join-Path $siucDir 's17_no_spans.siuc')
# B18 span 下标越界
$p18 = '{"spans":[{"f":"a.siu","l":1,"c":1,"el":1,"ec":2}],"protos":[{"name":"main","arity":0,"nlocals":0,"max_stack":1,"code":[{"op":35,"arg":-1,"span":3}]}],"modules":[{"path":"a.siu","name":"main","proto":0,"is_entry":true}]}'
Save-Bytes (Build-Siuc $HDR $p18) (Join-Path $siucDir 's18_span_oob.siuc')
# B19 局部槽越界
$p19 = '{"spans":[],"protos":[{"name":"main","arity":0,"nlocals":1,"max_stack":2,"code":[{"op":2,"arg":9,"span":-1},{"op":35,"arg":-1,"span":-1}]}],"modules":[{"path":"a.siu","name":"main","proto":0,"is_entry":true}]}'
Save-Bytes (Build-Siuc $HDR $p19) (Join-Path $siucDir 's19_local_oob.siuc')
# B20 flags=7 且 protos 缺 name
$p20 = '{"spans":[],"protos":[{"arity":0,"nlocals":0,"max_stack":1,"code":[]}],"modules":[{"path":"a.siu","name":"main","proto":0,"is_entry":true}]}'
Save-Bytes (Build-Siuc $HDR $p20 7) (Join-Path $siucDir 's20_proto_no_name.siuc')
Write-Host "siuc files: $((Get-ChildItem $siucDir).Count)"

# ============================================================
# C) 语法畸形 .siu 20 个
# ============================================================
Save-Siu 'g01_unclosed_string.siu'  'let s = "abc'
Save-Siu 'g02_unclosed_comment.siu' "/* never closed`nlet x = 1"
# g03 深嵌套 300 层
$sb = [System.Text.StringBuilder]::new()
for ($i=0; $i -lt 300; $i++) { [void]$sb.Append('if true { ') }
[void]$sb.Append('let x = 1')
for ($i=0; $i -lt 300; $i++) { [void]$sb.Append(' }') }
Save-Siu 'g03_deep_nest300.siu' $sb.ToString()

# g04 超长标识符 256 字符
$id = 'a' * 256
Save-Siu 'g04_long_ident256.siu' ("let " + $id + " = 1`nprintln(" + $id + ")")

# g05 超长单行 1MB
$line = 'x = ' + ('a' * (1024*1024))
Save-Siu 'g05_long_line_1mb.siu' $line
Save-Siu 'g06_fn_no_params.siu'    'fn f { return 1 }'
Save-Siu 'g07_import_no_path.siu'  'import'
Save-Siu 'g08_export_empty.siu'    'export'
Save-Siu 'g09_dup_map_key.siu'     'let m = {a: 1, a: 2}'
Save-Siu 'g10_op_runon.siu'        'let x = 1 +* 2'
Save-Siu 'g11_unclosed_paren.siu'  'let x = (1 + 2'
Save-Siu 'g12_bare_block_expr.siu' 'let x = { 1 }'
Save-Siu 'g13_stmt_starts_op.siu'  '+ 1'
Save-Siu 'g14_break_top.siu'       'break'
Save-Siu 'g15_return_top.siu'      'return 1'
Save-Siu 'g16_bad_escape.siu'      'let s = "ab\xq"'
# g17 非法 UTF-8 字节
$g17bytes = [byte[]](0xE4, 0xB8) + [System.Text.Encoding]::UTF8.GetBytes('let x = 1')
Save-Bytes $g17bytes (Join-Path $siuDir 'g17_bad_utf8_byte.siu')
Save-Siu 'g18_unknown_var.siu'     'println(nope_xyz)'
Save-Siu 'g19_redeclare.siu'       ("let a = 1`nlet a = 2")
Save-Siu 'g20_unterminated_regex.siu' 'let r = re.compile("abc[")'
Write-Host "siu files: $((Get-ChildItem $siuDir).Count)"

Write-Host 'CORPUS DONE'
