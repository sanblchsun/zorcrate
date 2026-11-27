#!/usr/bin/env python3
"""Сверяет чтение gz, bz2 и zip нетипичных методов с эталоном.

Эталон — модули gzip, bz2 и tarfile из Python, то есть zlib, libbz2 и
независимая реализация tar. Они сжимают, наш код распаковывает, и
сравниваются контрольные суммы каждого распакованного файла. Совпадение
списка имён ничего не доказывает: сверяется CRC содержимого.

Проверяется и то, что легко сломать незаметно:

  * несколько склеенных членов gzip — так пишет pigz и так получается от
    склейки файлов; прочитать только первый значит молча потерять данные;
  * имя в заголовке gzip, в том числе вне латиницы;
  * tar внутри — он должен показываться содержимым, а не одним элементом;
  * посторонние данные после сжатого потока;
  * подмена расширения: .tar.gz без tar внутри и .gz с tar внутри.

    scripts/verify-packed.py build-native/zorcrate_probe
"""

import bz2
import gzip
import io
import os
import random
import subprocess
import sys
import tarfile
import tempfile
import zlib


def random_bytes(generator, size):
    return generator.randbytes(size)


def text_blob(generator, size):
    """Текст, похожий на настоящий: сжимается, но не до нуля."""
    words = ["архив", "zorcrate", "поток", "данные", "сжатие", "проверка"]
    out = []
    length = 0
    while length < size:
        piece = generator.choice(words)
        piece += " " if generator.random() < 0.8 else "\n"
        out.append(piece)
        length += len(piece.encode("utf-8"))
    return "".join(out).encode("utf-8")[:size]


def make_tar(entries):
    buffer = io.BytesIO()
    with tarfile.open(fileobj=buffer, mode="w") as archive:
        for name, content in entries:
            info = tarfile.TarInfo(name)
            info.size = len(content)
            info.mtime = 1700000000
            archive.addfile(info, io.BytesIO(content))
    return buffer.getvalue()


def gzip_bytes(data, name="", level=6, mtime=1700000000):
    buffer = io.BytesIO()
    stream = gzip.GzipFile(filename=name, mode="wb", fileobj=buffer,
                           compresslevel=level, mtime=mtime)
    stream.write(data)
    stream.close()
    return buffer.getvalue()


def gzip_with_raw_name(data, raw_name):
    """gzip с именем, записанным байтами как есть.

    Нужно потому, что Python отказывается писать в заголовок имя, которое
    не укладывается в ISO 8859-1, а в природе такие файлы есть: gzip под
    Unix пишет туда байты имени, то есть обычно UTF-8.
    """
    body = gzip_bytes(data)
    header = bytearray(body[:10])
    header[3] |= 0x08   # признак «есть имя»
    return bytes(header) + raw_name + b"\x00" + body[10:]


