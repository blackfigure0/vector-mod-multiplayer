#include "worker_link.hpp"
#include "remembered_login.hpp"
#ifdef MULTIPLAYER_SIMULATION
#include "authority/authority_wire.hpp"
#endif
#include "protocol/protocol.hpp"
#include "protocol/activity_wire.hpp"

#include <sddl.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace multiplayer {
namespace {

constexpr std::size_t limit = 128;

std::string disconnect_packet(bool sign_out) {
    return control({{"type", "disconnect"}, {"sign_out", sign_out}});
}

bool launcher_guards_children() noexcept {
    wchar_t enabled[2]{};
    if (GetEnvironmentVariableW(L"VECTOR_PLATFORM_CHILD_GRACE", enabled, 2) != 1 || enabled[0] != L'1') return false;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    if (!QueryInformationJobObject(nullptr, JobObjectExtendedLimitInformation, &limits, sizeof(limits), nullptr)) return false;
    const auto flags = limits.BasicLimitInformation.LimitFlags;
    return (flags & JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE)
        && !(flags & (JOB_OBJECT_LIMIT_BREAKAWAY_OK | JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK));
}

bool valid_packet(std::string_view data) noexcept {
    return !data.empty() && data.size() <= bridge_packet_limit;
}

std::pair<Handle, Handle> pipe(bool child_reads) {
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
    HANDLE read{}, write{};
    if (!CreatePipe(&read, &write, &attributes, 65536)) throw std::runtime_error("Could not open worker pipe");
    std::pair result{Handle(read), Handle(write)};
    if (!SetHandleInformation(child_reads ? write : read, HANDLE_FLAG_INHERIT, 0)) {
        throw std::runtime_error("Could not reserve worker pipe");
    }
    return result;
}

class HandleList {
public:
    explicit HandleList(std::array<HANDLE, 3>& handles) {
        SIZE_T size{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        if (!size || size > 65536) throw std::runtime_error("Invalid worker attribute list");
        storage_.resize((size + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
        list_ = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.data());
        if (!InitializeProcThreadAttributeList(list_, 1, 0, &size)) {
            throw std::runtime_error("Could not initialize worker attributes");
        }
        if (!UpdateProcThreadAttribute(list_, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(),
                                       sizeof(handles), nullptr, nullptr)) {
            DeleteProcThreadAttributeList(list_);
            throw std::runtime_error("Could not restrict inherited worker handles");
        }
    }

    ~HandleList() { DeleteProcThreadAttributeList(list_); }
    HandleList(const HandleList&) = delete;
    HandleList& operator=(const HandleList&) = delete;
    LPPROC_THREAD_ATTRIBUTE_LIST get() const noexcept { return list_; }

private:
    std::vector<std::max_align_t> storage_;
    LPPROC_THREAD_ATTRIBUTE_LIST list_{};
};

Handle restricted_token() {
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT, &token)) {
        throw std::runtime_error("Could not open the worker access token");
    }
    const Handle original(token);
    HANDLE restricted{};
    if (!CreateRestrictedToken(original.get(), DISABLE_MAX_PRIVILEGE, 0, nullptr, 0, nullptr, 0, nullptr, &restricted)) {
        throw std::runtime_error("Could not remove worker privileges");
    }
    Handle limited(restricted);
    PSID sid{};
    if (!ConvertStringSidToSidW(L"S-1-16-4096", &sid)) throw std::runtime_error("Could not create worker integrity label");
    const auto release = [](void* data) { LocalFree(data); };
    const std::unique_ptr<void, decltype(release)> owner(sid, release);
    TOKEN_MANDATORY_LABEL label{{sid, SE_GROUP_INTEGRITY}};
    if (!SetTokenInformation(limited.get(), TokenIntegrityLevel, &label, sizeof(label) + GetLengthSid(sid))) {
        throw std::runtime_error("Could not restrict worker integrity (Windows error " + std::to_string(GetLastError()) + ")");
    }
    return limited;
}

}

