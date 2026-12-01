// Scripted input (PS4RL_PAD_SCRIPT, see libScePad.h): parsing and applying the timed events.

#include <algorithm>
#include <cctype>
#include <sstream>
#include <stdexcept>
#include <string>

#include "ps4/libScePad.h"

namespace ps4::libScePad {
namespace {

constexpr double kTapSeconds = 0.15;
constexpr uint8_t kTriggerButton = 30;  // L2 / R2 count as pressed above this

uint32_t button_bit(const std::string& name) {
    static const struct {
        const char* name;
        uint32_t bit;
    } buttons[] = {{"cross", kButtonCross},     {"circle", kButtonCircle}, {"square", kButtonSquare}, {"triangle", kButtonTriangle},
                   {"l1", kButtonL1},           {"r1", kButtonR1},         {"l2", kButtonL2},         {"r2", kButtonR2},
                   {"l3", kButtonL3},           {"r3", kButtonR3},         {"options", kButtonOptions}, {"touchpad", kButtonTouchPad},
                   {"up", kButtonUp},           {"down", kButtonDown},     {"left", kButtonLeft},     {"right", kButtonRight}};
    for (const auto& b : buttons) {
        if (name == b.name) return b.bit;
    }
    return 0;
}

}  // namespace

PadScript parse_pad_script(const std::string& text) {
    PadScript script;
    std::istringstream lines(text);
    std::string line;
    for (int number = 1; std::getline(lines, line); ++number) {
        const std::string content = line.substr(0, line.find('#'));
        std::istringstream in(content);
        auto bad = [&](const std::string& why) {
            return std::invalid_argument("pad script line " + std::to_string(number) + ": " + why + " (" + line + ")");
        };
        PadScriptEvent e;
        std::string command;
        if (!(in >> e.at)) {
            if (content.find_first_not_of(" \t\r") == std::string::npos) continue;  // blank or comment
            throw bad("expected a time in seconds");
        }
        if (e.at < 0 || !(in >> command)) throw bad("expected a command after the time");
        std::transform(command.begin(), command.end(), command.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        std::string arg;
        if (command == "down" || command == "up" || command == "tap") {
            if (!(in >> arg) || (e.button = button_bit(arg)) == 0) throw bad("unknown button");
            e.kind = command == "up" ? PadScriptEvent::Kind::Up : PadScriptEvent::Kind::Down;
        } else if (command == "stick") {
            if (!(in >> arg) || (arg != "left" && arg != "right")) throw bad("stick left or right");
            e.kind = PadScriptEvent::Kind::Stick;
            e.which = arg == "right" ? 1 : 0;
            if (!(in >> e.value[0] >> e.value[1])) throw bad("expected x and y");
        } else if (command == "trigger") {
            if (!(in >> arg) || (arg != "l2" && arg != "r2")) throw bad("trigger l2 or r2");
            e.kind = PadScriptEvent::Kind::Trigger;
            e.which = arg == "r2" ? 1 : 0;
            if (!(in >> e.value[0])) throw bad("expected a value");
        } else if (command == "accel" || command == "gyro") {
            e.kind = command == "accel" ? PadScriptEvent::Kind::Accel : PadScriptEvent::Kind::Gyro;
            if (!(in >> e.value[0] >> e.value[1] >> e.value[2])) throw bad("expected x, y and z");
        } else {
            throw bad("unknown command " + command);
        }
        if (e.kind == PadScriptEvent::Kind::Stick || e.kind == PadScriptEvent::Kind::Trigger) {
            for (int i = 0; i < (e.kind == PadScriptEvent::Kind::Stick ? 2 : 1); ++i) {
                if (e.value[i] < 0 || e.value[i] > 255) throw bad("values are 0..255");
            }
        }
        if (in >> arg) throw bad("unexpected " + arg);
        e.text = content.substr(content.find_first_not_of(" \t"));
        while (!e.text.empty() && std::isspace(static_cast<unsigned char>(e.text.back()))) e.text.pop_back();
        script.events.push_back(e);
        if (command == "tap") {  // released again after a moment
            PadScriptEvent release = e;
            release.at = e.at + kTapSeconds;
            release.kind = PadScriptEvent::Kind::Up;
            release.text = "(" + e.text + ": released)";
            script.events.push_back(release);
        }
    }
    std::stable_sort(script.events.begin(), script.events.end(), [](const PadScriptEvent& a, const PadScriptEvent& b) { return a.at < b.at; });
    return script;
}

void append_pad_script(PadScript& script, const std::string& text, double now) {
    PadScript more = parse_pad_script(text);
    for (PadScriptEvent& e : more.events) {
        e.at += now;
        script.events.push_back(std::move(e));
    }
    std::stable_sort(script.events.begin(), script.events.end(), [](const PadScriptEvent& a, const PadScriptEvent& b) { return a.at < b.at; });
}

void apply_pad_script(const PadScript& script, double seconds, HostPadState& state) {
    uint32_t held = 0;
    bool stick_set[2] = {}, trigger_set[2] = {}, accel_set = false, gyro_set = false;
    float stick[2][2] = {}, trigger[2] = {}, accel[3] = {}, gyro[3] = {};
    for (const PadScriptEvent& e : script.events) {
        if (e.at > seconds) break;
        switch (e.kind) {
            case PadScriptEvent::Kind::Down: held |= e.button; break;
            case PadScriptEvent::Kind::Up: held &= ~e.button; break;
            case PadScriptEvent::Kind::Stick:
                stick_set[e.which] = true;
                stick[e.which][0] = e.value[0];
                stick[e.which][1] = e.value[1];
                break;
            case PadScriptEvent::Kind::Trigger:
                trigger_set[e.which] = true;
                trigger[e.which] = e.value[0];
                break;
            case PadScriptEvent::Kind::Accel:
                accel_set = true;
                std::copy(e.value, e.value + 3, accel);
                break;
            case PadScriptEvent::Kind::Gyro:
                gyro_set = true;
                std::copy(e.value, e.value + 3, gyro);
                break;
        }
    }
    state.buttons |= held;
    if (stick_set[0]) state.lx = static_cast<uint8_t>(stick[0][0]), state.ly = static_cast<uint8_t>(stick[0][1]);
    if (stick_set[1]) state.rx = static_cast<uint8_t>(stick[1][0]), state.ry = static_cast<uint8_t>(stick[1][1]);
    for (int i = 0; i < 2; ++i) {
        if (!trigger_set[i]) continue;
        const auto v = static_cast<uint8_t>(trigger[i]);
        (i == 0 ? state.l2 : state.r2) = v;
        if (v > kTriggerButton) state.buttons |= i == 0 ? kButtonL2 : kButtonR2;
    }
    if (accel_set || gyro_set) {
        // The script's sensors replace the controller's; their clock is the script's (the
        // orientation is integrated over it, wrapping like the DualSense's 32-bit / 3 count).
        state.motion = true;
        if (accel_set) {
            std::copy(accel, accel + 3, state.acceleration);
        } else if (state.acceleration[0] == 0 && state.acceleration[1] == 0 && state.acceleration[2] == 0) {
            state.acceleration[1] = 1.0f;  // gyro only, without a controller: lying flat
        }
        std::copy(gyro, gyro + 3, state.angular_velocity);
        state.sensor_time_us = static_cast<uint64_t>(seconds * 1e6) % ((1ull << 32) / 3);
    }
}

}  // namespace ps4::libScePad
