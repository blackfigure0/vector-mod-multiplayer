#include "motion.hpp"

#include <miniz_tinfl.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "network/resource_hash.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace multiplayer {
namespace {

std::vector<char> read(const std::filesystem::path& path, std::size_t limit) {
    const auto size = std::filesystem::file_size(path);
    if (!size || size > limit) throw std::runtime_error("Invalid animation resource size");
    std::vector<char> data(static_cast<std::size_t>(size));
    std::ifstream stream(path, std::ios::binary);
    if (!stream.read(data.data(), static_cast<std::streamsize>(data.size())) || stream.peek() != EOF) {
        throw std::runtime_error("Could not read animation resource");
    }
    return data;
}

template<class T>
T word(const char* bytes) noexcept {
    T item{};
    std::memcpy(&item, bytes, sizeof(T));
    return item;
}


}

MotionCatalog::MotionCatalog(const std::filesystem::path& index, const std::filesystem::path& clips, Loading loading, LoadObserver observe) {
    const auto bytes = read(index, 128 * 1024);
    if (resource_sha256(bytes) != motion_catalog) throw std::runtime_error("Unknown animation catalog");
    const auto info = parse_json({bytes.data(), bytes.size()}, 128 * 1024);
    if (!info || !info->is_object() || info->at("schema") != 1) throw std::runtime_error("Invalid animation catalog");
    const auto weights = read(index.parent_path() / "macros.json", 64 * 1024);
    if (resource_sha256(weights) != "7ccfd4ace913480e0e682a0a9cbbd18548c406eeb31461e0a7c8f5cde27826f6")
        throw std::runtime_error("Unknown wardrobe weights");
    const auto terms = parse_json({weights.data(), weights.size()}, 64 * 1024);
    if (!terms || !terms->is_array()) throw std::runtime_error("Invalid wardrobe weights");
    for (const auto& term : *terms) {
        macros_.push_back({term.at(0).get<std::string>(), term.at(1).get<std::string>(), term.at(2).get<double>()});
    }
    compressed_ = read(clips, 32 * 1024 * 1024);
    for (const auto& value : info->at("files")) {
        const auto start = value.at("offset").get<std::size_t>();
        const auto size = value.at("size").get<std::size_t>();
        const auto frames = value.at("frames").get<std::size_t>();
        if (start > compressed_.size() || size > compressed_.size() - start || !frames || frames > 1024) {
            throw std::runtime_error("Invalid animation offsets");
        }
        files_.push_back({start, size, frames, value.at("sha256").get<std::string>()});
    }
    for (const auto& move : info->at("moves")) {
        const auto file = move.at("file").get<std::size_t>();
        if (file >= files_.size()) throw std::runtime_error("Invalid animation clip reference");
        moves_.push_back({move.at("name").get<std::string>(), file});
    }
    for (const auto& node : info->at("nodes")) {
        const auto id = names_.size();
        names_.emplace(node.get<std::string>(), id);
    }
    pivot_ = names_.at("NPivot");
    load_run_cycle();
    load_crouch_cycle();
    if (loading == Loading::background) {
        const std::array<std::string_view, 2> pinned_moves{"RunForward", "Crawling"};
        for (std::size_t i = 0; i < pinned_moves.size(); ++i) {
            const auto move = std::ranges::find(moves_, pinned_moves[i], &Move::name);
            if (move != moves_.end()) {
                clip(move->file);
                pinned_clips_[i] = move->file;
            }
        }
        rejected_clips_.resize(files_.size());
        loader_ = std::jthread([this, observe](std::stop_token stop) noexcept {
            try {
                load_clips(stop, observe);
            } catch (...) {
                loader_failed_.store(true);
            }
        });
    }
}

