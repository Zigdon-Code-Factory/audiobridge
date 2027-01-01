#include <WinSock2.h>
#include <Windows.h>
#include <dwmapi.h>
#include <ViGEm/Client.h>

#include "remote_input.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

using InputProtocol::Button;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

namespace {

// The client repeats held input every 100 ms, so this much silence means it is gone.
constexpr auto silence = milliseconds(600);
// Games treat a vanished controller as an event, so a short interruption only centers it.
constexpr auto unplugAfter = std::chrono::seconds(6);

bool isElevated(HWND window) {
    DWORD id = 0;
    GetWindowThreadProcessId(window, &id);
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
    if (!process) return false;
    const auto level = [](HANDLE of, DWORD& result) {
        HANDLE token = nullptr;
        if (!OpenProcessToken(of, TOKEN_QUERY, &token)) return false;
        alignas(void*) BYTE buffer[128];
        DWORD size = 0;
        const bool ok = GetTokenInformation(token, TokenIntegrityLevel, buffer, sizeof(buffer), &size) != 0;
        CloseHandle(token);
        if (!ok) return false;
        const PSID sid = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buffer)->Label.Sid;
        result = *GetSidSubAuthority(sid, DWORD(*GetSidSubAuthorityCount(sid) - 1));
        return true;
    };
    DWORD theirs = 0, ours = 0;
    // Windows also refuses to show the token of a process above our level.
    const bool readable = level(process, theirs);
    const bool refused = !readable && GetLastError() == ERROR_ACCESS_DENIED;
    const bool elevated = level(GetCurrentProcess(), ours) && (readable ? theirs > ours : refused);
    CloseHandle(process);
    return elevated;
}

// Whether the point shows the window itself or something it opened, such as a menu.
bool belongs(POINT at, HWND window) {
    const HWND hit = WindowFromPoint(at);
    if (!hit) return false;
    if (GetAncestor(hit, GA_ROOT) == window || GetAncestor(hit, GA_ROOTOWNER) == window) return true;
    wchar_t name[16]{};
    GetClassNameW(hit, name, 16);
    // Classic menus and drop-down lists have no owner.
    return (!wcscmp(name, L"#32768") || !wcscmp(name, L"ComboLBox")) &&
           GetWindowThreadProcessId(hit, nullptr) == GetWindowThreadProcessId(window, nullptr);
}

// False while the PC is locked or shows a security prompt.
bool inject(INPUT& input) { return SendInput(1, &input, sizeof(input)) == 1; }

void moveCursor(POINT to) {
    // Absolute, so Windows' pointer acceleration does not change where it ends up.
    const int left = GetSystemMetrics(SM_XVIRTUALSCREEN), top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN), height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (width <= 0 || height <= 0) return;
    const auto scaled = [](int64_t value, int64_t size) { return LONG((value * 65536 + size - 1) / size); };
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = scaled(to.x - left, width);
    input.mi.dy = scaled(to.y - top, height);
    input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    inject(input);
}

bool press(unsigned button, bool down) {
    static constexpr DWORD flags[InputProtocol::buttonCount][2] = {
        {MOUSEEVENTF_LEFTUP, MOUSEEVENTF_LEFTDOWN}, {MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_RIGHTDOWN},
        {MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_MIDDLEDOWN}};
    // SendInput means the physical buttons; the client means the main and the menu button.
    if (GetSystemMetrics(SM_SWAPBUTTON) && button < 2) button ^= 1;
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = flags[button][down ? 1 : 0];
    return inject(input);
}

void wheel(int amount, bool horizontal) {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.mouseData = DWORD(amount);
    input.mi.dwFlags = horizontal ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL;
    inject(input);
}

} // namespace

class RemoteInput::PadBus {
public:
    PadBus() : client_(vigem_alloc()) {
        if (client_ && !VIGEM_SUCCESS(vigem_connect(client_))) {
            vigem_free(client_);
            client_ = nullptr;
        }
    }
    ~PadBus() {
        if (!client_) return;
        vigem_disconnect(client_);
        vigem_free(client_);
    }
    PVIGEM_CLIENT client() const { return client_; }
    int pads = 0; // plugged in over this connection

private:
    PVIGEM_CLIENT client_;
};

