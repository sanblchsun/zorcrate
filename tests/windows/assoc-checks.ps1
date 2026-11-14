# Проверяет связь расширений файлов с Zor.
#
# Отдельно от остальных наборов потому, что пишет в реестр текущего
# пользователя. Все записи снимаются в конце, в том числе при ошибке, а
# исходное состояние запоминается и восстанавливается.
#
#   scripts/windows/vm.sh put build-win/zor.exe C:/zortest/zor.exe
#   scripts/windows/vm.sh put build-win/zor-gui.exe C:/zortest/zor-gui.exe
#   scripts/windows/vm.sh script tests/windows/assoc-checks.ps1
#
# Что именно ловится. Записать ключи мало: значок берётся не из списка
# «Открыть с помощью», а у того типа файла, который расширению назначен,
# и номер значка в реестре должен попасть ровно в тот ресурс, который
# имелся в виду. Ошибка в номере ничем себя не выдаёт — Проводник молча
# нарисует чужой значок. Поэтому значок вынимается из программы по тому
# самому номеру, который записан в реестр, и сверяется с остальными.
$ErrorActionPreference = "Continue"
[Console]::OutputEncoding = [Text.Encoding]::UTF8

$zor = "C:\zortest\zor.exe"
$gui = "C:\zortest\zor-gui.exe"

# Номера значков повторены здесь нарочно, а не вычитаны из программы:
# проверка должна знать ожидаемое независимо от проверяемого. Если
# icon_ids.h разойдётся с этим списком, это и есть та самая ошибка.
$formats = @(
  @{ ext = ".zip"; progid = "Zor.zip"; title = "Архив ZIP"; icon = 2 },
  @{ ext = ".7z";  progid = "Zor.7z";  title = "Архив 7z";  icon = 3 },
  @{ ext = ".rar"; progid = "Zor.rar"; title = "Архив RAR"; icon = 4 },
  @{ ext = ".tar"; progid = "Zor.tar"; title = "Архив tar"; icon = 5 },
  @{ ext = ".iso"; progid = "Zor.iso"; title = "Образ ISO"; icon = 6 },
  @{ ext = ".cab"; progid = "Zor.cab"; title = "Архив CAB"; icon = 7 },
  @{ ext = ".gz";  progid = "Zor.gz";  title = "Сжатый файл GZ"; icon = 8 },
  @{ ext = ".tgz"; progid = "Zor.tgz"; title = "Архив tar.gz"; icon = 8 },
  @{ ext = ".bz2"; progid = "Zor.bz2"; title = "Сжатый файл BZ2"; icon = 9 }
)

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

Add-Type -AssemblyName System.Drawing
Add-Type -Namespace Zor -Name Sys -MemberDefinition @"
[DllImport("shell32.dll", CharSet=CharSet.Unicode)]
public static extern uint ExtractIconExW(string file, int index,
                                         out System.IntPtr large,
                                         out System.IntPtr small, uint count);
[DllImport("user32.dll")]
public static extern bool DestroyIcon(System.IntPtr icon);

[System.Runtime.InteropServices.StructLayout(
    System.Runtime.InteropServices.LayoutKind.Sequential,
    CharSet=System.Runtime.InteropServices.CharSet.Unicode)]
public struct Info {
  public System.IntPtr hIcon;
  public int iIcon;
  public uint dwAttributes;
  [System.Runtime.InteropServices.MarshalAs(
      System.Runtime.InteropServices.UnmanagedType.ByValTStr, SizeConst=260)]
  public string name;
  [System.Runtime.InteropServices.MarshalAs(
      System.Runtime.InteropServices.UnmanagedType.ByValTStr, SizeConst=80)]
  public string type;
}

[DllImport("shell32.dll", CharSet=CharSet.Unicode)]
public static extern System.IntPtr SHGetFileInfoW(string path, uint attributes,
                                                  ref Info info, uint size,
                                                  uint flags);
"@

if (-not (Test-Path HKCR:)) {
  New-PSDrive -Name HKCR -PSProvider Registry -Root HKEY_CLASSES_ROOT |
      Out-Null
}

function RegDefault($path) {
  try {
    return (Get-ItemProperty -Path $path -ErrorAction Stop).'(default)'
  } catch {
    return $null
  }
}

