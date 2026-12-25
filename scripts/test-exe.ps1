# Runs the real program and checks its exit codes, its JSON and what it does with the files.
param([string]$Exe = (Join-Path $PSScriptRoot '..\build\LightDataDiff.exe'))
$ErrorActionPreference = 'Stop'
$Exe = Resolve-Path $Exe
$dir = Join-Path ([IO.Path]::GetTempPath()) "LightDataDiff-test-$PID"
New-Item -ItemType Directory $dir | Out-Null
$failed = 0

function Save([string]$name, [string]$text) {
    [IO.File]::WriteAllText((Join-Path $dir $name), $text)
}
function Run([string[]]$arguments) {
    # Start-Process loses the exit code of a program that ends before anyone asks for it.
    $start = New-Object Diagnostics.ProcessStartInfo $Exe, (($arguments | ForEach-Object { '"' + $_ + '"' }) -join ' ')
    $start.WorkingDirectory = $dir
    $start.UseShellExecute = $false
    $start.RedirectStandardError = $true
    $start.StandardErrorEncoding = [Text.Encoding]::UTF8
    $p = [Diagnostics.Process]::Start($start)
    Save 'stderr.txt' $p.StandardError.ReadToEnd()
    $p.WaitForExit()
    $p.ExitCode
}
function Check([string]$what, $got, $wanted) {
    if ("$got" -ne "$wanted") {
        Write-Host "FAIL ${what}: got '$got', wanted '$wanted'"
        $script:failed++
    }
}
function Json([string]$name = 'out.json') {
    [IO.File]::ReadAllText((Join-Path $dir $name)) | ConvertFrom-Json
}
function Fails([string]$code, [string[]]$arguments) {
    Remove-Item (Join-Path $dir 'out.json') -ErrorAction SilentlyContinue
    Check "exit of $code" (Run $arguments) 2
    Check "JSON of $code" (Json).error.code $code
    Check "message of $code" ((Get-Item (Join-Path $dir 'stderr.txt')).Length -gt 10) $true
}

