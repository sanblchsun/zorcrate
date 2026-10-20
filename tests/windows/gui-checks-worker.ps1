# Проверки графической программы: запрос пароля при чтении архива.
#
# Запускается не напрямую, а через run-gui-checks.ps1: окна существуют только
# в сессии вошедшего пользователя, а у подключения по SSH рабочего стола нет.
#
# Окном управляем сообщениями, а не нажатиями клавиш: SendKeys зависит от
# фокуса и раскладки, а пароль с кириллицей через него надёжно не передать.
# Сообщения воспроизводят ровно то, что делает человек: команду меню, ввод в
# поле, нажатие кнопки.
$ErrorActionPreference = "Continue"

$root = "C:\zortest\pwd"
$log = "$root\gui.log"
$zor = "C:\zortest\zor.exe"
$gui = "C:\zortest\zor-gui.exe"

$passed = 0
$failed = 0

function Note($text) { Add-Content -Path $log -Value $text -Encoding UTF8 }

function Check($name, $condition, $detail = "") {
  if ($condition) {
    $script:passed++
    Note ("  ок      " + $name)
  } else {
    $script:failed++
    Note ("  ПРОВАЛ  " + $name + ($(if ($detail) { " — " + $detail } else { "" })))
  }
}

# --------------------------------------------------------------------------
# Доступ к окнам
# --------------------------------------------------------------------------

Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public class ZorWin {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)]
  public static extern IntPtr FindWindowW(string cls, string title);
  [DllImport("user32.dll")]
  public static extern IntPtr GetDlgItem(IntPtr dlg, int id);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)]
  public static extern IntPtr SendMessageW(IntPtr h, uint msg, IntPtr w, string l);
  [DllImport("user32.dll")]
  public static extern bool PostMessageW(IntPtr h, uint msg, IntPtr w, IntPtr l);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)]
  public static extern int GetWindowTextW(IntPtr h, StringBuilder text, int max);
  [DllImport("user32.dll")]
  public static extern bool IsWindowVisible(IntPtr h);
}
'@

$WM_CLOSE = 0x0010
$WM_SETTEXT = 0x000C
$WM_COMMAND = 0x0111
$IDOK = 1
$IDCANCEL = 2
$IDM_ACTION_EXTRACT = 201      # «Извлечь» из resource.h
$IDC_ASK_PASSWORD = 2202       # поле ввода пароля

# PowerShell превращает $null в пустую строку при передаче в параметр типа
# string, и тогда FindWindow ищет окно с пустым именем класса или заголовком.
# Поэтому отсутствующий аргумент передаётся как [NullString]::Value.
function FindByTitle($title) { return [ZorWin]::FindWindowW([NullString]::Value, $title) }
function FindByClass($cls) { return [ZorWin]::FindWindowW($cls, [NullString]::Value) }

function WaitFor($finder, $seconds) {
  for ($i = 0; $i -lt $seconds * 10; $i++) {
    $h = & $finder
    if ($h -ne [IntPtr]::Zero -and [ZorWin]::IsWindowVisible($h)) { return $h }
    Start-Sleep -Milliseconds 100
  }
  return [IntPtr]::Zero
}

