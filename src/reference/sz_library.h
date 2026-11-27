// zorcrate_library.h — загрузка 7z.dll и опрос поддерживаемых форматов.
//
// Список форматов не задан в коде: он запрашивается у библиотеки через
// GetNumberOfFormats/GetHandlerProperty2. Поэтому замена 7z.dll на более новую
// версию добавляет форматы без пересборки Zorcrate, а собранный список всегда
// совпадает с тем, что реально умеет движок на машине пользователя.

#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

#include "sz_abi.h"
#include "sz_com.h"

namespace zorcrate {

// Описание одного формата архива, как его сообщает движок.
struct FormatInfo {
  std::wstring name;                   // "7z", "zip", "Rar5", "Iso", "Cab"
  GUID clsid{};
  std::vector<std::wstring> extensions;  // в нижнем регистре, без точки
  bool can_update = false;               // можем ли создавать/изменять
  std::vector<std::vector<uint8_t>> signatures;
  uint32_t signature_offset = 0;
  uint32_t flags = 0;

  bool HasExtension(const std::wstring& ext_lower) const;
  // "zip, jar, xpi" — для вывода пользователю.
  std::wstring ExtensionList() const;
};

// Где искать 7z.dll, в порядке приоритета.
enum class DllSource {
  kNotLoaded,
  kExplicitPath,     // путь задан пользователем
  kNextToExe,        // поставляется вместе с Zorcrate — основной путь
  kRegistry,         // установленный 7-Zip
  kProgramFiles,
};

class Library {
 public:
  Library() = default;
  ~Library();

  Library(const Library&) = delete;
  Library& operator=(const Library&) = delete;

  // Ищет библиотеку по всем известным местам. При неудаче заполняет error
  // перечнем проверенных путей — это самая частая проблема у пользователя,
  // поэтому сообщение должно быть конкретным.
  bool Load(std::wstring* error);

  // Загружает строго указанный файл.
  bool LoadFrom(const std::wstring& dll_path, std::wstring* error);

  bool IsLoaded() const { return module_ != nullptr; }
  const std::wstring& dll_path() const { return dll_path_; }
  DllSource source() const { return source_; }

  // Версия файла 7z.dll, например "26.03". Пустая строка, если недоступна.
  const std::wstring& version() const { return version_; }

  const std::vector<FormatInfo>& formats() const { return formats_; }

  // Форматы, подходящие под расширение файла (их может быть несколько:
  // например .001 — и split, и возможный том другого формата).
  std::vector<const FormatInfo*> FindByExtension(const std::wstring& ext) const;

  // Форматы, чья сигнатура совпала с началом файла. Надёжнее расширения:
  // так открывается .zip, переименованный в .jar, и файл без расширения.
  std::vector<const FormatInfo*> FindBySignature(const uint8_t* data,
                                                 size_t size) const;

  const FormatInfo* FindByName(const std::wstring& name) const;

  // Создаёт обработчик формата. Возвращает HRESULT от 7z.dll как есть.
  HRESULT CreateInArchive(const GUID& clsid,
                          ComPtr<sz::IInArchive>* out) const;
  HRESULT CreateOutArchive(const GUID& clsid,
                           ComPtr<sz::IOutArchive>* out) const;

  // Ускоряет сжатие больших объёмов, требует права SeLockMemoryPrivilege.
  // Если прав нет, движок молча работает без них.
  void TryEnableLargePages() const;

 private:
  bool Bind(std::wstring* error);
  bool ReadFormats(std::wstring* error);
  void ReadVersion();
  void Unload();

  HMODULE module_ = nullptr;
  std::wstring dll_path_;
  std::wstring version_;
  DllSource source_ = DllSource::kNotLoaded;

  sz::CreateObjectFunc create_object_ = nullptr;
  sz::GetNumberOfFormatsFunc get_number_of_formats_ = nullptr;
  sz::GetHandlerProperty2Func get_handler_property2_ = nullptr;
  sz::SetLargePageModeFunc set_large_page_mode_ = nullptr;

  std::vector<FormatInfo> formats_;
};

// Приводит расширение к виду для сравнения: без точки, нижний регистр.
std::wstring NormalizeExtension(const std::wstring& ext);

// Расширение из имени файла ("a.part1.rar" -> "rar"). Пустое, если нет точки.
std::wstring ExtensionOf(const std::wstring& path);

}  // namespace zorcrate
