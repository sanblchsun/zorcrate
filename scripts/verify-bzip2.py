#!/usr/bin/env python3
"""Сверяет распаковку bzip2 с эталонной реализацией.

Сжимает эталон (модуль bz2, он же libbz2), распаковывает наш код, результат
сравнивается с исходником побайтно. Проверять свой распаковщик своим
упаковщиком бессмысленно: обе стороны могут ошибаться одинаково.

Отдельно проверяются две вещи, которые легко сломать незаметно.

  * Размер блока от 100 КБ до 900 КБ: от него зависит, сколько блоков в
    потоке и переносится ли состояние распаковки серий через их границу.
  * Размер порции, которой у распаковщика забирают данные. Поток
    вытягивающий, и его внутренние границы не должны зависеть от того,
    по сколько байт их читают.

    scripts/verify-bzip2.py build-native/zorcrate_bzip2_tool
"""

import bz2
import hashlib
import os
import random
import subprocess
import sys
import tempfile


def samples():
    """Наборы данных, по-разному нагружающие распаковщик."""
    random.seed(20261021)

    yield "пусто", b""
    yield "один байт", b"A"
    yield "один байт повторён", b"Z" * 100000
    yield "нули 1 МБ", bytes(1024 * 1024)
    yield "текст", ("Проверка распаковки bzip2. " * 40000).encode("utf-8")
    yield "повторы", b"abcdefgh" * 150000
    yield "случайные 1 МБ", bytes(random.getrandbits(8) for _ in range(1 << 20))

    # Серии байт вокруг границ упаковщика серий: четыре одинаковых байта
    # означают, что следующий байт — счётчик остальных, а счётчик не больше
    # 251, поэтому длинные серии разбиваются на несколько частей.
    runs = bytearray()
    for length in list(range(1, 12)) + [250, 251, 252, 253, 255, 256, 259,
                                        502, 503, 600, 1000]:
        runs += bytes([length % 256]) * length
        runs += b"-"
    yield "серии на границах", bytes(runs)

    # Только два разных байта: набор символов блока вырождается почти в
    # ничто, и деревья Хаффмана получаются предельно мелкими.
    yield "два байта", bytes(
        (0 if random.getrandbits(1) else 255) for _ in range(300000))

    # Смесь сжимаемого и несжимаемого: ошибки в подкачке входа проявляются
    # на стыках.
    mixed = bytearray()
    for i in range(80):
        mixed += bytes(16384) if i % 2 == 0 else bytes(
            random.getrandbits(8) for _ in range(16384))
    yield "смесь", bytes(mixed)

    # Больше самого крупного блока: поток заведомо из нескольких блоков.
    yield "три блока по 900 КБ", bytes(
        random.getrandbits(8) % 11 for _ in range(2_800_000))

    # Рядом с границами внутренних буферов.
    for size in (65535, 65536, 65537, 99999, 100000, 100001, 262144):
        yield f"граница {size}", bytes(
            random.getrandbits(8) % 7 for _ in range(size))


def chunk_sizes():
    # Единица — самый неудобный случай: каждое состояние распаковщика
    # проверяется на возможность прерваться в любой момент.
    return [1, 7, 4096, 256 * 1024]


def decode(tool, packed, output, chunk):
    return subprocess.run([tool, packed, output, str(chunk)],
                          capture_output=True, text=True, timeout=600)


def check(tool, work, label, data, blob, failures, chunks):
    packed = os.path.join(work, "packed.bz2")
    with open(packed, "wb") as handle:
        handle.write(blob)
    expected = hashlib.sha256(data).hexdigest()

    for chunk in chunks:
        output = os.path.join(work, "out.bin")
        result = decode(tool, packed, output, chunk)
        name = f"{label}, порция {chunk}"
        if result.returncode != 0:
            failures.append(f"{name}: {result.stderr.strip()}")
            continue
        with open(output, "rb") as handle:
            got = hashlib.sha256(handle.read()).hexdigest()
        if got != expected:
            failures.append(f"{name}: данные не совпали")


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    tool = sys.argv[1]
    if not os.path.exists(tool):
        print(f"нет такого средства: {tool}")
        return 2

    failures = []
    checked = 0

    with tempfile.TemporaryDirectory() as work:
        for name, data in samples():
            # Уровень задаёт размер блока: 1 — 100 КБ, 9 — 900 КБ.
            for level in (1, 5, 9):
                # Мелкие порции на многомегабайтных наборах дают часы
                # работы без новых ветвей кода, поэтому там только крупные.
                chunks = chunk_sizes() if len(data) <= 300000 else [4096,
                                                                    256 * 1024]
                check(tool, work, f"{name}, уровень {level}", data,
                      bz2.compress(data, level), failures, chunks)
                checked += len(chunks)
            print(f"  {name:<22} {len(data):>9} байт")

        # Несколько потоков подряд: так пишут распараллеленные сжиматели
        # (pbzip2 и 7-Zip в несколько потоков). Распаковщик обязан читать
        # их как одно целое, а не останавливаться на первом.
        print()
        parts = [b"", b"A", bytes(70000), ("часть " * 5000).encode("utf-8"),
                 bytes(random.Random(7).getrandbits(8) for _ in range(50000))]
        glued = b"".join(parts)
        blob = b"".join(bz2.compress(part, 1) for part in parts)
        check(tool, work, "пять склеенных потоков", glued, blob, failures,
              chunk_sizes())
        checked += len(chunk_sizes())
        print(f"  {'пять склеенных потоков':<22} {len(glued):>9} байт")

        # Сжатие порциями: упаковщик сам решает, где кончить блок, и
        # границы получаются другими, чем при сжатии целиком.
        compressor = bz2.BZ2Compressor(4)
        pieces = []
        source = bytearray()
        for i in range(40):
            piece = bytes([i]) * (i * 1000 + 1)
            source += piece
            pieces.append(compressor.compress(piece))
        pieces.append(compressor.flush())
        check(tool, work, "сжатие порциями", bytes(source), b"".join(pieces),
              failures, [4096, 256 * 1024])
        checked += 2
        print(f"  {'сжатие порциями':<22} {len(source):>9} байт")

    print()
    print(f"проверено случаев: {checked}")
    if failures:
        print(f"НЕ СОВПАЛО: {len(failures)}")
        for line in failures[:20]:
            print("  " + line)
        return 1
    print("ВСЕ СЛУЧАИ СОВПАЛИ С ЭТАЛОНОМ")
    return 0


if __name__ == "__main__":
    sys.exit(main())
