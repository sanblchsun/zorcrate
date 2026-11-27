// rar_reader.h — чтение архивов RAR.
//
// RAR — закрытый формат. Разбирать его своими силами пришлось бы по
// результатам чужой обратной разработки, и при каждом изменении формата
// архивы молча читались бы неправильно. Поэтому используются исходники
// RARLAB — единственный достоверный источник.
//
// Условие их лицензии, которое обязано сопровождать поставку:
//
//   UnRAR source code may be used in any software to handle RAR archives
//   without limitations free of charge, but cannot be used to develop RAR
//   (WinRAR) compatible archiver and to re-create RAR compression
//   algorithm, which is proprietary. Distribution of modified UnRAR source
//   code in separate form or as a part of other software is permitted,
//   provided that full text of this paragraph, starting from "UnRAR source
//   code" words, is included in license, or in documentation if license is
//   not available, and in source code comments of resulting package.
//
// Отсюда прямое следствие: Zorcrate архивы RAR читает, но никогда не создаёт.
//
// Отличие от остальных форматов: архив открывается по пути к файлу, а не
// по потоку. Распаковщик RARLAB работает с файлом сам — ему нужно уметь
// переходить к следующему тому многотомного архива, и подменить это
// нашими потоками нельзя.

#pragma once

#include <string>

#include "zorcrate/archive/reader.h"

namespace zorcrate::rar {

// Похожи ли данные на архив RAR: подпись у RAR 1.5-4 и у RAR 5 разная.
bool LooksLikeRar(const uint8_t* data, size_t size);

Result<ArchiveReaderPtr> Open(const std::string& path,
                              const OpenOptions& options);

}  // namespace zorcrate::rar
