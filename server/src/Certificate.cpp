#include "Server.hpp"

#include <filesystem>
#include <fstream>

#ifdef MMO_OPENSSL
#include <openssl/ec.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509v3.h>
#endif

namespace MMOnline {
#ifdef MMO_OPENSSL
namespace {
namespace fs = std::filesystem;

template <typename T, void (*Free)(T*)> struct Deleter {
    void operator()(T* value) const {
        Free(value);
    }
};
using KeyContext = std::unique_ptr<EVP_PKEY_CTX, Deleter<EVP_PKEY_CTX, EVP_PKEY_CTX_free>>;
using Key = std::unique_ptr<EVP_PKEY, Deleter<EVP_PKEY, EVP_PKEY_free>>;
using Certificate = std::unique_ptr<X509, Deleter<X509, X509_free>>;

Key MakeKey() {
    KeyContext ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr));
    EVP_PKEY* key = nullptr;
    if (!ctx || EVP_PKEY_keygen_init(ctx.get()) != 1 ||
        EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx.get(), NID_X9_62_prime256v1) != 1 ||
        EVP_PKEY_keygen(ctx.get(), &key) != 1)
        return {};
    return Key(key);
}

bool AddExtension(X509* cert, int nid, const char* value) {
    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, cert, cert, nullptr, nullptr, 0);
    auto* extension = X509V3_EXT_conf_nid(nullptr, &ctx, nid, value);
    bool added = extension && X509_add_ext(cert, extension, -1) == 1;
    X509_EXTENSION_free(extension);
    return added;
}

// Self-signed. The games know it by the fingerprint in the address, so its names
// and its dates only matter to a player who trusts the file with MMO_TLS_CA.
Certificate MakeCertificate(EVP_PKEY* key) {
    Certificate cert(X509_new());
    unsigned char serial[16];
    if (!cert || RAND_bytes(serial, sizeof(serial)) != 1)
        return {};
    serial[0] = (serial[0] & 0x7F) | 0x40;
    auto* number = BN_bin2bn(serial, sizeof(serial), nullptr);
    bool numbered = number && BN_to_ASN1_INTEGER(number, X509_get_serialNumber(cert.get()));
    BN_free(number);
    auto* name = X509_NAME_new();
    bool named = name &&
                 X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const unsigned char*)"MM Online server", -1, -1,
                                            0) == 1 &&
                 X509_set_subject_name(cert.get(), name) == 1 && X509_set_issuer_name(cert.get(), name) == 1;
    X509_NAME_free(name);
    // The start lies a day back, for a player whose clock is behind.
    if (!numbered || !named || X509_set_version(cert.get(), 2) != 1 ||
        !X509_gmtime_adj(X509_getm_notBefore(cert.get()), -24 * 60 * 60) ||
        !X509_time_adj_ex(X509_getm_notAfter(cert.get()), 20 * 365, 0, nullptr) ||
        X509_set_pubkey(cert.get(), key) != 1 || !AddExtension(cert.get(), NID_basic_constraints, "critical,CA:TRUE") ||
        !AddExtension(cert.get(), NID_subject_key_identifier, "hash") ||
        !AddExtension(cert.get(), NID_subject_alt_name, "DNS:localhost,IP:127.0.0.1") ||
        X509_sign(cert.get(), key, EVP_sha256()) <= 0)
        return {};
    return cert;
}

bool StorePem(const std::string& path, EVP_PKEY* key, X509* cert) {
    std::unique_ptr<BIO, decltype(&BIO_free_all)> memory(BIO_new(BIO_s_mem()), BIO_free_all);
    char* data = nullptr;
    if (!memory || PEM_write_bio_PrivateKey(memory.get(), key, nullptr, nullptr, 0, nullptr, nullptr) != 1 ||
        PEM_write_bio_X509(memory.get(), cert) != 1)
        return false;
    long size = BIO_get_mem_data(memory.get(), &data);
    const std::string temporary = path + ".tmp";
    std::error_code ignored;
    try {
        fs::remove(temporary);
        {
            std::ofstream file(temporary, std::ios::binary);
            // Nobody else may read the key, so this comes before the content.
            fs::permissions(temporary, fs::perms::owner_read | fs::perms::owner_write);
            file.write(data, size);
            file.close();
            if (!file)
                throw std::runtime_error("write failed");
        }
        fs::rename(temporary, path);
        return true;
    } catch (const std::exception&) {
        fs::remove(temporary, ignored);
        return false;
    }
}
} // namespace

bool Server::LoadOwnCertificate() {
    const std::string path = m_statePath + ".tls-key.pem";
    std::error_code error;
    const bool exists = fs::exists(path, error);
    if (error) {
        Log("MMOnlineServer: could not read %s\n", path.c_str());
        return false;
    }
    // A damaged file stays: with another certificate no player could connect any more.
    if (!exists) {
        auto key = MakeKey();
        auto cert = key ? MakeCertificate(key.get()) : nullptr;
        if (!cert || !StorePem(path, key.get(), cert.get())) {
            Log("MMOnlineServer: could not make the certificate %s\n", path.c_str());
            return false;
        }
        Log("MMOnlineServer: made the certificate %s. Keep this file private\n", path.c_str());
    }
    m_tls = TlsStream::ServerContext(path.c_str(), path.c_str());
    if (m_tls)
        m_fingerprint = TlsStream::Fingerprint(SSL_CTX_get0_certificate(m_tls.get()));
    if (m_fingerprint.empty()) {
        Log("MMOnlineServer: could not use the certificate %s. Restore it, or delete it for a new one and give the "
            "players the new address\n",
            path.c_str());
        return false;
    }
    return true;
}
#else
bool Server::LoadOwnCertificate() {
    Log("MMOnlineServer: this build has no TLS. Start it with tls=0\n");
    return false;
}
#endif
} // namespace MMOnline