class RemoteInput::Session {
public:
    Session(RemoteInput& owner, uint64_t id, std::string client)
        : owner_(owner), id_(id), client_(std::move(client)) {}
    ~Session() {
        releaseButtons();
        unplug();
    }

    void apply(const InputProtocol::State& state) {
        InputProtocol::Receiver::Update update;
        if (!receiver_.accept(state, update)) return;
        heard_ = Clock::now();
        if (update.restarted) {
            releaseButtons();
            elevated_ = -1;
            told_.clear();
            wheel_[0] = wheel_[1] = 0;
        }
        stream_ = state.stream;
        // Between two windows there is nothing to point at, but the controller stays plugged in.
        WindowStreamHost::Target target;
        const bool watching = owner_.find_(id_, state.stream, target);
        applyPad(state, watching);
        if (watching) applyMouse(update, target);
        else releaseButtons();
    }

    // False once there is nothing left to look after.
    bool check(Clock::time_point now) {
        if (releasing_) releaseButtons();
        if (ended_) return held_ && now - heard_ < std::chrono::minutes(10);
        if (now - heard_ < silence) return true;
        releaseButtons();
        if (pad_ && sent_ != InputProtocol::Pad{}) sendPad({});
        if (now - heard_ >= unplugAfter) unplug();
        // Kept much longer: it knows which input was already carried out.
        return now - heard_ < std::chrono::minutes(10);
    }

    // Remote control was switched off.
    void suspend() {
        releaseButtons();
        unplug();
        receiver_.rebase();
    }
    // The client is gone for good. What Windows does not let go of yet is retried by check().
    void end() {
        ended_ = true;
        suspend();
    }

private:
    void tell(const std::string& message) {
        if (message == told_ && Clock::now() - toldAt_ < std::chrono::seconds(5)) return;
        told_ = message;
        toldAt_ = Clock::now();
        owner_.notice_(id_, stream_, message);
    }

