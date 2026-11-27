# Проверяет интерфейс на экране с масштабом 150%.
#
# Отдельно от gui-checks-worker.ps1 потому, что меняет масштаб экрана
# всей машины. Возвращает его обратно всегда, в том числе при ошибке,
# но в обычный набор проверок такое вмешательство ставить не стоит.
#
#   scripts/windows/vm.sh put build-win/zorcrate-gui.exe C:/zorcratetest/zorcrate-gui.exe
#   scripts/windows/vm.sh put scripts/windows/set-scale.ps1 \
#                            C:/zorcratetest/set-scale.ps1
#   scripts/windows/vm.sh insession tests/windows/scale-checks.ps1
#
# Что именно ловится. Объявить в манифесте слежение за масштабом мало:
# система начинает отдавать настоящие точки, и если размеры не
# пересчитать, интерфейс останется мелким. Пересчитать тоже мало:
# панель инструментов измеряет подписи один раз при добавлении кнопок,
# и после смены шрифта «Добавить» превращалось в «Доба…».
$ErrorActionPreference = "Continue"
[Console]::OutputEncoding = [Text.Encoding]::UTF8

$gui = "C:\zorcratetest\zorcrate-gui.exe"
$archive = "C:\zorcratetest\test.7z"
$setScale = "C:\zorcratetest\set-scale.ps1"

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

Add-Type -Namespace Zorcrate -Name W -MemberDefinition @"
[DllImport("user32.dll", CharSet=CharSet.Unicode)]
public static extern System.IntPtr FindWindowW(string cls, string title);
[DllImport("user32.dll", CharSet=CharSet.Unicode)]
public static extern System.IntPtr FindWindowExW(System.IntPtr parent, System.IntPtr after,
                                                 string cls, string title);
[DllImport("user32.dll", CharSet=CharSet.Unicode)]
public static extern System.IntPtr SendMessageW(System.IntPtr h, uint m,
                                                System.IntPtr w, System.IntPtr l);
[DllImport("user32.dll")] public static extern uint GetDpiForWindow(System.IntPtr h);
[DllImport("user32.dll")]
public static extern int GetWindowThreadProcessId(System.IntPtr h, out int process);
"@

function FindMain { return [Zorcrate.W]::FindWindowW("ZorcrateMainWindow", [NullString]::Value) }

# Окно возвращается только своё. Искать по одному классу нельзя: сразу
# после Stop-Process прежнее окно ещё существует, его и находили — оно
# отвечало на сообщения, а затем исчезало, и все размеры приходили
# нулями.
function StartGui {
  Get-Process zorcrate-gui -ErrorAction SilentlyContinue | ForEach-Object {
    $_.Kill()
    [void]$_.WaitForExit(5000)
  }
  $process = Start-Process -FilePath $gui -ArgumentList $archive -PassThru
  for ($i = 0; $i -lt 100; $i++) {
    $w = FindMain
    if ($w -ne [IntPtr]::Zero) {
      $owner = 0
      [void][Zorcrate.W]::GetWindowThreadProcessId($w, [ref]$owner)
      if ($owner -eq $process.Id) {
        Start-Sleep -Milliseconds 700
        return $w
      }
    }
    Start-Sleep -Milliseconds 100
  }
  return [IntPtr]::Zero
}

