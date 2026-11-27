#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "vendor/toml.hpp"
#include "tra_setup.hpp"
#include "tra_save_slots.hpp"

namespace {
namespace fs = std::filesystem;

struct SettingsKey {
    std::string table;
};

std::mutex settings_mutex;

std::wstring wide(std::string_view source, UINT page)
{
    if (source.empty())
        return {};
    int size = MultiByteToWideChar(page, MB_ERR_INVALID_CHARS, source.data(),
                                   static_cast<int>(source.size()), nullptr, 0);
    if (!size)
        throw ERROR_INVALID_DATA;
    std::wstring result(size, L'\0');
    MultiByteToWideChar(page, MB_ERR_INVALID_CHARS, source.data(),
                        static_cast<int>(source.size()), result.data(), size);
    return result;
}

std::string narrow(std::wstring_view source, UINT page)
{
    if (source.empty())
        return {};
    DWORD flags = page == CP_UTF8 ? WC_ERR_INVALID_CHARS : 0;
    int size = WideCharToMultiByte(page, flags, source.data(),
                                   static_cast<int>(source.size()), nullptr, 0, nullptr, nullptr);
    if (!size)
        throw ERROR_INVALID_DATA;
    std::string result(size, '\0');
    WideCharToMultiByte(page, flags, source.data(),
                        static_cast<int>(source.size()), result.data(), size, nullptr, nullptr);
    return result;
}

std::wstring from_ansi(LPCSTR value)
{
    return value ? wide(value, CP_ACP) : std::wstring{};
}

const std::wstring& executable_path()
{
    static const std::wstring path = [] {
        wchar_t executable[MAX_PATH];
        DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
        if (!length || length >= MAX_PATH)
            throw ERROR_FILENAME_EXCED_RANGE;
        auto name = std::wstring(executable, length);
        return name.substr(0, name.find_last_of(L"\\/") + 1);
    }();
    return path;
}

const std::wstring& user_path()
{
    static const std::wstring path = executable_path() + L"user_data\\";
    if (path.size() >= MAX_PATH)
        throw ERROR_FILENAME_EXCED_RANGE;
    const auto directory = path.substr(0, path.size() - 1);
    if (!CreateDirectoryW(directory.c_str(), nullptr)) {
        DWORD error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS)
            throw error;
        DWORD flags = GetFileAttributesW(directory.c_str());
        if (flags == INVALID_FILE_ATTRIBUTES || !(flags & FILE_ATTRIBUTE_DIRECTORY))
            throw ERROR_DIRECTORY;
    }
    return path;
}

bool equal(std::wstring_view left, std::wstring_view right)
{
    if (left.empty() || right.empty())
        return left.empty() && right.empty();
    return CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
                                right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

std::string table_name(HKEY root, std::wstring_view path)
{
    constexpr std::wstring_view prefix = L"SOFTWARE\\Crystal Dynamics\\Tomb Raider: Anniversary";
    if (root != HKEY_CURRENT_USER && root != HKEY_LOCAL_MACHINE)
        throw ERROR_FILE_NOT_FOUND;
    if (path.size() < prefix.size() || !equal(path.substr(0, prefix.size()), prefix))
        throw ERROR_FILE_NOT_FOUND;
    auto tail = path.substr(prefix.size());
    if (tail.empty())
        return root == HKEY_CURRENT_USER ? "game" : "installation";
    if (root != HKEY_CURRENT_USER || tail.front() != L'\\')
        throw ERROR_FILE_NOT_FOUND;
    tail.remove_prefix(1);
    if (equal(tail, L"Graphics"))
        return "graphics";
    if (equal(tail, L"Input"))
        return "input";
    if (tail.size() > 6 && equal(tail.substr(0, 6), L"Input\\"))
        return "input." + narrow(tail.substr(6), CP_UTF8);
    throw ERROR_FILE_NOT_FOUND;
}

auto find(toml::table& table, std::string_view name)
{
    const auto wanted = wide(name, CP_UTF8);
    return std::find_if(table.begin(), table.end(), [&](const auto& item) {
        return equal(wide(item.first.str(), CP_UTF8), wanted);
    });
}

struct FileLock {
    explicit FileLock(const std::wstring& path)
    {
        handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                             FILE_ATTRIBUTE_HIDDEN, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            throw GetLastError();
        if (!LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &region)) {
            DWORD error = GetLastError();
            CloseHandle(handle);
            throw error;
        }
    }
    ~FileLock()
    {
        UnlockFileEx(handle, 0, 1, 0, &region);
        CloseHandle(handle);
    }
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
    HANDLE handle = INVALID_HANDLE_VALUE;
    OVERLAPPED region{};
};

