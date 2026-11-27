// stream.h — абстракции чтения и записи.
//
// Форматы архивов читаются по-разному: zip начинается с конца файла (оглавление
// там), tar читается строго вперёд, 7z прыгает по смещениям. Поэтому различаем
// последовательное чтение и чтение с перемещением: формат объявляет, что ему
// нужно, и tar можно скормить сетевой поток, не создавая временный файл.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../zorcrate_status.h"

namespace zorcrate {

// Последовательное чтение.
class Reader {
 public:
  virtual ~Reader() = default;

  // Читает не более size байт. Возвращает число прочитанных; 0 означает конец
  // данных. Частичное чтение — норма, а не ошибка.
  virtual Result<size_t> Read(void* buffer, size_t size) = 0;

  // Читает ровно size байт или возвращает kUnexpectedEnd. Нужен при разборе
  // заголовков: там неполные данные всегда означают повреждение.
  Status ReadExact(void* buffer, size_t size);

  // Пропускает size байт. Переопределяется, если это можно сделать дешевле
  // чтения в никуда.
  virtual Status Skip(uint64_t size);
};

// Чтение с произвольным доступом.
class SeekableReader : public Reader {
 public:
  virtual Status Seek(uint64_t position) = 0;
  virtual uint64_t Position() const = 0;
  virtual uint64_t Size() const = 0;

  // Чтение по смещению без изменения логики вызывающего кода.
  Status ReadExactAt(uint64_t position, void* buffer, size_t size);

  Status Skip(uint64_t size) override;
};

// Запись.
class Writer {
 public:
  virtual ~Writer() = default;

  // Пишет ровно size байт: частичная запись трактуется как ошибка, потому что
  // продолжать её в архиве бессмысленно.
  virtual Status Write(const void* buffer, size_t size) = 0;

  virtual Status Flush() { return Status::Ok(); }
};

// Запись с возможностью вернуться назад.
//
// Нужна при создании архивов: в локальном заголовке ZIP контрольная сумма и
// размеры стоят перед данными, а узнать их можно только сжав данные. Либо
// заголовок переписывается после, либо значения выносятся в описатель за
// данными — но описатель понимают не все программы, поэтому перезапись
// предпочтительнее.
class SeekableWriter : public Writer {
 public:
  virtual Status Seek(uint64_t position) = 0;
  virtual uint64_t Position() const = 0;
};

using ReaderPtr = std::unique_ptr<Reader>;
using SeekableReaderPtr = std::unique_ptr<SeekableReader>;
using WriterPtr = std::unique_ptr<Writer>;
using SeekableWriterPtr = std::unique_ptr<SeekableWriter>;

// --------------------------------------------------------------------------
// Потоки над памятью
// --------------------------------------------------------------------------

// Читает из чужого буфера, не владея им. Используется для разбора заголовков
// и в тестах.
class MemoryReader : public SeekableReader {
 public:
  MemoryReader(const void* data, size_t size)
      : data_(static_cast<const uint8_t*>(data)), size_(size) {}

  explicit MemoryReader(const std::vector<uint8_t>& data)
      : MemoryReader(data.data(), data.size()) {}

  Result<size_t> Read(void* buffer, size_t size) override;
  Status Seek(uint64_t position) override;
  uint64_t Position() const override { return position_; }
  uint64_t Size() const override { return size_; }

 private:
  const uint8_t* data_;
  size_t size_;
  uint64_t position_ = 0;
};

// Пишет в вектор, увеличивая его по мере необходимости. Умеет возвращаться
// назад, поэтому годится и для сборки архивов в памяти.
class MemoryWriter : public SeekableWriter {
 public:
  Status Write(const void* buffer, size_t size) override;
  Status Seek(uint64_t position) override;
  uint64_t Position() const override { return position_; }

  const std::vector<uint8_t>& data() const { return data_; }
  std::vector<uint8_t> TakeData() { return std::move(data_); }

 private:
  std::vector<uint8_t> data_;
  uint64_t position_ = 0;
};

// Считает байты и выбрасывает их. Нужен для проверки целостности, когда
// распакованные данные никуда не сохраняются.
class NullWriter : public Writer {
 public:
  Status Write(const void* buffer, size_t size) override;
  uint64_t written() const { return written_; }

 private:
  uint64_t written_ = 0;
};

// --------------------------------------------------------------------------
// Ограниченное чтение
// --------------------------------------------------------------------------

// Окно внутри другого потока: отдаёт не больше заданного числа байт.
// Так один элемент архива читается как отдельный поток, не позволяя кодеку
// выйти за границы своих данных.
class LimitedReader : public Reader {
 public:
  LimitedReader(Reader* source, uint64_t limit)
      : source_(source), remaining_(limit) {}

  Result<size_t> Read(void* buffer, size_t size) override;
  uint64_t remaining() const { return remaining_; }

 private:
  Reader* source_;
  uint64_t remaining_;
};

// --------------------------------------------------------------------------
// Чтение чисел
//
// Все форматы архивов хранят числа с фиксированным порядком байт. Полагаться
// на порядок байт машины нельзя, поэтому читаем побайтово.
// --------------------------------------------------------------------------

inline uint16_t ReadLe16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

inline uint32_t ReadLe32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

inline uint64_t ReadLe64(const uint8_t* p) {
  return static_cast<uint64_t>(ReadLe32(p)) |
         (static_cast<uint64_t>(ReadLe32(p + 4)) << 32);
}

inline uint16_t ReadBe16(const uint8_t* p) {
  return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

inline uint32_t ReadBe32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

inline uint64_t ReadBe64(const uint8_t* p) {
  return (static_cast<uint64_t>(ReadBe32(p)) << 32) |
         static_cast<uint64_t>(ReadBe32(p + 4));
}

inline void WriteLe16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}

inline void WriteLe32(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
  p[2] = static_cast<uint8_t>(v >> 16);
  p[3] = static_cast<uint8_t>(v >> 24);
}

inline void WriteLe64(uint8_t* p, uint64_t v) {
  WriteLe32(p, static_cast<uint32_t>(v));
  WriteLe32(p + 4, static_cast<uint32_t>(v >> 32));
}

}  // namespace zorcrate
