// Криптографические примитивы проверяются эталонными значениями из
// стандартов. Для шифрования это единственный приемлемый способ: ошибка
// здесь не приводит к сбою, а тихо портит данные или ослабляет защиту.
//
// Дополнительно реализация сверяется с openssl и python на случайных
// данных — это делает scripts/verify-crypto.py.

#include "framework.h"

#include <cstring>
#include <string>
#include <vector>

#include "zorcrate/crypto/aes.h"
#include "zorcrate/crypto/sha1.h"
#include "zorcrate/crypto/sha256.h"

namespace {

std::string ToHex(const uint8_t* data, size_t size) {
  static const char kDigits[] = "0123456789abcdef";
  std::string out;
  out.reserve(size * 2);
  for (size_t i = 0; i < size; ++i) {
    out.push_back(kDigits[data[i] >> 4]);
    out.push_back(kDigits[data[i] & 0x0F]);
  }
  return out;
}

std::vector<uint8_t> FromHex(const std::string& hex) {
  std::vector<uint8_t> out;
  out.reserve(hex.size() / 2);
  for (size_t i = 0; i + 1 < hex.size(); i += 2) {
    const auto digit = [](char c) -> uint8_t {
      if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
      if (c >= 'a' && c <= 'f') return static_cast<uint8_t>(c - 'a' + 10);
      return static_cast<uint8_t>(c - 'A' + 10);
    };
    out.push_back(static_cast<uint8_t>((digit(hex[i]) << 4) | digit(hex[i + 1])));
  }
  return out;
}

}  // namespace

// --------------------------------------------------------------------------
// AES: обратное преобразование и сцепление блоков
// --------------------------------------------------------------------------

ZORCRATE_TEST(Aes_расшифровка_возвращает_исходный_блок) {
  // Значения из FIPS 197, приложение C.3: ключ в 256 бит.
  const uint8_t key[32] = {
      0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a,
      0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15,
      0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f};
  const uint8_t plain[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                             0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
  const uint8_t expected[16] = {0x8e, 0xa2, 0xb7, 0xca, 0x51, 0x67, 0x45, 0xbf,
                                0xea, 0xfc, 0x49, 0x90, 0x4b, 0x49, 0x60, 0x89};

  zorcrate::Aes cipher;
  ZORCRATE_EXPECT_TRUE(cipher.SetKey(key, sizeof(key)).ok());

  uint8_t encrypted[16];
  cipher.EncryptBlock(plain, encrypted);
  ZORCRATE_EXPECT_EQ(ToHex(encrypted, 16), ToHex(expected, 16));

  uint8_t decrypted[16];
  cipher.DecryptBlock(encrypted, decrypted);
  ZORCRATE_EXPECT_EQ(ToHex(decrypted, 16), ToHex(plain, 16));
}

ZORCRATE_TEST(AesCbc_расшифровка_обращает_шифрование) {
  // Шифрование в режиме сцепления делается вручную: своего шифрования в
  // этом режиме у нас нет, оно и не нужно — 7z мы только читаем.
  const uint8_t key[32] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
                           16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28,
                           29, 30, 31, 32};
  const uint8_t iv[16] = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6};

  std::vector<uint8_t> plain(16 * 7);
  for (size_t i = 0; i < plain.size(); ++i) {
    plain[i] = static_cast<uint8_t>(i * 7 + 3);
  }

  zorcrate::Aes cipher;
  ZORCRATE_EXPECT_TRUE(cipher.SetKey(key, sizeof(key)).ok());

  std::vector<uint8_t> encrypted(plain.size());
  uint8_t previous[16];
  std::memcpy(previous, iv, 16);
  for (size_t offset = 0; offset < plain.size(); offset += 16) {
    uint8_t block[16];
    for (size_t i = 0; i < 16; ++i) block[i] = plain[offset + i] ^ previous[i];
    cipher.EncryptBlock(block, encrypted.data() + offset);
    std::memcpy(previous, encrypted.data() + offset, 16);
  }

  zorcrate::AesCbcDecryptor decryptor;
  ZORCRATE_EXPECT_TRUE(decryptor.Init(key, sizeof(key), iv).ok());

  std::vector<uint8_t> restored(plain.size());
  ZORCRATE_EXPECT_TRUE(
      decryptor.Process(encrypted.data(), restored.data(), restored.size())
          .ok());
  ZORCRATE_EXPECT_EQ(ToHex(restored.data(), restored.size()),
                ToHex(plain.data(), plain.size()));
}