struct SettingsStore {
    std::lock_guard<std::mutex> guard{settings_mutex};
    const std::wstring& directory = user_path();
    const std::wstring filename = directory + L"settings.toml";
    FileLock lock{directory + L".settings.lock"};
    toml::table data;
    bool dirty = false;

    SettingsStore()
    {
        DWORD flags = GetFileAttributesW(filename.c_str());
        if (flags == INVALID_FILE_ATTRIBUTES) {
            DWORD error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND)
                throw error;
            return;
        }
        std::ifstream input(fs::path(filename), std::ios::binary);
        if (!input)
            throw ERROR_READ_FAULT;
        data = toml::parse(input);
    }

    void flush()
    {
        auto temporary = filename + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
        try {
            std::ofstream output(fs::path(temporary), std::ios::binary | std::ios::trunc);
            output << data << '\n';
            output.close();
            if (!output)
                throw ERROR_WRITE_FAULT;
            if (!MoveFileExW(temporary.c_str(), filename.c_str(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                throw GetLastError();
        } catch (...) {
            DeleteFileW(temporary.c_str());
            throw;
        }
    }
};

thread_local SettingsStore* paused_settings = nullptr;

struct SettingsFile {
    std::optional<SettingsStore> owned;
    SettingsStore& store = paused_settings ? *paused_settings : owned.emplace();
    const std::wstring& directory = store.directory;
    toml::table& data = store.data;

    void save()
    {
        if (paused_settings == &store)
            store.dirty = true;
        else
            store.flush();
    }
};

toml::table& key_table(SettingsFile& settings, HKEY handle)
{
    if (!handle)
        throw ERROR_INVALID_HANDLE;
    auto name = reinterpret_cast<SettingsKey*>(handle)->table;
    auto item = find(settings.data, name);
    if (item == settings.data.end() || !item->second.is_table())
        throw ERROR_FILE_NOT_FOUND;
    return *item->second.as_table();
}

LSTATUS open(HKEY root, std::wstring_view path, PHKEY handle, bool create, LPDWORD disposition)
{
    if (!handle)
        return ERROR_INVALID_PARAMETER;
    *handle = nullptr;
    auto name = table_name(root, path);
    SettingsFile settings;
    auto item = find(settings.data, name);
    bool existed = item != settings.data.end();
    if (existed && !item->second.is_table())
        return ERROR_INVALID_DATA;
    if (!existed) {
        if (!create)
            return ERROR_FILE_NOT_FOUND;
        settings.data.insert(name, toml::table{});
        settings.save();
    }
    if (disposition)
        *disposition = existed ? REG_OPENED_EXISTING_KEY : REG_CREATED_NEW_KEY;
    *handle = reinterpret_cast<HKEY>(new SettingsKey{std::move(name)});
    return ERROR_SUCCESS;
}

std::string hex_encode(const BYTE* bytes, size_t size)
{
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(2 * size);
    for (size_t i = 0; i < size; ++i) {
        result.push_back(digits[bytes[i] >> 4]);
        result.push_back(digits[bytes[i] & 15]);
    }
    return result;
}

int digit(char value)
{
    if ('0' <= value && value <= '9')
        return value - '0';
    if ('a' <= value && value <= 'f')
        return value - 'a' + 10;
    if ('A' <= value && value <= 'F')
        return value - 'A' + 10;
    throw ERROR_INVALID_DATA;
}

struct Value {
    DWORD type;
    std::vector<BYTE> bytes;
};

Value read_value(const toml::node& node, bool unicode)
{
    if (auto number = node.value_exact<int64_t>()) {
        if (*number < 0 || *number > UINT32_MAX)
            throw ERROR_INVALID_DATA;
        DWORD value = static_cast<DWORD>(*number);
        auto bytes = reinterpret_cast<const BYTE*>(&value);
        return {REG_DWORD, {bytes, bytes + sizeof(value)}};
    }
    if (auto text = node.value_exact<std::string_view>()) {
        auto decoded = wide(*text, CP_UTF8);
        if (unicode) {
            auto bytes = reinterpret_cast<const BYTE*>(decoded.c_str());
            return {REG_SZ, {bytes, bytes + (decoded.size() + 1) * sizeof(wchar_t)}};
        }
        auto encoded = narrow(decoded, CP_ACP);
        auto bytes = reinterpret_cast<const BYTE*>(encoded.c_str());
        return {REG_SZ, {bytes, bytes + encoded.size() + 1}};
    }
    if (auto raw = node.as_table()) {
        auto type = (*raw)["type"].value_exact<int64_t>();
        auto hex = (*raw)["hex"].value_exact<std::string_view>();
        if (type && *type >= 0 && *type <= UINT32_MAX && hex && hex->size() % 2 == 0) {
            Value result{static_cast<DWORD>(*type), {}};
            result.bytes.reserve(hex->size() / 2);
            for (size_t i = 0; i < hex->size(); i += 2)
                result.bytes.push_back(static_cast<BYTE>(16 * digit((*hex)[i]) + digit((*hex)[i + 1])));
            return result;
        }
    }
    throw ERROR_INVALID_DATA;
}

void put_value(toml::table& table, std::string_view name, DWORD type,
               const BYTE* bytes, DWORD size, bool unicode)
{
    if ((!bytes && size) || size > 65536)
        throw ERROR_INVALID_PARAMETER;
    if (type == REG_DWORD && size == sizeof(DWORD)) {
        DWORD number;
        std::memcpy(&number, bytes, sizeof(number));
        table.insert_or_assign(name, static_cast<int64_t>(number));
        return;
    }
    if (type == REG_SZ && size) {
        try {
            if (unicode && size % sizeof(wchar_t) == 0) {
                std::wstring text(size / sizeof(wchar_t), L'\0');
                std::memcpy(text.data(), bytes, size);
                if (text.find(L'\0') == text.size() - 1) {
                    text.pop_back();
                    table.insert_or_assign(name, narrow(text, CP_UTF8));
                    return;
                }
            } else if (!unicode && std::memchr(bytes, 0, size) == bytes + size - 1) {
                std::string_view text(reinterpret_cast<const char*>(bytes), size - 1);
                table.insert_or_assign(name, narrow(wide(text, CP_ACP), CP_UTF8));
                return;
            }
        } catch (LONG) {
            // Nonstandard string-shaped values retain their exact bytes.
        }
    }
    toml::table raw{{"type", static_cast<int64_t>(type)}, {"hex", hex_encode(bytes, size)}};
    raw.is_inline(true);
    table.insert_or_assign(name, std::move(raw));
}

LSTATUS copy_value(const Value& value, LPDWORD type, LPBYTE bytes, LPDWORD length)
{
    if (bytes && !length)
        return ERROR_INVALID_PARAMETER;
    if (type)
        *type = value.type;
    if (!length)
        return ERROR_SUCCESS;
    DWORD capacity = bytes ? *length : 0;
    *length = static_cast<DWORD>(value.bytes.size());
    if (bytes && capacity < *length)
        return ERROR_MORE_DATA;
    if (bytes && *length)
        std::memcpy(bytes, value.bytes.data(), *length);
    return ERROR_SUCCESS;
}

LSTATUS query(HKEY key, std::wstring_view name, LPDWORD type, LPBYTE bytes, LPDWORD size, bool unicode)
{
    SettingsFile settings;
    auto& table = key_table(settings, key);
    auto item = find(table, narrow(name, CP_UTF8));
    if (reinterpret_cast<const SettingsKey*>(key)->table == "graphics" && equal(name, L"AntiAliasing")) {
        struct AntiAliasingTweaks { bool smaa = false; const wchar_t* ambientOcclusion = L"cacao"; };
        static const auto tweaks = [&] {
            try {
                std::ifstream input(fs::path(settings.directory + L"tweaks.toml"), std::ios::binary);
                if (input) {
                    const auto config = toml::parse(input);
                    const auto graphics = config["graphics"];
                    AntiAliasingTweaks result;
                    result.smaa = graphics["smaa"].value_or(false);
                    const auto mode = graphics["ambient_occlusion"].value<std::string>();
                    if (mode == "off")
                        result.ambientOcclusion = nullptr;
                    else if (mode == "assao")
                        result.ambientOcclusion = L"assao";
                    else if (mode == "gtao")
                        result.ambientOcclusion = L"gtao";
                    else if (mode == "native" || (!mode && graphics["ambient_occlusion_mxao"].value_or(false)))
                        result.ambientOcclusion = L"native";
                    return result;
                }
            } catch (const toml::parse_error&) {
            }
            return AntiAliasingTweaks{};
        }();
        const auto shadow = find(table, "EnableShadows");
        const bool shadows = shadow != table.end() && shadow->second.value_or(0) != 0;
        const bool multisampling = item != table.end() && item->second.value_or(0) != 0;
        // Keep the game's shadow path single-sampled. The renderer applies
        // SMAA to the final scene instead when the two settings conflict.
        const bool use_smaa = tweaks.smaa || tweaks.ambientOcclusion || (shadows && multisampling);
        SetEnvironmentVariableW(L"TRA_NATIVE_AO", tweaks.ambientOcclusion);
        SetEnvironmentVariableW(L"TRA_SMAA", use_smaa ? L"1" : nullptr);
        if (use_smaa)
            return copy_value({REG_DWORD, {0, 0, 0, 0}}, type, bytes, size);
    }
    if (item != table.end())
        return copy_value(read_value(item->second, unicode), type, bytes, size);

    // The game asks for its last profile before enumerating the save slots.
    // Older portable releases copied this profile but did not select it.
    if (reinterpret_cast<const SettingsKey*>(key)->table == "game" && equal(name, L"MRUProfileName")) {
        WIN32_FILE_ATTRIBUTE_DATA profile{};
        const auto path = settings.directory + L"Default Profile\\Profile.TRAProfile";
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &profile) &&
            !(profile.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            profile.nFileSizeHigh == 0 && profile.nFileSizeLow == 0x27c00) {
            const toml::value<std::string> fallback{"Default Profile"};
            return copy_value(read_value(fallback, unicode), type, bytes, size);
        }
    }
    return ERROR_FILE_NOT_FOUND;
}

LSTATUS set(HKEY key, std::wstring_view name, DWORD type, const BYTE* bytes, DWORD size, bool unicode)
{
    SettingsFile settings;
    auto& table = key_table(settings, key);
    auto spelling = narrow(name, CP_UTF8);
    auto item = find(table, spelling);
    if (item != table.end()) {
        spelling = item->first.str();
        try {
            const auto current = read_value(item->second, unicode);
            if (current.type == type && current.bytes.size() == size &&
                (!size || (bytes && std::memcmp(current.bytes.data(), bytes, size) == 0)))
                return ERROR_SUCCESS;
        } catch (DWORD) {
            // A valid write can repair a malformed existing value.
        } catch (LONG) {
        }
    }
    put_value(table, spelling, type, bytes, size, unicode);
    settings.save();
    return ERROR_SUCCESS;
}

template<class F> LSTATUS checked(F operation) noexcept
{
    try { return operation(); }
    catch (DWORD error) { return error; }
    catch (LONG error) { return error; }
    catch (const std::bad_alloc&) { return ERROR_NOT_ENOUGH_MEMORY; }
    catch (...) { return ERROR_INVALID_DATA; }
}

template<size_t N>
void patch_game_code(size_t rva, const std::array<BYTE, N>& expected,
                  const std::array<BYTE, N>& replacement)
{
    auto module = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr));
    if (!module)
        return;
    auto site = module + rva;
    MEMORY_BASIC_INFORMATION region{};
    if (!VirtualQuery(site, &region, sizeof(region)) || region.AllocationBase != module ||
        region.State != MEM_COMMIT || region.RegionSize < N ||
        site - static_cast<BYTE*>(region.BaseAddress) > region.RegionSize - N ||
        std::memcmp(site, expected.data(), N) != 0)
        return;
    DWORD previous{};
    if (!VirtualProtect(site, N, PAGE_EXECUTE_READWRITE, &previous))
        return;
    std::memcpy(site, replacement.data(), N);
    FlushInstructionCache(GetCurrentProcess(), site, N);
    VirtualProtect(site, N, previous, &previous);
}