function RegValue($path, $name) {
  try {
    return (Get-ItemProperty -Path $path -Name $name -ErrorAction Stop).$name
  } catch {
    return $null
  }
}

# Чем расширение занято сейчас. Нужно дважды: до связывания — чтобы
# знать, что трогать нельзя, и после отмены — чтобы убедиться, что и не
# тронули.
function Snapshot($ext) {
  return [pscustomobject]@{
    choice = RegValue "HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\$ext\UserChoice" "ProgId"
    user   = RegDefault "HKCU:\Software\Classes\$ext"
    all    = RegDefault "HKCR:\$ext"
  }
}

# Отпечаток значка: вынимается по номеру ресурса (отрицательный номер —
# именно ресурс, а не порядок в файле) и сводится к сумме.
function HandleHash($icon) {
  if ($icon -eq [IntPtr]::Zero) { return $null }
  $bitmap = [System.Drawing.Icon]::FromHandle($icon).ToBitmap()
  $stream = New-Object IO.MemoryStream
  $bitmap.Save($stream, [System.Drawing.Imaging.ImageFormat]::Png)
  $hash = [BitConverter]::ToString(
      ([Security.Cryptography.MD5]::Create()).ComputeHash($stream.ToArray()))
  $bitmap.Dispose()
  $stream.Dispose()
  return $hash
}

function IconHash($path, $index, $wantSmall = $false) {
  $large = [IntPtr]::Zero
  $small = [IntPtr]::Zero
  $got = [Zor.Sys]::ExtractIconExW($path, $index, [ref]$large, [ref]$small, 1)
  if ($got -eq 0) { return $null }
  $hash = HandleHash $(if ($wantSmall) { $small } else { $large })
  if ($large -ne [IntPtr]::Zero) { [void][Zor.Sys]::DestroyIcon($large) }
  if ($small -ne [IntPtr]::Zero) { [void][Zor.Sys]::DestroyIcon($small) }
  return $hash
}

# Точки значка. Сравнивать значок оболочки с ресурсом побайтово нельзя:
# SHGetFileInfo отдаёт его из системного списка изображений, и края,
# сглаженные по подложке списка, расходятся с нашими на единицы. Середина
# при этом совпадает точно. Поэтому сравнение не на равенство, а на
# близость: какой из семи значков программы ближе всего к нарисованному.
function IconPixels($icon) {
  if ($icon -eq [IntPtr]::Zero) { return $null }
  $bitmap = [System.Drawing.Icon]::FromHandle($icon).ToBitmap()
  $pixels = New-Object int[] ($bitmap.Width * $bitmap.Height)
  $index = 0
  for ($y = 0; $y -lt $bitmap.Height; $y++) {
    for ($x = 0; $x -lt $bitmap.Width; $x++) {
      $pixels[$index] = $bitmap.GetPixel($x, $y).ToArgb()
      $index++
    }
  }
  $bitmap.Dispose()
  return $pixels
}

function ResourcePixels($path, $id) {
  $large = [IntPtr]::Zero
  $small = [IntPtr]::Zero
  if ([Zor.Sys]::ExtractIconExW($path, -$id, [ref]$large, [ref]$small, 1) -eq 0) {
    return $null
  }
  $pixels = IconPixels $small
  if ($large -ne [IntPtr]::Zero) { [void][Zor.Sys]::DestroyIcon($large) }
  if ($small -ne [IntPtr]::Zero) { [void][Zor.Sys]::DestroyIcon($small) }
  return $pixels
}

# Значок, которым Проводник нарисует такой файл.
function ShellPixels($ext) {
  $info = New-Object Zor.Sys+Info
  $size = [Runtime.InteropServices.Marshal]::SizeOf($info)
  # SHGFI_ICON | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES
  [void][Zor.Sys]::SHGetFileInfoW("C:\zortest\проба$ext", 0x80, [ref]$info,
                                  $size, 0x111)
  $pixels = IconPixels $info.hIcon
  if ($info.hIcon -ne [IntPtr]::Zero) {
    [void][Zor.Sys]::DestroyIcon($info.hIcon)
  }
  return $pixels
}

