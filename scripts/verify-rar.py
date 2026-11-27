#!/usr/bin/env python3
"""Сверяет чтение архивов RAR с независимой реализацией.

Важная оговорка про смысл этой проверки. Сам распаковщик RAR — код
RARLAB, мы его не писали и не проверяем. Проверяется наша обвязка:
сопоставление элементов, перевод имён, пропуск ненужных файлов в сплошном
архиве, передача пароля, учёт ссылок и каталогов. Ошибка там выглядит как
перепутанные или усечённые данные, и видно её только по содержимому.

Поэтому эталоном взят не unrar (это был бы тот же код), а собственная
реализация RAR в 7-Zip, написанная независимо.

    scripts/verify-rar.py build-native/zorcrate_probe /путь/к/rar [/путь/к/rar6]

Второй rar нужен для формата RAR 4: современные версии его уже не создают.
"""

import os
import random
import shutil
import subprocess
import sys
import tempfile

SEVEN_ZIP = shutil.which("7z") or shutil.which("7zz") or shutil.which("7za")


def build_corpus(root):
    random.seed(20261020)
    os.makedirs(root, exist_ok=True)

    with open(os.path.join(root, "readme.txt"), "w", encoding="utf-8") as f:
        f.write("Проверка чтения RAR.\n")
    with open(os.path.join(root, "text.txt"), "w", encoding="utf-8") as f:
        f.write("Повторяющийся текст для сжатия. " * 30000)
    with open(os.path.join(root, "random.bin"), "wb") as f:
        f.write(bytes(random.getrandbits(8) for _ in range(400000)))

    open(os.path.join(root, "empty.txt"), "wb").close()
    os.makedirs(os.path.join(root, "пустой каталог"), exist_ok=True)

    nested = os.path.join(root, "каталог", "вложенный")
    os.makedirs(nested, exist_ok=True)
    for name in ("файл с пробелами.txt", "日本語.txt", "ümlaut.txt"):
        with open(os.path.join(nested, name), "w", encoding="utf-8") as f:
            f.write(name * 100)

    # Много мелких файлов: в сплошном архиве они сжаты одним потоком, и
    # пропуск ненужных обязан работать правильно.
    small = os.path.join(root, "мелкие")
    os.makedirs(small, exist_ok=True)
    for i in range(50):
        with open(os.path.join(small, f"file{i:03}.dat"), "wb") as f:
            f.write(bytes((i * 7 + k) % 251 for k in range(i * 41 + 1)))


def corpus_checksums(root):
    """Настоящие размеры и суммы исходных файлов."""
    import zlib
    sums = {}
    for directory, _, names in os.walk(root):
        for name in names:
            full = os.path.join(directory, name)
            relative = os.path.relpath(full, root).replace(os.sep, "/")
            with open(full, "rb") as handle:
                data = handle.read()
            sums[relative] = (len(data), "%08X" % (zlib.crc32(data) & 0xFFFFFFFF))
    return sums


def reference_listing(archive, password=None):
    # Без ключа -p эталон на зашифрованном архиве спрашивает пароль с
    # клавиатуры и, когда вывод перехвачен, ждёт его бесконечно. Поэтому
    # ключ задаётся всегда, а ввод закрыт.
    command = [SEVEN_ZIP, "l", "-slt", "-p" + (password or ""), archive]
    result = subprocess.run(command, capture_output=True, text=True,
                            stdin=subprocess.DEVNULL, timeout=300)
    if result.returncode != 0:
        return None

    items = {}
    path = size = crc = None
    folder = False
    for line in result.stdout.splitlines():
        if line.startswith("Path = "):
            if path and not folder and size and crc:
                items[path.replace("\\", "/")] = (int(size), crc)
            path, size, crc, folder = line[7:], None, None, False
        elif line.startswith("Size = "):
            size = line[7:].strip()
        elif line.startswith("CRC = "):
            crc = line[6:].strip()
        elif line.startswith("Folder = "):
            folder = line[9:].strip() == "+"
    if path and not folder and size and crc:
        items[path.replace("\\", "/")] = (int(size), crc)

    items.pop(archive, None)
    # Каталоги 7-Zip показывает с нулевой суммой — их не сверяем.
    return {k: v for k, v in items.items() if v[1] != "00000000"}


def our_listing(probe, archive, password=None):
    command = [probe, "crc", archive]
    if password:
        command += ["--password", password]
    result = subprocess.run(command, capture_output=True, text=True,
                            stdin=subprocess.DEVNULL, timeout=300)
    if result.returncode != 0:
        return None, (result.stderr or result.stdout).strip()

    items = {}
    for line in result.stdout.splitlines():
        parts = line.split(None, 2)
        if len(parts) == 3:
            crc, size, path = parts
            items[path] = (int(size), crc.upper())
    return items, ""


