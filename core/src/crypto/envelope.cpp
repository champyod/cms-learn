#include <cms/crypto/envelope.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sodium.h>

namespace cms::crypto {
namespace {

static_assert(MASTER_KEY_BYTES == crypto_aead_xchacha20poly1305_ietf_KEYBYTES);
static_assert(DEK_BYTES == crypto_aead_xchacha20poly1305_ietf_KEYBYTES);
static_assert(NONCE_BYTES == crypto_aead_xchacha20poly1305_ietf_NPUBBYTES);
static_assert(TAG_BYTES == crypto_aead_xchacha20poly1305_ietf_ABYTES);

class ScopedMemzero {
 public:
  ScopedMemzero(void* data, std::size_t size) noexcept : data_(data), size_(size) {}
  ScopedMemzero(const ScopedMemzero&) = delete;
  auto operator=(const ScopedMemzero&) -> ScopedMemzero& = delete;
  ScopedMemzero(ScopedMemzero&&) = delete;
  auto operator=(ScopedMemzero&&) -> ScopedMemzero& = delete;
  ~ScopedMemzero() {
    if (data_ != nullptr && size_ > 0) {
      sodium_memzero(data_, size_);
    }
  }

 private:
  void* data_;
  std::size_t size_;
};

auto ensure_sodium() -> bool { return sodium_init() >= 0; }

auto is_valid_aad_segment(std::string_view value) noexcept -> bool {
  return !value.empty() && value.find('|') == std::string_view::npos &&
         value.find('\0') == std::string_view::npos;
}

auto as_u8_ptr(std::string_view view) noexcept -> const unsigned char* {
  return view.empty() ? nullptr : reinterpret_cast<const unsigned char*>(view.data());
}

auto as_u8_ptr(std::span<const std::uint8_t> span) noexcept -> const unsigned char* {
  return span.empty() ? nullptr : reinterpret_cast<const unsigned char*>(span.data());
}

auto copy_bytes_to_array(std::span<const std::uint8_t> src,
                         std::array<std::uint8_t, MASTER_KEY_BYTES>& dst) noexcept -> void {
  std::copy(src.begin(), src.end(), dst.begin());
}

}  // namespace

auto MasterKey::from_bytes(std::string_view id, std::span<const std::uint8_t> key_bytes)
    -> Result<MasterKey> {
  if (!is_valid_aad_segment(id)) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "master key id must be non-empty and must not contain '|' or null bytes"));
  }
  if (key_bytes.size() != MASTER_KEY_BYTES) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "master key must be exactly 32 bytes, received " + std::to_string(key_bytes.size())));
  }
  std::array<std::uint8_t, MASTER_KEY_BYTES> copied{};
  copy_bytes_to_array(key_bytes, copied);
  MasterKey key{std::string{id}, copied};
  sodium_memzero(copied.data(), copied.size());
  return key;
}

MasterKey::MasterKey(std::string id, const std::array<std::uint8_t, MASTER_KEY_BYTES>& key_bytes)
    : id_(std::move(id)), bytes_(key_bytes) {}

MasterKey::MasterKey(const MasterKey& other) : id_(other.id_), bytes_(other.bytes_) {}

auto MasterKey::operator=(const MasterKey& other) -> MasterKey& {
  if (this != &other) {
    wipe();
    id_ = other.id_;
    bytes_ = other.bytes_;
  }
  return *this;
}

MasterKey::MasterKey(MasterKey&& other) noexcept
    : id_(std::move(other.id_)), bytes_(other.bytes_) {
  other.wipe();
}

auto MasterKey::operator=(MasterKey&& other) noexcept -> MasterKey& {
  if (this != &other) {
    wipe();
    id_ = std::move(other.id_);
    bytes_ = other.bytes_;
    other.wipe();
  }
  return *this;
}

MasterKey::~MasterKey() { wipe(); }

void MasterKey::wipe() noexcept { sodium_memzero(bytes_.data(), bytes_.size()); }

auto MasterKey::id() const noexcept -> std::string_view { return id_; }

auto MasterKey::bytes() const noexcept -> std::span<const std::uint8_t, MASTER_KEY_BYTES> {
  return bytes_;
}

auto MasterKeyRing::create(MasterKey primary, std::optional<MasterKey> previous)
    -> Result<MasterKeyRing> {
  if (primary.id().empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "primary master key id must be non-empty"));
  }
  if (previous.has_value()) {
    if (previous->id().empty()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "previous master key id must be non-empty"));
    }
    if (previous->id() == primary.id()) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument,
          "primary and previous master key ids must differ"));
    }
  }
  return MasterKeyRing{std::move(primary), std::move(previous)};
}

MasterKeyRing::MasterKeyRing(MasterKey primary, std::optional<MasterKey> previous)
    : primary_(std::move(primary)), previous_(std::move(previous)) {}

