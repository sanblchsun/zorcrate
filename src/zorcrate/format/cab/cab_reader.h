// cab_reader.h — чтение архивов CAB (Microsoft Cabinet).
//
// Формат устроен как 7z: файлы собраны в «папки» — непрерывные потоки, в
// которых данные нескольких файлов сжаты вместе. Поток разбит на блоки не
// длиннее 32 КБ, у каждого своя контрольная сумма, но окно сжатия
// продолжается из блока в блок. Поэтому достать файл из середины папки,
// не распаковав предыдущие, нельзя.
//
// Поддержаны методы: без сжатия и MSZIP (тот же deflate, что в zip, с
// переносом окна между блоками).
//
// Пока не поддержано: LZX и Quantum, архивы, продолжающиеся в следующем
// файле (многотомные). Для них сообщается явная ошибка.

#pragma once

#include "zorcrate/archive/reader.h"
#include "zorcrate/io/stream.h"

namespace zorcrate::cab {

bool LooksLikeCab(const uint8_t* data, size_t size);

Result<ArchiveReaderPtr> Open(SeekableReader* source,
                              const OpenOptions& options);

}  // namespace zorcrate::cab