# The smallest workbook, with every text in its cell. `cells` is the XML of the rows.
function SaveBook([string]$name, [string]$cells, [string]$sheets = '<sheet name="Hoja 1" sheetId="1" r:id="r1"/>', [string]$type = 'xml') {
    $main = 'xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"'
    $types = 'http://schemas.openxmlformats.org/officeDocument/2006/relationships'
    $package = 'xmlns="http://schemas.openxmlformats.org/package/2006/relationships"'
    $other = $cells -replace '1000', '7777'
    $parts = [ordered]@{
        '_rels/.rels'                = "<Relationships $package><Relationship Id=`"r1`" Type=`"$types/officeDocument`" Target=`"xl/workbook.$type`"/></Relationships>"
        "xl/workbook.$type"          = "<workbook $main><sheets>$sheets</sheets></workbook>"
        'xl/_rels/workbook.xml.rels' = "<Relationships $package><Relationship Id=`"r1`" Type=`"$types/worksheet`" Target=`"worksheets/sheet1.xml`"/><Relationship Id=`"r2`" Type=`"$types/worksheet`" Target=`"worksheets/sheet2.xml`"/><Relationship Id=`"r3`" Type=`"$types/styles`" Target=`"styles.xml`"/></Relationships>"
        'xl/worksheets/sheet1.xml'   = "<worksheet $main><sheetData>$cells</sheetData></worksheet>"
        'xl/worksheets/sheet2.xml'   = "<worksheet $main><sheetData>$other</sheetData></worksheet>"
        'xl/styles.xml'              = "<styleSheet $main><cellXfs><xf numFmtId=`"0`"/><xf numFmtId=`"14`"/></cellXfs></styleSheet>"
    }
    $file = [IO.File]::Create((Join-Path $dir $name))
    $zip = New-Object IO.Compression.ZipArchive $file, 'Create'
    foreach ($part in $parts.Keys) {
        $out = New-Object IO.StreamWriter $zip.CreateEntry($part).Open()
        $out.Write($parts[$part])
        $out.Close()
    }
    $zip.Dispose()
    $file.Close()
}
function Text([string]$s) { "<c t=`"inlineStr`"><is><t>$s</t></is></c>" }

Add-Type -AssemblyName System.IO.Compression
try {
    Save 'a.csv' "sku;precio`r`n001;1000`r`n002;5`r`n"
    Save 'same.csv' "precio,sku`n1000,001`n5,002`n"
    Save 'b.csv' "sku;precio`r`n001;1200`r`n003;5`r`n"
    Save 'twice.csv' "sku;precio`r`n001;1000`r`n001;1000`r`n"
    Save 'año nuevo.csv' "sku;precio`r`n001;1000`r`n002;5`r`n"
    Save 'doubt.csv' "sku;precio`r`n001;1.000`r`n002;5`r`n"
    Save 'empty.csv' ''
    Save 'book.xlsx' "PK$([char]3)$([char]4)xxxx"

    Check 'equal' (Run 'a.csv', 'same.csv', '--key', 'sku', '--json', 'out.json') 0
    Check 'equal in JSON' (Json).result 'equal'
    Check 'different' (Run 'a.csv', 'b.csv', '--key', 'sku', '--json', 'out.json') 1
    $r = Json
    Check 'percent' $r.changed[0].cells[0].percent 20
    Check 'added' $r.added[0].key[0] '003'
    Check 'removed' $r.removed[0].key[0] '002'
    Check 'incomplete' (Run 'twice.csv', 'twice.csv', '--key', 'sku', '--json', 'out.json') 3
    Check 'complete in JSON' (Json).complete $false
    Check 'other letters and spaces' (Run 'a.csv', 'año nuevo.csv', '--key', 'sku', '--json', 'salida ñ.json') 0
    Check 'path in JSON' (Json 'salida ñ.json').new.path 'año nuevo.csv'
    Check 'with an answer' (Run 'a.csv', 'doubt.csv', '--key', 'sku', '--decimal', 'precio=,', '--json', 'out.json') 0

    Fails 'ambiguous_number' 'a.csv', 'doubt.csv', '--key', 'sku', '--json', 'out.json'
    Fails 'key_missing' 'a.csv', 'b.csv', '--json', 'out.json'
    Fails 'key_not_found' 'a.csv', 'b.csv', '--key', 'nada', '--json', 'out.json'
    Fails 'file_not_found' 'a.csv', 'no.csv', '--key', 'sku', '--json', 'out.json'
    Fails 'cannot_open' 'a.csv', 'NUL', '--key', 'sku', '--json', 'out.json'
    Fails 'empty_file' 'a.csv', 'empty.csv', '--key', 'sku', '--json', 'out.json'
    Fails 'damaged' 'a.csv', 'book.xlsx', '--key', 'sku', '--json', 'out.json'
    Fails 'no_header_row' 'a.csv', 'b.csv', '--key', 'sku', '--new-header-row', '9', '--json', 'out.json'
    Fails 'usage' 'a.csv', 'b.csv', '--nada', 'x', '--json', 'out.json'
    Fails 'usage' 'a.csv', '--key', 'sku', '--json', 'out.json'

    # An input file is never overwritten, not even with another spelling of its name.
    $before = [IO.File]::ReadAllText((Join-Path $dir 'a.csv'))
    Check 'output over input' (Run 'a.csv', 'b.csv', '--key', 'sku', '--json', '.\A.CSV') 2
    foreach ($mistake in @('--nada', 'x'), @('--old-header-row', 'x'), @('b.csv', 'c.csv'), @('--key')) {
        Check "mistake $mistake" (Run (@('a.csv', '--json', 'a.csv') + $mistake)) 2
    }
    Check 'input after that' ([IO.File]::ReadAllText((Join-Path $dir 'a.csv')) -eq $before) $true

    Save 'cut.csv' "sku;precio`r`n001;1000`r`n002;5$([char]27)[31m`r`n"
    Check 'same file' (Run 'cut.csv', '.\CUT.csv', '--key', 'sku', '--json', 'out.json') 0
    Check 'notice of same file' (Json).notices[0].code 'same_file'

    Save 'total1.csv' "Total;1000;;`nid;a;b;c`n1;x;y;z`n"
    Save 'total2.csv' "Total;9999;;`nid;a;b;c`n1;x;y;z`n"
    Check 'above the header' (Run 'total1.csv', 'total2.csv', '--key', 'id', '--json', 'out.json') 3
    Check 'warning above the header' (Json).warnings[0].oldRows[0] 1

    Save 'zeros.csv' "sku;precio`r`n1;1000`r`n2;5`r`n"
    Check 'ignoring zeros' (Run 'a.csv', 'zeros.csv', '--key', 'sku', '--key-ignore', 'zeros', '--json', 'out.json') 0

    # A repeated name: the answer is for every column that has it.
    Save 'twin1.csv' "id;v;v`n1;5;1.234`n"
    Save 'twin2.csv' "id;v;v`n1;5;1234`n"
    Check 'repeated decimal column' (Run 'twin1.csv', 'twin2.csv', '--key', 'id', '--decimal', 'v=,', '--json', 'out.json') 0

    # Damaged text: nothing changed, but it cannot be said that everything was compared.
    [IO.File]::WriteAllBytes((Join-Path $dir 'bad.csv'), [Text.Encoding]::UTF8.GetBytes("sku;n`n1;añoñoño`n2;") + [byte[]](0xFF, 0x0A))
    Check 'damaged text' (Run 'bad.csv', 'bad.csv', '--key', 'sku', '--json', 'out.json') 3

    # The names of a file do not reach the console as they are.
    Save 'color.csv' "id$([char]27)[31m;v`n1;2`n"
    Check 'controls' (Run 'color.csv', 'color.csv', '--key', 'x', '--json', 'out.json') 2
    Check 'controls in the message' ([IO.File]::ReadAllBytes((Join-Path $dir 'stderr.txt')) -contains 27) $false

    # Wide files with every option take no more than a moment.
    $names = (1..4000 | ForEach-Object { "c$_" }) -join ';'
    Save 'wide1.csv' ("id;$names`n1" + ';1.234' * 4000)
    Save 'wide2.csv' ("id;$names`n1" + ';1,234' * 4000)
    $clock = [Diagnostics.Stopwatch]::StartNew()
    Check 'wide' (Run 'wide1.csv', 'wide2.csv', '--key', 'id', '--decimal', 'c4000=,', '--json', 'out.json') 2
    Check 'wide in time' ($clock.ElapsedMilliseconds -lt 3000) $true

    # Workbooks.
    $title = '<row>' + (Text 'sku') + (Text 'precio') + '</row>'
    $two = $title + '<row>' + (Text '001') + '<c><v>1000</v></c></row><row>' + (Text '002') + '<c><v>5</v></c></row>'
    $sheets = '<sheet name="Hoja 1" sheetId="1" r:id="r1"/><sheet name="Año &amp; más" sheetId="2" r:id="r2"/>'
    SaveBook 'one.xlsx' $two
    SaveBook 'two.xlsx' $two $sheets
    Check 'workbook and CSV' (Run 'a.csv', 'one.xlsx', '--key', 'sku', '--json', 'out.json') 0
    Check 'sheet in JSON' (Json).new.sheet 'Hoja 1'
    Check 'workbooks' (Run 'one.xlsx', 'two.xlsx', '--key', 'sku', '--json', 'out.json') 0
    Check 'notice of other sheets' ((Json).notices | Where-Object code -eq 'other_sheets').count 1
    Check 'other sheet' (Run 'one.xlsx', 'two.xlsx', '--key', 'sku', '--new-sheet', 'aÑO & más'.Replace('Ñ', 'ñ'), '--json', 'out.json') 1
    Check 'value in the other sheet' (Json).changed[0].cells[0].new '7777'
    Fails 'sheet_not_found' 'a.csv', 'two.xlsx', '--key', 'sku', '--new-sheet', 'Nada', '--json', 'out.json'
    Check 'message with the sheets' (Json).error.message.Contains('Año & más') $true
    Fails 'usage' 'a.csv', 'two.xlsx', '--key', 'sku', '--old-sheet', 'Hoja 1', '--json', 'out.json'
    Fails 'no_header_row' 'a.csv', 'one.xlsx', '--key', 'sku', '--new-header-row', '9', '--json', 'out.json'
    SaveBook 'none.xlsx' ''
    Fails 'empty_file' 'a.csv', 'none.xlsx', '--key', 'sku', '--json', 'out.json'
    SaveBook 'binary.xlsb' $two -type 'bin'
    Fails 'not_supported' 'a.csv', 'binary.xlsb', '--key', 'sku', '--json', 'out.json'
    SaveBook 'formula.xlsx' ($title + '<row>' + (Text '1') + '<c r="B2"><f>1+1</f></c></row>')
    Check 'formula without value' (Run 'formula.xlsx', 'formula.xlsx', '--key', 'sku', '--json', 'out.json') 3
    Check 'warning of the formula' (Json).warnings[0].cell 'B2'
    SaveBook 'date.xlsx' ($title + '<row>' + (Text '1') + '<c s="1"><v>46054</v></c></row>')
    Save 'date.csv' "sku;precio`n1;01/02/2026`n"
    Fails 'ambiguous_date' 'date.xlsx', 'date.csv', '--key', 'sku', '--json', 'out.json'
    Check 'date with the day first' (Run 'date.xlsx', 'date.csv', '--key', 'sku', '--date', 'precio=dmy', '--json', 'out.json') 0
    Check 'date with the month first' (Run 'date.xlsx', 'date.csv', '--key', 'sku', '--date', 'precio=mdy', '--json', 'out.json') 1
    Check 'percent of dates' ($null -eq (Json).changed[0].cells[0].percent) $true
    Fails 'usage' 'date.xlsx', 'date.csv', '--key', 'sku', '--date', 'precio=day', '--json', 'out.json'
    Save 'page.xls' '<html><table><tr><td>1</td></tr></table></html>'
    Fails 'not_supported' 'a.csv', 'page.xls', '--key', 'sku', '--json', 'out.json'
    foreach ($kind in @('old.xls', 'Workbook', 'not_supported'), @('secret.xlsx', 'EncryptedPackage', 'protected')) {
        $bytes = New-Object byte[] 2048
        [byte[]](0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1) | ForEach-Object { $i = 0 } { $bytes[$i++] = $_ }
        $bytes[30] = 9
        $bytes[48] = 1
        [Text.Encoding]::Unicode.GetBytes($kind[1]).CopyTo($bytes, 1152)
        [IO.File]::WriteAllBytes((Join-Path $dir $kind[0]), $bytes)
        Fails $kind[2] 'a.csv', $kind[0], '--key', 'sku', '--json', 'out.json'
    }

    # Excel keeps its files open for writing.
    $open = [IO.File]::Open((Join-Path $dir 'a.csv'), 'Open', 'ReadWrite', 'ReadWrite')
    Check 'file in use' (Run 'a.csv', 'b.csv', '--key', 'sku', '--json', 'out.json') 1
    $open.Close()

    $deep = Join-Path $dir (('d' * 100 + '\') * 3)
    [IO.Directory]::CreateDirectory("\\?\$deep") | Out-Null
    [IO.File]::Copy("$dir\a.csv", "\\?\${deep}a.csv")
    Check 'long path' (Run "${deep}a.csv", 'a.csv', '--key', 'sku', '--json', "${deep}out.json") 0
    Check 'long output' ([IO.File]::Exists("\\?\${deep}out.json")) $true

    Check 'files left behind' (Get-ChildItem $dir -Filter '*.tmp*').Count 0
} finally {
    [IO.Directory]::Delete("\\?\$dir", $true)
}
if ($failed) { throw "$failed checks of the program failed" }
Write-Host 'exe: OK'
