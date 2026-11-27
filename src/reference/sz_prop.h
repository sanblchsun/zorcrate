// zorcrate_prop.h — работа с PROPVARIANT, через который 7z.dll отдаёт метаданные.
//
// Главное правило этого интерфейса: VT_EMPTY — не ошибка, а «свойство для
// данного формата не определено». Zip не знает о правах POSIX, ISO не хранит
// CRC. Поэтому у всех геттеров есть значение по умолчанию.

#pragma once

#include <windows.h>
#include <propidl.h>

#include <cstdint>
#include <string>
#include <vector>

namespace zorcrate {

// RAII-обёртка: PROPVARIANT требует PropVariantClear, иначе утекают BSTR.
class PropVariant {
 public:
  PropVariant() { PropVariantInit(&v_); }

  ~PropVariant() { Clear(); }

  PropVariant(const PropVariant&) = delete;
  PropVariant& operator=(const PropVariant&) = delete;

  PropVariant(PropVariant&& other) noexcept : v_(other.v_) {
    PropVariantInit(&other.v_);
  }

  void Clear() {
    if (v_.vt != VT_EMPTY) PropVariantClear(&v_);
    PropVariantInit(&v_);
  }

  // Передаётся в GetProperty / GetHandlerProperty2 как out-параметр.
  PROPVARIANT* Receive() {
    Clear();
    return &v_;
  }

  const PROPVARIANT& Raw() const { return v_; }
  VARTYPE Type() const { return v_.vt; }
  bool IsEmpty() const { return v_.vt == VT_EMPTY || v_.vt == VT_NULL; }

  // --- чтение -------------------------------------------------------------

  bool AsBool(bool fallback = false) const;

  // Принимает любой целочисленный вариант: формат может отдать размер как
  // VT_UI4, VT_UI8 или VT_UI2 — зависит от обработчика.
  uint64_t AsUInt64(uint64_t fallback = 0) const;
  uint32_t AsUInt32(uint32_t fallback = 0) const;

  std::wstring AsString(const std::wstring& fallback = std::wstring()) const;

  // false, если метки времени нет (ISO/zip без расширений, tar и т.п.).
  bool AsFileTime(FILETIME* out) const;

  // kClassID и kSignature приходят как BSTR с двоичными данными, а не текстом:
  // внутри могут быть нулевые байты, длина берётся из SysStringByteLen.
  std::vector<uint8_t> AsBinary() const;
  bool AsGuid(GUID* out) const;

 private:
  PROPVARIANT v_;
};

}  // namespace zorcrate