# Снимает окно сообщения и возвращает его текст.
#
# Закрытие обязательно дожидаться: иначе следующий шаг прочитает текст у
# неубранного окна предыдущего и покажет чужой результат.
function DismissMessageBox($seconds) {
  for ($i = 0; $i -lt $seconds * 10; $i++) {
    $h = [ZorWin]::FindWindowW("#32770", "Zor")
    if ($h -ne [IntPtr]::Zero -and [ZorWin]::IsWindowVisible($h)) {
      $text = New-Object System.Text.StringBuilder 1024
      $static = [ZorWin]::GetDlgItem($h, 0xFFFF)
      if ($static -ne [IntPtr]::Zero) {
        [void][ZorWin]::GetWindowTextW($static, $text, 1024)
      }
      [void][ZorWin]::PostMessageW($h, $WM_COMMAND, [IntPtr]$IDOK, [IntPtr]::Zero)
      for ($k = 0; $k -lt 50; $k++) {
        if (-not [ZorWin]::IsWindowVisible($h)) { break }
        Start-Sleep -Milliseconds 100
      }
      if ([ZorWin]::IsWindowVisible($h)) {
        [void][ZorWin]::PostMessageW($h, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
        Start-Sleep -Milliseconds 500
      }
      return $text.ToString()
    }
    Start-Sleep -Milliseconds 100
  }
  return $null
}

function AnswerPasswordDialog($dialog, $password) {
  $field = [ZorWin]::GetDlgItem($dialog, $IDC_ASK_PASSWORD)
  if ($field -eq [IntPtr]::Zero) { return $false }
  [void][ZorWin]::SendMessageW($field, $WM_SETTEXT, [IntPtr]::Zero, $password)
  [void][ZorWin]::PostMessageW($dialog, $WM_COMMAND, [IntPtr]$IDOK, [IntPtr]::Zero)
  return $true
}

# --------------------------------------------------------------------------
# Данные для проверки
# --------------------------------------------------------------------------

Set-Content -Path $log -Value "" -Encoding UTF8
Get-Process zor-gui -ErrorAction SilentlyContinue | Stop-Process -Force
Remove-Item $root -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force "$root\src" | Out-Null

# Короткий текст, имя и содержимое с кириллицей, файл крупнее буфера
# шифрования: последний проверяет не только первую порцию данных.
Set-Content -Path "$root\src\readme.txt" -Value "Zor password test" -Encoding UTF8
Set-Content -Path "$root\src\русский.txt" -Value "Проверка кодировки имён" -Encoding UTF8
$bytes = New-Object byte[] 300000
(New-Object System.Random 12345).NextBytes($bytes)
[IO.File]::WriteAllBytes("$root\src\big.bin", $bytes)

$expected = @{}
Get-ChildItem "$root\src" -File | ForEach-Object {
  $expected[$_.Name] = (Get-FileHash $_.FullName -Algorithm SHA256).Hash
}

Set-Location "$root\src"
& $zor a -p parol123 --aes 256 "$root\aes.zip" readme.txt русский.txt big.bin | Out-Null

# ZipCrypto наша программа только читает, поэтому такой архив создаём
# сторонним архиватором — иначе этот путь чтения остался бы непроверенным.
$sevenZip = @("C:\Program Files\7-Zip\7z.exe", "C:\Program Files (x86)\7-Zip\7z.exe") |
            Where-Object { Test-Path $_ } | Select-Object -First 1
if ($sevenZip) {
  & $sevenZip a -tzip -mem=ZipCrypto -pparol123 "$root\legacy.zip" `
    readme.txt русский.txt big.bin | Out-Null
  # Зашифрованный 7z: другой формат, другой вывод ключа, но то же окно
  # ввода пароля. Эта проверка покрывает весь путь целиком.
  & $sevenZip a -t7z -pparol123 "$root\aes.7z" `
    readme.txt русский.txt big.bin | Out-Null
  # И с зашифрованным оглавлением: там пароль нужен уже при открытии, а не
  # при распаковке.
  & $sevenZip a -t7z -pparol123 -mhe=on "$root\hidden.7z" `
    readme.txt русский.txt big.bin | Out-Null
}

Note "=== подготовка ==="
Check "архив с AES-256 создан" (Test-Path "$root\aes.zip")
if ($sevenZip) {
  Check "архив с ZipCrypto создан сторонним архиватором" (Test-Path "$root\legacy.zip")
  Check "зашифрованный 7z создан сторонним архиватором" (Test-Path "$root\aes.7z")
  Check "7z с зашифрованным оглавлением создан" (Test-Path "$root\hidden.7z")
} else {
  Note "  пропуск  7-Zip не найден, ZipCrypto не проверяется"
}

# Сверяет распакованное с исходным: совпадение имён ничего не доказывает.
function ExtractedMatchesSource() {
  $files = Get-ChildItem "$root\out" -File |
           Where-Object { $_.BaseName -ne "archive" }
  if ($files.Count -ne $expected.Count) { return $false }
  foreach ($file in $files) {
    if (-not $expected.ContainsKey($file.Name)) { return $false }
    if ((Get-FileHash $file.FullName -Algorithm SHA256).Hash -ne $expected[$file.Name]) {
      return $false
    }
  }
  return $true
}

function CountExtracted() {
  return (Get-ChildItem "$root\out" -File |
          Where-Object { $_.BaseName -ne "archive" }).Count
}

# Открывает архив в программе в чистом каталоге и возвращает её окно.
function StartWithArchive($archive) {
  Get-Process zor-gui -ErrorAction SilentlyContinue | Stop-Process -Force
  Start-Sleep -Milliseconds 300
  Remove-Item "$root\out" -Recurse -Force -ErrorAction SilentlyContinue
  New-Item -ItemType Directory -Force "$root\out" | Out-Null
  Copy-Item $archive ("$root\out\archive" + [IO.Path]::GetExtension($archive))

  $copy = "$root\out\archive" + [IO.Path]::GetExtension($archive)
  $process = Start-Process -FilePath $gui -ArgumentList $copy -PassThru
  $main = WaitFor { FindByClass "ZorMainWindow" } 20
  Start-Sleep -Milliseconds 700
  return @{ window = $main; process = $process }
}

function StopApp($app) {
  if ($app.process) {
    Stop-Process -Id $app.process.Id -Force -ErrorAction SilentlyContinue
  }
  Start-Sleep -Milliseconds 300
}

# --------------------------------------------------------------------------
# Проверки
# --------------------------------------------------------------------------

# Ничего не выделяем: тогда распаковывается весь архив.
function RequestExtract($app) {
  [void][ZorWin]::PostMessageW($app.window, $WM_COMMAND,
                               [IntPtr]$IDM_ACTION_EXTRACT, [IntPtr]::Zero)
}

function CheckCorrectPassword($title, $archive) {
  Note "=== $title ==="
  $app = StartWithArchive $archive
  if ($app.window -eq [IntPtr]::Zero) { Check "окно программы открыто" $false; StopApp $app; return }

  RequestExtract $app
  $ask = WaitFor { FindByTitle "Введите пароль" } 20
  Check "окно ввода пароля появилось" ($ask -ne [IntPtr]::Zero)
  if ($ask -eq [IntPtr]::Zero) { StopApp $app; return }

  [void](AnswerPasswordDialog $ask "parol123")
  $message = DismissMessageBox 60
  Check "программа сообщила об успехе" ($message -like "*Распаковано файлов: 3*") $message
  Check "распакованные файлы совпадают с исходными" (ExtractedMatchesSource)
  StopApp $app
}

function CheckWrongPassword() {
  Note "=== AES-256, неверный пароль ==="
  $app = StartWithArchive "$root\aes.zip"
  if ($app.window -eq [IntPtr]::Zero) { Check "окно программы открыто" $false; StopApp $app; return }

  RequestExtract $app
  $ask = WaitFor { FindByTitle "Введите пароль" } 20
  if ($ask -eq [IntPtr]::Zero) { Check "окно ввода пароля появилось" $false; StopApp $app; return }

  [void](AnswerPasswordDialog $ask "nepravilno")
  $message = DismissMessageBox 60
  Check "программа сообщила о неверном пароле" ($message -like "*Пароль не подошёл*") $message
  Check "ничего не распаковано" ((CountExtracted) -eq 0)
  StopApp $app
}

function CheckRefusal() {
  Note "=== AES-256, отказ от ввода ==="
  $app = StartWithArchive "$root\aes.zip"
  if ($app.window -eq [IntPtr]::Zero) { Check "окно программы открыто" $false; StopApp $app; return }

  RequestExtract $app
  $ask = WaitFor { FindByTitle "Введите пароль" } 20
  if ($ask -eq [IntPtr]::Zero) { Check "окно ввода пароля появилось" $false; StopApp $app; return }

  [void][ZorWin]::PostMessageW($ask, $WM_COMMAND, [IntPtr]$IDCANCEL, [IntPtr]::Zero)
  Start-Sleep -Seconds 3
  # Отказ от ввода — это отмена, а не поломка архива: окно с ошибкой здесь
  # только пугало бы, о случившемся сообщает строка состояния.
  $box = [ZorWin]::FindWindowW("#32770", "Zor")
  Check "окна с ошибкой не появилось" ($box -eq [IntPtr]::Zero -or -not [ZorWin]::IsWindowVisible($box))
  Check "ничего не распаковано" ((CountExtracted) -eq 0)
  StopApp $app
}

# Главное в этой проверке: окно ввода обязано появиться второй раз. Если
# неверный пароль остался запомненным, окна не будет, распаковка молча не
# удастся, и человек не поймёт, почему программа больше ничего не спрашивает.
function CheckRetryAfterWrongPassword() {
  Note "=== AES-256, вторая попытка после неверного пароля ==="
  $app = StartWithArchive "$root\aes.zip"
  if ($app.window -eq [IntPtr]::Zero) { Check "окно программы открыто" $false; StopApp $app; return }

  RequestExtract $app
  $first = WaitFor { FindByTitle "Введите пароль" } 20
  if ($first -eq [IntPtr]::Zero) { Check "окно ввода пароля появилось" $false; StopApp $app; return }
  [void](AnswerPasswordDialog $first "nepravilno")
  [void](DismissMessageBox 60)

  RequestExtract $app
  $second = WaitFor { FindByTitle "Введите пароль" } 20
  Check "после неверного пароля окно ввода появилось снова" ($second -ne [IntPtr]::Zero)
  if ($second -eq [IntPtr]::Zero) { StopApp $app; return }

  [void](AnswerPasswordDialog $second "parol123")
  $message = DismissMessageBox 60
  Check "вторая попытка удалась" ($message -like "*Распаковано файлов: 3*") $message
  Check "распакованные файлы совпадают с исходными" (ExtractedMatchesSource)
  StopApp $app
}

# У архива с зашифрованным оглавлением пароль спрашивается при открытии, а
# не при распаковке: список файлов без него прочитать нельзя. Поэтому
# порядок действий другой, и проверять его нужно отдельно.
function CheckEncryptedHeaders() {
  Note "=== 7z с зашифрованным оглавлением ==="
  Get-Process zor-gui -ErrorAction SilentlyContinue | Stop-Process -Force
  Start-Sleep -Milliseconds 300
  Remove-Item "$root\out" -Recurse -Force -ErrorAction SilentlyContinue
  New-Item -ItemType Directory -Force "$root\out" | Out-Null
  Copy-Item "$root\hidden.7z" "$root\out\archive.7z"

  $process = Start-Process -FilePath $gui -ArgumentList "$root\out\archive.7z" -PassThru

  # Окна ввода ждём сразу: оно появляется до того, как откроется архив.
  $ask = WaitFor { FindByTitle "Введите пароль" } 20
  Check "окно ввода пароля появилось при открытии" ($ask -ne [IntPtr]::Zero)
  if ($ask -eq [IntPtr]::Zero) {
    Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
    return
  }
  [void](AnswerPasswordDialog $ask "parol123")

  $main = WaitFor { FindByClass "ZorMainWindow" } 20
  Check "окно программы открылось" ($main -ne [IntPtr]::Zero)
  if ($main -eq [IntPtr]::Zero) {
    Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
    return
  }
  Start-Sleep -Milliseconds 1200

  # Пароль уже известен, поэтому распаковка не должна спрашивать заново.
  [void][ZorWin]::PostMessageW($main, $WM_COMMAND,
                               [IntPtr]$IDM_ACTION_EXTRACT, [IntPtr]::Zero)
  $again = WaitFor { FindByTitle "Введите пароль" } 3
  Check "при распаковке пароль не спрошен заново" ($again -eq [IntPtr]::Zero)
  if ($again -ne [IntPtr]::Zero) {
    [void](AnswerPasswordDialog $again "parol123")
  }

  $message = DismissMessageBox 60
  Check "программа сообщила об успехе" ($message -like "*Распаковано файлов: 3*") $message
  Check "распакованные файлы совпадают с исходными" (ExtractedMatchesSource)

  Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
  Start-Sleep -Milliseconds 300
}

CheckCorrectPassword "AES-256, верный пароль" "$root\aes.zip"
CheckWrongPassword
CheckRefusal
CheckRetryAfterWrongPassword
if (Test-Path "$root\legacy.zip") {
  CheckCorrectPassword "ZipCrypto, верный пароль" "$root\legacy.zip"
}
if (Test-Path "$root\aes.7z") {
  CheckCorrectPassword "7z с шифрованием, верный пароль" "$root\aes.7z"
}
if (Test-Path "$root\hidden.7z") {
  CheckEncryptedHeaders
}

Get-Process zor-gui -ErrorAction SilentlyContinue | Stop-Process -Force
Note ""
Note ("итог: пройдено $passed, провалено $failed")
Note "=== проверка завершена ==="
