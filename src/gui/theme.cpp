#include "theme.h"

#include <dwmapi.h>
#include <uxtheme.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "platform/win/registry.h"

namespace zorcrate::gui {
namespace {

// Где Windows хранит выбор темы для программ. Значение 0 означает тёмную.
const wchar_t kSystemThemeKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
const wchar_t kSystemThemeValue[] = L"AppsUseLightTheme";

const wchar_t kOurKey[] = L"Software\\Zorcrate";
const wchar_t kOurValue[] = L"Theme";

// Отступ текста в пункте меню и место под отметку слева.
constexpr int kMenuPadding = 10;
constexpr int kMenuMarkWidth = 20;
// Отступ по краям пункта полосы меню: там отметок не бывает.
constexpr int kMenuBarPadding = 10;

// Строка без знаков подчёркивания буквы: один амперсанд убирается,
// удвоенный становится одиночным. Нужна при измерении — рисует строку
// DrawText, и амперсанды в ширину не входят.
std::wstring WithoutPrefix(const std::wstring& text) {
  std::wstring result;
  result.reserve(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] != L'&') {
      result.push_back(text[i]);
      continue;
    }
    if (i + 1 < text.size() && text[i + 1] == L'&') {
      result.push_back(L'&');
      ++i;
    }
  }
  return result;
}

// Выбор и системная тема спрашиваются на каждом WM_CTLCOLOR*, а это
// самое частое сообщение в программе: читать реестр столько раз нельзя.
// Значения запоминаются, а забываются по явному поводу — смене выбора
// или оповещению системы.
bool g_choice_known = false;
ThemeChoice g_choice = ThemeChoice::kSystem;
bool g_system_known = false;
bool g_system_dark = false;

HFONT MenuFont() {
  static HFONT font = nullptr;
  if (font == nullptr) {
    NONCLIENTMETRICSW metrics = {};
    metrics.cbSize = sizeof(metrics);
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics),
                              &metrics, 0)) {
      font = CreateFontIndirectW(&metrics.lfMenuFont);
    }
  }
  return font;
}

// Текст пункта меню, у которого отнята системная отрисовка.
//
// Система хранит текст только у тех пунктов, которые рисует сама. Отняв
// у неё отрисовку, приходится хранить текст самому — вместе с тем, что
// стоит после табуляции: это обозначение горячей клавиши, и рисуется
// оно по правому краю.
struct MenuItemText {
  std::wstring label;
  std::wstring shortcut;
  bool radio = false;
  // Пункт полосы меню, а не выпадающего списка. Различать обязательно:
  // в полосе нет ни места под отметку слева, ни обозначения горячей
  // клавиши справа, и отступ под них превратил бы «Файл» в широкий
  // прямоугольник с подписью, сдвинутой к середине.
  bool on_bar = false;
};

// Живут до конца работы программы: пунктов меню десяток, а освобождать
// их пришлось бы ровно в тот миг, когда меню перестраивается.
std::vector<std::unique_ptr<MenuItemText>>& OwnedTexts() {
  static std::vector<std::unique_ptr<MenuItemText>> texts;
  return texts;
}