ZORCRATE_TEST(AesCbc_расшифровка_по_кускам_даёт_тот_же_результат) {
  // Поток приходит порциями произвольного размера, и состояние обязано
  // переноситься между вызовами.
  const uint8_t key[32] = {};
  const uint8_t iv[16] = {};

  std::vector<uint8_t> data(16 * 10);
  for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i);

  zorcrate::AesCbcDecryptor whole;
  ZORCRATE_EXPECT_TRUE(whole.Init(key, sizeof(key), iv).ok());
  std::vector<uint8_t> once(data.size());
  ZORCRATE_EXPECT_TRUE(whole.Process(data.data(), once.data(), data.size()).ok());

  zorcrate::AesCbcDecryptor parts;
  ZORCRATE_EXPECT_TRUE(parts.Init(key, sizeof(key), iv).ok());
  std::vector<uint8_t> piecewise(data.size());
  for (size_t offset = 0; offset < data.size(); offset += 32) {
    const size_t size = std::min<size_t>(32, data.size() - offset);
    ZORCRATE_EXPECT_TRUE(
        parts.Process(data.data() + offset, piecewise.data() + offset, size)
            .ok());
  }
  ZORCRATE_EXPECT_EQ(ToHex(piecewise.data(), piecewise.size()),
                ToHex(once.data(), once.size()));
}

// --------------------------------------------------------------------------
// SHA-256: значения из FIPS 180-4
// --------------------------------------------------------------------------