std::shared_ptr<const MotionCatalog::Clip> MotionCatalog::clip(std::size_t id) {
    std::lock_guard lock(cache_mutex_);
    const auto existing = std::ranges::find_if(cache_, [id](const auto& entry) { return entry->id == id; });
    if (existing != cache_.end()) {
        cache_.splice(cache_.begin(), cache_, existing);
        return cache_.front();
    }
    if (!loader_.joinable()) {
        cache_clip(decode_clip(id));
        return cache_.front();
    }
    if (!loader_failed_.load() && !rejected_clips_[id] && queued_clips_.size() < cache_capacity
        && std::ranges::find(queued_clips_, id) == queued_clips_.end()) {
        queued_clips_.push_back(id);
        cache_changed_.notify_one();
    }
    return {};
}

void MotionCatalog::cache_clip(std::shared_ptr<Clip> clip) {
    cache_.push_front(std::move(clip));
    if (cache_.size() <= cache_capacity) return;
    const auto victim = std::ranges::find_if(cache_.rbegin(), cache_.rend(), [&](const auto& entry) {
        return std::ranges::find(pinned_clips_, entry->id) == pinned_clips_.end();
    });
    cache_.erase(std::prev(victim.base()));
}

void MotionCatalog::load_clips(std::stop_token stop, LoadObserver observe) {
    std::unique_lock lock(cache_mutex_);
    while (cache_changed_.wait(lock, stop, [&] { return !queued_clips_.empty(); }) && !stop.stop_requested()) {
        const auto id = queued_clips_.front();
        auto reject = [&](std::string_view message) {
            if (!lock.owns_lock()) lock.lock();
            rejected_clips_[id] = true;
            if (!load_error_[0]) {
                const auto length = std::min(message.size(), load_error_.size() - 1);
                std::copy_n(message.data(), length, load_error_.data());
                load_error_[length] = 0;
            }
        };
        try {
            lock.unlock();
            if (observe) observe(LoadStage::decode);
            auto entry = decode_clip(id);
            lock.lock();
            if (observe) observe(LoadStage::cache);
            cache_clip(std::move(entry));
        } catch (const std::bad_alloc&) {
            reject("Could not allocate animation clip");
        } catch (const std::exception& failure) {
            reject(failure.what());
        } catch (...) {
            reject("Unknown animation loader error");
        }
        queued_clips_.pop_front();
    }
}

std::string MotionCatalog::take_load_error() {
    std::lock_guard lock(cache_mutex_);
    if (loader_failed_.load() && !std::exchange(failure_reported_, true)) return "Loader stopped";
    std::string error(load_error_.data());
    load_error_[0] = 0;
    return error;
}

std::shared_ptr<MotionCatalog::Clip> MotionCatalog::decode_clip(std::size_t id) const {
    const auto& file = files_.at(id);
    auto entry = std::make_shared<Clip>();
    auto& result = *entry;
    result.id = id;
    result.frames.resize(4 + file.frames * (5 + max_vertices * 12));
    result.keys.reserve(file.frames);
    const auto size = tinfl_decompress_mem_to_mem(result.frames.data(), result.frames.size(),
        compressed_.data() + file.start, file.size, TINFL_FLAG_PARSE_ZLIB_HEADER);
    if (size == TINFL_DECOMPRESS_MEM_TO_MEM_FAILED || size < 4
        || word<std::uint32_t>(result.frames.data()) != file.frames
        || resource_sha256(std::span(result.frames).first(size)) != file.hash) throw std::runtime_error("Corrupt animation clip");
    result.frames.resize(size);
    std::size_t cursor = 4;
    for (std::size_t i = 0; i < file.frames; ++i) {
        if (size - cursor < 5) throw std::runtime_error("Truncated animation key");
        const auto nodes = word<std::uint32_t>(result.frames.data() + cursor + 1);
        cursor += 5;
        if (nodes > max_vertices || size - cursor < nodes * 12) throw std::runtime_error("Invalid animation key");
        result.keys.emplace_back(cursor, nodes);
        cursor += nodes * 12;
    }
    if (cursor != size) throw std::runtime_error("Trailing animation data");
    return entry;
}

