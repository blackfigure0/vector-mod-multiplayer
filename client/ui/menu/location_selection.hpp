#pragma once

#include <vmod/sdk.hpp>

namespace multiplayer {

class LocationSelection {
public:
    enum class Result { idle, pending, ready, failed };

    explicit LocationSelection(const vmod_api& api) : api_(api) {}

    void start(double now) noexcept {
        pending_ = true;
        token_ = 0;
        deadline_ = now + 12.;
        retry_at_ = now;
    }

    Result tick(const vmod_scene_frame& scene, double now, bool connected, uint32_t activity) {
        if (!pending_) return Result::idle;
        if (!connected || activity > 1) return finish(Result::idle);
        if (now >= deadline_) return finish(Result::failed);
        if (token_) {
            uint32_t result{};
            const auto status = api_.poll_scene(api_.context, token_, &result);
            if (status == VMOD_OK && result <= VMOD_SCENE_CALLED) return Result::pending;
            if (status == VMOD_OK && result == VMOD_SCENE_READY) return finish(Result::ready);
            token_ = 0;
        }
        if (now < retry_at_ || scene.state != VMOD_SCENE_MENU || !scene.generation) return Result::pending;
        vmod_token token{};
        const auto status = api_.request_scene(api_.context, scene.generation, VMOD_SCENE_SELECT_LOCATION, {}, &token);
        if (status == VMOD_OK && token) token_ = token;
        else if (status != VMOD_LIMIT && status != VMOD_NOT_FOUND) return finish(Result::failed);
        retry_at_ = now + .25;
        return Result::pending;
    }

private:
    Result finish(Result result) noexcept {
        pending_ = false;
        token_ = 0;
        return result;
    }

    const vmod_api& api_;
    bool pending_{};
    vmod_token token_{};
    double deadline_{};
    double retry_at_{};
};

}