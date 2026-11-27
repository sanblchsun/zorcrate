#!/usr/bin/env python3
"""Сверяет распаковку LZMA и LZMA2 с эталонной реализацией.

Свой распаковщик проверять собственным упаковщиком бессмысленно: обе
стороны могут одинаково ошибаться. Поэтому данные сжимает эталон (модуль
lzma, он же liblzma), а распаковывает наш код, и результат сравнивается с
исходником побайтно.

    scripts/verify-lzma.py build-native/zorcrate_lzma_tool
"""

import hashlib
import lzma
import os
import random
import subprocess
import sys
import tempfile


def samples():
    """Наборы данных, по-разному нагружающие распаковщик."""
    random.seed(20261020)
    yield "пусто", b""
    yield "один байт", b"A"
    yield "нули 1 МБ", bytes(1024 * 1024)
    yield "повторы", b"abcdefgh" * 70000
    yield "текст", ("Проверка распаковки LZMA. " * 20000).encode("utf-8")
    yield "случайные 1 МБ", bytes(random.getrandbits(8) for _ in range(1 << 20))

    # Смесь сжимаемого и несжимаемого: на границах между ними проявляются
    # ошибки в подкачке входного буфера.
    mixed = bytearray()
    for i in range(64):
        mixed += bytes(16384) if i % 2 == 0 else bytes(
            random.getrandbits(8) for _ in range(16384))
    yield "смесь", bytes(mixed)

    # Ровно на границе буфера подкачки и рядом с ней.
    for size in (65535, 65536, 65537, 262144):
        yield f"граница {size}", bytes(
            random.getrandbits(8) % 7 for _ in range(size))


def dictionary_sizes():
    # Маленький словарь заставляет распаковщик ходить по кругу буфера.
    return [1 << 16, 1 << 20, 1 << 24]


def run(tool, work, name, data, failures):
    source = os.path.join(work, "source.bin")
    with open(source, "wb") as handle:
        handle.write(data)
    expected = hashlib.sha256(data).hexdigest()

    for dict_size in dictionary_sizes():
        # ---- LZMA, формат «alone»: свойства и размер лежат в заголовке
        packed = os.path.join(work, "packed.lzma")
        blob = bytearray(lzma.compress(
            data, format=lzma.FORMAT_ALONE,
            filters=[{"id": lzma.FILTER_LZMA1, "preset": 6,
                      "dict_size": dict_size}]))
        # Эталон пишет в заголовок «размер неизвестен», потому что сжимает
        # потоком. Нам размер известен — подставляем настоящий.
        blob[5:13] = len(data).to_bytes(8, "little")
        with open(packed, "wb") as handle:
            handle.write(bytes(blob))
        output = os.path.join(work, "out.bin")
        result = subprocess.run([tool, "alone", packed, output],
                                capture_output=True, text=True)
        label = f"{name}, LZMA, словарь {dict_size}"
        if result.returncode != 0:
            failures.append(f"{label}: {result.stderr.strip()}")
            continue
        with open(output, "rb") as handle:
            got = hashlib.sha256(handle.read()).hexdigest()
        if got != expected:
            failures.append(f"{label}: данные не совпали")

        # ---- LZMA2, сырой поток: свойства и размер передаём отдельно
        raw = lzma.compress(data, format=lzma.FORMAT_RAW,
                            filters=[{"id": lzma.FILTER_LZMA2, "preset": 6,
                                      "dict_size": dict_size}])
        packed2 = os.path.join(work, "packed.lzma2")
        with open(packed2, "wb") as handle:
            handle.write(raw)

        # Один байт свойств LZMA2 кодирует размер словаря: чётные значения
        # дают степень двойки, нечётные — полтора от неё.
        props = None
        for candidate in range(41):
            size = 0xFFFFFFFF if candidate == 40 else \
                   (2 | (candidate & 1)) << (candidate // 2 + 11)
            if size >= dict_size:
                props = candidate
                break
        output2 = os.path.join(work, "out2.bin")
        result = subprocess.run(
            [tool, "raw2", f"{props:02x}", str(len(data)), packed2, output2],
            capture_output=True, text=True)
        label = f"{name}, LZMA2, словарь {dict_size}"
        if result.returncode != 0:
            failures.append(f"{label}: {result.stderr.strip()}")
            continue
        with open(output2, "rb") as handle:
            got = hashlib.sha256(handle.read()).hexdigest()
        if got != expected:
            failures.append(f"{label}: данные не совпали")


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
            run(tool, work, name, data, failures)
            checked += len(dictionary_sizes()) * 2
            print(f"  {name:<20} {len(data):>9} байт")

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