std::optional<MotionCatalog::Position> MotionCatalog::resolve(std::string_view name,
                                                              std::span<const Position> shape, unsigned depth) const {
    const auto found = names_.find(name);
    if (found != names_.end()) return shape[found->second];
    if (depth > 8) return {};
    Position result{};
    bool any{};
    for (const auto& edge : macros_) {
        if (edge.macro != name) continue;
        any = true;
        const auto child = resolve(edge.child, shape, depth + 1);
        if (!child) return {};
        for (std::size_t axis = 0; axis < 3; ++axis) result[axis] += (*child)[axis] * edge.weight;
    }
    if (!any) return {};
    return result;
}

std::optional<std::vector<MotionCatalog::Position>> MotionCatalog::shape(const Motion& motion, const Json& nodes,
                                                                          std::vector<size_t>* unmapped,
                                                                          std::optional<double> sample_fraction,
                                                                          double* support, bool cyclic) {
    if (!nodes.is_array() || nodes.empty() || nodes.size() > max_vertices || motion.animation >= moves_.size()
        || !motion.frame || !motion.step || motion.step > motion.divisions || motion.divisions > 16
        || (motion.direction != -1 && motion.direction != 1)) return {};
    const auto entry = clip(moves_[motion.animation].file);
    if (!entry) return {};
    const auto& keys = *entry;
    if (keys.keys.size() < 3 || motion.frame >= keys.keys.size()) return {};
    const size_t next = motion.frame + 1;
    if (next >= keys.keys.size() && !cyclic) return {};
    const auto first = keys.keys[motion.frame - 1], middle = keys.keys[motion.frame];
    const auto last = keys.keys[next < keys.keys.size() ? next : 1];
    if (first.second != names_.size() || middle.second != names_.size() || last.second != names_.size()) return {};
    std::array<Position, max_vertices> shape{};
    const auto fraction = sample_fraction.value_or(static_cast<double>(motion.step) / motion.divisions);
    const auto left = (1 - fraction) * (1 - fraction) / 2, right = fraction * fraction / 2;
    for (std::size_t node = 0; node < names_.size(); ++node) {
        for (std::size_t axis = 0; axis < 3; ++axis) {
            const auto offset = node * 12 + axis * 4;
            const double a = word<float>(keys.frames.data() + first.first + offset);
            const double b = word<float>(keys.frames.data() + middle.first + offset);
            const double c = word<float>(keys.frames.data() + last.first + offset);
            shape[node][axis] = a * left + b * (1 - left - right) + c * right;
        }
    }
    const auto pivot = shape[pivot_];
    for (auto& p : std::span(shape).first(names_.size())) {
        p = {(p[0] - pivot[0]) * motion.direction, -(p[1] - pivot[1]), p[2] - pivot[2]};
    }
    if (support) {
        const auto found = names_.find("DetectorH");
        if (found == names_.end()) return {};
        *support = shape[found->second][1];
    }
    std::vector<Position> result;
    result.reserve(nodes.size());
    for (const auto& node : nodes) {
        if (!node.is_string()) return {};
        const auto point = resolve(node.get_ref<const std::string&>(), shape);
        if (!point) {
            if (!unmapped) return {};
            unmapped->push_back(result.size());
        }
        result.push_back(point.value_or(Position{}));
    }
    return result;
}

namespace {
constexpr unsigned crawl_cycle_keys = 15;
constexpr double crawl_keys_per_second = 24.;
}

void MotionCatalog::load_run_cycle() {
    const auto run = std::ranges::find(moves_, "RunForward", &Move::name);
    if (run == moves_.end()) return;
    const auto cycle_keys = files_[run->file].frames - 1;
    constexpr unsigned subdivisions = 12;
    constexpr double matching_crawl_key = 7.;
    Motion motion{};
    motion.animation = static_cast<uint16_t>(run - moves_.begin());
    motion.direction = motion.step = motion.divisions = 1;
    const Json nodes = Json::array({"NAnkle_1", "NAnkle_2"});
    run_cycle_.reserve(cycle_keys * subdivisions);
    for (size_t i = 0; i < cycle_keys * subdivisions; ++i) {
        motion.frame = static_cast<uint16_t>(1 + i / subdivisions);
        const auto fraction = static_cast<double>(i % subdivisions) / subdivisions;
        double height{};
        const auto points = shape(motion, nodes, nullptr, fraction, &height, true);
        if (!points) throw std::runtime_error("Invalid RunForward ankle samples");
        const auto progress = static_cast<double>(i) / (cycle_keys * subdivisions);
        const auto crawl_time = (matching_crawl_key + progress * crawl_cycle_keys) / crawl_keys_per_second;
        const auto& a = points->front();
        const auto& b = points->back();
        run_cycle_.push_back({{Point{a[0], a[1]}, Point{b[0], b[1]}}, {crawl_time, height}});
    }
}

