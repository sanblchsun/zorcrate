# Проверяет установщик, программу удаления и переносимую сборку.
#
# Пишет в ветвь реестра всей машины и в Program Files, поэтому требует
# прав администратора. Исходное состояние проверяется до начала: если
# Zorcrate на машине уже стоит, проверка отказывается работать, чтобы не
# снести чужую установку.
#
#   scripts/windows/vm.sh put dist/zorcrate-0.2.0-x86_64-setup.exe \
#                             C:/zorcratetest/zorcrate-setup.exe
#   scripts/windows/vm.sh put dist/zorcrate-0.2.0-x86_64.zip \
#                             C:/zorcratetest/zorcrate-portable.zip
#   scripts/windows/vm.sh script tests/windows/setup-checks.ps1
#
# Порядок проверок повторяет жизнь программы: установка только для себя,
# её удаление, установка для всех с командами меню, сверка переносимой
# сборки с поставленной, обновление и удаление при занятой библиотеке
# расширения оболочки, удаление. Переносимый архив распаковывается
# Expand-Archive — то есть читается чужой реализацией zip, а не нашей.
$ErrorActionPreference = "Continue"
[Console]::OutputEncoding = [Text.Encoding]::UTF8

$setup = "C:\zorcratetest\zorcrate-setup.exe"
$portableZip = "C:\zorcratetest\zorcrate-portable.zip"
$sample = "C:\zorcratetest\test.7z"
$userDir = Join-Path $env:LOCALAPPDATA "Programs\Zorcrate"
$allDir = Join-Path $env:ProgramFiles "Zorcrate"
$portableDir = "C:\zorcratetest\portable"
$clsid = "{C143C3F5-18A5-4D9B-A963-EB4DFD72153C}"
$machineKey = "HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Zorcrate"
$userKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Zorcrate"
$userLink = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\Zorcrate.lnk"
$allLink = Join-Path $env:ProgramData "Microsoft\Windows\Start Menu\Programs\Zorcrate.lnk"
$handlers = @("HKLM:\Software\Classes\*\shellex\ContextMenuHandlers\Zorcrate",
              "HKLM:\Software\Classes\Directory\shellex\ContextMenuHandlers\Zorcrate")
$payload = @("zorcrate.exe", "zorcrate-gui.exe", "zorcrate-shell.dll", "zorcrate-uninstall.exe",
             "README.md", "LICENSE", "NOTICE", "licenses\unrar-license.txt")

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

