#!/usr/bin/env python3
"""Проверяет устойчивость разбора к повреждённым архивам.

Архив — это данные из недоверенного источника, и разбор обязан на любом
мусоре либо сообщить об ошибке, либо прочитать что получится, но никогда
не падать и не выходить за границы памяти.

Запускать на сборке с санитайзерами, иначе порча памяти останется
незамеченной:

    cmake -B build-asan -DCMAKE_BUILD_TYPE=Debug -DZORCRATE_SANITIZERS=ON
    cmake --build build-asan -j
    scripts/fuzz-archive.py build-asan/zorcrate_probe образец.tar --trials 2000
"""

import argparse
import os
import random
import subprocess
import sys
import tempfile

BLOCK = 512


def mutate(data, rng):
    """Одно случайное повреждение. Виды выбраны по тому, как ломаются
    архивы в жизни: битые байты, обрыв передачи, порча числовых полей."""
    data = bytearray(data)
    kind = rng.randrange(4)

    if kind == 0:                                   # отдельные байты
        for _ in range(rng.randint(1, 30)):
            if data:
                data[rng.randrange(len(data))] = rng.randrange(256)
    elif kind == 1:                                 # обрыв
        if len(data) > 1:
            data = data[:rng.randrange(1, len(data))]
    elif kind == 2:                                 # поле размера в заголовке
        if len(data) > BLOCK:
            offset = rng.randrange(0, len(data) - BLOCK, BLOCK) + 124
            if offset + 12 <= len(data):
                digits = bytes(rng.randrange(0x30, 0x38) for _ in range(11))
                data[offset:offset + 12] = digits + b"\0"
    else:                                           # вставка мусора
        position = rng.randrange(len(data) + 1)
        junk = bytes(rng.randrange(256) for _ in range(rng.randint(1, BLOCK)))
        data[position:position] = junk

    return bytes(data), kind


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("probe", help="путь к zorcrate_probe")
    parser.add_argument("sample", help="исходный корректный архив")
    parser.add_argument("--trials", type=int, default=500)
    parser.add_argument("--seed", type=int, default=0)
    parser.add_argument("--keep-crashes", default=".",
                        help="куда сохранять образцы, вызвавшие падение")
    parser.add_argument("--password", default=None,
                        help="пароль, если образец зашифрован: без него "
                             "разбор остановится до самого интересного")
    parser.add_argument("--codec", nargs="?", const="", default=None,
                        help="образец — не архив, а поток кодека, и вместо "
                             "zorcrate_probe передан zorcrate_bzip2_tool или подобное "
                             "средство: вызывается как «средство [режим] "
                             "вход выход». Значением задаётся аргумент "
                             "перед входом, если средство его требует: "
                             "inflate_tool ждёт там оболочку потока")
    arguments = parser.parse_args()

    with open(arguments.sample, "rb") as handle:
        original = handle.read()

    rng = random.Random(arguments.seed)
    parsed = reported = crashed = 0

    with tempfile.TemporaryDirectory() as work_dir:
        case_path = os.path.join(work_dir, "case.tar")

        for trial in range(arguments.trials):
            data, kind = mutate(original, rng)
            with open(case_path, "wb") as handle:
                handle.write(data)

            codec = arguments.codec is not None
            commands = ("decode",) if codec else ("list", "crc")
            for command in commands:
                if codec:
                    call = [arguments.probe]
                    if arguments.codec:
                        call.append(arguments.codec)
                    call += [case_path, os.path.join(work_dir, "out.bin")]
                else:
                    call = [arguments.probe, command, case_path]
                    if arguments.password:
                        call += ["--password", arguments.password]
                completed = subprocess.run(call, capture_output=True,
                                           stdin=subprocess.DEVNULL,
                                           timeout=120)

                if completed.returncode == 0:
                    parsed += 1
                elif completed.returncode == 1:
                    reported += 1        # ошибка сообщена как положено
                else:
                    crashed += 1
                    name = os.path.join(arguments.keep_crashes,
                                        f"crash-{trial}-{command}.bin")
                    with open(name, "wb") as handle:
                        handle.write(data)
                    print(f"ПАДЕНИЕ: код={completed.returncode} "
                          f"повреждение={kind} образец сохранён в {name}")
                    print(completed.stderr.decode(errors="replace")[:2000])

    print()
    print(f"попыток:            {arguments.trials} x "
          f"{1 if arguments.codec is not None else 2} команды")
    print(f"разобрано:          {parsed}")
    print(f"ошибка сообщена:    {reported}")
    print(f"ПАДЕНИЙ:            {crashed}")
    return 1 if crashed else 0


if __name__ == "__main__":
    sys.exit(main())
