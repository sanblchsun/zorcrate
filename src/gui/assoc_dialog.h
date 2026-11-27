// assoc_dialog.h — диалог связи форматов архивов с Zorcrate.

#pragma once

#include <windows.h>

namespace zorcrate::gui {

// Показывает список форматов с отметками и применяет изменения.
// Возвращает false, если пользователь отказался или ничего не менял.
bool ShowAssociationsDialog(HWND parent, HINSTANCE instance);

}  // namespace zorcrate::gui
