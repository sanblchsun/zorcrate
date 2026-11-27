#!/usr/bin/env python3
"""package.py — собирает поставку Zorcrate: переносимый архив и установщик.

    scripts/package.py                     все три архитектуры
    scripts/package.py --arch x86_64       одну
    scripts/package.py --out ~/выпуск      куда положить готовое

Порядок работы такой, и он не случаен. Сначала собираются программы.
Потом из них делается архив — своим же zip_writer, через
build-native/zorcrate_archive_tool. Потом этот архив проверяется чужой
реализацией: модулем zipfile из Python, который читает его независимо и
сверяет содержимое каждого файла с тем, что лежит на диске. И только
после этого архив встраивается в установщик.

Проверка эталоном здесь не формальность. Переносимый архив — первое, что
получает человек, и если наш zip_writer однажды напишет архив, который
не читает никто, кроме нас, узнать об этом нужно до выпуска, а не от
пользователей. Тот же архив внутри установщика читается уже нашим
zip_reader, так что в выпуске участвуют и запись, и чтение.

Отдельно проверяется, что программы ни от чего не зависят: однажды
библиотека расширения оболочки собралась со ссылкой на libc++.dll, и
Проводник молча отказывался её загружать.

Сборка повторяема: один и тот же код даёт побайтово те же файлы. Для
этого время сборки не пишется в заголовок программы (ключ сборщика, см.
cmake/windows-*.cmake), а время файлов в архивах задаётся постоянным —
датой последнего коммита или переменной SOURCE_DATE_EPOCH. Иначе сумму
в SHA256SUMS.txt нельзя проверить пересборкой, а это единственный
способ показать, что в выпуске лежит именно этот исходный код.
"""

import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

ARCHITECTURES = {
    "x86_64": "cmake/windows-x86_64.cmake",
    "i686": "cmake/windows-i686.cmake",
    "arm64": "cmake/windows-arm64.cmake",
}

# Что попадает в поставку. Средства разработки и эталонный стенд на
# 7z.dll — не попадают: они нужны при разработке, а не пользователю.
PROGRAMS = ["zorcrate.exe", "zorcrate-gui.exe", "zorcrate-shell.dll", "zorcrate-uninstall.exe"]
DOCUMENTS = ["README.md", "LICENSE", "NOTICE"]
DOCUMENT_DIRECTORIES = ["licenses"]

# Эти библиотеки в зависимостях означают, что сборка не статическая и на
# чужой машине программа не запустится.
FORBIDDEN_IMPORTS = ("libc++", "libunwind", "libwinpthread", "libgcc",
                     "libstdc++")


def run(command, cwd=None):
    print("$", " ".join(str(part) for part in command))
    subprocess.run(command, cwd=cwd or ROOT, check=True)


def project_version():
    text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    found = re.search(r"VERSION\s+(\d+\.\d+\.\d+)", text)
    if not found:
        sys.exit("в CMakeLists.txt не найден номер версии")
    return found.group(1)


def jobs():
    return str(os.cpu_count() or 2)


def source_date():
    """Время, которым помечаются файлы в поставке.

    Берётся дата последнего коммита: для одного и того же кода она одна
    и та же, а значит, и архивы получаются одинаковыми. Переменная
    SOURCE_DATE_EPOCH, если задана, важнее — так заведено у всех, кто
    делает повторяемые сборки.
    """
    given = os.environ.get("SOURCE_DATE_EPOCH")
    if given:
        return int(given)
    finished = subprocess.run(["git", "log", "-1", "--format=%ct"], cwd=ROOT,
                              capture_output=True, text=True)
    if finished.returncode == 0 and finished.stdout.strip():
        return int(finished.stdout.strip())
    return 1700000000


def set_times(root, moment):
    """Одно время на всё дерево: иначе архивы разойдутся на времени."""
    paths = []
    for current, directories, files in os.walk(root):
        paths.extend(os.path.join(current, name) for name in files)
        paths.extend(os.path.join(current, name) for name in directories)
    # Каталоги — после файлов: запись файла меняет время каталога.
    for path in sorted(paths, key=len, reverse=True):
        os.utime(path, (moment, moment))
    os.utime(root, (moment, moment))


def build_programs(arch, build_dir):
    # --fresh: настройки сборщика задаются файлом набора инструментов
    # только при первой настройке каталога, и старый каталог сохранил бы
    # прежние ключи — в том числе тот, что убирает время из заголовка.
    run(["cmake", "--fresh", "-B", str(build_dir),
         f"-DCMAKE_TOOLCHAIN_FILE={ARCHITECTURES[arch]}",
         "-DCMAKE_BUILD_TYPE=Release",
         "-DZORCRATE_BUILD_TESTS=OFF",
         "-DZORCRATE_BUILD_TOOLS=OFF",
         "-DZORCRATE_REFERENCE_ENGINE=OFF"])
    run(["cmake", "--build", str(build_dir), "-j", jobs(), "--target",
         "zorcrate_cli", "zorcrate_gui", "zorcrate_shell", "zorcrate_uninstall"])


def check_imports(path):
    """Чужих библиотек в зависимостях быть не должно."""
    tool = ROOT / "toolchain" / "bin" / "llvm-readobj"
    if not tool.exists():
        print(f"  ! нет {tool}, зависимости не проверены")
        return
    output = subprocess.run([str(tool), "--coff-imports", str(path)],
                            capture_output=True, text=True, check=True).stdout
    imports = sorted({line.split("Name:")[1].strip()
                      for line in output.splitlines() if "Name:" in line})
    for name in imports:
        if name.lower().startswith(FORBIDDEN_IMPORTS):
            sys.exit(f"{path.name} зависит от {name}: сборка не статическая")
    print(f"  {path.name}: {', '.join(imports)}")