struct WorkerLink::Launch {
    std::shared_ptr<Session> session;
    std::string origin, saved;
    HMODULE module{};
};

DWORD WINAPI WorkerLink::run_thread(void* context) noexcept {
    const auto module = static_cast<Launch*>(context)->module;
    {
        std::unique_ptr<Launch> launch(static_cast<Launch*>(context));
        launch->session->run(std::move(launch->origin), std::move(launch->saved));
    }
    FreeLibraryAndExitThread(module, 0);
}

void WorkerLink::start(const std::filesystem::path& worker, std::string attach, bool restricted,
                       std::string login_origin, std::string saved_login) {
    if (!ready_to_start()) throw std::runtime_error("The previous multiplayer worker is still stopping. Try again.");
    if (!valid_packet(attach)) throw std::invalid_argument("Invalid worker attach packet");
    state_ = std::make_shared<Session>();
    auto [request_read, request_write] = pipe(true);
    auto [response_read, response_write] = pipe(false);
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
    Handle log(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &attributes, OPEN_EXISTING, 0, nullptr));
    if (!log) throw std::runtime_error("Could not open worker log device");
    std::array inherited{request_read.get(), response_write.get(), log.get()};
    HandleList handle_list(inherited);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = inherited[0];
    startup.StartupInfo.hStdOutput = inherited[1];
    startup.StartupInfo.hStdError = inherited[2];
    startup.lpAttributeList = handle_list.get();

    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    if (!launcher_guards_children()) limits.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    if (restricted) {
        limits.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        limits.ProcessMemoryLimit = 256u * 1024u * 1024u;
    }
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        throw std::runtime_error("Could not create worker lifetime guard");
    }
    PROCESS_INFORMATION info{};
    auto command = L"\"" + worker.native() + L"\" bridge";
    const auto folder = worker.parent_path();
    constexpr DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT;
    const auto started = restricted
        ? CreateProcessAsUserW(restricted_token().get(), worker.c_str(), command.data(), nullptr, nullptr,
                              TRUE, flags, nullptr, folder.c_str(), &startup.StartupInfo, &info)
        : CreateProcessW(worker.c_str(), command.data(), nullptr, nullptr, TRUE,
                         flags, nullptr, folder.c_str(), &startup.StartupInfo, &info);
    if (!started) {
        throw std::runtime_error("Could not start the multiplayer worker (Windows error " + std::to_string(GetLastError()) + ")");
    }
    Handle process(info.hProcess), thread(info.hThread);
    if (!AssignProcessToJobObject(job.get(), process.get()) || ResumeThread(thread.get()) == DWORD(-1)) {
        TerminateProcess(process.get(), 1);
        throw std::runtime_error("Could not guard or resume the multiplayer worker");
    }
    state_->process_ = std::move(process);
    job_ = std::move(job);
    state_->request_ = std::move(request_write);
    state_->response_ = std::move(response_read);
    try {
        state_->failure_.reset();
        state_->queue_diagnostics_ = {};
        state_->outgoing_.push_back(std::move(attach));
        state_->live_.store(true, std::memory_order_release);
        auto launch = std::make_unique<Launch>(Launch{state_, std::move(login_origin), std::move(saved_login)});
        HMODULE module{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&WorkerLink::run_thread), &module))
            throw std::runtime_error("Could not retain the worker module");
        launch->module = module;
        auto* context = launch.release();
        io_.reset(CreateThread(nullptr, 0, run_thread, context, 0, nullptr));
        if (!io_) {
            delete context;
            FreeLibrary(module);
            throw std::runtime_error("Could not start worker I/O");
        }
        ++launch_generation_;
    } catch (...) {
        request_stop();
        throw;
    }
}

bool WorkerLink::ready_to_start() noexcept {
    if (live()) return false;
    if (io_ && WaitForSingleObject(io_.get(), 0) != WAIT_OBJECT_0) return false;
    terminate_worker();
    if (state_->process_ && WaitForSingleObject(state_->process_.get(), 0) != WAIT_OBJECT_0) return false;
    io_.reset();
    close_pipes();
    return true;
}