std::optional<MotionCatalog::RunStride> MotionCatalog::match_run_stride(const std::array<Point, 2>& ankles) const noexcept {
    constexpr double max_squared_error = 16.;
    double best = max_squared_error;
    std::optional<RunStride> result;
    for (const auto& sample : run_cycle_) {
        double error = 0.;
        for (size_t foot = 0; foot < ankles.size(); ++foot) {
            const auto dx = sample.ankles[foot][0] - ankles[foot][0];
            const auto dy = sample.ankles[foot][1] - ankles[foot][1];
            error += dx * dx + dy * dy;
        }
        if (error < best) {
            best = error;
            result = sample.stride;
        }
    }
    return result;
}

std::optional<MotionCatalog::CrouchShape> MotionCatalog::crouch(const Json& names, double seconds, int direction) {
    const auto animation = std::ranges::find(moves_, "Crawling", &Move::name);
    if (animation == moves_.end() || !std::isfinite(seconds) || seconds < 0) return {};
    const auto sample = std::fmod(seconds, crawl_cycle_keys / crawl_keys_per_second) * crawl_keys_per_second;
    const auto index = std::min(static_cast<unsigned>(sample), crawl_cycle_keys - 1);
    Motion motion{};
    motion.animation = static_cast<uint16_t>(animation - moves_.begin());
    motion.frame = static_cast<uint16_t>(1 + index);
    motion.step = motion.divisions = 1;
    motion.direction = direction < 0 ? -1 : 1;
    CrouchShape result;
    auto points = shape(motion, names, &result.unmapped, sample - index, &result.support_height, true);
    if (!points) return {};
    result.points = std::move(*points);
    return result;
}

void MotionCatalog::load_crouch_cycle() {
    static const auto ankles = Json::array({"NAnkle_1", "NAnkle_2"});
    for (std::size_t side = 0; side < crouch_cycle_.size(); ++side) {
        auto& samples = crouch_cycle_[side];
        samples.reserve(crawl_cycle_keys);
        for (unsigned key = 0; key < crawl_cycle_keys; ++key) {
            const auto time = key / crawl_keys_per_second;
            const auto pose = crouch(ankles, time, side ? 1 : -1);
            if (!pose || !pose->unmapped.empty()) break;
            samples.push_back({{pose->points[0][0] - pose->points[1][0], pose->points[0][1] - pose->points[1][1]}, time});
        }
    }
}

double MotionCatalog::crouch_start_time(Point ankle_separation, int direction) {
    double best_time = 0., best_error = std::numeric_limits<double>::infinity();
    for (const auto& sample : crouch_cycle_[direction < 0 ? 0 : 1]) {
        const auto dx = sample.ankle_separation[0] - ankle_separation[0];
        const auto dy = sample.ankle_separation[1] - ankle_separation[1];
        const auto error = dx * dx + dy * dy;
        if (error < best_error) {
            best_error = error;
            best_time = sample.time;
        }
    }
    return best_time;
}

std::optional<double> MotionCatalog::support_height(std::string_view animation, unsigned frame, unsigned step, unsigned divisions) {
    if (!frame || frame > UINT16_MAX || !step || step > divisions || divisions > 16) return {};
    const auto move = std::ranges::find(moves_, animation, &Move::name);
    if (move == moves_.end()) return {};
    Motion motion{};
    motion.animation = static_cast<uint16_t>(move - moves_.begin());
    motion.frame = static_cast<uint16_t>(frame);
    motion.step = static_cast<uint8_t>(step);
    motion.divisions = static_cast<uint8_t>(divisions);
    motion.direction = 1;
    static const auto detector = Json::array({"DetectorH"});
    const auto native = shape(motion, detector, nullptr, std::nullopt, nullptr, animation == "RunForward");
    return native ? std::optional(native->front()[1]) : std::nullopt;
}

