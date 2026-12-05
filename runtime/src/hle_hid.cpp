// nn::hid at the API level: player 1's Npad state comes from the platform (XInput + keyboard on Windows, game
// controllers + touch on Android). Vibration goes to plat::rumble: an external controller's or the device's motors
// on Android.
#include <array>
#include <atomic>
#include <deque>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <nx/runtime.h>

#include "ipc.h"
#include "platform.h"
#include "sixaxis_motion.h"

namespace nx {

namespace {

using namespace plat;

constexpr uint32_t kStyleFullKey = 1u << 0;
uint64_t g_sampling = 0;

// Scripted input for automated runs: NX_INPUT="3300:A,3900:A,4200:Down" holds the button for 8 frames from the
// given presented frame.
struct Scripted {
    uint64_t frame;
    uint64_t buttons;
};

std::vector<Scripted> input_script() {
    std::vector<Scripted> v;
    const char* e = std::getenv("NX_INPUT");
    if (!e) return v;
    std::string s = e;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t comma = s.find(',', pos);
        std::string item = s.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        size_t colon = item.find(':');
        if (colon != std::string::npos) {
            std::string b = item.substr(colon + 1);
            uint64_t bits = b == "A" ? kA : b == "B" ? kB : b == "X" ? kX : b == "Y" ? kY : b == "Plus" ? kPlus :
                            b == "Minus" ? kMinus : b == "Up" ? kUp : b == "Down" ? kDown : b == "Left" ? kLeft :
                            b == "Right" ? kRight : b == "L" ? kL : b == "R" ? kR : 0;
            v.push_back({std::strtoull(item.c_str(), nullptr, 10), bits});
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return v;
}

PadState read() {
    PadState p;
    static const std::vector<Scripted> script = input_script();
    for (const auto& s : script)
        if (g_frame >= s.frame && g_frame < s.frame + 8) p.buttons |= s.buttons;
    read_pad(p);
    // Stick directions as buttons, like the hid sysmodule reports them.
    constexpr int32_t t = kStickMax / 2;
    if (p.lx < -t) p.buttons |= kStickLLeft;
    if (p.lx > t) p.buttons |= kStickLRight;
    if (p.ly > t) p.buttons |= kStickLUp;
    if (p.ly < -t) p.buttons |= kStickLDown;
    if (p.rx < -t) p.buttons |= kStickRLeft;
    if (p.rx > t) p.buttons |= kStickRRight;
    if (p.ry > t) p.buttons |= kStickRUp;
    if (p.ry < -t) p.buttons |= kStickRDown;
    return p;
}

// NpadFullKeyState / NpadJoyDualState / NpadHandheldState:
// {s64 sampling; u64 buttons; {s32 x, y} left; {s32 x, y} right; u32 attributes; pad}
void GetNpadState(CPU& c) {
    uint64_t out = c.x[0];
    uint32_t id = ld<uint32_t>(c.x[1]);
    std::memset(reinterpret_cast<void*>(out), 0, 0x28);
    st<int64_t>(out, int64_t(++g_sampling));
    {
        static std::set<std::pair<uint32_t, std::string>> seen;
        static std::mutex m;
        std::lock_guard lk(m);
        if (seen.insert({id, hle_current_name()}).second) log("hid: reads id %#x via %s", id, hle_current_name());
    }
    if (id != 0) return;  // only player 1 is connected
    PadState p = read();
    static bool pressed = false;
    if (p.buttons && !pressed) log("hid: first buttons %llx", (unsigned long long)p.buttons), pressed = true;
    st<uint64_t>(out + 8, p.buttons);
    st<int32_t>(out + 16, p.lx);
    st<int32_t>(out + 20, p.ly);
    st<int32_t>(out + 24, p.rx);
    st<int32_t>(out + 28, p.ry);
    st<uint32_t>(out + 32, 1);  // IsConnected
}

// GetNpadStates(State* out, int count, const u32& id) -> number written: the newest first. One sample: the current
// one for player 1's full-key style, a not-connected one otherwise.
// GetNpadStates(State* out, int count, const u32& id) -> number written, newest first. Like the real hid, a history:
// Wonder ignores the return value and reads all 16 entries it asks for, telling new samples by their sampling
// numbers, so every call adds a sample and returns up to 16 of the latest (older entries stay as they were).
void GetNpadStatesFullKey(CPU& c) {
    {
        static std::atomic<uint64_t> calls{0};
        uint64_t n = ++calls;
        if (n % 3000 == 0) log("hid: %llu full-key reads (lr %s)", (unsigned long long)n, describe(c.x[30]).c_str());
    }
    uint64_t out = c.x[0], id_ref = c.x[2];
    int n = int(c.x[1]);
    if (n < 1) {
        c.x[0] = 0;
        return;
    }
    static std::mutex m;
    static std::deque<std::array<uint8_t, 0x28>> history;
    std::lock_guard lk(m);
    c.x[0] = out;
    c.x[1] = id_ref;
    GetNpadState(c);  // the new sample, into out[0]
    if (ld<uint32_t>(id_ref) != 0) {
        c.x[0] = 1;
        return;
    }
    std::array<uint8_t, 0x28> now;
    std::memcpy(now.data(), reinterpret_cast<const void*>(out), now.size());
    history.push_front(now);
    if (history.size() > 16) history.pop_back();
    int count = std::min<int>(n, int(history.size()));
    for (int k = 1; k < count; k++) std::memcpy(reinterpret_cast<void*>(out + 0x28ull * k), history[k].data(), 0x28);
    c.x[0] = uint64_t(count);
}

void GetNpadStatesOther(CPU& c) {
    {
        static std::set<std::pair<uint32_t, std::string>> seen;
        static std::mutex m;
        std::lock_guard lk(m);
        uint32_t id = ld<uint32_t>(c.x[2]);
        if (seen.insert({id, hle_current_name()}).second) log("hid: reads id %#x via %s (not connected)", id, hle_current_name());
    }
    if (int(c.x[1]) < 1) {
        c.x[0] = 0;
        return;
    }
    std::memset(reinterpret_cast<void*>(c.x[0]), 0, 0x28);
    st<int64_t>(c.x[0], int64_t(g_sampling));
    c.x[0] = 1;
}

// MouseState {s64 sampling; s32 x, y, dx, dy, wheel dx, wheel dy; u32 buttons; u32 attributes}: no mouse.
void GetMouseStates(CPU& c) {
    if (int(c.x[1]) < 1) {
        c.x[0] = 0;
        return;
    }
    std::memset(reinterpret_cast<void*>(c.x[0]), 0, 0x28);
    st<int64_t>(c.x[0], int64_t(g_sampling));
    c.x[0] = 1;
}

// KeyboardState {s64 sampling; u64 modifiers; u8 keys[32]}: nothing pressed (the keyboard drives the pad).
void GetKeyboardState(CPU& c) {
    std::memset(reinterpret_cast<void*>(c.x[0]), 0, 0x30);
    st<int64_t>(c.x[0], int64_t(g_sampling));
}

void zero(CPU& c) { c.x[0] = 0; }
void one(CPU& c) { c.x[0] = 1; }

void GetNpadStyleSet(CPU& c) {
    static int logged = 0;
    if (logged++ < 4) log("hid: GetNpadStyleSet id %#x", ld<uint32_t>(c.x[0]));
    c.x[0] = ld<uint32_t>(c.x[0]) == 0 ? kStyleFullKey : 0;
}

void BindNpadStyleSetUpdateEvent(CPU& c) {  // (const u32& id, SystemEventType*, EventClearMode)
    uint64_t create = find_symbol("_ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb");
    uint64_t ev = c.x[1], mode = c.x[2];
    uint32_t id = ld<uint32_t>(c.x[0]);
    c.x[0] = ev;
    c.x[1] = mode;
    c.x[2] = 0;
    call(c, create);
    // Player 1's controller is there from the start: the style set "changed" (connected) once, and games wait for
    // this event before they look at the npad.
    static uint64_t signal = find_symbol("_ZN2nn2os17SignalSystemEventEPNS0_15SystemEventTypeE");
    if (signal) {
        c.x[0] = ev;
        call(c, signal);
    }
    log("hid: style set event bound for id %#x, signalled", id);
}

// Vibration. Player 1's controller has two motors, like a Pro Controller: GetVibrationDeviceHandles(Handle* out,
// int count, const u32& npad id, NpadStyleSet) -> number written. A VibrationDeviceHandle is a u32: style index (3
// full key), npad id, device index (0 left, 1 right), padding. Each motor of No1 and Handheld keeps the last value the
// game sent it (VibrationValue: amplitude and frequency of the low and high bands, floats), as on a Switch, and the
// platform gets one strength, the strongest amplitude of them all (plat::rumble), or 0 while the game has vibration
// turned off (PermitVibration).
constexpr int kMotors = 2;  // per npad
std::mutex g_vib_m;
float g_vib_values[2 * kMotors][4] = {{0, 160.0f, 0, 320.0f}, {0, 160.0f, 0, 320.0f},
                                      {0, 160.0f, 0, 320.0f}, {0, 160.0f, 0, 320.0f}};
bool g_vib_permitted = true;

int motor_of(uint32_t handle) { return std::min<int>(int(handle >> 16 & 0xFF), kMotors - 1); }
// The value slot of a handle: No1's motors first, then Handheld's.
float* slot_of(uint32_t handle) { return g_vib_values[((handle >> 8 & 0xFF) == 0x20 ? kMotors : 0) + motor_of(handle)]; }

// Logs the first call of each vibration entry point (which of them the game uses).
#define NX_VIB_FIRST_CALL(what)                                              \
    do {                                                                     \
        static std::once_flag once_;                                         \
        std::call_once(once_, [] { log("hid: %s (first call)", what); }); \
    } while (0)

void vibration_apply() {  // under g_vib_m
    float strongest = 0;
    if (g_vib_permitted)
        for (const auto& v : g_vib_values) strongest = std::max({strongest, v[0], v[2]});
    rumble(std::clamp(strongest, 0.0f, 1.0f));
}

// Sets the motors of `count` handles (u32 each, at `handles`) to the values at `values` (16 bytes each).
void send_values(uint64_t handles, uint64_t values, uint64_t count) {
    if (!handles || !values) return;
    std::lock_guard lk(g_vib_m);
    for (uint64_t k = 0; k < count; k++) {
        float* v = slot_of(ld<uint32_t>(handles + 4 * k));
        for (int i = 0; i < 4; i++) v[i] = ld<float>(values + 16 * k + 4ull * i);
    }
    vibration_apply();
}

void get_value(uint32_t handle, float out[4]) {
    std::lock_guard lk(g_vib_m);
    std::copy_n(slot_of(handle), 4, out);
}

void permit_vibration(bool permitted) {
    std::lock_guard lk(g_vib_m);
    g_vib_permitted = permitted;
    vibration_apply();
}

bool vibration_permitted() {
    std::lock_guard lk(g_vib_m);
    return g_vib_permitted;
}

void GetVibrationDeviceHandles(CPU& c) {
    const uint64_t out = c.x[0];
    const int count = std::min<int>(int(c.x[1]), kMotors);
    const uint32_t id = c.x[2] ? ld<uint32_t>(c.x[2]) : 0;
    NX_VIB_FIRST_CALL("GetVibrationDeviceHandles");
    if (!out || count < 1 || (id != 0 && id != 0x20)) {  // player 1 and handheld only
        c.x[0] = 0;
        return;
    }
    for (int k = 0; k < count; k++) st<uint32_t>(out + 4ull * k, 3u | (id & 0xFF) << 8 | uint32_t(k) << 16);
    c.x[0] = uint64_t(count);
}

// GetVibrationDeviceInfo(VibrationDeviceInfo* out, const Handle&): {u32 type (1 linear resonant actuator),
// u32 position (1 left, 2 right)}.
void GetVibrationDeviceInfo(CPU& c) {
    NX_VIB_FIRST_CALL("GetVibrationDeviceInfo");
    const uint32_t handle = c.x[1] ? ld<uint32_t>(c.x[1]) : 0;
    if (c.x[0]) st<uint32_t>(c.x[0], 1), st<uint32_t>(c.x[0] + 4, motor_of(handle) == 0 ? 1u : 2u);
    c.x[0] = 0;
}

void SendVibrationValue(CPU& c) {  // (const Handle&, const VibrationValue&)
    NX_VIB_FIRST_CALL("SendVibrationValue");
    send_values(c.x[0], c.x[1], 1);
    c.x[0] = 0;
}

void SendVibrationValues(CPU& c) {  // (const Handle* handles, const VibrationValue* values, int count)
    NX_VIB_FIRST_CALL("SendVibrationValues");
    send_values(c.x[0], c.x[1], uint64_t(std::max<int64_t>(int64_t(int32_t(c.x[2])), 0)));
    c.x[0] = 0;
}

void GetActualVibrationValue(CPU& c) {  // (VibrationValue* out, const Handle&)
    NX_VIB_FIRST_CALL("GetActualVibrationValue");
    float v[4];
    get_value(c.x[1] ? ld<uint32_t>(c.x[1]) : 0, v);
    for (int k = 0; k < 4 && c.x[0]; k++) st<float>(c.x[0] + 4ull * k, v[k]);
    c.x[0] = 0;
}

void PermitVibration(CPU& c) {  // (bool)
    NX_VIB_FIRST_CALL("PermitVibration");
    permit_vibration((c.x[0] & 0xFF) != 0);
    c.x[0] = 0;
}

void IsVibrationPermitted(CPU& c) { c.x[0] = vibration_permitted() ? 1 : 0; }

// The hid service, for what the SDK sends itself: its VibrationTarget (P5R plays its rumble through
// VibrationWriter -> VibrationMixer -> VibrationTarget, SDK code that runs as is) opens "hid" and sends each motor's
// value over IPC. Raw arguments as in IHidServer: 201 {u32 handle; VibrationValue value; u32 pad; u64 aruid},
// 202 {u32 handle; u32 pad; u64 aruid} -> VibrationValue, 204 {bool permitted} (PermitVibration), 205 -> bool
// (IsVibrationPermitted), 206 {u64 aruid} with the handles and values in the first two input buffers, 211 {u32 handle}
// -> bool. Everything else succeeds with no output (the npad itself is HLE above).
ServiceRegistrar r_hid("hid", [] {
    auto s = std::make_shared<Service>("hid");
    s->cmds[201] = [](IpcCtx& c) {  // SendVibrationValue
        NX_VIB_FIRST_CALL("hid 201 SendVibrationValue");
        if (c.in_size >= 20) send_values(reinterpret_cast<uint64_t>(c.in), reinterpret_cast<uint64_t>(c.in + 4), 1);
        return 0u;
    };
    s->cmds[202] = [](IpcCtx& c) {  // GetActualVibrationValue
        float v[4];
        get_value(c.arg<uint32_t>(0), v);
        for (float f : v) c.push(f);
        return 0u;
    };
    s->cmds[204] = [](IpcCtx& c) {  // PermitVibration
        NX_VIB_FIRST_CALL("hid 204 PermitVibration");
        permit_vibration(c.arg<uint8_t>(0) != 0);
        return 0u;
    };
    s->cmds[205] = [](IpcCtx& c) { c.push<uint8_t>(vibration_permitted() ? 1 : 0); return 0u; };  // IsVibrationPermitted
    s->cmds[206] = [](IpcCtx& c) {  // SendVibrationValues
        NX_VIB_FIRST_CALL("hid 206 SendVibrationValues");
        const Buffer handles = c.in_buf(0), values = c.in_buf(1);
        send_values(handles.addr, values.addr, std::min(handles.size / 4, values.size / 16));
        return 0u;
    };
    s->cmds[211] = [](IpcCtx& c) { c.push<uint8_t>(1); return 0u; };  // IsVibrationDeviceMounted
    return s;
});

void ShowControllerSupport(CPU& c) {                     // (ControllerSupportResultInfo*, const Arg&)
    st<int8_t>(c.x[0], 1);        // player count
    st<uint32_t>(c.x[0] + 4, 0);  // selected npad id: No1
    c.x[0] = 0;
}
void noop(CPU& c) { c.x[0] = 0; }

// TouchScreenState<N>: {int64 samplingNumber; int32 count; int32 reserved; TouchState touches[N]}. No touches.
void GetTouchScreenState(CPU& c) {
    st<int64_t>(c.x[0], int64_t(g_sampling));
    st<int32_t>(c.x[0] + 8, 0);
}

struct SixAxisState {
    int64_t delta_time;
    int64_t sampling_number;
    float accel[3];
    float gyro[3];
    float angle[3];
    float dir[3][3];
    uint32_t attributes;
    uint32_t reserved;
};
static_assert(sizeof(SixAxisState) == 0x60);

uint64_t g_sixaxis_sampling = 0;

class MotionSource {
public:
    virtual ~MotionSource() = default;
    virtual SixAxisState next() = 0;
};

class StickMotionSource final : public MotionSource {
public:
    SixAxisState next() override {
        SixAxisState state{};
        state.delta_time = 16666666;
        state.sampling_number = int64_t(++g_sixaxis_sampling);
        state.accel[1] = -1.0f;

        PadState p{};
        read_pad(p);
        float rx = float(p.rx) / float(kStickMax);
        float ry = float(p.ry) / float(kStickMax);

        uint64_t now = monotonic_ns();
        float dt = (last_time_ && now > last_time_) ? float(now - last_time_) * 1e-9f : 0.016f;
        if (dt > 0.1f) dt = 0.016f;
        last_time_ = now;

        float ang_vel_x = rx * 3.14159f;
        float ang_vel_y = ry * 3.14159f;
        angle_x_ = std::clamp(angle_x_ + ang_vel_x * dt, -1.57f, 1.57f);
        angle_y_ = std::clamp(angle_y_ + ang_vel_y * dt, -1.57f, 1.57f);
        if (std::abs(rx) < 0.05f) angle_x_ *= 0.95f;
        if (std::abs(ry) < 0.05f) angle_y_ *= 0.95f;

        state.gyro[0] = ang_vel_x;
        state.gyro[1] = ang_vel_y;
        state.angle[0] = angle_x_;
        state.angle[1] = angle_y_;
        state.dir[0][0] = state.dir[1][1] = state.dir[2][2] = 1.0f;
        state.attributes = 1;
        return state;
    }

private:
    float angle_x_ = 0.0f;
    float angle_y_ = 0.0f;
    uint64_t last_time_ = 0;
};

constexpr size_t kSixAxisRingSize = 32;
constexpr int64_t kSensorTimeoutNs = 250'000'000;
std::mutex g_sixaxis_mutex;
std::mutex g_sixaxis_log_mutex;
std::array<SixAxisState, kSixAxisRingSize> g_sixaxis_ring{};
size_t g_sixaxis_head = 0;
size_t g_sixaxis_count = 0;
StickMotionSource g_stick_motion;
MotionSource& g_fallback_source = g_stick_motion;
SixAxisState g_current_sensor_state{};
bool g_has_sensor_state = false;
int64_t g_last_gyro_arrival_ns = 0;
int64_t g_last_gyro_sample_ns = 0;
int64_t g_quiet_until_ns = 0;
int g_sensor_rotation = -1;
bool g_frame_initialized = false;
bool g_controller_frame = false;
float g_latest_accel[3] = {0.0f, -1.0f, 0.0f};
float g_gyro_bias[3]{};
int64_t g_bias_stable_since_ns = 0;
float g_motion_angle[3]{};

bool motion_enabled() {
    const char* e = std::getenv("NX_MOTION");
    return !e || std::strcmp(e, "0") != 0;
}

bool controller_frame() {
    const char* e = std::getenv("NX_MOTION_FRAME");
    return e && std::strcmp(e, "controller") == 0;
}

bool bias_enabled() {
    const char* e = std::getenv("NX_MOTION_BIAS");
    return !e || std::strcmp(e, "0") != 0;
}

void push_sixaxis_state(const SixAxisState& state) {
    g_sixaxis_ring[g_sixaxis_head] = state;
    g_sixaxis_head = (g_sixaxis_head + 1) % kSixAxisRingSize;
    g_sixaxis_count = std::min(g_sixaxis_count + 1, kSixAxisRingSize);
}

void map_to_screen(float x, float y, float z, int rotation, float out[3]) {
    switch ((rotation % 4 + 4) % 4) {
        case 1: out[0] = -y; out[1] = x;  break;
        case 2: out[0] = -x; out[1] = -y; break;
        case 3: out[0] = y;  out[1] = -x; break;
        default: out[0] = x; out[1] = y; break;
    }
    out[2] = z;
}

void map_to_switch_frame(const float screen[3], float out[3], bool acceleration) {
    constexpr float kGravity = 9.80665f;
    constexpr float kRadiansPerTurn = 6.2831853071795864769f;
    if (controller_frame()) {
        out[0] = screen[0];
        out[1] = -screen[2];
        out[2] = screen[1];
    } else {
        std::copy(screen, screen + 3, out);
    }
    if (acceleration) {
        for (int i = 0; i < 3; ++i) out[i] = -out[i] / kGravity;
    } else {
        for (int i = 0; i < 3; ++i) out[i] /= kRadiansPerTurn;
    }
}

SixAxisState neutral_sixaxis_state() {
    SixAxisState state{};
    state.delta_time = 16666666;
    state.accel[1] = -1.0f;
    state.dir[0][0] = state.dir[1][1] = state.dir[2][2] = 1.0f;
    state.attributes = 1;
    return state;
}

void write_sixaxis_state(uint64_t addr, const SixAxisState& state) {
    st<int64_t>(addr, state.delta_time);
    st<int64_t>(addr + 0x08, state.sampling_number);
    for (int i = 0; i < 3; ++i) {
        st<float>(addr + 0x10 + uint64_t(i) * 4, state.accel[i]);
        st<float>(addr + 0x1c + uint64_t(i) * 4, state.gyro[i]);
        st<float>(addr + 0x28 + uint64_t(i) * 4, state.angle[i]);
        for (int j = 0; j < 3; ++j)
            st<float>(addr + 0x34 + uint64_t(i * 3 + j) * 4, state.dir[i][j]);
    }
    st<uint32_t>(addr + 0x58, state.attributes);
    st<uint32_t>(addr + 0x5c, state.reserved);
}

int read_sixaxis_states(uint64_t out, int32_t requested, SixAxisState* newest = nullptr) {
    if (!out || requested <= 0) return 0;
    std::lock_guard lock(g_sixaxis_mutex);
    const int64_t now = int64_t(monotonic_ns());
    const bool sensor_live = motion_enabled() && g_last_gyro_arrival_ns > 0
        && now >= g_last_gyro_arrival_ns && now - g_last_gyro_arrival_ns <= kSensorTimeoutNs;
    if (!sensor_live) {
        g_sixaxis_head = 0;
        g_sixaxis_count = 0;
        push_sixaxis_state(g_fallback_source.next());
    } else if (g_sixaxis_count == 0) {
        SixAxisState held = g_has_sensor_state ? g_current_sensor_state : neutral_sixaxis_state();
        held.delta_time = 16666666;
        held.sampling_number = int64_t(++g_sixaxis_sampling);
        std::fill(std::begin(held.gyro), std::end(held.gyro), 0.0f);
        push_sixaxis_state(held);
    }

    const size_t count = std::min<size_t>(size_t(requested), g_sixaxis_count);
    if (newest && count) *newest = g_sixaxis_ring[(g_sixaxis_head + kSixAxisRingSize - 1) % kSixAxisRingSize];
    for (size_t i = 0; i < count; ++i) {
        const size_t index = (g_sixaxis_head + kSixAxisRingSize - 1 - i) % kSixAxisRingSize;
        write_sixaxis_state(out + i * sizeof(SixAxisState), g_sixaxis_ring[index]);
    }
    g_sixaxis_head = (g_sixaxis_head + kSixAxisRingSize - count) % kSixAxisRingSize;
    g_sixaxis_count -= count;
    return int(count);
}

void log_sixaxis_read(const SixAxisState& state, int32_t requested, int returned) {
    static const bool enabled = [] {
        const char* e = std::getenv("NX_LOG_MOTION");
        return e && std::strcmp(e, "1") == 0;
    }();
    if (!enabled) return;
    std::lock_guard lock(g_sixaxis_log_mutex);
    static uint64_t window_start = 0;
    static uint32_t reads = 0;
    const uint64_t now = monotonic_ns();
    if (!window_start) window_start = now;
    ++reads;
    if (now - window_start >= 1'000'000'000) {
        log("motion: reads=%u requested=%d returned=%d sample=%lld dt=%lld accel=(%.3f,%.3f,%.3f) gyro=(%.3f,%.3f,%.3f) angle=(%.3f,%.3f,%.3f)",
            reads, requested, returned, static_cast<long long>(state.sampling_number),
            static_cast<long long>(state.delta_time), state.accel[0], state.accel[1], state.accel[2],
            state.gyro[0], state.gyro[1], state.gyro[2], state.angle[0], state.angle[1], state.angle[2]);
        window_start = now;
        reads = 0;
    }
}

void GetSixAxisSensorHandles(CPU& c) {
    uint64_t out = c.x[0];
    int32_t count = int32_t(c.x[1]);
    if (out && count > 0) {
        for (int32_t i = 0; i < count; i++) {
            st<uint32_t>(out + i * 4, uint32_t(i + 1));
        }
    }
    c.x[0] = 0;  // nn::Result: 0 is ResultSuccess
}

void GetSixAxisSensorState(CPU& c) {
    if (c.x[0]) {
        SixAxisState state{};
        const int returned = read_sixaxis_states(c.x[0], 1, &state);
        if (returned > 0) log_sixaxis_read(state, 1, returned);
    }
}

void GetSixAxisSensorStates(CPU& c) {
    uint64_t out = c.x[0];
    int32_t requested = int32_t(c.x[1]);
    SixAxisState state{};
    const int returned = read_sixaxis_states(out, requested, &state);
    if (returned > 0) log_sixaxis_read(state, requested, returned);
    c.x[0] = uint64_t(returned);
}

}  // namespace

void sixaxis_motion_sensor_event(bool gyro, float x, float y, float z, int64_t timestamp_ns, int rotation) {
    if (!motion_enabled() || timestamp_ns <= 0) return;
    std::lock_guard lock(g_sixaxis_mutex);
    const bool frame = controller_frame();
    if (g_frame_initialized && frame != g_controller_frame) {
        std::fill(std::begin(g_motion_angle), std::end(g_motion_angle), 0.0f);
        g_sixaxis_head = 0;
        g_sixaxis_count = 0;
        g_has_sensor_state = false;
    }
    g_controller_frame = frame;
    g_frame_initialized = true;
    if (g_sensor_rotation < 0) {
        g_sensor_rotation = rotation;
    } else if (rotation != g_sensor_rotation) {
        g_sensor_rotation = rotation;
        g_quiet_until_ns = timestamp_ns + 400'000'000;
        g_sixaxis_head = 0;
        g_sixaxis_count = 0;
    }

    if (gyro) g_last_gyro_arrival_ns = int64_t(monotonic_ns());
    if (timestamp_ns < g_quiet_until_ns) return;

    float screen[3];
    map_to_screen(x, y, z, g_sensor_rotation, screen);
    if (!gyro) {
        map_to_switch_frame(screen, g_latest_accel, true);
        return;
    }

    float device_gyro[3] = {x, y, z};
    if (bias_enabled()) {
        bool stable = true;
        for (int i = 0; i < 3; ++i)
            stable = stable && std::abs(device_gyro[i] - g_gyro_bias[i]) <= 0.06f;
        if (!stable) {
            g_bias_stable_since_ns = 0;
        } else if (!g_bias_stable_since_ns) {
            g_bias_stable_since_ns = timestamp_ns;
        } else if (timestamp_ns - g_bias_stable_since_ns >= 1'500'000'000) {
            for (int i = 0; i < 3; ++i)
                g_gyro_bias[i] += 0.02f * (device_gyro[i] - g_gyro_bias[i]);
        }
    }
    float corrected[3] = {
        device_gyro[0] - g_gyro_bias[0],
        device_gyro[1] - g_gyro_bias[1],
        device_gyro[2] - g_gyro_bias[2]
    };
    map_to_screen(corrected[0], corrected[1], corrected[2], g_sensor_rotation, screen);
    if (std::abs(screen[2]) > 2.0f) {
        g_quiet_until_ns = timestamp_ns + 250'000'000;
        return;
    }

    int64_t delta_time = g_last_gyro_sample_ns ? timestamp_ns - g_last_gyro_sample_ns : 5'000'000;
    if (delta_time <= 0 || delta_time > 100'000'000) delta_time = 5'000'000;
    g_last_gyro_sample_ns = timestamp_ns;

    SixAxisState state{};
    state.delta_time = delta_time;
    state.sampling_number = int64_t(++g_sixaxis_sampling);
    state.attributes = 1;
    std::copy(std::begin(g_latest_accel), std::end(g_latest_accel), std::begin(state.accel));
    map_to_switch_frame(screen, state.gyro, false);
    const float dt = float(delta_time) * 1e-9f;
    for (int i = 0; i < 3; ++i) {
        g_motion_angle[i] += state.gyro[i] * dt;
        state.angle[i] = g_motion_angle[i];
    }
    state.dir[0][0] = state.dir[1][1] = state.dir[2][2] = 1.0f;
    g_current_sensor_state = state;
    g_has_sensor_state = true;
    push_sixaxis_state(state);
}

NX_HLE("_ZN2nn3hid14InitializeNpadEv", noop);
NX_HLE("_ZN2nn3hid24SetSupportedNpadStyleSetENS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", noop);
NX_HLE("_ZN2nn3hid18SetNpadJoyHoldTypeENS0_15NpadJoyHoldTypeE", noop);
NX_HLE("_ZN2nn3hid22SetSupportedNpadIdTypeEPKjm", noop);
NX_HLE("_ZN2nn3hid27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE", BindNpadStyleSetUpdateEvent);
NX_HLE("_ZN2nn3hid15GetNpadStyleSetERKj", GetNpadStyleSet);
NX_HLE("_ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj", GetNpadState);
NX_HLE("_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyDualStateERKj", GetNpadState);
NX_HLE("_ZN2nn3hid12GetNpadStateEPNS0_17NpadHandheldStateERKj", GetNpadState);
NX_HLE("_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", GetVibrationDeviceHandles);
NX_HLE("_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE", noop);
NX_HLE("_ZN2nn3hid22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE", GetVibrationDeviceInfo);
NX_HLE("_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE", ShowControllerSupport);
// SDK 16 (Super Mario Bros. Wonder)
NX_HLE("_ZN2nn3hid13GetNpadStatesEPNS0_16NpadFullKeyStateEiRKj", GetNpadStatesFullKey);
NX_HLE("_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyDualStateEiRKj", GetNpadStatesOther);
NX_HLE("_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyLeftStateEiRKj", GetNpadStatesOther);
NX_HLE("_ZN2nn3hid13GetNpadStatesEPNS0_17NpadHandheldStateEiRKj", GetNpadStatesOther);
NX_HLE("_ZN2nn3hid13GetNpadStatesEPNS0_17NpadJoyRightStateEiRKj", GetNpadStatesOther);
NX_HLE("_ZN2nn3hid15InitializeMouseEv", noop);
NX_HLE("_ZN2nn3hid14GetMouseStatesEPNS0_10MouseStateEi", GetMouseStates);
NX_HLE("_ZN2nn3hid18InitializeKeyboardEv", noop);
NX_HLE("_ZN2nn3hid16GetKeyboardStateEPNS0_13KeyboardStateE", GetKeyboardState);
NX_HLE("_ZN2nn3hid14DisconnectNpadERKj", noop);
NX_HLE("_ZN2nn3hid18SwapNpadAssignmentERKjS2_", noop);
NX_HLE("_ZN2nn3hid30SetNpadJoyAssignmentModeSingleERKj", noop);
NX_HLE("_ZN2nn3hid21StartLrAssignmentModeEv", noop);
NX_HLE("_ZN2nn3hid20StopLrAssignmentModeEv", noop);
NX_HLE("_ZN2nn3hid20GetNpadJoyAssignmentERKj", zero);  // dual
NX_HLE("_ZN2nn3hid20IsVibrationPermittedEv", IsVibrationPermitted);
NX_HLE("_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE", SendVibrationValue);
NX_HLE("_ZN2nn3hid19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi", SendVibrationValues);
NX_HLE("_ZN2nn3hid23GetActualVibrationValueEPNS0_14VibrationValueERKNS0_21VibrationDeviceHandleE", GetActualVibrationValue);
NX_HLE("_ZN2nn3hid15PermitVibrationEb", PermitVibration);
NX_HLE("_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", GetSixAxisSensorHandles);
NX_HLE("_ZN2nn3hid18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE", noop);
NX_HLE("_ZN2nn3hid25SetGyroscopeZeroDriftModeERKNS0_19SixAxisSensorHandleENS0_22GyroscopeZeroDriftModeE", noop);
NX_HLE("_ZN2nn3hid22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE", GetSixAxisSensorStates);
// SDK 13 (Persona 5 Royal)
NX_HLE("_ZN2nn3hid21InitializeTouchScreenEv", noop);
NX_HLE("_ZN2nn3hid19GetTouchScreenStateILm16EEEvPNS0_16TouchScreenStateIXT_EEE", GetTouchScreenState);
NX_HLE("_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE", GetSixAxisSensorState);
NX_HLE("_ZN2nn3hid17StopSixAxisSensorERKNS0_19SixAxisSensorHandleE", noop);
NX_HLE("_ZN2nn3hid34ResetSixAxisSensorFusionParametersERKNS0_19SixAxisSensorHandleE", noop);
NX_HLE("_ZN2nn3hid28SetNpadJoyAssignmentModeDualERKj", noop);

}  // namespace nx
