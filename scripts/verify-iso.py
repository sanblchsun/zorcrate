#!/usr/bin/env python3
"""Сверяет чтение образов ISO 9660 с исходными файлами.

У образа нет контрольных сумм: формат их не хранит. Поэтому эталоном
служат сами файлы, из которых образ собран, — сверяются их размеры и
суммы с тем, что мы извлекли.

Имена зависят от набора расширений, и это проверяется отдельно: без
расширений стандарт требует «README.TXT;1», с Joliet имена в UCS-2, с
Rock Ridge — настоящие имена Unix. Поэтому там, где имена заведомо
искажены стандартом, сверяется состав по размерам и суммам, а там, где
имена обязаны сохраняться, — ещё и пути.

    scripts/verify-iso.py build-native/zorcrate_probe
"""

import collections
import os
import random
import shutil
import subprocess
import sys
import tempfile
import zlib

MAKE_ISO = shutil.which("genisoimage") or shutil.which("mkisofs")


def build_corpus(root):
    random.seed(20261020)
    os.makedirs(root, exist_ok=True)

    with open(os.path.join(root, "readme.txt"), "w", encoding="utf-8") as f:
        f.write("Проверка чтения ISO.\n")
    with open(os.path.join(root, "data.bin"), "wb") as f:
        f.write(bytes(random.getrandbits(8) for _ in range(300000)))
    with open(os.path.join(root, "text.txt"), "w", encoding="utf-8") as f:
        f.write("Повторяющийся текст. " * 20000)

    # Вложенность: записи каталогов лежат в разных секторах, и переход
    # между ними — отдельная ветка разбора.
    deep = root
    for level in range(1, 7):
        deep = os.path.join(deep, f"уровень{level}")
        os.makedirs(deep, exist_ok=True)
        with open(os.path.join(deep, f"файл{level}.txt"), "w",
                  encoding="utf-8") as f:
            f.write(f"глубина {level}\n" * level)

    # Имена, которые стандарт без расширений обязан исказить.
    names = os.path.join(root, "имена")
    os.makedirs(names, exist_ok=True)
    for name in ("Длинное Имя С Пробелами.txt", "日本語.txt", "ümlaut.txt",
                 "file.with.many.dots.txt"):
        with open(os.path.join(names, name), "w", encoding="utf-8") as f:
            f.write(name * 50)

    # Много мелких файлов: записи каталога пересекают границу сектора,
    # а она в этом формате особенная — остаток забивается нулями.
    many = os.path.join(root, "много")
    os.makedirs(many, exist_ok=True)
    for i in range(80):
        with open(os.path.join(many, f"файл_номер_{i:03}.dat"), "wb") as f:
            f.write(bytes((i * 11 + k) % 251 for k in range(i * 29 + 1)))


def corpus_checksums(root):
    sums = {}
    for directory, _, names in os.walk(root):
        for name in names:
            full = os.path.join(directory, name)
            if os.path.islink(full):
                continue
            relative = os.path.relpath(full, root).replace(os.sep, "/")
            with open(full, "rb") as handle:
                data = handle.read()
            sums[relative] = (len(data), "%08X" % (zlib.crc32(data) & 0xFFFFFFFF))
    return sums


def our_listing(probe, image):
    result = subprocess.run([probe, "crc", image], capture_output=True,
                            text=True, stdin=subprocess.DEVNULL, timeout=300)
    if result.returncode != 0:
        return None, (result.stderr or result.stdout).strip()

    items = {}
    for line in result.stdout.splitlines():
        parts = line.split(None, 2)
        if len(parts) == 3:
            crc, size, path = parts
            items[path] = (int(size), crc.upper())
    return items, ""


def compare_contents(name, expected, ours, failures):
    """Состав по размерам и суммам: имена стандарт может исказить."""
    want = collections.Counter(expected.values())
    got = collections.Counter(ours.values())
    for value, count in want.items():
        if got.get(value, 0) < count:
            failures.append(
                f"{name}: не хватает файла размером {value[0]} с суммой {value[1]}")
    for value, count in got.items():
        if want.get(value, 0) < count:
            failures.append(
                f"{name}: лишний файл размером {value[0]} с суммой {value[1]}")


