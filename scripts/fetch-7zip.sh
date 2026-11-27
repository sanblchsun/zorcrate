#!/usr/bin/env bash
# Загружает 7z.dll нужной разрядности в runtime/ и текст лицензии в licenses/.
#
# Движок не хранится в репозитории: он распространяется по LGPL и должен
# поставляться в неизменном виде, поэтому берём его с сайта 7-Zip как есть.

set -euo pipefail

VERSION="${ZORCRATE_7ZIP_VERSION:-2603}"   # 26.03
BASE_URL="https://www.7-zip.org/a"

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
work_dir="$(mktemp -d)"
trap 'rm -rf "$work_dir"' EXIT

need() {
  command -v "$1" >/dev/null 2>&1 || { echo "нужна программа: $1" >&2; exit 1; }
}
need curl
need 7z

fetch_arch() {
  local arch="$1" installer="$2" out_dir="$3"
  echo "==> ${arch}: загрузка ${installer}"
  curl -fsSL --retry 3 -o "${work_dir}/${installer}" "${BASE_URL}/${installer}"

  echo "==> ${arch}: извлечение 7z.dll"
  7z x -y -o"${work_dir}/${arch}" "${work_dir}/${installer}" 7z.dll License.txt >/dev/null

  mkdir -p "${out_dir}"
  cp "${work_dir}/${arch}/7z.dll" "${out_dir}/7z.dll"

  mkdir -p "${repo_root}/licenses"
  cp "${work_dir}/${arch}/License.txt" "${repo_root}/licenses/7-Zip-License.txt"

  local size
  size=$(stat -c%s "${out_dir}/7z.dll")
  echo "    ${out_dir}/7z.dll  (${size} байт)"
}

fetch_arch x64 "7z${VERSION}-x64.exe" "${repo_root}/runtime/x64"
fetch_arch x86 "7z${VERSION}.exe"     "${repo_root}/runtime/x86"

echo
echo "Готово. Лицензия 7-Zip: licenses/7-Zip-License.txt"
echo "ВАЖНО: этот файл обязателен при распространении Zorcrate (см. NOTICE)."