void WorkerLink::terminate_worker() noexcept {
    if (!job_) return;
    if (state_->process_ && WaitForSingleObject(state_->process_.get(), 0) == WAIT_TIMEOUT
        && !TerminateJobObject(job_.get(), ERROR_CANCELLED)) {
        TerminateProcess(state_->process_.get(), ERROR_CANCELLED);
    }
    job_.reset();
}

void WorkerLink::request_stop() noexcept {
    if (io_) {
        state_->cancellation.request_stop();
    }
    {
        const std::scoped_lock lock(state_->mutex_);
        state_->live_.store(false, std::memory_order_release);
        state_->reconnecting_.store(false, std::memory_order_release);
        state_->outgoing_.clear();
        state_->controls_.clear();
        state_->poses_.clear();
        state_->latest_pose_.clear();
        state_->failure_.reset();
        state_->departing_ = false;
    }
    terminate_worker();
    if (io_) {
        CancelSynchronousIo(io_.get());
    }
}

void WorkerLink::stop() noexcept {
    if (live() && state_->process_) {
        try {
            if (disconnect()) WaitForSingleObject(state_->process_.get(), 500);
        } catch (const std::exception& error) {
            OutputDebugStringA(error.what());
        }
    }
    request_stop();
    if (io_ && WaitForSingleObject(io_.get(), 250) != WAIT_OBJECT_0) {
        OutputDebugStringA("Vector Multiplayer: waiting for worker cleanup in background\n");
        return;
    }
    io_.reset();
    close_pipes();
}

void WorkerLink::close_pipes() noexcept {
    state_->response_.reset();
    state_->request_.reset();
    state_->process_.reset();
}

bool WorkerLink::send(std::string data) {
    const std::scoped_lock lock(state_->mutex_);
    if (!live() || reconnecting() || state_->departing_ || state_->outgoing_.size() == limit || !valid_packet(data)) return false;
    state_->outgoing_.push_back(std::move(data));
    return true;
}

bool WorkerLink::send_batch(std::vector<std::string> messages) {
    if (!std::ranges::all_of(messages, valid_packet)) return false;
    const std::scoped_lock lock(state_->mutex_);
    if (!live() || reconnecting() || state_->departing_ || messages.size() > limit - state_->outgoing_.size()) return false;
    const auto previous_size = state_->outgoing_.size();
    try {
        for (auto& message : messages) state_->outgoing_.push_back(std::move(message));
    } catch (...) {
        while (state_->outgoing_.size() > previous_size) state_->outgoing_.pop_back();
        throw;
    }
    return true;
}

bool WorkerLink::disconnect(bool sign_out) {
    auto packet = disconnect_packet(sign_out);
    const std::scoped_lock lock(state_->mutex_);
    if (!live()) return false;
    if (state_->departing_) return true;
    if (state_->outgoing_.size() >= limit) return false;
    state_->outgoing_.push_back(std::move(packet));
    state_->departing_ = true;
    state_->signing_out_ = sign_out;
    state_->latest_pose_.clear();
    return true;
}

void WorkerLink::pose(std::string data) {
    const std::scoped_lock lock(state_->mutex_);
    if (live() && !reconnecting() && !state_->departing_ && valid_packet(data)) state_->latest_pose_ = std::move(data);
}

std::optional<std::string> WorkerLink::next_message(double* queued_seconds) {
    const std::scoped_lock lock(state_->mutex_);
    auto& queue = state_->controls_.empty() ? state_->poses_ : state_->controls_;
    if (!live() || queue.empty()) return {};
    auto message = std::move(queue.front());
    queue.pop_front();
    const auto residence = std::chrono::duration<double>(std::chrono::steady_clock::now() - message.received).count();
    state_->queue_diagnostics_.maximum_residence_seconds = std::max(state_->queue_diagnostics_.maximum_residence_seconds, residence);
    if (queued_seconds) *queued_seconds = residence;
    state_->reconnecting_.store(false, std::memory_order_release);
    return std::move(message.bytes);
}

