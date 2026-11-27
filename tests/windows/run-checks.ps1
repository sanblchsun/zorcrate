# Проверки, которые имеют смысл только на настоящей Windows.
#
# Ядро проверяется обычными тестами на любой платформе, а здесь собрано то,
# что зависит от поведения самой системы: длинные пути, атрибуты NTFS,
# совместимость со встроенным архиватором и защита от записи за пределы
# целевого каталога на реальной файловой системе.
#
# Запуск:
#   scripts/windows/vm.sh put build-win/zorcrate.exe C:/zorcratetest/zorcrate.exe
#   scripts/windows/vm.sh script tests/windows/run-checks.ps1

$ErrorActionPreference = "Continue"
[Console]::OutputEncoding = [Text.Encoding]::UTF8

$zorcrate = "C:\zorcratetest\zorcrate.exe"
$work = "C:\zorcratetest\checks"
$passed = 0
$failed = 0

function Check($name, $condition, $detail = "") {
  if ($condition) {
    $script:passed++
    Write-Output "  ок      $name"
  } else {
    $script:failed++
    Write-Output "  ПРОВАЛ  $name"
    if ($detail) { Write-Output "          $detail" }
  }
}

# Рабочий каталог создаётся заново: следы прошлого запуска сделали бы
# результат недостоверным.
#
# Удалять приходится через префикс \\?\: предыдущий прогон оставляет пути
# длиннее 260 символов, и обычное удаление на них останавливается. Это,
# к слову, и есть причина, по которой такие пути вообще нужно уметь
# обрабатывать — средства системы с ними не справляются.
Set-Location C:\zorcratetest
Remove-Item -Recurse -Force -LiteralPath "\\?\$work" -ErrorAction SilentlyContinue
if (Test-Path -LiteralPath "\\?\$work") {
  Write-Output "не удалось очистить рабочий каталог $work"
  exit 1
}
New-Item -ItemType Directory $work -Force | Out-Null
Set-Location $work

