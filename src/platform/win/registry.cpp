#include "platform/win/registry.h"

#include <shlobj.h>

#include "platform/win/fs.h"

namespace zorcrate::win {
namespace {

Status RegistryError(const char* what, HKEY root, const std::wstring& subkey,
                     LSTATUS code) {
  const char* branch = root == HKEY_LOCAL_MACHINE ? "HKLM\\" : "HKCU\\";
  std::string message = std::string(what) + " " + branch + WideToUtf8(subkey);
  if (code == ERROR_ACCESS_DENIED) {
    message += ": нет прав";
  } else {
    message += ": ошибка " + std::to_string(code);
  }
  return Fail(Error::kInternal, message);
}

}  // namespace

Status RegSetString(HKEY root, const std::wstring& subkey,
                    const wchar_t* name, const std::wstring& value) {
  HKEY key = nullptr;
  LSTATUS code =
      RegCreateKeyExW(root, subkey.c_str(), 0, nullptr,
                      REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key,
                      nullptr);
  if (code != ERROR_SUCCESS) {
    return RegistryError("не создан раздел", root, subkey, code);
  }

  const DWORD bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
  code = RegSetValueExW(key, name, 0, REG_SZ,
                        reinterpret_cast<const BYTE*>(value.c_str()), bytes);
  RegCloseKey(key);
  if (code != ERROR_SUCCESS) {
    return RegistryError("не записано значение в", root, subkey, code);
  }
  return Status::Ok();
}

Status RegSetString(const std::wstring& subkey, const wchar_t* name,
                    const std::wstring& value) {
  return RegSetString(HKEY_CURRENT_USER, subkey, name, value);
}

Status RegSetDword(HKEY root, const std::wstring& subkey, const wchar_t* name,
                   uint32_t value) {
  HKEY key = nullptr;
  LSTATUS code =
      RegCreateKeyExW(root, subkey.c_str(), 0, nullptr,
                      REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key,
                      nullptr);
  if (code != ERROR_SUCCESS) {
    return RegistryError("не создан раздел", root, subkey, code);
  }

  const DWORD stored = value;
  code = RegSetValueExW(key, name, 0, REG_DWORD,
                        reinterpret_cast<const BYTE*>(&stored),
                        sizeof(stored));
  RegCloseKey(key);
  if (code != ERROR_SUCCESS) {
    return RegistryError("не записано значение в", root, subkey, code);
  }
  return Status::Ok();
}

bool RegGetString(HKEY root, const std::wstring& subkey, const wchar_t* name,
                  std::wstring* out) {
  DWORD bytes = 0;
  if (RegGetValueW(root, subkey.c_str(), name, RRF_RT_REG_SZ, nullptr, nullptr,
                   &bytes) != ERROR_SUCCESS) {
    return false;
  }
  std::wstring buffer(bytes / sizeof(wchar_t) + 1, L'\0');
  if (RegGetValueW(root, subkey.c_str(), name, RRF_RT_REG_SZ, nullptr,
                   buffer.data(), &bytes) != ERROR_SUCCESS) {
    return false;
  }
  buffer.resize(wcslen(buffer.c_str()));
  if (out != nullptr) *out = buffer;
  return true;
}

bool RegGetDword(HKEY root, const std::wstring& subkey, const wchar_t* name,
                 uint32_t* out) {
  DWORD value = 0;
  DWORD bytes = sizeof(value);
  if (RegGetValueW(root, subkey.c_str(), name, RRF_RT_REG_DWORD, nullptr,
                   &value, &bytes) != ERROR_SUCCESS) {
    return false;
  }
  if (out != nullptr) *out = value;
  return true;
}

bool RegKeyExists(HKEY root, const std::wstring& subkey) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(root, subkey.c_str(), 0, KEY_READ, &key) !=
      ERROR_SUCCESS) {
    return false;
  }
  RegCloseKey(key);
  return true;
}

bool RegKeyExists(const std::wstring& subkey) {
  return RegKeyExists(HKEY_CURRENT_USER, subkey);
}

bool RegKeyIsEmpty(HKEY root, const std::wstring& subkey) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(root, subkey.c_str(), 0, KEY_READ, &key) !=
      ERROR_SUCCESS) {
    return true;   // раздела нет — считаем пустым
  }
  DWORD subkeys = 0;
  DWORD values = 0;
  const LSTATUS code =
      RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &subkeys, nullptr,
                       nullptr, &values, nullptr, nullptr, nullptr, nullptr);
  RegCloseKey(key);
  return code == ERROR_SUCCESS && subkeys == 0 && values == 0;
}

void RegDeleteEmptyKey(HKEY root, const std::wstring& subkey) {
  if (RegKeyIsEmpty(root, subkey)) {
    ZORCRATE_UNUSED_OK(RegDeleteKeyW(root, subkey.c_str()));
  }
}

void RegDeleteEmptyKey(const std::wstring& subkey) {
  RegDeleteEmptyKey(HKEY_CURRENT_USER, subkey);
}

void NotifyShellOfRegistryChange() {
  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST | SHCNF_FLUSH, nullptr,
                 nullptr);
}

}  // namespace zorcrate::win
