#include "local_certificate.hpp"

#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wincrypt.h>
#include <ncrypt.h>
#endif

namespace multiplayer {
namespace {

#ifdef _WIN32

void write_new_file(const std::filesystem::path& path, const std::string& text) {
    auto temporary = path;
    temporary += L".tmp." + std::to_wstring(GetCurrentProcessId());
    const auto file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot create the local certificate file");
    DWORD written{};
    const bool saved = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr)
        && written == text.size() && FlushFileBuffers(file);
    const bool closed = CloseHandle(file) != FALSE;
    if (saved && closed && MoveFileW(temporary.c_str(), path.c_str())) return;
    std::filesystem::remove(temporary);
    throw std::runtime_error("Cannot publish the local certificate file");
}

class KeyHandle {
public:
    KeyHandle() = default;
    ~KeyHandle() {
        if (handle) NCryptFreeObject(handle);
    }
    KeyHandle(KeyHandle&& other) noexcept : handle(std::exchange(other.handle, 0)) {}
    KeyHandle(const KeyHandle&) = delete;
    KeyHandle& operator=(const KeyHandle&) = delete;

    NCRYPT_HANDLE handle{};
};

class CertificateHandle {
public:
    explicit CertificateHandle(PCCERT_CONTEXT context) : context(context) {}
    ~CertificateHandle() {
        if (context) CertFreeCertificateContext(context);
    }
    CertificateHandle(const CertificateHandle&) = delete;
    CertificateHandle& operator=(const CertificateHandle&) = delete;

    PCCERT_CONTEXT context;
};

void require(SECURITY_STATUS status, const char* operation) {
    if (status != ERROR_SUCCESS) throw std::runtime_error(std::string(operation) + " failed");
}

std::string pem(std::string_view label, const BYTE* data, DWORD size) {
    DWORD length{};
    constexpr DWORD format = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCR;
    if (!CryptBinaryToStringA(data, size, format, nullptr, &length)) throw std::runtime_error("Cannot encode PEM");
    std::string body(length, '\0');
    if (!CryptBinaryToStringA(data, size, format, body.data(), &length)) throw std::runtime_error("Cannot encode PEM");
    body.resize(length);
    while (!body.empty() && (body.back() == '\0' || body.back() == '\n')) body.pop_back();
    return "-----BEGIN " + std::string(label) + "-----\n" + body + "\n-----END " + std::string(label) + "-----\n";
}

KeyHandle exportable_key() {
    KeyHandle provider;
    require(NCryptOpenStorageProvider(&provider.handle, MS_KEY_STORAGE_PROVIDER, 0), "Open key storage provider");
    KeyHandle key;
    require(NCryptCreatePersistedKey(provider.handle, &key.handle, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0, 0),
            "Create local server key");
    DWORD policy = NCRYPT_ALLOW_EXPORT_FLAG | NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG;
    require(NCryptSetProperty(key.handle, NCRYPT_EXPORT_POLICY_PROPERTY, reinterpret_cast<PBYTE>(&policy),
                              sizeof(policy), NCRYPT_PERSIST_FLAG), "Allow local server key export");
    require(NCryptFinalizeKey(key.handle, 0), "Finalize local server key");
    return key;
}

std::vector<BYTE> subject_name() {
    constexpr auto subject = L"CN=Vector Multiplayer local server";
    DWORD size{};
    if (!CertStrToNameW(X509_ASN_ENCODING, subject, CERT_X500_NAME_STR, nullptr, nullptr, &size, nullptr))
        throw std::runtime_error("Cannot encode the certificate subject");
    std::vector<BYTE> encoded(size);
    if (!CertStrToNameW(X509_ASN_ENCODING, subject, CERT_X500_NAME_STR, nullptr, encoded.data(), &size, nullptr))
        throw std::runtime_error("Cannot encode the certificate subject");
    encoded.resize(size);
    return encoded;
}

SYSTEMTIME years_from_now(int years) {
    SYSTEMTIME time{};
    GetSystemTime(&time);
    time.wYear = static_cast<WORD>(time.wYear + years);
    if (time.wMonth == 2 && time.wDay == 29) time.wDay = 28;
    return time;
}

void generate(const CertificateFiles& files) {
    auto key = exportable_key();
    auto name = subject_name();
    CERT_NAME_BLOB subject{static_cast<DWORD>(name.size()), name.data()};
    CRYPT_ALGORITHM_IDENTIFIER signature{const_cast<LPSTR>(szOID_ECDSA_SHA256), {}};
    auto start = years_from_now(0);
    start.wYear = static_cast<WORD>(start.wYear - 1);
    auto end = years_from_now(10);
    const CertificateHandle certificate(CertCreateSelfSignCertificate(
        key.handle, &subject, CERT_CREATE_SELFSIGN_NO_KEY_INFO, nullptr, &signature, &start, &end, nullptr));
    if (!certificate.context) throw std::runtime_error("Cannot create the local server certificate");
    DWORD size{};
    require(NCryptExportKey(key.handle, 0, NCRYPT_PKCS8_PRIVATE_KEY_BLOB, nullptr, nullptr, 0, &size, 0),
            "Export local server key");
    std::vector<BYTE> private_key(size);
    require(NCryptExportKey(key.handle, 0, NCRYPT_PKCS8_PRIVATE_KEY_BLOB, nullptr, private_key.data(), size, &size, 0),
            "Export local server key");
    write_new_file(files.private_key, pem("PRIVATE KEY", private_key.data(), size));
    try {
        write_new_file(files.certificate, pem("CERTIFICATE", certificate.context->pbCertEncoded,
                                              certificate.context->cbCertEncoded));
    } catch (...) {
        std::filesystem::remove(files.private_key);
        throw;
    }
}

#else

void generate(const CertificateFiles&) {
    throw std::runtime_error("Set certificate and private_key for a local server on this platform");
}

#endif

}

CertificateFiles local_certificate_files(const std::filesystem::path& directory) {
    return {directory / "local-certificate.pem", directory / "local-private-key.pem"};
}

void ensure_local_certificate(const CertificateFiles& files) {
    const bool certificate = std::filesystem::exists(files.certificate);
    const bool private_key = std::filesystem::exists(files.private_key);
    if (certificate && private_key) return;
    if (certificate || private_key) throw std::runtime_error("Local server certificate files are incomplete");
    generate(files);
}

}