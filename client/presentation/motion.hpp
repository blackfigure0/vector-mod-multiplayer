#pragma once

#include "replication/replication.hpp"

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <list>
#include <memory>
#include <thread>

namespace multiplayer {

class MotionCatalog {
public:
    using Position = std::array<double, 3>;
    struct CrouchShape {
        std::vector<Position> points;
        std::vector<size_t> unmapped;
        double support_height{};
    };

    enum class Loading { immediate, background };
    enum class LoadStage { decode, cache };
    using LoadObserver = void (*)(LoadStage);
    explicit MotionCatalog(const std::filesystem::path& index, const std::filesystem::path& clips,
                           Loading loading = Loading::immediate, LoadObserver observe = nullptr);
    std::string take_load_error();
    std::optional<Pose> expand(const Motion& motion, const PlayerState& player);
    std::optional<CrouchShape> crouch(const Json& names, double seconds, int direction);
    double crouch_start_time(Point ankle_separation, int direction);
    struct RunStride {
        double crawl_time, support_height;
    };
    std::optional<RunStride> match_run_stride(const std::array<Point, 2>& ankles) const noexcept;
    std::optional<double> support_height(std::string_view animation, unsigned frame, unsigned step, unsigned divisions);
    std::optional<std::string> compress(const Pose&, const Json& mesh, std::string_view animation,
                                        unsigned frame, unsigned step, unsigned divisions, int direction, bool packed = false);

private:
    struct File {
        std::size_t start, size, frames;
        std::string hash;
    };
    struct Clip {
        std::size_t id;
        std::vector<char> frames;
        std::vector<std::pair<std::size_t, unsigned>> keys;
    };
    struct Move { std::string name; std::size_t file; };
    struct RunSample {
        std::array<Point, 2> ankles;
        RunStride stride;
    };
    struct CrouchSample {
        Point ankle_separation;
        double time;
    };

    void load_run_cycle();
    void load_crouch_cycle();
    static constexpr std::size_t cache_capacity = 12;
    std::shared_ptr<const Clip> clip(std::size_t);
    std::shared_ptr<Clip> decode_clip(std::size_t) const;
    void cache_clip(std::shared_ptr<Clip>);
    void load_clips(std::stop_token, LoadObserver);
    std::optional<std::vector<Position>> shape(const Motion&, const Json& nodes, std::vector<size_t>* unmapped = nullptr,
                                               std::optional<double> sample_fraction = std::nullopt,
                                               double* support = nullptr, bool cyclic = false);
    std::optional<Position> resolve(std::string_view, std::span<const Position>, unsigned depth = 0) const;

    struct Edge { std::string macro, child; double weight; };
    std::vector<Edge> macros_;
    std::vector<char> compressed_;
    std::vector<File> files_;
    std::vector<Move> moves_;
    std::map<std::string, std::size_t, std::less<>> names_;
    std::size_t pivot_{};
    std::vector<RunSample> run_cycle_;
    std::array<std::vector<CrouchSample>, 2> crouch_cycle_;
    std::array<std::optional<std::size_t>, 2> pinned_clips_{};
    std::list<std::shared_ptr<const Clip>> cache_;
    std::deque<std::size_t> queued_clips_;
    std::vector<bool> rejected_clips_;
    std::array<char, 256> load_error_{};
    std::atomic<bool> loader_failed_{};
    bool failure_reported_{};
    std::mutex cache_mutex_;
    std::condition_variable_any cache_changed_;
    std::jthread loader_;
};

}