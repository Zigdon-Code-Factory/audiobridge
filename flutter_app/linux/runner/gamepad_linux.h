#pragma once
// Linux evdev game controller reader. Scans /dev/input/event* for non-virtual gamepads
// (with periodic hotplug detection while watch(true) is active) and translates standard
// Linux gamepad events into XINPUT_GAMEPAD state matching Android's GamepadInput.kt.
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class LinuxGamepad {
public:
    using OnState = std::function<void(bool connected, uint16_t buttons, uint8_t leftTrigger,
                                       uint8_t rightTrigger, int16_t leftX, int16_t leftY,
                                       int16_t rightX, int16_t rightY)>;
    // Called with the connected controller's name, or nullptr when removed/unwatched.
    using OnDevice = std::function<void(const char* name)>;

    struct AxisInfo {
        int32_t min = 0;
        int32_t max = 0;
        int32_t flat = 0;
        bool valid = false;
    };

    // Pure evdev-to-XInput state translator, usable directly in unit tests.
    struct Mapper {
        uint16_t keys = 0;
        uint16_t hat = 0;
        uint8_t triggerKeys = 0; // bit 0: L2, bit 1: R2
        uint8_t triggers[2]{0, 0};
        int16_t sticks[4]{0, 0, 0, 0};
        AxisInfo axes[ABS_CNT]{};
        uint16_t vendor = 0;

        void reset() {
            keys = 0;
            hat = 0;
            triggerKeys = 0;
            triggers[0] = triggers[1] = 0;
            sticks[0] = sticks[1] = sticks[2] = sticks[3] = 0;
        }

        void clearAxes() {
            for (auto& a : axes) a = {};
            vendor = 0;
        }

        // Pads differ in what Z and RZ are. Those with separate GAS and BRAKE axes, such as Xbox
        // controllers over Bluetooth, and those without RX and RY have the right stick there.
        bool rightStickOnZ() const {
            return axes[ABS_GAS].valid || axes[ABS_BRAKE].valid || !axes[ABS_RX].valid || !axes[ABS_RY].valid;
        }
        bool analogTrigger(int side) const {
            return axes[side ? ABS_GAS : ABS_BRAKE].valid || (!rightStickOnZ() && axes[side ? ABS_RZ : ABS_Z].valid);
        }

        // XINPUT_GAMEPAD button bitmask (matches Android GamepadInput.kt & Linux xpad).
        // Note: in <linux/input-event-codes.h>, BTN_X == BTN_NORTH (0x133) and
        // BTN_Y == BTN_WEST (0x134) for legacy xpad/Android Generic.kl compatibility.
        // The drivers for PlayStation and Nintendo controllers mean the compass names instead.
        uint16_t mapButton(uint16_t code) const {
            if (vendor == 0x054c || vendor == 0x057e) {
                if (code == BTN_NORTH) return 0x8000;
                if (code == BTN_WEST) return 0x4000;
            }
            switch (code) {
                case BTN_DPAD_UP:    return 0x0001;
                case BTN_DPAD_DOWN:  return 0x0002;
                case BTN_DPAD_LEFT:  return 0x0004;
                case BTN_DPAD_RIGHT: return 0x0008;
                case BTN_START:      return 0x0010;
                case BTN_SELECT:     return 0x0020;
                case BTN_THUMBL:     return 0x0040;
                case BTN_THUMBR:     return 0x0080;
                case BTN_TL:         return 0x0100;
                case BTN_TR:         return 0x0200;
                case BTN_MODE:       return 0x0400;
                case BTN_SOUTH:      return 0x1000; // A
                case BTN_EAST:       return 0x2000; // B
                case BTN_X:          return 0x4000; // X (0x133, BTN_NORTH)
                case BTN_Y:          return 0x8000; // Y (0x134, BTN_WEST)
                default:             return 0;
            }
        }

        static int16_t scaleStick(int32_t value, const AxisInfo& info, int sign) {
            if (!info.valid || info.max <= info.min) return 0;
            const double center = (static_cast<double>(info.min) + static_cast<double>(info.max)) * 0.5;
            const double half = (static_cast<double>(info.max) - static_cast<double>(info.min)) * 0.5;
            const double delta = static_cast<double>(value) - center;
            if (std::abs(delta) <= static_cast<double>(info.flat)) return 0;
            const double norm = std::clamp(delta / half, -1.0, 1.0);
            const long scaled = std::lround(norm * sign * 32767.0);
            return static_cast<int16_t>(std::clamp(scaled, -32767L, 32767L));
        }

        static uint8_t scaleTrigger(int32_t value, const AxisInfo& info) {
            if (!info.valid || info.max <= info.min) return 0;
            const double span = static_cast<double>(info.max) - static_cast<double>(info.min);
            const double norm = std::clamp((static_cast<double>(value) - static_cast<double>(info.min)) / span,
                                           0.0, 1.0);
            return static_cast<uint8_t>(std::lround(norm * 255.0));
        }

        bool apply(const input_event& ev) {
            if (ev.type == EV_KEY) {
                if (ev.value == 2) return false; // key repeat
                const bool down = ev.value != 0;
                if (ev.code == BTN_TL2) {
                    triggerKeys = down ? static_cast<uint8_t>(triggerKeys | 1u)
                                       : static_cast<uint8_t>(triggerKeys & ~1u);
                    return true;
                }
                if (ev.code == BTN_TR2) {
                    triggerKeys = down ? static_cast<uint8_t>(triggerKeys | 2u)
                                       : static_cast<uint8_t>(triggerKeys & ~2u);
                    return true;
                }
                const uint16_t bit = mapButton(ev.code);
                if (!bit) return false;
                keys = down ? static_cast<uint16_t>(keys | bit)
                            : static_cast<uint16_t>(keys & ~bit);
                return true;
            }
            if (ev.type == EV_ABS) {
                switch (ev.code) {
                    case ABS_HAT0X:
                        hat = static_cast<uint16_t>(hat & ~(0x0004u | 0x0008u));
                        if (ev.value < 0) hat |= 0x0004u;
                        else if (ev.value > 0) hat |= 0x0008u;
                        return true;
                    case ABS_HAT0Y:
                        hat = static_cast<uint16_t>(hat & ~(0x0001u | 0x0002u));
                        if (ev.value < 0) hat |= 0x0001u;
                        else if (ev.value > 0) hat |= 0x0002u;
                        return true;
                    case ABS_X:
                        sticks[0] = scaleStick(ev.value, axes[ABS_X], 1);
                        return true;
                    case ABS_Y:
                        // Linux evdev +Y points down; XInput +Y points up.
                        sticks[1] = scaleStick(ev.value, axes[ABS_Y], -1);
                        return true;
                    case ABS_RX:
                        sticks[2] = scaleStick(ev.value, axes[ABS_RX], 1);
                        return true;
                    case ABS_RY:
                        sticks[3] = scaleStick(ev.value, axes[ABS_RY], -1);
                        return true;
                    case ABS_Z:
                        if (rightStickOnZ()) sticks[2] = scaleStick(ev.value, axes[ABS_Z], 1);
                        else triggers[0] = scaleTrigger(ev.value, axes[ABS_Z]);
                        return true;
                    case ABS_RZ:
                        if (rightStickOnZ()) sticks[3] = scaleStick(ev.value, axes[ABS_RZ], -1);
                        else triggers[1] = scaleTrigger(ev.value, axes[ABS_RZ]);
                        return true;
                    case ABS_BRAKE:
                        triggers[0] = scaleTrigger(ev.value, axes[ev.code]);
                        return true;
                    case ABS_GAS:
                        triggers[1] = scaleTrigger(ev.value, axes[ev.code]);
                        return true;
                    default:
                        return false;
                }
            }
            return false;
        }

        uint16_t buttons() const { return static_cast<uint16_t>(keys | hat); }
        // Many pads also report a trigger as a button, already at a light pull.
        uint8_t leftTrigger() const { return (triggerKeys & 1u) && !analogTrigger(0) ? 255u : triggers[0]; }
        uint8_t rightTrigger() const { return (triggerKeys & 2u) && !analogTrigger(1) ? 255u : triggers[1]; }
    };

    LinuxGamepad(OnState onState, OnDevice onDevice)
        : onState_(std::move(onState)), onDevice_(std::move(onDevice)) {}

    ~LinuxGamepad() { watch(false); }

    LinuxGamepad(const LinuxGamepad&) = delete;
    LinuxGamepad& operator=(const LinuxGamepad&) = delete;

    void watch(bool on) {
        if (on == watching_.load()) return;
        if (on) {
            if (pipe2(wakePipe_, O_NONBLOCK | O_CLOEXEC) != 0) {
                wakePipe_[0] = wakePipe_[1] = -1;
            }
            watching_ = true;
            thread_ = std::thread([this] { run(); });
        } else {
            watching_ = false;
            wake();
            if (thread_.joinable()) thread_.join();
            closeWakePipe();
            bool hadDevice = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                hadDevice = deviceOpen_;
                deviceOpen_ = false;
                mapper_.reset();
                mapper_.clearAxes();
            }
            if (hadDevice) {
                std::lock_guard<std::mutex> emitting(emitMutex_);
                emitState(false, 0, 0, 0, 0, 0, 0, 0);
                if (onDevice_) onDevice_(nullptr);
            }
        }
    }

    void setForwarding(bool on) {
        bool open = false;
        // Held until the state is out, so that the reader cannot send an older one after it.
        std::lock_guard<std::mutex> emitting(emitMutex_);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (forwarding_ == on) return;
            forwarding_ = on;
            mapper_.reset();
            open = deviceOpen_;
        }
        emitState(on && open, 0, 0, 0, 0, 0, 0, 0);
    }

