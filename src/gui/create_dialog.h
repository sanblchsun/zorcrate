// create_dialog.h — диалог создания архива.

#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace zor::gui {

// Что пользователь выбрал в диалоге.
struct CreateArchiveRequest {
  std::wstring archive_path;
  int level = 6;
  std::wstring password;   // пустая строка — без шифрования
  int aes_bits = 256;
};

// Показывает диалог. Возвращает false, если пользователь отказался.
//
// sources — пути, которые будут помещены в архив; показываются в диалоге,
// чтобы человек видел, что именно архивируется.
bool ShowCreateArchiveDialog(HWND parent, HINSTANCE instance,
                             const std::vector<std::wstring>& sources,
                             CreateArchiveRequest* request);

}  // namespace zor::gui