void WalkMenu(HMENU menu, bool dark, bool on_bar) {
  const int count = GetMenuItemCount(menu);
  for (int i = 0; i < count; ++i) {
    wchar_t buffer[256] = {};
    MENUITEMINFOW item = {};
    item.cbSize = sizeof(item);
    item.fMask = MIIM_FTYPE | MIIM_SUBMENU | MIIM_DATA | MIIM_STRING;
    item.dwTypeData = buffer;
    item.cch = sizeof(buffer) / sizeof(buffer[0]) - 1;
    if (!GetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &item)) continue;

    if (item.hSubMenu != nullptr) WalkMenu(item.hSubMenu, dark, false);
    if ((item.fType & MFT_SEPARATOR) != 0) continue;

    auto* kept = reinterpret_cast<MenuItemText*>(item.dwItemData);

    if (dark) {
      // Текст читается у системы только однажды: отняв у неё отрисовку,
      // второй раз мы получили бы пустую строку.
      if (kept == nullptr) {
        auto owned = std::make_unique<MenuItemText>();
        const std::wstring whole = buffer;
        const size_t tab = whole.find(L'\t');
        if (tab == std::wstring::npos) {
          owned->label = whole;
        } else {
          owned->label = whole.substr(0, tab);
          owned->shortcut = whole.substr(tab + 1);
        }
        kept = owned.get();
        OwnedTexts().push_back(std::move(owned));
      }
      // Признак своей отрисовки выставляется каждый раз заново, а не
      // только при первом применении: CheckMenuRadioItem задаёт тип
      // пункта целиком и этот признак сбрасывает. Пункт без него и без
      // строки у системы оказался бы пустым.
      kept->radio = (item.fType & MFT_RADIOCHECK) != 0;
      kept->on_bar = on_bar;

      MENUITEMINFOW change = {};
      change.cbSize = sizeof(change);
      change.fMask = MIIM_FTYPE | MIIM_DATA;
      change.fType = item.fType | MFT_OWNERDRAW;
      change.dwItemData = reinterpret_cast<ULONG_PTR>(kept);
      ZORCRATE_UNUSED_OK(SetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &change));
    } else if (kept != nullptr) {
      std::wstring whole = kept->label;
      if (!kept->shortcut.empty()) whole += L"\t" + kept->shortcut;

      // Сохранённый текст остаётся привязанным к пункту: при возврате к
      // тёмной теме он понадобится снова, а читать его у системы и
      // заводить новую копию на каждое переключение незачем.
      MENUITEMINFOW change = {};
      change.cbSize = sizeof(change);
      change.fMask = MIIM_FTYPE | MIIM_STRING;
      change.fType = item.fType & ~static_cast<UINT>(MFT_OWNERDRAW);
      change.dwTypeData = const_cast<wchar_t*>(whole.c_str());
      ZORCRATE_UNUSED_OK(SetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &change));
    }
  }
}

}  // namespace

// --------------------------------------------------------------------------
// Палитра и состояние
// --------------------------------------------------------------------------

Palette PaletteFor(bool dark) {
  Palette palette = {};
  if (dark) {
    // Значения взяты близкими к тёмной теме самой Windows: окно темнее
    // панелей, текст не чисто белый — на чёрном он режет глаз.
    palette.window = RGB(32, 32, 32);
    palette.surface = RGB(43, 43, 43);
    palette.text = RGB(240, 240, 240);
    palette.dim_text = RGB(150, 150, 150);
    palette.line = RGB(64, 64, 64);
    palette.hot = RGB(60, 60, 60);
    palette.pressed = RGB(80, 80, 80);
    return palette;
  }

  // В светлой теме цвета берутся у системы: она знает про высокую
  // контрастность и про настройки оформления, а мы знали бы только свои
  // три цвета.
  palette.window = GetSysColor(COLOR_WINDOW);
  palette.surface = GetSysColor(COLOR_BTNFACE);
  palette.text = GetSysColor(COLOR_WINDOWTEXT);
  palette.dim_text = GetSysColor(COLOR_GRAYTEXT);
  palette.line = GetSysColor(COLOR_3DSHADOW);
  palette.hot = GetSysColor(COLOR_HIGHLIGHT);
  palette.pressed = GetSysColor(COLOR_HIGHLIGHT);
  return palette;
}

bool SystemPrefersDark() {
  if (!g_system_known) {
    uint32_t light = 1;
    if (!zorcrate::win::RegGetDword(HKEY_CURRENT_USER, kSystemThemeKey,
                               kSystemThemeValue, &light)) {
      light = 1;   // значения нет — в системах до Windows 10 тем не было
    }
    g_system_dark = light == 0;
    g_system_known = true;
  }
  return g_system_dark;
}

void ForgetSystemTheme() { g_system_known = false; }

bool DarkWanted(ThemeChoice choice) {
  switch (choice) {
    case ThemeChoice::kLight: return false;
    case ThemeChoice::kDark: return true;
    case ThemeChoice::kSystem: break;
  }
  return SystemPrefersDark();
}

ThemeChoice LoadThemeChoice() {
  if (!g_choice_known) {
    std::wstring stored;
    g_choice = ThemeChoice::kSystem;
    if (zorcrate::win::RegGetString(HKEY_CURRENT_USER, kOurKey, kOurValue,
                               &stored)) {
      if (stored == L"light") g_choice = ThemeChoice::kLight;
      if (stored == L"dark") g_choice = ThemeChoice::kDark;
    }
    g_choice_known = true;
  }
  return g_choice;
}

