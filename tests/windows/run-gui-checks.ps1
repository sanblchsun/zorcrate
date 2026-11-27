# Запускает проверки графической программы в сессии вошедшего пользователя.
#
# Отдельный запускающий сценарий нужен потому, что у подключения по SSH своего
# рабочего стола нет: окна там не создаются и найти их нельзя. Задача
# планировщика с ключами /ru и /it выполняется в сессии пользователя, где
# рабочий стол есть.
#
# Запуск:
#   scripts/windows/vm.sh put build-win/zorcrate.exe C:/zorcratetest/zorcrate.exe
#   scripts/windows/vm.sh put build-win/zorcrate-gui.exe C:/zorcratetest/zorcrate-gui.exe
#   scripts/windows/vm.sh put tests/windows/gui-checks-worker.ps1 \
#                            C:/zorcratetest/gui-checks-worker.ps1
#   scripts/windows/vm.sh script tests/windows/run-gui-checks.ps1
$ErrorActionPreference = "Continue"
[Console]::OutputEncoding = [Text.Encoding]::UTF8

$log = "C:\zorcratetest\pwd\gui.log"
Remove-Item $log -ErrorAction SilentlyContinue

# Задача выполняется от имени того, кто вошёл за консолью, а не от имени
# учётной записи, под которой пришло подключение по SSH: если в системе
# несколько пользователей, это разные учётные записи. Раньше здесь стояло
# $env:USERNAME, и задача с ключом /it не запускалась вообще — планировщик
# молча оставлял «Last Result: 267011», то есть «не запускалась ни разу».
# Пароль при этом не нужен: /ru вместе с /it означает вход по токену уже
# открытой сессии, а не по паролю.
$console = (Get-CimInstance Win32_ComputerSystem).UserName
if (-not $console) {
  Write-Output "за консолью машины никто не вошёл: окна создать негде"
  exit 1
}
Write-Output "проверки выполняются в сессии $console"

schtasks /create /tn ZorcrateGuiChecks /ru $console /it /f /sc once /st 23:59 `
  /tr "powershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File C:\zorcratetest\gui-checks-worker.ps1" | Out-Null
schtasks /run /tn ZorcrateGuiChecks | Out-Null

# Читаем журнал, не запрещая в него писать. Get-Content открывает файл
# так, что запись на это время невозможна, и строка, которую сценарий
# проверок добавлял именно в этот миг, пропадала: в выводе оказывалось
# 29 строк при счётчике 30.
function ReadLog($path) {
  try {
    $stream = [IO.File]::Open($path, [IO.FileMode]::Open,
                              [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
    try {
      return (New-Object IO.StreamReader($stream, [Text.Encoding]::UTF8)).ReadToEnd()
    } finally { $stream.Dispose() }
  } catch {
    return ""
  }
}

# Запас времени: проверки создают четыре архива из окна, каждый с
# отдельным запуском программы, и ещё распаковывают их обратно.
$waited = 0
while ($waited -lt 420) {
  Start-Sleep -Seconds 2
  $waited += 2
  if ((Test-Path $log) -and (ReadLog $log) -match "проверка завершена") { break }
}
schtasks /delete /tn ZorcrateGuiChecks /f | Out-Null

if (-not (Test-Path $log)) {
  Write-Output "журнал не появился: задача планировщика не запустилась"
  exit 1
}

$text = ReadLog $log
Write-Output $text.TrimEnd()
if ($text -notmatch "проверка завершена") {
  Write-Output "проверка не дошла до конца за $waited с"
  exit 1
}

# Счётчик и строки должны сходиться. Если строк меньше, чем насчитано
# проверок, значит журнал потерял строку — и неизвестно какую.
$lines = ([regex]::Matches($text, "(?m)^  (ок|ПРОВАЛ) ")).Count
if ($text -match "пройдено (\d+), провалено (\d+)") {
  $total = [int]$Matches[1] + [int]$Matches[2]
  if ($lines -ne $total) {
    Write-Output "в журнале $lines строк о проверках, а насчитано ${total}: журнал неполон"
    exit 1
  }
  if ([int]$Matches[2] -gt 0) { exit 1 }
} else {
  Write-Output "в журнале нет итога"
  exit 1
}