std::optional<Pose> MotionCatalog::expand(const Motion& motion, const PlayerState& player) {
    if (!matches(motion, player) || !player.mesh->contains("node_names")) return {};
    auto coordinates = shape(motion, player.mesh->at("node_names"));
    if (!coordinates) return {};
    for (const auto& [index, delta] : motion.corrections) {
        if (index >= coordinates->size()) return {};
        for (std::size_t axis = 0; axis < 3; ++axis) (*coordinates)[index][axis] += delta[axis];
    }
    Pose pose;
    pose.player = motion.player;
    pose.epoch = motion.epoch;
    pose.sequence = motion.sequence;
    pose.stamp = motion.stamp;
    pose.anchor = {motion.root[0], motion.root[1]};
    pose.level = player.level_hash;
    pose.mesh = player.mesh_hash;
    pose.vertices.reserve(coordinates->size());
    pose.depths.reserve(coordinates->size());
    for (const auto& p : *coordinates) {
        pose.vertices.push_back({p[0] + motion.root[0], p[1] + motion.root[1]});
        pose.depths.push_back(static_cast<float>(p[2] + motion.root[2]));
    }
    return pose;
}

std::optional<std::string> MotionCatalog::compress(const Pose& pose, const Json& mesh, std::string_view animation,
                                                     unsigned frame, unsigned step, unsigned divisions, int direction, bool packed) {
    if (!frame || frame > UINT16_MAX || !step || step > divisions || divisions > 16 || pose.depths.size() != pose.vertices.size()
        || !mesh.contains("node_names") || (direction != -1 && direction != 1)) return {};
    const auto move = std::ranges::find(moves_, animation, &Move::name);
    if (move == moves_.end()) return {};
    const auto& names = mesh.at("node_names");
    const auto pivot = std::ranges::find(names, Json("NPivot"));
    if (pivot == names.end() || names.size() != pose.vertices.size()) return {};
    Motion motion{};
    motion.player = pose.player;
    motion.epoch = pose.epoch;
    motion.sequence = pose.sequence;
    motion.stamp = pose.stamp;
    motion.root = {pose.anchor[0], pose.anchor[1], pose.depths[static_cast<size_t>(pivot - names.begin())]};
    if (!std::ranges::all_of(motion.root, [](double value) { return std::abs(value) <= 1e7; })) return {};
    motion.animation = static_cast<uint16_t>(move - moves_.begin());
    motion.frame = static_cast<uint16_t>(frame);
    motion.step = static_cast<uint8_t>(step);
    motion.divisions = static_cast<uint8_t>(divisions);
    motion.direction = static_cast<int8_t>(direction);
    const auto shape = this->shape(motion, names);
    if (!shape) return {};
    for (std::size_t i = 0; i < names.size(); ++i) {
        const auto& p = (*shape)[i];
        std::array residual{pose.vertices[i][0] - motion.root[0] - p[0],
                            pose.vertices[i][1] - motion.root[1] - p[1], pose.depths[i] - motion.root[2] - p[2]};
        if (!std::ranges::all_of(residual, [](double value) { return std::abs(value) <= 1e7; })) return {};
        if (residual[0]*residual[0] + residual[1]*residual[1] + residual[2]*residual[2] <= .23*.23) continue;
        for (auto& value : residual) {
            value = std::nearbyint(value * 4.) / 4.;
            if (std::abs(value * 4.) > 32767) return {};
        }
        motion.corrections.emplace_back(static_cast<uint8_t>(i), residual);
    }
    if (!motion.corrections.empty()) motion.nodes = static_cast<uint8_t>(names.size());
    return encode_motion(motion, packed);
}

}