WorkerQueueDiagnostics WorkerLink::queue_diagnostics() {
    const std::scoped_lock lock(state_->mutex_);
    auto result = state_->queue_diagnostics_;
    result.controls = state_->controls_.size();
    result.poses = state_->poses_.size();
    result.outgoing = state_->outgoing_.size();
    const auto now = std::chrono::steady_clock::now();
    for (const auto* queue : {&state_->controls_, &state_->poses_}) {
        for (const auto& message : *queue) result.oldest_seconds = std::max(result.oldest_seconds,
            std::chrono::duration<double>(now - message.received).count());
    }
    return result;
}

std::optional<WorkerLink::PoseSample> WorkerLink::pose_sample(std::string_view bytes) {
    PoseSample sample;
    if (bytes.starts_with("VSG1")) {
        const auto packet = read_activity_datagram(bytes);
        if (!packet) return {};
        sample.scoped = true;
        sample.generation = packet->generation;
        bytes = packet->payload;
    }
#ifdef MULTIPLAYER_SIMULATION
    if (bytes.starts_with("VAF2")) {
        const auto frame = simulation::read_authority_frame(bytes);
        if (frame.tick > UINT32_MAX) return {};
        sample.simulation_generation = frame.generation;
        sample.sequence = static_cast<std::uint32_t>(frame.tick);
        return sample;
    }
#endif
    if (motion_packet(bytes)) {
        const auto pose = decode_motion(bytes);
        if (!pose) return {};
        sample.player = pose->player;
        sample.epoch = pose->epoch;
        sample.sequence = pose->sequence;
    } else {
        const auto pose = decode_pose(bytes);
        if (!pose) return {};
        sample.player = pose->player;
        sample.epoch = pose->epoch;
        sample.sequence = pose->sequence;
    }
    return sample;
}

std::optional<WorkerFailure> WorkerLink::take_failure() {
    const std::scoped_lock lock(state_->mutex_);
    return std::exchange(state_->failure_, {});
}

