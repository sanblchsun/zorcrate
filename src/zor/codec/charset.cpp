#include "charset.h"

namespace zor {
namespace {

#include "charset_tables.inc"

// Записывает кодовую точку в UTF-8.
void AppendUtf8(std::string* out, uint32_t code_point) {
  if (code_point < 0x80) {
    out->push_back(static_cast<char>(code_point));
  } else if (code_point < 0x800) {
    out->push_back(static_cast<char>(0xC0 | (code_point >> 6)));
    out->push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  } else if (code_point < 0x10000) {
    out->push_back(static_cast<char>(0xE0 | (code_point >> 12)));
    out->push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  } else {
    out->push_back(static_cast<char>(0xF0 | (code_point >> 18)));
    out->push_back(static_cast<char>(0x80 | ((code_point >> 12) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  }
}

const uint16_t* TableFor(Charset charset) {
  switch (charset) {
    case Charset::kCp437:  return kCP437High;
    case Charset::kCp866:  return kCP866High;
    case Charset::kCp1251: return kCP1251High;
    case Charset::kCp850:  return kCP850High;
    case Charset::kCp852:  return kCP852High;
    case Charset::kUtf8:   return nullptr;
  }
  return nullptr;
}

}  // namespace

std::string DecodeToUtf8(const std::string& bytes, Charset charset) {
  if (charset == Charset::kUtf8) return bytes;

  const uint16_t* table = TableFor(charset);
  if (table == nullptr) return bytes;

  std::string out;
  // Имена преимущественно из ASCII, поэтому запас равен исходной длине.
  out.reserve(bytes.size());

  for (const char raw : bytes) {
    const uint8_t byte = static_cast<uint8_t>(raw);
    if (byte < 0x80) {
      out.push_back(raw);
    } else {
      AppendUtf8(&out, table[byte - 0x80]);
    }
  }
  return out;
}

bool IsValidUtf8(const std::string& bytes) {
  size_t i = 0;
  const size_t size = bytes.size();

  while (i < size) {
    const uint8_t byte = static_cast<uint8_t>(bytes[i]);

    if (byte < 0x80) {
      ++i;
      continue;
    }

    // Определяем длину последовательности и наименьшую допустимую точку:
    // переизбыточная запись (например, ASCII в двух байтах) недопустима и
    // служит признаком того, что это не UTF-8.
    size_t length = 0;
    uint32_t code_point = 0;
    uint32_t lowest = 0;

    if ((byte & 0xE0) == 0xC0) {
      length = 2;
      code_point = byte & 0x1Fu;
      lowest = 0x80;
    } else if ((byte & 0xF0) == 0xE0) {
      length = 3;
      code_point = byte & 0x0Fu;
      lowest = 0x800;
    } else if ((byte & 0xF8) == 0xF0) {
      length = 4;
      code_point = byte & 0x07u;
      lowest = 0x10000;
    } else {
      return false;  // одиночный байт продолжения или недопустимый префикс
    }

    if (i + length > size) return false;

    for (size_t k = 1; k < length; ++k) {
      const uint8_t continuation = static_cast<uint8_t>(bytes[i + k]);
      if ((continuation & 0xC0) != 0x80) return false;
      code_point = (code_point << 6) | (continuation & 0x3Fu);
    }

    if (code_point < lowest) return false;        // переизбыточная запись
    if (code_point > 0x10FFFF) return false;      // вне диапазона Unicode
    // Половины суррогатных пар в UTF-8 не кодируются.
    if (code_point >= 0xD800 && code_point <= 0xDFFF) return false;

    i += length;
  }
  return true;
}

const char* CharsetName(Charset charset) {
  switch (charset) {
    case Charset::kUtf8:   return "UTF-8";
    case Charset::kCp437:  return "CP437";
    case Charset::kCp866:  return "CP866";
    case Charset::kCp1251: return "CP1251";
    case Charset::kCp850:  return "CP850";
    case Charset::kCp852:  return "CP852";
  }
  return "неизвестная";
}


// --------------------------------------------------------------------------

std::string Utf16LeToUtf8(const uint8_t* bytes, size_t byte_count) {
  std::string out;
  out.reserve(byte_count);

  const size_t units = byte_count / 2;
  for (size_t i = 0; i < units; ++i) {
    uint32_t code = static_cast<uint32_t>(bytes[i * 2]) |
                    (static_cast<uint32_t>(bytes[i * 2 + 1]) << 8);

    if (code >= 0xD800 && code <= 0xDBFF && i + 1 < units) {
      const uint32_t low = static_cast<uint32_t>(bytes[(i + 1) * 2]) |
                           (static_cast<uint32_t>(bytes[(i + 1) * 2 + 1]) << 8);
      if (low >= 0xDC00 && low <= 0xDFFF) {
        code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
        ++i;
      } else {
        code = 0xFFFD;
      }
    } else if (code >= 0xD800 && code <= 0xDFFF) {
      code = 0xFFFD;
    }

    if (code < 0x80) {
      out.push_back(static_cast<char>(code));
    } else if (code < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (code >> 6)));
      out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else if (code < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (code >> 12)));
      out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (code >> 18)));
      out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
  }
  return out;
}


std::vector<uint8_t> Utf8ToUtf16Le(const std::string& text) {
  std::vector<uint8_t> out;
  out.reserve(text.size() * 2);

  size_t i = 0;
  while (i < text.size()) {
    const auto first = static_cast<uint8_t>(text[i]);
    uint32_t code = first;
    size_t extra = 0;

    if (first >= 0xF0) { code = first & 0x07u; extra = 3; }
    else if (first >= 0xE0) { code = first & 0x0Fu; extra = 2; }
    else if (first >= 0xC0) { code = first & 0x1Fu; extra = 1; }

    if (i + extra >= text.size()) break;
    for (size_t k = 1; k <= extra; ++k) {
      code = (code << 6) | (static_cast<uint8_t>(text[i + k]) & 0x3Fu);
    }
    i += extra + 1;

    if (code >= 0x10000) {
      code -= 0x10000;
      const uint32_t high = 0xD800 + (code >> 10);
      const uint32_t low = 0xDC00 + (code & 0x3FF);
      out.push_back(static_cast<uint8_t>(high));
      out.push_back(static_cast<uint8_t>(high >> 8));
      out.push_back(static_cast<uint8_t>(low));
      out.push_back(static_cast<uint8_t>(low >> 8));
    } else {
      out.push_back(static_cast<uint8_t>(code));
      out.push_back(static_cast<uint8_t>(code >> 8));
    }
  }
  return out;
}

}  // namespace zor
