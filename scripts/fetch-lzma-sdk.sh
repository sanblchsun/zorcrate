#!/usr/bin/env bash
# Загружает LZMA SDK в third_party/lzma-sdk.
#
# В репозитории исходники не держим: они обновляются отдельно от нашего
# кода, а лицензия у них своя (общественное достояние).
#
# Берём из SDK только кодеки: сами контейнеры 7z разбирает наш код. Это и
# есть разделение, принятое в начале проекта — свои форматы, свободные
# алгоритмы сжатия. Повторять LZMA с нуля смысла нет: пользователь сравнит
# степень сжатия с 7-Zip, а не чистоту происхождения кода.

set -euo pipefail

VERSION="${ZORCRATE_LZMA_SDK_VERSION:-2603}"   # 26.03, как и 7z.dll в runtime/
URL="https://www.7-zip.org/a/lzma${VERSION}.7z"

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
target_dir="${repo_root}/third_party/lzma-sdk"

need() {
  command -v "$1" >/dev/null 2>&1 || { echo "нужна программа: $1" >&2; exit 1; }
}
need curl
need 7z

if [ -f "${target_dir}/C/LzmaDec.c" ]; then
  echo "LZMA SDK уже на месте: ${target_dir}"
  exit 0
fi

work_dir="$(mktemp -d)"
trap 'rm -rf "$work_dir"' EXIT

echo "==> загрузка lzma${VERSION}.7z"
curl -fL --retry 3 --progress-bar -o "${work_dir}/lzma.7z" "$URL"

# Распаковываем в отдельный пустой каталог: содержимое загруженного архива
# не должно смешиваться ни с нашими файлами, ни с рабочим каталогом.
echo "==> распаковка"
mkdir -p "${work_dir}/unpacked"
7z x -y -o"${work_dir}/unpacked" "${work_dir}/lzma.7z" >/dev/null

mkdir -p "${target_dir}"
cp -r "${work_dir}/unpacked/C" "${target_dir}/C"
cp -r "${work_dir}/unpacked/DOC" "${target_dir}/DOC"
cp "${work_dir}/unpacked/lzma.txt" "${target_dir}/lzma.txt" 2>/dev/null || true

echo
echo "Готово: ${target_dir}"
echo "  описание формата: ${target_dir}/DOC/7zFormat.txt"
ls "${target_dir}/C" | head -5