void WorkerLink::Session::run(std::string origin, std::string saved) noexcept {
    const auto stop = cancellation.get_token();
    bool authenticating = !origin.empty();
    bool terminal_reported = false;
    PipeReader reader;
    const PollTimer idle{std::chrono::duration<double>{network_poll_interval}};
    const auto receive = [&]() {
        if (stop.stop_requested()) return false;
        auto message = reader.next(response_.get());
        if (!message) return false;
        const auto received = std::chrono::steady_clock::now();
        const bool reliable = message->starts_with('J') || message->starts_with("VSR1");
        const auto sample = reliable ? std::nullopt : pose_sample(*message);
        const auto report = reliable ? read_control(*message) : std::nullopt;
        const auto type = report ? report->value("type", Json{}) : Json{};
        if (authenticating && type == "bridge_discord" && report->value("url", "").empty()) {
            authenticating = false;
            if (report->value("revoked", false)) {
                erase_login(origin, saved);
                return true;
            }
            if (saved.empty()) {
                saved = report->value("remembered", "");
                if (!saved.empty()) save_login(origin, saved);
            }
            *message = control({{"type", "bridge_discord"}, {"url", ""}});
        }
        const bool reconnect = type == "bridge_reconnecting";
        const bool terminal = type == "bridge_status" && report->value("terminal", Json{}) == true;
        const std::scoped_lock lock(mutex_);
        if (stop.stop_requested()) return false;
        if (terminal) {
            const auto detail = report->find("text");
            const auto reason = report->find("reason");
            failure_ = WorkerFailure{
                detail != report->end() && detail->is_string() ? detail->get<std::string>() : std::string{},
                reason != report->end() && reason->is_string() ? reason->get<std::string>() : std::string{}};
            live_.store(false, std::memory_order_release);
            terminal_reported = true;
            return false;
        }
        if (reconnect) {
            reconnecting_.store(true, std::memory_order_release);
            outgoing_.clear();
            controls_.clear();
            poses_.clear();
            latest_pose_.clear();
            if (departing_) outgoing_.push_back(disconnect_packet(signing_out_));
        }
        if (sample) {
            const auto same_stream = [&](const Incoming& entry) {
                return entry.pose && entry.pose->same_stream(*sample);
            };
            const auto newest = std::find_if(poses_.rbegin(), poses_.rend(), same_stream);
            if (newest != poses_.rend() && (sample->epoch < newest->pose->epoch
                || (sample->epoch == newest->pose->epoch && sample->sequence <= newest->pose->sequence))) {
                ++queue_diagnostics_.reordered;
                return true;
            }
            if (std::ranges::count_if(poses_, same_stream) >= 2) {
                const auto oldest = std::ranges::find_if(poses_, same_stream);
                *oldest = std::move(*newest);
                *newest = {std::move(*message), received, sample};
                ++queue_diagnostics_.coalesced;
                return true;
            }
        }
        if (controls_.size() + poses_.size() == limit) {
            if (poses_.empty()) {
                if (reliable) throw std::runtime_error("Worker control queue overflow");
                ++queue_diagnostics_.dropped;
                return true;
            }
            poses_.pop_front();
            ++queue_diagnostics_.dropped;
        }
        (reliable ? controls_ : poses_).push_back({std::move(*message), received, sample});
        return true;
    };
    const auto next_outgoing = [&]() {
        const std::scoped_lock lock(mutex_);
        if (outgoing_.empty()) return std::exchange(latest_pose_, {});
        auto message = std::move(outgoing_.front());
        outgoing_.pop_front();
        return message;
    };
    const auto report_failure = [&](const char* diagnostic, const char* reason = "") noexcept {
        try {
            const std::scoped_lock lock(mutex_);
            if (!terminal_reported && (*reason || (!stop.stop_requested() && !departing_)))
                failure_ = WorkerFailure{diagnostic, reason};
        } catch (...) {
            OutputDebugStringA("Vector Multiplayer: could not record worker failure\n");
        }
    };
    try {
        const auto sign_out = disconnect_packet(true);
        while (!stop.stop_requested()) {
            for (unsigned index = 0; index < 64 && receive(); ++index) {}
            if (terminal_reported) break;
            if (reader.closed() || WaitForSingleObject(process_.get(), 0) != WAIT_TIMEOUT) {
                throw std::runtime_error("Worker response pipe closed or process exited");
            }
            if (stop.stop_requested()) break;
            auto message = next_outgoing();
            if (message.empty()) idle.wait();
            else {
                if (!saved.empty() && message == sign_out) {
                    erase_login(origin, saved);
                    saved.clear();
                }
                if (!write_packet(request_.get(), message)) throw std::runtime_error("Worker request pipe closed");
            }
        }
    } catch (const CredentialError& error) {
        report_failure(error.what(), "credential_error");
    } catch (const std::exception& error) {
        if (!stop.stop_requested()) {
            try {
                for (std::size_t i = 0; i < limit && receive(); ++i) {}
            } catch (const CredentialError& credential) {
                report_failure(credential.what(), "credential_error");
                terminal_reported = true;
            } catch (...) {
                OutputDebugStringA("Vector Multiplayer: could not drain final worker messages\n");
            }
        }
        report_failure(error.what());
    } catch (...) {
        report_failure("Unexpected multiplayer worker failure");
    }
    const std::scoped_lock lock(mutex_);
    live_.store(false, std::memory_order_release);
    reconnecting_.store(false, std::memory_order_release);
    outgoing_.clear();
    controls_.clear();
    poses_.clear();
    latest_pose_.clear();
    departing_ = false;
}

}