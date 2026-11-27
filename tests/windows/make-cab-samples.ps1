# Создаёт проверочные архивы CAB.
#
# Настоящий CAB умеет делать только makecab из состава Windows, поэтому
# образцы готовятся на тестовой машине, а сверяются уже на машине
# разработчика:
#
#   scripts/windows/vm.sh script tests/windows/make-cab-samples.ps1
#   scripts/windows/vm.sh get C:/zorcratetest/cab/MSZIP.cab образцы/MSZIP.cab
#   scripts/verify-cab.py build-native/zorcrate_probe образцы/MSZIP.cab

$ErrorActionPreference = "Continue"
[Console]::OutputEncoding = [Text.Encoding]::UTF8

$root = "C:\zorcratetest\cab"
Remove-Item $root -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force "$root\src" | Out-Null

Set-Content "$root\src\readme.txt" -Value "Проверка чтения CAB." -Encoding UTF8
Set-Content "$root\src\text.txt" -Value ("Повторяющийся текст. " * 20000) -Encoding UTF8
$bytes = New-Object byte[] 300000
(New-Object System.Random 777).NextBytes($bytes)
[IO.File]::WriteAllBytes("$root\src\random.bin", $bytes)
# Файл крупнее блока в 32 КБ: окно сжатия переходит из блока в блок, и
# это главная тонкость MSZIP.
Set-Content "$root\src\big.txt" -Value ("Строка для проверки переноса окна. " * 60000) -Encoding UTF8
1..20 | ForEach-Object {
  Set-Content ("$root\src\small{0:d2}.txt" -f $_) -Value ("файл $_ " * $_) -Encoding UTF8
}
# Настоящий машинный код: только на нём включается преобразование вызовов
# x86, которым LZX улучшает сжатие исполняемых файлов. На тексте эта ветка
# распаковщика не работает вовсе и осталась бы непроверенной.
Copy-Item C:\Windows\System32\notepad.exe "$root\src\notepad.exe" -ErrorAction SilentlyContinue
Copy-Item C:\zorcratetest\zorcrate.exe "$root\src\zorcrate.exe" -ErrorAction SilentlyContinue

# Размер окна LZX задаётся отдельно и меняет разбивку расстояний: у
# каждого размера своя таблица позиционных ячеек.
$variants = @(
  @{ name = "MSZIP"; type = "MSZIP"; memory = 0 },
  @{ name = "NONE";  type = "NONE";  memory = 0 },
  @{ name = "LZX15"; type = "LZX";   memory = 15 },
  @{ name = "LZX18"; type = "LZX";   memory = 18 },
  @{ name = "LZX21"; type = "LZX";   memory = 21 }
)

foreach ($variant in $variants) {
  $name = $variant.name
  $method = $variant.type
  $ddf = "$root\$name.ddf"
  $lines = @(
    ".OPTION EXPLICIT",
    ".Set CabinetNameTemplate=$name.cab",
    ".Set DiskDirectory1=$root",
    $(if ($method -eq "NONE") { ".Set Compress=OFF" }
      else { ".Set Compress=ON", ".Set CompressionType=$method" }),
    $(if ($variant.memory -gt 0) { ".Set CompressionMemory=" + $variant.memory }),
    ".Set CabinetFileCountThreshold=0",
    ".Set FolderFileCountThreshold=0",
    ".Set FolderSizeThreshold=0",
    ".Set MaxCabinetSize=0",
    ".Set MaxDiskFileCount=0",
    ".Set MaxDiskSize=0"
  )
  Get-ChildItem "$root\src" -File | ForEach-Object { $lines += '"' + $_.FullName + '"' }
  Set-Content $ddf -Value $lines -Encoding ASCII
  & makecab /F $ddf | Out-Null
  if (Test-Path "$root\$name.cab") {
    Write-Output ("{0}: {1} байт" -f $name, (Get-Item "$root\$name.cab").Length)
  } else {
    Write-Output ("{0}: не создан" -f $name)
  }
}

Write-Output "--- суммы исходных файлов ---"
Get-ChildItem "$root\src" -File | ForEach-Object {
  "{0} {1} {2}" -f $_.Name, $_.Length, (Get-FileHash $_.FullName -Algorithm SHA256).Hash.Substring(0,16)
}
