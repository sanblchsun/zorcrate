// deflate_format.h — то, что общего у сжатия и распаковки deflate.

#pragma once

namespace zorcrate {

// Какая оболочка обрамляет сжатые данные.
enum class DeflateWrapper {
  kRaw,   // чистый deflate: zip хранит именно так
  kZlib,  // двухбайтовый заголовок и контрольная сумма Adler-32
  kGzip,  // заголовок с именем файла, CRC-32 и длиной в конце
};

}  // namespace zorcrate
