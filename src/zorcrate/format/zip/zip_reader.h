// zip_reader.h — чтение архивов ZIP.
//
// Поддержано: оглавление, надстройка ZIP64, методы Store и Deflate,
// дополнительные поля со временем и правами, имена в UTF-8 и в однобайтовых
// кодировках, архивы с посторонними данными в начале (самораспаковывающиеся).
//
// Пока не поддержано: шифрование, прочие методы сжатия, многотомные архивы.
// Для них сообщается явная ошибка, а не молчаливая выдача мусора.

#pragma once

#include "zorcrate/archive/reader.h"
#include "zorcrate/codec/charset.h"
#include "zorcrate/io/stream.h"

namespace zorcrate::zip {

struct ZipOpenOptions {
  OpenOptions common;

  // Кодировка имён для записей без признака UTF-8. Стандарт предписывает
  // CP437, но архиваторы писали кодовую страницу своей системы, поэтому
  // значение можно переопределить.
  Charset fallback_charset = Charset::kCp437;

  // Принимать имя как UTF-8, если оно является допустимым UTF-8, даже когда
  // признак не выставлен. Так пишут многие программы под Unix, и без этой
  // поблажки их архивы распаковываются с искажёнными именами.
  bool detect_utf8 = true;
};

// Похожи ли данные на архив ZIP. Проверяется сигнатура в начале, но
// отсутствие её не окончательно: у самораспаковывающегося архива в начале
// лежит программа.
bool LooksLikeZip(const uint8_t* data, size_t size);

Result<ArchiveReaderPtr> Open(SeekableReader* source,
                              const ZipOpenOptions& options);

// Короткая форма с настройками по умолчанию.
Result<ArchiveReaderPtr> Open(SeekableReader* source,
                              const OpenOptions& options);

}  // namespace zorcrate::zip