ZORCRATE_TEST(Sha256_эталонные_значения) {
  const auto digest_of = [](const std::string& text) {
    const zorcrate::Sha256::Digest d = zorcrate::Sha256::Compute(text.data(), text.size());
    return ToHex(d.data(), d.size());
  };

  ZORCRATE_EXPECT_EQ(
      digest_of(""),
      std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
  ZORCRATE_EXPECT_EQ(
      digest_of("abc"),
      std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  ZORCRATE_EXPECT_EQ(
      digest_of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
      std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
}

ZORCRATE_TEST(Sha256_миллион_букв) {
  // Длинные данные: здесь проявляются ошибки в подсчёте длины и на
  // границах блоков.
  zorcrate::Sha256 hash;
  const std::string chunk(1000, 'a');
  for (int i = 0; i < 1000; ++i) hash.Update(chunk.data(), chunk.size());
  const zorcrate::Sha256::Digest digest = hash.Finish();
  ZORCRATE_EXPECT_EQ(
      ToHex(digest.data(), digest.size()),
      std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

ZORCRATE_TEST(Sha256_разбиение_на_части_не_меняет_результат) {
  // Хеш считается по кускам произвольного размера, и склейка не должна
  // влиять на итог: иначе потоковая обработка даст не то, что разовая.
  std::string data;
  for (int i = 0; i < 300; ++i) data.push_back(static_cast<char>('a' + i % 26));

  const zorcrate::Sha256::Digest once = zorcrate::Sha256::Compute(data.data(), data.size());

  for (size_t part : {size_t{1}, size_t{7}, size_t{63}, size_t{64}, size_t{65}}) {
    zorcrate::Sha256 hash;
    for (size_t offset = 0; offset < data.size(); offset += part) {
      hash.Update(data.data() + offset, std::min(part, data.size() - offset));
    }
    ZORCRATE_EXPECT_EQ(ToHex(hash.Finish().data(), zorcrate::Sha256::kDigestSize),
                  ToHex(once.data(), once.size()));
  }
}

// --------------------------------------------------------------------------
// SHA-1: значения из FIPS 180-2
// --------------------------------------------------------------------------

ZORCRATE_TEST(Sha1_эталонные_значения) {
  const auto digest_of = [](const std::string& text) {
    const zorcrate::Sha1::Digest d = zorcrate::Sha1::Compute(text.data(), text.size());
    return ToHex(d.data(), d.size());
  };

  ZORCRATE_EXPECT_EQ(digest_of(""),
                std::string("da39a3ee5e6b4b0d3255bfef95601890afd80709"));
  ZORCRATE_EXPECT_EQ(digest_of("abc"),
                std::string("a9993e364706816aba3e25717850c26c9cd0d89d"));
  ZORCRATE_EXPECT_EQ(
      digest_of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
      std::string("84983e441c3bd26ebaae4aa1f95129e5e54670f1"));
}

ZORCRATE_TEST(Sha1_миллион_букв) {
  // Проверка на длинных данных: здесь проявляются ошибки в подсчёте длины
  // и в обработке границ блоков.
  zorcrate::Sha1 hash;
  const std::string chunk(1000, 'a');
  for (int i = 0; i < 1000; ++i) hash.Update(chunk.data(), chunk.size());
  const zorcrate::Sha1::Digest digest = hash.Finish();
  ZORCRATE_EXPECT_EQ(ToHex(digest.data(), digest.size()),
                std::string("34aa973cd4c4daa4f61eeb2bdbad27316534016f"));
}

ZORCRATE_TEST(Sha1_по_частям_равен_целому) {
  const std::string data(5000, 'x');
  const zorcrate::Sha1::Digest whole = zorcrate::Sha1::Compute(data.data(), data.size());

  // Разбиение на порции не должно влиять на результат: данные приходят
  // кусками произвольного размера.
  for (const size_t chunk : {size_t{1}, size_t{63}, size_t{64}, size_t{65},
                             size_t{127}, size_t{1000}}) {
    zorcrate::Sha1 hash;
    for (size_t offset = 0; offset < data.size(); offset += chunk) {
      hash.Update(data.data() + offset,
                  std::min(chunk, data.size() - offset));
    }
    const zorcrate::Sha1::Digest partial = hash.Finish();
    ZORCRATE_EXPECT_TRUE(std::memcmp(whole.data(), partial.data(),
                                whole.size()) == 0);
  }
}

// --------------------------------------------------------------------------
// HMAC-SHA1: значения из RFC 2202
// --------------------------------------------------------------------------

ZORCRATE_TEST(HmacSha1_эталонные_значения) {
  {
    const std::vector<uint8_t> key(20, 0x0b);
    const std::string data = "Hi There";
    const auto mac = zorcrate::HmacSha1::Compute(key.data(), key.size(),
                                            data.data(), data.size());
    ZORCRATE_EXPECT_EQ(ToHex(mac.data(), mac.size()),
                  std::string("b617318655057264e28bc0b6fb378c8ef146be00"));
  }
  {
    const std::string key = "Jefe";
    const std::string data = "what do ya want for nothing?";
    const auto mac = zorcrate::HmacSha1::Compute(key.data(), key.size(),
                                            data.data(), data.size());
    ZORCRATE_EXPECT_EQ(ToHex(mac.data(), mac.size()),
                  std::string("effcdf6ae5eb2fa2d27416d5f184df9c259a7c79"));
  }
  {
    // Ключ длиннее блока: должен быть заменён своим хешем.
    const std::vector<uint8_t> key(80, 0xaa);
    const std::string data =
        "Test Using Larger Than Block-Size Key - Hash Key First";
    const auto mac = zorcrate::HmacSha1::Compute(key.data(), key.size(),
                                            data.data(), data.size());
    ZORCRATE_EXPECT_EQ(ToHex(mac.data(), mac.size()),
                  std::string("aa4ae5e15272d00e95705637ce8a3b55ed402112"));
  }
}

// --------------------------------------------------------------------------
// PBKDF2-HMAC-SHA1: значения из RFC 6070
// --------------------------------------------------------------------------

ZORCRATE_TEST(Pbkdf2_эталонные_значения) {
  const auto derive = [](const std::string& password, const std::string& salt,
                         uint32_t iterations, size_t length) {
    std::vector<uint8_t> out(length);
    zorcrate::Pbkdf2HmacSha1(password.data(), password.size(), salt.data(),
                        salt.size(), iterations, out.data(), out.size());
    return ToHex(out.data(), out.size());
  };

  ZORCRATE_EXPECT_EQ(derive("password", "salt", 1, 20),
                std::string("0c60c80f961f0e71f3a9b524af6012062fe037a6"));
  ZORCRATE_EXPECT_EQ(derive("password", "salt", 2, 20),
                std::string("ea6c014dc72d6f8ccd1ed92ace1d41f0d8de8957"));
  ZORCRATE_EXPECT_EQ(derive("password", "salt", 4096, 20),
                std::string("4b007901b765489abead49d926f721d065a429c1"));
  // Длина вывода больше размера хеша: собирается из нескольких блоков.
  ZORCRATE_EXPECT_EQ(
      derive("passwordPASSWORDpassword",
             "saltSALTsaltSALTsaltSALTsaltSALTsalt", 4096, 25),
      std::string("3d2eec4fe41c849b80c8d83662c0e44a8b291a964cf2f07038"));
}

// --------------------------------------------------------------------------
// AES: значения из FIPS-197
// --------------------------------------------------------------------------

ZORCRATE_TEST(Aes_эталонные_блоки) {
  struct Case {
    const char* key;
    const char* plain;
    const char* cipher;
  };

  // Приложение C стандарта: по одному примеру на каждую длину ключа.
  const Case cases[] = {
      {"000102030405060708090a0b0c0d0e0f",
       "00112233445566778899aabbccddeeff",
       "69c4e0d86a7b0430d8cdb78070b4c55a"},
      {"000102030405060708090a0b0c0d0e0f1011121314151617",
       "00112233445566778899aabbccddeeff",
       "dda97ca4864cdfe06eaf70a0ec0d7191"},
      {"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f",
       "00112233445566778899aabbccddeeff",
       "8ea2b7ca516745bfeafc49904b496089"},
  };

  for (const Case& test : cases) {
    const auto key = FromHex(test.key);
    const auto plain = FromHex(test.plain);

    zorcrate::Aes aes;
    ZORCRATE_EXPECT_OK(aes.SetKey(key.data(), key.size()));

    uint8_t output[16] = {};
    aes.EncryptBlock(plain.data(), output);
    ZORCRATE_EXPECT_EQ(ToHex(output, sizeof(output)), std::string(test.cipher));
  }
}

ZORCRATE_TEST(Aes_отвергает_неверную_длину_ключа) {
  zorcrate::Aes aes;
  const std::vector<uint8_t> key(20, 0);
  ZORCRATE_EXPECT_ERROR(aes.SetKey(key.data(), key.size()),
                   zorcrate::Error::kInvalidArgument);
}

ZORCRATE_TEST(AesCtr_эталонный_поток) {
  // Пример из NIST SP 800-38A, раздел F.5.5: AES-256 в режиме счётчика.
  const auto key = FromHex(
      "603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4");
  const auto counter = FromHex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
  const auto plain = FromHex(
      "6bc1bee22e409f96e93d7e117393172a"
      "ae2d8a571e03ac9c9eb76fac45af8e51");
  const std::string expected =
      "601ec313775789a5b7a7f504bbf3d228"
      "f443e3ca4d62b59aca84e990cacaf5c5";

  zorcrate::AesCtr ctr;
  ZORCRATE_EXPECT_OK(ctr.Init(key.data(), key.size(), counter.data()));

  std::vector<uint8_t> output(plain.size());
  ctr.Process(plain.data(), output.data(), plain.size());
  ZORCRATE_EXPECT_EQ(ToHex(output.data(), output.size()), expected);
}

ZORCRATE_TEST(AesCtr_расшифровка_совпадает_с_шифрованием) {
  // Свойство режима: обратное преобразование устроено так же, как прямое.
  const std::vector<uint8_t> key(32, 0x42);
  const std::vector<uint8_t> counter(16, 0x01);

  std::vector<uint8_t> plain(1000);
  for (size_t i = 0; i < plain.size(); ++i) {
    plain[i] = static_cast<uint8_t>(i * 7 + 3);
  }

  std::vector<uint8_t> encrypted(plain.size());
  {
    zorcrate::AesCtr ctr;
    ZORCRATE_EXPECT_OK(ctr.Init(key.data(), key.size(), counter.data()));
    ctr.Process(plain.data(), encrypted.data(), plain.size());
  }

  std::vector<uint8_t> decrypted(plain.size());
  {
    zorcrate::AesCtr ctr;
    ZORCRATE_EXPECT_OK(ctr.Init(key.data(), key.size(), counter.data()));
    ctr.Process(encrypted.data(), decrypted.data(), encrypted.size());
  }

  ZORCRATE_EXPECT_TRUE(decrypted == plain);
  ZORCRATE_EXPECT_FALSE(encrypted == plain);
}

ZORCRATE_TEST(AesCtr_порции_не_влияют_на_результат) {
  // Данные приходят кусками произвольного размера, и состояние счётчика
  // обязано переноситься между вызовами.
  const std::vector<uint8_t> key(32, 0x7F);
  const std::vector<uint8_t> counter(16, 0x00);

  std::vector<uint8_t> plain(500);
  for (size_t i = 0; i < plain.size(); ++i) {
    plain[i] = static_cast<uint8_t>(i);
  }

  std::vector<uint8_t> whole(plain.size());
  {
    zorcrate::AesCtr ctr;
    ZORCRATE_EXPECT_OK(ctr.Init(key.data(), key.size(), counter.data()));
    ctr.Process(plain.data(), whole.data(), plain.size());
  }

  for (const size_t chunk : {size_t{1}, size_t{7}, size_t{16}, size_t{17},
                             size_t{100}}) {
    std::vector<uint8_t> parts(plain.size());
    zorcrate::AesCtr ctr;
    ZORCRATE_EXPECT_OK(ctr.Init(key.data(), key.size(), counter.data()));
    for (size_t offset = 0; offset < plain.size(); offset += chunk) {
      const size_t take = std::min(chunk, plain.size() - offset);
      ctr.Process(plain.data() + offset, parts.data() + offset, take);
    }
    ZORCRATE_EXPECT_TRUE(parts == whole);
  }
}
