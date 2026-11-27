// sz_abi.h — ABI-контракт публичного COM-интерфейса 7z.dll.
//
// Этот файл не содержит кода 7-Zip. Здесь объявлены только разметка таблиц
// виртуальных методов, идентификаторы интерфейсов и числовые константы,
// необходимые для вызова библиотеки через её документированный интерфейс.
// Сам движок загружается динамически (см. core/zorcrate_library.h).
//
// Соответствует интерфейсу 7-Zip 9.20 .. 26.x. Интерфейс стабилен: Игорь
// Павлов добавляет новые методы отдельными интерфейсами, не меняя старые.

#pragma once

#include <windows.h>
#include <unknwn.h>
#include <propidl.h>
#include <oleauto.h>

#include <cstdint>

namespace sz {

// Имена типов из документации 7-Zip — чтобы сигнатуры читались один в один.
using Byte   = unsigned char;
using Int32  = int32_t;
using UInt32 = uint32_t;
using Int64  = int64_t;
using UInt64 = uint64_t;

// --------------------------------------------------------------------------
// Идентификаторы интерфейсов
//
// Все IID 7-Zip укладываются в одну схему:
//     23170F69-40C1-278A-0000-00<группа>00<номер>0000
// --------------------------------------------------------------------------

constexpr GUID MakeIid(Byte group, Byte sub) {
  return GUID{0x23170F69, 0x40C1, 0x278A, {0, 0, 0, group, 0, sub, 0, 0}};
}

// CLSID обработчиков форматов строятся по схеме MakeIid(0x10, formatId), но мы
// их не предполагаем: идентификатор каждого формата запрашивается у библиотеки
// через GetHandlerProperty2(kClassID). Так набор форматов определяется самой
// установленной 7z.dll, а не нашими догадками.

namespace iid {
inline constexpr GUID kProgress                   = MakeIid(0x00, 0x05);

inline constexpr GUID kSequentialInStream         = MakeIid(0x03, 0x01);
inline constexpr GUID kSequentialOutStream        = MakeIid(0x03, 0x02);
inline constexpr GUID kInStream                   = MakeIid(0x03, 0x03);
inline constexpr GUID kOutStream                  = MakeIid(0x03, 0x04);
inline constexpr GUID kStreamGetSize              = MakeIid(0x03, 0x06);

inline constexpr GUID kCryptoGetTextPassword      = MakeIid(0x05, 0x10);
inline constexpr GUID kCryptoGetTextPassword2     = MakeIid(0x05, 0x11);

inline constexpr GUID kSetProperties              = MakeIid(0x06, 0x03);
inline constexpr GUID kArchiveOpenCallback        = MakeIid(0x06, 0x10);
inline constexpr GUID kArchiveExtractCallback     = MakeIid(0x06, 0x20);
inline constexpr GUID kArchiveOpenVolumeCallback  = MakeIid(0x06, 0x30);
inline constexpr GUID kInArchiveGetStream         = MakeIid(0x06, 0x40);
inline constexpr GUID kArchiveOpenSetSubArchiveName = MakeIid(0x06, 0x50);
inline constexpr GUID kInArchive                  = MakeIid(0x06, 0x60);
inline constexpr GUID kArchiveUpdateCallback      = MakeIid(0x06, 0x80);
inline constexpr GUID kArchiveUpdateCallback2     = MakeIid(0x06, 0x82);
inline constexpr GUID kOutArchive                 = MakeIid(0x06, 0xA0);
}  // namespace iid

// --------------------------------------------------------------------------
// Потоки
// --------------------------------------------------------------------------

struct ISequentialInStream : public IUnknown {
  // Чтение может быть частичным. Читать нужно в цикле, пока не наберётся
  // требуемый объём; *processedSize == 0 означает конец потока.
  virtual HRESULT STDMETHODCALLTYPE Read(void* data, UInt32 size,
                                         UInt32* processedSize) = 0;
};

struct ISequentialOutStream : public IUnknown {
  // Запись может быть частичной, но при size != 0 обязана записать >= 1 байта.
  virtual HRESULT STDMETHODCALLTYPE Write(const void* data, UInt32 size,
                                          UInt32* processedSize) = 0;
};

struct IInStream : public ISequentialInStream {
  // seekOrigin: STREAM_SEEK_SET / _CUR / _END. Выход за конец потока разрешён,
  // выход перед началом — ошибка.
  virtual HRESULT STDMETHODCALLTYPE Seek(Int64 offset, UInt32 seekOrigin,
                                         UInt64* newPosition) = 0;
};

struct IOutStream : public ISequentialOutStream {
  virtual HRESULT STDMETHODCALLTYPE Seek(Int64 offset, UInt32 seekOrigin,
                                         UInt64* newPosition) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetSize(UInt64 newSize) = 0;
};

struct IStreamGetSize : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE GetSize(UInt64* size) = 0;
};

