#include "browser_return.hpp"

#include <httplib.h>

#include <iostream>
#include <stdexcept>

using namespace multiplayer;

void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

int main() {
    try {
        std::string origin;
        {
            BrowserReturn browser;
            const auto address = browser.address();
            const auto offset = address.find('/', 7);
            origin = address.substr(0, offset);
            const auto path = address.substr(offset);
            httplib::Client client(origin);
            auto wrong = client.Get("/discord/wrong?code=" + std::string(64, 'a'));
            check(wrong && wrong->status == 404 && !browser.take(), "Unexpected callback route accepted");
            auto bad = client.Get(path + "?code=invalid");
            check(bad && bad->status == 400 && !browser.take(), "Invalid callback result accepted");
            auto duplicate = client.Get(path + "?code=" + std::string(64, 'a') + "&code=" + std::string(64, 'a'));
            check(duplicate && duplicate->status == 400 && !browser.take(), "Ambiguous callback accepted");
            auto hostile = client.Get(path + "?code=" + std::string(64, 'a'), httplib::Headers{{"Host", "untrusted.example"}});
            check(hostile && hostile->status == 400 && !browser.take(), "Untrusted host accepted");
            auto valid = client.Get(path + "?code=" + std::string(64, 'a'));
            check(valid && valid->status == 200 && valid->get_header_value("Referrer-Policy") == "no-referrer",
                "Browser callback failed");
            auto result = browser.take();
            check(result && result->error.empty() && result->code == std::string(64, 'a'), "Missing browser return");
            auto replay = client.Get(path + "?code=" + std::string(64, 'a'));
            check(replay && replay->status == 409, "Browser callback replay accepted");
        }
        httplib::Client closed(origin);
        check(!closed.Get("/"), "Stopped callback is still listening");
        BrowserReturn cancelled;
        const auto address = cancelled.address();
        const auto offset = address.find('/', 7);
        httplib::Client client(address.substr(0, offset));
        auto denied = client.Get(address.substr(offset) + "?error=denied");
        check(denied && denied->status == 200 && cancelled.take()->error == "denied", "Browser denial was ignored");
        std::cout << "PASS local browser return, malformed requests, host binding, replay, denial and listener cleanup\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}