private:
    static constexpr int kAxes[] = {
        ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_RZ, ABS_GAS, ABS_BRAKE, ABS_HAT0X, ABS_HAT0Y
    };
    static constexpr size_t kBitsPerLong = sizeof(unsigned long) * 8;
    static constexpr size_t nlongs(size_t bits) { return (bits + kBitsPerLong - 1) / kBitsPerLong; }
    static bool testBit(const unsigned long* bits, size_t bit) {
        return (bits[bit / kBitsPerLong] & (1UL << (bit % kBitsPerLong))) != 0;
    }

    void wake() {
        if (wakePipe_[1] >= 0) {
            const uint8_t b = 1;
            const ssize_t ignored = write(wakePipe_[1], &b, 1);
            (void)ignored;
        }
    }

    void closeWakePipe() {
        if (wakePipe_[0] >= 0) { close(wakePipe_[0]); wakePipe_[0] = -1; }
        if (wakePipe_[1] >= 0) { close(wakePipe_[1]); wakePipe_[1] = -1; }
    }

    void emitState(bool connected, uint16_t buttons, uint8_t lt, uint8_t rt,
                   int16_t lx, int16_t ly, int16_t rx, int16_t ry) {
        if (onState_) onState_(connected, buttons, lt, rt, lx, ly, rx, ry);
    }

    bool tryOpenGamepad(int& outFd, std::string& outName, Mapper& mapper) {
        DIR* dir = opendir("/dev/input");
        if (!dir) return false;
        std::vector<std::pair<int, std::string>> entries;
        while (dirent* ent = readdir(dir)) {
            if (std::strncmp(ent->d_name, "event", 5) != 0) continue;
            char* end = nullptr;
            long idx = std::strtol(ent->d_name + 5, &end, 10);
            if (!end || *end != '\0' || idx < 0) continue;
            entries.emplace_back(static_cast<int>(idx), std::string("/dev/input/") + ent->d_name);
        }
        closedir(dir);
        std::sort(entries.begin(), entries.end());

        for (const auto& entry : entries) {
            int fd = open(entry.second.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) continue;

            input_id id{};
            if (ioctl(fd, EVIOCGID, &id) < 0 || id.bustype == BUS_VIRTUAL) {
                close(fd);
                continue;
            }
            unsigned long evBits[nlongs(EV_CNT)]{};
            unsigned long keyBits[nlongs(KEY_CNT)]{};
            unsigned long absBits[nlongs(ABS_CNT)]{};
            if (ioctl(fd, EVIOCGBIT(0, sizeof(evBits)), evBits) < 0 ||
                !testBit(evBits, EV_KEY) || !testBit(evBits, EV_ABS) ||
                ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keyBits)), keyBits) < 0 ||
                !testBit(keyBits, BTN_GAMEPAD) ||
                ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absBits)), absBits) < 0) {
                close(fd);
                continue;
            }

            char nameBuf[128]{};
            if (ioctl(fd, EVIOCGNAME(sizeof(nameBuf) - 1), nameBuf) <= 0) {
                std::strncpy(nameBuf, "Game Controller", sizeof(nameBuf) - 1);
            }
            nameBuf[sizeof(nameBuf) - 1] = '\0';

            mapper.reset();
            mapper.clearAxes();
            mapper.vendor = id.vendor;
            for (int code : kAxes) {
                if (!testBit(absBits, static_cast<size_t>(code))) continue;
                input_absinfo absInfo{};
                if (ioctl(fd, EVIOCGABS(code), &absInfo) >= 0) {
                    mapper.axes[code] = {absInfo.minimum, absInfo.maximum, absInfo.flat, true};
                }
            }

            outFd = fd;
            outName = nameBuf;
            return true;
        }
        return false;
    }

    // After the kernel dropped events: what is held now, without the changes that led there.
    void resync(int fd) {
        std::lock_guard<std::mutex> lock(mutex_);
        const uint16_t vendor = mapper_.vendor;
        mapper_.reset();
        mapper_.vendor = vendor;
        unsigned long keys[nlongs(KEY_CNT)]{};
        if (ioctl(fd, EVIOCGKEY(sizeof(keys)), keys) >= 0)
            for (int code = BTN_GAMEPAD; code < KEY_CNT; ++code)
                if (testBit(keys, size_t(code))) mapper_.apply(event(EV_KEY, code, 1));
        for (int code : kAxes) {
            input_absinfo info{};
            if (mapper_.axes[code].valid && ioctl(fd, EVIOCGABS(code), &info) >= 0)
                mapper_.apply(event(EV_ABS, code, info.value));
        }
    }
    static input_event event(int type, int code, int value) {
        input_event result{};
        result.type = static_cast<uint16_t>(type);
        result.code = static_cast<uint16_t>(code);
        result.value = value;
        return result;
    }

    void run() {
        int fd = -1;
        bool dropped = false;
        while (watching_.load()) {
            if (fd < 0) {
                std::string name;
                Mapper fresh;
                if (tryOpenGamepad(fd, name, fresh)) {
                    bool fwd = false;
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        mapper_ = fresh;
                        deviceOpen_ = true;
                        fwd = forwarding_;
                    }
                    dropped = false;
                    {
                        std::lock_guard<std::mutex> emitting(emitMutex_);
                        emitState(fwd, 0, 0, 0, 0, 0, 0, 0);
                    }
                    if (onDevice_) onDevice_(name.c_str());
                    continue;
                }
                pollfd pfd{wakePipe_[0], POLLIN, 0};
                if (pfd.fd >= 0) {
                    poll(&pfd, 1, 500);
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(500));
                }
                continue;
            }

            pollfd pfds[2]{
                {fd, POLLIN, 0},
                {wakePipe_[0], POLLIN, 0},
            };
            const nfds_t nfds = wakePipe_[0] >= 0 ? 2 : 1;
            const int rc = poll(pfds, nfds, 100);
            if (!watching_.load()) break;
            if (rc < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (rc == 0) continue;

            bool disconnect = (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0;
            if (!disconnect && (pfds[0].revents & POLLIN)) {
                input_event events[32];
                for (;;) {
                    const ssize_t bytes = read(fd, events, sizeof(events));
                    if (bytes < 0) {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        if (errno == EINTR) continue;
                        disconnect = true;
                        break;
                    }
                    if (bytes == 0) {
                        disconnect = true;
                        break;
                    }
                    const size_t count = static_cast<size_t>(bytes) / sizeof(input_event);
                    bool dirty = false;
                    for (size_t i = 0; i < count; ++i) {
                        if (events[i].type == EV_SYN && events[i].code == SYN_DROPPED) {
                            dropped = true;
                        } else if (events[i].type == EV_SYN && events[i].code == SYN_REPORT) {
                            if (dropped) {
                                dropped = false;
                                resync(fd);
                                dirty = true;
                            }
                            if (dirty) {
                                flushState();
                                dirty = false;
                            }
                        } else if (!dropped) {
                            std::lock_guard<std::mutex> lock(mutex_);
                            if (mapper_.apply(events[i])) dirty = true;
                        }
                    }
                    if (dirty) flushState();
                }
            }

            if (disconnect) {
                close(fd);
                fd = -1;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    deviceOpen_ = false;
                    mapper_.reset();
                    mapper_.clearAxes();
                }
                {
                    std::lock_guard<std::mutex> emitting(emitMutex_);
                    emitState(false, 0, 0, 0, 0, 0, 0, 0);
                }
                if (onDevice_) onDevice_(nullptr);
            }
        }
        if (fd >= 0) close(fd);
    }

    void flushState() {
        bool fwd = false;
        uint16_t btns = 0;
        uint8_t lt = 0, rt = 0;
        int16_t lx = 0, ly = 0, rx = 0, ry = 0;
        std::lock_guard<std::mutex> emitting(emitMutex_);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            fwd = forwarding_ && deviceOpen_;
            if (!fwd) return;
            btns = mapper_.buttons();
            lt = mapper_.leftTrigger();
            rt = mapper_.rightTrigger();
            lx = mapper_.sticks[0];
            ly = mapper_.sticks[1];
            rx = mapper_.sticks[2];
            ry = mapper_.sticks[3];
        }
        emitState(true, btns, lt, rt, lx, ly, rx, ry);
    }

    OnState onState_;
    OnDevice onDevice_;
    std::atomic<bool> watching_{false};
    int wakePipe_[2]{-1, -1};
    std::thread thread_;
    std::mutex emitMutex_; // keeps states in order; taken before mutex_
    std::mutex mutex_;
    bool forwarding_ = false;
    bool deviceOpen_ = false;
    Mapper mapper_;
};
