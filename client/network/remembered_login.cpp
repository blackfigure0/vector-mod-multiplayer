#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wincred.h>

#include "remembered_login.hpp"
#include "login_lock.hpp"

#include <memory>
#include <stdexcept>

namespace multiplayer {
namespace {

std::wstring target(std::string_view origin) {
    if (!origin.starts_with("https://") || origin.size() > 512)
        throw std::invalid_argument("Invalid sign-in origin");
    return L"Vector.Multiplayer/Discord/" + std::wstring(origin.begin(), origin.end());
}

bool valid(std::string_view token) {
    return token.size() == 64 && token.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

}

LoginLock::LoginLock(std::string_view origin) {
    std::uint64_t hash = 14695981039346656037ull;
    for (auto c : target(origin)) {
        if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        hash = (hash ^ c) * 1099511628211ull;
    }
    const auto name = L"Global\\Vector.Multiplayer.Login." + std::to_wstring(hash);
    mutex_.reset(CreateMutexW(nullptr, FALSE, name.c_str()));
    const auto status = mutex_ ? WaitForSingleObject(mutex_.get(), 3000) : WAIT_FAILED;
    if (status != WAIT_OBJECT_0 && status != WAIT_ABANDONED)
        throw CredentialError("Could not lock the saved sign-in");
}

std::string read_login(std::string_view origin) {
    PCREDENTIALW raw{};
    if (!CredReadW(target(origin).c_str(), CRED_TYPE_GENERIC, 0, &raw)) {
        if (GetLastError() == ERROR_NOT_FOUND) return {};
        throw CredentialError("Could not read the saved sign-in");
    }
    const std::unique_ptr<CREDENTIALW, decltype(&CredFree)> entry(raw, CredFree);
    if (!entry->CredentialBlob || entry->CredentialBlobSize != 64) return {};
    std::string value(reinterpret_cast<const char*>(entry->CredentialBlob), entry->CredentialBlobSize);
    return valid(value) ? value : std::string{};
}

void save_login(std::string_view origin, std::string_view token) {
    if (!valid(token)) throw std::invalid_argument("Invalid sign-in key");
    const LoginLock lock(origin);
    auto name = target(origin);
    CREDENTIALW item{};
    item.Type = CRED_TYPE_GENERIC;
    item.TargetName = name.data();
    item.Persist = CRED_PERSIST_LOCAL_MACHINE;
    item.CredentialBlobSize = static_cast<DWORD>(token.size());
    item.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(token.data()));
    if (!CredWriteW(&item, 0)) throw CredentialError("Could not save the sign-in");
}

void erase_login(std::string_view origin, std::string_view expected) {
    if (expected.empty()) return;
    const LoginLock lock(origin);
    if (read_login(origin) != expected) return;
    if (!CredDeleteW(target(origin).c_str(), CRED_TYPE_GENERIC, 0) && GetLastError() != ERROR_NOT_FOUND)
        throw CredentialError("Could not clear the saved sign-in");
}

}