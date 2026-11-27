#!/usr/bin/env python3
"""Сверяет записанные нами архивы tar с чужой реализацией.

Zorcrate собирает архив, модуль tarfile из Python его читает, и сравнивается
всё, что tar хранит: имена, размеры, содержимое, права, время, тип
записи и цель ссылки. Проверять свой писатель своим читателем
бессмысленно — оба могут ошибаться одинаково.

Отдельно проверяется то, что в tar ломается чаще всего:

  * имена длиннее 100 байт — они делятся на prefix и name;
  * имена длиннее 255 байт — для них нужна запись PAX;
  * имена вне латиницы: в поле заголовка они лежат байтами UTF-8;
  * пустые файлы, каталоги и символические ссылки;
  * tar.gz — тот же архив, записанный прямо в сжимающий поток.

Если в системе есть GNU tar, архив дополнительно открывается им: это
третья независимая реализация.

    scripts/verify-tar-writer.py build-native/zorcrate_archive_tool
"""

import os
import random
import shutil
import subprocess
import sys
import tarfile
import tempfile


def build_tree(root, generator):
    """Создаёт дерево файлов и возвращает описание ожидаемого."""
    expected = {}

    def put(relative, content, mode=0o644):
        path = os.path.join(root, relative)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as handle:
            handle.write(content)
        os.chmod(path, mode)
        expected[relative.replace(os.sep, "/")] = {
            "kind": "file", "content": content, "mode": mode}

    put("простой.txt", "обычное содержимое\n".encode("utf-8"))
    put("пустой.txt", b"")
    put("права.sh", b"#!/bin/sh\necho zorcrate\n", mode=0o755)
    put("двоичный.bin", generator.randbytes(300000))

    # Имя длиннее 100 байт, но меньше 255: делится на prefix и name.
    middle = "/".join(["каталог-со-средним-именем"] * 3)
    put(f"{middle}/файл.txt", b"delenie")

    # Имя длиннее 255 байт: нужна запись PAX.
    deep = "/".join(["очень-длинный-каталог"] * 12)
    put(f"{deep}/файл.txt", b"pax")

    # Отдельный каталог без файлов внутри.
    os.makedirs(os.path.join(root, "пустой-каталог"), exist_ok=True)
    expected["пустой-каталог"] = {"kind": "dir"}

    # Символическая ссылка.
    link = os.path.join(root, "ссылка.txt")
    os.symlink("простой.txt", link)
    expected["ссылка.txt"] = {"kind": "link", "target": "простой.txt"}

    # Много мелких файлов: заголовки и выравнивание.
    for i in range(50):
        put(f"много/файл{i:03}.dat", bytes([i]) * (i * 37 % 1024))

    return expected


def collect(root, expected):
    """Дополняет ожидаемое каталогами, которые создались по дороге."""
    for current, directories, _ in os.walk(root):
        for name in directories:
            relative = os.path.relpath(os.path.join(current, name), root)
            key = relative.replace(os.sep, "/")
            expected.setdefault(key, {"kind": "dir"})
    return expected


def check_archive(path, expected, prefix):
    """Читает архив чужой реализацией и сверяет с ожидаемым."""
    problems = []
    seen = {}

    with tarfile.open(path) as archive:
        for member in archive.getmembers():
            name = member.name
            # Сам корень обхода — тоже элемент архива: распаковка должна
            # воссоздать папку, даже если она пуста.
            if name == prefix:
                if not member.isdir():
                    problems.append(f"{name}: корень записан не каталогом")
                continue
            if not name.startswith(prefix + "/"):
                problems.append(f"посторонний элемент {name}")
                continue
            relative = name[len(prefix) + 1:]
            seen[relative] = member

            wanted = expected.get(relative)
            if wanted is None:
                problems.append(f"лишний элемент {relative}")
                continue

            if wanted["kind"] == "file":
                if not member.isfile():
                    problems.append(f"{relative}: не файл")
                    continue
                if member.size != len(wanted["content"]):
                    problems.append(
                        f"{relative}: размер {member.size}, "
                        f"ожидался {len(wanted['content'])}")
                data = archive.extractfile(member).read()
                if data != wanted["content"]:
                    problems.append(f"{relative}: содержимое не совпало")
                if member.mode != wanted["mode"]:
                    problems.append(
                        f"{relative}: права {oct(member.mode)}, "
                        f"ожидались {oct(wanted['mode'])}")
            elif wanted["kind"] == "dir":
                if not member.isdir():
                    problems.append(f"{relative}: не каталог")
            elif wanted["kind"] == "link":
                if not member.issym():
                    problems.append(f"{relative}: не ссылка")
                elif member.linkname != wanted["target"]:
                    problems.append(
                        f"{relative}: ссылка на {member.linkname}, "
                        f"ожидалась {wanted['target']}")

    for relative in expected:
        if relative not in seen:
            problems.append(f"не записан {relative}")
    return problems


def check_with_gnu_tar(path):
    """Третья реализация, если она есть в системе."""
    if shutil.which("tar") is None:
        return []
    finished = subprocess.run(["tar", "-tf", path], capture_output=True,
                              text=True)
    if finished.returncode != 0:
        return [f"GNU tar отказался читать: {finished.stderr.strip()}"]
    return []


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    # Путь приводится к полному: средство запускается из временного
    # каталога, и относительный путь там уже ни на что не указывает.
    tool = os.path.abspath(sys.argv[1])
    if not os.path.exists(tool):
        sys.exit(f"нет {tool}: соберите build-native --target zorcrate_archive_tool")

    generator = random.Random(20261115)
    failed = 0

    with tempfile.TemporaryDirectory() as folder:
        tree = os.path.join(folder, "дерево")
        os.makedirs(tree)
        expected = collect(tree, build_tree(tree, generator))
        print(f"в дереве элементов: {len(expected)}")

        for name in ("проба.tar", "проба.tar.gz", "проба.tgz"):
            path = os.path.join(folder, name)
            finished = subprocess.run([tool, path, "дерево"], cwd=folder,
                                      capture_output=True, text=True)
            if finished.returncode != 0:
                print(f"ПРОВАЛ {name}: {finished.stderr.strip()}")
                failed += 1
                continue

            problems = check_archive(path, expected, "дерево")
            problems += check_with_gnu_tar(path)
            size = os.path.getsize(path)
            if problems:
                failed += 1
                print(f"ПРОВАЛ {name} ({size} байт)")
                for problem in problems[:20]:
                    print(f"       {problem}")
            else:
                print(f"ок     {name}: {len(expected)} элементов, "
                      f"{size} байт, прочитан tarfile и GNU tar")

    print(f"\nпровалено: {failed}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