// --------------------------------------------------------------------------
// Пароли
// --------------------------------------------------------------------------

struct ICryptoGetTextPassword : public IUnknown {
  // Вызывающая сторона обязана освободить строку через SysFreeString.
  virtual HRESULT STDMETHODCALLTYPE CryptoGetTextPassword(BSTR* password) = 0;
};

struct ICryptoGetTextPassword2 : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE CryptoGetTextPassword2(
      Int32* passwordIsDefined, BSTR* password) = 0;
};

// --------------------------------------------------------------------------
// Прогресс
// --------------------------------------------------------------------------

struct IProgress : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE SetTotal(UInt64 total) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetCompleted(const UInt64* completeValue) = 0;
};

// --------------------------------------------------------------------------
// Обратные вызовы при открытии
// --------------------------------------------------------------------------

struct IArchiveOpenCallback : public IUnknown {
  // Указатели могут быть NULL — значение просто неизвестно.
  virtual HRESULT STDMETHODCALLTYPE SetTotal(const UInt64* files,
                                             const UInt64* bytes) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetCompleted(const UInt64* files,
                                                 const UInt64* bytes) = 0;
};

// Нужен для многотомных архивов: движок просит следующий том по имени.
struct IArchiveOpenVolumeCallback : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE GetProperty(PROPID propID,
                                                PROPVARIANT* value) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetStream(const wchar_t* name,
                                              IInStream** inStream) = 0;
};

struct IArchiveOpenSetSubArchiveName : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE SetSubArchiveName(const wchar_t* name) = 0;
};

// --------------------------------------------------------------------------
// Распаковка
// --------------------------------------------------------------------------

struct IArchiveExtractCallback : public IProgress {
  // Вернуть *outStream == NULL, чтобы пропустить элемент.
  virtual HRESULT STDMETHODCALLTYPE GetStream(UInt32 index,
                                              ISequentialOutStream** outStream,
                                              Int32 askExtractMode) = 0;
  virtual HRESULT STDMETHODCALLTYPE PrepareOperation(Int32 askExtractMode) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetOperationResult(Int32 opRes) = 0;
};

// --------------------------------------------------------------------------
// Чтение архива
// --------------------------------------------------------------------------

struct IInArchive : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE Open(IInStream* stream,
                                         const UInt64* maxCheckStartPosition,
                                         IArchiveOpenCallback* openCallback) = 0;
  virtual HRESULT STDMETHODCALLTYPE Close() = 0;
  virtual HRESULT STDMETHODCALLTYPE GetNumberOfItems(UInt32* numItems) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetProperty(UInt32 index, PROPID propID,
                                                PROPVARIANT* value) = 0;
  // indices == NULL означает «все элементы». testMode != 0 — только проверка.
  virtual HRESULT STDMETHODCALLTYPE Extract(
      const UInt32* indices, UInt32 numItems, Int32 testMode,
      IArchiveExtractCallback* extractCallback) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetArchiveProperty(PROPID propID,
                                                       PROPVARIANT* value) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetNumberOfProperties(UInt32* numProps) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetPropertyInfo(UInt32 index, BSTR* name,
                                                    PROPID* propID,
                                                    VARTYPE* varType) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetNumberOfArchiveProperties(
      UInt32* numProps) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetArchivePropertyInfo(
      UInt32 index, BSTR* name, PROPID* propID, VARTYPE* varType) = 0;
};