function PixelDistance($first, $second) {
  if ($first -eq $null -or $second -eq $null -or
      $first.Count -ne $second.Count) {
    return [double]::MaxValue
  }
  $sum = 0.0
  for ($i = 0; $i -lt $first.Count; $i++) {
    $a = $first[$i]
    $b = $second[$i]
    $sum += [Math]::Abs((($a -shr 16) -band 255) - (($b -shr 16) -band 255))
    $sum += [Math]::Abs((($a -shr 8) -band 255) - (($b -shr 8) -band 255))
    $sum += [Math]::Abs(($a -band 255) - ($b -band 255))
  }
  return $sum
}

# Название типа файла глазами оболочки: именно его Проводник показывает
# в столбце «Тип». Файла может и не быть — сведения берутся по одному
# расширению.
function ShellTypeName($ext) {
  $info = New-Object Zor.Sys+Info
  $size = [Runtime.InteropServices.Marshal]::SizeOf($info)
  # SHGFI_TYPENAME | SHGFI_USEFILEATTRIBUTES, FILE_ATTRIBUTE_NORMAL
  [void][Zor.Sys]::SHGetFileInfoW("C:\zortest\проба$ext", 0x80, [ref]$info,
                                  $size, 0x410)
  return $info.type
}

Write-Output "=== связь расширений ==="

$before = @{}
$wasOffered = @()
foreach ($format in $formats) {
  $before[$format.ext] = Snapshot $format.ext
  if (RegValue "HKCU:\Software\Classes\$($format.ext)\OpenWithProgids" $format.progid) {
    $wasOffered += $format.ext
  }
}
Write-Output ("было связано: " +
              $(if ($wasOffered.Count) { $wasOffered -join " " } else { "ничего" }))

