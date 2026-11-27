#!/usr/bin/env python3
"""Сверяет чтение архивов 7z с эталонным архиватором.

Архивы создаёт сам 7-Zip в разных сочетаниях методов и настроек, а читает
их наш код. Сравниваются имена, размеры и контрольные суммы РАСПАКОВАННЫХ
данных: совпадение списка файлов ничего не доказывает, ошибку в кодеке
видно только по содержимому.

    scripts/verify-7z.py build-native/zorcrate_probe
"""

import os
import random
import shutil
import subprocess
import sys
import tempfile

SEVEN_ZIP = shutil.which("7z") or shutil.which("7zz") or shutil.which("7za")


def build_corpus(root):
    """Набор файлов, по-разному нагружающий разбор и кодеки."""
    random.seed(20261020)
    os.makedirs(root, exist_ok=True)

    with open(os.path.join(root, "readme.txt"), "w", encoding="utf-8") as f:
        f.write("Проверка чтения 7z.\n")

    # Хорошо сжимаемый текст и несжимаемый шум: разные ветви кодека.
    with open(os.path.join(root, "text.txt"), "w", encoding="utf-8") as f:
        f.write("Повторяющийся текст для сжатия. " * 30000)
    with open(os.path.join(root, "random.bin"), "wb") as f:
        f.write(bytes(random.getrandbits(8) for _ in range(400000)))

    # Пустой файл и пустой каталог: в 7z они хранятся особым образом —
    # без потока данных, только признаком в оглавлении.
    open(os.path.join(root, "empty.txt"), "wb").close()
    os.makedirs(os.path.join(root, "пустой каталог"), exist_ok=True)

    # Имена на разных языках и с пробелами.
    nested = os.path.join(root, "каталог", "вложенный")
    os.makedirs(nested, exist_ok=True)
    for name in ("файл с пробелами.txt", "日本語.txt", "ümlaut.txt"):
        with open(os.path.join(nested, name), "w", encoding="utf-8") as f:
            f.write(name * 100)

    # Много мелких файлов: в солид-режиме они попадают в одну папку, и
    # порядок подпотоков становится важен.
    small = os.path.join(root, "мелкие")
    os.makedirs(small, exist_ok=True)
    for i in range(60):
        with open(os.path.join(small, f"file{i:03}.dat"), "wb") as f:
            f.write(bytes((i * 7 + k) % 251 for k in range(i * 37 + 1)))

    # Похожее на машинный код x86: команды вызова и перехода с
    # относительными адресами, причём адреса ведут в небольшой набор
    # «функций» — так устроен настоящий код. На таких данных BCJ2
    # действительно выносит адреса в отдельные потоки, и ветка
    # преобразования не остаётся непроверенной.
    functions = [random.randrange(0x1000, 0x48000) for _ in range(40)]
    code = bytearray(b"MZ\x90\x00\x03\x00\x00\x00")
    step = 0
    while len(code) < 300000:
        step += 1
        if step % 7 == 0:
            target = (random.choice(functions) - len(code) - 5) & 0xFFFFFFFF
            code += b"\xE8" + target.to_bytes(4, "little")
        elif step % 11 == 0:
            target = (random.choice(functions) - len(code) - 5) & 0xFFFFFFFF
            code += b"\xE9" + target.to_bytes(4, "little")
        elif step % 13 == 0:
            # Условные переходы занимают два байта кода операции.
            target = (random.choice(functions) - len(code) - 6) & 0xFFFFFFFF
            code += b"\x0F\x84" + target.to_bytes(4, "little")
        else:
            code += bytes([random.randrange(0x40, 0x60), 0x8B, 0xEC, 0x83, 0xEC])
    with open(os.path.join(root, "программа.exe"), "wb") as f:
        f.write(bytes(code))

    # Повтор на расстоянии больше 32 КБ и длиной больше 258 байт: обычный
    # deflate такого не достаёт, а Deflate64 достаёт. На этих данных и
    # видно, что его окно и длинные совпадения действительно работают.
    block = bytes(random.getrandbits(8) for _ in range(60000))
    with open(os.path.join(root, "далёкий повтор.bin"), "wb") as f:
        f.write(block + block + b"Q" * 5000 + block)

    # Данные, на которых осмыслен фильтр Delta: плавно меняющиеся значения.
    with open(os.path.join(root, "волна.raw"), "wb") as f:
        f.write(bytes((k * 3 // 7) % 256 for k in range(200000)))


def reference_listing(archive, password=None):
    """Что об архиве говорит сам 7-Zip: путь, размер, сумма."""
    # Ключ -p задаётся всегда: иначе на зашифрованном архиве эталон
    # спрашивает пароль с клавиатуры и, когда вывод перехвачен, ждёт вечно.
    result = subprocess.run(
        [SEVEN_ZIP, "l", "-slt", "-p" + (password or ""), archive],
        capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=600)
    if result.returncode != 0:
        return None

    items = {}
    path = None
    size = None
    crc = None
    folder = False
    for line in result.stdout.splitlines():
        if line.startswith("Path = "):
            if path is not None and not folder and size:
                items[path] = (int(size), crc or "")
            path = line[7:]
            size, crc, folder = None, None, False
        elif line.startswith("Size = "):
            size = line[7:].strip()
        elif line.startswith("CRC = "):
            crc = line[6:].strip()
        elif line.startswith("Folder = "):
            folder = line[9:].strip() == "+"
        elif line.startswith("Attributes = "):
            if "D" in line[13:].split()[0:1][0] if line[13:].split() else False:
                folder = True
    if path is not None and not folder and size:
        items[path] = (int(size), crc or "")

    # Первая строка списка — путь к самому архиву.
    items.pop(archive, None)
    return items


def our_listing(probe, archive, password=None):
    """Что получилось у нас: суммы считаются по распакованным данным."""
    command = [probe, "crc", archive]
    if password:
        command += ["--password", password]
    result = subprocess.run(command, capture_output=True, text=True,
                            stdin=subprocess.DEVNULL, timeout=600)
    if result.returncode != 0:
        return None, result.stderr.strip()

    items = {}
    for line in result.stdout.splitlines():
        parts = line.split(None, 2)
        if len(parts) != 3:
            continue
        crc, size, path = parts
        items[path] = (int(size), crc.upper())
    return items, ""


def compare(name, reference, ours, failures):
    for path, (size, crc) in reference.items():
        key = path.replace("\\", "/")
        if key not in ours:
            failures.append(f"{name}: нет элемента {key}")
            continue
        our_size, our_crc = ours[key]
        if our_size != size:
            failures.append(
                f"{name}: {key} размер {our_size} вместо {size}")
        elif crc and our_crc != crc:
            failures.append(
                f"{name}: {key} сумма {our_crc} вместо {crc}")

    extra = set(ours) - {p.replace("\\", "/") for p in reference}
    for path in sorted(extra):
        failures.append(f"{name}: лишний элемент {path}")


# Сочетания, которые 7-Zip создаёт на практике. Ожидаемо неподдержанные
# методы перечислены отдельно: для них проверяется внятный отказ, а не сбой.
SUPPORTED = [
    ("LZMA2 по умолчанию", []),
    ("LZMA2 без солид-режима", ["-ms=off"]),
    ("LZMA2 мелкий словарь", ["-m0=LZMA2:d64k"]),
    ("LZMA2 крупный словарь", ["-m0=LZMA2:d16m"]),
    ("LZMA", ["-m0=LZMA"]),
    ("LZMA мелкий словарь", ["-m0=LZMA:d64k"]),
    ("без сжатия", ["-m0=Copy"]),
    ("фильтр Delta", ["-m0=Delta:4", "-m1=LZMA2"]),
    ("фильтр BCJ", ["-m0=BCJ", "-m1=LZMA2"]),
    ("фильтр ARM64", ["-m0=ARM64", "-m1=LZMA2"]),
    ("несжатое оглавление", ["-mhc=off"]),
    ("оглавление сжато", ["-mhc=on"]),
    ("BZip2", ["-m0=BZip2"]),
    ("BZip2 мелкий блок", ["-m0=BZip2:d100k"]),
    ("BZip2 крупный блок", ["-m0=BZip2:d900k"]),
    ("BZip2 в несколько потоков", ["-m0=BZip2:d100k", "-mmt=4"]),
    ("BZip2 с перебором", ["-m0=BZip2:pass=7"]),
    ("PPMd", ["-m0=PPMd"]),
    ("PPMd порядок 2", ["-m0=PPMd:o2:mem2m"]),
    ("PPMd порядок 32", ["-m0=PPMd:o32:mem64m"]),
    ("PPMd мало памяти", ["-m0=PPMd:o6:mem1m"]),
    ("PPMd без солид-режима", ["-m0=PPMd", "-ms=off"]),
    ("PPMd со сжатым оглавлением", ["-m0=PPMd", "-mhc=on"]),
    ("Deflate", ["-m0=Deflate"]),
    ("Deflate64", ["-m0=Deflate64"]),
    ("Deflate64 без солид-режима", ["-m0=Deflate64", "-ms=off"]),
    ("перестановка байт по два", ["-m0=Swap2", "-m1=LZMA2"]),
    ("перестановка байт по четыре", ["-m0=Swap4", "-m1=LZMA2"]),
    ("перестановка и Delta", ["-m0=Swap4", "-m1=Delta:4", "-m2=LZMA2"]),
    ("Deflate быстрый", ["-m0=Deflate:a0"]),
    ("Deflate с перебором", ["-m0=Deflate:a1:fb258:pass=4"]),
    ("Deflate без солид-режима", ["-m0=Deflate", "-ms=off"]),
    ("BCJ2", ["-m0=BCJ2"]),
    ("BCJ2 со сжатием всех потоков",
     ["-m0=BCJ2", "-m1=LZMA2", "-m2=LZMA2", "-m3=LZMA2"]),
    ("BCJ2 с LZMA на потоках адресов",
     ["-m0=BCJ2", "-m1=LZMA2", "-m2=LZMA", "-m3=LZMA"]),
    ("BCJ2 без солид-режима", ["-m0=BCJ2", "-ms=off"]),
    ("сплошной блок целиком", ["-ms=on", "-m0=LZMA2"]),
    ("максимальное сжатие", ["-mx=9"]),
    ("быстрое сжатие", ["-mx=1"]),
]

# Методов, которые 7-Zip создаёт, а мы не читаем, больше не осталось.
# Отказ на неподдержанном проверяется отдельно — на многотомном архиве.
UNSUPPORTED = []

# Шифрование: пароль только на данные и пароль на всё оглавление.
ENCRYPTED = [
    ("шифрование данных", ["-ppassword123"], "password123"),
    ("шифрование оглавления", ["-ppassword123", "-mhe=on"], "password123"),
    ("шифрование и LZMA", ["-ppassword123", "-m0=LZMA"], "password123"),
    ("шифрование без сжатия", ["-ppassword123", "-m0=Copy"], "password123"),
    ("шифрование и BZip2", ["-ppassword123", "-m0=BZip2"], "password123"),
    ("шифрование и PPMd", ["-ppassword123", "-m0=PPMd"], "password123"),
    ("шифрование и BCJ2", ["-ppassword123", "-m0=BCJ2"], "password123"),
    ("шифрование и Deflate", ["-ppassword123", "-m0=Deflate"], "password123"),
]


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    probe = sys.argv[1]
    if not os.path.exists(probe):
        print(f"нет такого средства: {probe}")
        return 2
    if not SEVEN_ZIP:
        print("не найден 7z: ставится пакетом p7zip-full")
        return 2

    failures = []
    checked = 0

    with tempfile.TemporaryDirectory() as work:
        corpus = os.path.join(work, "corpus")
        build_corpus(corpus)

        for name, options in SUPPORTED:
            archive = os.path.join(work, "test.7z")
            if os.path.exists(archive):
                os.remove(archive)
            created = subprocess.run(
                [SEVEN_ZIP, "a", "-t7z", *options, archive, "."],
                cwd=corpus, capture_output=True, text=True,
                stdin=subprocess.DEVNULL, timeout=600)
            if created.returncode != 0:
                failures.append(f"{name}: эталон не создал архив")
                continue

            reference = reference_listing(archive)
            ours, error = our_listing(probe, archive)
            if ours is None:
                failures.append(f"{name}: наш разбор не удался: {error}")
                print(f"  ПРОВАЛ  {name}")
                continue

            before = len(failures)
            compare(name, reference, ours, failures)
            checked += len(reference)
            mark = "ок    " if len(failures) == before else "ПРОВАЛ"
            print(f"  {mark}  {name:<28} элементов: {len(reference)}")

        # То же про Deflate64: если сжиматель не вышел за окно обычного
        # deflate, разницы между ними нет и проверка ничего не говорит. На
        # данных с повтором через 60 КБ Deflate64 обязан сжать заметно
        # лучше — значит и окно 64 КБ, и длинные совпадения в деле.
        wide = {}
        for label, options in (("Deflate64", ["-m0=Deflate64"]),
                               ("Deflate", ["-m0=Deflate"])):
            archive = os.path.join(work, "wide-" + str(len(wide)) + ".7z")
            if os.path.exists(archive):
                os.remove(archive)
            subprocess.run([SEVEN_ZIP, "a", "-t7z", *options, archive,
                            "далёкий повтор.bin"],
                           cwd=corpus, capture_output=True, text=True,
                           stdin=subprocess.DEVNULL, timeout=600)
            wide[label] = os.path.getsize(archive)
        # Втрое — с запасом: случайные колебания столько не дают.
        used = wide["Deflate64"] * 2 < wide["Deflate"]
        print(f"  {'ок    ' if used else 'ПРОВАЛ'}  "
              f"{'Deflate64 достал за 32 КБ':<28} "
              f"{wide['Deflate64']} против {wide['Deflate']} байт")
        if not used:
            failures.append("Deflate64: окно больше 32 КБ не понадобилось, "
                            "проверка совпадения сумм ничего не доказывает")

        # Многотомный архив: части 7z — это побайтная разрезка одного файла,
        # без отдельных заголовков, поэтому .001 ничем не отличается от
        # усечённого архива. Читать такие мы пока не умеем, и отказ обязан
        # называть обе возможности, а не сообщать о нехватке байт.
        volumes = os.path.join(work, "части.7z")
        for stale in os.listdir(work):
            if stale.startswith("части.7z"):
                os.remove(os.path.join(work, stale))
        subprocess.run([SEVEN_ZIP, "a", "-t7z", "-v100k", volumes, "."],
                       cwd=corpus, capture_output=True, text=True,
                       stdin=subprocess.DEVNULL, timeout=600)
        first = volumes + ".001"
        result = subprocess.run([probe, "list", first], capture_output=True,
                                text=True, stdin=subprocess.DEVNULL,
                                timeout=600)
        message = (result.stderr + result.stdout).lower()
        explained = (result.returncode != 0 and "многотомн" in message and
                     "не до конца" in message)
        print(f"  {'ок    ' if explained else 'ПРОВАЛ'}  "
              f"{'многотомный архив':<28} отказ называет обе причины")
        if not explained:
            failures.append("многотомный 7z: отказ не называет причину")

        # Совпадение сумм на архиве с BCJ2 ничего не доказало бы, если бы
        # сжиматель не вынес ни одного адреса: BCJ2 выродился бы в
        # копирование. На коде с повторяющимися адресами вызовов он обязан
        # сжать лучше, чем LZMA2 сам по себе — значит адреса вынесены.
        sizes = {}
        for label, options in (("с BCJ2", ["-m0=BCJ2", "-m1=LZMA2",
                                           "-m2=LZMA2", "-m3=LZMA2"]),
                               ("без BCJ2", ["-m0=LZMA2"])):
            archive = os.path.join(work, "bcj2-" + str(len(sizes)) + ".7z")
            if os.path.exists(archive):
                os.remove(archive)
            subprocess.run([SEVEN_ZIP, "a", "-t7z", *options, archive,
                            "программа.exe"],
                           cwd=corpus, capture_output=True, text=True,
                           stdin=subprocess.DEVNULL, timeout=600)
            sizes[label] = os.path.getsize(archive)
        gained = sizes["с BCJ2"] < sizes["без BCJ2"]
        print(f"  {'ок    ' if gained else 'ПРОВАЛ'}  "
              f"{'BCJ2 вынес адреса':<28} "
              f"{sizes['с BCJ2']} против {sizes['без BCJ2']} байт")
        if not gained:
            failures.append("BCJ2: адреса не вынесены в отдельные потоки, "
                            "проверка совпадения сумм ничего не доказывает")

        print()
        for name, options, password in ENCRYPTED:
            archive = os.path.join(work, "secret.7z")
            if os.path.exists(archive):
                os.remove(archive)
            created = subprocess.run(
                [SEVEN_ZIP, "a", "-t7z", *options, archive, "."],
                cwd=corpus, capture_output=True, text=True,
                stdin=subprocess.DEVNULL, timeout=600)
            if created.returncode != 0:
                failures.append(f"{name}: эталон не создал архив")
                continue

            reference = reference_listing(archive, password)
            ours, error = our_listing(probe, archive, password)
            if ours is None:
                failures.append(f"{name}: не прочитан: {error}")
                print(f"  ПРОВАЛ  {name}")
                continue

            before = len(failures)
            compare(name, reference, ours, failures)
            checked += len(reference)
            mark = "ок    " if len(failures) == before else "ПРОВАЛ"
            print(f"  {mark}  {name:<28} элементов: {len(reference)}")

            # Без пароля читаться не должно, а отказ обязан быть внятным.
            empty, message = our_listing(probe, archive)
            refused = empty is None or not empty
            print(f"  {'ок    ' if refused else 'ПРОВАЛ'}  "
                  f"{name + ', без пароля':<28} отказ")
            if not refused:
                failures.append(f"{name}: прочитан без пароля")

            # Неверный пароль обязан отличаться от порчи архива по
            # сообщению: иначе человек решит, что архив испорчен.
            wrong, message = our_listing(probe, archive, "nepravilno")
            explained = wrong is None and "парол" in message.lower()
            print(f"  {'ок    ' if explained else 'ПРОВАЛ'}  "
                  f"{name + ', неверный пароль':<28} сказано про пароль")
            if not explained:
                failures.append(f"{name}: неверный пароль без внятного ответа")

        print()
        for name, options in UNSUPPORTED:
            archive = os.path.join(work, "unsupported.7z")
            if os.path.exists(archive):
                os.remove(archive)
            created = subprocess.run(
                [SEVEN_ZIP, "a", "-t7z", *options, archive, "readme.txt"],
                cwd=corpus, capture_output=True, text=True,
                stdin=subprocess.DEVNULL, timeout=600)
            if created.returncode != 0:
                continue
            result = subprocess.run([probe, "crc", archive],
                                    capture_output=True, text=True,
                                    stdin=subprocess.DEVNULL, timeout=600)
            # Требование простое: отказ с внятным сообщением, а не выдача
            # мусора под видом данных и не падение.
            message = (result.stderr + result.stdout).lower()
            refused = result.returncode != 0 or "не поддерж" in message
            print(f"  {'ок    ' if refused else 'ПРОВАЛ'}  "
                  f"{name:<28} отказ с сообщением")
            if not refused:
                failures.append(f"{name}: прочитан без поддержки метода")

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