auto MasterKeyRing::primary_id() const noexcept -> std::string_view { return primary_.id(); }

auto MasterKeyRing::primary() const noexcept -> const MasterKey& { return primary_; }

auto MasterKeyRing::has_previous() const noexcept -> bool { return previous_.has_value(); }

auto MasterKeyRing::previous_id() const noexcept -> std::optional<std::string_view> {
  if (!previous_.has_value()) {
    return std::nullopt;
  }
  return previous_->id();
}

auto MasterKeyRing::find(std::string_view key_id) const noexcept -> const MasterKey* {
  if (primary_.id() == key_id) {
    return &primary_;
  }
  if (previous_.has_value() && previous_->id() == key_id) {
    return &(*previous_);
  }
  return nullptr;
}

auto canonical_aad(std::string_view secret_key, std::uint64_t key_version,
                   std::string_view master_key_id) -> Result<std::string> {
  if (!is_valid_aad_segment(secret_key)) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "secret_key must be non-empty and must not contain '|' or null bytes"));
  }
  if (key_version == 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "key_version must be >= 1"));
  }
  if (!is_valid_aad_segment(master_key_id)) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "master_key_id must be non-empty and must not contain '|' or null bytes"));
  }
  std::string aad;
  const auto version_text = std::to_string(key_version);
  aad.reserve(secret_key.size() + 1 + version_text.size() + 1 + master_key_id.size());
  aad.append(secret_key);
  aad.push_back('|');
  aad.append(version_text);
  aad.push_back('|');
  aad.append(master_key_id);
  return aad;
}

EnvelopeSealer::EnvelopeSealer(MasterKeyRing ring) : ring_(std::move(ring)) {}

auto EnvelopeSealer::seal(std::string_view secret_key, std::uint64_t key_version,
                          std::span<const std::uint8_t> plaintext) const
    -> Result<EnvelopeRecord> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium failed to initialize"));
  }
  const auto aad = canonical_aad(secret_key, key_version, ring_.primary_id());
  if (!aad) {
    return std::unexpected(aad.error());
  }

  std::array<std::uint8_t, DEK_BYTES> dek{};
  ScopedMemzero wipe_dek{dek.data(), dek.size()};
  randombytes_buf(dek.data(), dek.size());

  EnvelopeRecord record;
  record.secret_key = std::string{secret_key};
  record.key_version = key_version;
  record.master_key_id = std::string{ring_.primary_id()};
  randombytes_buf(record.dek_nonce.data(), record.dek_nonce.size());
  randombytes_buf(record.value_nonce.data(), record.value_nonce.size());

  unsigned long long wrapped_len = 0;
  if (crypto_aead_xchacha20poly1305_ietf_encrypt(
          record.wrapped_dek.data(), &wrapped_len, dek.data(), dek.size(), as_u8_ptr(*aad),
          aad->size(), nullptr, record.dek_nonce.data(), ring_.primary().bytes().data()) != 0 ||
      wrapped_len != WRAPPED_DEK_BYTES) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to wrap secret data key"));
  }

  record.ciphertext.resize(plaintext.size() + TAG_BYTES);
  unsigned long long cipher_len = 0;
  if (crypto_aead_xchacha20poly1305_ietf_encrypt(
          record.ciphertext.data(), &cipher_len, as_u8_ptr(plaintext), plaintext.size(),
          as_u8_ptr(*aad), aad->size(), nullptr, record.value_nonce.data(), dek.data()) != 0 ||
      cipher_len != record.ciphertext.size()) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to encrypt secret payload"));
  }

  return record;
}

auto EnvelopeSealer::seal(std::string_view secret_key, std::uint64_t key_version,
                          std::string_view plaintext) const -> Result<EnvelopeRecord> {
  const auto bytes = std::span<const std::uint8_t>{
      reinterpret_cast<const std::uint8_t*>(plaintext.data()), plaintext.size()};
  return seal(secret_key, key_version, bytes);
}

auto EnvelopeSealer::open(const EnvelopeRecord& record) const
    -> Result<std::vector<std::uint8_t>> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium failed to initialize"));
  }
  const auto aad = canonical_aad(record.secret_key, record.key_version, record.master_key_id);
  if (!aad) {
    return std::unexpected(aad.error());
  }
  const auto* master_key = ring_.find(record.master_key_id);
  if (master_key == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::not_found, "unknown master_key_id in envelope record"));
  }
  if (record.ciphertext.size() < TAG_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "envelope ciphertext is truncated"));
  }

  std::array<std::uint8_t, DEK_BYTES> dek{};
  ScopedMemzero wipe_dek{dek.data(), dek.size()};
  unsigned long long dek_len = 0;
  if (crypto_aead_xchacha20poly1305_ietf_decrypt(
          dek.data(), &dek_len, nullptr, record.wrapped_dek.data(), record.wrapped_dek.size(),
          as_u8_ptr(*aad), aad->size(), record.dek_nonce.data(),
          master_key->bytes().data()) != 0 ||
      dek_len != DEK_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "failed to unwrap secret data key"));
  }

  std::vector<std::uint8_t> plaintext(record.ciphertext.size() - TAG_BYTES);
  unsigned long long plain_len = 0;
  if (crypto_aead_xchacha20poly1305_ietf_decrypt(
          plaintext.empty() ? nullptr : plaintext.data(), &plain_len, nullptr,
          record.ciphertext.data(), record.ciphertext.size(), as_u8_ptr(*aad), aad->size(),
          record.value_nonce.data(), dek.data()) != 0 ||
      plain_len != plaintext.size()) {
    if (!plaintext.empty()) {
      sodium_memzero(plaintext.data(), plaintext.size());
    }
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "failed to decrypt secret payload"));
  }

  return plaintext;
}

