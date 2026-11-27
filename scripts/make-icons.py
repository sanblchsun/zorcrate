#!/usr/bin/env python3
"""Рисует значки программы и форматов, складывает их в src/gui/icons.

Значки держать в репозитории двоичными файлами неудобно: поправить их
нельзя, а понять, из чего они состоят, — тем более. Поэтому исходник
значков — этот сценарий, а .ico пересоздаются им.

Начертание выбрано из расчёта на 16 точек: при таком размере значок
виден в списке файлов чаще всего, и мелкие детали там превращаются в
грязь. Поэтому ничего, кроме скруглённого квадрата и буквы Z, в нём нет —
а два горизонтальных штриха буквы заодно читаются как сложенные слои.

Значки форматов — тот же знак в другом цвете, а с 32 точек под ним
появляется подпись: «ZIP», «7Z». Подпись рисуется не на всех размерах
сознательно. На 16 точках под неё остаётся пять рядов — там выйдет
серая полоса, а не слово; формат на таком размере всё равно виден в
столбце «Тип», и от значка требуется лишь «это архив, и его открывает
Zorcrate». Разные размеры в .ico — независимые картинки, так что хранить их
разными ничего не стоит.

    scripts/make-icons.py
    scripts/make-icons.py --preview
"""

import os
import sys

from PIL import Image, ImageDraw, ImageFont

# Размеры, которые спрашивает Windows: 16 — список и заголовок окна,
# 32 — крупные значки, 48 — плитка, 256 — область просмотра. Остальные
# нужны при масштабе интерфейса 125% и 150%.
SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]

LETTER = (255, 255, 255)

# Во сколько раз рисуем крупнее перед уменьшением: сглаживание краёв.
SUPERSAMPLE = 8

# С этого размера под знаком появляется подпись формата.
LABEL_FROM = 32

# Значки: имя файла, подпись, цвет сверху, цвет снизу. Оттенки выбраны
# различимыми в списке файлов: рядом в одном каталоге обычно лежат архивы
# разных форматов, и отличать их приходится краем глаза.
ICONS = [
    ("zorcrate", None,  (62, 78, 180),  (32, 42, 110)),
    ("zip", "ZIP", (46, 142, 74),  (22, 86, 44)),
    ("7z",  "7Z",  (126, 66, 166), (74, 36, 104)),
    ("rar", "RAR", (176, 58, 58),  (112, 28, 28)),
    ("tar", "TAR", (176, 118, 38), (112, 70, 16)),
    ("iso", "ISO", (38, 142, 154), (16, 88, 98)),
    ("cab", "CAB", (96, 106, 122), (54, 62, 76)),
    ("gz",  "GZ",  (62, 108, 186), (28, 60, 120)),
    ("tgz", "TGZ", (118, 162, 40), (62, 100, 14)),
    ("bz2", "BZ2", (156, 72, 120), (96, 34, 72)),
]

# Шрифт для подписей. Своё начертание тут не нужно: подпись рисуется
# только с 32 точек, где обычный шрифт уже читается, а выводить её
# многоугольниками значило бы вручную начертить полтора десятка букв.
# Берётся файл шрифта, а не имя из системы: имена разрешаются по-разному
# на разных машинах, а рисунок значка должен получаться одинаковым.
FONT_CANDIDATES = [
    "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
    "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
    "C:/Windows/Fonts/arialbd.ttf",
]


def find_font():
    for path in FONT_CANDIDATES:
        if os.path.exists(path):
            return path
    raise SystemExit(
        "не найден шрифт для подписей; поставьте DejaVu Sans Bold "
        "или добавьте путь в FONT_CANDIDATES")