    void applyMouse(const InputProtocol::Receiver::Update& update, const WindowStreamHost::Target& target) {
        const bool moved = update.dx || update.dy, scrolled = update.wheelX || update.wheelY;
        // Something held must be let go of once the window is gone, even without other news.
        const bool news = moved || scrolled || update.count;
        if (!news && !held_) return;
        const HWND window = HWND(target.window);
        RECT area{};
        if (window) {
            if (elevated_ < 0) elevated_ = isElevated(window);
            if (elevated_) return tell("That window runs as administrator, so Windows does not let AudioBridge control it.");
            if (IsIconic(window) ||
                FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &area, sizeof(area))))
                return releaseButtons();
        } else {
            MONITORINFO info{sizeof(info)};
            if (!GetMonitorInfoW(HMONITOR(target.monitor), &info)) return releaseButtons();
            area = info.rcMonitor;
        }
        if (area.right <= area.left || area.bottom <= area.top) return releaseButtons();
        if (!news) return;
        if (!announced_) {
            announced_ = true;
            owner_.log_("Remote control: " + client_ + " is using the mouse");
        }

        POINT at{};
        if (!GetCursorPos(&at)) {
            releaseButtons();
            return tell(locked);
        }
        if (!PtInRect(&area, at)) {
            // Someone moved it away on the PC, or this is the first touch: start where the
            // client left it, if that is still inside.
            at = PtInRect(&area, left_) ? left_ : POINT{(area.left + area.right) / 2, (area.top + area.bottom) / 2};
            moveCursor(at);
        }
        if (moved) {
            at.x = (std::min)(area.right - 1, (std::max)(area.left, at.x + LONG(update.dx)));
            at.y = (std::min)(area.bottom - 1, (std::max)(area.top, at.y + LONG(update.dy)));
            moveCursor(at);
        }
        left_ = at;

        for (size_t i = 0; i < update.count; ++i) {
            const unsigned button = update.changes[i] >> 1;
            const bool down = (update.changes[i] & 1) != 0;
            const unsigned bit = 1u << button;
            if (down == ((held_ & bit) != 0)) continue;
            // A click must never land in some other program covering the watched window.
            if (down && window && !uncover(at, window)) {
                tell("Another window covers that spot on the PC.");
                continue;
            }
            if (press(button, down)) held_ ^= bit;
            else if (down) tell(locked);
            else releasing_ = true;
        }
        if (scrolled && (!window || uncover(at, window)))
            for (int axis = 0; axis < 2; ++axis) {
                wheel_[axis] += axis ? update.wheelX : update.wheelY;
                // Fine enough to look smooth; the smallest steps are ignored by older programs.
                const int amount = wheel_[axis] / 20 * 20;
                if (amount) wheel(amount, axis == 1);
                wheel_[axis] -= amount;
            }
    }

    // Brings the window to the front if something else covers the point.
    bool uncover(POINT at, HWND window) {
        if (belongs(at, window)) return true;
        // Trying holds up all other input, so what just failed is not repeated for every packet.
        if (Clock::now() - uncoverFailed_ < std::chrono::seconds(1)) return false;
        const UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS;
        const bool topmost = (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, flags);
        if (!topmost) SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, flags);
        for (int i = 0; i < 15; ++i) {
            Sleep(10);
            if (belongs(at, window)) return true;
        }
        uncoverFailed_ = Clock::now();
        return false;
    }

    void releaseButtons() {
        for (unsigned button = 0; button < InputProtocol::buttonCount; ++button)
            if ((held_ & (1u << button)) && press(button, false)) held_ &= ~(1u << button);
        releasing_ = held_ != 0;
    }

    void applyPad(const InputProtocol::State& state, bool watching) {
        if (!state.hasPad) return unplug();
        if (!pad_ && (!watching || !plug())) return;
        const InputProtocol::Pad wanted = watching ? state.pad : InputProtocol::Pad{};
        if (starting() || wanted != sent_) sendPad(wanted);
    }
    bool plug() {
        const auto now = Clock::now();
        if (now - tried_ < std::chrono::seconds(3)) return false;
        tried_ = now;
        if (!owner_.bus_) owner_.bus_ = std::make_unique<PadBus>();
        PVIGEM_TARGET pad = owner_.bus_->client() ? vigem_target_x360_alloc() : nullptr;
        if (!pad || !VIGEM_SUCCESS(vigem_target_add(owner_.bus_->client(), pad))) {
            if (pad) vigem_target_free(pad);
            // The driver may be installed or restarted meanwhile.
            if (!owner_.bus_->pads) owner_.bus_.reset();
            tell("Controllers need the ViGEmBus driver on the PC.");
            return false;
        }
        pad_ = pad;
        ++owner_.bus_->pads;
        sent_ = {};
        plugged_ = now;
        owner_.log_("Remote control: " + client_ + " connected a controller");
        return true;
    }
    // Programs see random stick positions until Windows reads the first report, and it takes a
    // moment to start reading.
    bool starting() const { return Clock::now() - plugged_ < std::chrono::seconds(3); }
    void sendPad(const InputProtocol::Pad& pad) {
        XUSB_REPORT report{};
        report.wButtons = pad.buttons;
        report.bLeftTrigger = pad.leftTrigger;
        report.bRightTrigger = pad.rightTrigger;
        report.sThumbLX = pad.leftX;
        report.sThumbLY = pad.leftY;
        report.sThumbRX = pad.rightX;
        report.sThumbRY = pad.rightY;
        auto result = VIGEM_ERROR_NONE;
        if (starting()) {
            // The driver drops a report that brings no news, such as a centered one, so nudge it.
            XUSB_REPORT nudge = report;
            nudge.sThumbLX ^= 1;
            result = vigem_target_x360_update(owner_.bus_->client(), pad_, nudge);
        }
        if (VIGEM_SUCCESS(result)) result = vigem_target_x360_update(owner_.bus_->client(), pad_, report);
        if (VIGEM_SUCCESS(result)) {
            sent_ = pad;
        } else if (result != VIGEM_ERROR_TARGET_NOT_PLUGGED_IN) {
            unplug(); // The driver went away: start over with the next packet.
        }
    }
    void unplug() {
        if (!pad_) return;
        vigem_target_remove(owner_.bus_->client(), pad_);
        vigem_target_free(pad_);
        pad_ = nullptr;
        if (!--owner_.bus_->pads) owner_.bus_.reset();
        owner_.log_("Remote control: the controller of " + client_ + " is disconnected");
    }

    static constexpr const char* locked = "The PC is locked or showing a security prompt.";

    RemoteInput& owner_;
    const uint64_t id_;
    const std::string client_;
    InputProtocol::Receiver receiver_;
    uint32_t stream_ = 0;
    unsigned held_ = 0;
    bool releasing_ = false; // Windows refused to release something held
    bool ended_ = false;
    int elevated_ = -1; // of the current window; -1: not checked
    bool announced_ = false;
    int wheel_[2]{}; // scrolling too small to send yet
    POINT left_{LONG_MIN, LONG_MIN};
    PVIGEM_TARGET pad_ = nullptr;
    InputProtocol::Pad sent_;
    std::string told_;
    Clock::time_point heard_ = Clock::now(), toldAt_{}, tried_{}, plugged_{}, uncoverFailed_{};
};

