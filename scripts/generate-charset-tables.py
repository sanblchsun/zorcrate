#!/usr/bin/env python3
"""Создаёт таблицы однобайтовых кодировок для src/zorcrate/codec/charset_tables.inc

Таблицы берутся из кодеков Python, а не переписываются вручную: 128
значений на кодировку — слишком много, чтобы не ошибиться, а ошибка
проявится только на архиве с именем, содержащим конкретный символ.

    scripts/generate-charset-tables.py > src/zorcrate/codec/charset_tables.inc
"""

import sys

PAGES = [
    ("cp437", "стандартная кодировка zip для имён без признака UTF-8"),
    ("cp866", "русская DOS: в ней писали имена отечественные архиваторы"),
    ("cp1251", "русская Windows: встречается в архивах, собранных с ошибкой"),
    ("cp850", "западноевропейская DOS"),
    ("cp852", "центральноевропейская DOS"),
]


def main():
    out = [
        "// Таблицы однобайтовых кодировок: старшая половина (0x80..0xFF)",
        "// в кодовые точки Unicode. Нижняя половина совпадает с ASCII.",
        "//",
        "// Файл создан scripts/generate-charset-tables.py — не правьте вручную.",
        "",
    ]

    for codec, comment in PAGES:
        values = []
        for byte in range(0x80, 0x100):
            try:
                values.append(ord(bytes([byte]).decode(codec)))
            except UnicodeDecodeError:
                values.append(0xFFFD)      # в кодировке нет такого символа

        out.append(f"// {comment}")
        out.append(f"constexpr uint16_t k{codec.upper()}High[128] = {{")
        for i in range(0, 128, 8):
            row = ", ".join(f"0x{v:04X}" for v in values[i:i + 8])
            out.append(f"    {row},")
        out.append("};")
        out.append("")

    sys.stdout.write("\n".join(out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
