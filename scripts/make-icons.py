#!/usr/bin/env python3
"""Рисует значок программы и складывает его в src/gui/zor.ico.

Значок держать в репозитории двоичным файлом неудобно: поправить его
нельзя, а понять, из чего он состоит, — тем более. Поэтому исходник
значка — этот сценарий, а .ico пересоздаётся им.

Начертание выбрано из расчёта на 16 точек: при таком размере значок
виден в списке файлов чаще всего, и мелкие детали там превращаются в
грязь. Поэтому ничего, кроме скруглённого квадрата и буквы Z, в нём нет —
а два горизонтальных штриха буквы заодно читаются как сложенные слои.

    scripts/make-icons.py
"""

import os
import sys

from PIL import Image, ImageDraw

# Размеры, которые спрашивает Windows: 16 — список и заголовок окна,
# 32 — крупные значки, 48 — плитка, 256 — область просмотра. Остальные
# нужны при масштабе интерфейса 125% и 150%.
SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]

BACKGROUND_TOP = (62, 78, 180)
BACKGROUND_BOTTOM = (32, 42, 110)
LETTER = (255, 255, 255)

# Во сколько раз рисуем крупнее перед уменьшением: сглаживание краёв.
SUPERSAMPLE = 8


def draw_icon(size):
    big = size * SUPERSAMPLE
    image = Image.new("RGBA", (big, big), (0, 0, 0, 0))

    # Подложка с лёгким переходом цвета: на крупных размерах даёт объём,
    # на мелких незаметна и ничему не мешает.
    gradient = Image.new("RGBA", (1, big))
    for y in range(big):
        part = y / max(big - 1, 1)
        gradient.putpixel((0, y), tuple(
            round(a + (b - a) * part)
            for a, b in zip(BACKGROUND_TOP, BACKGROUND_BOTTOM)) + (255,))
    gradient = gradient.resize((big, big))

    mask = Image.new("L", (big, big), 0)
    radius = round(big * 0.21)
    ImageDraw.Draw(mask).rounded_rectangle(
        (0, 0, big - 1, big - 1), radius=radius, fill=255)
    image.paste(gradient, (0, 0), mask)

    # Буква Z одним многоугольником: обвод идёт по часовой стрелке —
    # верхний штрих, правая кромка косой, нижний штрих, левая кромка
    # косой. Шрифт не используется: его может не оказаться в системе, а
    # на 16 точках начертание всё равно пришлось бы править вручную.
    # Координаты считаем в точках готового размера и округляем до целых,
    # и только потом увеличиваем. Иначе края штрихов попадают на доли
    # точки, и после уменьшения вместо чёрно-белой границы выходит серая
    # кайма — на 16 точках от буквы остаётся пятно.
    def snap(part):
        return round(size * part) * SUPERSAMPLE

    # Пропорции подобраны по виду на 16 точках. Буква высокая, а косая
    # заметно толще штрихов: при прежних, более спокойных пропорциях на
    # косую оставалось два ряда точек, сглаживание размывало её в
    # сероватую дымку, и Z читалась как Ξ. На 32 точках и крупнее
    # разницы почти не видно, но мельче — решает именно это.
    x0, x1 = snap(0.25), snap(0.75)
    y0, y1 = snap(0.22), snap(0.78)
    thickness = max(snap(0.125), SUPERSAMPLE)
    slant = thickness * 1.45

    ImageDraw.Draw(image).polygon([
        (x0, y0), (x1, y0),
        (x0 + slant, y1 - thickness),
        (x1, y1 - thickness), (x1, y1),
        (x0, y1),
        (x1 - slant, y0 + thickness),
        (x0, y0 + thickness),
    ], fill=LETTER)

    return image.resize((size, size), Image.LANCZOS)


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    target = os.path.join(root, "src", "gui", "zor.ico")

    layers = [draw_icon(size) for size in SIZES]
    layers[-1].save(target, format="ICO",
                    sizes=[(size, size) for size in SIZES])
    print(f"записан {target}: {os.path.getsize(target)} байт, "
          f"размеров {len(SIZES)}")

    # Обзор для глаза: все размеры в один ряд на шахматном фоне.
    if "--preview" in sys.argv:
        preview_sizes = [16, 24, 32, 48, 64, 128]
        width = sum(preview_sizes) + 12 * len(preview_sizes)
        preview = Image.new("RGB", (width, 150), (235, 235, 235))
        for y in range(0, 150, 8):
            for x in range(0, width, 8):
                if (x // 8 + y // 8) % 2 == 0:
                    ImageDraw.Draw(preview).rectangle(
                        (x, y, x + 7, y + 7), fill=(215, 215, 215))
        offset = 6
        for size in preview_sizes:
            icon = draw_icon(size)
            preview.paste(icon, (offset, 10 + (128 - size) // 2), icon)
            offset += size + 12
        path = os.path.join(root, "build-native", "icon-preview.png")
        preview.resize((width * 2, 300), Image.NEAREST).save(path)
        print(f"обзор: {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
