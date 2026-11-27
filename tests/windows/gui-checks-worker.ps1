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
# Задача планировщика наследует кодовую страницу консоли, а не UTF-8:
# без этого русский текст, пришедший от запущенных программ, читается
# как набор знаков из другой кодировки.
[Console]::OutputEncoding = [Text.Encoding]::UTF8

$root = "C:\zorcratetest\pwd"
$log = "$root\gui.log"
$zorcrate = "C:\zorcratetest\zorcrate.exe"
$gui = "C:\zorcratetest\zorcrate-gui.exe"

$passed = 0
$failed = 0

# Журнал одновременно читает запускающий сценарий, и Add-Content в этот
# миг получает отказ: файл занят. Отказ молчаливый — счётчик проверок уже
# увеличен, а строки в выводе нет, и однажды так потеряется строка о
# провале. Поэтому открываем файл сами, разрешая чтение, и повторяем
# попытку, если он всё-таки занят.
function Note($text) {
  $bytes = [Text.Encoding]::UTF8.GetBytes($text + "`r`n")
  for ($try = 0; $try -lt 40; $try++) {
    try {
      $stream = [IO.File]::Open($log, [IO.FileMode]::Append,
                                [IO.FileAccess]::Write,
                                [IO.FileShare]::ReadWrite)
      try { $stream.Write($bytes, 0, $bytes.Length) } finally { $stream.Dispose() }
      return
    } catch {
      Start-Sleep -Milliseconds 50
    }
  }
}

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
public class ZorcrateWin {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)]
  public static extern IntPtr FindWindowW(string cls, string title);
  [DllImport("user32.dll")]
  public static extern IntPtr GetDlgItem(IntPtr dlg, int id);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)]
  public static extern IntPtr SendMessageW(IntPtr h, uint msg, IntPtr w, string l);
  [DllImport("user32.dll")]
  public static extern bool PostMessageW(IntPtr h, uint msg, IntPtr w, IntPtr l);
  // Тот же SendMessage, но lParam — число или окно, а не строка.
  [DllImport("user32.dll", EntryPoint="SendMessageW")]
  public static extern IntPtr SendMessagePtrW(IntPtr h, uint msg, IntPtr w,
                                              IntPtr l);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)]
  public static extern int GetWindowTextW(IntPtr h, StringBuilder text, int max);
  [DllImport("user32.dll")]
  public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")]
  public static extern bool IsWindowEnabled(IntPtr h);

  // Цвет точки в своём же окне: так проверяется оформление. Снимок
  // экрана для этого не нужен, а значит, не нужно и захватывать весь
  // рабочий стол.
  [DllImport("user32.dll")]
  public static extern IntPtr GetDC(IntPtr h);
  [DllImport("user32.dll")]
  public static extern IntPtr GetWindowDC(IntPtr h);
  [DllImport("user32.dll")]
  public static extern int ReleaseDC(IntPtr h, IntPtr dc);
  [DllImport("gdi32.dll")]
  public static extern uint GetPixel(IntPtr dc, int x, int y);
  [DllImport("user32.dll")]
  public static extern bool GetClientRect(IntPtr h, out RECT rect);
  [DllImport("user32.dll")]
  public static extern bool GetWindowRect(IntPtr h, out RECT rect);
  [DllImport("user32.dll")]
  public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")]
  public static extern bool GetMenuBarInfo(IntPtr h, int object_id, int item,
                                           ref MENUBARINFO info);

  // Окно рисует себя в наш рисунок само. Нужно там, где одной точки
  // мало: подпись на панели — это десяток точек среди фона, и попасть
  // в неё наугад нельзя. Снимка экрана при этом не делается, в рисунок
  // попадает только само окно.
  [DllImport("user32.dll")]
  public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);

  [StructLayout(LayoutKind.Sequential)]
  public struct RECT { public int left, top, right, bottom; }

  [StructLayout(LayoutKind.Sequential)]
  public struct MENUBARINFO {
    public int cbSize;
    public RECT rcBar;
    public IntPtr hMenu;
    public IntPtr hwndMenu;
    public int flags;
  }

  // Размер клиентской области. Отдаётся числами, а не структурой:
  // передавать структуру через границу PowerShell и C# незачем, когда
  // нужны всего два числа.
  public static int ClientWidth(IntPtr h) {
    RECT rect; if (!GetClientRect(h, out rect)) return 0; return rect.right;
  }
  public static int ClientHeight(IntPtr h) {
    RECT rect; if (!GetClientRect(h, out rect)) return 0; return rect.bottom;
  }

  // Яркость точки клиентской области: 0 — чёрная, 255 — белая.
  public static int ClientBrightness(IntPtr h, int x, int y) {
    IntPtr dc = GetDC(h);
    if (dc == IntPtr.Zero) return -1;
    uint color = GetPixel(dc, x, y);
    ReleaseDC(h, dc);
    if (color == 0xFFFFFFFF) return -1;
    int r = (int)(color & 0xFF), g = (int)((color >> 8) & 0xFF),
        b = (int)((color >> 16) & 0xFF);
    return (r + g + b) / 3;
  }

  // То же для полосы меню: она лежит вне клиентской области, и её
  // положение приходится спрашивать у системы.
  public static int MenuBarBrightness(IntPtr h) {
    MENUBARINFO info = new MENUBARINFO();
    info.cbSize = Marshal.SizeOf(typeof(MENUBARINFO));
    if (!GetMenuBarInfo(h, -3 /* OBJID_MENU */, 0, ref info)) return -1;
    RECT window;
    if (!GetWindowRect(h, out window)) return -1;

    IntPtr dc = GetWindowDC(h);
    if (dc == IntPtr.Zero) return -1;
    // Правый край полосы: там нет подписей, только фон.
    int x = info.rcBar.right - 20 - window.left;
    int y = (info.rcBar.top + info.rcBar.bottom) / 2 - window.top;
    uint color = GetPixel(dc, x, y);
    ReleaseDC(h, dc);
    if (color == 0xFFFFFFFF) return -1;
    int r = (int)(color & 0xFF), g = (int)((color >> 8) & 0xFF),
        b = (int)((color >> 16) & 0xFF);
    return (r + g + b) / 3;
  }

  // Текст поля ввода в чужом процессе читается только сообщением.
  // GetWindowText через границу процесса отдаёт заголовок окна, а у
  // поля ввода заголовка нет: возвращается пустая строка, и проверка
  // выглядит провалившейся, хотя в поле есть текст. Кнопки и надписи
  // так читаются, потому что их текст и есть заголовок окна.
  [DllImport("user32.dll", EntryPoint="SendMessageW", CharSet=CharSet.Unicode)]
  public static extern IntPtr SendMessageTextW(IntPtr h, uint msg, IntPtr w,
                                               StringBuilder l);
  public static string ControlText(IntPtr h) {
    if (h == IntPtr.Zero) return "";
    StringBuilder text = new StringBuilder(1024);
    SendMessageTextW(h, 0x000D /* WM_GETTEXT */, (IntPtr)1024, text);
    return text.ToString();
  }
  [DllImport("user32.dll")]
  public static extern int GetWindowThreadProcessId(IntPtr h, out int process);

  // Осведомлённость о масштабе экрана: появилась в Windows 10 1607.
  // Значение 2 означает «следит за масштабом каждого экрана» — то, что
  // объявлено в манифесте. 0 означает, что манифест не подействовал и
  // окно будет растянуто системой как картинка.
  [DllImport("user32.dll")]
  public static extern IntPtr GetWindowDpiAwarenessContext(IntPtr h);
  [DllImport("user32.dll")]
  public static extern int GetAwarenessFromDpiAwarenessContext(IntPtr ctx);

  [DllImport("shell32.dll", CharSet=CharSet.Unicode)]
  public static extern int ExtractIconExW(string file, int index,
                                          IntPtr[] large, IntPtr[] small,
                                          int count);

  // Значок класса окна: тот, что видно в заголовке и на панели задач.
  // Значок в ресурсах файла сюда сам не попадает, это разные вещи.
  // GCLP_HICON = -14.
  [DllImport("user32.dll", EntryPoint="GetClassLongPtrW")]
  public static extern IntPtr GetClassLongPtr64(IntPtr h, int index);
  [DllImport("user32.dll", EntryPoint="GetClassLongW")]
  public static extern uint GetClassLong32(IntPtr h, int index);
  public static IntPtr ClassIcon(IntPtr h) {
    if (IntPtr.Size == 8) return GetClassLongPtr64(h, -14);
    return new IntPtr((int)GetClassLong32(h, -14));
  }
}
'@