def stage(build_dir, staging):
    if staging.exists():
        shutil.rmtree(staging)
    staging.mkdir(parents=True)

    for name in PROGRAMS:
        source = build_dir / name
        if not source.exists():
            sys.exit(f"не собрано: {source}")
        shutil.copy2(source, staging / name)
        check_imports(staging / name)

    for name in DOCUMENTS:
        shutil.copy2(ROOT / name, staging / name)
    for name in DOCUMENT_DIRECTORIES:
        shutil.copytree(ROOT / name, staging / name)

    set_times(staging, source_date())


def archive_tool():
    tool = ROOT / "build-native" / "zorcrate_archive_tool"
    if not tool.exists():
        # Нативная сборка — та, в которой ядро проверяется тестами и
        # санитайзерами; архив поставки собирается ею же.
        run(["cmake", "-B", "build-native", "-DCMAKE_BUILD_TYPE=Release"])
        run(["cmake", "--build", "build-native", "-j", jobs(), "--target",
             "zorcrate_archive_tool"])
    return tool


def make_zip(output, inputs, cwd):
    """Собирает архив своим zip_writer."""
    if output.exists():
        output.unlink()
    command = [str(archive_tool()), str(output), "--level", "9"] + inputs
    run(command, cwd=cwd)
    return output


def verify_zip(archive, root, prefix=""):
    """Читает наш архив чужой реализацией и сверяет с тем, что на диске.

    Совпадение списка файлов ничего не доказывает — сверяется содержимое
    каждого, байт в байт, и контрольные суммы всего архива.
    """
    expected = {}
    for path in sorted(root.rglob("*")):
        if path.is_file():
            name = path.relative_to(root).as_posix()
            expected[prefix + name] = path.read_bytes()

    with zipfile.ZipFile(archive) as opened:
        broken = opened.testzip()
        if broken is not None:
            sys.exit(f"{archive.name}: не сошлась контрольная сумма у {broken}")

        found = {item.filename for item in opened.infolist()
                 if not item.is_dir()}
        missing = set(expected) - found
        extra = found - set(expected)
        if missing or extra:
            sys.exit(f"{archive.name}: состав не тот"
                     f"{chr(10)}не хватает: {sorted(missing)}"
                     f"{chr(10)}лишнее: {sorted(extra)}")

        for name, content in expected.items():
            if opened.read(name) != content:
                sys.exit(f"{archive.name}: содержимое {name} не совпало")

    size = archive.stat().st_size
    total = sum(len(content) for content in expected.values())
    print(f"  {archive.name}: {len(expected)} файлов, "
          f"{total / 1048576:.1f} МБ → {size / 1048576:.1f} МБ, "
          f"проверено модулем zipfile")


def build_setup(build_dir, payload, destination):
    # Здесь --fresh не нужен: каталог только что настроен заново, а
    # добавление груза меняет лишь одну переменную.
    run(["cmake", "-B", str(build_dir), f"-DZORCRATE_SETUP_PAYLOAD={payload}"])
    run(["cmake", "--build", str(build_dir), "-j", jobs(), "--target",
         "zorcrate_setup"])

    built = build_dir / "zorcrate-setup.exe"
    if built.stat().st_size <= payload.stat().st_size:
        sys.exit("установщик меньше груза: похоже, груз в него не попал")
    shutil.copy2(built, destination)
    check_imports(destination)
    return destination


def checksums(destination):
    """Суммы по всему, что лежит в каталоге поставки.

    Не только по собранному сейчас: иначе запуск для одной архитектуры
    затирал бы суммы остальных, и в выпуск попал бы список, в котором
    половины файлов нет.
    """
    lines = []
    files = [path for path in destination.parent.iterdir()
             if path.is_file() and path.name.startswith("zorcrate-")]
    for path in sorted(files):
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        lines.append(f"{digest}  {path.name}")
    destination.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"\nКонтрольные суммы: {destination}")
    for line in lines:
        print(" ", line)


def main():
    parser = argparse.ArgumentParser(description="Поставка Zorcrate")
    parser.add_argument("--arch", nargs="+", default=list(ARCHITECTURES),
                        choices=list(ARCHITECTURES))
    parser.add_argument("--out", default=str(ROOT / "dist"))
    arguments = parser.parse_args()

    version = project_version()
    out = Path(arguments.out).expanduser().resolve()
    out.mkdir(parents=True, exist_ok=True)

    for arch in arguments.arch:
        print(f"\n=== {arch} ===")
        build_dir = ROOT / f"build-pack-{arch}"
        build_programs(arch, build_dir)

        name = f"zorcrate-{version}-{arch}"
        staging_root = build_dir / "stage"
        staging = staging_root / name
        stage(build_dir, staging)

        # Переносимый архив: с папкой внутри, чтобы распаковка не
        # рассыпала файлы по каталогу загрузок.
        portable = make_zip(out / f"{name}.zip", [name], cwd=staging_root)
        verify_zip(portable, staging, prefix=f"{name}/")

        # Груз установщика: без папки — он распаковывается сразу в
        # выбранный каталог.
        payload = make_zip(build_dir / "payload.zip", ["."], cwd=staging)
        verify_zip(payload, staging)

        build_setup(build_dir, payload, out / f"{name}-setup.exe")

    checksums(out / "SHA256SUMS.txt")


if __name__ == "__main__":
    main()