try {
  $text = & $zor assoc 2>&1 | Out-String
  Check "состояние читается" ($LASTEXITCODE -eq 0 -and $text -match "\.zip") `
        $text.Trim()

  $text = & $zor assoc on 2>&1 | Out-String
  Check "связывание прошло" ($LASTEXITCODE -eq 0) $text.Trim()

  $complete = $true
  $missing = ""
  foreach ($format in $formats) {
    $root = "HKCU:\Software\Classes\$($format.progid)"
    $command = RegDefault "$root\shell\open\command"
    $icon = RegDefault "$root\DefaultIcon"
    $offer = RegValue "HKCU:\Software\Classes\$($format.ext)\OpenWithProgids" $format.progid
    if ((RegDefault $root) -ne $format.title -or
        $command -notlike "*zor-gui.exe*" -or
        $icon -ne "$gui,-$($format.icon)" -or $offer -eq $null) {
      $complete = $false
      $missing += "$($format.ext) "
    }
  }
  Check "записи о типах файлов на месте" $complete "не полны: $missing"

  Check "Zor виден в списке приложений системы" `
        ((RegValue "HKCU:\Software\RegisteredApplications" "Zor") -ne $null)

  # Значок вынимается по номеру из реестра, а не по ожидаемому: так
  # проверяется вся цепочка, включая саму запись.
  $hashes = @{}
  $extracted = $true
  foreach ($format in $formats) {
    $reference = RegDefault "HKCU:\Software\Classes\$($format.progid)\DefaultIcon"
    $parts = $reference -split ",-"
    $hash = IconHash $parts[0] (-1 * [int]$parts[1])
    if ($hash -eq $null) { $extracted = $false }
    $hashes[$format.ext] = $hash
  }
  Check "значки вынимаются по записанным номерам" $extracted

  $program = IconHash $gui -1
  $distinct = ($hashes.Values | Where-Object { $_ -ne $null } |
               Select-Object -Unique).Count
  # Разных значков ровно столько, сколько разных номеров в таблице: .gz
  # и .tgz — один и тот же gzip, и значок у них общий намеренно. Важно
  # другое: что два разных формата не получили один значок по ошибке и
  # что ни один из них не рисуется значком самой программы.
  $wanted = ($formats | ForEach-Object { $_.icon } | Select-Object -Unique).Count
  Check "у каждого формата свой значок" `
        ($distinct -eq $wanted -and
         ($hashes.Values -notcontains $program)) `
        "различных значков $distinct, а номеров в таблице $wanted"

  # Занятые расширения остаются у прежних хозяев, свободные достаются нам.
  $stolen = ""
  $claimed = @()
  foreach ($format in $formats) {
    $was = $before[$format.ext]
    $busy = $was.choice -or ($was.all -and $was.all -ne $format.progid)
    if ($busy) {
      if ((RegDefault "HKCR:\$($format.ext)") -ne $was.all -or
          (RegValue "HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\$($format.ext)\UserChoice" "ProgId") -ne $was.choice) {
        $stolen += "$($format.ext) "
      }
    } else {
      if ((RegDefault "HKCU:\Software\Classes\$($format.ext)") -eq $format.progid) {
        $claimed += $format.ext
      } else {
        $stolen += "$($format.ext)(не занято) "
      }
    }
  }
  Check "чужое не отобрано, свободное занято" ($stolen -eq "") $stolen
  Write-Output ("      занято свободных: " +
                $(if ($claimed.Count) { $claimed -join " " } else { "нет" }))

  # То, что увидит Проводник. Проверяется только у занятых нами: у
  # остальных тип файла принадлежит другой программе, и это правильно.
  $named = $true
  $wrong = ""
  foreach ($format in $formats) {
    if ($claimed -notcontains $format.ext) { continue }
    $shown = ShellTypeName $format.ext
    if ($shown -ne $format.title) {
      $named = $false
      $wrong += "$($format.ext): «$shown» "
    }
  }
  Check "Проводник называет тип по-нашему" $named $wrong

  # Самое главное: что нарисуется в списке файлов. Всё остальное может
  # быть на месте, а значок — чужим, достаточно ошибиться номером.
  #
  # Нарисованное сравнивается со всеми семью значками программы: верно,
  # если ближайшим оказался ровно тот, который записан для этого
  # расширения. Перепутанные номера так и ловятся.
  $library = @{ 1 = ResourcePixels $gui 1 }
  foreach ($format in $formats) {
    $library[$format.icon] = ResourcePixels $gui $format.icon
  }

  $drawn = $true
  $differs = ""
  foreach ($format in $formats) {
    if ($claimed -notcontains $format.ext) { continue }
    $shell = ShellPixels $format.ext
    $best = 0
    $bestDistance = [double]::MaxValue
    foreach ($id in $library.Keys) {
      $distance = PixelDistance $shell $library[$id]
      if ($distance -lt $bestDistance) {
        $bestDistance = $distance
        $best = $id
      }
    }
    if ($best -ne $format.icon) {
      $drawn = $false
      $differs += "$($format.ext): ближе всего значок $best, а не $($format.icon) "
    }
  }
  Check "Проводник рисует наш значок" $drawn $differs

  $text = & $zor assoc off 2>&1 | Out-String
  Check "отмена прошла" ($LASTEXITCODE -eq 0) $text.Trim()

  $left = ""
  foreach ($format in $formats) {
    if (Test-Path "HKCU:\Software\Classes\$($format.progid)") {
      $left += "$($format.progid) "
    }
    if (RegValue "HKCU:\Software\Classes\$($format.ext)\OpenWithProgids" $format.progid) {
      $left += "$($format.ext)/OpenWithProgids "
    }
  }
  if (Test-Path "HKCU:\Software\Zor") { $left += "Software\Zor " }
  if (RegValue "HKCU:\Software\RegisteredApplications" "Zor") {
    $left += "RegisteredApplications\Zor "
  }
  if (Test-Path "HKCU:\Software\Classes\Applications\zor-gui.exe") {
    $left += "Applications\zor-gui.exe "
  }
  Check "после отмены не осталось записей" ($left -eq "") $left

  $changed = ""
  foreach ($format in $formats) {
    $now = Snapshot $format.ext
    $was = $before[$format.ext]
    if ($now.choice -ne $was.choice -or $now.user -ne $was.user -or
        $now.all -ne $was.all) {
      $changed += "$($format.ext) "
    }
  }
  Check "состояние расширений вернулось к исходному" ($changed -eq "") $changed
} finally {
  # Восстановить то, что было: обычно связей не было вовсе, и тогда
  # достаточно отмены.
  & $zor assoc off 2>&1 | Out-Null
  if ($wasOffered.Count) {
    & $zor assoc on @wasOffered 2>&1 | Out-Null
  }
}

Write-Output ""
Write-Output "итог: пройдено $passed, провалено $failed"
if ($failed -gt 0) { exit 1 }
