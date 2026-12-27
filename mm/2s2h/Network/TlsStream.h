#pragma once

#include "sox.hpp"
#include <cstdlib>
#include <memory>
#include <string>

#ifdef MMO_OPENSSL
#include <openssl/err.h>
#include <openssl/ssl.h>
#endif

// One owner thread per stream. A negative result means retry, zero closes the connection.
class TlsStream {
#ifdef MMO_OPENSSL
  public:
    using Context = std::shared_ptr<SSL_CTX>;

  private:
    std::unique_ptr<SSL, decltype(&SSL_free)> ssl{ nullptr, SSL_free };
    size_t retrySize = 0;
    bool needsWrite = false;
    std::string pin;

    // Accepts exactly the certificate whose fingerprint the player entered. The
    // handshake itself proves that the server has the key of it.
    static int VerifyPin(X509_STORE_CTX* store, void* pin) {
        if (Fingerprint(X509_STORE_CTX_get0_cert(store)) == *static_cast<std::string*>(pin))
            return 1;
        X509_STORE_CTX_set_error(store, X509_V_ERR_CERT_REJECTED);
        return 0;
    }

    static Context MakeContext(bool server) {
        Context ctx(SSL_CTX_new(server ? TLS_server_method() : TLS_client_method()), SSL_CTX_free);
        if (!ctx || !SSL_CTX_set_min_proto_version(ctx.get(), TLS1_2_VERSION))
            return {};
        SSL_CTX_set_options(ctx.get(), SSL_OP_NO_COMPRESSION | SSL_OP_NO_RENEGOTIATION);
        SSL_CTX_set_mode(ctx.get(), SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
        return ctx;
    }

    int Result(int result) {
        if (result > 0)
            return result;
        int error = SSL_get_error(ssl.get(), result);
        needsWrite = error == SSL_ERROR_WANT_WRITE;
        if (needsWrite || error == SSL_ERROR_WANT_READ) {
#ifdef _WIN32
            WSASetLastError(WSAEWOULDBLOCK);
#else
            errno = EAGAIN;
#endif
            return -1;
        }
        return 0;
    }

  public:
    // The SHA-256 of the certificate in lower case hex, empty on an error.
    static std::string Fingerprint(X509* cert) {
        unsigned char digest[EVP_MAX_MD_SIZE];
        unsigned int size = 0;
        std::string out;
        if (!cert || X509_digest(cert, EVP_sha256(), digest, &size) != 1)
            return out;
        for (unsigned int i = 0; i < size; ++i) {
            out += "0123456789abcdef"[digest[i] >> 4];
            out += "0123456789abcdef"[digest[i] & 15];
        }
        return out;
    }

    static Context ServerContext(const char* cert, const char* key) {
        auto ctx = MakeContext(true);
        if (!ctx || !cert || !key || SSL_CTX_use_certificate_chain_file(ctx.get(), cert) != 1 ||
            SSL_CTX_use_PrivateKey_file(ctx.get(), key, SSL_FILETYPE_PEM) != 1 || !SSL_CTX_check_private_key(ctx.get()))
            return {};
        return ctx;
    }

    bool Start(SoxHandle socket, const Context& ctx) {
        ssl.reset(SSL_new(ctx.get()));
        if (!ssl || SSL_set_fd(ssl.get(), (int)socket) != 1)
            return false;
        SSL_set_accept_state(ssl.get());
        return true;
    }

    // With a fingerprint only that certificate is accepted, whatever its names are.
    bool Connect(SoxHandle socket, const std::string& host, const std::string& fingerprint) {
        auto ctx = MakeContext(false);
        if (!fingerprint.empty()) {
            if (!ctx)
                return false;
            pin = fingerprint;
            SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER, nullptr);
            SSL_CTX_set_cert_verify_callback(ctx.get(), VerifyPin, &pin);
            if (!Start(socket, ctx))
                return false;
            SSL_set_connect_state(ssl.get());
            return true;
        }
        const char* ca = std::getenv("MMO_TLS_CA");
        if (!ctx ||
            !(ca ? SSL_CTX_load_verify_locations(ctx.get(), ca, nullptr) : SSL_CTX_set_default_verify_paths(ctx.get())))
            return false;
        SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER, nullptr);
        if (!Start(socket, ctx))
            return false;
        SSL_set_connect_state(ssl.get());
        unsigned char address[16];
        if (inet_pton(AF_INET, host.c_str(), address) == 1 || inet_pton(AF_INET6, host.c_str(), address) == 1)
            return X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl.get()), host.c_str()) == 1;
#if OPENSSL_VERSION_NUMBER >= 0x40000000L
        const int verifyHost = SSL_set1_dnsname(ssl.get(), host.c_str());
#else
        const int verifyHost = SSL_set1_host(ssl.get(), host.c_str());
#endif
        return verifyHost == 1 && SSL_set_tlsext_host_name(ssl.get(), host.c_str()) == 1;
    }

    int Handshake() {
        ERR_clear_error();
        return Result(SSL_do_handshake(ssl.get()));
    }
    bool WantsWrite() const {
        return needsWrite;
    }
    bool Pending() const {
        return SSL_pending(ssl.get()) > 0;
    }
    int Read(char* data, size_t size) {
        ERR_clear_error();
        return Result(SSL_read(ssl.get(), data, (int)size));
    }
    int Write(const char* data, size_t size) {
        // More frames can have been queued since WANT_WRITE. Retry exactly the original bytes.
        if (!retrySize)
            retrySize = size;
        ERR_clear_error();
        int result = Result(SSL_write(ssl.get(), data, (int)retrySize));
        if (result >= 0)
            retrySize = 0;
        return result;
    }
#else
  public:
    using Context = std::shared_ptr<void>;
    static Context ServerContext(const char*, const char*) {
        return {};
    }
    bool Start(SoxHandle, const Context&) {
        return false;
    }
    bool Connect(SoxHandle, const std::string&, const std::string&) {
        return false;
    }
    int Handshake() {
        return 0;
    }
    bool WantsWrite() const {
        return false;
    }
    bool Pending() const {
        return false;
    }
    int Read(char*, size_t) {
        return 0;
    }
    int Write(const char*, size_t) {
        return 0;
    }
#endif
};
