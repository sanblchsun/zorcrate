#!/usr/bin/env bash
# Ставит кросс-компилятор для сборки под Windows в каталог проекта.
#
# Системная установка требует прав администратора, а здесь всё
# складывается в toolchain/ и работает из любого места: llvm-mingw
# собран релокуемым.
#
# Выбран вариант msvcrt, а не ucrt: он работает начиная с Windows 7,
# что соответствует минимальной версии, заявленной проектом.

set -euo pipefail

VERSION="${ZORCRATE_LLVM_MINGW_VERSION:-20260922}"
RUNTIME="msvcrt"
HOST="ubuntu-22.04-x86_64"

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
target_dir="${repo_root}/toolchain"

archive="llvm-mingw-${VERSION}-${RUNTIME}-${HOST}.tar.xz"
url="https://github.com/mstorsjo/llvm-mingw/releases/download/${VERSION}/${archive}"

need() {
  command -v "$1" >/dev/null 2>&1 || { echo "нужна программа: $1" >&2; exit 1; }
}
need curl
need tar

if [ -x "${target_dir}/bin/x86_64-w64-mingw32-clang++" ]; then
  echo "Кросс-компилятор уже стоит: ${target_dir}"
  "${target_dir}/bin/x86_64-w64-mingw32-clang++" --version | head -1
  exit 0
fi

work_dir="$(mktemp -d)"
trap 'rm -rf "$work_dir"' EXIT

echo "==> загрузка ${archive}"
curl -fL --retry 3 --progress-bar -o "${work_dir}/${archive}" "$url"

echo "==> распаковка в ${target_dir}"
mkdir -p "$target_dir"
# Верхний каталог архива отбрасываем, чтобы получить toolchain/bin.
tar -xf "${work_dir}/${archive}" -C "$target_dir" --strip-components=1

echo
echo "Готово:"
"${target_dir}/bin/x86_64-w64-mingw32-clang++" --version | head -2
echo
echo "Сборка под Windows:"
echo "  cmake -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/windows-x86_64.cmake"
echo "  cmake --build build-win -j"