struct IInArchiveGetStream : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE GetStream(UInt32 index,
                                              ISequentialInStream** stream) = 0;
};

// --------------------------------------------------------------------------
// Создание и изменение архива
// --------------------------------------------------------------------------

struct IArchiveUpdateCallback : public IProgress {
  // newData/newProps: 1 — брать с диска, 0 — копировать из старого архива
  // (тогда indexInArchive указывает на исходный элемент).
  virtual HRESULT STDMETHODCALLTYPE GetUpdateItemInfo(
      UInt32 index, Int32* newData, Int32* newProps,
      UInt32* indexInArchive) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetProperty(UInt32 index, PROPID propID,
                                                PROPVARIANT* value) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetStream(UInt32 index,
                                              ISequentialInStream** inStream) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetOperationResult(Int32 operationResult) = 0;
};

// Многотомная запись: вернуть размер тома и поток под него.
struct IArchiveUpdateCallback2 : public IArchiveUpdateCallback {
  virtual HRESULT STDMETHODCALLTYPE GetVolumeSize(UInt32 index,
                                                  UInt64* size) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetVolumeStream(
      UInt32 index, ISequentialOutStream** volumeStream) = 0;
};

struct IOutArchive : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE UpdateItems(
      ISequentialOutStream* outStream, UInt32 numItems,
      IArchiveUpdateCallback* updateCallback) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetFileTimeType(UInt32* type) = 0;
};

// Параметры сжатия: "x" => уровень, "m" => метод, "mt" => потоки и т.д.
struct ISetProperties : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE SetProperties(
      const wchar_t* const* names, const PROPVARIANT* values,
      UInt32 numProps) = 0;
};

// --------------------------------------------------------------------------
// Константы
// --------------------------------------------------------------------------

// Свойства элементов и архивов (PROPID).
enum PropId : PROPID {
  kpidNoProperty = 0,
  kpidMainSubfile,
  kpidHandlerItemIndex,
  kpidPath,
  kpidName,
  kpidExtension,
  kpidIsDir,
  kpidSize,
  kpidPackSize,
  kpidAttrib,
  kpidCTime,
  kpidATime,
  kpidMTime,
  kpidSolid,
  kpidCommented,
  kpidEncrypted,
  kpidSplitBefore,
  kpidSplitAfter,
  kpidDictionarySize,
  kpidCRC,
  kpidType,
  kpidIsAnti,
  kpidMethod,
  kpidHostOS,
  kpidFileSystem,
  kpidUser,
  kpidGroup,
  kpidBlock,
  kpidComment,
  kpidPosition,
  kpidPrefix,
  kpidNumSubDirs,
  kpidNumSubFiles,
  kpidUnpackVer,
  kpidVolume,
  kpidIsVolume,
  kpidOffset,
  kpidLinks,
  kpidNumBlocks,
  kpidNumVolumes,
  kpidTimeType,
  kpidBit64,
  kpidBigEndian,
  kpidCpu,
  kpidPhySize,
  kpidHeadersSize,
  kpidChecksum,
  kpidCharacts,
  kpidVa,
  kpidId,
  kpidShortName,
  kpidCreatorApp,
  kpidSectorSize,
  kpidPosixAttrib,
  kpidSymLink,
  kpidError,
  kpidTotalSize,
  kpidFreeSpace,
  kpidClusterSize,
  kpidVolumeName,
  kpidLocalName,
  kpidProvider,
  kpidNtSecure,
  kpidIsAltStream,
  kpidIsAux,
  kpidIsDeleted,
  kpidIsTree,
  kpidSha1,
  kpidSha256,
  kpidErrorType,
  kpidNumErrors,
  kpidErrorFlags,
  kpidWarningFlags,
  kpidWarning,
  kpidNumStreams,
  kpidNumAltStreams,
  kpidAltStreamsSize,
  kpidVirtualSize,
  kpidUnpackSize,
  kpidTotalPhySize,
  kpidVolumeIndex,
  kpidSubType,
  kpidShortComment,
  kpidCodePage,
  kpidIsNotArcType,
  kpidPhySizeCantBeDetected,
  kpidZerosTailIsAllowed,
  kpidTailSize,
  kpidEmbeddedStubSize,
  kpidNtReparse,
  kpidHardLink,
  kpidINode,
  kpidStreamId,
  kpidReadOnly,
  kpidOutName,
  kpidCopyLink,
  kpidArcFileName,
  kpidIsHash,
  kpidChangeTime,
  kpidUserId,
  kpidGroupId,
  kpidDeviceMajor,
  kpidDeviceMinor,
  kpidDevMajor,
  kpidDevMinor,

