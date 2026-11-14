// assoc_dialog.h — диалог связи форматов архивов с Zor.

#pragma once

#include <windows.h>

namespace zor::gui {

// Показывает список форматов с отметками и применяет изменения.
// Возвращает false, если пользователь отказался или ничего не менял.
bool ShowAssociationsDialog(HWND parent, HINSTANCE instance);

}  // namespace zor::gui