def cases():
    """Наборы: (имя файла, содержимое архива, ожидаемые элементы)."""
    generator = random.Random(20261115)
    result = []

    # Простые файлы разного рода и размера. У gzip имя записано в
    # заголовке, у bzip2 его негде взять, кроме имени файла.
    for size in (0, 1, 100, 70000, 1 << 20):
        data = text_blob(generator, size) if size else b""
        result.append((f"текст{size}.txt.gz", gzip_bytes(data, "stored.txt"),
                       [("stored.txt", data)]))
        result.append((f"текст{size}.txt.bz2", bz2.compress(data, 9),
                       [(f"текст{size}.txt", data)]))

    # Имя в заголовке вне латиницы. Формат предписывает ISO 8859-1, но
    # gzip под Unix пишет туда байты имени как есть, то есть UTF-8;
    # Python так не умеет, поэтому заголовок собирается руками.
    cyrillic = text_blob(generator, 2048)
    result.append(("имя.gz",
                   gzip_with_raw_name(cyrillic, "записка.txt".encode("utf-8")),
                   [("записка.txt", cyrillic)]))
    # И то же имя в предписанной кодировке.
    result.append(("latin.gz",
                   gzip_with_raw_name(cyrillic, "créé.txt".encode("latin-1")),
                   [("créé.txt", cyrillic)]))

    # Несжимаемые данные: deflate вынужден хранить блоки как есть.
    noise = random_bytes(generator, 200000)
    result.append(("шум.bin.gz", gzip_bytes(noise), [("шум.bin", noise)]))
    result.append(("шум.bin.bz2", bz2.compress(noise, 1), [("шум.bin", noise)]))

    # Уровни сжатия.
    sample = text_blob(generator, 300000)
    for level in range(1, 10):
        result.append((f"уровень{level}.txt.gz", gzip_bytes(sample, "", level),
                       [(f"уровень{level}.txt", sample)]))

    # Склеенные члены gzip.
    parts = [text_blob(generator, 5000) for _ in range(4)]
    glued = b"".join(gzip_bytes(part) for part in parts)
    result.append(("склейка.dat.gz", glued,
                   [("склейка.dat", b"".join(parts))]))

    # Склеенные потоки bzip2 — так пишет pbzip2.
    pieces = [text_blob(generator, 40000) for _ in range(3)]
    result.append(("многопоток.dat.bz2",
                   b"".join(bz2.compress(piece, 9) for piece in pieces),
                   [("многопоток.dat", b"".join(pieces))]))

    # Посторонние данные после потока: архив всё равно читается.
    tail = gzip_bytes(sample, "хвост.txt") + b"\x00\x01\x02" + "мусор".encode("utf-8")
    result.append(("хвост.txt.gz", tail, [("хвост.txt", sample)]))

    # tar внутри: показывается содержимым.
    entries = [("src/a.txt", text_blob(generator, 1000)),
               ("src/вложено/b.bin", random_bytes(generator, 3000)),
               ("README", b"zorcrate\n")]
    tar = make_tar(entries)
    result.append(("исходники.tar.gz", gzip_bytes(tar, "исходники.tar"),
                   entries))
    result.append(("исходники.tar.bz2", bz2.compress(tar, 9), entries))
    result.append(("исходники.tgz", gzip_bytes(tar), entries))
    result.append(("исходники.tbz2", bz2.compress(tar, 1), entries))

    # Расширение обещает tar, а внутри его нет: решает содержимое.
    result.append(("обманка.tar.gz", gzip_bytes(noise),
                   [("обманка.tar", noise)]))
    # И наоборот: расширение ничего не обещает, а tar внутри есть.
    result.append(("безымянный.gz", gzip_bytes(tar), entries))

    # zip, сжатый не deflate: такие делает 7-Zip, выбирая «ZIP + LZMA»
    # или «ZIP + BZip2», и в природе они встречаются.
    import zipfile
    methods = [("store", zipfile.ZIP_STORED), ("deflate", zipfile.ZIP_DEFLATED),
               ("bzip2", zipfile.ZIP_BZIP2), ("lzma", zipfile.ZIP_LZMA)]
    inside = [("большой.txt", text_blob(generator, 50000)),
              ("малый.txt", b"ok\n"),
              ("шум.bin", random_bytes(generator, 20000))]
    for name, method in methods:
        buffer = io.BytesIO()
        with zipfile.ZipFile(buffer, "w", method) as archive:
            for entry_name, content in inside:
                archive.writestr(entry_name, content)
        result.append((f"метод-{name}.zip", buffer.getvalue(), inside))

    return result


def probe_crc(tool, path):
    """Контрольные суммы элементов по версии нашего кода."""
    finished = subprocess.run([tool, "crc", path], capture_output=True,
                              text=True)
    if finished.returncode != 0:
        return None, finished.stderr.strip()

    items = {}
    for line in finished.stdout.splitlines():
        crc, size, name = line.split(None, 2)
        items[name] = (int(crc, 16), int(size))
    return items, ""


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    tool = sys.argv[1]
    if not os.path.exists(tool):
        sys.exit(f"нет {tool}: соберите build-native --target zorcrate_probe")

    checked = 0
    failed = 0
    with tempfile.TemporaryDirectory() as folder:
        for name, archive, entries in cases():
            path = os.path.join(folder, name)
            with open(path, "wb") as handle:
                handle.write(archive)

            got, error = probe_crc(tool, path)
            checked += 1
            if got is None:
                failed += 1
                print(f"ПРОВАЛ {name}: {error}")
                continue

            expected = {entry_name: (zlib.crc32(content) & 0xFFFFFFFF,
                                     len(content))
                        for entry_name, content in entries}
            if got != expected:
                failed += 1
                print(f"ПРОВАЛ {name}")
                for key in sorted(set(expected) | set(got)):
                    if expected.get(key) != got.get(key):
                        print(f"       {key}: ожидалось {expected.get(key)}, "
                              f"получено {got.get(key)}")

    print(f"\nпроверено наборов: {checked}, провалено: {failed}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