# Ширины столбцов списка и ширина кнопки панели: и то и другое должно
# вырасти вместе с масштабом.
#
# Имя не Measure: псевдонимы в PowerShell важнее функций, и Measure —
# это Measure-Object. Вызов молча уходил в него, все числа приходили
# пустыми, а проверки при этом проходили — сравнивать было нечего.
function ReadMetrics($window) {
  $result = @{ dpi = [Zorcrate.W]::GetDpiForWindow($window); columns = @(); button = 0 }
  $list = [Zorcrate.W]::FindWindowExW($window, [IntPtr]::Zero, "SysListView32",
                                 [NullString]::Value)
  if ($list -ne [IntPtr]::Zero) {
    for ($i = 0; $i -lt 5; $i++) {
      # LVM_GETCOLUMNWIDTH = LVM_FIRST + 29
      $result.columns += [int][Zorcrate.W]::SendMessageW($list, 0x101D, [IntPtr]$i,
                                                    [IntPtr]::Zero)
    }
  }
  # Панель меряется только тем, что не требует передавать указатель:
  # между процессами указатель не переносится, и сообщение вроде
  # TB_GETITEMRECT заставит панель писать ответ по чужому адресу. Это
  # не теоретическая опасность — так проверяемая программа и падала,
  # с кодом 0xC000041D, «исключение в оконной процедуре».
  #
  # Размер кнопки (TB_GETBUTTONSIZE) возвращается числом, а не через
  # указатель, и растёт вместе со шрифтом. Размеры окон тут не годятся
  # вовсе: PowerShell о масштабе не осведомлён, и система подменяет
  # ему все прямоугольники уменьшенными.
  $bar = [Zorcrate.W]::FindWindowExW($window, [IntPtr]::Zero, "ToolbarWindow32",
                                [NullString]::Value)
  if ($bar -ne [IntPtr]::Zero) {
    # TB_GETBUTTONSIZE = WM_USER + 58
    $size = [int][Zorcrate.W]::SendMessageW($bar, 0x043A, [IntPtr]::Zero, [IntPtr]::Zero)
    $result.button = $size -band 0xFFFF
  }
  return $result
}

function SetScale($percent) {
  & powershell -NoProfile -ExecutionPolicy Bypass -File $setScale $percent
}

# Возвращать надо тот масштаб, который был, а не предполагаемые 100%:
# иначе проверка однажды молча переставит чужую настройку.
function CurrentScale {
  $answer = & powershell -NoProfile -ExecutionPolicy Bypass -File $setScale
  if ($answer -match "текущий масштаб: (\d+)%") { return [int]$Matches[1] }
  return 100
}

$original = CurrentScale
Write-Output "исходный масштаб экрана: $original%"
try {
  Write-Output "=== масштаб 150% ==="

  $window = StartGui
  Check "окно открылось при 100%" ($window -ne [IntPtr]::Zero)
  if ($window -eq [IntPtr]::Zero) { throw "окна нет, дальше проверять нечего" }
  $before = ReadMetrics $window
  Check "при 100% масштаб окна 96" ($before.dpi -eq 96) "получено: $($before.dpi)"

  SetScale 150 | Out-Null
  Start-Sleep -Seconds 2
  $after = ReadMetrics $window

  Check "окно узнало о новом масштабе" ($after.dpi -eq 144) `
        "получено: $($after.dpi)"

  $grown = $before.columns.Count -eq 5 -and $after.columns.Count -eq 5
  for ($i = 0; $i -lt $before.columns.Count; $i++) {
    $expected = [Math]::Round($before.columns[$i] * 1.5)
    if ([Math]::Abs($after.columns[$i] - $expected) -gt 2) { $grown = $false }
  }
  Check "столбцы пересчитаны в полтора раза" $grown `
        "было $($before.columns -join ','), стало $($after.columns -join ',')"

  # Панель могла не измерить подписи заново: тогда кнопки останутся
  # прежней ширины, а шрифт вырастет, и текст обрежется.
  #
  # Полутора раз тут ждать не следует: TB_GETBUTTONSIZE отдаёт не
  # пересчитанную ширину, а ширину по меркам шрифта, и она растёт
  # иначе — 87 точек против 118. Важно само отличие: без пересчёта
  # ширина остаётся ровно прежней.
  Check "кнопки панели расширились под новый шрифт" `
        ($before.button -gt 0 -and $after.button -ge $before.button * 1.3) `
        "ширина кнопки была $($before.button), стала $($after.button)"

  # Второй случай: окно, созданное уже на большом масштабе.
  $window = StartGui
  Check "окно открылось заново при 150%" ($window -ne [IntPtr]::Zero)
  if ($window -ne [IntPtr]::Zero) {
    $fresh = ReadMetrics $window
    Check "новое окно сразу в нужном масштабе" ($fresh.dpi -eq 144) `
          "получено: $($fresh.dpi)"
    Check "у нового окна те же размеры, что у пересчитанного" `
          (($fresh.columns -join ',') -eq ($after.columns -join ',')) `
          "стало $($fresh.columns -join ','), ожидалось $($after.columns -join ',')"
  }
} finally {
  SetScale $original | Out-Null
  Get-Process zorcrate-gui -ErrorAction SilentlyContinue | Stop-Process -Force
}

Write-Output ""
Write-Output "итог: пройдено $passed, провалено $failed"
if ($failed -gt 0) { exit 1 }
