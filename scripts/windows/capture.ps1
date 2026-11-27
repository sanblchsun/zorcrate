# Снимает изображение рабочего стола машины.
#
# Подключение по SSH работает в сессии без рабочего стола, поэтому окна
# оттуда не видны и снимок не получится. Задача планировщика с ключами
# /ru и /it выполняется в сессии вошедшего пользователя — там рабочий
# стол есть.
$ErrorActionPreference = "Continue"
[Console]::OutputEncoding = [Text.Encoding]::UTF8

$worker = @'
# Объявляем осведомлённость о масштабе до первого обращения к экрану.
# Без этого на экране с масштабом 150% система отдаёт нам размеры в
# уменьшенных точках и снимок выходит растянутой мутью — то есть ровно
# то, что мы и хотим разглядеть, оказывается не видно.
Add-Type -Namespace Zorcrate -Name Dpi -MemberDefinition `
  '[DllImport("user32.dll")] public static extern bool SetProcessDPIAware();'
[Zorcrate.Dpi]::SetProcessDPIAware() | Out-Null

Add-Type -AssemblyName System.Drawing, System.Windows.Forms
$b = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
$bmp = New-Object System.Drawing.Bitmap $b.Width, $b.Height
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.CopyFromScreen($b.Location, [System.Drawing.Point]::Empty, $b.Size)
$bmp.Save("C:\zorcratetest\screen.png", [System.Drawing.Imaging.ImageFormat]::Png)
$g.Dispose(); $bmp.Dispose()
'@
# Метка порядка байт обязательна: без неё PowerShell читает файл как
# однобайтовый текст.
[IO.File]::WriteAllText("C:\zorcratetest\capture_worker.ps1", $worker,
                        [Text.UTF8Encoding]::new($true))

Remove-Item C:\zorcratetest\screen.png -ErrorAction SilentlyContinue

# Задача выполняется от имени того, кто вошёл за консолью, а не от имени
# учётной записи, под которой пришло подключение по SSH: если в системе
# несколько пользователей, это разные учётные записи. Раньше здесь стояло
# $env:USERNAME, и задача с ключом /it не запускалась вообще — планировщик
# молча оставлял «Last Result: 267011», то есть «не запускалась ни разу».
# Пароль при этом не нужен: /ru вместе с /it означает вход по токену уже
# открытой сессии, а не по паролю.
$user = (Get-CimInstance Win32_ComputerSystem).UserName
if (-not $user) {
  Write-Output "за консолью машины никто не вошёл: снимать нечего"
  exit 1
}

schtasks /create /tn ZorcrateCapture /ru $user /it /f /sc once /st 23:59 `
  /tr "powershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File C:\zorcratetest\capture_worker.ps1" | Out-Null
schtasks /run /tn ZorcrateCapture | Out-Null

$waited = 0
while (-not (Test-Path C:\zorcratetest\screen.png) -and $waited -lt 20) {
  Start-Sleep -Seconds 1
  $waited++
}
schtasks /delete /tn ZorcrateCapture /f | Out-Null

if (Test-Path C:\zorcratetest\screen.png) {
  Write-Output ("снимок готов: " + (Get-Item C:\zorcratetest\screen.png).Length + " байт")
} else {
  Write-Output "снимок не получен"
  exit 1
}
