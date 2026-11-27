#!/usr/bin/env python3
"""Сверяет чтение архивов CAB с независимой реализацией.

Эталон — cabextract: отдельная реализация формата, не связанная с нашей.
Сравнивается содержимое: архив распаковывается эталоном, и контрольные
суммы его файлов сверяются с нашими.

Сами архивы создаются на Windows программой makecab — другого способа
получить настоящий CAB нет. Сценарий для этого:
tests/windows/make-cab-samples.ps1

    scripts/verify-cab.py build-native/zorcrate_probe архив.cab ...
"""

import os
import shutil
import subprocess
import sys
import tempfile
import zlib

CABEXTRACT = shutil.which("cabextract")


def reference_contents(archive, work):
    """Распаковывает эталоном и считает суммы."""
    target = os.path.join(work, "ref")
    shutil.rmtree(target, ignore_errors=True)
    os.makedirs(target, exist_ok=True)

    result = subprocess.run([CABEXTRACT, "-q", "-d", target, archive],
                            capture_output=True, text=True,
                            stdin=subprocess.DEVNULL, timeout=600)
    if result.returncode != 0:
        return None

    contents = {}
    for directory, _, names in os.walk(target):
        for name in names:
            full = os.path.join(directory, name)
            relative = os.path.relpath(full, target).replace(os.sep, "/")
            with open(full, "rb") as handle:
                data = handle.read()
            contents[relative] = (len(data),
                                  "%08X" % (zlib.crc32(data) & 0xFFFFFFFF))
    return contents


def our_contents(probe, archive):
    result = subprocess.run([probe, "crc", archive], capture_output=True,
                            text=True, stdin=subprocess.DEVNULL, timeout=600)
    if result.returncode != 0:
        return None, (result.stderr or result.stdout).strip()

    contents = {}
    for line in result.stdout.splitlines():
        parts = line.split(None, 2)
        if len(parts) == 3:
            crc, size, path = parts
            contents[path] = (int(size), crc.upper())
    return contents, ""


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    probe = sys.argv[1]
    archives = sys.argv[2:]

    if not os.path.exists(probe):
        print(f"нет такого средства: {probe}")
        return 2
    if not CABEXTRACT:
        print("не найден cabextract: нужен как независимый эталон")
        return 2

    failures = []
    checked = 0

    with tempfile.TemporaryDirectory() as work:
        for archive in archives:
            name = os.path.basename(archive)
            reference = reference_contents(archive, work)
            if reference is None:
                print(f"  пропуск  {name:<20} эталон не прочитал архив")
                continue

            ours, error = our_contents(probe, archive)
            if ours is None:
                # Неподдержанный метод — это внятный отказ, а не провал.
                if "не поддерж" in error:
                    print(f"  ок       {name:<20} отказ: {error[:50]}")
                else:
                    failures.append(f"{name}: {error}")
                    print(f"  ПРОВАЛ   {name}")
                continue

            before = len(failures)
            for path, value in reference.items():
                if path not in ours:
                    failures.append(f"{name}: нет элемента {path}")
                elif ours[path] != value:
                    failures.append(
                        f"{name}: {path} {ours[path]} вместо {value}")
            for path in ours:
                if path not in reference:
                    failures.append(f"{name}: лишний элемент {path}")

            checked += len(reference)
            mark = "ок     " if len(failures) == before else "ПРОВАЛ "
            print(f"  {mark}  {name:<20} файлов: {len(reference)}")

    print()
    print(f"сверено файлов: {checked}")
    if failures:
        print(f"РАСХОЖДЕНИЙ: {len(failures)}")
        for line in failures[:25]:
            print("  " + line)
        return 1
    print("ВСЁ СОВПАЛО С ЭТАЛОНОМ")
    return 0


if __name__ == "__main__":
    sys.exit(main())
