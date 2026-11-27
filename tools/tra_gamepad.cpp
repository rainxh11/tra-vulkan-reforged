#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <xinput.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>

namespace {

struct Slot {
    SDL_Gamepad* pad = nullptr;
    SDL_JoystickID id = 0;
    XINPUT_STATE state{};
};

class Gamepads {
public:
    Gamepads() : ready(SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        if (ready)
            SDL_SetGamepadEventsEnabled(false);
    }

    Slot* poll(DWORD index) {
        if (!ready)
            return nullptr;
        const auto now = GetTickCount64();
        if (now >= update_at) {
            SDL_UpdateGamepads();
            update_at = now + 4;
        }
        for (auto& slot : slots) {
            if (slot.pad && !SDL_GamepadConnected(slot.pad)) {
                SDL_CloseGamepad(slot.pad);
                slot = {};
                scan_at = 0;
            }
        }
        if (now >= scan_at) {
            scan_at = now + 500;
            scan();
        }
        return slots[index].pad ? &slots[index] : nullptr;
    }

private:
    void scan() {
        int count = 0;
        auto* devices = SDL_GetGamepads(&count);
        if (!devices)
            return;
        // Prefer Xbox-compatible devices for the first slot while preserving
        // the indices assigned to any controllers already in use.
        for (const auto xbox_pass : {true, false}) {
            for (int i = 0; i < count; ++i) {
                const auto id = devices[i];
                const auto type = SDL_GetGamepadTypeForID(id);
                const bool xbox = type == SDL_GAMEPAD_TYPE_XBOX360 || type == SDL_GAMEPAD_TYPE_XBOXONE;
                if (xbox != xbox_pass || std::any_of(slots.begin(), slots.end(),
                    [id](const auto& slot) { return slot.id == id; }))
                    continue;
                const auto free = std::find_if(slots.begin(), slots.end(),
                    [](const auto& slot) { return !slot.pad; });
                if (free == slots.end())
                    break;
                if (auto* pad = SDL_OpenGamepad(id))
                    *free = {pad, id, {1, {}}};
            }
        }
        SDL_free(devices);
    }

    bool ready;
    ULONGLONG update_at = 0, scan_at = 0;
    std::array<Slot, XUSER_MAX_COUNT> slots{};
};

std::mutex gamepad_mutex;

Gamepads& gamepads() {
    static Gamepads pads;
    return pads;
}

XINPUT_GAMEPAD read_state(SDL_Gamepad* pad) {
    static constexpr std::pair<SDL_GamepadButton, WORD> buttons[] = {
        {SDL_GAMEPAD_BUTTON_SOUTH, XINPUT_GAMEPAD_A},
        {SDL_GAMEPAD_BUTTON_EAST, XINPUT_GAMEPAD_B},
        {SDL_GAMEPAD_BUTTON_WEST, XINPUT_GAMEPAD_X},
        {SDL_GAMEPAD_BUTTON_NORTH, XINPUT_GAMEPAD_Y},
        {SDL_GAMEPAD_BUTTON_BACK, XINPUT_GAMEPAD_BACK},
        {SDL_GAMEPAD_BUTTON_START, XINPUT_GAMEPAD_START},
        {SDL_GAMEPAD_BUTTON_LEFT_STICK, XINPUT_GAMEPAD_LEFT_THUMB},
        {SDL_GAMEPAD_BUTTON_RIGHT_STICK, XINPUT_GAMEPAD_RIGHT_THUMB},
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, XINPUT_GAMEPAD_LEFT_SHOULDER},
        {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER},
        {SDL_GAMEPAD_BUTTON_DPAD_UP, XINPUT_GAMEPAD_DPAD_UP},
        {SDL_GAMEPAD_BUTTON_DPAD_DOWN, XINPUT_GAMEPAD_DPAD_DOWN},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_LEFT},
        {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, XINPUT_GAMEPAD_DPAD_RIGHT},
    };
    const auto axis = [pad](SDL_GamepadAxis name) { return int(SDL_GetGamepadAxis(pad, name)); };
    const auto trigger = [&](SDL_GamepadAxis name) {
        return BYTE(std::clamp(axis(name), 0, 32767) * 255 / 32767);
    };
    const auto vertical = [&](SDL_GamepadAxis name) { return SHORT(std::min(-axis(name), 32767)); };
    XINPUT_GAMEPAD state{};
    for (const auto& [button, mask] : buttons)
        if (SDL_GetGamepadButton(pad, button))
            state.wButtons |= mask;
    state.bLeftTrigger = trigger(SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
    state.bRightTrigger = trigger(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
    state.sThumbLX = SHORT(axis(SDL_GAMEPAD_AXIS_LEFTX));
    state.sThumbLY = vertical(SDL_GAMEPAD_AXIS_LEFTY);
    state.sThumbRX = SHORT(axis(SDL_GAMEPAD_AXIS_RIGHTX));
    state.sThumbRY = vertical(SDL_GAMEPAD_AXIS_RIGHTY);
    return state;
}

} // namespace

extern "C" DWORD WINAPI TraGetState(DWORD index, XINPUT_STATE* state) {
    if (index >= XUSER_MAX_COUNT || !state)
        return ERROR_BAD_ARGUMENTS;
    std::lock_guard lock(gamepad_mutex);
    auto* slot = gamepads().poll(index);
    if (!slot)
        return ERROR_DEVICE_NOT_CONNECTED;
    const auto input = read_state(slot->pad);
    if (std::memcmp(&slot->state.Gamepad, &input, sizeof input) != 0) {
        ++slot->state.dwPacketNumber;
        slot->state.Gamepad = input;
    }
    *state = slot->state;
    return ERROR_SUCCESS;
}

extern "C" DWORD WINAPI TraSetState(DWORD index, XINPUT_VIBRATION* vibration) {
    if (index >= XUSER_MAX_COUNT || !vibration)
        return ERROR_BAD_ARGUMENTS;
    std::lock_guard lock(gamepad_mutex);
    auto* slot = gamepads().poll(index);
    if (!slot)
        return ERROR_DEVICE_NOT_CONNECTED;
    return SDL_RumbleGamepad(slot->pad, vibration->wLeftMotorSpeed, vibration->wRightMotorSpeed, 60000)
        ? ERROR_SUCCESS : ERROR_NOT_SUPPORTED;
}
