#include "charset.h"

namespace zorcrate {
namespace {

#include "charset_tables.inc"

// Записывает кодовую точку в UTF-8.
// ISO 8859-1 таблицы не требует: в ней номер символа равен значению байта.
// Понадобилась она из-за gzip — там заголовок предписывает хранить имя
// файла именно в этой кодировке.
const uint16_t kLatin1High[128] = {
    0x0080, 0x0081, 0x0082, 0x0083, 0x0084, 0x0085, 0x0086, 0x0087,
    0x0088, 0x0089, 0x008A, 0x008B, 0x008C, 0x008D, 0x008E, 0x008F,
    0x0090, 0x0091, 0x0092, 0x0093, 0x0094, 0x0095, 0x0096, 0x0097,
    0x0098, 0x0099, 0x009A, 0x009B, 0x009C, 0x009D, 0x009E, 0x009F,
    0x00A0, 0x00A1, 0x00A2, 0x00A3, 0x00A4, 0x00A5, 0x00A6, 0x00A7,
    0x00A8, 0x00A9, 0x00AA, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x00AF,
    0x00B0, 0x00B1, 0x00B2, 0x00B3, 0x00B4, 0x00B5, 0x00B6, 0x00B7,
    0x00B8, 0x00B9, 0x00BA, 0x00BB, 0x00BC, 0x00BD, 0x00BE, 0x00BF,
    0x00C0, 0x00C1, 0x00C2, 0x00C3, 0x00C4, 0x00C5, 0x00C6, 0x00C7,
    0x00C8, 0x00C9, 0x00CA, 0x00CB, 0x00CC, 0x00CD, 0x00CE, 0x00CF,
    0x00D0, 0x00D1, 0x00D2, 0x00D3, 0x00D4, 0x00D5, 0x00D6, 0x00D7,
    0x00D8, 0x00D9, 0x00DA, 0x00DB, 0x00DC, 0x00DD, 0x00DE, 0x00DF,
    0x00E0, 0x00E1, 0x00E2, 0x00E3, 0x00E4, 0x00E5, 0x00E6, 0x00E7,
    0x00E8, 0x00E9, 0x00EA, 0x00EB, 0x00EC, 0x00ED, 0x00EE, 0x00EF,
    0x00F0, 0x00F1, 0x00F2, 0x00F3, 0x00F4, 0x00F5, 0x00F6, 0x00F7,
    0x00F8, 0x00F9, 0x00FA, 0x00FB, 0x00FC, 0x00FD, 0x00FE, 0x00FF,
};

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
    case Charset::kLatin1: return kLatin1High;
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
    case Charset::kLatin1: return "ISO 8859-1";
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

}  // namespace zorcrate
