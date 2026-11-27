// sevenzip_format.h — числа и имена формата 7z.
//
// Формат описан в DOC/7zFormat.txt из LZMA SDK. Главное его отличие от ZIP:
// оглавление лежит в конце и само может быть сжато, а файлы объединены в
// «папки» — непрерывные потоки, где данные нескольких файлов сжаты вместе.
// Поэтому достать десятый файл нельзя, не распаковав девять предыдущих.

#pragma once

#include <cstdint>

namespace zorcrate::sevenzip {

// '7', 'z', 0xBC, 0xAF, 0x27, 0x1C
inline constexpr uint8_t kSignature[6] = {0x37, 0x7A, 0xBC, 0xAF, 0x27, 0x1C};
inline constexpr size_t kSignatureHeaderSize = 32;

// Обозначения разделов оглавления.
enum PropertyId : uint8_t {
  kEnd = 0x00,
  kHeader = 0x01,
  kArchiveProperties = 0x02,
  kAdditionalStreamsInfo = 0x03,
  kMainStreamsInfo = 0x04,
  kFilesInfo = 0x05,
  kPackInfo = 0x06,
  kUnpackInfo = 0x07,
  kSubStreamsInfo = 0x08,
  kSize = 0x09,
  kCrc = 0x0A,
  kFolder = 0x0B,
  kCodersUnpackSize = 0x0C,
  kNumUnpackStream = 0x0D,
  kEmptyStream = 0x0E,
  kEmptyFile = 0x0F,
  kAnti = 0x10,
  kName = 0x11,
  kCreationTime = 0x12,
  kAccessTime = 0x13,
  kModifiedTime = 0x14,
  kWinAttributes = 0x15,
  kComment = 0x16,
  kEncodedHeader = 0x17,
  kStartPos = 0x18,
  kDummy = 0x19,
};

// Обозначения методов. Длина у них разная, поэтому байты сложены в одно
// число: 03 01 01 превращается в 0x030101.
enum Method : uint64_t {
  kMethodCopy = 0x00,
  kMethodDelta = 0x03,
  kMethodBcjX86New = 0x04,
  kMethodPpc = 0x05,
  kMethodIa64 = 0x06,
  kMethodArm = 0x07,
  kMethodArmThumb = 0x08,
  kMethodSparc = 0x09,
  kMethodArm64 = 0x0A,
  kMethodRiscV = 0x0B,
  kMethodLzma2 = 0x21,
  kMethodSwap2 = 0x020302,
  kMethodSwap4 = 0x020304,
  kMethodLzma = 0x030101,
  kMethodBcjX86 = 0x03030103,
  kMethodBcj2 = 0x0303011B,
  kMethodPpcOld = 0x03030205,
  kMethodIa64Old = 0x03030401,
  kMethodArmOld = 0x03030501,
  kMethodArmThumbOld = 0x03030701,
  kMethodSparcOld = 0x03030805,
  kMethodPpmd = 0x030401,
  kMethodDeflate = 0x040108,
  kMethodDeflate64 = 0x040109,
  kMethodBzip2 = 0x040202,
  kMethodAes256Sha256 = 0x06F10701,
};

}  // namespace zorcrate::sevenzip
