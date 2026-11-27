# Меняет масштаб основного экрана, не выходя из системы.
#
#   powershell -File set-scale.ps1            показать текущий масштаб
#   powershell -File set-scale.ps1 150        задать 150%
#
# Нужно для проверки интерфейса: объявить слежение за масштабом в
# манифесте мало, надо увидеть окно на экране с масштабом больше 100%.
# Документированного способа задать масштаб нет вовсе: привычный путь
# через LogPixels в реестре требует выхода из системы, а он закрывает
# сессию, в которой только и можно создавать окна.
#
# Поэтому используется DisplayConfigSetDeviceInfo с типом запроса -4 —
# тот же, которым пользуются сами «Параметры». В заголовках его нет, он
# известен по разбору системных библиотек. Масштаб задаётся не числом,
# а смещением в ряду допустимых значений относительно рекомендованного:
# ряд этот система хранит у себя, и ниже он повторён.
$ErrorActionPreference = "Stop"
[Console]::OutputEncoding = [Text.Encoding]::UTF8

Add-Type @'
using System;
using System.Runtime.InteropServices;
public class ZorcrateScale {
  [DllImport("user32.dll")]
  public static extern int GetDisplayConfigBufferSizes(uint flags, out uint paths,
                                                       out uint modes);
  [DllImport("user32.dll")]
  public static extern int QueryDisplayConfig(uint flags, ref uint paths, IntPtr pathArray,
                                              ref uint modes, IntPtr modeArray,
                                              IntPtr topology);
  [DllImport("user32.dll")]
  public static extern int DisplayConfigGetDeviceInfo(IntPtr packet);
  [DllImport("user32.dll")]
  public static extern int DisplayConfigSetDeviceInfo(IntPtr packet);
}
'@

# Ряд масштабов, из которого система позволяет выбирать.
$steps = @(100, 125, 150, 175, 200, 225, 250, 300, 350, 400, 450, 500)

# Описание первого включённого экрана: нужны опознаватель видеоадаптера
# и номер источника. Размер DISPLAYCONFIG_PATH_INFO — 72 байта,
# DISPLAYCONFIG_MODE_INFO — 64; читаем из них только начало первого
# пути, поэтому разбирать остальное незачем.
$QDC_ONLY_ACTIVE_PATHS = 2
$paths = 0; $modes = 0
if ([ZorcrateScale]::GetDisplayConfigBufferSizes($QDC_ONLY_ACTIVE_PATHS, [ref]$paths,
                                            [ref]$modes) -ne 0) {
  throw "не удалось узнать размеры описания экранов"
}
$pathBuffer = [Runtime.InteropServices.Marshal]::AllocHGlobal(72 * $paths)
$modeBuffer = [Runtime.InteropServices.Marshal]::AllocHGlobal(64 * $modes)
try {
  if ([ZorcrateScale]::QueryDisplayConfig($QDC_ONLY_ACTIVE_PATHS, [ref]$paths, $pathBuffer,
                                     [ref]$modes, $modeBuffer, [IntPtr]::Zero) -ne 0) {
    throw "не удалось получить описание экранов"
  }
  if ($paths -lt 1) { throw "включённых экранов не найдено" }
  $adapterLow  = [Runtime.InteropServices.Marshal]::ReadInt32($pathBuffer, 0)
  $adapterHigh = [Runtime.InteropServices.Marshal]::ReadInt32($pathBuffer, 4)
  $sourceId    = [Runtime.InteropServices.Marshal]::ReadInt32($pathBuffer, 8)
} finally {
  [Runtime.InteropServices.Marshal]::FreeHGlobal($pathBuffer)
  [Runtime.InteropServices.Marshal]::FreeHGlobal($modeBuffer)
}

function NewPacket($type, $size) {
  $packet = [Runtime.InteropServices.Marshal]::AllocHGlobal($size)
  for ($i = 0; $i -lt $size; $i++) {
    [Runtime.InteropServices.Marshal]::WriteByte($packet, $i, 0)
  }
  # Заголовок DISPLAYCONFIG_DEVICE_INFO_HEADER: тип, размер, адаптер, номер.
  [Runtime.InteropServices.Marshal]::WriteInt32($packet, 0, $type)
  [Runtime.InteropServices.Marshal]::WriteInt32($packet, 4, $size)
  [Runtime.InteropServices.Marshal]::WriteInt32($packet, 8, $adapterLow)
  [Runtime.InteropServices.Marshal]::WriteInt32($packet, 12, $adapterHigh)
  [Runtime.InteropServices.Marshal]::WriteInt32($packet, 16, $sourceId)
  return $packet
}

# Запрос -3 отдаёт три смещения: наименьшее допустимое, текущее и
# наибольшее. Смещения отсчитываются от рекомендованного масштаба,
# поэтому его место в ряду — это -наименьшее.
$packet = NewPacket -3 32
try {
  if ([ZorcrateScale]::DisplayConfigGetDeviceInfo($packet) -ne 0) {
    throw "не удалось узнать текущий масштаб"
  }
  $minRel = [Runtime.InteropServices.Marshal]::ReadInt32($packet, 20)
  $curRel = [Runtime.InteropServices.Marshal]::ReadInt32($packet, 24)
  $maxRel = [Runtime.InteropServices.Marshal]::ReadInt32($packet, 28)
} finally {
  [Runtime.InteropServices.Marshal]::FreeHGlobal($packet)
}

$base = -$minRel
if ($base -lt 0 -or $base + $curRel -ge $steps.Count) {
  throw "ряд масштабов не совпал с ожидаемым: $minRel..$maxRel"
}
$current = $steps[$base + $curRel]

if ($args.Count -lt 1) {
  Write-Output ("текущий масштаб: $current%; допустимо от " +
                $steps[$base + $minRel] + "% до " + $steps[$base + $maxRel] + "%")
  exit 0
}

$wanted = [int]$args[0]
$index = [Array]::IndexOf($steps, $wanted)
if ($index -lt 0) { throw "масштаб $wanted% не из ряда: $($steps -join ', ')" }
$rel = $index - $base
if ($rel -lt $minRel -or $rel -gt $maxRel) {
  throw "масштаб $wanted% вне допустимого для этого экрана"
}

$packet = NewPacket -4 24
try {
  [Runtime.InteropServices.Marshal]::WriteInt32($packet, 20, $rel)
  if ([ZorcrateScale]::DisplayConfigSetDeviceInfo($packet) -ne 0) {
    throw "не удалось задать масштаб $wanted%"
  }
} finally {
  [Runtime.InteropServices.Marshal]::FreeHGlobal($packet)
}

Write-Output "масштаб: было $current%, стало $wanted%"
