// fs.h — файловая система Windows для ядра Zorcrate.
//
// Ядро работает с UTF-8, Windows API — с UTF-16, поэтому здесь же живёт
// конвертация. Второй вопрос этого слоя — длинные пути: обычные вызовы
// обрываются на 260 символах, а распаковка глубокого дерева легко выходит
// за предел. Лечится префиксом \\?\, который требует абсолютного пути и
// отключает нормализацию.
//
// Обезвреживание путей из архива здесь не делается — это задача ядра,
// см. zorcrate/archive/path.h.

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "zorcrate/archive/entry.h"
#include "zorcrate/io/stream.h"
#include "zorcrate/zorcrate_status.h"

namespace zorcrate::win {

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

// Каталог, в котором лежит запущенная программа. Рядом с ней ищутся
// zorcrate-gui.exe и zorcrate-shell.dll: путь, записанный при установке, разошёлся
// бы с правдой после переноса.
std::wstring ProgramDirectory();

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
// Сведения о файлах и обход каталогов
// --------------------------------------------------------------------------

struct FileInfo {
  std::wstring full_path;
  std::wstring name;          // только имя, без каталога
  bool is_directory = false;
  bool is_reparse_point = false;   // ссылка или точка соединения
  uint64_t size = 0;
  uint32_t attributes = 0;
  Timestamp modified;
  bool has_modified = false;
};

// Сведения об одном файле или каталоге.
Result<FileInfo> QueryFileInfo(const std::wstring& path);

// Содержимое каталога, по одному уровню. Порядок устойчивый, чтобы
// повторная сборка архива давала тот же результат.
Result<std::vector<FileInfo>> ListDirectory(const std::wstring& path);

// Все файлы и каталоги внутри path, включая вложенные.
//
// Точки повторного разбора не раскрываются: иначе соединение, указывающее
// на родительский каталог, увело бы обход в бесконечный цикл.
Result<std::vector<FileInfo>> ListDirectoryRecursive(const std::wstring& path);

// --------------------------------------------------------------------------
// Файловые потоки
// --------------------------------------------------------------------------

// Открывает файл для чтения с произвольным доступом.
Result<SeekableReaderPtr> OpenFileReader(const std::wstring& path);

// Создаёт или перезаписывает файл.
Result<WriterPtr> CreateFileWriter(const std::wstring& path);

// То же, но с возможностью вернуться назад: нужно при создании архивов,
// где заголовки переписываются после сжатия данных.
Result<SeekableWriterPtr> CreateSeekableFileWriter(const std::wstring& path);

}  // namespace zorcrate::win
