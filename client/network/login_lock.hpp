#pragma once

#include "bridge_pipe.hpp"

namespace multiplayer {

class LoginLock {
public:
    explicit LoginLock(std::string_view origin);
    ~LoginLock() { ReleaseMutex(mutex_.get()); }

private:
    Handle mutex_;
};

}