void SaveThemeChoice(ThemeChoice choice) {
  g_choice = choice;
  g_choice_known = true;
  const wchar_t* text = choice == ThemeChoice::kLight  ? L"light"
                        : choice == ThemeChoice::kDark ? L"dark"
                                                       : L"system";
  ZORCRATE_UNUSED_OK(zorcrate::win::RegSetString(HKEY_CURRENT_USER, kOurKey, kOurValue,
                                       text));
}

HBRUSH WindowBrush(bool dark) {
  static HBRUSH light_brush = nullptr;
  static HBRUSH dark_brush = nullptr;
  HBRUSH& brush = dark ? dark_brush : light_brush;
  if (brush == nullptr) brush = CreateSolidBrush(PaletteFor(dark).window);
  return brush;
}

HBRUSH SurfaceBrush(bool dark) {
  static HBRUSH light_brush = nullptr;
  static HBRUSH dark_brush = nullptr;
  HBRUSH& brush = dark ? dark_brush : light_brush;
  if (brush == nullptr) brush = CreateSolidBrush(PaletteFor(dark).surface);
  return brush;
}

// --------------------------------------------------------------------------
// Окно и элементы
// --------------------------------------------------------------------------

void ApplyFrameTheme(HWND window, bool dark) {
  const BOOL enable = dark ? TRUE : FALSE;
  // 20 — нынешнее обозначение тёмного заголовка, 19 — то же в сборках
  // Windows 10 до 2004. Незнакомое обозначение DWM отвергает, поэтому
  // сначала пробуется новое, и только при отказе старое.
  const DWORD attributes[] = {20, 19};
  for (DWORD attribute : attributes) {
    if (SUCCEEDED(DwmSetWindowAttribute(window, attribute, &enable,
                                        sizeof(enable)))) {
      break;
    }
  }
}

void ApplyControlTheme(HWND control, bool dark) {
  if (control == nullptr) return;
  if (!dark) {
    ZORCRATE_UNUSED_OK(SetWindowTheme(control, nullptr, nullptr));
    return;
  }

  // Имя оформления зависит от вида элемента. «DarkMode_Explorer» знают
  // список, его полоса заголовков и полосы прокрутки; поле ввода и
  // выпадающий список — нет, и остаются белыми прямоугольниками посреди
  // тёмного окна. Для них у системы заведено отдельное имя,
  // «DarkMode_CFD»: так покрашены поля в окнах самого Проводника.
  wchar_t name[64] = {};
  GetClassNameW(control, name, sizeof(name) / sizeof(name[0]) - 1);
  const bool field =
      CompareStringOrdinal(name, -1, L"Edit", -1, TRUE) == CSTR_EQUAL ||
      CompareStringOrdinal(name, -1, L"ComboBox", -1, TRUE) == CSTR_EQUAL;

  ZORCRATE_UNUSED_OK(SetWindowTheme(
      control, field ? L"DarkMode_CFD" : L"DarkMode_Explorer", nullptr));
}

// --------------------------------------------------------------------------
// Меню
// --------------------------------------------------------------------------

void ApplyMenuTheme(HMENU menu, bool dark) {
  if (menu == nullptr) return;

  MENUINFO info = {};
  info.cbSize = sizeof(info);
  info.fMask = MIM_BACKGROUND | MIM_APPLYTOSUBMENUS;
  info.hbrBack = dark ? SurfaceBrush(true) : nullptr;
  ZORCRATE_UNUSED_OK(SetMenuInfo(menu, &info));

  // Полосой меню считается то меню, которое передали сюда: вложенные
  // обходятся как выпадающие.
  WalkMenu(menu, dark, true);
}

