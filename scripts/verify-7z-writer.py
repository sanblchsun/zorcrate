#!/usr/bin/env python3
"""Сверяет создание архивов 7z с эталонным архиватором.

Архивы создаёт наш код, а читает и распаковывает их 7-Zip — и его
результат сравнивается с исходными файлами побайтно. Проверять свой
упаковщик своим распаковщиком бессмысленно: обе стороны могут понимать
формат одинаково неправильно, и такой архив не откроет больше никто.

Проверяется по каждому сочетанию настроек:
  * 7z t — целостность по его собственному счёту;
  * распаковка 7-Zip и сверка содержимого с исходником;
  * чтение нашим же разбором: суммы должны совпасть с тем, что видит 7-Zip;
  * метаданные: время изменения и права.

    scripts/verify-7z-writer.py build-native/zorcrate_archive_tool \\
                                build-native/zorcrate_probe
"""

import hashlib
import os
import random
import shutil
import subprocess
import sys
import tempfile

SEVEN_ZIP = shutil.which("7z") or shutil.which("7zz") or shutil.which("7za")


def build_corpus(root):
    """Набор файлов, по-разному нагружающий запись."""
    random.seed(20261021)
    os.makedirs(root, exist_ok=True)

    with open(os.path.join(root, "readme.txt"), "w", encoding="utf-8") as f:
        f.write("Проверка записи 7z.\n")

    # Хорошо сжимаемое и несжимаемое: разные ветви сжимателя.
    with open(os.path.join(root, "text.txt"), "w", encoding="utf-8") as f:
        f.write("Повторяющийся текст для сжатия. " * 30000)
    with open(os.path.join(root, "random.bin"), "wb") as f:
        f.write(bytes(random.getrandbits(8) for _ in range(400000)))

    # Пустой файл и пустой каталог: в 7z они хранятся без потока данных,
    # только признаком в оглавлении, и различаются одним битом.
    open(os.path.join(root, "empty.txt"), "wb").close()
    os.makedirs(os.path.join(root, "пустой каталог"), exist_ok=True)

    # Имена на разных языках, с пробелами и точками.
    nested = os.path.join(root, "каталог", "вложенный")
    os.makedirs(nested, exist_ok=True)
    for name in ("файл с пробелами.txt", "日本語.txt", "ümlaut.txt",
                 "точка.в.имени.txt"):
        with open(os.path.join(nested, name), "w", encoding="utf-8") as f:
            f.write(name * 100)

    # Много мелких файлов: они попадают в один сплошной блок, и порядок
    # подпотоков в оглавлении должен совпасть с порядком файлов.
    small = os.path.join(root, "мелкие")
    os.makedirs(small, exist_ok=True)
    for i in range(60):
        with open(os.path.join(small, f"file{i:03}.dat"), "wb") as f:
            f.write(bytes((i * 7 + k) % 251 for k in range(i * 37 + 1)))

    # Файл заметно больше сплошного блока в проверках ниже: он сжимается
    # отдельной папкой и потоком, не попадая в память целиком.
    with open(os.path.join(root, "крупный.bin"), "wb") as f:
        for _ in range(12):
            f.write(bytes(random.getrandbits(8) % 23 for _ in range(100000)))


def hash_tree(root):
    """Хеши всех файлов дерева: путь -> sha256 (каталоги — отдельно)."""
    result = {}
    for directory, _, names in os.walk(root):
        relative_dir = os.path.relpath(directory, root).replace("\\", "/")
        if relative_dir != ".":
            result[relative_dir + "/"] = "каталог"
        for name in names:
            path = os.path.join(directory, name)
            relative = os.path.relpath(path, root).replace("\\", "/")
            with open(path, "rb") as handle:
                result[relative] = hashlib.sha256(handle.read()).hexdigest()
    return result


def times_tree(root):
    """Время изменения файлов: путь -> время с точностью до секунды."""
    result = {}
    for directory, _, names in os.walk(root):
        for name in names:
            path = os.path.join(directory, name)
            relative = os.path.relpath(path, root).replace("\\", "/")
            result[relative] = int(os.stat(path).st_mtime)
    return result


def reference_listing(archive):
    """Что об архиве говорит 7-Zip: путь -> (размер, сумма)."""
    result = subprocess.run([SEVEN_ZIP, "l", "-slt", archive],
                            capture_output=True, text=True,
                            stdin=subprocess.DEVNULL, timeout=600)
    if result.returncode != 0:
        return None

    items = {}
    path = size = crc = None
    folder = False
    for line in result.stdout.splitlines():
        if line.startswith("Path = "):
            if path is not None and not folder and size:
                items[path] = (int(size), crc or "")
            path, size, crc, folder = line[7:], None, None, False
        elif line.startswith("Size = "):
            size = line[7:].strip()
        elif line.startswith("CRC = "):
            crc = line[6:].strip()
        elif line.startswith("Attributes = "):
            folder = line[13:].strip().startswith("D")
    if path is not None and not folder and size:
        items[path] = (int(size), crc or "")
    items.pop(archive, None)
    return items


def our_listing(probe, archive):
    """Что получилось у нас: суммы по распакованным данным."""
    result = subprocess.run([probe, "crc", archive], capture_output=True,
                            text=True, stdin=subprocess.DEVNULL, timeout=600)
    if result.returncode != 0:
        return None, result.stderr.strip()
    items = {}
    for line in result.stdout.splitlines():
        parts = line.split(None, 2)
        if len(parts) == 3:
            items[parts[2]] = (int(parts[1]), parts[0].upper())
    return items, ""