def compare_paths(name, expected, ours, failures):
    for path, value in expected.items():
        if path not in ours:
            failures.append(f"{name}: нет элемента {path}")
        elif ours[path] != value:
            failures.append(
                f"{name}: {path} {ours[path]} вместо {value}")


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    probe = sys.argv[1]
    if not os.path.exists(probe):
        print(f"нет такого средства: {probe}")
        return 2
    if not MAKE_ISO:
        print("не найден genisoimage: нужен для создания образов")
        return 2

    # Имена сохраняются только у наборов с Rock Ridge или Joliet.
    cases = [
        ("без расширений", ["-iso-level", "1"], False),
        ("уровень 3", ["-iso-level", "3"], False),
        ("Joliet", ["-J"], True),
        ("Rock Ridge", ["-R"], True),
        ("Joliet и Rock Ridge", ["-J", "-R"], True),
        ("Rock Ridge, длинные имена", ["-R", "-iso-level", "4"], True),
        ("Joliet с длинными именами", ["-J", "-joliet-long"], True),
    ]

    failures = []
    checked = 0

    with tempfile.TemporaryDirectory() as work:
        corpus = os.path.join(work, "corpus")
        build_corpus(corpus)
        expected = corpus_checksums(corpus)

        for name, options, names_kept in cases:
            image = os.path.join(work, "test.iso")
            if os.path.exists(image):
                os.remove(image)
            created = subprocess.run(
                [MAKE_ISO, "-quiet", "-o", image, *options, corpus],
                capture_output=True, text=True, stdin=subprocess.DEVNULL,
                timeout=600)
            if created.returncode != 0:
                failures.append(f"{name}: образ не создан: "
                                f"{created.stderr.strip()[:120]}")
                print(f"  ПРОВАЛ  {name}")
                continue

            ours, error = our_listing(probe, image)
            if ours is None:
                failures.append(f"{name}: наш разбор не удался: {error}")
                print(f"  ПРОВАЛ  {name}")
                continue

            before = len(failures)
            compare_contents(name, expected, ours, failures)
            if names_kept:
                compare_paths(name, expected, ours, failures)
            checked += len(expected)
            mark = "ок    " if len(failures) == before else "ПРОВАЛ"
            note = "" if names_kept else "  (имена искажает стандарт)"
            print(f"  {mark}  {name:<30} файлов: {len(ours)}{note}")

        # Символические ссылки хранит только Rock Ridge.
        link_root = os.path.join(work, "links")
        os.makedirs(link_root, exist_ok=True)
        with open(os.path.join(link_root, "цель.txt"), "w",
                  encoding="utf-8") as f:
            f.write("цель ссылки\n")
        os.symlink("цель.txt", os.path.join(link_root, "ссылка.txt"))

        image = os.path.join(work, "links.iso")
        subprocess.run([MAKE_ISO, "-quiet", "-R", "-o", image, link_root],
                       capture_output=True, text=True,
                       stdin=subprocess.DEVNULL, timeout=300)
        result = subprocess.run([probe, "list", image], capture_output=True,
                                text=True, stdin=subprocess.DEVNULL,
                                timeout=300)
        kept = "ссылка.txt -> цель.txt" in result.stdout
        print(f"  {'ок    ' if kept else 'ПРОВАЛ'}  "
              f"{'символическая ссылка':<30} цель сохранена")
        if not kept:
            failures.append("ссылка прочитана без цели")

    print()
    print(f"сверено файлов: {checked}")
    if failures:
        print(f"РАСХОЖДЕНИЙ: {len(failures)}")
        for line in failures[:25]:
            print("  " + line)
        return 1
    print("ВСЁ СОВПАЛО С ИСХОДНЫМИ ФАЙЛАМИ")
    return 0


if __name__ == "__main__":
    sys.exit(main())