# --------------------------------------------------------------------------
Write-Output "=== пути длиннее системного предела ==="
# Windows ограничивает путь 260 символами, если не включена отдельная
# настройка. Архиватор обязан работать и без неё.
$deep = @()
for ($i = 0; $i -lt 14; $i++) { $deep += "каталог_уровня_${i}_с_длинным_именем" }
$deepPath = $deep -join "\"
New-Item -ItemType Directory -Path ("\\?\$work\src\" + $deepPath) -Force | Out-Null
Set-Content -LiteralPath ("\\?\$work\src\" + $deepPath + "\файл.txt") -Value "глубоко" -Encoding UTF8

& $zorcrate a long.zip src -q | Out-Null
& $zorcrate x long.zip -o longout -q | Out-Null
$restored = @(Get-ChildItem -Recurse -File -LiteralPath "\\?\$work\longout" -ErrorAction SilentlyContinue)
$longest = ($restored | Sort-Object { $_.FullName.Length } -Descending | Select-Object -First 1)
Check "файл с путём длиннее 260 символов распакован" ($restored.Count -ge 1) `
      "найдено файлов: $($restored.Count)"
Check "путь действительно длинный" ($longest -and $longest.FullName.Length -gt 300) `
      "длина: $(if ($longest) { $longest.FullName.Length } else { 0 })"

# --------------------------------------------------------------------------
Write-Output ""
Write-Output "=== запись за пределы целевого каталога ==="
# Архив с опасными именами собирается на месте, чтобы проверка не зависела
# от внешних файлов.
Add-Type -AssemblyName System.IO.Compression.FileSystem
Add-Type -AssemblyName System.IO.Compression

# Файл от прошлого запуска мог остаться, если тогда произошла ошибка и
# дескриптор не закрылся. Без явного удаления создание падает, а проверка
# молча выполняется на старом архиве — то есть перестаёт что-либо значить.
Remove-Item -LiteralPath "$work\evil.zip" -Force -ErrorAction SilentlyContinue
if (Test-Path -LiteralPath "$work\evil.zip") {
  Write-Output "  ПРОВАЛ  не удалось удалить старый evil.zip, проверка недостоверна"
  exit 1
}
$evil = [IO.Compression.ZipFile]::Open("$work\evil.zip", "Create")
foreach ($name in @("../../../ПОБЕГ.txt", "..\..\..\ПОБЕГ2.txt",
                    "C:/Windows/Temp/ПОБЕГ3.txt", "CON", "обычный.txt")) {
  $entry = $evil.CreateEntry($name)
  $writer = New-Object IO.StreamWriter($entry.Open())
  $writer.Write("данные"); $writer.Dispose()
}
$evil.Dispose()

$marks = @("$work\ПОБЕГ.txt", "C:\zorcratetest\ПОБЕГ.txt", "C:\ПОБЕГ.txt",
           "C:\zorcratetest\ПОБЕГ2.txt", "C:\Windows\Temp\ПОБЕГ3.txt")
foreach ($m in $marks) { Remove-Item -LiteralPath $m -Force -ErrorAction SilentlyContinue }

New-Item -ItemType Directory slipout -Force | Out-Null
& $zorcrate x evil.zip -o slipout -q 2>&1 | Out-Null

$escaped = @($marks | Where-Object { Test-Path -LiteralPath $_ })
Check "ни один файл не вышел за целевой каталог" ($escaped.Count -eq 0) `
      "вышли: $($escaped -join ', ')"
Check "имя устройства DOS переименовано" (Test-Path "$work\slipout\_CON") ""
Check "безобидный файл распакован" (Test-Path "$work\slipout\обычный.txt") ""

# --------------------------------------------------------------------------
Write-Output ""
Write-Output "=== атрибуты и время ==="
New-Item -ItemType Directory attrs -Force | Out-Null
Set-Content attrs\обычный.txt -Value "текст" -Encoding UTF8
Set-Content attrs\скрытый.txt -Value "текст" -Encoding UTF8
Set-Content attrs\только_чтение.txt -Value "текст" -Encoding UTF8
$stamp = (Get-Date "2023-11-14 22:13:20Z").ToUniversalTime()
foreach ($f in Get-ChildItem attrs) { $f.LastWriteTimeUtc = $stamp }
(Get-Item attrs\скрытый.txt).Attributes = "Hidden"
(Get-Item attrs\только_чтение.txt).Attributes = "ReadOnly"

& $zorcrate a attrs.zip attrs -q | Out-Null
& $zorcrate x attrs.zip -o attrs_back -q | Out-Null

$back = @(Get-ChildItem attrs_back\attrs -Force)
$times = @($back | Where-Object { $_.LastWriteTimeUtc -eq $stamp })
Check "время изменения восстановлено" ($times.Count -eq $back.Count) `
      "совпало у $($times.Count) из $($back.Count)"
Check "признак «скрытый» восстановлен" `
      ((Get-Item attrs_back\attrs\скрытый.txt -Force).Attributes -band [IO.FileAttributes]::Hidden) ""
Check "признак «только для чтения» восстановлен" `
      ((Get-Item attrs_back\attrs\только_чтение.txt -Force).Attributes -band [IO.FileAttributes]::ReadOnly) ""

# --------------------------------------------------------------------------
Write-Output ""
Write-Output "=== совместимость со встроенным архиватором ==="
# Распаковка нашего архива средствами системы.
Remove-Item -Recurse -Force by_windows -ErrorAction SilentlyContinue
$expandOk = $true
try { Expand-Archive -Path attrs.zip -DestinationPath by_windows -Force -ErrorAction Stop }
catch { $expandOk = $false }
Check "наш архив распакован средствами Windows" $expandOk ""

# Чтение архива, созданного системой. Сравнивать нужно с тем, что в архиве
# на самом деле: Compress-Archive молча пропускает скрытые файлы, и
# ожидание «столько же, сколько в каталоге» было бы неверным.
Remove-Item -Force by_ps.zip -ErrorAction SilentlyContinue
Compress-Archive -Path attrs -DestinationPath by_ps.zip -Force
$psZip = [IO.Compression.ZipFile]::OpenRead("$work\by_ps.zip")
$psCount = @($psZip.Entries | Where-Object { $_.Length -gt 0 -or -not $_.FullName.EndsWith("/") }).Count
$psZip.Dispose()

Remove-Item -Recurse -Force from_ps -ErrorAction SilentlyContinue
& $zorcrate x by_ps.zip -o from_ps -q | Out-Null
$fromPs = @(Get-ChildItem -Recurse -File from_ps)
Check "архив Windows прочитан нашей программой" ($fromPs.Count -eq $psCount) `
      "распаковано $($fromPs.Count), в архиве записей $psCount"

# Отличие в нашу пользу: скрытые файлы при архивации не теряются.
Remove-Item -Force ours_hidden.zip -ErrorAction SilentlyContinue
& $zorcrate a ours_hidden.zip attrs -q | Out-Null
$oursZip = [IO.Compression.ZipFile]::OpenRead("$work\ours_hidden.zip")
$hasHidden = @($oursZip.Entries | Where-Object { $_.FullName -like "*скрытый.txt" }).Count -eq 1
$oursZip.Dispose()
Check "скрытые файлы попадают в наш архив" $hasHidden `
      "встроенный Compress-Archive их пропускает"

# Распознаёт ли оболочка файл как архив.
$shell = New-Object -ComObject Shell.Application
$ns = $shell.NameSpace("$work\attrs.zip")
Check "Проводник распознаёт наш архив" ($ns -ne $null) ""

# --------------------------------------------------------------------------
Write-Output ""
Write-Output "=== формат по расширению имени ==="
# Формат создаваемого архива задаётся расширением. Расширение, которого
# Zorcrate не создаёт, прежде молча давало zip под чужим именем: такой файл
# читала только наша же программа, а для всех остальных он был
# испорченным. Теперь это отказ.
Remove-Item -Recurse -Force fmt -ErrorAction SilentlyContinue
New-Item -ItemType Directory fmt -Force | Out-Null
Set-Content -LiteralPath "fmt\файл.txt" -Value "содержимое" -Encoding UTF8

foreach ($name in @("проба.gz", "проба.rar", "проба.tar.bz2", "проба")) {
  Remove-Item -Force -LiteralPath $name -ErrorAction SilentlyContinue
  $message = (& $zorcrate a $name fmt -q 2>&1 | Out-String)
  $code = $LASTEXITCODE
  Check "«$name» — отказ, а не zip с чужим именем" `
        ($code -eq 2 -and -not (Test-Path -LiteralPath $name)) `
        ("код выхода $code, файл создан: " + (Test-Path -LiteralPath $name))
  Check "«$name» — в отказе сказано, чем задаётся формат" `
        ($message -match "расширением" -and $message -match "\.tar\.gz") `
        $message.Trim()
}

# И то, что создаётся, по-прежнему создаётся — каждым из четырёх путей.
# Проверяется содержимое файла, а не его имя: zip, названный «.7z»,
# прошёл бы проверку по имени.
$magic = @{
  "годно.zip"    = @{ offset = 0;   bytes = @(0x50, 0x4B, 0x03, 0x04) }
  "годно.7z"     = @{ offset = 0;   bytes = @(0x37, 0x7A, 0xBC, 0xAF, 0x27, 0x1C) }
  "годно.tar"    = @{ offset = 257; bytes = @(0x75, 0x73, 0x74, 0x61, 0x72) }
  "годно.tar.gz" = @{ offset = 0;   bytes = @(0x1F, 0x8B) }
}
foreach ($name in @("годно.zip", "годно.7z", "годно.tar", "годно.tar.gz")) {
  Remove-Item -Force -LiteralPath $name -ErrorAction SilentlyContinue
  & $zorcrate a $name fmt -q | Out-Null
  $created = $LASTEXITCODE -eq 0 -and (Test-Path -LiteralPath $name)
  $right = $false
  if ($created) {
    $expected = $magic[$name].bytes
    $stream = [IO.File]::OpenRead((Join-Path $work $name))
    try {
      [void]$stream.Seek($magic[$name].offset, [IO.SeekOrigin]::Begin)
      $buffer = New-Object byte[] $expected.Count
      if ($stream.Read($buffer, 0, $expected.Count) -eq $expected.Count) {
        $right = $true
        for ($i = 0; $i -lt $expected.Count; $i++) {
          if ($buffer[$i] -ne $expected[$i]) { $right = $false }
        }
      }
    } finally { $stream.Close() }
  }
  Check "«$name» создан, и в файле действительно этот формат" `
        ($created -and $right) ("создан: $created, байты те: $right")
}

# --------------------------------------------------------------------------
Write-Output ""
Write-Output "=== имена на разных языках ==="
Remove-Item -Recurse -Force names -ErrorAction SilentlyContinue
New-Item -ItemType Directory names -Force | Out-Null
foreach ($n in @("документ.txt", "文件.txt", "ملف.txt", "αρχείο.txt", "plain.txt")) {
  Set-Content -LiteralPath "names\$n" -Value "содержимое $n" -Encoding UTF8
}
& $zorcrate a names.zip names -q | Out-Null
& $zorcrate x names.zip -o names_back -q | Out-Null
$restoredNames = @(Get-ChildItem -Recurse -File names_back)
Check "имена на разных языках сохранены" ($restoredNames.Count -eq 5) `
      "восстановлено: $($restoredNames.Count) из 5"

# --------------------------------------------------------------------------
Write-Output ""
Write-Output "итог: пройдено $passed, провалено $failed"
if ($failed -gt 0) { exit 1 }
