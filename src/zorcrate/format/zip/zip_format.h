// zip_format.h — разметка и константы формата ZIP.
//
// Устройство архива: каждый файл предваряется локальным заголовком, а в
// конце лежит оглавление (central directory) с полной записью о каждом
// файле и смещением его локального заголовка. Читать нужно именно
// оглавление: локальные заголовки могут не содержать размеров (когда архив
// писался потоком) и вообще не обязаны быть согласованы с оглавлением.
//
// Оглавление находится по записи конца архива, которая лежит в последних
// байтах файла — но не обязательно в самых последних: за ней может идти
// комментарий длиной до 64 КБ, поэтому запись приходится искать.
//
// Ограничения исходного формата — 4 ГБ на файл и 65535 файлов — обходятся
// надстройкой ZIP64: поля, которые не вмещают значение, заполняются
// единицами, а настоящие значения лежат в дополнительном поле записи.

#pragma once

#include <cstdint>

namespace zorcrate::zip {

// Сигнатуры структур. Все начинаются с "PK" — инициалов Фила Каца.
constexpr uint32_t kLocalHeaderSignature       = 0x04034B50;  // PK\3\4
constexpr uint32_t kCentralHeaderSignature     = 0x02014B50;  // PK\1\2
constexpr uint32_t kEndOfCentralDirSignature   = 0x06054B50;  // PK\5\6
constexpr uint32_t kZip64EndOfCentralDirSig    = 0x06064B50;  // PK\6\6
constexpr uint32_t kZip64LocatorSignature      = 0x07064B50;  // PK\6\7
constexpr uint32_t kDataDescriptorSignature    = 0x08074B50;  // PK\7\8

// Размеры структур без полей переменной длины.
constexpr size_t kLocalHeaderSize     = 30;
constexpr size_t kCentralHeaderSize   = 46;
constexpr size_t kEndOfCentralDirSize = 22;
constexpr size_t kZip64EocdSize       = 56;
constexpr size_t kZip64LocatorSize    = 20;

// Комментарий архива ограничен 16 битами длины — на столько же может
// отстоять запись конца архива от конца файла.
constexpr size_t kMaxCommentSize = 65535;

// Значения-заполнители: поле не вмещает величину, настоящая лежит в
// дополнительном поле ZIP64.
constexpr uint16_t kUint16Max = 0xFFFF;
constexpr uint32_t kUint32Max = 0xFFFFFFFF;

// Методы сжатия.
namespace method {
enum : uint16_t {
  kStore         = 0,
  kShrink        = 1,
  kReduce1       = 2,
  kReduce2       = 3,
  kReduce3       = 4,
  kReduce4       = 5,
  kImplode       = 6,
  kDeflate       = 8,
  kDeflate64     = 9,   // расширенный вариант, встречается редко
  kDclImplode    = 10,
  kBzip2         = 12,
  kLzma          = 14,
  kIbmTerse      = 18,
  kIbmLz77       = 19,
  kZstdDeprecated = 20,  // ранняя нумерация zstd
  kZstd          = 93,
  kMp3           = 94,
  kXz            = 95,
  kJpeg          = 96,
  kWavPack       = 97,
  kPpmd          = 98,
  // Шифрование WinZip: настоящий метод указан в дополнительном поле.
  kAesEncrypted  = 99,
};
}  // namespace method

// Флаги записи.
namespace flag {
enum : uint16_t {
  kEncrypted         = 1 << 0,
  // Размеры и контрольная сумма лежат не в заголовке, а в описателе после
  // данных. Так пишут архив, когда размер заранее неизвестен.
  kDataDescriptor    = 1 << 3,
  kEnhancedDeflate   = 1 << 4,
  kPatchedData       = 1 << 5,
  kStrongEncryption  = 1 << 6,
  // Имя и комментарий записаны в UTF-8, а не в однобайтовой кодировке.
  kUtf8Names         = 1 << 11,
  // При усиленном шифровании значения в локальном заголовке скрыты.
  kMaskedValues      = 1 << 13,
};
}  // namespace flag

// Идентификаторы дополнительных полей.
namespace extra {
enum : uint16_t {
  kZip64            = 0x0001,  // размеры и смещения больше 4 ГБ
  kNtfs             = 0x000A,  // время с точностью 100 нс
  kUnixExtendedTime = 0x5455,  // время UTC в секундах ("UT")
  kInfoZipUnixOld   = 0x5855,
  kInfoZipUnixNew   = 0x7855,
  kInfoZipUnixUidGid = 0x7875,
  kUnicodePath      = 0x7075,  // имя в UTF-8 рядом с однобайтовым
  kUnicodeComment   = 0x6375,
  kAes              = 0x9901,  // параметры шифрования WinZip AES
};
}  // namespace extra

// Система, в которой создан архив: старший байт поля версии. Определяет,
// как читать внешние атрибуты.
namespace host_system {
enum : uint8_t {
  kMsDos   = 0,
  kUnix    = 3,
  kNtfs    = 10,
  kVfat    = 14,
  kOsx     = 19,
};
}  // namespace host_system

// Название метода для показа пользователю.
const char* MethodName(uint16_t method_id);

// Умеет ли библиотека распаковывать этот метод.
bool IsMethodSupported(uint16_t method_id);

}  // namespace zorcrate::zip