auto EnvelopeSealer::open_string(const EnvelopeRecord& record) const -> Result<std::string> {
  auto bytes = open(record);
  if (!bytes) {
    return std::unexpected(bytes.error());
  }
  if (bytes->empty()) {
    return std::string{};
  }
  ScopedMemzero wipe_bytes{bytes->data(), bytes->size()};
  return std::string{reinterpret_cast<const char*>(bytes->data()), bytes->size()};
}

auto EnvelopeSealer::rewrap_dek(const EnvelopeRecord& record) const -> Result<EnvelopeRecord> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium failed to initialize"));
  }
  const auto old_aad = canonical_aad(record.secret_key, record.key_version, record.master_key_id);
  if (!old_aad) {
    return std::unexpected(old_aad.error());
  }
  const auto new_aad = canonical_aad(record.secret_key, record.key_version, ring_.primary_id());
  if (!new_aad) {
    return std::unexpected(new_aad.error());
  }
  const auto* old_master = ring_.find(record.master_key_id);
  if (old_master == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::not_found, "unknown master_key_id in envelope record"));
  }
  if (record.ciphertext.size() < TAG_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "envelope ciphertext is truncated"));
  }

  std::array<std::uint8_t, DEK_BYTES> dek{};
  ScopedMemzero wipe_dek{dek.data(), dek.size()};
  unsigned long long dek_len = 0;
  if (crypto_aead_xchacha20poly1305_ietf_decrypt(
          dek.data(), &dek_len, nullptr, record.wrapped_dek.data(), record.wrapped_dek.size(),
          as_u8_ptr(*old_aad), old_aad->size(), record.dek_nonce.data(),
          old_master->bytes().data()) != 0 ||
      dek_len != DEK_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "failed to unwrap secret data key"));
  }

  std::vector<std::uint8_t> plaintext(record.ciphertext.size() - TAG_BYTES);
  ScopedMemzero wipe_plain{plaintext.empty() ? nullptr : plaintext.data(), plaintext.size()};
  unsigned long long plain_len = 0;
  if (crypto_aead_xchacha20poly1305_ietf_decrypt(
          plaintext.empty() ? nullptr : plaintext.data(), &plain_len, nullptr,
          record.ciphertext.data(), record.ciphertext.size(), as_u8_ptr(*old_aad), old_aad->size(),
          record.value_nonce.data(), dek.data()) != 0 ||
      plain_len != plaintext.size()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "failed to decrypt secret payload"));
  }

  EnvelopeRecord rotated;
  rotated.secret_key = record.secret_key;
  rotated.key_version = record.key_version;
  rotated.master_key_id = std::string{ring_.primary_id()};
  randombytes_buf(rotated.dek_nonce.data(), rotated.dek_nonce.size());
  randombytes_buf(rotated.value_nonce.data(), rotated.value_nonce.size());

  unsigned long long wrapped_len = 0;
  if (crypto_aead_xchacha20poly1305_ietf_encrypt(
          rotated.wrapped_dek.data(), &wrapped_len, dek.data(), dek.size(), as_u8_ptr(*new_aad),
          new_aad->size(), nullptr, rotated.dek_nonce.data(),
          ring_.primary().bytes().data()) != 0 ||
      wrapped_len != WRAPPED_DEK_BYTES) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to rewrap secret data key"));
  }

  rotated.ciphertext.resize(plaintext.size() + TAG_BYTES);
  unsigned long long cipher_len = 0;
  if (crypto_aead_xchacha20poly1305_ietf_encrypt(
          rotated.ciphertext.data(), &cipher_len,
          plaintext.empty() ? nullptr : plaintext.data(), plaintext.size(), as_u8_ptr(*new_aad),
          new_aad->size(), nullptr, rotated.value_nonce.data(), dek.data()) != 0 ||
      cipher_len != rotated.ciphertext.size()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "failed to re-encrypt secret payload"));
  }

  return rotated;
}

auto EnvelopeSealer::key_ring() const noexcept -> const MasterKeyRing& { return ring_; }

}  // namespace cms::crypto
