#pragma once

#include <memory>
#include <optional>
#include <string>

namespace multiplayer {

struct BrowserResult {
    std::string code;
    std::string error;
};

class BrowserReturn final {
public:
    BrowserReturn();
    ~BrowserReturn();
    BrowserReturn(const BrowserReturn&) = delete;
    BrowserReturn& operator=(const BrowserReturn&) = delete;
    std::string address() const;
    std::optional<BrowserResult> take();

private:
    struct State;
    std::unique_ptr<State> state_;
};

}