$WM_CLOSE = 0x0010
$WM_SETTEXT = 0x000C
$WM_COMMAND = 0x0111
$IDOK = 1
$IDCANCEL = 2
$IDM_ACTION_EXTRACT = 201      # «Извлечь» из resource.h
$IDM_TOOLS_ASSOC = 351         # «Связать форматы с Zorcrate»
$IDC_ASK_PASSWORD = 2202       # поле ввода пароля
$IDC_ASSOC_FIRST = 2301        # первая отметка в диалоге связи форматов
$BM_CLICK = 0x00F5
$IDC_SETUP_SCOPE_ALL = 101     # обозначения из src/setup/setup_main.cpp
$IDC_SETUP_SCOPE_USER = 102
$IDC_SETUP_DIRECTORY = 103
$IDC_SETUP_ASSOCIATE = 105
$IDC_SETUP_SHELL_MENU = 106
$IDC_SETUP_START_MENU = 107
$IDC_ARCHIVE_PATH = 2001       # поле имени в диалоге создания архива
$IDC_FORMAT = 2009             # список форматов там же
$IDC_PASSWORD = 2004
$CB_SETCURSEL = 0x014E
$CBN_SELCHANGE = 1
$IDM_VIEW_THEME_SYSTEM = 302   # обозначения из resource.h
$IDM_VIEW_THEME_LIGHT = 303
$IDM_VIEW_THEME_DARK = 304

# PowerShell превращает $null в пустую строку при передаче в параметр типа
# string, и тогда FindWindow ищет окно с пустым именем класса или заголовком.
# Поэтому отсутствующий аргумент передаётся как [NullString]::Value.
function FindByTitle($title) { return [ZorcrateWin]::FindWindowW([NullString]::Value, $title) }
function FindByClass($cls) { return [ZorcrateWin]::FindWindowW($cls, [NullString]::Value) }