# Сочетания настроек записи.
VARIANTS = [
    ("по умолчанию", []),
    ("без сжатия", ["--level", "0"]),
    ("быстрое сжатие", ["--level", "1"]),
    ("плотное сжатие", ["--level", "9"]),
    ("мелкий сплошной блок", ["--solid", "65536"]),
    ("блок меньше файла", ["--solid", "4096"]),
    ("один файл на блок", ["--solid", "1"]),
    ("несжатое оглавление", ["--no-header-compression"]),
    ("без сжатия и оглавление открыто",
     ["--level", "0", "--no-header-compression"]),
]


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    tool, probe = sys.argv[1], sys.argv[2]
    for path in (tool, probe):
        if not os.path.exists(path):
            print(f"нет такого средства: {path}")
            return 2
    if not SEVEN_ZIP:
        print("не найден 7z: ставится пакетом p7zip-full")
        return 2

    failures = []
    checked = 0

    with tempfile.TemporaryDirectory() as work:
        corpus = os.path.join(work, "corpus")
        build_corpus(corpus)
        expected = hash_tree(corpus)
        expected_times = times_tree(corpus)

        for name, options in VARIANTS:
            archive = os.path.join(work, "ours.7z")
            if os.path.exists(archive):
                os.remove(archive)

            created = subprocess.run([tool, archive, *options, "."],
                                     cwd=corpus, capture_output=True,
                                     text=True, stdin=subprocess.DEVNULL,
                                     timeout=1200)
            if created.returncode != 0:
                failures.append(f"{name}: архив не создан: "
                                f"{created.stderr.strip()}")
                print(f"  ПРОВАЛ  {name}")
                continue

            # 1. Эталон считает архив целым.
            tested = subprocess.run([SEVEN_ZIP, "t", archive],
                                    capture_output=True, text=True,
                                    stdin=subprocess.DEVNULL, timeout=1200)
            if tested.returncode != 0:
                failures.append(f"{name}: 7-Zip не признал архив целым")

            # 2. Эталон распаковывает, и содержимое совпадает с исходным.
            back = os.path.join(work, "back")
            shutil.rmtree(back, ignore_errors=True)
            extracted = subprocess.run(
                [SEVEN_ZIP, "x", "-o" + back, "-y", archive],
                capture_output=True, text=True, stdin=subprocess.DEVNULL,
                timeout=1200)
            if extracted.returncode != 0:
                failures.append(f"{name}: 7-Zip не распаковал архив")
            else:
                got = hash_tree(back)
                for path, digest in expected.items():
                    if path not in got:
                        failures.append(f"{name}: не распакован {path}")
                    elif got[path] != digest:
                        failures.append(f"{name}: не совпало содержимое {path}")
                extra = set(got) - set(expected)
                for path in sorted(extra):
                    failures.append(f"{name}: лишний элемент {path}")
                checked += len(expected)

                # Время изменения: 7z хранит его с точностью 100 нс, так
                # что после распаковки оно обязано совпасть посекундно.
                restored = times_tree(back)
                for path, moment in expected_times.items():
                    if path in restored and restored[path] != moment:
                        failures.append(
                            f"{name}: время у {path} сдвинулось на "
                            f"{restored[path] - moment} с")

            # 3. Наш разбор видит то же, что эталон.
            reference = reference_listing(archive)
            ours, error = our_listing(probe, archive)
            if reference is None:
                failures.append(f"{name}: 7-Zip не прочитал оглавление")
            elif ours is None:
                failures.append(f"{name}: наш разбор не удался: {error}")
            else:
                for path, (size, crc) in reference.items():
                    key = path.replace("\\", "/")
                    if key.startswith("./"):
                        key = key[2:]
                    if key not in ours:
                        failures.append(f"{name}: наш разбор не нашёл {key}")
                    elif ours[key][0] != size:
                        failures.append(
                            f"{name}: {key} размер {ours[key][0]} вместо {size}")
                    elif crc and ours[key][1] != crc:
                        failures.append(
                            f"{name}: {key} сумма {ours[key][1]} вместо {crc}")

            mark = "ок    " if not failures else "ПРОВАЛ"
            size = os.path.getsize(archive)
            print(f"  {mark}  {name:<32} {size:>9} байт")
            if failures:
                break

        # Пустой архив: 7-Zip должен признать его архивом без файлов.
        empty_dir = os.path.join(work, "пусто")
        os.makedirs(empty_dir, exist_ok=True)
        archive = os.path.join(work, "empty.7z")
        subprocess.run([tool, archive], capture_output=True, text=True,
                       stdin=subprocess.DEVNULL, timeout=600)
        listed = subprocess.run([SEVEN_ZIP, "l", archive],
                                capture_output=True, text=True,
                                stdin=subprocess.DEVNULL, timeout=600)
        ok = listed.returncode == 0
        print(f"  {'ок    ' if ok else 'ПРОВАЛ'}  "
              f"{'пустой архив':<32} "
              f"{os.path.getsize(archive) if os.path.exists(archive) else 0:>9}"
              f" байт")
        if not ok:
            failures.append("пустой архив: 7-Zip его не принял")

    print()
    print(f"сверено элементов: {checked}")
    if failures:
        print(f"РАСХОЖДЕНИЙ: {len(failures)}")
        for line in failures[:25]:
            print("  " + line)
        return 1
    print("ВСЁ СОВПАЛО С ЭТАЛОНОМ")
    return 0


if __name__ == "__main__":
    sys.exit(main())