def fit_font(path, text, width, height):
    """Наибольший размер шрифта, при котором подпись влезает в рамку."""
    size = height
    while size > 1:
        font = ImageFont.truetype(path, size)
        left, top, right, bottom = font.getbbox(text)
        if right - left <= width and bottom - top <= height:
            return font, (left, top, right, bottom)
        size -= max(size // 16, 1)
    raise SystemExit(f"подпись {text!r} не вписывается в {width}x{height}")


def draw_letter(image, size, bounds, thickness_part):
    """Буква Z одним многоугольником.

    Обвод идёт по часовой стрелке: верхний штрих, правая кромка косой,
    нижний штрих, левая кромка косой. Шрифт тут не используется: на
    16 точках начертание всё равно пришлось бы править вручную.

    Координаты считаются в точках готового размера и округляются до
    целых, и только потом увеличиваются. Иначе края штрихов попадают на
    доли точки, и после уменьшения вместо чёрно-белой границы выходит
    серая кайма — на 16 точках от буквы остаётся пятно.
    """
    def snap(part):
        return round(size * part) * SUPERSAMPLE

    left, top, right, bottom = bounds
    x0, x1 = snap(left), snap(right)
    y0, y1 = snap(top), snap(bottom)
    thickness = max(snap(thickness_part), SUPERSAMPLE)

    # Косая заметно толще штрихов: при более спокойных пропорциях на неё
    # оставалось два ряда точек, сглаживание размывало её в сероватую
    # дымку, и Z читалась как Ξ. На 32 точках и крупнее разницы почти не
    # видно, но мельче — решает именно это.
    slant = thickness * 1.45

    ImageDraw.Draw(image).polygon([
        (x0, y0), (x1, y0),
        (x0 + slant, y1 - thickness),
        (x1, y1 - thickness), (x1, y1),
        (x0, y1),
        (x1 - slant, y0 + thickness),
        (x0, y0 + thickness),
    ], fill=LETTER)


def draw_icon(size, top_color, bottom_color, label=None, font_path=None):
    big = size * SUPERSAMPLE
    image = Image.new("RGBA", (big, big), (0, 0, 0, 0))

    # Подложка с лёгким переходом цвета: на крупных размерах даёт объём,
    # на мелких незаметна и ничему не мешает.
    gradient = Image.new("RGBA", (1, big))
    for y in range(big):
        part = y / max(big - 1, 1)
        gradient.putpixel((0, y), tuple(
            round(a + (b - a) * part)
            for a, b in zip(top_color, bottom_color)) + (255,))
    gradient = gradient.resize((big, big))

    mask = Image.new("L", (big, big), 0)
    radius = round(big * 0.21)
    ImageDraw.Draw(mask).rounded_rectangle(
        (0, 0, big - 1, big - 1), radius=radius, fill=255)
    image.paste(gradient, (0, 0), mask)

    if label is None or size < LABEL_FROM:
        # Пропорции подобраны по виду на 16 точках: буква высокая,
        # штрихи толстые.
        draw_letter(image, size, (0.25, 0.22, 0.75, 0.78), 0.125)
    else:
        draw_letter(image, size, (0.27, 0.11, 0.73, 0.54), 0.105)

        box_width = round(size * 0.76) * SUPERSAMPLE
        box_height = round(size * 0.30) * SUPERSAMPLE
        font, (left, top, right, bottom) = fit_font(
            font_path, label, box_width, box_height)
        # getbbox отсчитывает от точки вывода, а не от края рисунка,
        # поэтому смещение рамки вычитается — иначе подпись уедет вбок
        # на величину собственного отступа.
        x = (big - (right - left)) // 2 - left
        y = round(size * 0.60) * SUPERSAMPLE - top
        ImageDraw.Draw(image).text((x, y), label, font=font, fill=LETTER)

    return image.resize((size, size), Image.LANCZOS)


def build(name, label, top_color, bottom_color, font_path):
    return [draw_icon(size, top_color, bottom_color, label, font_path)
            for size in SIZES]


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    directory = os.path.join(root, "src", "gui", "icons")
    os.makedirs(directory, exist_ok=True)
    font_path = find_font()

    total = 0
    for name, label, top_color, bottom_color in ICONS:
        layers = build(name, label, top_color, bottom_color, font_path)
        target = os.path.join(directory, name + ".ico")
        # append_images обязателен. Без него Pillow берёт одну картинку и
        # сам уменьшает её под каждый размер — то есть всё, что здесь
        # нарисовано отдельно для 16 точек, выбрасывается, а в файл
        # попадает уменьшенная копия большого значка. Проверено: 186
        # точек из 256 в кадре 16x16 отличались от нарисованного.
        layers[-1].save(target, format="ICO",
                        sizes=[(size, size) for size in SIZES],
                        append_images=layers[:-1])
        total += os.path.getsize(target)
        print(f"{target}: {os.path.getsize(target)} байт")
    print(f"значков {len(ICONS)}, размеров {len(SIZES)}, всего {total} байт")

    # Обзор для глаза: формат — строка, размер — столбец, на шахматном
    # фоне. Значки показываются точка в точку, с увеличением целым
    # числом раз: на дробном сглаживание покажет не то, что увидит
    # пользователь.
    if "--preview" in sys.argv:
        shown = [16, 24, 32, 48, 64, 128]
        pad = 10
        width = sum(shown) + pad * (len(shown) + 1)
        row = max(shown) + pad
        preview = Image.new("RGB", (width, row * len(ICONS) + pad),
                            (235, 235, 235))
        for y in range(0, preview.height, 8):
            for x in range(0, width, 8):
                if (x // 8 + y // 8) % 2 == 0:
                    ImageDraw.Draw(preview).rectangle(
                        (x, y, x + 7, y + 7), fill=(215, 215, 215))
        for index, (name, label, top_color, bottom_color) in enumerate(ICONS):
            offset = pad
            top = pad + row * index
            for size in shown:
                icon = draw_icon(size, top_color, bottom_color, label,
                                 font_path)
                preview.paste(icon, (offset, top + (max(shown) - size) // 2),
                              icon)
                offset += size + pad
        path = os.path.join(root, "build-native", "icon-preview.png")
        preview.resize((width * 2, preview.height * 2),
                       Image.NEAREST).save(path)
        print(f"обзор: {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
