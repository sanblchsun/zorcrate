// dialog_builder.h — сборка диалоговых окон в памяти.
//
// Обычно диалоги описывают в файле ресурсов, но тогда разметка живёт
// отдельно от кода, который её использует, и любое изменение требует
// править два файла и помнить числовые обозначения. Здесь шаблон
// собирается прямо в коде: видно и состав полей, и их расположение.
//
// Формат шаблона задан системой и требует выравнивания каждой записи по
// границе четырёх байт — это и есть основная причина, по которой такой
// шаблон неудобно писать вручную.

#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace zorcrate::gui {

class DialogBuilder {
 public:
  // Размеры задаются в единицах диалога, а не в точках: так разметка
  // подстраивается под размер системного шрифта.
  DialogBuilder(const std::wstring& title, int width, int height);

  // Готовые элементы. Координаты и размеры — в тех же единицах.
  void AddStatic(const std::wstring& text, int id, int x, int y, int width,
                 int height);
  void AddEdit(int id, int x, int y, int width, int height,
               bool password = false);
  void AddButton(const std::wstring& text, int id, int x, int y, int width,
                 int height, bool is_default = false);
  void AddCheckBox(const std::wstring& text, int id, int x, int y, int width,
                   int height);
  // Переключатели одной группы перечисляются подряд, и у первого из них
  // first_in_group — true: по этому признаку система понимает, где
  // группа начинается, и отключает остальные при выборе одного.
  void AddRadioButton(const std::wstring& text, int id, int x, int y,
                      int width, int height, bool first_in_group);
  void AddComboBox(int id, int x, int y, int width, int height);
  // Номер рамке нужен лишь тогда, когда её подпись меняется на ходу.
  void AddGroupBox(const std::wstring& text, int x, int y, int width,
                   int height, int id = -1);
  void AddProgressBar(int id, int x, int y, int width, int height);

  // Показывает диалог и возвращает код завершения.
  INT_PTR Show(HWND parent, HINSTANCE instance, DLGPROC procedure,
               LPARAM parameter);

 private:
  void Align();
  void PutWord(uint16_t value);
  void PutDword(uint32_t value);
  void PutString(const std::wstring& text);
  void AddControl(uint16_t system_class, const std::wstring& text, int id,
                  int x, int y, int width, int height, DWORD style);

  std::vector<uint8_t> buffer_;
  uint16_t control_count_ = 0;
  size_t count_offset_ = 0;
};

}  // namespace zorcrate::gui