bool MeasureMenuItem(MEASUREITEMSTRUCT* measure, bool dark) {
  (void)dark;
  if (measure == nullptr || measure->CtlType != ODT_MENU) return false;
  auto* text = reinterpret_cast<MenuItemText*>(measure->itemData);
  if (text == nullptr) return false;

  HDC screen = GetDC(nullptr);
  HFONT previous = static_cast<HFONT>(SelectObject(screen, MenuFont()));

  std::wstring whole = text->label;
  if (!text->shortcut.empty()) whole += L"      " + text->shortcut;

  // Знак подчёркивания буквы в ширину не входит: его рисует DrawText из
  // амперсанда, а сам амперсанд в строке остаётся и ширину завышает.
  const std::wstring measured = WithoutPrefix(whole);

  SIZE size = {};
  GetTextExtentPoint32W(screen, measured.c_str(),
                        static_cast<int>(measured.size()), &size);
  TEXTMETRICW metrics = {};
  GetTextMetricsW(screen, &metrics);

  SelectObject(screen, previous);
  ReleaseDC(nullptr, screen);

  const LONG side = text->on_bar ? kMenuBarPadding * 2
                                 : kMenuMarkWidth + kMenuPadding;
  measure->itemWidth = static_cast<UINT>(size.cx + side);
  measure->itemHeight = static_cast<UINT>(
      std::max<LONG>(size.cy, metrics.tmHeight) + (text->on_bar ? 6 : 8));
  return true;
}

bool DrawMenuItem(DRAWITEMSTRUCT* draw, bool dark) {
  if (draw == nullptr || draw->CtlType != ODT_MENU) return false;
  auto* text = reinterpret_cast<MenuItemText*>(draw->itemData);
  if (text == nullptr) return false;

  const Palette palette = PaletteFor(dark);
  const bool selected = (draw->itemState & ODS_SELECTED) != 0;
  const bool disabled =
      (draw->itemState & (ODS_DISABLED | ODS_GRAYED)) != 0;

  HBRUSH background =
      CreateSolidBrush(selected ? palette.hot : palette.surface);
  FillRect(draw->hDC, &draw->rcItem, background);
  DeleteObject(background);

  HFONT previous = static_cast<HFONT>(SelectObject(draw->hDC, MenuFont()));
  SetBkMode(draw->hDC, TRANSPARENT);
  SetTextColor(draw->hDC, disabled ? palette.dim_text : palette.text);

  // Подчёркнутая буква показывается только тогда, когда система о ней
  // просит: до нажатия Alt подчёркиваний в окне нет вовсе, и рисовать
  // их всегда — значит отличаться от всех прочих окон.
  const UINT prefix =
      (draw->itemState & ODS_NOACCEL) != 0 ? DT_HIDEPREFIX : 0;

  if (text->on_bar) {
    RECT label = draw->rcItem;
    DrawTextW(draw->hDC, text->label.c_str(), -1, &label,
              DT_SINGLELINE | DT_VCENTER | DT_CENTER | prefix);
    SelectObject(draw->hDC, previous);
    return true;
  }

  if ((draw->itemState & ODS_CHECKED) != 0) {
    RECT mark = draw->rcItem;
    mark.left += 4;
    mark.right = mark.left + kMenuMarkWidth;
    DrawTextW(draw->hDC, text->radio ? L"\u2022" : L"\u2713", -1, &mark,
              DT_SINGLELINE | DT_VCENTER | DT_CENTER);
  }

  RECT label = draw->rcItem;
  label.left += kMenuMarkWidth + 4;
  label.right -= kMenuPadding;
  DrawTextW(draw->hDC, text->label.c_str(), -1, &label,
            DT_SINGLELINE | DT_VCENTER | DT_LEFT | prefix);

  if (!text->shortcut.empty()) {
    SetTextColor(draw->hDC, palette.dim_text);
    DrawTextW(draw->hDC, text->shortcut.c_str(), -1, &label,
              DT_SINGLELINE | DT_VCENTER | DT_RIGHT | prefix);
  }

  SelectObject(draw->hDC, previous);
  return true;
}

// --------------------------------------------------------------------------
// Диалоги
// --------------------------------------------------------------------------

void ApplyDialogTheme(HWND dialog) {
  const bool dark = DarkWanted(LoadThemeChoice());
  ApplyFrameTheme(dialog, dark);

  // Оформление задаётся каждому элементу: у поля ввода от него зависит
  // рамка, у списка — полоса прокрутки, у кнопки — вся отрисовка.
  for (HWND child = GetWindow(dialog, GW_CHILD); child != nullptr;
       child = GetWindow(child, GW_HWNDNEXT)) {
    ApplyControlTheme(child, dark);
  }
  InvalidateRect(dialog, nullptr, TRUE);
}

