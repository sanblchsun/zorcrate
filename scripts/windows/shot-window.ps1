# shot-window.ps1 — снимок одного окна, а не рабочего стола.
#
# Нужен при работе над интерфейсом: цвета и размеры проверяются
# программно (см. gui-checks-worker.ps1), но читаемость подписей и
# соразмерность отступов видно только глазами.
#
# Снимается именно окно программы: PrintWindow просит окно нарисовать
# себя в наш рисунок, а не копирует изображение с экрана. Поэтому в
# снимок не попадает ничего постороннего — ни другие окна, ни рабочий
# стол, что бы на них ни было открыто.
#
#   scripts/windows/vm.sh insession scripts/windows/shot-window.ps1 \
#       -Theme dark -Output C:\zorcratetest\окно.png
#   scripts/windows/vm.sh get C:/zorcratetest/окно.png окно.png
param(
  [string]$Program = "C:\zorcratetest\zorcrate-gui.exe",
  [string]$Archive = "",
  [string]$Class = "ZorcrateMainWindow",
  [string]$Output = "C:\zorcratetest\window.png",
  # system, light, dark или пусто — не менять выбранное
  [string]$Theme = "",
  # Если задано, окну посылается эта команда меню, и снимается уже то
  # окно, которое она открыла: так снимаются диалоги.
  [int]$Command = 0,
  # Снимать не главное окно, а диалог. Отдельным ключом, потому что имя
  # класса диалогов начинается с решётки, а в командной строке
  # PowerShell решётка начинает примечание: всё после неё пропадает.
  [switch]$Dialog
)

$DialogClass = "#32770"
if ($Dialog) { $Class = $DialogClass }

$ErrorActionPreference = "Continue"
[Console]::OutputEncoding = [Text.Encoding]::UTF8

Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
public class ZorcrateShot {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)]
  public static extern IntPtr FindWindowW(string cls, string title);
  [DllImport("user32.dll")]
  public static extern bool PrintWindow(IntPtr window, IntPtr dc, uint flags);
  [DllImport("user32.dll")]
  public static extern bool GetWindowRect(IntPtr window, out RECT rect);
  [DllImport("user32.dll")]
  public static extern bool IsWindowVisible(IntPtr window);
  [DllImport("user32.dll")]
  public static extern bool SetForegroundWindow(IntPtr window);
  [DllImport("user32.dll")]
  public static extern bool PostMessageW(IntPtr h, uint msg, IntPtr w, IntPtr l);
  [StructLayout(LayoutKind.Sequential)]
  public struct RECT { public int left, top, right, bottom; }
  public static int Width(IntPtr h) {
    RECT r; if (!GetWindowRect(h, out r)) return 0; return r.right - r.left;
  }
  public static int Height(IntPtr h) {
    RECT r; if (!GetWindowRect(h, out r)) return 0; return r.bottom - r.top;
  }
}
'@

if ($Theme) {
  New-Item -Path "HKCU:\Software\Zorcrate" -Force | Out-Null
  Set-ItemProperty -LiteralPath "HKCU:\Software\Zorcrate" -Name Theme -Value $Theme
}

$arguments = @()
if ($Archive) { $arguments += $Archive }
$process = if ($arguments.Count -gt 0) {
  Start-Process -FilePath $Program -ArgumentList $arguments -PassThru
} else {
  Start-Process -FilePath $Program -PassThru
}

try {
  $window = [IntPtr]::Zero
  for ($i = 0; $i -lt 100; $i++) {
    $window = [ZorcrateShot]::FindWindowW($Class, [NullString]::Value)
    if ($window -ne [IntPtr]::Zero -and [ZorcrateShot]::IsWindowVisible($window)) { break }
    Start-Sleep -Milliseconds 100
  }
  if ($window -eq [IntPtr]::Zero) {
    Write-Output "окно не появилось"
    exit 1
  }
  [void][ZorcrateShot]::SetForegroundWindow($window)
  Start-Sleep -Milliseconds 700

  if ($Command -ne 0) {
    [void][ZorcrateShot]::PostMessageW($window, 0x0111, [IntPtr]$Command,
                                  [IntPtr]::Zero)
    # Имя переменной не $dialog: PowerShell не различает регистр имён, и
    # она оказалась бы тем же самым ключом -Dialog, объявленным как
    # переключатель.
    $opened = [IntPtr]::Zero
    for ($i = 0; $i -lt 100; $i++) {
      $opened = [ZorcrateShot]::FindWindowW($DialogClass, [NullString]::Value)
      if ($opened -ne [IntPtr]::Zero -and [ZorcrateShot]::IsWindowVisible($opened)) {
        break
      }
      Start-Sleep -Milliseconds 100
    }
    if ($opened -eq [IntPtr]::Zero) {
      Write-Output "окно команды не появилось"
      exit 1
    }
    $window = $opened
    Start-Sleep -Milliseconds 500
  }

  $width = [ZorcrateShot]::Width($window)
  $height = [ZorcrateShot]::Height($window)
  $bitmap = New-Object System.Drawing.Bitmap($width, $height)
  $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
  $dc = $graphics.GetHdc()
  # 2 — рисовать вместе с содержимым, нарисованным через DirectX и
  # двойную буферизацию; без этого список выходит пустым.
  $drawn = [ZorcrateShot]::PrintWindow($window, $dc, 2)
  $graphics.ReleaseHdc($dc)
  $graphics.Dispose()

  if (-not $drawn) {
    Write-Output "окно отказалось рисовать себя"
    exit 1
  }
  $bitmap.Save($Output, [System.Drawing.Imaging.ImageFormat]::Png)
  $bitmap.Dispose()
  Write-Output ("снято: " + $Output + " (" + $width + "x" + $height + ")")
} finally {
  if (-not $process.HasExited) {
    Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
  }
}