// The original extractor strips quotes and then tokenizes on whitespace, so a
// valid original save under "Profile 1" exits at startup before the native loader.
// Retain Windows argument quoting and leave all native path/format checks intact.
void __cdecl launch_option(const wchar_t*, const wchar_t* option, wchar_t* destination)
{
    if (!destination)
        return;
    destination[0] = L'\0';
    if (!option)
        return;
    int count = 0;
    auto arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!arguments)
        return;
    const size_t length = std::wcslen(option);
    for (int index = 1; index < count; ++index) {
        const wchar_t* value = nullptr;
        if (_wcsicmp(arguments[index], option) == 0 && index + 1 < count)
            value = arguments[index + 1];
        else if (_wcsnicmp(arguments[index], option, length) == 0 && arguments[index][length] == L'=')
            value = arguments[index] + length + 1;
        if (value) {
            // Callers provide a 260-wchar buffer. Reject oversized paths rather
            // than truncating them into a different file or overflowing it.
            const auto size = std::wcslen(value);
            if (size < MAX_PATH)
                std::memcpy(destination, value, (size + 1) * sizeof(wchar_t));
            break;
        }
    }
    LocalFree(arguments);
}

void patch_launch_options()
{
    constexpr size_t rva = 0x878bef;
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    std::array<BYTE, 8> code{0xe9, 0, 0, 0, 0, 0x90, 0x90, 0x90};
    const uint32_t displacement = reinterpret_cast<uintptr_t>(&launch_option) - (base + rva + 5);
    std::memcpy(code.data() + 1, &displacement, sizeof(displacement));
    patch_game_code(rva, std::array<BYTE, 8>{0x8b, 0x44, 0x24, 0x04, 0x8b, 0x4c, 0x24, 0x08}, code);
}