namespace {

// Отрисовка отметки, переключателя или рамки группы.
//
// Нужна потому, что сам квадратик отметки рисует не программа, а
// оформление системы, и при тёмной теме Windows оно всё равно рисует
// его светлым: белый квадрат на тёмном окне. Обычные кнопки оформление
// рисует правильно, их мы не трогаем.
//
// Отрисовка своя, а состояние остаётся за кнопкой: отнимать у неё
// BS_AUTOCHECKBOX нельзя, иначе отметки перестанут переключаться сами и
// это придётся писать в каждом диалоге.
bool DrawButton(LPNMCUSTOMDRAW draw, LRESULT* result) {
  if (draw == nullptr || draw->dwDrawStage != CDDS_PREPAINT) return false;

  HWND button = draw->hdr.hwndFrom;
  const LONG style = GetWindowLongW(button, GWL_STYLE);
  const LONG type = style & BS_TYPEMASK;
  const bool check = type == BS_CHECKBOX || type == BS_AUTOCHECKBOX ||
                     type == BS_3STATE || type == BS_AUTO3STATE;
  const bool radio = type == BS_RADIOBUTTON || type == BS_AUTORADIOBUTTON;
  const bool group = type == BS_GROUPBOX;
  if (!check && !radio && !group) return false;

  const Palette palette = PaletteFor(true);
  const bool disabled = IsWindowEnabled(button) == FALSE;
  const COLORREF ink = disabled ? palette.dim_text : palette.text;

  FillRect(draw->hdc, &draw->rc, SurfaceBrush(true));
  SetBkMode(draw->hdc, TRANSPARENT);

  HFONT font = reinterpret_cast<HFONT>(SendMessageW(button, WM_GETFONT, 0, 0));
  HFONT previous_font = nullptr;
  if (font != nullptr) {
    previous_font = static_cast<HFONT>(SelectObject(draw->hdc, font));
  }

  wchar_t label[256] = {};
  GetWindowTextW(button, label, sizeof(label) / sizeof(label[0]) - 1);

  // Подчёркивание буквы и рамку фокуса система показывает не всегда:
  // пока человек не трогал клавиатуру, их нет. Спрашивается это у самой
  // кнопки, и ответ надо соблюдать — иначе наша отрисовка выделяется
  // подчёркиваниями там, где у остальных окон их нет.
  const UINT ui_state =
      static_cast<UINT>(SendMessageW(button, WM_QUERYUISTATE, 0, 0));
  const UINT prefix =
      (ui_state & UISF_HIDEACCEL) != 0 ? DT_HIDEPREFIX : 0;

  // Ширина меряется без амперсандов: их рисует DrawText подчёркиванием,
  // а в измерение они вошли бы лишними знаками.
  const std::wstring plain = WithoutPrefix(label);

  if (group) {
    // Размер подписи спрашивается у той же DrawText, которая её и
    // нарисует: измерение по ширине знаков оказывается на несколько
    // точек короче, и рамка упирается в последнюю букву.
    RECT caption = {0, 0, 0x4000, 0x100};
    DrawTextW(draw->hdc, label, -1, &caption,
              DT_LEFT | DT_TOP | DT_SINGLELINE | DT_CALCRECT | prefix);
    const LONG caption_width = caption.right - caption.left;
    const LONG caption_height = caption.bottom - caption.top;

    RECT frame = draw->rc;
    frame.top += caption_height / 2;
    HBRUSH line = CreateSolidBrush(palette.line);
    FrameRect(draw->hdc, &frame, line);
    DeleteObject(line);

    // Разрыв шире подписи: по шесть точек с каждой стороны.
    RECT gap = draw->rc;
    gap.left += 8;
    gap.right = gap.left + caption_width + 12;
    gap.bottom = gap.top + caption_height;
    FillRect(draw->hdc, &gap, SurfaceBrush(true));

    RECT text = gap;
    text.left += 6;
    SetTextColor(draw->hdc, ink);
    DrawTextW(draw->hdc, label, -1, &text,
              DT_LEFT | DT_TOP | DT_SINGLELINE | prefix);
  } else {
    const bool marked =
        SendMessageW(button, BM_GETCHECK, 0, 0) == BST_CHECKED;

    const LONG height = draw->rc.bottom - draw->rc.top;
    LONG side = height * 3 / 4;
    if (side < 12) side = 12;
    if (side > 20) side = 20;

    RECT box = {};
    box.left = draw->rc.left;
    box.top = draw->rc.top + (height - side) / 2;
    box.right = box.left + side;
    box.bottom = box.top + side;

    const COLORREF edge = disabled ? palette.line : palette.dim_text;
    if (radio) {
      HPEN pen = CreatePen(PS_SOLID, 1, edge);
      HBRUSH fill = CreateSolidBrush(palette.window);
      HGDIOBJ old_pen = SelectObject(draw->hdc, pen);
      HGDIOBJ old_brush = SelectObject(draw->hdc, fill);
      Ellipse(draw->hdc, box.left, box.top, box.right, box.bottom);
      if (marked) {
        HBRUSH dot = CreateSolidBrush(ink);
        HPEN dot_pen = CreatePen(PS_SOLID, 1, ink);
        SelectObject(draw->hdc, dot);
        SelectObject(draw->hdc, dot_pen);
        const LONG inset = side / 3;
        Ellipse(draw->hdc, box.left + inset, box.top + inset,
                box.right - inset, box.bottom - inset);
        SelectObject(draw->hdc, old_brush);
        SelectObject(draw->hdc, old_pen);
        DeleteObject(dot);
        DeleteObject(dot_pen);
      } else {
        SelectObject(draw->hdc, old_brush);
        SelectObject(draw->hdc, old_pen);
      }
      DeleteObject(pen);
      DeleteObject(fill);
    } else {
      HBRUSH fill = CreateSolidBrush(palette.window);
      FillRect(draw->hdc, &box, fill);
      DeleteObject(fill);
      HBRUSH frame = CreateSolidBrush(edge);
      FrameRect(draw->hdc, &box, frame);
      DeleteObject(frame);
      if (marked) {
        SetTextColor(draw->hdc, ink);
        DrawTextW(draw->hdc, L"\u2713", -1, &box,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      }
    }

    RECT text = draw->rc;
    text.left = box.right + 6;
    SetTextColor(draw->hdc, ink);
    DrawTextW(draw->hdc, label, -1, &text,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | prefix);

    if ((draw->uItemState & CDIS_FOCUS) != 0 &&
        (ui_state & UISF_HIDEFOCUS) == 0) {
      RECT focus = text;
      SIZE size = {};
      GetTextExtentPoint32W(draw->hdc, plain.c_str(),
                            static_cast<int>(plain.size()), &size);
      focus.right = focus.left + size.cx + 2;
      DrawFocusRect(draw->hdc, &focus);
    }
  }

  if (previous_font != nullptr) SelectObject(draw->hdc, previous_font);
  *result = CDRF_SKIPDEFAULT;
  return true;
}

}  // namespace

bool HandleDialogMessage(HWND dialog, UINT message, WPARAM wparam,
                         LPARAM lparam, INT_PTR* result) {
  if (HandleDialogColors(message, wparam, lparam, result)) return true;
  if (message != WM_NOTIFY || !DarkWanted(LoadThemeChoice())) return false;

  auto* notification = reinterpret_cast<LPNMHDR>(lparam);
  if (notification == nullptr || notification->code != NM_CUSTOMDRAW) {
    return false;
  }

  LRESULT answer = CDRF_DODEFAULT;
  if (!DrawButton(reinterpret_cast<LPNMCUSTOMDRAW>(lparam), &answer)) {
    return false;
  }
  // Диалог отдаёт ответ на извещение не возвратом, а этим полем.
  SetWindowLongPtrW(dialog, DWLP_MSGRESULT, answer);
  *result = TRUE;
  return true;
}

bool HandleDialogColors(UINT message, WPARAM wparam, LPARAM lparam,
                        INT_PTR* result) {
  (void)lparam;
  if (!DarkWanted(LoadThemeChoice())) return false;

  const Palette palette = PaletteFor(true);
  auto context = reinterpret_cast<HDC>(wparam);

  switch (message) {
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC:
      SetTextColor(context, palette.text);
      SetBkColor(context, palette.surface);
      *result = reinterpret_cast<INT_PTR>(SurfaceBrush(true));
      return true;

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
      SetTextColor(context, palette.text);
      SetBkColor(context, palette.window);
      *result = reinterpret_cast<INT_PTR>(WindowBrush(true));
      return true;

    default:
      break;
  }
  return false;
}

}  // namespace zorcrate::gui
