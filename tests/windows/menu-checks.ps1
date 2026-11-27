# Проверяет команды Zorcrate в контекстном меню Проводника.
#
# Отдельно от остальных наборов потому, что пишет в ветвь реестра всей
# машины и требует прав администратора. Исходное состояние запоминается и
# возвращается при любом исходе.
#
#   scripts/windows/vm.sh put build-win/zorcrate-shell.dll C:/zorcratetest/zorcrate-shell.dll
#   scripts/windows/vm.sh put build-win/zorcrate_shell_menu.exe \
#                            C:/zorcratetest/zorcrate_shell_menu.exe
#   scripts/windows/vm.sh script tests/windows/menu-checks.ps1
#
# Меню собирается не глазами, а zorcrate_shell_menu — он запрашивает его у
# оболочки теми же вызовами, что и Проводник, но в своём процессе.
# Поэтому библиотека после проверки не остаётся занятой.
$ErrorActionPreference = "Continue"
[Console]::OutputEncoding = [Text.Encoding]::UTF8

$zorcrate = "C:\zorcratetest\zorcrate.exe"
$gui = "C:\zorcratetest\zorcrate-gui.exe"
$dll = "C:\zorcratetest\zorcrate-shell.dll"
$tool = "C:\zorcratetest\zorcrate_shell_menu.exe"
$clsid = "{C143C3F5-18A5-4D9B-A963-EB4DFD72153C}"
$work = "C:\zorcratetest\menu-проба"

$passed = 0
$failed = 0
function Check($name, $condition, $detail = "") {
  if ($condition) {
    $script:passed++
    Write-Output ("  ок      " + $name)
  } else {
    $script:failed++
    Write-Output ("  ПРОВАЛ  " + $name + $(if ($detail) { " — " + $detail } else { "" }))
  }
}

# Непременно -LiteralPath, а не -Path: в пути обработчика есть раздел с
# именем «*», и PowerShell принимает его за образец — вместо одного
# значения начинается перебор всех типов файлов, а их десятки тысяч.
function RegDefault($path) {
  try {
    return (Get-ItemProperty -LiteralPath $path -ErrorAction Stop).'(default)'
  } catch {
    return $null
  }
}

