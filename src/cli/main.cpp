// main.cpp — консольный интерфейс Zor.
//
// На этом этапе реализованы команды диагностики движка. Работа с архивами
// (list / extract / add / test) добавляется следующими шагами поверх ядра.

#include <windows.h>

#include <string>
#include <vector>

#include "core/zor_console.h"
#include "core/zor_library.h"

namespace {

constexpr wchar_t kVersion[] = L"0.1.0";

void PrintUsage() {
  auto& out = zor::Console::Out();
  out.Line(L"Zor " + std::wstring(kVersion) + L" — архиватор для Windows");
  out.Line();
  out.Line(L"Использование:");
  out.Line(L"  zor <команда> [параметры]");
  out.Line();
  out.Line(L"Команды:");
  out.Line(L"  formats            список поддерживаемых форматов");
  out.Line(L"  engine             сведения о подключённом движке");
  out.Line(L"  version            версия Zor");
  out.Line(L"  help               эта справка");
  out.Line();
  out.Line(L"Общие параметры:");
  out.Line(L"  --engine <путь>    использовать указанный 7z.dll");
  out.Line();
  out.Line(L"Параметры команды formats:");
  out.Line(L"  --signatures       показать сигнатуры форматов");
  out.Line(L"  --writable         только форматы, доступные для записи");
}

std::wstring FormatHex(const std::vector<uint8_t>& data) {
  static const wchar_t kDigits[] = L"0123456789ABCDEF";
  std::wstring out;
  out.reserve(data.size() * 3);
  for (size_t i = 0; i < data.size(); ++i) {
    if (i != 0) out += L' ';
    out += kDigits[data[i] >> 4];
    out += kDigits[data[i] & 0x0F];
  }
  return out;
}

// Печатаемое представление сигнатуры: по нему сразу видно "PK", "7z", "MSCF".
std::wstring FormatAscii(const std::vector<uint8_t>& data) {
  std::wstring out;
  for (const uint8_t byte : data) {
    out += (byte >= 0x20 && byte < 0x7F) ? static_cast<wchar_t>(byte) : L'.';
  }
  return out;
}

std::wstring PadRight(const std::wstring& text, size_t width) {
  if (text.size() >= width) return text;
  return text + std::wstring(width - text.size(), L' ');
}

std::wstring DescribeSource(zor::DllSource source) {
  switch (source) {
    case zor::DllSource::kExplicitPath: return L"указан параметром --engine";
    case zor::DllSource::kNextToExe:    return L"рядом с zor.exe";
    case zor::DllSource::kRegistry:     return L"установленный 7-Zip (реестр)";
    case zor::DllSource::kProgramFiles: return L"установленный 7-Zip (Program Files)";
    case zor::DllSource::kNotLoaded:    return L"не загружен";
  }
  return L"неизвестно";
}

int CommandEngine(const zor::Library& lib) {
  auto& out = zor::Console::Out();
  out.Line(L"Движок:   " + lib.dll_path());
  out.Line(L"Версия:   " +
           (lib.version().empty() ? L"неизвестна" : lib.version()));
  out.Line(L"Источник: " + DescribeSource(lib.source()));

  size_t writable = 0;
  for (const auto& format : lib.formats()) {
    if (format.can_update) ++writable;
  }
  out.Line(L"Форматов: " + std::to_wstring(lib.formats().size()) +
           L" (из них для записи: " + std::to_wstring(writable) + L")");
  return 0;
}

int CommandFormats(const zor::Library& lib, bool show_signatures,
                   bool writable_only) {
  auto& out = zor::Console::Out();

  out.Line(PadRight(L"ФОРМАТ", 16) + PadRight(L"РЕЖИМ", 8) + L"РАСШИРЕНИЯ");
  out.Line(std::wstring(72, L'-'));

  size_t shown = 0;
  for (const auto& format : lib.formats()) {
    if (writable_only && !format.can_update) continue;
    ++shown;

    // Для пользователя важно именно это различие: RAR, ISO и CAB читаются,
    // но не создаются — у RAR это ещё и требование лицензии.
    const std::wstring mode = format.can_update ? L"чт/зап" : L"чтение";

    out.Line(PadRight(format.name, 16) + PadRight(mode, 8) +
             format.ExtensionList());

    if (show_signatures && !format.signatures.empty()) {
      for (const auto& sig : format.signatures) {
        out.Line(L"                        " + PadRight(FormatHex(sig), 36) +
                 L"\"" + FormatAscii(sig) + L"\"" +
                 (format.signature_offset != 0
                      ? L"  @" + std::to_wstring(format.signature_offset)
                      : L""));
      }
    }
  }

  out.Line(std::wstring(72, L'-'));
  out.Line(L"Всего: " + std::to_wstring(shown));
  return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  std::vector<std::wstring> args(argv + 1, argv + argc);

  std::wstring command = L"help";
  std::wstring engine_path;
  bool show_signatures = false;
  bool writable_only = false;

  for (size_t i = 0; i < args.size(); ++i) {
    const std::wstring& arg = args[i];
    if (arg == L"--engine") {
      if (i + 1 >= args.size()) {
        zor::Console::Err().Line(L"ошибка: --engine требует путь к 7z.dll");
        return 2;
      }
      engine_path = args[++i];
    } else if (arg == L"--signatures") {
      show_signatures = true;
    } else if (arg == L"--writable") {
      writable_only = true;
    } else if (!arg.empty() && arg[0] == L'-') {
      zor::Console::Err().Line(L"ошибка: неизвестный параметр " + arg);
      return 2;
    } else if (command == L"help") {
      command = arg;
    }
  }

  if (command == L"help" || command == L"--help") {
    PrintUsage();
    return 0;
  }

  if (command == L"version") {
    zor::Console::Out().Line(L"Zor " + std::wstring(kVersion));
    return 0;
  }

  if (command != L"formats" && command != L"engine") {
    zor::Console::Err().Line(L"ошибка: неизвестная команда " + command);
    zor::Console::Err().Line(L"Подсказка: zor help");
    return 2;
  }

  // Команды ниже требуют движка.
  zor::Library lib;
  std::wstring error;
  const bool loaded = engine_path.empty()
                          ? lib.Load(&error)
                          : lib.LoadFrom(engine_path, &error);
  if (!loaded) {
    zor::Console::Err().Line(L"ошибка: " + error);
    return 1;
  }

  if (command == L"engine") return CommandEngine(lib);
  return CommandFormats(lib, show_signatures, writable_only);
}
