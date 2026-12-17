#pragma once

#include <filesystem>

namespace multiplayer {

struct CertificateFiles {
    std::filesystem::path certificate;
    std::filesystem::path private_key;
};

CertificateFiles local_certificate_files(const std::filesystem::path& directory);
void ensure_local_certificate(const CertificateFiles& files);

}