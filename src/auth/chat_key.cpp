// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/auth/chat_key.hpp>
#include <circuit/auth/json.hpp>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <algorithm>
#include <vector>

namespace circuit::auth {
namespace {
const unsigned char* raw(ChatKey::Bytes bytes) {
    return reinterpret_cast<const unsigned char*>(bytes.data());
}

bool verify(EVP_PKEY* key, const EVP_MD* algorithm, ChatKey::Bytes body, ChatKey::Bytes signature) {
    if (signature.size() != static_cast<std::size_t>(EVP_PKEY_get_size(key))) return false;
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    return ctx && EVP_DigestVerifyInit(ctx.get(), nullptr, algorithm, nullptr, key) == 1 &&
           EVP_DigestVerify(ctx.get(), raw(signature), signature.size(), raw(body), body.size()) == 1;
}

std::vector<std::byte> decode(std::string_view value) {
    if (value.empty() || value.size() > 8192 || value.size() % 4) return {};
    const auto padding = value.ends_with("==") ? 2U : value.ends_with('=') ? 1U : 0U;
    if (value.substr(0, value.size() - padding).find_first_not_of(
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/") != value.npos) return {};
    std::vector<std::byte> bytes(3 * (value.size() / 4));
    const auto n = EVP_DecodeBlock(reinterpret_cast<unsigned char*>(bytes.data()),
        reinterpret_cast<const unsigned char*>(value.data()), static_cast<int>(value.size()));
    if (n < 0 || static_cast<std::size_t>(n) != bytes.size()) return {};
    bytes.resize(bytes.size() - padding);
    return bytes;
}
} // namespace

struct ChatKey::Key {
    EVP_PKEY* value{};
    ~Key() { EVP_PKEY_free(value); }
};

std::optional<ChatKey> ChatKey::parse(Bytes der) {
    if (der.empty() || der.size() > 4096) return {};
    auto key = std::make_shared<Key>();
    const auto* cursor = raw(der);
    key->value = d2i_PUBKEY(nullptr, &cursor, static_cast<long>(der.size()));
    if (!key->value || cursor != raw(der) + der.size() || !EVP_PKEY_is_a(key->value, "RSA")) return {};
    const auto bits = EVP_PKEY_get_bits(key->value);
    if (bits < 2048 || bits > 8192) return {};
    return ChatKey(std::move(key));
}

std::optional<ChatKey> ChatKey::player(Bytes der) {
    auto result = parse(der);
    if (result && EVP_PKEY_get_bits(result->key_->value) != 2048) return {};
    return result;
}

bool ChatKey::message(Bytes body, Bytes signature) const {
    return verify(key_->value, EVP_sha256(), body, signature);
}

bool ChatKey::certificate(Bytes body, Bytes signature) const {
    return verify(key_->value, EVP_sha1(), body, signature);
}

struct ChatTrust::Directory {
    Clock::time_point expires;
    std::vector<ChatKey> issuers;
};

bool ChatTrust::update(std::string_view directory, Clock::time_point now) {
    if (directory.size() > 1024 * 1024) return false;
    const auto response = Json::parse(directory, 16);
    if (!response || std::ranges::count_if(response->members(), [](const auto& entry) {
            return entry.first == "playerCertificateKeys";
        }) != 1) return false;
    const auto* list = response->find("playerCertificateKeys");
    if (!list || list->items().empty() || list->items().size() > 64) return false;
    auto next = std::make_shared<Directory>();
    next->expires = now + std::chrono::hours(1);
    for (const auto& item : list->items()) {
        const auto* data = item.string("publicKey");
        if (!data || std::ranges::count_if(item.members(), [](const auto& entry) {
                return entry.first == "publicKey";
            }) != 1) return false;
        auto key = ChatKey::parse(decode(*data));
        if (!key) return false;
        next->issuers.push_back(std::move(*key));
    }
    current_.store(std::move(next));
    return true;
}

bool ChatTrust::fresh(Clock::time_point now) const {
    const auto snapshot = current_.load();
    return snapshot && now < snapshot->expires;
}

bool ChatTrust::certificate(ChatKey::Bytes body, ChatKey::Bytes signature, Clock::time_point now) const {
    const auto snapshot = current_.load();
    return snapshot && now < snapshot->expires && std::ranges::any_of(snapshot->issuers, [&](const ChatKey& issuer) {
        return issuer.certificate(body, signature);
    });
}
} // namespace circuit::auth
