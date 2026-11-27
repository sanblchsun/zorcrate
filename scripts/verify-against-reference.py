#!/usr/bin/env python3
"""Сверяет разбор архивов ядром Zorcrate с эталонным архиватором.

Проверяется не только список файлов, но и CRC каждого распакованного файла:
совпадение имён ничего не говорит о правильности распаковки данных.

Эталон выбирается по расширению: tar для tar-архивов, unzip для zip.

    scripts/verify-against-reference.py build-native/zorcrate_probe архив.zip ...
"""

import os
import shutil
import subprocess
import sys
import tempfile
import zlib


def reference_command(archive, out_dir):
    """Команда эталонной распаковки для этого вида архива."""
    lowered = archive.lower()
    if lowered.endswith(".zip") or lowered.endswith(".jar"):
        # -qq тихо, -o перезаписывать без вопросов.
        return ["unzip", "-qq", "-o", archive, "-d", out_dir]
    return ["tar", "-xf", archive, "-C", out_dir]


def reference_contents(archive, work_dir):
    """Распаковывает архив системным средством и считает CRC каждого файла."""
    out_dir = os.path.join(work_dir, "reference")
    shutil.rmtree(out_dir, ignore_errors=True)
    os.makedirs(out_dir)

    completed = subprocess.run(reference_command(archive, out_dir),
                               capture_output=True, text=True)
    # unzip возвращает 1, когда распаковал успешно, но о чём-то предупредил:
    # например, о посторонних данных перед архивом у самораспаковывающихся.
    # Это не повод отказываться от сверки.
    if completed.returncode > 1:
        raise RuntimeError(f"эталон не справился: {completed.stderr.strip()}")

    result = {}
    for root, _, files in os.walk(out_dir):
        for name in files:
            full = os.path.join(root, name)
            if os.path.islink(full):
                continue        # у ссылок нет содержимого
            rel = os.path.relpath(full, out_dir).replace(os.sep, "/")
            with open(full, "rb") as handle:
                data = handle.read()
            result[rel] = (zlib.crc32(data) & 0xFFFFFFFF, len(data))
    return result


def our_contents(probe, archive):
    completed = subprocess.run([probe, "crc", archive],
                               capture_output=True, text=True)
    if completed.returncode != 0:
        raise RuntimeError(completed.stderr.strip())

    result = {}
    for line in completed.stdout.splitlines():
        crc_text, size_text, path = line.split(None, 2)
        # Пути в tar обычно записаны как "./a/b".
        normalized = path[2:] if path.startswith("./") else path
        result[normalized] = (int(crc_text, 16), int(size_text))
    return result


def compare(probe, archive, work_dir):
    expected = reference_contents(archive, work_dir)
    try:
        actual = our_contents(probe, archive)
    except RuntimeError as error:
        print(f"[{os.path.basename(archive)}] НАШ РАЗБОР НЕ УДАЛСЯ: {error}")
        return False

    missing = sorted(set(expected) - set(actual))
    extra = sorted(set(actual) - set(expected))
    different = [path for path in sorted(set(expected) & set(actual))
                 if expected[path] != actual[path]]

    ok = not (missing or extra or different)
    print(f"[{os.path.basename(archive):24}] {'ОК' if ok else 'РАСХОЖДЕНИЕ'}  "
          f"файлов: эталон={len(expected)} наших={len(actual)}")

    for path in missing:
        print(f"    не прочитан нами: {path}")
    for path in extra:
        print(f"    лишний у нас:     {path}")
    for path in different:
        print(f"    РАЗНЫЕ ДАННЫЕ: {path}")
        print(f"      эталон: crc={expected[path][0]:08X} размер={expected[path][1]}")
        print(f"      наш:    crc={actual[path][0]:08X} размер={actual[path][1]}")
    return ok


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2

    probe = sys.argv[1]
    archives = sys.argv[2:]

    with tempfile.TemporaryDirectory() as work_dir:
        failures = sum(0 if compare(probe, archive, work_dir) else 1
                       for archive in archives)

    print()
    print("ВСЕ АРХИВЫ СОВПАЛИ" if failures == 0
          else f"РАСХОЖДЕНИЙ: {failures}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
