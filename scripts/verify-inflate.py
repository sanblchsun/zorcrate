#!/usr/bin/env python3
"""Сверяет распаковку deflate ядром Zorcrate с эталонной реализацией zlib.

Данные сжимаются zlib во всех режимах и на всех уровнях, затем
распаковываются ядром Zorcrate, и результат сравнивается с исходным побайтово.
Набор данных подобран так, чтобы задействовать все ветви формата:
несжимаемые блоки, фиксированные и динамические коды Хаффмана, ссылки
назад на всю длину окна, повторения с малой дистанцией.

    scripts/verify-inflate.py build-native/zorcrate_inflate_tool
"""

import os
import random
import subprocess
import sys
import tempfile
import zlib


def samples():
    """Наборы данных, каждый задействует свою особенность формата."""
    rng = random.Random(20261005)

    yield "пусто", b""
    yield "один байт", b"A"
    yield "короткий текст", "Привет, мир!".encode()

    # Несжимаемые данные: архиватор обязан перейти на блоки без сжатия.
    yield "случайные 100 КБ", bytes(rng.randrange(256) for _ in range(100_000))

    # Предельно сжимаемые: длинные совпадения, дистанция 1.
    yield "нули 1 МБ", b"\0" * 1_000_000
    yield "повтор байта", b"\xAB" * 300_000

    # Короткий повторяющийся образец: ссылки с малой дистанцией, когда
    # области источника и приёмника пересекаются.
    yield "повтор образца", b"abcabc" * 50_000

    # Текст: обычный случай с динамическими кодами Хаффмана.
    text = ("Архиватор должен сохранять данные без искажений. " * 5000).encode()
    yield "текст с повторами", text

    # Данные с совпадениями ровно на границе окна в 32 КБ.
    window = bytes(rng.randrange(256) for _ in range(32768))
    yield "граница окна", window + b"X" + window

    # Совпадение максимальной длины 258 байт.
    yield "совпадение 258", b"Z" * 258 + "конец".encode()

    # Длинное совпадение сразу за пределом окна: ссылка невозможна,
    # архиватор обязан закодировать заново.
    yield "за пределом окна", window + bytes(rng.randrange(256)
                                             for _ in range(100)) + window

    # Перемежающиеся сжимаемые и случайные участки: несколько блоков разных
    # типов в одном потоке.
    mixed = b""
    for i in range(40):
        mixed += b"\0" * 2000
        mixed += bytes(rng.randrange(256) for _ in range(2000))
        mixed += f"участок номер {i} ".encode() * 50
    yield "перемежающиеся блоки", mixed

    # Крупные данные: несколько сдвигов окна вывода.
    big = bytes(rng.randrange(256) for _ in range(300_000))
    yield "крупные случайные", big * 3


def compress(data, wrapper, level, strategy):
    if wrapper == "raw":
        compressor = zlib.compressobj(level, zlib.DEFLATED, -15,
                                      strategy=strategy)
    elif wrapper == "zlib":
        compressor = zlib.compressobj(level, zlib.DEFLATED, 15,
                                      strategy=strategy)
    else:
        compressor = zlib.compressobj(level, zlib.DEFLATED, 31,
                                      strategy=strategy)
    return compressor.compress(data) + compressor.flush()


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2

    tool = sys.argv[1]
    strategies = [
        ("обычная", zlib.Z_DEFAULT_STRATEGY),
        ("фильтр", zlib.Z_FILTERED),
        ("только Хаффман", zlib.Z_HUFFMAN_ONLY),
        ("RLE", zlib.Z_RLE),
        ("фиксированные коды", zlib.Z_FIXED),
    ]

    checked = 0
    failures = []

    with tempfile.TemporaryDirectory() as work:
        packed_path = os.path.join(work, "packed.bin")
        unpacked_path = os.path.join(work, "unpacked.bin")

        for name, data in samples():
            for wrapper in ("raw", "zlib", "gzip"):
                for level in (0, 1, 6, 9):
                    for strategy_name, strategy in strategies:
                        packed = compress(data, wrapper, level, strategy)
                        with open(packed_path, "wb") as handle:
                            handle.write(packed)

                        completed = subprocess.run(
                            [tool, wrapper, packed_path, unpacked_path],
                            capture_output=True, timeout=300)

                        case = (f"{name} / {wrapper} / уровень {level} / "
                                f"{strategy_name}")
                        checked += 1

                        if completed.returncode != 0:
                            failures.append(
                                (case, "распаковка не удалась: " +
                                 completed.stderr.decode(errors="replace")
                                 .strip()[:200]))
                            continue

                        with open(unpacked_path, "rb") as handle:
                            result = handle.read()

                        if result != data:
                            # Указываем первое расхождение: по нему понятно,
                            # на каком участке формата ошибка.
                            position = next(
                                (i for i in range(min(len(result), len(data)))
                                 if result[i] != data[i]),
                                min(len(result), len(data)))
                            failures.append(
                                (case,
                                 f"данные не совпали: ожидалось {len(data)} "
                                 f"байт, получено {len(result)}, первое "
                                 f"расхождение в позиции {position}"))

    print(f"проверено случаев: {checked}")
    if failures:
        print(f"РАСХОЖДЕНИЙ: {len(failures)}")
        for case, detail in failures[:25]:
            print(f"  {case}")
            print(f"    {detail}")
        return 1

    print("ВСЕ СЛУЧАИ СОВПАЛИ С ЭТАЛОНОМ")
    return 0


if __name__ == "__main__":
    sys.exit(main())
