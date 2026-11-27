#!/usr/bin/env bash
# Загружает исходники unRAR в third_party/unrar.
#
# RAR — закрытый формат, и распаковщик к нему существует ровно один:
# исходники самого RARLAB. Их лицензия разрешает читать архивы в любой
# программе, но прямо запрещает использовать этот код для создания
# RAR-совместимого архиватора и для восстановления алгоритма сжатия.
# Поэтому Zorcrate архивы RAR только читает — создавать их мы не будем.
#
# Лицензия обязывает включать её текст в поставку: он копируется в
# licenses/ рядом с остальными.

set -euo pipefail

VERSION="${ZORCRATE_UNRAR_VERSION:-7.3.1}"
URL="https://www.rarlab.com/rar/unrarsrc-${VERSION}.tar.gz"

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
target_dir="${repo_root}/third_party/unrar"

need() {
  command -v "$1" >/dev/null 2>&1 || { echo "нужна программа: $1" >&2; exit 1; }
}
need curl
need tar

if [ -f "${target_dir}/dll.cpp" ]; then
  echo "Исходники unRAR уже на месте: ${target_dir}"
  exit 0
fi

work_dir="$(mktemp -d)"
trap 'rm -rf "$work_dir"' EXIT

echo "==> загрузка unrarsrc-${VERSION}.tar.gz"
curl -fL --retry 3 --progress-bar -o "${work_dir}/unrar.tar.gz" "$URL"

# Распаковываем в отдельный пустой каталог: содержимое загруженного архива
# не должно смешиваться ни с нашими файлами, ни с рабочим каталогом.
echo "==> распаковка"
mkdir -p "${work_dir}/unpacked"
tar -xzf "${work_dir}/unrar.tar.gz" -C "${work_dir}/unpacked"

mkdir -p "$(dirname "$target_dir")"
rm -rf "$target_dir"
mv "${work_dir}/unpacked/unrar" "$target_dir"

mkdir -p "${repo_root}/licenses"
cp "${target_dir}/license.txt" "${repo_root}/licenses/unrar-license.txt"

echo
echo "Готово: ${target_dir}"
echo "Лицензия скопирована в licenses/unrar-license.txt — она обязана"
echo "входить в поставку."