function RegValue($path, $name) {
  try {
    return (Get-ItemProperty -LiteralPath $path -Name $name `
            -ErrorAction Stop).$name
  } catch {
    return $null
  }
}

function RegKeyExists($path) {
  return (Get-Item -LiteralPath $path -ErrorAction SilentlyContinue) -ne $null
}

# Пункты вложенного меню «Zorcrate» для указанного пути. Пустой список — пункта
# в меню нет.
function ZorcrateItems($path) {
  $lines = & $tool $path 2>&1
  $items = @()
  $inside = $false
  foreach ($line in $lines) {
    if ($line -eq "Zorcrate") { $inside = $true; continue }
    if ($inside) {
      if ($line -match "^  (\S.*)$") { $items += $Matches[1] } else { break }
    }
  }
  return $items
}

# Запускает действие и ждёт. Не дождавшись — снимает: окно с ошибкой
# ждало бы ответа вечно, а проверка должна провалиться, а не повиснуть.
function RunAction($arguments) {
  $process = Start-Process -FilePath $gui -ArgumentList $arguments -PassThru
  if ($process.WaitForExit(60000)) { return $true }
  $process.Kill()
  [void]$process.WaitForExit(5000)
  return $false
}

function Sha256Map($root) {
  $map = @{}
  foreach ($file in Get-ChildItem -Path $root -Recurse -File) {
    $relative = $file.FullName.Substring($root.Length).TrimStart("\")
    $map[$relative] = (Get-FileHash -Path $file.FullName -Algorithm SHA256).Hash
  }
  return $map
}

function SameTree($first, $second) {
  if ($first.Count -ne $second.Count) { return $false }
  foreach ($key in $first.Keys) {
    if (-not $second.ContainsKey($key)) { return $false }
    if ($first[$key] -ne $second[$key]) { return $false }
  }
  return $true
}

$elevated = ([Security.Principal.WindowsPrincipal] `
    [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $elevated) {
  Write-Output "нужны права администратора: команды меню пишутся на всю машину"
  exit 1
}

Write-Output "=== меню Проводника ==="

# Исходное состояние читается из реестра, а не из сообщения программы.
# Раньше здесь стоял образец «стоят$», и ему отвечала в том числе строка
# «не стоят»: набор считал, что меню было установлено, и восстанавливал
# его на машине, где его не было. Ловится это только со стороны — такую
# подмену обнаружила проверка установщика, увидев чужой опознаватель в
# ветви всей машины.
$wasRegistered = RegKeyExists "HKLM:\Software\Classes\CLSID\$clsid\InprocServer32"
Write-Output ("было установлено: " + $(if ($wasRegistered) { "да" } else { "нет" }))

try {
  $text = & $zorcrate menu on 2>&1 | Out-String
  Check "установка прошла" ($LASTEXITCODE -eq 0) $text.Trim()

  $server = "HKLM:\Software\Classes\CLSID\$clsid\InprocServer32"
  Check "библиотека записана в реестр" `
        ((RegDefault $server) -eq $dll -and
         (RegValue $server "ThreadingModel") -eq "Apartment") `
        ("записано: " + (RegDefault $server))

  $hosts = @("HKLM:\Software\Classes\*\shellex\ContextMenuHandlers\Zorcrate",
             "HKLM:\Software\Classes\Directory\shellex\ContextMenuHandlers\Zorcrate")
  $registered = $true
  foreach ($key in $hosts) {
    if ((RegDefault $key) -ne $clsid) { $registered = $false }
  }
  Check "обработчик записан для файлов и для папок" $registered

  # Подготовка: свой каталог, чтобы ничего постороннего не трогать.
  Remove-Item -Path $work -Recurse -Force -ErrorAction SilentlyContinue
  New-Item -Path $work -ItemType Directory -Force | Out-Null
  Copy-Item -Path "C:\zorcratetest\test.7z" -Destination "$work\test.7z"
  Set-Content -Path "$work\записка.txt" -Value "проба" -Encoding UTF8

  $items = ZorcrateItems "$work\test.7z"
  $expected = @("Открыть в Zorcrate", "Извлечь сюда", "Извлечь в «test»",
                "Извлечь в папку...", "Проверить целостность",
                "Добавить в архив...", "Добавить в «test.zip»")
  Check "у архива семь команд, с именем архива в подписях" `
        (($items -join "|") -eq ($expected -join "|")) `
        ("получено: " + ($items -join " | "))

  # У обычного файла распаковывать нечего, и команд распаковки быть не
  # должно: пункт, который сделает не то, хуже отсутствующего.
  $items = ZorcrateItems "$work\записка.txt"
  Check "у обычного файла только добавление в архив" `
        ($items.Count -eq 2 -and $items[0] -eq "Добавить в архив...") `
        ("получено: " + ($items -join " | "))

  $items = ZorcrateItems $work
  Check "у папки только добавление в архив" `
        ($items.Count -eq 2 -and $items[1] -eq "Добавить в «menu-проба.zip»") `
        ("получено: " + ($items -join " | "))

  # Действие выполняется той же программой, что и пункт меню запускает.
  # Сверяется с распаковкой консольной программой: совпасть должны и
  # имена, и содержимое.
  New-Item -Path "$work\эталон" -ItemType Directory -Force | Out-Null
  & $zorcrate x "$work\test.7z" -o "$work\эталон" --overwrite | Out-Null
  New-Item -Path "$work\сюда" -ItemType Directory -Force | Out-Null
  Copy-Item -Path "$work\test.7z" -Destination "$work\сюда\test.7z"
  $done = RunAction @("--extract-here", "$work\сюда\test.7z")
  Remove-Item -Path "$work\сюда\test.7z" -Force -ErrorAction SilentlyContinue
  Check "«Извлечь сюда» даёт то же, что и консольная распаковка" `
        ($done -and (SameTree (Sha256Map "$work\эталон") (Sha256Map "$work\сюда"))) `
        "окно не закрылось или содержимое разошлось"

  $done = RunAction @("--add-zip", "$work\записка.txt")
  $made = "$work\записка.zip"
  $listed = if (Test-Path $made) { & $zorcrate l $made 2>&1 | Out-String } else { "" }
  Check "«Добавить в «записка.zip»» создаёт этот самый архив" `
        ($done -and (Test-Path $made) -and $listed -match "записка.txt") `
        "ожидался $made"

  $text = & $zorcrate menu off 2>&1 | Out-String
  Check "снятие прошло" ($LASTEXITCODE -eq 0) $text.Trim()

  $left = ""
  if (RegKeyExists "HKLM:\Software\Classes\CLSID\$clsid") { $left += "CLSID " }
  foreach ($key in $hosts) {
    if (RegKeyExists $key) { $left += "$key " }
  }
  Check "после снятия не осталось записей" ($left -eq "") $left

  Check "и пункта в меню больше нет" ((ZorcrateItems "$work\test.7z").Count -eq 0)
} finally {
  Remove-Item -Path $work -Recurse -Force -ErrorAction SilentlyContinue
  if ($wasRegistered) {
    & $zorcrate menu on | Out-Null
  } else {
    & $zorcrate menu off | Out-Null
  }
}

Write-Output ""
Write-Output "итог: пройдено $passed, провалено $failed"
if ($failed -gt 0) { exit 1 }