# Окно нужного процесса, а не любое с таким классом. Прежде искали по
# одному лишь классу сразу после Stop-Process, и находилось окно
# прежнего, ещё не умершего процесса: оно отвечало на сообщения, а
# через секунду исчезало, и дальнейшие проверки получали пустоту.
function FindByClassOf($cls, $process) {
  $window = FindByClass $cls
  if ($window -eq [IntPtr]::Zero) { return [IntPtr]::Zero }
  $owner = 0
  [void][ZorcrateWin]::GetWindowThreadProcessId($window, [ref]$owner)
  if ($owner -ne $process.Id) { return [IntPtr]::Zero }
  return $window
}

function WaitFor($finder, $seconds) {
  for ($i = 0; $i -lt $seconds * 10; $i++) {
    $h = & $finder
    if ($h -ne [IntPtr]::Zero -and [ZorcrateWin]::IsWindowVisible($h)) { return $h }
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
    $h = [ZorcrateWin]::FindWindowW("#32770", "Zorcrate")
    if ($h -ne [IntPtr]::Zero -and [ZorcrateWin]::IsWindowVisible($h)) {
      $text = New-Object System.Text.StringBuilder 1024
      $static = [ZorcrateWin]::GetDlgItem($h, 0xFFFF)
      if ($static -ne [IntPtr]::Zero) {
        [void][ZorcrateWin]::GetWindowTextW($static, $text, 1024)
      }
      [void][ZorcrateWin]::PostMessageW($h, $WM_COMMAND, [IntPtr]$IDOK, [IntPtr]::Zero)
      for ($k = 0; $k -lt 50; $k++) {
        if (-not [ZorcrateWin]::IsWindowVisible($h)) { break }
        Start-Sleep -Milliseconds 100
      }
      if ([ZorcrateWin]::IsWindowVisible($h)) {
        [void][ZorcrateWin]::PostMessageW($h, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
        Start-Sleep -Milliseconds 500
      }
      return $text.ToString()
    }
    Start-Sleep -Milliseconds 100
  }
  return $null
}

function AnswerPasswordDialog($dialog, $password) {
  $field = [ZorcrateWin]::GetDlgItem($dialog, $IDC_ASK_PASSWORD)
  if ($field -eq [IntPtr]::Zero) { return $false }
  [void][ZorcrateWin]::SendMessageW($field, $WM_SETTEXT, [IntPtr]::Zero, $password)
  [void][ZorcrateWin]::PostMessageW($dialog, $WM_COMMAND, [IntPtr]$IDOK, [IntPtr]::Zero)
  return $true
}

# --------------------------------------------------------------------------
# Данные для проверки
# --------------------------------------------------------------------------

Set-Content -Path $log -Value "" -Encoding UTF8
Get-Process zorcrate-gui -ErrorAction SilentlyContinue | Stop-Process -Force
Remove-Item $root -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force "$root\src" | Out-Null

# Короткий текст, имя и содержимое с кириллицей, файл крупнее буфера
# шифрования: последний проверяет не только первую порцию данных.
Set-Content -Path "$root\src\readme.txt" -Value "Zorcrate password test" -Encoding UTF8
Set-Content -Path "$root\src\русский.txt" -Value "Проверка кодировки имён" -Encoding UTF8
$bytes = New-Object byte[] 300000
(New-Object System.Random 12345).NextBytes($bytes)
[IO.File]::WriteAllBytes("$root\src\big.bin", $bytes)

$expected = @{}
Get-ChildItem "$root\src" -File | ForEach-Object {
  $expected[$_.Name] = (Get-FileHash $_.FullName -Algorithm SHA256).Hash
}

Set-Location "$root\src"
& $zorcrate a -p parol123 --aes 256 "$root\aes.zip" readme.txt русский.txt big.bin | Out-Null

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
  Get-Process zorcrate-gui -ErrorAction SilentlyContinue | Stop-Process -Force
  Start-Sleep -Milliseconds 300
  Remove-Item "$root\out" -Recurse -Force -ErrorAction SilentlyContinue
  New-Item -ItemType Directory -Force "$root\out" | Out-Null
  Copy-Item $archive ("$root\out\archive" + [IO.Path]::GetExtension($archive))

  $copy = "$root\out\archive" + [IO.Path]::GetExtension($archive)
  $process = Start-Process -FilePath $gui -ArgumentList $copy -PassThru
  $main = WaitFor { FindByClassOf "ZorcrateMainWindow" $process } 20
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
  [void][ZorcrateWin]::PostMessageW($app.window, $WM_COMMAND,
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

  [void][ZorcrateWin]::PostMessageW($ask, $WM_COMMAND, [IntPtr]$IDCANCEL, [IntPtr]::Zero)
  Start-Sleep -Seconds 3
  # Отказ от ввода — это отмена, а не поломка архива: окно с ошибкой здесь
  # только пугало бы, о случившемся сообщает строка состояния.
  $box = [ZorcrateWin]::FindWindowW("#32770", "Zorcrate")
  Check "окна с ошибкой не появилось" ($box -eq [IntPtr]::Zero -or -not [ZorcrateWin]::IsWindowVisible($box))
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
  Get-Process zorcrate-gui -ErrorAction SilentlyContinue | Stop-Process -Force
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

  $main = WaitFor { FindByClass "ZorcrateMainWindow" } 20
  Check "окно программы открылось" ($main -ne [IntPtr]::Zero)
  if ($main -eq [IntPtr]::Zero) {
    Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
    return
  }
  Start-Sleep -Milliseconds 1200

  # Пароль уже известен, поэтому распаковка не должна спрашивать заново.
  [void][ZorcrateWin]::PostMessageW($main, $WM_COMMAND,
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

# --------------------------------------------------------------------------
# Внешний вид: значок, сведения о версии, масштаб экрана
# --------------------------------------------------------------------------
#
# Всё это даёт манифест и файл ресурсов. Проверка нужна потому, что их
# отсутствие ничего не ломает — программа просто выглядит чужой: значок
# стандартный, свойства файла пустые, окно на экране с масштабом больше
# 100% мутное. Такое не заметишь, пока не посмотришь.

# Рисование нужно только для сравнения значков.
Add-Type -AssemblyName System.Drawing

# Сравнивает два рисунка по точкам. Сравнение описателей значков
# бессмысленно: системный значок в каждом процессе свой описатель.
function BitmapsEqual($a, $b) {
  if ($a.Width -ne $b.Width -or $a.Height -ne $b.Height) { return $false }
  for ($y = 0; $y -lt $a.Height; $y += 2) {
    for ($x = 0; $x -lt $a.Width; $x += 2) {
      if ($a.GetPixel($x, $y).ToArgb() -ne $b.GetPixel($x, $y).ToArgb()) {
        return $false
      }
    }
  }
  return $true
}

# --------------------------------------------------------------------------
# Читаемость подписей
# --------------------------------------------------------------------------
#
# Самая дорогая ошибка оформления — не кривой отступ, а подпись цветом
# фона: пункт на месте, щелчок работает, а прочесть нечего. Так и вышло
# с панелью инструментов: она при включённом оформлении рисует подписи
# не заданным цветом, а своим, и в тёмной теме они оказались чёрными на
# тёмном. Одной точкой это не поймать — подпись тонкая, — поэтому окно
# снимается целиком и в полосе считаются самая тёмная и самая светлая
# точки. Нет светлых при тёмном фоне — значит, подписи не видно.

# Снимок окна в рисунок. Рабочий стол в него не попадает.
function WindowBitmap($window) {
  $rect = New-Object ZorcrateWin+RECT
  if (-not [ZorcrateWin]::GetWindowRect($window, [ref]$rect)) { return $null }
  $width = $rect.right - $rect.left
  $height = $rect.bottom - $rect.top
  if ($width -le 0 -or $height -le 0) { return $null }
  $bitmap = New-Object System.Drawing.Bitmap($width, $height)
  $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
  $dc = $graphics.GetHdc()
  # 2 — рисовать вместе с содержимым, нарисованным через двойную
  # буферизацию; без этого список выходит пустым.
  $drawn = [ZorcrateWin]::PrintWindow($window, $dc, 2)
  $graphics.ReleaseHdc($dc)
  $graphics.Dispose()
  if (-not $drawn) { $bitmap.Dispose(); return $null }
  return $bitmap
}

# Сколько строк полосы содержат светлые точки. Для подписи это
# показатель куда надёжнее самой светлой точки: светлой может оказаться
# и черта-разделитель, и рамка окна, а строк у них одна-две. У
# читаемого текста их столько, какова высота букв, помноженная на число
# строк текста.
function BrightRows($bitmap, $left, $top, $right, $bottom) {
  $rows = 0
  if ($right -gt $bitmap.Width) { $right = $bitmap.Width }
  if ($bottom -gt $bitmap.Height) { $bottom = $bitmap.Height }
  for ($y = $top; $y -lt $bottom; $y++) {
    for ($x = $left; $x -lt $right; $x++) {
      $c = $bitmap.GetPixel($x, $y)
      if ((($c.R + $c.G + $c.B) / 3) -ge 190) { $rows++; break }
    }
  }
  return $rows
}

# Самая тёмная и самая светлая точки полосы рисунка.
function BandRange($bitmap, $left, $top, $right, $bottom) {
  $low = 256
  $high = -1
  if ($right -gt $bitmap.Width) { $right = $bitmap.Width }
  if ($bottom -gt $bitmap.Height) { $bottom = $bitmap.Height }
  for ($y = $top; $y -lt $bottom; $y++) {
    for ($x = $left; $x -lt $right; $x++) {
      $c = $bitmap.GetPixel($x, $y)
      $value = [int](($c.R + $c.G + $c.B) / 3)
      if ($value -lt $low) { $low = $value }
      if ($value -gt $high) { $high = $value }
    }
  }
  return @($low, $high)
}

# Подписи на панели инструментов и в выпадающем меню при тёмной теме.
function CheckReadable {
  Note "=== читаемость подписей в тёмной теме ==="

  $before = $null
  try {
    $before = (Get-ItemProperty -LiteralPath "HKCU:\Software\Zorcrate" `
               -Name Theme -ErrorAction Stop).Theme
  } catch { }
  New-Item -Path "HKCU:\Software\Zorcrate" -Force | Out-Null
  Set-ItemProperty -LiteralPath "HKCU:\Software\Zorcrate" -Name Theme -Value "dark"

  $process = Start-Process -FilePath $gui -PassThru
  try {
    $window = WaitFor { FindByClassOf "ZorcrateMainWindow" $process } 10
    if ($window -eq [IntPtr]::Zero) {
      Check "окно для проверки подписей открылось" $false ""
      return
    }
    [void][ZorcrateWin]::SetForegroundWindow($window)
    Start-Sleep -Milliseconds 800

    $bitmap = WindowBitmap $window
    if ($bitmap -eq $null) {
      Check "окно нарисовало себя" $false ""
      return
    }
    try {
      # Полоса панели инструментов: от низа полосы меню и 26 точек вниз.
      $info = New-Object ZorcrateWin+MENUBARINFO
      $info.cbSize = [Runtime.InteropServices.Marshal]::SizeOf($info)
      $top = 56
      $rect = New-Object ZorcrateWin+RECT
      if ([ZorcrateWin]::GetMenuBarInfo($window, -3, 0, [ref]$info) -and
          [ZorcrateWin]::GetWindowRect($window, [ref]$rect)) {
        $top = $info.rcBar.bottom - $rect.top + 2
      }
      $range = BandRange $bitmap 4 $top 240 ($top + 26)
      Check "подписи на панели инструментов светлее фона" `
            ($range[0] -le 60 -and $range[1] -ge 190) `
            ("самая тёмная " + $range[0] + ", самая светлая " + $range[1])
    } finally {
      $bitmap.Dispose()
    }

    # Выпадающее меню — отдельное окно, в снимок главного оно не
    # попадает. Открывается сообщением, как от Alt+Ф.
    [void][ZorcrateWin]::PostMessageW($window, 0x0112, [IntPtr]0xF100,
                                 [IntPtr]0x0444)
    $popup = WaitFor { FindByClass "#32768" } 5
    if ($popup -eq [IntPtr]::Zero) {
      Check "выпадающее меню открылось" $false ""
    } else {
      Start-Sleep -Milliseconds 400
      $menu = WindowBitmap $popup
      if ($menu -eq $null) {
        Check "меню нарисовало себя" $false ""
      } else {
        try {
          # Полоса берётся правее места под отметку и ниже первого
          # пункта. Место под отметку система рисует своим цветом, то
          # есть белым, а первый пункт при открытии с клавиатуры
          # выделен — у выделенного подпись белая в любом случае. Ни то,
          # ни другое о читаемости остальных пунктов не говорит.
          $rows = BrightRows $menu 40 ([int]($menu.Height / 3)) `
                             ($menu.Width - 20) ($menu.Height - 4)
          Check "подписи в меню светлее фона" ($rows -ge 10) `
                ("строк со светлыми точками: " + $rows)
        } finally {
          $menu.Dispose()
        }
      }
      [void][ZorcrateWin]::PostMessageW($popup, 0x0100, [IntPtr]27, [IntPtr]0)
      Start-Sleep -Milliseconds 300
    }
  } finally {
    if (-not $process.HasExited) {
      Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
    }
    if ($before) {
      Set-ItemProperty -LiteralPath "HKCU:\Software\Zorcrate" -Name Theme `
                       -Value $before
    } else {
      Remove-ItemProperty -LiteralPath "HKCU:\Software\Zorcrate" -Name Theme `
                          -Force -ErrorAction SilentlyContinue
    }
  }
}

function CheckAppearance {
  Note "=== внешний вид и масштаб ==="

  $icons = [ZorcrateWin]::ExtractIconExW($gui, -1, $null, $null, 0)
  Check "в программе есть значок" ($icons -ge 1) "найдено значков: $icons"

  $version = (Get-Item $gui).VersionInfo.FileVersion
  Check "сведения о версии записаны" (-not [string]::IsNullOrWhiteSpace($version)) `
        "версия: '$version'"

  Get-Process zorcrate-gui -ErrorAction SilentlyContinue | Stop-Process -Force
  $process = Start-Process -FilePath $gui -PassThru
  $window = WaitFor { FindByClassOf "ZorcrateMainWindow" $process } 10
  Check "окно программы открылось" ($window -ne [IntPtr]::Zero) ""

  if ($window -ne [IntPtr]::Zero) {
    $awareness = -1
    try {
      $context = [ZorcrateWin]::GetWindowDpiAwarenessContext($window)
      $awareness = [ZorcrateWin]::GetAwarenessFromDpiAwarenessContext($context)
    } catch {
      $awareness = -2   # система старше Windows 10 1607
    }
    Check "манифест объявил слежение за масштабом экрана" ($awareness -eq 2) `
          "получено: $awareness (0 — манифест не подействовал)"

    # Значок в файле и значок окна — разные вещи: первый показывает
    # Проводник, второй задаёт класс окна. Пока класс его не задавал,
    # в заголовке и на панели задач висел безликий системный
    # прямоугольник, а проверка выше этого не замечала.
    $same = $true
    try {
      $handle = [ZorcrateWin]::ClassIcon($window)
      if ($handle -eq [IntPtr]::Zero) {
        $same = $true
      } else {
        $ours = [System.Drawing.Icon]::FromHandle($handle).ToBitmap()
        $stock = [System.Drawing.SystemIcons]::Application.ToBitmap()
        $same = BitmapsEqual $ours $stock
        $ours.Dispose(); $stock.Dispose()
      }
    } catch {
      $same = $true
    }
    Check "у окна свой значок, а не системный" (-not $same) ""

    # Диалог связи форматов. Применять в нём ничего нельзя: он пишет в
    # реестр, а это дело отдельного набора проверок. Здесь важно, что он
    # достижим из меню и собран целиком — отметка на каждый формат.
    [void][ZorcrateWin]::PostMessageW($window, $WM_COMMAND, [IntPtr]$IDM_TOOLS_ASSOC,
                                 [IntPtr]::Zero)
    $dialog = WaitFor { FindByTitle "Связать форматы с Zorcrate" } 5
    Check "диалог связи форматов открывается из меню" `
          ($dialog -ne [IntPtr]::Zero) ""

    if ($dialog -ne [IntPtr]::Zero) {
      $expected = @(".zip", ".7z", ".rar", ".tar", ".iso", ".cab", ".gz",
                    ".tgz", ".bz2")
      $wrong = ""
      for ($i = 0; $i -lt $expected.Count; $i++) {
        $box = [ZorcrateWin]::GetDlgItem($dialog, $IDC_ASSOC_FIRST + $i)
        $text = New-Object Text.StringBuilder 64
        if ($box -ne [IntPtr]::Zero) {
          [void][ZorcrateWin]::GetWindowTextW($box, $text, 64)
        }
        if ($box -eq [IntPtr]::Zero -or $text.ToString() -ne $expected[$i]) {
          $wrong += "$($expected[$i]) "
        }
      }
      Check "в диалоге есть отметка на каждый формат" ($wrong -eq "") $wrong

      [void][ZorcrateWin]::PostMessageW($dialog, $WM_COMMAND, [IntPtr]$IDCANCEL,
                                   [IntPtr]::Zero)
      Start-Sleep -Milliseconds 500
    }
  }

  if ($process -ne $null) {
    Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
  }
}

# --------------------------------------------------------------------------
# Окно установщика
#
# Молчаливую установку проверяет setup-checks.ps1, но до окна он не
# добирается: окон у подключения по SSH нет. Здесь проверяется только
# само окно — что оно открывается, заполнено и что выбор «только для
# меня» отключает команды меню Проводника. Ничего не ставится: окно
# закрывается отказом.
# --------------------------------------------------------------------------
function CheckSetupWindow {
  $setup = "C:\zorcratetest\zorcrate-setup.exe"
  if (-not (Test-Path -LiteralPath $setup)) {
    Note "  (окно установщика не проверялось: нет zorcrate-setup.exe)"
    return
  }

  $version = (Get-Item -LiteralPath $setup).VersionInfo.FileVersion
  $process = Start-Process -FilePath $setup -PassThru
  try {
    $window = WaitFor { FindByTitle ("Установка Zorcrate " + $version) } 10
    Check "окно установщика открывается" ($window -ne [IntPtr]::Zero) ""
    if ($window -eq [IntPtr]::Zero) { return }

    $directory = [ZorcrateWin]::ControlText(
        [ZorcrateWin]::GetDlgItem($window, $IDC_SETUP_DIRECTORY))
    Check "каталог установки предложен" ($directory -match "\\Zorcrate$") $directory
    $wasProgramFiles = $directory

    $missing = ""
    foreach ($id in @($IDC_SETUP_SCOPE_ALL, $IDC_SETUP_SCOPE_USER,
                      $IDC_SETUP_ASSOCIATE, $IDC_SETUP_SHELL_MENU,
                      $IDC_SETUP_START_MENU)) {
      if ([ZorcrateWin]::GetDlgItem($window, $id) -eq [IntPtr]::Zero) {
        $missing += "$id "
      }
    }
    Check "в окне есть выбор «для кого» и три отметки" ($missing -eq "") $missing

    # Главное поведение окна: установка только для себя не предлагает
    # команд меню Проводника. Запись о них читается лишь из ветви всей
    # машины, а библиотека лежала бы в каталоге этого пользователя.
    $radio = [ZorcrateWin]::GetDlgItem($window, $IDC_SETUP_SCOPE_USER)
    if ($radio -ne [IntPtr]::Zero) {
      [void][ZorcrateWin]::PostMessageW($radio, $BM_CLICK, [IntPtr]::Zero,
                                   [IntPtr]::Zero)
      Start-Sleep -Milliseconds 500
      $box = [ZorcrateWin]::GetDlgItem($window, $IDC_SETUP_SHELL_MENU)
      Check "выбор «только для меня» отключает команды меню" `
            (-not [ZorcrateWin]::IsWindowEnabled($box)) ""

      $directory = [ZorcrateWin]::ControlText(
          [ZorcrateWin]::GetDlgItem($window, $IDC_SETUP_DIRECTORY))
      Check "и меняет каталог на свой" `
            ($directory -ne $wasProgramFiles -and $directory -match "\\Zorcrate$") `
            $directory
    }

    [void][ZorcrateWin]::PostMessageW($window, $WM_COMMAND, [IntPtr]$IDCANCEL,
                                 [IntPtr]::Zero)
    Start-Sleep -Milliseconds 500
    Check "окно закрывается отказом, ничего не поставив" `
          ($process.HasExited -and
           -not (Test-Path -LiteralPath (Join-Path $env:LOCALAPPDATA "Programs\Zorcrate"))) ""
  } finally {
    if (-not $process.HasExited) {
      Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
    }
  }
}

# --------------------------------------------------------------------------
# Оформление: светлое и тёмное
#
# Проверяется цветом точек в собственном окне программы, а не снимком
# экрана: снимок захватил бы весь рабочий стол, а здесь нужно знать
# ровно одно — какого цвета вышли панель, список, строка состояния и
# полоса меню. Полоса меню отдельно потому, что системные цвета меню при
# тёмной теме Windows не меняются и программа рисует её сама; если эта
# отрисовка отвалится, полоса окажется светлой при тёмном окне.
# --------------------------------------------------------------------------
function CheckTheme {
  $before = $null
  try {
    $before = (Get-ItemProperty -LiteralPath "HKCU:\Software\Zorcrate" `
               -Name Theme -ErrorAction Stop).Theme
  } catch { }

  $process = Start-Process -FilePath $gui -PassThru
  try {
    $window = WaitFor { FindByClassOf "ZorcrateMainWindow" $process } 10
    if ($window -eq [IntPtr]::Zero) {
      Check "окно для проверки оформления открылось" $false ""
      return
    }
    [void][ZorcrateWin]::SetForegroundWindow($window)
    Start-Sleep -Milliseconds 400

    $width = [ZorcrateWin]::ClientWidth($window)
    $height = [ZorcrateWin]::ClientHeight($window)
    $middleX = [int]($width / 2)

    # Три точки: пустое место на панели инструментов, середина списка,
    # строка состояния.
    $points = @(@(($width - 12), 10),
                @($middleX, [int]($height / 2)),
                @($middleX, ($height - 6)))

    foreach ($pair in @(@($IDM_VIEW_THEME_DARK, "тёмное", 0, 100),
                        @($IDM_VIEW_THEME_LIGHT, "светлое", 170, 255))) {
      [void][ZorcrateWin]::PostMessageW($window, $WM_COMMAND, [IntPtr]$pair[0],
                                   [IntPtr]::Zero)
      Start-Sleep -Milliseconds 700

      $values = @()
      foreach ($point in $points) {
        $values += [ZorcrateWin]::ClientBrightness($window, $point[0], $point[1])
      }
      $inside = ($values | Where-Object { $_ -ge $pair[2] -and $_ -le $pair[3] }).Count
      Check ("$($pair[1]) оформление: окно, список и строка состояния") `
            ($inside -eq $values.Count) ("яркости: " + ($values -join ", "))

      $menu = [ZorcrateWin]::MenuBarBrightness($window)
      Check ("$($pair[1]) оформление: полоса меню") `
            ($menu -ge $pair[2] -and $menu -le $pair[3]) ("яркость: " + $menu)
    }

    # Выбор обязан переживать перезапуск: иначе человеку придётся
    # выбирать тему каждый раз заново.
    [void][ZorcrateWin]::PostMessageW($window, $WM_COMMAND, [IntPtr]$IDM_VIEW_THEME_DARK,
                                 [IntPtr]::Zero)
    Start-Sleep -Milliseconds 500
    $saved = $null
    try {
      $saved = (Get-ItemProperty -LiteralPath "HKCU:\Software\Zorcrate" `
                -Name Theme -ErrorAction Stop).Theme
    } catch { }
    Check "выбор оформления сохранён" ($saved -eq "dark") ("записано: " + $saved)
  } finally {
    if (-not $process.HasExited) {
      Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
    }
    # Возвращаем, как было.
    if ($before) {
      Set-ItemProperty -LiteralPath "HKCU:\Software\Zorcrate" -Name Theme `
                       -Value $before
    } else {
      Remove-Item -LiteralPath "HKCU:\Software\Zorcrate" -Force `
                  -ErrorAction SilentlyContinue
    }
  }
}

# Срыв внутри проверки не должен проходить молчком: без этого набор
# просто не досчитывает проверок, и понять, что часть не выполнялась,
# можно лишь по их числу.
function Run($name, $body) {
  try {
    & $body
  } catch {
    $script:failed++
    Note ("  ПРОВАЛ  " + $name + " — сорвалось: " + $_.Exception.Message)
  }
}

# --------------------------------------------------------------------------
# Создание tar и tar.gz из графической программы
#
# Путь создания у графической программы свой, не общий с консольной:
# свои настройки, свой обход файлов, своё окно хода работы. Поэтому
# проверяется он отдельно, и именно на tar — формате, где размер файла
# обязан быть известен до записи данных, а поток закрывается в особом
# порядке: сначала архив, потом сжатие.
# --------------------------------------------------------------------------
# Слепок дерева файлов: путь относительно корня и контрольная сумма.
# Сравнение списков имён ничего не доказывает — сверяется содержимое.
function Sha256Map($root) {
  $map = @{}
  foreach ($file in Get-ChildItem -LiteralPath $root -Recurse -File) {
    $relative = $file.FullName.Substring($root.Length).TrimStart("\")
    $map[$relative] = (Get-FileHash -LiteralPath $file.FullName `
                       -Algorithm SHA256).Hash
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

# Форматы в списке окна создания: номер в списке — это порядок строк,
# расширение — то, что список обязан подставить в имя, и признак в самом
# файле, по которому видно, что создан именно этот формат, а не zip с
# чужим расширением.
#
# Шифрование есть только в zip, и для остальных форматов поля пароля
# обязаны быть отключены: человек, набравший пароль и получивший архив
# без защиты, считал бы данные защищёнными.
$createFormats = @(
  @{ name = "ZIP";    extension = ".zip";
     offset = 0;   magic = @(0x50, 0x4B, 0x03, 0x04); crypto = $true },
  @{ name = "7z";     extension = ".7z";
     offset = 0;   magic = @(0x37, 0x7A, 0xBC, 0xAF, 0x27, 0x1C); crypto = $false },
  @{ name = "TAR";    extension = ".tar";
     offset = 257; magic = @(0x75, 0x73, 0x74, 0x61, 0x72); crypto = $false },
  @{ name = "TAR.GZ"; extension = ".tar.gz";
     offset = 0;   magic = @(0x1F, 0x8B); crypto = $false }
)

# Байты файла в заданном месте. У tar опознавательная строка лежит не в
# начале, а со смещения 257 — поэтому место задаётся, а не угадывается.
function BytesAt($path, $offset, $expected) {
  try { $stream = [IO.File]::OpenRead($path) } catch { return $false }
  try {
    [void]$stream.Seek($offset, [IO.SeekOrigin]::Begin)
    $buffer = New-Object byte[] $expected.Count
    if ($stream.Read($buffer, 0, $expected.Count) -ne $expected.Count) {
      return $false
    }
    for ($i = 0; $i -lt $expected.Count; $i++) {
      if ($buffer[$i] -ne $expected[$i]) { return $false }
    }
    return $true
  } finally { $stream.Close() }
}

function CheckCreateFormats {
  $work = "C:\zorcratetest\формат-проба"
  $sources = "$work\исходные"
  Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
  New-Item -Path $sources -ItemType Directory -Force | Out-Null
  Set-Content -Path "$sources\записка.txt" -Value "содержимое для проверки" `
              -Encoding UTF8
  New-Item -Path "$sources\вложено" -ItemType Directory -Force | Out-Null
  Set-Content -Path "$sources\вложено\второй.txt" -Value "ещё один" `
              -Encoding UTF8
  $expected = Sha256Map $sources

  $number = 0
  foreach ($format in $createFormats) {
    $index = $number
    $number++
    # Имя не набирается руками: его предлагает само окно, а расширение в
    # нём обязан поменять выбор формата. Ради этого проверка и есть —
    # до списка форматов другого способа получить не zip не было.
    $archive = "$sources" + $format.extension
    $process = Start-Process -FilePath $gui `
                             -ArgumentList @("--add", $sources) -PassThru
    try {
      $dialog = WaitFor { FindByTitle "Создание архива" } 10
      if ($dialog -eq [IntPtr]::Zero) {
        Check "диалог создания открылся ($($format.name))" $false ""
        continue
      }

      $combo = [ZorcrateWin]::GetDlgItem($dialog, $IDC_FORMAT)
      [void][ZorcrateWin]::SendMessagePtrW($combo, $CB_SETCURSEL, [IntPtr]$index,
                                      [IntPtr]::Zero)
      # Окно узнаёт о выборе из списка этим сообщением — ровно его
      # присылает система, когда человек щёлкает по строке списка.
      [void][ZorcrateWin]::SendMessagePtrW(
          $dialog, $WM_COMMAND,
          [IntPtr](($CBN_SELCHANGE -shl 16) -bor $IDC_FORMAT), $combo)

      $typed = [ZorcrateWin]::ControlText(
          [ZorcrateWin]::GetDlgItem($dialog, $IDC_ARCHIVE_PATH))
      Check "$($format.name): список подставил расширение в имя" `
            ($typed -eq $archive) ("в поле: " + $typed)

      $allowed = [ZorcrateWin]::IsWindowEnabled(
          [ZorcrateWin]::GetDlgItem($dialog, $IDC_PASSWORD))
      Check "$($format.name): пароль спрашивается там, где шифрование есть" `
            ($allowed -eq $format.crypto) ("поле пароля доступно: " + $allowed)

      [void][ZorcrateWin]::PostMessageW($dialog, $WM_COMMAND, [IntPtr]$IDOK,
                                   [IntPtr]::Zero)

      $appeared = $false
      for ($i = 0; $i -lt 150; $i++) {
        if (Test-Path -LiteralPath $archive) { $appeared = $true; break }
        Start-Sleep -Milliseconds 200
      }
      Check "$($format.name): окно создало $($format.extension)" $appeared ""
      if (-not $appeared) { continue }

      Start-Sleep -Milliseconds 500
      Check "$($format.name): в файле и правда этот формат" `
            (BytesAt $archive $format.offset $format.magic) `
            "первые байты не те"

      # Сверяется содержимое, а не вывод списка: совпадение имён
      # ничего не доказывает, а разбирать текст, пришедший из чужой
      # кодовой страницы консоли, — отдельный источник ложных провалов.
      $into = "$work\извлечено$number"
      & $zorcrate x $archive -o $into --overwrite | Out-Null
      $got = if (Test-Path -LiteralPath "$into\исходные") {
        Sha256Map "$into\исходные"
      } else { @{} }
      Check "$($format.name): распаковывается в те же файлы" `
            (SameTree $expected $got) `
            ("файлов: " + $got.Count + ", ожидалось " + $expected.Count)
    } finally {
      if (-not $process.HasExited) {
        Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
      }
      Get-Process zorcrate-gui -ErrorAction SilentlyContinue | Stop-Process -Force
      Start-Sleep -Milliseconds 300
    }
  }
  Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}

Run "внешний вид" { CheckAppearance }
Run "создание архивов из окна" { CheckCreateFormats }
Run "оформление" { CheckTheme }
Run "читаемость подписей" { CheckReadable }
Run "окно установщика" { CheckSetupWindow }

Get-Process zorcrate-gui -ErrorAction SilentlyContinue | Stop-Process -Force
Note ""
Note ("итог: пройдено $passed, провалено $failed")
Note "=== проверка завершена ==="
