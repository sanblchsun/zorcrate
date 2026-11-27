# Выполняет C:\zorcratetest\session.ps1 в сессии того, кто вошёл за консолью,
# показывает его вывод и возвращает его код. Вызывается через
# vm.sh insession.
#
# У подключения по SSH своего рабочего стола нет: окон там не создать,
# да и часть системных вызовов — например, описание экранов — отвечает
# отказом, потому что относится к сессии. Задача планировщика с ключами
# /ru и /it выполняется в нужной сессии.
#
# Пользователь берётся тот, кто действительно вошёл, а не тот, под кем
# пришло подключение: это разные учётные записи, и задача, созданная не
# от того пользователя, молча не запускается, оставляя в планировщике
# «Last Result: 267011».
$ErrorActionPreference = "Continue"
[Console]::OutputEncoding = [Text.Encoding]::UTF8

$output = "C:\zorcratetest\pwd\session.out"
$marker = "C:\zorcratetest\pwd\session.done"
$launcher = "C:\zorcratetest\session-launch.ps1"
New-Item -ItemType Directory -Force -Path C:\zorcratetest\pwd | Out-Null
Remove-Item $output, $marker -ErrorAction SilentlyContinue

$user = (Get-CimInstance Win32_ComputerSystem).UserName
if (-not $user) {
  Write-Output "за консолью машины никто не вошёл: выполнять негде"
  exit 1
}

# Задача запускает не сам сценарий, а эту обёртку. Через cmd не выходит:
# в его командной строке %ERRORLEVEL% раскрывается до запуска, то есть
# всегда в ноль, и провал внутри сессии наружу не попадал бы. Обёртка
# ещё и избавляет от многослойных кавычек в /tr.
#
# Кодовая страница 65001 нужна, иначе вывод пишется однобайтовой
# кодировкой консоли и русский текст приходит искажённым.
$arguments = $args -join " "
@"
chcp 65001 > `$null
[Console]::OutputEncoding = [Text.Encoding]::UTF8
& powershell -NoProfile -ExecutionPolicy Bypass -File C:\zorcratetest\session.ps1 $arguments *> $output
`$code = `$LASTEXITCODE
if (`$code -eq `$null) { `$code = 0 }
`$code | Out-File $marker -Encoding ASCII
"@ | Set-Content -Path $launcher -Encoding UTF8

schtasks /create /tn ZorcrateSession /ru $user /it /f /sc once /st 23:59 `
  /tr "powershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File $launcher" | Out-Null
schtasks /run /tn ZorcrateSession | Out-Null

# Признак завершения отдельным файлом: по появлению вывода судить
# нельзя — сценарий может не напечатать ничего.
$waited = 0
while (-not (Test-Path $marker) -and $waited -lt 300) {
  Start-Sleep -Seconds 1
  $waited++
}
schtasks /delete /tn ZorcrateSession /f | Out-Null

if (Test-Path $output) { Get-Content $output -Encoding UTF8 }
if (-not (Test-Path $marker)) {
  Write-Output "сценарий не завершился за $waited с"
  exit 1
}
exit ([int]((Get-Content $marker -Raw).Trim()))
