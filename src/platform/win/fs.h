// fs.h — файловая система Windows для ядра Zor.
//
// Ядро работает с UTF-8, Windows API — с UTF-16, поэтому здесь же живёт
// конвертация. Второй вопрос этого слоя — длинные пути: обычные вызовы
// обрываются на 260 символах, а распаковка глубокого дерева легко выходит
// за предел. Лечится префиксом \\?\, который требует абсолютного пути и
// отключает нормализацию.
//
// Обезвреживание путей из архива здесь не делается — это задача ядра,
// см. zor/archive/path.h.

#pragma once

#include <memory>
#include <string>

#include "zor/io/stream.h"
#include "zor/zor_status.h"

namespace zor::win {

// --------------------------------------------------------------------------
// Кодировки
// --------------------------------------------------------------------------

std::wstring Utf8ToWide(const std::string& text);
std::string WideToUtf8(const std::wstring& text);

// --------------------------------------------------------------------------
// Пути
// --------------------------------------------------------------------------

// Префикс \\?\ для обхода предела MAX_PATH. Относительный путь сначала
// превращается в абсолютный.
std::wstring ToExtendedPath(const std::wstring& path);

bool IsAbsolutePath(const std::wstring& path);
std::wstring ToAbsolutePath(const std::wstring& path);
std::wstring JoinPath(const std::wstring& base, const std::wstring& tail);
std::wstring ParentDirectory(const std::wstring& path);
std::wstring FileName(const std::wstring& path);

// Присоединяет к каталогу относительный путь из архива (UTF-8, разделитель
// '/'). Путь обязан быть предварительно обезврежен SanitizeArchivePath.
std::wstring ResolveOutputPath(const std::wstring& target_dir,
                               const std::string& sanitized_relative);

// --------------------------------------------------------------------------
// Операции
// --------------------------------------------------------------------------

bool PathExists(const std::wstring& path);
bool IsDirectory(const std::wstring& path);

// Создаёт каталог вместе со всеми промежуточными.
bool CreateDirectories(const std::wstring& path);

// --------------------------------------------------------------------------
// Файловые потоки
// --------------------------------------------------------------------------

// Открывает файл для чтения с произвольным доступом.
Result<SeekableReaderPtr> OpenFileReader(const std::wstring& path);

// Создаёт или перезаписывает файл.
Result<WriterPtr> CreateFileWriter(const std::wstring& path);

}  // namespace zor::win
