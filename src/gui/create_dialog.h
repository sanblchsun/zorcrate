// create_dialog.h — диалог создания архива.

#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace zorcrate::gui {

// Что пользователь выбрал в диалоге.
struct CreateArchiveRequest {
  std::wstring archive_path;
  int level = 6;
  std::wstring password;   // пустая строка — без шифрования
  int aes_bits = 256;
};

// Имя архива, предлагаемое для набора путей. Вынесено наружу потому, что
// то же имя показывает и контекстное меню Проводника («Добавить в
// «фото.zip»»), и созданный архив обязан называться так же.
std::wstring SuggestArchiveName(const std::vector<std::wstring>& sources);

// Показывает диалог. Возвращает false, если пользователь отказался.
//
// sources — пути, которые будут помещены в архив; показываются в диалоге,
// чтобы человек видел, что именно архивируется.
bool ShowCreateArchiveDialog(HWND parent, HINSTANCE instance,
                             const std::vector<std::wstring>& sources,
                             CreateArchiveRequest* request);

}  // namespace zorcrate::gui
