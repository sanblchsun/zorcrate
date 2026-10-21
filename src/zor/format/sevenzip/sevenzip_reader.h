// sevenzip_reader.h — чтение архивов 7z.
//
// Поддержано: оглавление (в том числе сжатое и зашифрованное), методы
// Copy, LZMA, LZMA2, Deflate, BZip2, PPMd, фильтры Delta, BCJ и BCJ2,
// преобразования переходов для прочих архитектур, шифрование AES-256,
// солид-блоки, пустые файлы и каталоги, время с точностью 100 наносекунд,
// атрибуты Windows и права POSIX.
//
// Пока не поддержано: Deflate64, перестановка байт (Swap2, Swap4),
// многотомные архивы, запись. Для них сообщается явная ошибка, а не
// молчаливая выдача мусора.

#pragma once

#include "zor/archive/reader.h"
#include "zor/io/stream.h"

namespace zor::sevenzip {

// Похожи ли данные на архив 7z. В отличие от ZIP, признак стоит в начале и
// его отсутствие окончательно: самораспаковывающийся 7z всё равно содержит
// эту подпись, но со смещением, и такой случай разбирается отдельно.
bool LooksLikeSevenZip(const uint8_t* data, size_t size);

Result<ArchiveReaderPtr> Open(SeekableReader* source,
                              const OpenOptions& options);

}  // namespace zor::sevenzip
