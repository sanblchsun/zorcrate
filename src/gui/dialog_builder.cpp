#include "dialog_builder.h"

#include <commctrl.h>

#include <cstring>

namespace zorcrate::gui {
namespace {

// Обозначения встроенных классов элементов, заданные системой.
constexpr uint16_t kClassButton = 0x0080;
constexpr uint16_t kClassEdit = 0x0081;
constexpr uint16_t kClassStatic = 0x0082;
constexpr uint16_t kClassComboBox = 0x0085;

}  // namespace

DialogBuilder::DialogBuilder(const std::wstring& title, int width,
                             int height) {
  // Заголовок шаблона: стиль, число элементов, положение, размеры.
  PutDword(DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP | WS_CAPTION |
           WS_SYSMENU);
  PutDword(0);                       // дополнительный стиль

  count_offset_ = buffer_.size();
  PutWord(0);                        // число элементов, заполнится потом

  PutWord(0);                        // положение по горизонтали
  PutWord(0);                        // положение по вертикали
  PutWord(static_cast<uint16_t>(width));
  PutWord(static_cast<uint16_t>(height));

  PutWord(0);                        // нет меню
  PutWord(0);                        // класс окна по умолчанию
  PutString(title);

  // Шрифт: берём системный, чтобы диалог выглядел как остальные окна.
  PutWord(9);                        // размер
  PutString(L"Segoe UI");
}

void DialogBuilder::Align() {
  while (buffer_.size() % 4 != 0) buffer_.push_back(0);
}

void DialogBuilder::PutWord(uint16_t value) {
  buffer_.push_back(static_cast<uint8_t>(value & 0xFF));
  buffer_.push_back(static_cast<uint8_t>(value >> 8));
}

void DialogBuilder::PutDword(uint32_t value) {
  PutWord(static_cast<uint16_t>(value & 0xFFFF));
  PutWord(static_cast<uint16_t>(value >> 16));
}

void DialogBuilder::PutString(const std::wstring& text) {
  for (const wchar_t c : text) PutWord(static_cast<uint16_t>(c));
  PutWord(0);
}

void DialogBuilder::AddControl(uint16_t system_class, const std::wstring& text,
                               int id, int x, int y, int width, int height,
                               DWORD style) {
  // Каждая запись элемента обязана начинаться с границы четырёх байт.
  Align();

  PutDword(style | WS_CHILD | WS_VISIBLE);
  PutDword(0);                       // дополнительный стиль
  PutWord(static_cast<uint16_t>(x));
  PutWord(static_cast<uint16_t>(y));
  PutWord(static_cast<uint16_t>(width));
  PutWord(static_cast<uint16_t>(height));
  // Идентификатор занимает два байта, а не четыре: в расширенном формате
  // шаблона он шире, но здесь используется обычный. Лишние два байта
  // сдвигают всю дальнейшую разметку, и система отказывается создавать
  // диалог, не сообщая причины.
  PutWord(static_cast<uint16_t>(id));

  PutWord(0xFFFF);                   // дальше идёт встроенный класс
  PutWord(system_class);
  PutString(text);
  PutWord(0);                        // нет данных для создания

  ++control_count_;
}

void DialogBuilder::AddStatic(const std::wstring& text, int id, int x, int y,
                              int width, int height) {
  AddControl(kClassStatic, text, id, x, y, width, height, SS_LEFT);
}

void DialogBuilder::AddEdit(int id, int x, int y, int width, int height,
                            bool password) {
  DWORD style = WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL;
  // Поле пароля скрывает вводимое: иначе он остаётся на экране и попадает
  // на снимки, которыми делятся при обращении в поддержку.
  if (password) style |= ES_PASSWORD;
  AddControl(kClassEdit, L"", id, x, y, width, height, style);
}

void DialogBuilder::AddButton(const std::wstring& text, int id, int x, int y,
                              int width, int height, bool is_default) {
  const DWORD style =
      WS_TABSTOP | (is_default ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON);
  AddControl(kClassButton, text, id, x, y, width, height, style);
}

void DialogBuilder::AddCheckBox(const std::wstring& text, int id, int x, int y,
                                int width, int height) {
  AddControl(kClassButton, text, id, x, y, width, height,
             WS_TABSTOP | BS_AUTOCHECKBOX);
}

void DialogBuilder::AddRadioButton(const std::wstring& text, int id, int x,
                                   int y, int width, int height,
                                   bool first_in_group) {
  DWORD style = WS_TABSTOP | BS_AUTORADIOBUTTON;
  if (first_in_group) style |= WS_GROUP;
  AddControl(kClassButton, text, id, x, y, width, height, style);
}

void DialogBuilder::AddComboBox(int id, int x, int y, int width, int height) {
  AddControl(kClassComboBox, L"", id, x, y, width, height,
             WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST);
}

void DialogBuilder::AddGroupBox(const std::wstring& text, int x, int y,
                                int width, int height, int id) {
  AddControl(kClassButton, text, id, x, y, width, height, BS_GROUPBOX);
}

void DialogBuilder::AddProgressBar(int id, int x, int y, int width,
                                   int height) {
  // Полоса хода — не встроенный класс, поэтому её имя записывается строкой.
  Align();
  PutDword(WS_CHILD | WS_VISIBLE | PBS_SMOOTH);
  PutDword(0);
  PutWord(static_cast<uint16_t>(x));
  PutWord(static_cast<uint16_t>(y));
  PutWord(static_cast<uint16_t>(width));
  PutWord(static_cast<uint16_t>(height));
  PutWord(static_cast<uint16_t>(id));
  PutString(PROGRESS_CLASSW);
  PutString(L"");
  PutWord(0);
  ++control_count_;
}

INT_PTR DialogBuilder::Show(HWND parent, HINSTANCE instance,
                            DLGPROC procedure, LPARAM parameter) {
  // Число элементов стало известно только сейчас.
  buffer_[count_offset_] = static_cast<uint8_t>(control_count_ & 0xFF);
  buffer_[count_offset_ + 1] = static_cast<uint8_t>(control_count_ >> 8);

  return DialogBoxIndirectParamW(
      instance, reinterpret_cast<LPCDLGTEMPLATEW>(buffer_.data()), parent,
      procedure, parameter);
}

}  // namespace zorcrate::gui
