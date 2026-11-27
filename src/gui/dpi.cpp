#include "dpi.h"

namespace zorcrate::gui {
namespace {

using GetDpiForWindowProc = UINT(WINAPI*)(HWND);
using SystemParametersInfoForDpiProc = BOOL(WINAPI*)(UINT, UINT, PVOID, UINT,
                                                     UINT);

// user32 загружена всегда: окна без неё не создать, поэтому берём
// описатель уже загруженной библиотеки, а не загружаем заново.
template <class Procedure>
Procedure Lookup(const char* name) {
  static HMODULE user32 = GetModuleHandleW(L"user32.dll");
  if (user32 == nullptr) return nullptr;
  return reinterpret_cast<Procedure>(
      reinterpret_cast<void*>(GetProcAddress(user32, name)));
}

// Масштаб рабочего стола — общий для всех экранов. Запасной путь для
// систем старше Windows 10.
int DesktopDpi() {
  HDC screen = GetDC(nullptr);
  if (screen == nullptr) return kBaseDpi;
  const int dpi = GetDeviceCaps(screen, LOGPIXELSX);
  ReleaseDC(nullptr, screen);
  return dpi > 0 ? dpi : kBaseDpi;
}

}  // namespace

int DpiForWindow(HWND window) {
  static const auto get_dpi = Lookup<GetDpiForWindowProc>("GetDpiForWindow");
  if (get_dpi != nullptr && window != nullptr) {
    const UINT dpi = get_dpi(window);
    if (dpi != 0) return static_cast<int>(dpi);
  }
  return DesktopDpi();
}

HFONT CreateInterfaceFont(int dpi) {
  NONCLIENTMETRICSW metrics = {};
  metrics.cbSize = sizeof(metrics);

  // Эта функция сразу отдаёт метрики для нужного масштаба — в том числе
  // высоту шрифта, которую иначе пришлось бы пересчитывать самим.
  static const auto for_dpi =
      Lookup<SystemParametersInfoForDpiProc>("SystemParametersInfoForDpi");
  if (for_dpi != nullptr &&
      for_dpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0,
              static_cast<UINT>(dpi))) {
    return CreateFontIndirectW(&metrics.lfMessageFont);
  }

  if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics),
                             &metrics, 0)) {
    return nullptr;
  }

  // Без неё метрики приходят для масштаба рабочего стола: приводим
  // высоту к запрошенному. Отношение берём к рабочему столу, а не к 96,
  // иначе на системном масштабе 150% шрифт вырос бы дважды.
  LOGFONTW font = metrics.lfMessageFont;
  font.lfHeight = MulDiv(font.lfHeight, dpi, DesktopDpi());
  return CreateFontIndirectW(&font);
}

}  // namespace zorcrate::gui