void __cdecl save_menu_settings()
{
    using SaveSettings = void (__cdecl*)();
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto save_options = reinterpret_cast<SaveSettings>(base + 0x5550);
    const auto save_controls = reinterpret_cast<SaveSettings>(base + 0x4f80);
    bool called = false;
    try {
        SettingsStore settings;
        paused_settings = &settings;
        called = true;
        save_options();
        save_controls();
        paused_settings = nullptr;
        if (settings.dirty)
            settings.flush();
    } catch (...) {
        paused_settings = nullptr;
        if (!called) {
            save_options();
            save_controls();
        } else {
            OutputDebugStringA("TRA: could not commit the menu settings\n");
        }
    }
}

void patch_menu_settings()
{
    // Both menus write game, graphics and controller settings when they close.
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto batch = [base](size_t rva, const std::array<BYTE, 10>& expected) {
        std::array<BYTE, 10> code{0xe8, 0, 0, 0, 0, 0x90, 0x90, 0x90, 0x90, 0x90};
        const uint32_t offset = reinterpret_cast<uintptr_t>(&save_menu_settings) - (base + rva + 5);
        std::memcpy(code.data() + 1, &offset, sizeof(offset));
        patch_game_code(rva, expected, code);
    };
    batch(0x53e99, {0xe8, 0xb2, 0x16, 0xfb, 0xff, 0xe8, 0xdd, 0x10, 0xfb, 0xff});
    batch(0xe947a, {0xe8, 0xd1, 0xc0, 0xf1, 0xff, 0xe8, 0xfc, 0xba, 0xf1, 0xff});
}