# Непременно -LiteralPath: в путях обработчиков есть раздел с именем «*»,
# и PowerShell принимает его за образец — вместо одного значения
# начинается перебор всех типов файлов, а их десятки тысяч.
function RegValue($path, $name) {
  try {
    return (Get-ItemProperty -LiteralPath $path -Name $name `
            -ErrorAction Stop).$name
  } catch {
    return $null
  }
}

function RegDefault($path) {
  try {
    return (Get-ItemProperty -LiteralPath $path -ErrorAction Stop).'(default)'
  } catch {
    return $null
  }
}

function RegKeyExists($path) {
  return $null -ne (Get-Item -LiteralPath $path -ErrorAction SilentlyContinue)
}

# Запускает и ждёт. Не дождавшись — снимает: окно с сообщением ждало бы
# ответа вечно, а проверка должна провалиться, а не повиснуть.
function Run($exe, $arguments) {
  $process = Start-Process -FilePath $exe -ArgumentList $arguments -PassThru
  if (-not $process.WaitForExit(120000)) {
    $process.Kill()
    [void]$process.WaitForExit(5000)
    return -1
  }
  return $process.ExitCode
}

# То же, но с перехватом того, что программа написала в консоль.
#
# Молчаливая установка — для сценариев, и сценарию нужно знать, чем всё
# кончилось. Окна у неё нет, своей консоли у оконной программы тоже нет:
# она пишет в консоль того, кто её запустил. Здесь вывод уводится в файл
# — это тот же случай, что «zorcrate-setup.exe /silent > файл».
#
# Процесс создаётся напрямую, а не через Start-Process: тот при
# перенаправленном выводе возвращает объект без кода выхода, и проверка
# сравнивала бы код с пустотой.
#
# Вывод читается не ReadToEnd, а задачей: ReadToEnd ждёт закрытия
# потока, то есть конца процесса, и защита по времени после него не
# срабатывает вовсе. Проверено на опыте: испорченная сборка показала
# окно вместо вывода в консоль, и набор повис насмерть — ровно то, от
# чего защита и ставилась.
function RunCaptured($exe, $arguments, [ref]$output) {
  $start = New-Object Diagnostics.ProcessStartInfo
  $start.FileName = $exe
  $start.Arguments = (($arguments | ForEach-Object {
      if ($_ -match "\s") { '"' + $_ + '"' } else { $_ } }) -join " ")
  $start.UseShellExecute = $false
  $start.RedirectStandardOutput = $true
  # Перенаправленный вывод программа пишет в UTF-8, см. console.cpp.
  $start.StandardOutputEncoding = [Text.Encoding]::UTF8

  $process = [Diagnostics.Process]::Start($start)
  $reading = $process.StandardOutput.ReadToEndAsync()
  $killed = $false
  if (-not $process.WaitForExit(120000)) {
    $process.Kill()
    [void]$process.WaitForExit(5000)
    $killed = $true
  }
  # Процесс кончился — поток закрыт, и чтение завершается само.
  [void]$reading.Wait(10000)
  if ($reading.IsCompleted) { $output.Value = $reading.Result }
  if ($killed) { return -1 }
  return $process.ExitCode
}

# Программа удаления заканчивает работу из временного каталога, поэтому
# её запуск возвращается раньше, чем всё удалено.
function WaitUntilGone($path, $seconds = 60) {
  $deadline = (Get-Date).AddSeconds($seconds)
  while ((Get-Date) -lt $deadline) {
    if (-not (Test-Path -LiteralPath $path)) { return $true }
    Start-Sleep -Milliseconds 500
  }
  return -not (Test-Path -LiteralPath $path)
}

# Занят ли файл так, что записать в него нельзя. Именно это и означает
# «библиотека загружена в чужой процесс»: читать система даёт, писать —
# нет.
function FileBusy($path) {
  if (-not (Test-Path -LiteralPath $path)) { return $false }
  try {
    $stream = [IO.File]::Open($path, "Open", "Write", "ReadWrite")
    $stream.Close()
    return $false
  } catch {
    return $true
  }
}

# Загружает библиотеку в отдельный процесс и держит её там.
#
# Так её держит Проводник, исполняя команды меню; ждать, пока он это
# сделает сам, проверка не может — он загружает библиотеку, когда сочтёт
# нужным, и отпускает тоже сам. Отдельный powershell делает то же самое
# тем же LoadLibrary, и проверка получается повторяемой.
$holders = @()
function HoldLibrary($path) {
  $code = @"
Add-Type -Name H -Namespace Hold -MemberDefinition '[DllImport("kernel32", CharSet=CharSet.Unicode, SetLastError=true)] public static extern System.IntPtr LoadLibraryW(string p);'
if ([Hold.H]::LoadLibraryW('$path') -eq [IntPtr]::Zero) { exit 1 }
Start-Sleep -Seconds 300
"@
  $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($code))
  $process = Start-Process powershell -PassThru -WindowStyle Hidden `
             -ArgumentList @("-NoProfile", "-EncodedCommand", $encoded)
  $script:holders += $process
  $deadline = (Get-Date).AddSeconds(30)
  while ((Get-Date) -lt $deadline) {
    if (FileBusy $path) { break }
    Start-Sleep -Milliseconds 300
  }
  return $process
}

function ReleaseLibrary($process) {
  if ($null -eq $process) { return }
  Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
  [void]$process.WaitForExit(10000)
  # Образ из памяти уходит не в тот же миг, что процесс.
  Start-Sleep -Milliseconds 500
}

function ShortcutTarget($path) {
  if (-not (Test-Path -LiteralPath $path)) { return $null }
  $shell = New-Object -ComObject WScript.Shell
  try {
    return $shell.CreateShortcut($path).TargetPath
  } finally {
    [void][Runtime.InteropServices.Marshal]::ReleaseComObject($shell)
  }
}

function Sha256Map($root) {
  $map = @{}
  foreach ($file in Get-ChildItem -LiteralPath $root -Recurse -File) {
    $relative = $file.FullName.Substring($root.Length).TrimStart("\")
    $map[$relative] = (Get-FileHash -LiteralPath $file.FullName `
                       -Algorithm SHA256).Hash
  }
  return $map
}

function MissingFiles($directory, $names) {
  $missing = @()
  foreach ($name in $names) {
    if (-not (Test-Path -LiteralPath (Join-Path $directory $name))) {
      $missing += $name
    }
  }
  return $missing
}

# --------------------------------------------------------------------------

$elevated = ([Security.Principal.WindowsPrincipal] `
    [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $elevated) {
  Write-Output "нужны права администратора: установка для всех пишет в HKLM"
  exit 1
}
foreach ($needed in @($setup, $portableZip, $sample)) {
  if (-not (Test-Path -LiteralPath $needed)) {
    Write-Output "нет файла: $needed"
    exit 1
  }
}
if ((RegKeyExists $machineKey) -or (RegKeyExists $userKey)) {
  Write-Output "Zorcrate уже установлен — проверка отказывается его сносить"
  exit 1
}

# Чем открывались архивы до установки. Установщик связывает форматы, и
# после удаления всё обязано вернуться к этому — иначе «отвязать»
# означало бы просто «стереть», а файл остался бы ничьим.
Add-Type -Namespace Zorcrate -Name Assoc -MemberDefinition @"
[DllImport("shlwapi.dll", CharSet=CharSet.Unicode)]
public static extern int AssocQueryStringW(int flags, int str, string assoc,
    string extra, System.Text.StringBuilder result, ref uint size);
public static string Executable(string ext) {
  System.Text.StringBuilder buffer = new System.Text.StringBuilder(512);
  uint size = 512;
  if (AssocQueryStringW(0, 2, ext, null, buffer, ref size) != 0) return "";
  return buffer.ToString();
}
"@

$watched = @(".zip", ".7z", ".tar")
$openedBefore = @{}
foreach ($ext in $watched) {
  $openedBefore[$ext] = [Zorcrate.Assoc]::Executable($ext)
}

$version = (Get-Item -LiteralPath $setup).VersionInfo.FileVersion
Write-Output "=== установщик Zorcrate $version ==="
Remove-Item -LiteralPath (Join-Path $env:TEMP "zorcrate-setup.log") -Force `
            -ErrorAction SilentlyContinue

try {
  # ----------------------------------------------------------------------
  Write-Output "--- запуск из командной строки ---"

  $usage = ""
  $code = RunCaptured $setup @("/?") ([ref]$usage)
  Check "«/?» рассказывает о ключах и кодах выхода" `
        ($code -eq 0 -and $usage -match "/silent" -and $usage -match "/dir=" -and
         $usage -match "Коды выхода") ("код " + $code + ": " + $usage.Trim())

  $complaint = ""
  $code = RunCaptured $setup @("/silent", "/такого-ключа-нет") ([ref]$complaint)
  Check "непонятный ключ: код 2 и объяснение в консоль" `
        ($code -eq 2 -and $complaint -match "такого-ключа-нет" -and
         $complaint -match "/\?") ("код " + $code + ": " + $complaint.Trim())

  # ----------------------------------------------------------------------
  Write-Output "--- установка только для себя ---"

  $said = ""
  $code = RunCaptured $setup @("/silent", "/user", "/no-menu") ([ref]$said)
  Check "установка прошла" ($code -eq 0) ("код выхода " + $code)
  Check "молчаливая установка рассказала о себе в консоль" `
        ($said -match "установка Zorcrate" -and $said -match "готово" -and
         $said -match [regex]::Escape($userDir)) $said.Trim()

  $missing = MissingFiles $userDir ($payload + @("zorcrate-files.txt"))
  Check "все файлы на месте" ($missing.Count -eq 0) ("нет: " + ($missing -join " "))

  $listed = @()
  if (Test-Path -LiteralPath (Join-Path $userDir "zorcrate-files.txt")) {
    $listed = Get-Content -LiteralPath (Join-Path $userDir "zorcrate-files.txt") `
              -Encoding UTF8 | Where-Object { $_ -ne "" }
  }
  $listedMissing = MissingFiles $userDir $listed
  Check "список поставленного совпадает с тем, что на диске" `
        ($listed.Count -eq $payload.Count -and $listedMissing.Count -eq 0) `
        ("в списке " + $listed.Count + ", не найдено: " + ($listedMissing -join " "))

  Check "запись о программе в ветви пользователя" `
        ((RegValue $userKey "DisplayName") -eq "Zorcrate" -and
         (RegValue $userKey "DisplayVersion") -eq $version -and
         (RegValue $userKey "InstallLocation") -eq $userDir -and
         (RegValue $userKey "NoModify") -eq 1 -and
         (RegValue $userKey "EstimatedSize") -gt 0) `
        ("имя: " + (RegValue $userKey "DisplayName") + ", версия: " +
         (RegValue $userKey "DisplayVersion"))

  Check "удаление прописано своей программой" `
        ((RegValue $userKey "UninstallString") -eq
            ("`"" + (Join-Path $userDir "zorcrate-uninstall.exe") + "`"") -and
         (RegValue $userKey "QuietUninstallString") -match "zorcrate-uninstall.exe`" /silent") `
        (RegValue $userKey "UninstallString")

  $output = & (Join-Path $userDir "zorcrate.exe") l $sample 2>&1 | Out-String
  Check "поставленная программа работает" `
        ($LASTEXITCODE -eq 0 -and $output.Length -gt 0) $output.Trim()

  $icon = RegDefault "HKCU:\Software\Classes\Zorcrate.zip\DefaultIcon"
  Check "значки указывают на поставленную копию" `
        ($icon -eq ((Join-Path $userDir "zorcrate-gui.exe") + ",-2")) $icon

  # Ради этого установщик и спрашивает про связь форматов: после
  # установки архивы открываются поставленной копией. Записей в реестре
  # для этого мало — проверяется то, что ответит сама система.
  $notOpened = ""
  foreach ($ext in $watched) {
    $exe = [Zorcrate.Assoc]::Executable($ext)
    if ($exe -ne (Join-Path $userDir "zorcrate-gui.exe")) {
      $notOpened += "$ext : «$exe» "
    }
  }
  Check "после установки архивы открывает Zorcrate" ($notOpened -eq "") $notOpened

  Check "ярлык в меню «Пуск» этого пользователя" `
        ((ShortcutTarget $userLink) -eq (Join-Path $userDir "zorcrate-gui.exe")) `
        (ShortcutTarget $userLink)

  Check "машину установка для себя не тронула" `
        (-not (RegKeyExists $machineKey) -and
         -not (Test-Path -LiteralPath $allLink) -and
         -not (RegKeyExists "HKLM:\Software\Classes\CLSID\$clsid"))

  # Команды меню при установке для себя не ставятся, и это не прихоть:
  # запись о расширении оболочки читается только из ветви всей машины, а
  # библиотека лежала бы в каталоге, куда может писать этот пользователь.
  $code = Run $setup @("/silent", "/user", "/menu")
  Check "установка для себя с командами меню отвергнута" ($code -eq 1) `
        ("код выхода " + $code)

  # ----------------------------------------------------------------------
  # Установка поверх уже связанных форматов. Связь хранится в реестре
  # ссылкой на путь и на номер значка внутри zorcrate-gui.exe, а установка
  # реестра не трогает — значит, у того, кто связал форматы прежним
  # выпуском, записи так и остались бы от него. Поэтому установщик
  # переписывает записи связанных форматов всегда, даже когда отметка
  # связи снята, и не связывает при этом ничего нового.
  #
  # Проверяется обоими концами сразу: .zip связан, и его записи портятся
  # нарочно — их обязаны поправить; .7z развязан, и его обязаны не
  # трогать вовсе.
  & (Join-Path $userDir "zorcrate.exe") assoc off .7z 2>&1 | Out-Null
  $zipIcon = "HKCU:\Software\Classes\Zorcrate.zip\DefaultIcon"
  $zipCommand = "HKCU:\Software\Classes\Zorcrate.zip\shell\open\command"
  Set-ItemProperty -LiteralPath $zipIcon -Name "(default)" `
                   -Value "C:\нет такого каталога\zorcrate-gui.exe,-99"
  Set-ItemProperty -LiteralPath $zipCommand -Name "(default)" `
                   -Value "`"C:\нет такого каталога\zorcrate-gui.exe`" `"%1`""

  $code = Run $setup @("/silent", "/user", "/no-menu", "/no-assoc")
  Check "установка поверх прежней прошла" ($code -eq 0) ("код выхода " + $code)

  $icon = RegDefault $zipIcon
  $command = RegDefault $zipCommand
  Check "обновление поправило записи связанного формата" `
        ($icon -eq ((Join-Path $userDir "zorcrate-gui.exe") + ",-2") -and
         $command -eq ("`"" + (Join-Path $userDir "zorcrate-gui.exe") + "`" `"%1`"")) `
        ("значок: " + $icon + ", команда: " + $command)

  Check "и не связало того, что связано не было" `
        (-not (RegKeyExists "HKCU:\Software\Classes\Zorcrate.7z") -and
         (RegDefault "HKCU:\Software\Classes\.7z") -ne "Zorcrate.7z" -and
         [Zorcrate.Assoc]::Executable(".7z") -ne (Join-Path $userDir "zorcrate-gui.exe")) `
        ("чем открывается .7z: «" + [Zorcrate.Assoc]::Executable(".7z") + "»")

  # Дальше проверяется удаление, и связь должна быть полной: .7z
  # возвращается на место.
  & (Join-Path $userDir "zorcrate.exe") assoc on .7z 2>&1 | Out-Null

  $code = Run (Join-Path $userDir "zorcrate-uninstall.exe") @("/silent")
  $gone = WaitUntilGone $userDir
  Check "удаление: каталог снесён" ($code -eq 0 -and $gone) `
        ("код выхода " + $code)
  Check "удаление: запись о программе снята" (-not (RegKeyExists $userKey))
  Check "удаление: ярлык убран" (-not (Test-Path -LiteralPath $userLink))
  Check "удаление: связь расширений снята" `
        (-not (RegKeyExists "HKCU:\Software\Classes\Zorcrate.zip"))

  $notReturned = ""
  foreach ($ext in $watched) {
    $exe = [Zorcrate.Assoc]::Executable($ext)
    if ($exe -ne $openedBefore[$ext]) {
      $notReturned += "$ext : «$exe», а было «$($openedBefore[$ext])» "
    }
  }
  Check "удаление: архивы открывает то же, что и до установки" `
        ($notReturned -eq "") $notReturned

  # ----------------------------------------------------------------------
  Write-Output "--- установка для всех пользователей ---"

  $code = Run $setup @("/silent", "/all", "/menu")
  Check "установка прошла" ($code -eq 0) ("код выхода " + $code)

  $missing = MissingFiles $allDir ($payload + @("zorcrate-files.txt"))
  Check "все файлы в Program Files" ($missing.Count -eq 0) `
        ("нет: " + ($missing -join " "))

  Check "запись о программе в ветви машины" `
        ((RegValue $machineKey "InstallLocation") -eq $allDir -and
         (RegValue $machineKey "DisplayVersion") -eq $version) `
        (RegValue $machineKey "InstallLocation")

  $server = "HKLM:\Software\Classes\CLSID\$clsid\InprocServer32"
  $registered = $true
  foreach ($key in $handlers) {
    if ((RegDefault $key) -ne $clsid) { $registered = $false }
  }
  Check "команды меню записаны на поставленную библиотеку" `
        ((RegDefault $server) -eq (Join-Path $allDir "zorcrate-shell.dll") -and
         $registered) `
        ("записано: " + (RegDefault $server))

  Check "ярлык в общем меню «Пуск»" `
        ((ShortcutTarget $allLink) -eq (Join-Path $allDir "zorcrate-gui.exe")) `
        (ShortcutTarget $allLink)

  $icon = RegDefault "HKCU:\Software\Classes\Zorcrate.zip\DefaultIcon"
  Check "значки указывают на копию в Program Files" `
        ($icon -eq ((Join-Path $allDir "zorcrate-gui.exe") + ",-2")) $icon

  # ----------------------------------------------------------------------
  Write-Output "--- переносимая сборка ---"

  Remove-Item -LiteralPath $portableDir -Recurse -Force `
              -ErrorAction SilentlyContinue
  Expand-Archive -LiteralPath $portableZip -DestinationPath $portableDir -Force
  $inner = Get-ChildItem -LiteralPath $portableDir -Directory
  Check "архив читается средствами Windows и содержит одну папку" `
        ($inner.Count -eq 1) ("папок: " + $inner.Count)

  $portable = if ($inner.Count -eq 1) { $inner[0].FullName } else { $portableDir }
  $output = & (Join-Path $portable "zorcrate.exe") t $sample 2>&1 | Out-String
  Check "программа из переносимой сборки проверяет архив" `
        ($LASTEXITCODE -eq 0) $output.Trim()

  # Содержимое переносимой сборки и поставленного должно быть одним и тем
  # же: груз установщика и переносимый архив собираются из одних файлов.
  $installed = Sha256Map $allDir
  $installed.Remove("zorcrate-files.txt")
  Check "переносимая сборка побайтово совпадает с поставленной" `
        (($installed.Count -eq (Sha256Map $portable).Count) -and
         (($installed.Keys | Where-Object {
             $installed[$_] -ne (Sha256Map $portable)[$_] }).Count -eq 0)) `
        ("файлов: " + $installed.Count + " и " + (Sha256Map $portable).Count)

  # ----------------------------------------------------------------------
  Write-Output "--- занятая библиотека ---"
  #
  # zorcrate-shell.dll Проводник загружает внутрь себя, и пока она там,
  # система не даёт ни записать в файл, ни удалить его. Проверяется и
  # то и другое: обновление поверх занятой библиотеки обязано её
  # заменить, а удаление — не оставить от программы каталога.

  $dll = Join-Path $allDir "zorcrate-shell.dll"
  $fresh = (Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash
  # Библиотека портится дописанным байтом: PE от этого не ломается и
  # по-прежнему загружается, а хеш меняется — и потом видно, переписал
  # её установщик или оставил прежнюю.
  $stream = [IO.File]::Open($dll, "Append", "Write")
  $stream.WriteByte(0x5A)
  $stream.Close()
  $tampered = (Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash

  $holder = HoldLibrary $dll
  Check "библиотеку держит чужой процесс" (FileBusy $dll)

  $said = ""
  $code = RunCaptured $setup @("/silent", "/all", "/menu") ([ref]$said)
  Check "установка поверх занятой библиотеки прошла" ($code -eq 0) `
        ("код выхода " + $code)
  # Журнал и консоль говорят одно и то же: сценарий, запустивший
  # установку, не должен ходить за подробностями в %TEMP%.
  Check "о занятом файле сказано и в консоль" `
        ($said -match "занятый файл убран с дороги") $said.Trim()

  $now = (Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash
  Check "занятая библиотека заменена новой" ($now -eq $fresh) `
        $(if ($now -eq $tampered) { "осталась прежней" }
          else { "хеш " + $now.Substring(0, 16) })

  $aside = @(Get-ChildItem -LiteralPath $env:TEMP `
             -Filter "zorcrate-old-zorcrate-shell.dll*" -ErrorAction SilentlyContinue |
             Where-Object {
               (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash `
                 -eq $tampered })
  Check "прежняя библиотека убрана в каталог временных файлов" `
        ($aside.Count -ge 1) ("найдено: " + $aside.Count)

  ReleaseLibrary $holder

  # ----------------------------------------------------------------------
  Write-Output "--- удаление установки для всех ---"

  # Удаление идёт при занятой библиотеке — так и бывает в жизни:
  # человек пользовался командами меню, и Проводник держит библиотеку
  # внутри себя.
  $holder = HoldLibrary $dll
  Check "перед удалением библиотека занята" (FileBusy $dll)

  $code = Run (Join-Path $allDir "zorcrate-uninstall.exe") @("/silent")
  [void](WaitUntilGone (Join-Path $allDir "zorcrate.exe"))
  Check "удаление прошло" ($code -eq 0) ("код выхода " + $code)

  $left = (MissingFiles $allDir @("zorcrate.exe", "zorcrate-gui.exe",
                                  "zorcrate-uninstall.exe")).Count
  Check "программы удалены" ($left -eq 3) `
        ("осталось файлов: " + (3 - $left))

  Check "каталог программы убран, хотя библиотека была занята" `
        (WaitUntilGone $allDir 30) `
        ("осталось: " + ((Get-ChildItem -LiteralPath $allDir -Force `
            -ErrorAction SilentlyContinue |
            ForEach-Object { $_.Name }) -join " "))

  ReleaseLibrary $holder

  Check "запись о программе снята" (-not (RegKeyExists $machineKey))
  Check "команды меню сняты" `
        (-not (RegKeyExists "HKLM:\Software\Classes\CLSID\$clsid") -and
         -not (RegKeyExists $handlers[0]) -and
         -not (RegKeyExists $handlers[1]))
  Check "ярлык из общего меню убран" (-not (Test-Path -LiteralPath $allLink))
  $notReturned = ""
  foreach ($ext in $watched) {
    $exe = [Zorcrate.Assoc]::Executable($ext)
    if ($exe -ne $openedBefore[$ext]) {
      $notReturned += "$ext : «$exe», а было «$($openedBefore[$ext])» "
    }
  }
  Check "после удаления архивы открывает то же, что и до установки" `
        ($notReturned -eq "") $notReturned

  Check "связь расширений снята" `
        (-not (RegKeyExists "HKCU:\Software\Classes\Zorcrate.zip"))
} finally {
  # Что бы ни случилось, машина возвращается в прежнее состояние.
  foreach ($process in $holders) { ReleaseLibrary $process }
  Get-ChildItem -LiteralPath $env:TEMP -Filter "zorcrate-old-*" `
                -ErrorAction SilentlyContinue |
    Remove-Item -Force -ErrorAction SilentlyContinue

  $cleaner = $null
  foreach ($candidate in @((Join-Path $portableDir "zorcrate-$version-x86_64\zorcrate.exe"),
                           (Join-Path $allDir "zorcrate.exe"),
                           (Join-Path $userDir "zorcrate.exe"))) {
    if (Test-Path -LiteralPath $candidate) { $cleaner = $candidate; break }
  }
  if ($cleaner) {
    & $cleaner assoc off | Out-Null
    & $cleaner menu off | Out-Null
  }
  foreach ($key in @($machineKey, $userKey)) {
    Remove-Item -LiteralPath $key -Recurse -Force -ErrorAction SilentlyContinue
  }
  foreach ($link in @($userLink, $allLink)) {
    Remove-Item -LiteralPath $link -Force -ErrorAction SilentlyContinue
  }
  foreach ($directory in @($userDir, $allDir, $portableDir)) {
    Remove-Item -LiteralPath $directory -Recurse -Force `
                -ErrorAction SilentlyContinue
  }
}

$log = Join-Path $env:TEMP "zorcrate-setup.log"
if (Test-Path -LiteralPath $log) {
  Write-Output ""
  Write-Output "журнал установщика:"
  Get-Content -LiteralPath $log -Encoding UTF8 | ForEach-Object {
    Write-Output ("  " + $_)
  }
}

Write-Output ""
Write-Output "итог: пройдено $passed, провалено $failed"
if ($failed -gt 0) { exit 1 }