  kpidUserDefined = 0x10000,
};

// Свойства обработчика формата, GetHandlerProperty2.
namespace handler_prop {
enum : PROPID {
  kName = 0,         // VT_BSTR  — "7z", "zip", "Rar5", "Iso", ...
  kClassID,          // VT_BSTR  — GUID обработчика в виде двоичных данных
  kExtension,        // VT_BSTR  — "zip jar xpi", расширения через пробел
  kAddExtension,     // VT_BSTR
  kUpdate,           // VT_BOOL  — умеет ли формат создавать/изменять архивы
  kKeepName,         // VT_BOOL
  kSignature,        // VT_BSTR  — сигнатура в виде двоичных данных
  kMultiSignature,   // VT_BSTR  — несколько сигнатур подряд, с префиксом длины
  kSignatureOffset,  // VT_UI4
  kAltStreams,       // VT_BOOL
  kNtSecure,         // VT_BOOL
  kFlags,            // VT_UI4
  kTimeFlags,        // VT_UI4
};
}  // namespace handler_prop

// Режим, запрашиваемый у IArchiveExtractCallback::GetStream.
namespace ask_mode {
enum : Int32 {
  kExtract = 0,
  kTest,
  kSkip,
  kReadExternal,
};
}  // namespace ask_mode

// Результат операции над элементом, SetOperationResult.
namespace op_result {
enum : Int32 {
  kOK = 0,
  kUnsupportedMethod,
  kDataError,
  kCRCError,
  kUnavailable,
  kUnexpectedEnd,
  kDataAfterEnd,
  kIsNotArc,
  kHeadersError,
  kWrongPassword,
};
}  // namespace op_result

// Флаги kpidErrorFlags.
namespace error_flags {
enum : UInt32 {
  kIsNotArc              = 1u << 0,
  kHeadersError          = 1u << 1,
  kEncryptedHeadersError = 1u << 2,
  kUnavailableStart      = 1u << 3,
  kUnconfirmedStart      = 1u << 4,
  kUnexpectedEnd         = 1u << 5,
  kDataAfterEnd          = 1u << 6,
  kUnsupportedMethod     = 1u << 7,
  kUnsupportedFeature    = 1u << 8,
  kDataError             = 1u << 9,
  kCrcError              = 1u << 10,
};
}  // namespace error_flags

// --------------------------------------------------------------------------
// Экспортируемые функции 7z.dll
// --------------------------------------------------------------------------

using CreateObjectFunc = HRESULT(WINAPI*)(const GUID* clsid, const GUID* iid,
                                          void** outObject);
using GetNumberOfFormatsFunc = HRESULT(WINAPI*)(UInt32* numFormats);
using GetHandlerProperty2Func = HRESULT(WINAPI*)(UInt32 formatIndex,
                                                 PROPID propID,
                                                 PROPVARIANT* value);
using GetNumberOfMethodsFunc = HRESULT(WINAPI*)(UInt32* numMethods);
using GetMethodPropertyFunc = HRESULT(WINAPI*)(UInt32 index, PROPID propID,
                                               PROPVARIANT* value);
using SetLargePageModeFunc = HRESULT(WINAPI*)();

}  // namespace sz
