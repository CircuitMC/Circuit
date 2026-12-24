// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "check.hpp"
#include <circuit/protocol/codec.hpp>
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <memory>

namespace circuit::test {
struct TestSigner {
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key{EVP_RSA_gen(2048), EVP_PKEY_free};
    protocol::Bytes der() const {
        require(key != nullptr, "fresh fixture key");
        const int n = i2d_PUBKEY(key.get(), nullptr);
        require(n > 0, "public key size");
        protocol::Bytes data(n);
        auto* p = reinterpret_cast<unsigned char*>(data.data());
        require(i2d_PUBKEY(key.get(), &p) == n, "export fixture public key");
        return data;
    }
    protocol::Bytes sign(const EVP_MD* md, const protocol::Bytes& bytes) const {
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
        protocol::Bytes result(256);
        auto n = result.size();
        require(ctx && EVP_DigestSignInit(ctx.get(), nullptr, md, nullptr, key.get()) == 1 &&
            EVP_DigestSign(ctx.get(), reinterpret_cast<unsigned char*>(result.data()), &n,
                reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size()) == 1 && n == 256, "fixture signature");
        return result;
    }
    std::string directory() const {
        const auto data = der();
        std::string base64(4 * ((data.size() + 2) / 3) + 1, '\0');
        const auto n = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(base64.data()),
            reinterpret_cast<const unsigned char*>(data.data()), static_cast<int>(data.size()));
        require(n > 0, "encode public material");
        base64.resize(n);
        return R"({"playerCertificateKeys":[{"publicKey":")" + base64 + R"("}]})";
    }
};

} // namespace circuit::test