void apply_screen_tweaks(const std::wstring& data)
{
    toml::table config;
    try {
        std::ifstream input(fs::path(data + L"tweaks.toml"), std::ios::binary);
        if (!input)
            return;
        config = toml::parse(input);
    } catch (const toml::parse_error&) {
        OutputDebugStringA("TRA: invalid tweaks.toml, using the default screens\n");
        return;
    }
    if (!config["screens"]["show_copyright"].value_or(true)) {
        // The legal notice is the only static slide in this build.
        patch_game_code(0x6004f, std::array<BYTE, 5>{0xe8, 0x9c, 0xef, 0xff, 0xff},
                            std::array<BYTE, 5>{0x90, 0x90, 0x90, 0x90, 0x90});
    }
    if (!config["screens"]["show_loading"].value_or(true)) {
        // Keep message pumping and loader synchronization. Jump over drawing
        // and presenting the loading screen to its normal render-state cleanup.
        patch_game_code(0x544ae, std::array<BYTE, 5>{0xa1, 0x64, 0x2c, 0x81, 0x00},
                            std::array<BYTE, 5>{0xe9, 0x32, 0x00, 0x00, 0x00});
    }
}

void apply_testing_tweaks(const std::wstring& data)
{
    toml::table config;
    try {
        std::ifstream input(fs::path(data + L"tweaks.toml"), std::ios::binary);
        if (!input)
            return;
        config = toml::parse(input);
    } catch (const toml::parse_error&) {
        OutputDebugStringA("TRA: invalid tweaks.toml, skipping testing tweaks\n");
        return;
    }
    if (!config["testing"]["auto_overwrite_saves"].value_or(false))
        return;
    // Typed-name save path (case 0x1b): the exists check calls 0x5bf1f0 and
    // shows "The savegame already exists!" when the slot is taken. Clean the
    // ten pushed format arguments and rejoin the proceed-to-save epilogue
    // (state 0x1c) so the game overwrites without asking.
    patch_game_code(0x1c1a5f, std::array<BYTE, 5>{0xe8, 0x1c, 0x22, 0xf2, 0xff},
                        std::array<BYTE, 5>{0x83, 0xc4, 0x28, 0xeb, 0x0f});
    // Slot save path (case 0xf): an occupied slot shows "Are you sure you
    // wish to overwrite this save file?" Clean the five pushed format
    // arguments and rejoin the direct-write sequence so the staged save is
    // written over the slot without asking.
    patch_game_code(0x1c1627, std::array<BYTE, 5>{0xe8, 0x54, 0x26, 0xf2, 0xff},
                        std::array<BYTE, 5>{0x83, 0xc4, 0x14, 0xeb, 0xb2});
    // Load path (case 0x29/0x3d): loading a different save shows "Loading
    // this saved game will cause the current autosave to be overwritten. Do
    // you wish to continue?" Clean the four pushed format arguments and
    // rejoin the Yes path (snapshot current progress over the autosave slot
    // and continue into the load) without asking.
    patch_game_code(0x1c1e9f, std::array<BYTE, 5>{0xe8, 0xdc, 0x1d, 0xf2, 0xff},
                        std::array<BYTE, 5>{0x83, 0xc4, 0x10, 0xeb, 0x91});
    OutputDebugStringA("TRA: testing auto-overwrite of saves is enabled\n");
}
}

