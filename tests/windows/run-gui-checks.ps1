# Запускает проверки графической программы в сессии вошедшего пользователя.
#
# Отдельный запускающий сценарий нужен потому, что у подключения по SSH своего
# рабочего стола нет: окна там не создаются и найти их нельзя. Задача
# планировщика с ключами /ru и /it выполняется в сессии пользователя, где
# рабочий стол есть.
#
# Запуск:
#   scripts/windows/vm.sh put build-win/zor.exe C:/zortest/zor.exe
#   scripts/windows/vm.sh put build-win/zor-gui.exe C:/zortest/zor-gui.exe
#   scripts/windows/vm.sh put tests/windows/gui-checks-worker.ps1 \
#                            C:/zortest/gui-checks-worker.ps1
#   scripts/windows/vm.sh script tests/windows/run-gui-checks.ps1
$ErrorActionPreference = "Continue"
[Console]::OutputEncoding = [Text.Encoding]::UTF8

$log = "C:\zortest\pwd\gui.log"
Remove-Item $log -ErrorAction SilentlyContinue

$session = (query user 2>&1 | Select-String "Active")
if (-not $session) {
  Write-Output "в системе нет активной сессии пользователя: окна создать негде"
  exit 1
}

schtasks /create /tn ZorGuiChecks /ru $env:USERNAME /it /f /sc once /st 23:59 `
  /tr "powershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File C:\zortest\gui-checks-worker.ps1" | Out-Null
schtasks /run /tn ZorGuiChecks | Out-Null

$waited = 0
while ($waited -lt 300) {
  Start-Sleep -Seconds 2
  $waited += 2
  if ((Test-Path $log) -and
      ((Get-Content $log -Raw -Encoding UTF8) -match "проверка завершена")) { break }
}
schtasks /delete /tn ZorGuiChecks /f | Out-Null

if (-not (Test-Path $log)) {
  Write-Output "журнал не появился: задача планировщика не запустилась"
  exit 1
}

Get-Content $log -Encoding UTF8
$text = Get-Content $log -Raw -Encoding UTF8
if ($text -notmatch "проверка завершена") {
  Write-Output "проверка не дошла до конца за $waited с"
  exit 1
}
if ($text -match "провалено (\d+)" -and [int]$Matches[1] -gt 0) { exit 1 }
