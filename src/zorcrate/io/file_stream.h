// file_stream.h — файловые потоки на стандартной библиотеке.
//
// Нужны там, где важна переносимость, а не предельная скорость: тесты,
// средства разработки, сверка с эталоном. Рабочая сборка под Windows
// использует platform/win/fs.h — там прямые вызовы API, длинные пути и
// нужные режимы разделения доступа.

#pragma once

#include <cstdio>
#include <string>

#include "stream.h"

namespace zorcrate {

// Открывает файл для чтения с произвольным доступом.
Result<SeekableReaderPtr> OpenStdioFileReader(const std::string& path);

// Создаёт или перезаписывает файл.
Result<WriterPtr> CreateStdioFileWriter(const std::string& path);

// То же, но с возможностью вернуться назад: нужно при создании архивов.
Result<SeekableWriterPtr> CreateStdioSeekableWriter(const std::string& path);

}  // namespace zorcrate
