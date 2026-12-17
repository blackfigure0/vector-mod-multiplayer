#include "local_certificate.hpp"
#include "../test.hpp"

#include <chrono>
#include <filesystem>

using namespace multiplayer;

namespace {

void retry_after_failed_certificate_publication() {
    namespace fs = std::filesystem;
    const auto folder = fs::temp_directory_path() /
        ("vector-certificate-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    CHECK(fs::create_directory(folder));
    try {
        const auto files = local_certificate_files(folder);
        bool failed = false;
        try {
            ensure_local_certificate({folder / "missing" / "certificate.pem", files.private_key});
        } catch (const std::runtime_error&) {
            failed = true;
        }
        CHECK(failed && fs::is_empty(folder));
        ensure_local_certificate(files);
        CHECK(fs::file_size(files.certificate) > 0 && fs::file_size(files.private_key) > 0);
        const auto key_time = fs::last_write_time(files.private_key);
        ensure_local_certificate(files);
        CHECK(fs::last_write_time(files.private_key) == key_time);
        fs::remove(files.certificate);
        failed = false;
        try {
            ensure_local_certificate(files);
        } catch (const std::runtime_error&) {
            failed = true;
        }
        CHECK(failed && fs::last_write_time(files.private_key) == key_time);
    } catch (...) {
        fs::remove_all(folder);
        throw;
    }
    fs::remove_all(folder);
}

}

int main() { return run_tests({retry_after_failed_certificate_publication}); }