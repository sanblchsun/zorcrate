#include "sevenzip_crypto.h"

#include <algorithm>
#include <cstring>

#include "zorcrate/codec/charset.h"
#include "zorcrate/crypto/aes.h"
#include "zorcrate/crypto/sha256.h"

namespace zorcrate::sevenzip {
namespace {

constexpr size_t kKeySize = 32;
constexpr uint32_t kNoHashing = 0x3F;   // особый случай: ключ берётся как есть

// Поток, расшифровывающий данные по мере чтения.
class AesReader : public Reader {
 public:
  Status Init(Reader* source, const std::vector<uint8_t>& key,
              const std::vector<uint8_t>& iv) {
    source_ = source;
    uint8_t initial[Aes::kBlockSize] = {};
    std::memcpy(initial, iv.data(),
                std::min(iv.size(), sizeof(initial)));
    return decryptor_.Init(key.data(), key.size(), initial);
  }

  Result<size_t> Read(void* buffer, size_t size) override {
    auto* out = static_cast<uint8_t*>(buffer);
    size_t produced = 0;

    while (produced < size) {
      if (ready_ > used_) {
        size_t take = ready_ - used_;
        if (take > size - produced) take = size - produced;
        std::memcpy(out + produced, block_.data() + used_, take);
        used_ += take;
        produced += take;
        continue;
      }

      // Подкачиваем целыми блоками: шифр работает только ими.
      size_t filled = 0;
      while (filled < block_.size()) {
        auto got = source_->Read(block_.data() + filled, block_.size() - filled);
        ZORCRATE_RETURN_IF_ERROR(got.status());
        if (got.value() == 0) break;
        filled += got.value();
      }
      if (filled == 0) break;   // данные кончились

      if (filled % Aes::kBlockSize != 0) {
        return Fail(Error::kDataError,
                    "длина зашифрованных данных не кратна размеру блока");
      }
      ZORCRATE_RETURN_IF_ERROR(
          decryptor_.Process(block_.data(), block_.data(), filled));
      ready_ = filled;
      used_ = 0;
    }
    return produced;
  }

 private:
  Reader* source_ = nullptr;
  AesCbcDecryptor decryptor_;
  std::vector<uint8_t> block_ = std::vector<uint8_t>(64 * 1024);
  size_t ready_ = 0;
  size_t used_ = 0;
};

}  // namespace

Result<AesProperties> ParseAesProperties(const uint8_t* data, size_t size) {
  if (size < 1) {
    return Fail(Error::kBadFormat, "свойства шифрования 7z пусты");
  }

  AesProperties properties;
  const uint8_t first = data[0];
  properties.cycles_power = first & 0x3F;

  // Старшие два бита говорят, есть ли соль и начальное значение.
  if ((first & 0xC0) == 0) return properties;

  size_t salt_size = (first >> 7) & 1;
  size_t iv_size = (first >> 6) & 1;

  if (size < 2) {
    return Fail(Error::kBadFormat, "свойства шифрования 7z обрезаны");
  }
  const uint8_t second = data[1];
  salt_size += second >> 4;
  iv_size += second & 0x0F;

  if (size < 2 + salt_size + iv_size) {
    return Fail(Error::kBadFormat,
                "соль и начальное значение не умещаются в свойства");
  }

  properties.salt.assign(data + 2, data + 2 + salt_size);
  properties.iv.assign(data + 2 + salt_size, data + 2 + salt_size + iv_size);
  return properties;
}

Result<std::vector<uint8_t>> DeriveAesKey(const std::string& password,
                                          const AesProperties& properties) {
  const std::vector<uint8_t> wide = Utf8ToUtf16Le(password);
  std::vector<uint8_t> key(kKeySize, 0);

  if (properties.cycles_power == kNoHashing) {
    // Особый случай: соль и пароль просто складываются в ключ. Встречается
    // редко, но архив с ним обязан открываться.
    size_t position = 0;
    for (size_t i = 0; i < properties.salt.size() && position < kKeySize; ++i) {
      key[position++] = properties.salt[i];
    }
    for (size_t i = 0; i < wide.size() && position < kKeySize; ++i) {
      key[position++] = wide[i];
    }
    return key;
  }

  if (properties.cycles_power > 24) {
    // Предохранитель: число повторений задаётся архивом, и значение вроде
    // 2^63 превратило бы открытие в вечность.
    return Fail(Error::kLimitExceeded,
                "в архиве задано неправдоподобное число повторений для "
                "вывода ключа: 2^" + std::to_string(properties.cycles_power));
  }

  const uint64_t rounds = uint64_t{1} << properties.cycles_power;
  Sha256 hash;
  uint8_t counter[8] = {};

  for (uint64_t round = 0; round < rounds; ++round) {
    hash.Update(properties.salt.data(), properties.salt.size());
    hash.Update(wide.data(), wide.size());
    hash.Update(counter, sizeof(counter));

    // Счётчик наращивается как 64-разрядное число, младшим байтом вперёд.
    for (size_t i = 0; i < sizeof(counter); ++i) {
      if (++counter[i] != 0) break;
    }
  }

  const Sha256::Digest digest = hash.Finish();
  key.assign(digest.begin(), digest.end());
  return key;
}

Result<ReaderPtr> CreateAesReader(Reader* source,
                                  const AesProperties& properties,
                                  const std::vector<uint8_t>& key) {
  if (source == nullptr) return Fail(Error::kInvalidArgument, "нет источника");
  if (key.size() != kKeySize) {
    return Fail(Error::kInternal, "неверная длина ключа AES");
  }

  auto reader = std::make_unique<AesReader>();
  ZORCRATE_RETURN_IF_ERROR(reader->Init(source, key, properties.iv));
  return ReaderPtr(std::move(reader));
}

}  // namespace zorcrate::sevenzip