#define TRA_API extern "C" __declspec(dllexport)

TRA_API LSTATUS WINAPI TraOpenA(HKEY root, LPCSTR path, DWORD, REGSAM, PHKEY key)
{
    return checked([&] { return open(root, from_ansi(path), key, false, nullptr); });
}

TRA_API LSTATUS WINAPI TraOpenW(HKEY root, LPCWSTR path, DWORD, REGSAM, PHKEY key)
{
    return checked([&] { return open(root, path ? path : L"", key, false, nullptr); });
}

TRA_API LSTATUS WINAPI TraOpenSimpleW(HKEY root, LPCWSTR path, PHKEY key)
{
    return TraOpenW(root, path, 0, 0, key);
}

TRA_API LSTATUS WINAPI TraCreateA(HKEY root, LPCSTR path, DWORD, LPSTR, DWORD, REGSAM,
                                 const SECURITY_ATTRIBUTES*, PHKEY key, LPDWORD disposition)
{
    return checked([&] { return open(root, from_ansi(path), key, true, disposition); });
}

TRA_API LSTATUS WINAPI TraCreateW(HKEY root, LPCWSTR path, DWORD, LPWSTR, DWORD, REGSAM,
                                 const SECURITY_ATTRIBUTES*, PHKEY key, LPDWORD disposition)
{
    return checked([&] { return open(root, path ? path : L"", key, true, disposition); });
}

TRA_API LSTATUS WINAPI TraClose(HKEY key)
{
    delete reinterpret_cast<SettingsKey*>(key);
    return ERROR_SUCCESS;
}

TRA_API LSTATUS WINAPI TraQueryA(HKEY key, LPCSTR name, LPDWORD, LPDWORD type, LPBYTE data, LPDWORD size)
{
    return checked([&] { return query(key, from_ansi(name), type, data, size, false); });
}