def compare(name, reference, ours, failures):
    for path, (size, crc) in reference.items():
        if path not in ours:
            failures.append(f"{name}: нет элемента {path}")
            continue
        our_size, our_crc = ours[path]
        if our_size != size:
            failures.append(f"{name}: {path} размер {our_size} вместо {size}")
        elif our_crc != crc:
            failures.append(f"{name}: {path} сумма {our_crc} вместо {crc}")


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    probe, rar = sys.argv[1], sys.argv[2]
    rar_old = sys.argv[3] if len(sys.argv) > 3 else None

    for tool in (probe, rar):
        if not os.path.exists(tool):
            print(f"нет такого средства: {tool}")
            return 2
    if not SEVEN_ZIP:
        print("не найден 7z: нужен как независимый эталон")
        return 2

    cases = [
        ("RAR5 по умолчанию", rar, []),
        ("RAR5 без сжатия", rar, ["-m0"]),
        ("RAR5 максимальное сжатие", rar, ["-m5"]),
        ("RAR5 сплошной архив", rar, ["-s"]),
        ("RAR5 с записью для восстановления", rar, ["-rr5p"]),
        ("RAR5 хеш BLAKE2", rar, ["-htb"]),
        ("RAR5 мелкий словарь", rar, ["-md1m"]),
    ]
    if rar_old:
        cases += [
            ("RAR4 по умолчанию", rar_old, ["-ma4"]),
            ("RAR4 без сжатия", rar_old, ["-ma4", "-m0"]),
            ("RAR4 сплошной архив", rar_old, ["-ma4", "-s"]),
            ("RAR4 максимальное сжатие", rar_old, ["-ma4", "-m5"]),
            ("RAR5 старой версией", rar_old, ["-ma5"]),
        ]

    failures = []
    checked = 0

    with tempfile.TemporaryDirectory() as work:
        corpus = os.path.join(work, "corpus")
        build_corpus(corpus)
        expected = corpus_checksums(corpus)

        for name, tool, options in cases:
            archive = os.path.join(work, "test.rar")
            if os.path.exists(archive):
                os.remove(archive)
            created = subprocess.run([tool, "a", "-r", "-y", *options,
                                      archive, "."],
                                     cwd=corpus, capture_output=True, text=True,
                                     stdin=subprocess.DEVNULL, timeout=600)
            if created.returncode != 0:
                failures.append(f"{name}: эталон не создал архив")
                print(f"  ПРОВАЛ  {name}")
                continue

            reference = reference_listing(archive)
            ours, error = our_listing(probe, archive)
            if ours is None:
                failures.append(f"{name}: наш разбор не удался: {error}")
                print(f"  ПРОВАЛ  {name}")
                continue

            before = len(failures)
            compare(name, expected, ours, failures)
            checked += len(expected)
            if reference:
                # Второе мнение: независимая реализация RAR в 7-Zip.
                compare(name + " (эталон)", reference, ours, failures)
            mark = "ок    " if len(failures) == before else "ПРОВАЛ"
            note = "" if reference else "  (эталон сумм не дал)"
            print(f"  {mark}  {name:<34} элементов: {len(expected)}{note}")

        # --- Шифрование: пароль только на данные и пароль на оглавление.
        print()
        for name, options, password in [
            ("RAR5 с паролём", ["-ppassword123"], "password123"),
            ("RAR5 с зашифрованным оглавлением", ["-hppassword123"],
             "password123"),
        ]:
            archive = os.path.join(work, "secret.rar")
            if os.path.exists(archive):
                os.remove(archive)
            created = subprocess.run(
                [rar, "a", "-r", "-y", *options, archive, "readme.txt",
                 "text.txt"],
                cwd=corpus, capture_output=True, text=True,
                stdin=subprocess.DEVNULL, timeout=600)
            if created.returncode != 0:
                failures.append(f"{name}: эталон не создал архив")
                continue

            ours, error = our_listing(probe, archive, password)
            if ours is None:
                failures.append(f"{name}: не прочитан: {error}")
                print(f"  ПРОВАЛ  {name}")
                continue
            before = len(failures)
            # Только с исходными файлами: хранимую сумму RAR 5 у
            # зашифрованных элементов намеренно искажает.
            subset = {k: v for k, v in expected.items()
                      if k in ("readme.txt", "text.txt")}
            compare(name, subset, ours, failures)
            checked += len(subset)
            mark = "ок    " if len(failures) == before else "ПРОВАЛ"
            print(f"  {mark}  {name:<34} элементов: {len(ours)}")

            # Без пароля читаться не должно — и отказ обязан быть внятным.
            empty, message = our_listing(probe, archive)
            if empty is not None and empty:
                failures.append(f"{name}: прочитан без пароля")
                print(f"  ПРОВАЛ  {name}: прочитан без пароля")
            else:
                print(f"  ок      {name + ', без пароля':<34} отказ")

        # --- Многотомный архив: ожидается внятный отказ.
        print()
        archive = os.path.join(work, "volumes.rar")
        created = subprocess.run(
            [rar, "a", "-r", "-y", "-v100k", archive, "random.bin"],
            cwd=corpus, capture_output=True, text=True,
            stdin=subprocess.DEVNULL, timeout=600)
        if created.returncode == 0:
            first = archive if os.path.exists(archive) else \
                    os.path.join(work, "volumes.part1.rar")
            result = subprocess.run([probe, "crc", first],
                                    capture_output=True, text=True,
                                    stdin=subprocess.DEVNULL, timeout=300)
            message = (result.stderr + result.stdout).lower()
            refused = result.returncode != 0 or "не поддерж" in message
            print(f"  {'ок    ' if refused else 'ПРОВАЛ'}  "
                  f"{'многотомный архив':<34} отказ с сообщением")
            if not refused:
                failures.append("многотомный архив прочитан без поддержки")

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
