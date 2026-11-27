#include "sz_library.h"

#include "sz_prop.h"

#include <algorithm>
#include <cwctype>

namespace zorcrate {
namespace {

constexpr wchar_t kDllName[] = L"7z.dll";

std::wstring ToLower(std::wstring s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
  return s;
}

// Каталог, в котором лежит наш exe. Основной путь поиска движка: Zorcrate
// поставляется вместе с 7z.dll, чтобы работать как переносимая программа.
std::wstring ExeDirectory() {
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(),
                                       static_cast<DWORD>(buf.size()));
    if (n == 0) return std::wstring();
    if (n < buf.size()) {
      buf.resize(n);
      break;
    }
    buf.resize(buf.size() * 2);  // путь длиннее MAX_PATH
  }
  const size_t slash = buf.find_last_of(L"\\/");
  if (slash == std::wstring::npos) return std::wstring();
  return buf.substr(0, slash);
}

std::wstring JoinPath(const std::wstring& dir, const std::wstring& name) {
  if (dir.empty()) return name;
  if (dir.back() == L'\\' || dir.back() == L'/') return dir + name;
  return dir + L"\\" + name;
}

bool FileExists(const std::wstring& path) {
  const DWORD attrs = GetFileAttributesW(path.c_str());
  return attrs != INVALID_FILE_ATTRIBUTES &&
         (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

// Путь к установленному 7-Zip. Используется только как резервный вариант.
std::wstring RegistryInstallPath() {
  const struct {
    HKEY root;
    const wchar_t* value;
  } probes[] = {
      {HKEY_CURRENT_USER, L"Path64"},
      {HKEY_CURRENT_USER, L"Path"},
      {HKEY_LOCAL_MACHINE, L"Path64"},
      {HKEY_LOCAL_MACHINE, L"Path"},
  };

  for (const auto& probe : probes) {
    wchar_t buf[MAX_PATH] = {};
    DWORD size = sizeof(buf);
    const LSTATUS st =
        RegGetValueW(probe.root, L"SOFTWARE\\7-Zip", probe.value,
                     RRF_RT_REG_SZ, nullptr, buf, &size);
    if (st == ERROR_SUCCESS && buf[0] != L'\0') {
      const std::wstring dll = JoinPath(buf, kDllName);
      if (FileExists(dll)) return dll;
    }
  }
  return std::wstring();
}

// Расширения приходят одной строкой через пробел: "zip jar xpi odt".
std::vector<std::wstring> SplitExtensions(const std::wstring& packed) {
  std::vector<std::wstring> out;
  size_t i = 0;
  while (i < packed.size()) {
    while (i < packed.size() && packed[i] == L' ') ++i;
    const size_t start = i;
    while (i < packed.size() && packed[i] != L' ') ++i;
    if (i > start) out.push_back(ToLower(packed.substr(start, i - start)));
  }
  return out;
}

// Несколько сигнатур хранятся подряд, каждая с ведущим байтом длины.
std::vector<std::vector<uint8_t>> SplitMultiSignature(
    const std::vector<uint8_t>& packed) {
  std::vector<std::vector<uint8_t>> out;
  size_t i = 0;
  while (i < packed.size()) {
    const size_t len = packed[i];
    ++i;
    // Повреждённая или неожиданная разметка — прекращаем, но сохраняем то,
    // что уже разобрали: сигнатуры нужны лишь для подсказки формата.
    if (len == 0 || i + len > packed.size()) break;
    out.emplace_back(packed.begin() + static_cast<ptrdiff_t>(i),
                     packed.begin() + static_cast<ptrdiff_t>(i + len));
    i += len;
  }
  return out;
}

}  // namespace

// --------------------------------------------------------------------------
// FormatInfo
// --------------------------------------------------------------------------

bool FormatInfo::HasExtension(const std::wstring& ext_lower) const {
  return std::find(extensions.begin(), extensions.end(), ext_lower) !=
         extensions.end();
}

std::wstring FormatInfo::ExtensionList() const {
  std::wstring out;
  for (const auto& ext : extensions) {
    if (!out.empty()) out += L", ";
    out += ext;
  }
  return out;
}

// --------------------------------------------------------------------------
// Library
// --------------------------------------------------------------------------

Library::~Library() { Unload(); }

void Library::Unload() {
  // Обработчики, созданные из этой библиотеки, должны быть уже освобождены:
  // выгрузка модуля с живыми объектами означала бы вызовы по мёртвому коду.
  formats_.clear();
  create_object_ = nullptr;
  get_number_of_formats_ = nullptr;
  get_handler_property2_ = nullptr;
  set_large_page_mode_ = nullptr;
  if (module_) {
    FreeLibrary(module_);
    module_ = nullptr;
  }
  dll_path_.clear();
  version_.clear();
  source_ = DllSource::kNotLoaded;
}

bool Library::Load(std::wstring* error) {
  struct Candidate {
    std::wstring path;
    DllSource source;
  };

  std::vector<Candidate> candidates;

  const std::wstring exe_dir = ExeDirectory();
  if (!exe_dir.empty()) {
    candidates.push_back({JoinPath(exe_dir, kDllName), DllSource::kNextToExe});
    // Раскладка для сборок, где движок держат в подкаталоге.
    candidates.push_back(
        {JoinPath(JoinPath(exe_dir, L"runtime"), kDllName),
         DllSource::kNextToExe});
  }

  const std::wstring registry = RegistryInstallPath();
  if (!registry.empty()) {
    candidates.push_back({registry, DllSource::kRegistry});
  }

  for (const wchar_t* env : {L"ProgramFiles", L"ProgramFiles(x86)"}) {
    wchar_t buf[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(env, buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
      candidates.push_back(
          {JoinPath(JoinPath(buf, L"7-Zip"), kDllName),
           DllSource::kProgramFiles});
    }
  }

  std::wstring tried;
  for (const auto& candidate : candidates) {
    if (!FileExists(candidate.path)) {
      tried += L"\n  " + candidate.path + L"  — файл не найден";
      continue;
    }
    std::wstring local_error;
    if (LoadFrom(candidate.path, &local_error)) {
      source_ = candidate.source;
      return true;
    }
    tried += L"\n  " + candidate.path + L"  — " + local_error;
  }

  if (error) {
    *error = L"не удалось загрузить движок архивов 7z.dll. Проверены пути:" +
             tried +
             L"\n\nПоложите 7z.dll рядом с zorcrate.exe либо укажите путь "
             L"параметром --engine.";
  }
  return false;
}

bool Library::LoadFrom(const std::wstring& dll_path, std::wstring* error) {
  Unload();

  if (!FileExists(dll_path)) {
    if (error) *error = L"файл не найден";
    return false;
  }

  // Полный путь + ALTERED_SEARCH_PATH: иначе зависимости библиотеки искались
  // бы в текущем каталоге, что позволяет подменить DLL через рабочий каталог.
  module_ = LoadLibraryExW(dll_path.c_str(), nullptr,
                           LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!module_) {
    const DWORD code = GetLastError();
    if (error) {
      *error = L"ошибка загрузки, код " + std::to_wstring(code);
      if (code == ERROR_BAD_EXE_FORMAT) {
        *error += L" (разрядность библиотеки не совпадает с разрядностью Zorcrate)";
      }
    }
    return false;
  }

  dll_path_ = dll_path;
  source_ = DllSource::kExplicitPath;

  if (!Bind(error) || !ReadFormats(error)) {
    Unload();
    return false;
  }

  ReadVersion();
  return true;
}

bool Library::Bind(std::wstring* error) {
  create_object_ = reinterpret_cast<sz::CreateObjectFunc>(
      reinterpret_cast<void*>(GetProcAddress(module_, "CreateObject")));
  get_number_of_formats_ = reinterpret_cast<sz::GetNumberOfFormatsFunc>(
      reinterpret_cast<void*>(GetProcAddress(module_, "GetNumberOfFormats")));
  get_handler_property2_ = reinterpret_cast<sz::GetHandlerProperty2Func>(
      reinterpret_cast<void*>(GetProcAddress(module_, "GetHandlerProperty2")));
  // Необязательная функция: её отсутствие не повод отказываться от движка.
  set_large_page_mode_ = reinterpret_cast<sz::SetLargePageModeFunc>(
      reinterpret_cast<void*>(GetProcAddress(module_, "SetLargePageMode")));

  if (!create_object_ || !get_number_of_formats_ || !get_handler_property2_) {
    if (error) {
      *error =
          L"это не библиотека движка 7-Zip: в ней нет нужных функций "
          L"(CreateObject, GetNumberOfFormats, GetHandlerProperty2)";
    }
    return false;
  }
  return true;
}

bool Library::ReadFormats(std::wstring* error) {
  sz::UInt32 count = 0;
  if (get_number_of_formats_(&count) != S_OK) {
    if (error) *error = L"движок не сообщил список форматов";
    return false;
  }

  formats_.clear();
  formats_.reserve(count);

  for (sz::UInt32 i = 0; i < count; ++i) {
    FormatInfo info;

    // Без CLSID обработчик бесполезен — такой формат пропускаем.
    PropVariant clsid_prop;
    if (get_handler_property2_(i, sz::handler_prop::kClassID,
                               clsid_prop.Receive()) != S_OK ||
        !clsid_prop.AsGuid(&info.clsid)) {
      continue;
    }

    PropVariant name_prop;
    if (get_handler_property2_(i, sz::handler_prop::kName,
                               name_prop.Receive()) == S_OK) {
      info.name = name_prop.AsString();
    }

    PropVariant ext_prop;
    if (get_handler_property2_(i, sz::handler_prop::kExtension,
                               ext_prop.Receive()) == S_OK) {
      info.extensions = SplitExtensions(ext_prop.AsString());
    }

    PropVariant update_prop;
    if (get_handler_property2_(i, sz::handler_prop::kUpdate,
                               update_prop.Receive()) == S_OK) {
      info.can_update = update_prop.AsBool();
    }

    PropVariant flags_prop;
    if (get_handler_property2_(i, sz::handler_prop::kFlags,
                               flags_prop.Receive()) == S_OK) {
      info.flags = flags_prop.AsUInt32();
    }

    PropVariant offset_prop;
    if (get_handler_property2_(i, sz::handler_prop::kSignatureOffset,
                               offset_prop.Receive()) == S_OK) {
      info.signature_offset = offset_prop.AsUInt32();
    }

    // Формат объявляет либо одну сигнатуру, либо набор — но не оба свойства.
    PropVariant sig_prop;
    if (get_handler_property2_(i, sz::handler_prop::kSignature,
                               sig_prop.Receive()) == S_OK) {
      auto sig = sig_prop.AsBinary();
      if (!sig.empty()) info.signatures.push_back(std::move(sig));
    }

    PropVariant multi_prop;
    if (get_handler_property2_(i, sz::handler_prop::kMultiSignature,
                               multi_prop.Receive()) == S_OK) {
      auto packed = multi_prop.AsBinary();
      if (!packed.empty()) {
        for (auto& sig : SplitMultiSignature(packed)) {
          info.signatures.push_back(std::move(sig));
        }
      }
    }

    formats_.push_back(std::move(info));
  }

  if (formats_.empty()) {
    if (error) *error = L"движок не предоставил ни одного формата";
    return false;
  }
  return true;
}

void Library::ReadVersion() {
  DWORD handle = 0;
  const DWORD size = GetFileVersionInfoSizeW(dll_path_.c_str(), &handle);
  if (size == 0) return;

  std::vector<uint8_t> buf(size);
  if (!GetFileVersionInfoW(dll_path_.c_str(), handle, size, buf.data())) return;

  VS_FIXEDFILEINFO* fixed = nullptr;
  UINT fixed_size = 0;
  if (!VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&fixed),
                      &fixed_size) ||
      fixed == nullptr || fixed_size < sizeof(VS_FIXEDFILEINFO)) {
    return;
  }

  // 7-Zip пишет версию как 26.3.0.0, показываем привычные "26.03".
  const unsigned major = HIWORD(fixed->dwFileVersionMS);
  const unsigned minor = LOWORD(fixed->dwFileVersionMS);
  version_ = std::to_wstring(major) + L"." +
             (minor < 10 ? L"0" : L"") + std::to_wstring(minor);
}