TRA_API LSTATUS WINAPI TraQueryW(HKEY key, LPCWSTR name, LPDWORD, LPDWORD type, LPBYTE data, LPDWORD size)
{
    return checked([&] { return query(key, name ? name : L"", type, data, size, true); });
}

TRA_API LSTATUS WINAPI TraSetA(HKEY key, LPCSTR name, DWORD, DWORD type, const BYTE* data, DWORD size)
{
    return checked([&] { return set(key, from_ansi(name), type, data, size, false); });
}

TRA_API LSTATUS WINAPI TraSetW(HKEY key, LPCWSTR name, DWORD, DWORD type, const BYTE* data, DWORD size)
{
    return checked([&] { return set(key, name ? name : L"", type, data, size, true); });
}

TRA_API LSTATUS WINAPI TraEnumA(HKEY key, DWORD index, LPSTR name, LPDWORD name_size, LPDWORD,
                               LPDWORD type, LPBYTE data, LPDWORD size)
{
    return checked([&]() -> LSTATUS {
        if (!name || !name_size)
            return ERROR_INVALID_PARAMETER;
        SettingsFile settings;
        auto& table = key_table(settings, key);
        if (index >= table.size())
            return ERROR_NO_MORE_ITEMS;
        auto item = table.begin();
        std::advance(item, index);
        auto spelling = narrow(wide(item->first.str(), CP_UTF8), CP_ACP);
        if (*name_size <= spelling.size())
            return ERROR_MORE_DATA;
        std::memcpy(name, spelling.c_str(), spelling.size() + 1);
        *name_size = static_cast<DWORD>(spelling.size());
        return copy_value(read_value(item->second, false), type, data, size);
    });
}

TRA_API const wchar_t* WINAPI TraDataPath()
{
    try {
        return user_path().c_str();
    } catch (...) {
        MessageBoxW(nullptr, L"Cannot use the user_data folder beside the game executable.",
                    L"Tomb Raider: Anniversary", MB_OK | MB_ICONERROR);
        ExitProcess(ERROR_PATH_NOT_FOUND);
    }
}

TRA_API void WINAPI TraInitialize()
{
    auto status = checked([] {
        if (!SetCurrentDirectoryW(executable_path().c_str()))
            return static_cast<LSTATUS>(GetLastError());
        const auto& data = user_path();
        const auto settings = data + L"dxvk.conf";
        if (!GetEnvironmentVariableW(L"DXVK_CONFIG_FILE", nullptr, 0) &&
            GetFileAttributesW(settings.c_str()) != INVALID_FILE_ATTRIBUTES)
            SetEnvironmentVariableW(L"DXVK_CONFIG_FILE", settings.c_str());
        if (!GetEnvironmentVariableW(L"DXVK_SHADER_CACHE_PATH", nullptr, 0)) {
            const auto cache = data + L"dxvk-cache";
            SetEnvironmentVariableW(L"DXVK_SHADER_CACHE_PATH", cache.c_str());
        }
        tra::setup::install();
        if (!tra::saves::install()) {
            MessageBoxW(nullptr, L"Cannot enable 100 save slots for this executable version.",
                        L"Tomb Raider: Anniversary", MB_OK | MB_ICONERROR);
            ExitProcess(ERROR_INVALID_DATA);
        }
        patch_launch_options();
        patch_menu_settings();
        apply_testing_tweaks(data);
        // The original profile parser dereferences a failed quote search on an
        // unquoted executable path. Its remaining block only changes the working
        // directory, which was established above from GetModuleFileNameW.
        patch_game_code(0x8790b0,
            std::array<BYTE, 8>{0x6a, 0x22, 0x56, 0xe8, 0xec, 0xf3, 0x9b, 0xff},
            std::array<BYTE, 8>{0xe9, 0x62, 0x00, 0x00, 0x00, 0x90, 0x90, 0x90});
        apply_screen_tweaks(data);
        return ERROR_SUCCESS;
    });
    if (status != ERROR_SUCCESS) {
        MessageBoxW(nullptr, L"Cannot open the game directory or create its user_data folder.",
                    L"Tomb Raider: Anniversary", MB_OK | MB_ICONERROR);
        ExitProcess(status);
    }
}
