#include "sz_prop.h"

#include <cstring>

namespace zorcrate {

bool PropVariant::AsBool(bool fallback) const {
  switch (v_.vt) {
    case VT_BOOL:
      return v_.boolVal != VARIANT_FALSE;
    case VT_EMPTY:
    case VT_NULL:
      return fallback;
    default:
      // Некоторые обработчики отдают флаги числом.
      return AsUInt64(fallback ? 1 : 0) != 0;
  }
}

uint64_t PropVariant::AsUInt64(uint64_t fallback) const {
  switch (v_.vt) {
    case VT_UI1:  return v_.bVal;
    case VT_UI2:  return v_.uiVal;
    case VT_UI4:  return v_.ulVal;
    case VT_UINT: return v_.uintVal;
    case VT_UI8:  return v_.uhVal.QuadPart;
    case VT_I1:   return static_cast<uint64_t>(v_.cVal);
    case VT_I2:   return static_cast<uint64_t>(v_.iVal);
    case VT_I4:   return static_cast<uint64_t>(v_.lVal);
    case VT_INT:  return static_cast<uint64_t>(v_.intVal);
    case VT_I8:   return static_cast<uint64_t>(v_.hVal.QuadPart);
    default:      return fallback;
  }
}

uint32_t PropVariant::AsUInt32(uint32_t fallback) const {
  return static_cast<uint32_t>(AsUInt64(fallback));
}

std::wstring PropVariant::AsString(const std::wstring& fallback) const {
  if (v_.vt != VT_BSTR || v_.bstrVal == nullptr) return fallback;
  // Путь внутри архива может содержать что угодно, кроме нуля, но длину всё
  // равно берём явную, а не по первому нулевому символу.
  const UINT chars = SysStringLen(v_.bstrVal);
  return std::wstring(v_.bstrVal, chars);
}

bool PropVariant::AsFileTime(FILETIME* out) const {
  if (v_.vt != VT_FILETIME) return false;
  // Нулевая метка означает «времени нет», её нельзя показывать как 1601 год.
  if (v_.filetime.dwLowDateTime == 0 && v_.filetime.dwHighDateTime == 0) {
    return false;
  }
  if (out) *out = v_.filetime;
  return true;
}

std::vector<uint8_t> PropVariant::AsBinary() const {
  if (v_.vt != VT_BSTR || v_.bstrVal == nullptr) return {};
  const UINT bytes = SysStringByteLen(v_.bstrVal);
  const auto* begin = reinterpret_cast<const uint8_t*>(v_.bstrVal);
  return std::vector<uint8_t>(begin, begin + bytes);
}

bool PropVariant::AsGuid(GUID* out) const {
  if (v_.vt != VT_BSTR || v_.bstrVal == nullptr) return false;
  if (SysStringByteLen(v_.bstrVal) != sizeof(GUID)) return false;
  if (out) std::memcpy(out, v_.bstrVal, sizeof(GUID));
  return true;
}

}  // namespace zorcrate
