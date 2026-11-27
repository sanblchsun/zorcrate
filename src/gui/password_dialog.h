// password_dialog.h — запрос пароля при чтении зашифрованного архива.
//
// Пароль нужен не при открытии архива, а при распаковке: в ZIP оглавление
// не зашифровано, поэтому список файлов виден и без пароля, а спросить его
// заранее значило бы требовать пароль у каждого архива.

#pragma once

#include <windows.h>

#include <string>

#include "zorcrate/archive/reader.h"

namespace zorcrate::gui {

// Показывает окно ввода пароля. Возвращает false, если пользователь отказался.
//
// entry_name — имя элемента, к которому относится запрос: без него человек не
// понимает, за что у него спрашивают пароль, когда архив смешанный.
bool ShowPasswordDialog(HWND parent, HINSTANCE instance,
                        const std::wstring& entry_name,
                        std::wstring* password);

// Источник пароля для графической программы.
//
// Запрос приходит из рабочего потока распаковки, а окна принадлежат потоку,
// который их создал: показать диалог прямо из рабочего потока значит отдать
// ему очередь сообщений и ввод, со всеми последствиями для окна хода работы.
// Поэтому запрос переправляется в основной поток сообщением, а рабочий поток
// ждёт ответа — ровно то, что нужно: без пароля продолжать нечего.
//
// Создавать объект обязательно в основном потоке и держать его живым, пока
// открыт архив: читатель хранит указатель на него.
class GuiPasswordProvider : public PasswordProvider {
 public:
  explicit GuiPasswordProvider(HINSTANCE instance);
  ~GuiPasswordProvider() override;

  GuiPasswordProvider(const GuiPasswordProvider&) = delete;
  GuiPasswordProvider& operator=(const GuiPasswordProvider&) = delete;

  // Введённый пароль запоминается: в архиве из тысячи зашифрованных файлов
  // спрашивать на каждый недопустимо.
  Result<std::string> RequestPassword(const std::string& entry_path) override;

  // Забыть запомненное. Вызывается, когда пароль не подошёл: иначе повторная
  // попытка молча использовала бы тот же неверный пароль.
  void Forget();

 private:
  // Сам HINSTANCE хранит окно-посредник: диалог показывается в его потоке.
  HWND bridge_ = nullptr;

  std::string password_;
  bool known_ = false;         // пароль получен
  bool refused_ = false;       // пользователь отказался вводить
};

}  // namespace zorcrate::gui
