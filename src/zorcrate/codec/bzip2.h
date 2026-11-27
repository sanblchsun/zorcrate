// bzip2.h — распаковка bzip2.
//
// Устройство у этого метода необычное: вместо поиска совпадений он
// переставляет данные так, чтобы похожие байты оказались рядом, и сжимает
// уже перестановку. Четыре шага, в обратном порядке применяемые при
// распаковке:
//
//   1. Серии одинаковых байт заменяются на четыре байта и счётчик.
//   2. Преобразование Бэрроуза — Уилера: блок до 900 КБ сортируется по
//      всем своим циклическим сдвигам, и берётся последний столбец. Байты,
//      стоящие в похожих окружениях, собираются в группы.
//   3. Перемещение к началу (move-to-front) превращает эти группы в нули.
//   4. Нули сжимаются счётчиками серий, остальное — кодами Хаффмана, до
//      шести деревьев с переключением каждые 50 символов.
//
// Своя реализация, а не взятая из libbz2: распаковка здесь — три сотни
// строк, и обратное преобразование Бэрроуза — Уилера занимает из них
// десяток. Степень сжатия от нашего кода не зависит (сжимать bzip2 мы не
// умеем), а зависимость в сборке стоила бы дороже.
//
// Поток вытягивающий и выдерживает несколько склеенных потоков подряд:
// так пишут pbzip2 и другие распараллеленные сжиматели.

#pragma once

#include <cstdint>
#include <memory>

#include "../io/stream.h"
#include "../zorcrate_status.h"

namespace zorcrate {

class Bzip2Decoder : public Reader {
 public:
  static Result<std::unique_ptr<Bzip2Decoder>> Create(Reader* source);

  ~Bzip2Decoder() override;

  Bzip2Decoder(const Bzip2Decoder&) = delete;
  Bzip2Decoder& operator=(const Bzip2Decoder&) = delete;

  Result<size_t> Read(void* buffer, size_t size) override;

 private:
  struct State;
  explicit Bzip2Decoder(std::unique_ptr<State> state);

  std::unique_ptr<State> state_;
};

}  // namespace zorcrate
