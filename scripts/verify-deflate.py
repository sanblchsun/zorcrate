#!/usr/bin/env python3
"""Проверяет сжатие deflate ядром Zorcrate распаковкой через zlib.

Данные сжимаются ядром Zorcrate, затем распаковываются эталонной реализацией и
сравниваются с исходными. Так проверяется, что получается именно поток
deflate, а не похожая на него последовательность битов: собственный
распаковщик мог бы повторять ту же ошибку, что и собственный упаковщик.

Попутно сравнивается степень сжатия: она должна быть сопоставима с zlib,
иначе архиватор проиграет в главном для пользователя показателе.

    scripts/verify-deflate.py build-release/zorcrate_deflate_tool
"""

import os
import random
import subprocess
import sys
import tempfile
import zlib


def datasets(repo_root):
    rng = random.Random(20261005)

    yield "пусто", b""
    yield "один байт", b"A"
    yield "короткая строка", "Привет, Zorcrate!".encode()
    yield "два байта", b"\x00\xFF"

    # Несжимаемое: упаковщик обязан перейти на блоки без сжатия, иначе
    # результат окажется больше исходных данных.
    yield "случайные 200 КБ", bytes(rng.randrange(256) for _ in range(200_000))

    # Предельно сжимаемое: длинные совпадения с дистанцией 1.
    yield "нули 2 МБ", b"\0" * 2_000_000
    yield "повтор байта", b"\xAB" * 500_000
    yield "повтор образца", b"abcabc" * 100_000

    # Текст: обычный случай со своими кодами Хаффмана.
    yield "текст", ("Архиватор сохраняет данные без искажений. " * 20000).encode()

    # Исходный код: самая характерная нагрузка.
    sources = []
    src_dir = os.path.join(repo_root, "src")
    for root, _, files in os.walk(src_dir):
        for name in files:
            with open(os.path.join(root, name), "rb") as handle:
                sources.append(handle.read())
    if sources:
        yield "исходный код", b"".join(sources)

    # Совпадения на границе окна в 32 КБ и чуть дальше неё.
    window = bytes(rng.randrange(256) for _ in range(32768))
    yield "граница окна", window + b"X" + window
    yield "за пределом окна", window + bytes(rng.randrange(256)
                                             for _ in range(200)) + window

    # Данные, где сжимаемые и случайные участки перемежаются: в одном потоке
    # оказываются блоки разных типов.
    mixed = b""
    for i in range(50):
        mixed += b"\0" * 3000
        mixed += bytes(rng.randrange(256) for _ in range(3000))
        mixed += f"участок {i} ".encode() * 80
    yield "перемежающиеся блоки", mixed

    # Больше окна: проверяет его скольжение.
    yield "крупные данные", (b"".join(
        bytes(rng.randrange(256) for _ in range(1000)) + b"\0" * 2000
        for _ in range(500)))

    # Один часто встречающийся символ: проверяет построение кода, когда
    # алфавит почти пуст.
    yield "один символ", b"Z" * 100_000

    # Два символа: минимальный полный набор кодов.
    yield "два символа", bytes(rng.choice((0x41, 0x42)) for _ in range(50_000))


def decompress(packed, wrapper):
    if wrapper == "raw":
        return zlib.decompressobj(-15).decompress(packed)
    if wrapper == "zlib":
        return zlib.decompressobj(15).decompress(packed)
    return zlib.decompressobj(31).decompress(packed)


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2

    tool = sys.argv[1]
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

    checked = 0
    failures = []
    ratios = []

    with tempfile.TemporaryDirectory() as work:
        source_path = os.path.join(work, "source.bin")
        packed_path = os.path.join(work, "packed.bin")

        for name, payload in datasets(repo_root):
            with open(source_path, "wb") as handle:
                handle.write(payload)

            for wrapper in ("raw", "zlib", "gzip"):
                for level in (0, 1, 6, 9):
                    completed = subprocess.run(
                        [tool, wrapper, str(level), source_path, packed_path],
                        capture_output=True, timeout=600)
                    case = f"{name} / {wrapper} / уровень {level}"
                    checked += 1

                    if completed.returncode != 0:
                        failures.append((case, "сжатие не удалось: " +
                                         completed.stderr.decode(
                                             errors="replace").strip()[:200]))
                        continue

                    with open(packed_path, "rb") as handle:
                        packed = handle.read()

                    try:
                        restored = decompress(packed, wrapper)
                    except zlib.error as error:
                        failures.append(
                            (case, f"эталон не смог распаковать: {error}"))
                        continue

                    if restored != payload:
                        position = next(
                            (i for i in range(min(len(restored), len(payload)))
                             if restored[i] != payload[i]),
                            min(len(restored), len(payload)))
                        failures.append(
                            (case, f"данные не совпали: было {len(payload)} "
                                   f"байт, восстановлено {len(restored)}, "
                                   f"первое расхождение в позиции {position}"))
                        continue

                    # Сравнение со степенью сжатия эталона на том же уровне.
                    if level > 0 and wrapper == "raw" and len(payload) > 1000:
                        reference = zlib.compressobj(level, zlib.DEFLATED, -15)
                        reference_packed = (reference.compress(payload) +
                                            reference.flush())
                        ratios.append((name, level, len(packed),
                                       len(reference_packed)))

    print(f"проверено случаев: {checked}")

    if failures:
        print(f"ОШИБОК: {len(failures)}")
        for case, detail in failures[:25]:
            print(f"  {case}")
            print(f"    {detail}")
        return 1

    print("ВСЕ ПОТОКИ ПРАВИЛЬНЫЕ: эталон распаковал их без ошибок")
    print()
    print("Степень сжатия против zlib (меньше — плотнее):")
    print(f"  {'данные':24} {'уровень':>7} {'Zorcrate':>10} {'zlib':>10} {'разница':>9}")
    worst = 0.0
    for name, level, ours, theirs in ratios:
        delta = (ours - theirs) / theirs * 100 if theirs else 0.0
        worst = max(worst, delta)
        print(f"  {name:24} {level:7} {ours:10} {theirs:10} {delta:+8.1f}%")
    print()
    print(f"наибольшее отставание: {worst:+.1f}%")
    return 0


if __name__ == "__main__":
    sys.exit(main())