std::vector<const FormatInfo*> Library::FindByExtension(
    const std::wstring& ext) const {
  const std::wstring needle = NormalizeExtension(ext);
  std::vector<const FormatInfo*> out;
  if (needle.empty()) return out;
  for (const auto& format : formats_) {
    if (format.HasExtension(needle)) out.push_back(&format);
  }
  return out;
}

std::vector<const FormatInfo*> Library::FindBySignature(const uint8_t* data,
                                                        size_t size) const {
  std::vector<const FormatInfo*> out;
  if (data == nullptr || size == 0) return out;

  for (const auto& format : formats_) {
    for (const auto& sig : format.signatures) {
      const size_t offset = format.signature_offset;
      if (offset + sig.size() > size) continue;
      if (std::equal(sig.begin(), sig.end(), data + offset)) {
        out.push_back(&format);
        break;  // одного совпадения достаточно
      }
    }
  }
  return out;
}

const FormatInfo* Library::FindByName(const std::wstring& name) const {
  const std::wstring needle = ToLower(name);
  for (const auto& format : formats_) {
    if (ToLower(format.name) == needle) return &format;
  }
  return nullptr;
}

HRESULT Library::CreateInArchive(const GUID& clsid,
                                 ComPtr<sz::IInArchive>* out) const {
  if (!out) return E_POINTER;
  if (!create_object_) return E_FAIL;
  return create_object_(&clsid, &sz::iid::kInArchive, out->ReceiveVoid());
}

HRESULT Library::CreateOutArchive(const GUID& clsid,
                                  ComPtr<sz::IOutArchive>* out) const {
  if (!out) return E_POINTER;
  if (!create_object_) return E_FAIL;
  return create_object_(&clsid, &sz::iid::kOutArchive, out->ReceiveVoid());
}

void Library::TryEnableLargePages() const {
  if (set_large_page_mode_) set_large_page_mode_();
}

// --------------------------------------------------------------------------

std::wstring NormalizeExtension(const std::wstring& ext) {
  std::wstring out = ext;
  if (!out.empty() && out.front() == L'.') out.erase(0, 1);
  return ToLower(out);
}

std::wstring ExtensionOf(const std::wstring& path) {
  const size_t slash = path.find_last_of(L"\\/");
  const size_t start = (slash == std::wstring::npos) ? 0 : slash + 1;
  const size_t dot = path.find_last_of(L'.');
  if (dot == std::wstring::npos || dot < start || dot + 1 >= path.size()) {
    return std::wstring();
  }
  return ToLower(path.substr(dot + 1));
}

}  // namespace zorcrate
