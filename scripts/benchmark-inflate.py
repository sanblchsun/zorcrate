#!/usr/bin/env python3
"""Сравнивает скорость распаковки deflate с эталонной реализацией zlib.

Замер идёт внутри процесса, данные читаются из памяти и выбрасываются,
поэтому запуск программы и запись на диск в измерение не попадают.

ВАЖНО: собирать с оптимизациями, иначе цифры бессмысленны.

    cmake -B build-release -DCMAKE_BUILD_TYPE=Release
    cmake --build build-release -j
    scripts/benchmark-inflate.py build-release/zorcrate_inflate_tool
"""

import os
import random
import subprocess
import sys
import tempfile
import time
import zlib


def datasets(repo_root):
    """Наборы, покрывающие разные режимы работы формата."""
    rng = random.Random(7)

    # Исходный код: самая характерная нагрузка для архиватора.
    sources = []
    src_dir = os.path.join(repo_root, "src")
    if os.path.isdir(src_dir):
        for root, _, files in os.walk(src_dir):
            for name in files:
                with open(os.path.join(root, name), "rb") as handle:
                    sources.append(handle.read())
    if sources:
        yield "исходный код", b"".join(sources) * 12

    yield "текст", ("Архиватор сохраняет данные без искажений. "
                    "Это главное требование. ").encode() * 30000

    # Уже сжатые файлы: jpeg, видео, архив в архиве. Кодируются блоками
    # без сжатия, и этот путь в распаковщике отдельный.
    yield "несжимаемое", bytes(rng.randrange(256) for _ in range(4_000_000))

    # Образы диска и разреженные файлы.
    yield "нули", b"\0" * 8_000_000

    chunk = bytes(rng.randrange(256) for _ in range(4096))
    yield "двоичное", b"".join(chunk[:rng.randrange(1000, 4096)]
                               for _ in range(2000))


def measure_zlib(packed, size, rounds=7):
    best = float("inf")
    for _ in range(rounds):
        start = time.perf_counter()
        zlib.decompressobj(-15).decompress(packed)
        best = min(best, time.perf_counter() - start)
    return size / 1024 / 1024 / best


def measure_ours(tool, path, rounds=7):
    completed = subprocess.run([tool, "raw", path, "--bench", str(rounds)],
                               capture_output=True, text=True)
    if completed.returncode != 0:
        raise RuntimeError(completed.stderr.strip())
    # Строка вида "raw: 4.9 мс, 1393 МБ/с (6.8 МБ за проход)"
    return float(completed.stdout.split(",")[1].split("МБ/с")[0].strip())


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2

    tool = sys.argv[1]
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

    print(f"zlib в системе: {zlib.ZLIB_RUNTIME_VERSION}")
    print()
    header = (f"{'данные':16} {'размер':>9} {'сжатие':>8} "
              f"{'Zorcrate':>11} {'zlib':>11} {'итог':>10}")
    print(header)
    print("-" * len(header))

    with tempfile.TemporaryDirectory() as work:
        path = os.path.join(work, "case.deflate")

        for name, payload in datasets(repo_root):
            compressor = zlib.compressobj(6, zlib.DEFLATED, -15)
            packed = compressor.compress(payload) + compressor.flush()
            with open(path, "wb") as handle:
                handle.write(packed)

            ours = measure_ours(tool, path)
            theirs = measure_zlib(packed, len(payload))
            verdict = ("быстрее" if theirs < ours
                       else f"медленнее {theirs / ours:.1f}x")

            print(f"{name:16} {len(payload) / 1024 / 1024:7.1f} МБ "
                  f"{len(payload) / len(packed):7.1f}x "
                  f"{ours:8.0f} МБ/с {theirs:8.0f} МБ/с {verdict:>10}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