RemoteInput::RemoteInput(Find find, Notice notice, Log log)
    : find_(std::move(find)), notice_(std::move(notice)), log_(std::move(log)), worker_([this] { work(); }) {}
RemoteInput::~RemoteInput() { stop(); }

std::string RemoteInput::noticeJson(uint32_t stream, const std::string& message) {
    return "{\"type\":\"input\",\"stream\":" + std::to_string(stream) + ",\"message\":\"" + message + "\"}";
}

void RemoteInput::allow(bool allowed) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        allowed_ = allowed;
        if (!allowed) {
            queue_.clear();
            revoked_ = true;
        }
    }
    wake_.notify_one();
}

void RemoteInput::receive(uint64_t session, const std::string& client, const InputProtocol::State& state) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Packets are complete, so one lost here is made up for by the next.
        if (stopping_ || !allowed_ || queue_.size() >= 256) return;
        queue_.push_back({session, client, state});
    }
    wake_.notify_one();
}

void RemoteInput::end(uint64_t session) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.erase(std::remove_if(queue_.begin(), queue_.end(),
                                    [&](const Item& item) { return item.session == session; }), queue_.end());
        ended_.push_back(session);
    }
    wake_.notify_one();
}

void RemoteInput::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_one();
    if (worker_.joinable()) worker_.join();
}

void RemoteInput::work() {
    // Positions must be real pixels on every display, whatever the rest of the program uses.
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    for (;;) {
        std::deque<Item> items;
        std::vector<uint64_t> ended;
        bool revoked = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            const auto ready = [this] { return stopping_ || revoked_ || !queue_.empty() || !ended_.empty(); };
            if (sessions_.empty()) wake_.wait(lock, ready);
            else wake_.wait_for(lock, milliseconds(100), ready);
            if (stopping_) break;
            items.swap(queue_);
            ended.swap(ended_);
            std::swap(revoked, revoked_);
        }
        if (revoked)
            for (auto& session : sessions_) session.second->suspend();
        for (const uint64_t id : ended)
            if (const auto found = sessions_.find(id); found != sessions_.end()) found->second->end();
        for (const auto& item : items) {
            if (!allowed_ || stopping_) break;
            auto& session = sessions_[item.session];
            if (!session) session = std::make_unique<Session>(*this, item.session, item.client);
            session->apply(item.state);
        }
        const auto now = Clock::now();
        for (auto it = sessions_.begin(); it != sessions_.end();)
            it = !it->second->check(now) ? sessions_.erase(it) : std::next(it);
    }
    sessions_.clear();
    bus_.reset();
}
