#include "stdafx.h"
#include "version.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <functional>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <safetyhook.hpp>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/basic_file_sink.h>

static_assert(sizeof(void*) == 8, "Build for Windows x64.");

namespace
{

constexpr float narrowestOriginalAspect = 1.6f;
constexpr float widestOriginalAspect = 2.4f;
constexpr wchar_t gameExecutable[] = L"Afterimage-Win64-Shipping.exe";

struct Size
{
    int width = 0;
    int height = 0;

    bool operator==(const Size&) const = default;
    bool IsValid() const { return width > 0 && height > 0; }
    float Aspect() const { return static_cast<float>(width) / static_cast<float>(height); }
};

template <typename Value>
class Temporary
{
public:
    Temporary(Value& target, Value value) : target(target), original(std::exchange(target, value)) {}
    ~Temporary() { target = original; }
    Temporary(const Temporary&) = delete;

private:
    Value& target;
    Value original;
};

template <typename Value>
Value& Field(void* object, std::size_t offset)
{
    return *reinterpret_cast<Value*>(static_cast<std::uint8_t*>(object) + offset);
}

namespace Settings
{
    struct Limits
    {
        float lowest;
        float highest;
    };

    constexpr Limits fovLimits{ 0.5f, 2.0f };
    constexpr Limits dashJumpLimits{ 0.7f, 1.3f };
    constexpr int maxDimension = 16384;
    constexpr ULONGLONG reloadIntervalMilliseconds = 1000;

    std::filesystem::path file;
    std::atomic<float> fovMultiplier = 1.0f;
    std::atomic<float> maxHudRatio = 0.0f;
    std::atomic<bool> fillCutscenes = true;
    std::atomic<bool> stopAtRoomEdges = true;
    std::atomic<bool> quickStop = true;
    std::atomic<bool> quickActions = true;
    std::atomic<float> dashJump = 1.0f;
    bool skipIntro = true;
    Size customResolution;
    FILETIME loadedWriteTime{};

    float ReadAspect(const wchar_t* section, const wchar_t* key, const wchar_t* preset)
    {
        wchar_t text[32]{};
        GetPrivateProfileStringW(section, key, preset, text, static_cast<DWORD>(std::size(text)), file.c_str());
        wchar_t* rest = nullptr;
        const float width = std::wcstof(text, &rest);
        const float height = *rest == L':' ? std::wcstof(rest + 1, nullptr) : 1.0f;
        return width > 0.0f && height > 0.0f ? width / height : 0.0f;
    }

    bool ReadSwitch(const wchar_t* section, const wchar_t* key, bool preset)
    {
        wchar_t text[16]{};
        GetPrivateProfileStringW(section, key, preset ? L"true" : L"false", text, static_cast<DWORD>(std::size(text)), file.c_str());
        return _wcsicmp(text, L"true") == 0 || std::wcscmp(text, L"1") == 0;
    }

    float ReadMultiplier(const wchar_t* section, const wchar_t* key, const wchar_t* preset, Limits limits)
    {
        wchar_t text[32]{};
        GetPrivateProfileStringW(section, key, preset, text, static_cast<DWORD>(std::size(text)), file.c_str());
        const float multiplier = std::wcstof(text, nullptr);
        if (multiplier >= limits.lowest && multiplier <= limits.highest)
            return multiplier;
        SPDLOG_WARN("{} must be {}-{}; using 1.0.", std::filesystem::path(key).string(), limits.lowest, limits.highest);
        return 1.0f;
    }

    Size ReadResolution()
    {
        const Size size{ static_cast<int>(GetPrivateProfileIntW(L"Resolution", L"Width", 0, file.c_str())),
                         static_cast<int>(GetPrivateProfileIntW(L"Resolution", L"Height", 0, file.c_str())) };
        if (size.width > maxDimension || size.height > maxDimension)
            return {};
        return size;
    }

    FILETIME WriteTime()
    {
        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &attributes))
            return {};
        return attributes.ftLastWriteTime;
    }

    void Read()
    {
        fovMultiplier = ReadMultiplier(L"FOV", L"Multiplier", L"1.0", fovLimits);
        customResolution = ReadResolution();
        maxHudRatio = ReadAspect(L"HUD", L"MaxRatio", L"21:9");
        fillCutscenes = ReadSwitch(L"Cutscenes", L"Fill", true);
        stopAtRoomEdges = ReadSwitch(L"View", L"StopAtRoomEdges", true);
        quickStop = ReadSwitch(L"Controls", L"QuickStop", true);
        quickActions = ReadSwitch(L"Controls", L"QuickActions", true);
        dashJump = ReadMultiplier(L"Controls", L"DashJump", L"0.9", dashJumpLimits);
        skipIntro = ReadSwitch(L"Intro", L"Skip", true);
        SPDLOG_INFO("Resolution {}x{} (0 = in-game), FOV multiplier {:.2f}, HUD max ratio {:.3f}, fill cutscenes {}, stop at room edges {}, quick stop {}, quick actions {}, dash jump {:.2f}, skip intro {}.", customResolution.width,
                    customResolution.height, fovMultiplier.load(), maxHudRatio.load(), fillCutscenes.load(), stopAtRoomEdges.load(), quickStop.load(), quickActions.load(), dashJump.load(), skipIntro);
    }

    void Load(const std::filesystem::path& ini)
    {
        file = ini;
        loadedWriteTime = WriteTime();
        SPDLOG_INFO("{} {}.{}.{}", sFixName, VERSION_MAJOR, VERSION_MINOR, VERSION_PATCH);
        Read();
    }

    bool ReloadWhenChanged()
    {
        static ULONGLONG nextCheck = 0;
        if (GetTickCount64() < nextCheck)
            return false;
        nextCheck = GetTickCount64() + reloadIntervalMilliseconds;
        const FILETIME time = WriteTime();
        if (CompareFileTime(&time, &loadedWriteTime) == 0)
            return false;
        loadedWriteTime = time;
        Read();
        return true;
    }
}

namespace Game
{
    using Bytes = std::span<std::uint8_t>;

    Bytes image;
    std::vector<Bytes> code;
    std::vector<Bytes> data;

    struct Pattern
    {
        static constexpr int anyByte = -1;

        std::vector<int> bytes;

        Pattern(const char* text)
        {
            constexpr int hexadecimal = 16;
            std::istringstream words(text);
            for (std::string word; words >> word;)
                bytes.push_back(word == "?" ? anyByte : std::stoi(word, nullptr, hexadecimal));
        }

        Pattern(const void* value, std::size_t size)
        {
            const auto first = static_cast<const std::uint8_t*>(value);
            bytes.assign(first, first + size);
        }

        Pattern(std::initializer_list<Pattern> parts)
        {
            for (const Pattern& part : parts)
                bytes.insert(bytes.end(), part.bytes.begin(), part.bytes.end());
        }

        std::vector<std::uint8_t*> FindAll(Bytes area) const
        {
            const auto isSame = [](std::uint8_t actual, int wanted) { return wanted == anyByte || wanted == actual; };
            std::vector<std::uint8_t*> found;
            for (auto from = area.begin();; ++from)
            {
                from = std::search(from, area.end(), bytes.begin(), bytes.end(), isSame);
                if (from == area.end())
                    return found;
                found.push_back(&*from);
            }
        }

        std::vector<std::uint8_t*> FindAll(const std::vector<Bytes>& areas) const
        {
            std::vector<std::uint8_t*> found;
            for (const Bytes area : areas)
                std::ranges::copy(FindAll(area), std::back_inserter(found));
            return found;
        }

        bool IsIn(Bytes area) const { return !FindAll(area).empty(); }
    };

    template <typename Value>
    Pattern Exactly(Value value)
    {
        return Pattern(&value, sizeof(value));
    }

    void Load()
    {
        const auto base = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr));
        const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        image = { base, nt->OptionalHeader.SizeOfImage };
        for (const auto& section : std::span(IMAGE_FIRST_SECTION(nt), nt->FileHeader.NumberOfSections))
        {
            const bool isCode = (section.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
            (isCode ? code : data).push_back({ base + section.VirtualAddress, section.Misc.VirtualSize });
        }
    }

    bool IsUnpacked()
    {
        constexpr std::uint8_t paddingBetweenFunctions = 0xCC;
        constexpr std::ptrdiff_t minimumPaddingShare = 100;
        const Bytes text = code.front();
        return std::ranges::count(text, paddingBetweenFunctions) * minimumPaddingShare > std::ssize(text);
    }

    std::size_t Offset(const void* address)
    {
        return static_cast<const std::uint8_t*>(address) - image.data();
    }

    bool Contains(Bytes area, const void* address, std::size_t size)
    {
        const auto byte = static_cast<const std::uint8_t*>(address);
        const auto offset = reinterpret_cast<std::uintptr_t>(byte) - reinterpret_cast<std::uintptr_t>(area.data());
        return size <= area.size() && offset <= area.size() - size;
    }

    bool IsData(const void* address, std::size_t size)
    {
        return std::ranges::any_of(data, [&](Bytes section) { return Contains(section, address, size); });
    }

    bool IsCode(const void* address, std::size_t size)
    {
        return std::ranges::any_of(code, [&](Bytes section) { return Contains(section, address, size); });
    }

    std::uint8_t* RipRelativeTarget(std::uint8_t* displacement)
    {
        return displacement + sizeof(std::int32_t) + Field<std::int32_t>(displacement, 0);
    }

    Bytes FunctionAt(std::uint8_t* address)
    {
        DWORD64 base = 0;
        const auto entry = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(address), &base, nullptr);
        if (!entry)
            return {};
        const auto start = reinterpret_cast<std::uint8_t*>(base + entry->BeginAddress);
        return { start, static_cast<std::size_t>(entry->EndAddress - entry->BeginAddress) };
    }

    std::uint8_t* FunctionStart(std::uint8_t* address)
    {
        constexpr std::uint8_t chained = UNW_FLAG_CHAININFO << 3;
        constexpr std::size_t headerSize = 4;
        DWORD64 base = 0;
        auto entry = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(address), &base, nullptr);
        while (entry)
        {
            const auto unwind = reinterpret_cast<std::uint8_t*>(base + entry->UnwindData);
            if (!(unwind[0] & chained))
                return reinterpret_cast<std::uint8_t*>(base + entry->BeginAddress);
            const std::size_t evenCodeCount = (unwind[2] + 1) & ~1;
            entry = reinterpret_cast<RUNTIME_FUNCTION*>(unwind + headerSize + evenCodeCount * sizeof(std::uint16_t));
        }
        return nullptr;
    }

    std::vector<std::uint8_t**> VirtualTableEntries(std::uint8_t* function)
    {
        std::vector<std::uint8_t**> entries;
        for (std::uint8_t* const match : Exactly(function).FindAll(data))
            if (reinterpret_cast<std::uintptr_t>(match) % sizeof(function) == 0)
                entries.push_back(reinterpret_cast<std::uint8_t**>(match));
        return entries;
    }

    std::vector<std::uint8_t*> TextLoads(const Pattern& loadText, std::wstring_view text)
    {
        constexpr std::size_t displacementOffset = 3;
        const std::size_t textBytes = (text.size() + 1) * sizeof(wchar_t);
        std::vector<std::uint8_t*> loads;
        for (std::uint8_t* const load : loadText.FindAll(code))
        {
            const auto target = reinterpret_cast<const wchar_t*>(RipRelativeTarget(load + displacementOffset));
            if (Contains(image, target, textBytes) && std::wstring_view(target, text.size()) == text &&
                target[text.size()] == L'\0')
                loads.push_back(load);
        }
        return loads;
    }

    std::set<std::uint8_t*> CalledAfterLoading(const Pattern& loadText, std::wstring_view text)
    {
        constexpr std::size_t searchedLength = 0x40;
        const Pattern call("E8 ? ? ? ?");
        std::set<std::uint8_t*> functions;
        for (std::uint8_t* const load : TextLoads(loadText, text))
        {
            const auto calls = call.FindAll(Bytes{ load + loadText.bytes.size(), searchedLength });
            if (!calls.empty())
                functions.insert(RipRelativeTarget(calls.front() + 1));
        }
        return functions;
    }

    template <typename Found>
    Found Only(const char* name, const std::set<Found>& found)
    {
        if (found.size() != 1)
        {
            SPDLOG_ERROR("{}: {} candidates.", name, found.size());
            return {};
        }
        if constexpr (std::is_pointer_v<Found>)
            SPDLOG_INFO("{} at game+0x{:X}.", name, Offset(*found.begin()));
        else
            SPDLOG_INFO("{} at +0x{:X}.", name, *found.begin());
        return *found.begin();
    }

    template <typename Replacement>
    bool Hook(SafetyHookInline& hook, std::uint8_t* function, Replacement replacement)
    {
        if (function)
            hook = safetyhook::create_inline(function, replacement, SafetyHookInline::StartDisabled);
        return hook && hook.enable();
    }
}

namespace Reflection
{
    struct PropertyParams
    {
        const char* name;
        const void* replicationNotify;
        std::uint64_t propertyFlags;
        std::uint32_t type;
        std::uint32_t objectFlags;
        std::int32_t arrayDimension;
        std::uint32_t offset;
    };

    constexpr std::uint32_t nativeProperty = 0x45;
    constexpr std::uint64_t functionParameter = 0x80;
    constexpr std::size_t longestName = 64;
    constexpr std::ptrdiff_t sameClassDistance = 0x200;

    std::multimap<std::string_view, const PropertyParams*> properties;

    void Load()
    {
        for (const Game::Bytes area : Game::data)
            for (std::size_t at = 0; at + sizeof(PropertyParams) <= area.size(); at += sizeof(void*))
            {
                const auto& entry = *reinterpret_cast<const PropertyParams*>(&area[at]);
                if (entry.objectFlags != nativeProperty || (entry.propertyFlags & functionParameter) ||
                    !Game::Contains(Game::image, entry.name, longestName))
                    continue;
                properties.emplace(std::string_view(entry.name, strnlen(entry.name, longestName)), &entry);
            }
    }

    std::size_t Offset(std::string_view name, std::string_view sameClassField)
    {
        std::set<std::size_t> offsets;
        const auto [named, namedEnd] = properties.equal_range(name);
        const auto [siblings, siblingsEnd] = properties.equal_range(sameClassField);
        for (auto field = named; field != namedEnd; ++field)
            for (auto sibling = siblings; sibling != siblingsEnd; ++sibling)
                if (std::abs(reinterpret_cast<const std::uint8_t*>(field->second) -
                             reinterpret_cast<const std::uint8_t*>(sibling->second)) < sameClassDistance)
                    offsets.insert(field->second->offset);
        constexpr std::size_t lastElementOffset = 1;
        if (offsets.size() > 1)
            std::erase_if(offsets, [](std::size_t offset) { return offset <= lastElementOffset; });
        return Game::Only(std::string(name).c_str(), offsets);
    }
}

namespace Names
{
    constexpr std::size_t objectName = 0x18;

    std::uint8_t* pool = nullptr;

    bool Install()
    {
        constexpr std::size_t firstDisplacement = 3;
        constexpr std::size_t secondDisplacement = 12;
        const Game::Pattern loadPool("4C 8D 05 ? ? ? ? EB ? 48 8D 0D ? ? ? ? E8");
        std::set<std::uint8_t*> found;
        for (std::uint8_t* const match : loadPool.FindAll(Game::code))
            if (Game::RipRelativeTarget(match + firstDisplacement) == Game::RipRelativeTarget(match + secondDisplacement))
                found.insert(Game::RipRelativeTarget(match + firstDisplacement));
        pool = Game::Only("Name pool", found);
        return pool != nullptr;
    }

    std::string_view Of(void* object)
    {
        constexpr std::size_t blocks = 0x10;
        constexpr std::uint32_t blockShift = 16;
        constexpr std::uint32_t entryMask = 0xFFFF;
        constexpr std::uint16_t wideText = 1;
        constexpr std::uint16_t lengthShift = 6;
        const auto id = Field<std::uint32_t>(object, objectName);
        const auto block = Field<std::uint8_t*>(pool, blocks + (id >> blockShift) * sizeof(void*));
        const auto entry = block + (id & entryMask) * sizeof(std::uint16_t);
        const auto header = Field<std::uint16_t>(entry, 0);
        if (header & wideText)
            return {};
        return { reinterpret_cast<const char*>(entry + sizeof(header)), static_cast<std::size_t>(header >> lengthShift) };
    }
}

namespace Resolution
{
    enum WindowMode : int
    {
        windowedFullscreen = 1,
        windowed = 2,
    };

    constexpr ULONGLONG checkIntervalMilliseconds = 2000;
    constexpr int maxFailedAttempts = 10;

    SafetyHookInline requestHook;
    Size screen;

    Size Desktop()
    {
        return { GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    }

    Size Wanted()
    {
        const Size desktop = Desktop();
        Size wanted = Settings::customResolution;
        if (desktop.IsValid() && (wanted.width > desktop.width || wanted.height > desktop.height))
        {
            const float scale = (std::min)(static_cast<float>(desktop.width) / wanted.width,
                                           static_cast<float>(desktop.height) / wanted.height);
            wanted = { static_cast<int>(wanted.width * scale), static_cast<int>(wanted.height * scale) };
        }
        return wanted;
    }

    WindowMode ModeFor(Size size)
    {
        return size == Desktop() ? windowedFullscreen : windowed;
    }

    void Request(Size size)
    {
        SPDLOG_INFO("Resolution {}x{} -> {}x{}.", screen.width, screen.height, size.width, size.height);
        requestHook.call<void>(size.width, size.height, static_cast<int>(ModeFor(size)));
    }

    void Keep(Size viewport, bool settingsChanged)
    {
        static ULONGLONG nextCheck = 0;
        static int failedAttempts = 0;
        screen = viewport;
        if (settingsChanged)
        {
            nextCheck = 0;
            failedAttempts = 0;
        }
        if (!requestHook || !Settings::customResolution.IsValid() || GetTickCount64() < nextCheck)
            return;
        nextCheck = GetTickCount64() + checkIntervalMilliseconds;
        const Size wanted = Wanted();
        if (screen == wanted)
            failedAttempts = 0;
        else if (failedAttempts++ < maxFailedAttempts)
            Request(wanted);
    }

    void OnRequestChange(int width, int height, int mode)
    {
        if (Settings::customResolution.IsValid())
        {
            const Size wanted = Wanted();
            SPDLOG_INFO("Game asked for {}x{} mode {}; using {}x{}.", width, height, mode, wanted.width, wanted.height);
            width = wanted.width;
            height = wanted.height;
            mode = ModeFor(wanted);
        }
        requestHook.call<void>(width, height, mode);
    }

    std::uint8_t* FindRequestFunction()
    {
        const Game::Pattern shortModeSwitch("45 85 C0 74 ? 41 83 E8 01 74");
        const Game::Pattern longModeSwitch("45 85 C0 0F 84 ? ? ? ? 41 83 E8 01 74");
        std::set<std::uint8_t*> functions;
        for (std::uint8_t* const load : Game::TextLoads("48 8D 15 ? ? ? ?", L"%dx%d%s"))
        {
            const Game::Bytes function = Game::FunctionAt(load);
            if (!function.empty() && (shortModeSwitch.IsIn(function) || longModeSwitch.IsIn(function)))
                functions.insert(function.data());
        }
        return Game::Only("RequestResolutionChange", functions);
    }

    bool Install()
    {
        return Game::Hook(requestHook, FindRequestFunction(), OnRequestChange);
    }
}

namespace Intro
{
    struct Text
    {
        const wchar_t* characters;
        int length;
        int capacity;
    };

    struct TextList
    {
        Text* items;
        int count;
        int capacity;
    };

    constexpr std::wstring_view listName = L"StartupMovies";

    SafetyHookInline hook;
    SafetyHookMid drawHook;

    int OnReadList(void* config, const wchar_t* section, const wchar_t* key, TextList* list, const void* file)
    {
        const int count = hook.call<int>(config, section, key, list, file);
        if (!key || key != listName)
            return count;
        const std::span movies(list->items, list->count);
        if (movies.size() < 2)
            return count;
        for (const Text& movie : movies.first(movies.size() - 1))
            if (movie.characters)
                SPDLOG_INFO("Skipped startup movie {}.", std::filesystem::path(movie.characters).string());
        std::swap(movies.front(), movies.back());
        list->count = 1;
        return list->count;
    }

    HWND GameWindow()
    {
        for (HWND window = nullptr; (window = FindWindowExW(nullptr, window, L"UnrealWindow", nullptr)) != nullptr;)
        {
            DWORD process = 0;
            GetWindowThreadProcessId(window, &process);
            if (process == GetCurrentProcessId() && IsWindowVisible(window))
                return window;
        }
        return nullptr;
    }

    Size WindowSize()
    {
        static HWND window = nullptr;
        if (!IsWindow(window))
            window = GameWindow();
        RECT client{};
        if (!window || !GetClientRect(window, &client))
            return {};
        return { client.right, client.bottom };
    }

    void KeepVideoShape(SafetyHookContext& context)
    {
        const Size video{ static_cast<int>(context.rbp), static_cast<int>(context.r14) };
        const Size screen = WindowSize();
        static bool isLogged = false;
        if (!std::exchange(isLogged, true))
            SPDLOG_INFO("Startup video {}x{} on {}x{}.", video.width, video.height, screen.width, screen.height);
        if (!video.IsValid() || !screen.IsValid())
            return;
        const float share = video.Aspect() / screen.Aspect();
        const float side = (1.0f - share) / 2.0f;
        context.xmm7.f32[0] = side;
        context.xmm10.f32[0] = 0.0f;
        context.xmm6.f32[0] = 1.0f - side;
        context.xmm9.f32[0] = 1.0f;
    }

    bool InstallVideoShape()
    {
        constexpr std::size_t edgesReady = 18;
        const Game::Pattern setEdges("0F 28 FE 0F 57 3D ? ? ? ? F3 0F 58 35 ? ? ? ? 65 48 8B 04 25 58 00 00 00");
        std::set<std::uint8_t*> found;
        for (std::uint8_t* const match : setEdges.FindAll(Game::code))
            found.insert(match + edgesReady);
        if (std::uint8_t* const site = Game::Only("Startup video", found))
            drawHook = safetyhook::create_mid(site, KeepVideoShape);
        return static_cast<bool>(drawHook);
    }

    bool Install()
    {
        if (!Settings::skipIntro)
            return true;
        const auto readList = Game::Only("Config list reader", Game::CalledAfterLoading("4C 8D 05 ? ? ? ?", listName));
        return Game::Hook(hook, readList, OnReadList);
    }
}

namespace Interface
{
    struct Point
    {
        float x;
        float y;

        bool operator==(const Point&) const = default;
    };

    struct CanvasLayout
    {
        Point position;
        Point size;
        Point anchorMinimum;
        Point anchorMaximum;
        Point alignment;

        bool operator==(const CanvasLayout&) const = default;
    };

    struct Fields
    {
        std::size_t slotParent;
        std::size_t slotContent;
        std::size_t slotLayout;
    };

    constexpr float designWidth = 1920.0f;
    constexpr float designHeight = 1080.0f;
    constexpr Point videoFrame{ 2592.0f, 1080.0f };
    constexpr float menuBackgroundWidth = 2600.0f;
    constexpr CanvasLayout healthBar{ .size = { 1920.0f, 150.0f } };

    Fields fields{};
    SafetyHookInline syncHook;
    SafetyHookInline releaseHook;
    std::set<void*> menuBackgrounds;
    std::set<void*> videoFrames;
    std::set<void*> hudSlots;
    std::set<void*> hudCanvases;
    float screenAspect = 0.0f;

    float HudMargin()
    {
        const float hudAspect = Settings::maxHudRatio;
        return hudAspect > 0.0f ? (std::max)(0.0f, (screenAspect - hudAspect) * designHeight / 2.0f) : 0.0f;
    }

    bool IsMenuBackground(const CanvasLayout& layout)
    {
        constexpr Point topCenter{ 0.5f, 0.0f };
        constexpr Point bottomCenter{ 0.5f, 1.0f };
        return layout.anchorMinimum == topCenter && layout.anchorMaximum == bottomCenter && layout.size.x == menuBackgroundWidth;
    }

    bool IsCutsceneBar(const CanvasLayout& layout)
    {
        constexpr CanvasLayout closedTopBar{ .anchorMaximum = { 1.0f, 0.0f } };
        constexpr CanvasLayout closedBottomBar{ .anchorMinimum = { 0.0f, 1.0f }, .anchorMaximum = { 1.0f, 1.0f } };
        return layout == closedTopBar || layout == closedBottomBar;
    }

    void SyncWith(void* slot, const CanvasLayout& layout)
    {
        const Temporary used(Field<CanvasLayout>(slot, fields.slotLayout), layout);
        syncHook.call<void>(slot);
    }

    void SyncMenuBackground(void* slot)
    {
        CanvasLayout layout = Field<CanvasLayout>(slot, fields.slotLayout);
        layout.size.x = (std::max)(layout.size.x, screenAspect * designHeight);
        SyncWith(slot, layout);
    }

    float VideoScale()
    {
        return Settings::fillCutscenes && screenAspect > 0.0f ? (std::max)(1.0f, designWidth / screenAspect / designHeight) : 1.0f;
    }

    void SyncVideoFrame(void* slot)
    {
        CanvasLayout layout = Field<CanvasLayout>(slot, fields.slotLayout);
        layout.size.x *= VideoScale();
        layout.size.y *= VideoScale();
        SyncWith(slot, layout);
    }

    void SyncHudSlot(void* slot)
    {
        CanvasLayout layout = Field<CanvasLayout>(slot, fields.slotLayout);
        if (layout.anchorMinimum.x == layout.anchorMaximum.x)
            layout.position.x += HudMargin() * (1.0f - 2.0f * layout.anchorMinimum.x);
        SyncWith(slot, layout);
    }

    void OnSync(void* slot)
    {
        void* const canvas = Field<void*>(slot, fields.slotParent);
        CanvasLayout& layout = Field<CanvasLayout>(slot, fields.slotLayout);
        if (Settings::fillCutscenes && IsCutsceneBar(layout))
        {
            layout.anchorMinimum.x = layout.anchorMaximum.x;
            SPDLOG_INFO("Cutscene bar hidden.");
        }
        if (layout == healthBar)
            hudCanvases.insert(canvas);
        if (IsMenuBackground(layout))
        {
            menuBackgrounds.insert(slot);
            return SyncMenuBackground(slot);
        }
        if (layout.size == videoFrame)
        {
            videoFrames.insert(slot);
            return SyncVideoFrame(slot);
        }
        if (hudCanvases.contains(canvas))
        {
            hudSlots.insert(slot);
            return SyncHudSlot(slot);
        }
        syncHook.call<void>(slot);
    }

    void OnRelease(void* slot, bool releaseChildren)
    {
        menuBackgrounds.erase(slot);
        videoFrames.erase(slot);
        if (hudSlots.erase(slot) && Field<CanvasLayout>(slot, fields.slotLayout) == healthBar)
            hudCanvases.erase(Field<void*>(slot, fields.slotParent));
        releaseHook.call<void>(slot, releaseChildren);
    }

    void Update(Size screen)
    {
        static float usedMargin = 0.0f;
        static float usedScale = 1.0f;
        const bool isSameScreen = std::exchange(screenAspect, screen.Aspect()) == screen.Aspect();
        if (!syncHook || (isSameScreen && usedMargin == HudMargin() && usedScale == VideoScale()))
            return;
        usedMargin = HudMargin();
        usedScale = VideoScale();
        for (void* const slot : videoFrames)
            SyncVideoFrame(slot);
        for (void* const slot : menuBackgrounds)
            SyncMenuBackground(slot);
        for (void* const slot : hudSlots)
            SyncHudSlot(slot);
        SPDLOG_INFO("Screen aspect {:.3f}, HUD margin {:.0f}, video scale {:.3f}, {} HUD parts, {} menu backgrounds.", screenAspect, usedMargin, usedScale,
                    hudSlots.size(), menuBackgrounds.size());
    }

    struct SlotFunctions
    {
        std::uint8_t* release = nullptr;
        std::uint8_t* sync = nullptr;

        auto operator<=>(const SlotFunctions&) const = default;
    };

    bool LoadsWholeLayout(std::uint8_t* function)
    {
        constexpr std::size_t searchedLength = 0x200;
        if (!Game::IsCode(function, searchedLength))
            return false;
        const Game::Bytes body{ function, searchedLength };
        const auto loads = [&](const char* load, std::size_t member) {
            return Game::Pattern{ load, Game::Exactly(static_cast<std::uint8_t>(fields.slotLayout + member)) }.IsIn(body);
        };
        return loads("0F 10 ?", offsetof(CanvasLayout, position)) && loads("0F 10 ?", offsetof(CanvasLayout, anchorMinimum)) &&
               loads("F3 0F 10 ?", offsetof(CanvasLayout, alignment)) &&
               loads("F3 0F 10 ?", offsetof(CanvasLayout, alignment) + offsetof(Point, y));
    }

    SlotFunctions FindSlotFunctions()
    {
        const Game::Pattern releaseContent{ "48 8B 4B", Game::Exactly(static_cast<std::uint8_t>(fields.slotContent)),
                                            "40 0F B6 D6 48 8B 01 FF 90" };
        std::set<SlotFunctions> found;
        for (std::uint8_t* const match : releaseContent.FindAll(Game::code))
        {
            const std::ptrdiff_t releaseIndex = Field<std::uint32_t>(match, releaseContent.bytes.size()) / sizeof(void*);
            std::uint8_t* const release = Game::FunctionStart(match);
            for (std::uint8_t** const entry : release ? Game::VirtualTableEntries(release) : std::vector<std::uint8_t**>{})
                if (Game::IsCode(entry[-releaseIndex], 1) && LoadsWholeLayout(entry[1]))
                    found.insert({ release, entry[1] });
        }
        if (found.size() != 1)
        {
            SPDLOG_ERROR("Canvas slot functions: {} candidates.", found.size());
            return {};
        }
        SPDLOG_INFO("Canvas slot release at game+0x{:X}, sync at game+0x{:X}.", Game::Offset(found.begin()->release),
                    Game::Offset(found.begin()->sync));
        return *found.begin();
    }

    bool Install()
    {
        using Reflection::Offset;
        fields = { .slotParent = Offset("Parent", "Content"),
                   .slotContent = Offset("Content", "Parent"),
                   .slotLayout = Offset("LayoutData", "ZOrder") };
        if (!fields.slotParent || !fields.slotContent || !fields.slotLayout)
            return false;
        const SlotFunctions slot = FindSlotFunctions();
        return Game::Hook(releaseHook, slot.release, OnRelease) && Game::Hook(syncHook, slot.sync, OnSync);
    }
}

namespace Room
{
    constexpr float originalHalfHeight = 0.5625f;
    constexpr ULONGLONG activeMilliseconds = 150;
    constexpr float easingMilliseconds = 250.0f;

    struct Point
    {
        float x;
        float z;
    };

    struct Range
    {
        float left;
        float right;
    };

    struct Fields
    {
        std::size_t minimum;
        std::size_t maximum;
    };

    struct SceneryEnd
    {
        float x;
        float lowest;
        float highest;
    };

    constexpr std::string_view bossArenas = "LD_Lv99_";
    constexpr SceneryEnd leftEnds[] = {
        { -173813.0f, -40061.0f, -33583.0f },
        { -81850.0f, -141383.0f, -140570.0f },
        { -81310.0f, -132713.0f, -131621.0f },
        { -81027.0f, -85016.0f, -82710.0f },
        { -68773.0f, -140783.0f, -137397.0f },
        { -68414.0f, -132337.0f, -131768.0f },
        { -58863.0f, -88438.0f, -87938.0f },
        { -57362.0f, -61712.0f, -59703.0f },
        { -47596.0f, -71907.0f, -69284.0f },
        { -18032.0f, -72532.0f, -71467.0f },
        { -9670.0f, -112158.0f, -111213.0f },
        { -8925.0f, -115251.0f, -113499.0f },
        { -5867.0f, -64945.0f, -63247.0f },
        { 3754.0f, 62091.0f, 62591.0f },
        { 4322.0f, -112447.0f, -111947.0f },
        { 5703.0f, -105236.0f, -103488.0f },
        { 49602.0f, -112680.0f, -111279.0f },
        { 63762.0f, -138966.0f, -131589.0f },
        { 63762.0f, -130581.0f, -127980.0f },
        { 72104.0f, -126248.0f, -122475.0f },
        { 74258.0f, -113354.0f, -110948.0f },
        { 82752.0f, -96148.0f, -95046.0f },
        { 88200.0f, -103702.0f, -100297.0f },
        { 90442.0f, -100699.0f, -100199.0f },
        { 90805.0f, -104813.0f, -104313.0f },
        { 96838.0f, -36634.0f, -36134.0f },
        { 127710.0f, -114581.0f, -113560.0f },
        { 134847.0f, -46142.0f, -38352.0f },
        { 149502.0f, -4975.0f, -2817.0f },
        { 157990.0f, -103622.0f, -103122.0f },
    };
    constexpr SceneryEnd rightEnds[] = {
        { -157669.0f, -36822.0f, -35340.0f },
        { -146547.0f, -41925.0f, -37020.0f },
        { -126459.0f, -56626.0f, -54628.0f },
        { -77079.0f, -141383.0f, -140290.0f },
        { -76539.0f, -132713.0f, -131620.0f },
        { -63489.0f, -140783.0f, -137397.0f },
        { -63321.0f, -132337.0f, -131837.0f },
        { -38292.0f, -54237.0f, -52737.0f },
        { -30677.0f, -81304.0f, -80236.0f },
        { -24967.0f, -71906.0f, -70153.0f },
        { 6394.0f, -65997.0f, -64414.0f },
        { 9158.0f, -119498.0f, -117940.0f },
        { 14564.0f, -60204.0f, -58604.0f },
        { 18363.0f, -105253.0f, -104113.0f },
        { 60554.0f, -93966.0f, -89969.0f },
        { 76025.0f, -82982.0f, -80874.0f },
        { 83713.0f, -123488.0f, -121585.0f },
        { 84004.0f, -119292.0f, -118519.0f },
        { 84965.0f, -136215.0f, -133652.0f },
        { 87944.0f, -125079.0f, -121774.0f },
        { 88729.0f, -129514.0f, -121970.0f },
        { 96382.0f, -130591.0f, -127990.0f },
        { 112472.0f, -105541.0f, -103500.0f },
        { 118619.0f, -57891.0f, -56163.0f },
        { 122695.0f, -28431.0f, -27931.0f },
        { 128620.0f, -100812.0f, -100312.0f },
        { 129117.0f, -100812.0f, -100312.0f },
        { 129498.0f, -39552.0f, -31690.0f },
        { 132062.0f, -23520.0f, -21970.0f },
        { 142678.0f, -77499.0f, -76793.0f },
        { 142678.0f, -75042.0f, -74498.0f },
        { 142678.0f, -54262.0f, -49294.0f },
        { 142678.0f, -47357.0f, -46294.0f },
        { 144708.0f, -72692.0f, -71094.0f },
        { 152259.0f, -20513.0f, -17078.0f },
        { 154402.0f, -3864.0f, -2817.0f },
        { 199453.0f, -108442.0f, -107942.0f },
        { 201503.0f, -110383.0f, -109282.0f },
        { 251901.0f, -111336.0f, -110272.0f },
        { 254163.0f, -111998.0f, -110898.0f },
    };

    Fields fields{};
    SafetyHookMid limitHook;
    std::atomic<Range> cameraLimits{};
    std::atomic<ULONGLONG> limitedAt = 0;

    bool IsBossArena(void* volume)
    {
        constexpr std::size_t objectOuter = 0x20;
        void* const level = Field<void*>(volume, objectOuter);
        void* const world = level ? Field<void*>(level, objectOuter) : nullptr;
        return world && Names::Of(world).starts_with(bossArenas);
    }

    void OnLimitCamera(SafetyHookContext& context)
    {
        void* const volume = reinterpret_cast<void*>(context.rax);
        if (!IsBossArena(volume))
            return;
        const float origin = context.xmm0.f32[0];
        cameraLimits = Range{ origin + Field<float>(volume, fields.minimum), origin + Field<float>(volume, fields.maximum) };
        limitedAt = GetTickCount64();
    }

    struct Edge
    {
        float x = 0.0f;
        float strength = 0.0f;

        void Update(std::optional<float> wanted, float step, bool isNewPlace)
        {
            if (wanted)
                x = std::lerp(x, *wanted, strength > 0.0f && !isNewPlace ? step : 1.0f);
            const float target = wanted ? 1.0f : 0.0f;
            strength = isNewPlace ? target : std::clamp(strength + (wanted ? step : -step), 0.0f, 1.0f);
        }

        void Follow(float position, float step)
        {
            x = position;
            strength = (std::min)(1.0f, strength + step);
        }
    };

    std::optional<float> NearestEnd(std::span<const SceneryEnd> ends, float direction, Point camera, float reach, float farthest)
    {
        constexpr float cameraOvershoot = 600.0f;
        std::optional<float> nearest;
        for (const SceneryEnd& end : ends)
        {
            const float distance = (end.x - camera.x) * direction;
            if (distance < reach - cameraOvershoot || distance > farthest || camera.z < end.lowest || camera.z > end.highest)
                continue;
            const float visible = (std::max)(distance, reach);
            if (!nearest || visible < *nearest)
                nearest = visible;
        }
        if (nearest)
            nearest = camera.x + *nearest * direction;
        return nearest;
    }

    Edge leftEdge;
    Edge rightEdge;

    void Update(Point camera, float reach, float halfWidth, bool isLoading)
    {
        constexpr float jumpDistance = 1500.0f;
        constexpr float lookAhead = 1.5f;
        static Point last{};
        static ULONGLONG lastAt = 0;
        const ULONGLONG now = GetTickCount64();
        const float step = (std::min)(1.0f, static_cast<float>(now - lastAt) / easingMilliseconds);
        const bool isNewPlace = lastAt == 0 || std::abs(camera.x - last.x) > jumpDistance || std::abs(camera.z - last.z) > jumpDistance;
        last = camera;
        lastAt = now;
        if (isLoading)
        {
            leftEdge.Follow(camera.x - reach, step);
            rightEdge.Follow(camera.x + reach, step);
            return;
        }
        std::optional<float> left;
        std::optional<float> right;
        if (Settings::stopAtRoomEdges && now - limitedAt < activeMilliseconds)
        {
            const Range limits = cameraLimits;
            left = limits.left - reach;
            right = limits.right + reach;
        }
        else if (Settings::stopAtRoomEdges)
        {
            left = NearestEnd(leftEnds, -1.0f, camera, reach, halfWidth * lookAhead);
            right = NearestEnd(rightEnds, 1.0f, camera, reach, halfWidth * lookAhead);
        }
        leftEdge.Update(left, step, isNewPlace);
        rightEdge.Update(right, step, isNewPlace);
    }

    float OriginalReach(float distance)
    {
        return distance * originalHalfHeight * widestOriginalAspect;
    }

    struct Window
    {
        LONG left;
        LONG right;
    };

    Window VisiblePart(float cameraX, float distance, float halfWidth, Size screen)
    {
        const Window whole{ 0, screen.width };
        if ((leftEdge.strength <= 0.0f && rightEdge.strength <= 0.0f) || distance < 1.0f || screen.Aspect() <= widestOriginalAspect)
            return whole;
        const auto pixel = [&](float x, float edge, float strength) {
            const float position = (x - cameraX) / halfWidth;
            const float inside = edge < 0.0f ? (std::max)(position, edge) : (std::min)(position, edge);
            return static_cast<LONG>(std::lround((std::lerp(edge, inside, strength) + 1.0f) / 2.0f * screen.width));
        };
        const Window part{ pixel(leftEdge.x, -1.0f, leftEdge.strength),
                           pixel(rightEdge.x, 1.0f, rightEdge.strength) };
        return part.right - part.left < screen.height ? whole : part;
    }

    struct Lens
    {
        float scale;
        float shift;
    };

    Lens Narrowed(Lens lens, Window part, Size screen)
    {
        const float widening = static_cast<float>(screen.width) / static_cast<float>(part.right - part.left);
        const float center = static_cast<float>(part.left + part.right) / static_cast<float>(screen.width) - 1.0f;
        return { lens.scale * widening, (lens.shift - center) * widening };
    }

    bool Install()
    {
        using Reflection::Offset;
        fields = { Offset("MinRelativeXlimit", "MaxRelativeXlimit"), Offset("MaxRelativeXlimit", "MinRelativeXlimit") };
        if (!fields.minimum || !fields.maximum)
            return false;
        const Game::Pattern addMinimum{ "F3 0F 58 88", Game::Exactly(static_cast<std::uint32_t>(fields.minimum)), "0F 2F D1 72" };
        std::set<std::uint8_t*> found;
        for (std::uint8_t* const match : addMinimum.FindAll(Game::code))
            found.insert(match);
        std::uint8_t* const site = Game::Only("Room limit", found);
        if (site)
            limitHook = safetyhook::create_mid(site, OnLimitCamera);
        return static_cast<bool>(limitHook);
    }
}

namespace Movement
{
    constexpr std::uint8_t walking = 1;
    constexpr float quickBraking = 20000.0f;
    constexpr std::string_view playerClass = "PlayerCharacter";

    struct Fields
    {
        std::size_t character;
        std::size_t mode;
    };

    Fields fields{};
    SafetyHookInline brakingHook;
    void* player = nullptr;
    void* playerMovement = nullptr;
    ULONGLONG playerSeenAt = 0;
    ULONGLONG onGroundAt = 0;

    bool IsPlayer(void* character)
    {
        constexpr std::size_t objectClass = 0x10;
        constexpr std::size_t parentClass = 0x40;
        void* type = character ? Field<void*>(character, objectClass) : nullptr;
        while (type && Names::Of(type) != playerClass)
            type = Field<void*>(type, parentClass);
        return type != nullptr;
    }

    bool IsOnGround(void* movement)
    {
        return Field<std::uint8_t>(movement, fields.mode) == walking;
    }

    float Braking(void* movement)
    {
        const float original = brakingHook.call<float>(movement);
        void* const character = Field<void*>(movement, fields.character);
        if (!IsPlayer(character))
            return original;
        player = character;
        playerMovement = movement;
        playerSeenAt = GetTickCount64();
        if (IsOnGround(movement))
            onGroundAt = playerSeenAt;
        return Settings::quickStop && IsOnGround(movement) ? (std::max)(original, quickBraking) : original;
    }

    bool Install()
    {
        using Reflection::Offset;
        const std::size_t onGround = Offset("BrakingDecelerationWalking", "BrakingDecelerationFalling");
        const std::size_t inAir = Offset("BrakingDecelerationFalling", "BrakingDecelerationWalking");
        fields = { Offset("CharacterOwner", "GravityScale"), Offset("MovementMode", "JumpZVelocity") };
        if (!onGround || !inAir || !fields.character || !fields.mode)
            return false;
        constexpr std::size_t searchedLength = 0x40;
        const auto offset = [](std::size_t value) { return Game::Exactly(static_cast<std::uint32_t>(value)); };
        const Game::Pattern returnBraking{ "F3 0F 10 81", offset(onGround), "C3 F3 0F 10 81", offset(inAir), "C3" };
        const Game::Pattern readMode{ "0F B6 81", offset(fields.mode) };
        std::set<std::uint8_t*> found;
        for (std::uint8_t* const match : returnBraking.FindAll(Game::code))
            for (std::uint8_t* const start : readMode.FindAll(Game::Bytes{ match - searchedLength, searchedLength }))
                if (!Game::VirtualTableEntries(start).empty())
                    found.insert(start);
        return Game::Hook(brakingHook, Game::Only("Braking", found), Braking);
    }
}

struct Array
{
    std::uint8_t* items;
    int count;
    int capacity;
};

namespace DashJump
{
    struct Fields
    {
        std::size_t jumpCount;
        std::size_t jumpHold;
        std::size_t jumpHeld;
        std::size_t jumpSpeed;
        std::size_t gravityScale;
        std::size_t animation;
        std::size_t effects;
        std::size_t component;
        std::size_t playedTime;
        std::size_t particles;
        std::size_t restart;
    };

    Fields fields{};
    constexpr float flyingPerRunSpeed = 1.54f;
    constexpr float originalSeconds = 0.88f;

    float Quickness()
    {
        constexpr float runSpeed = 630.0f;
        constexpr float originalDistance = 581.0f;
        return originalSeconds * runSpeed * flyingPerRunSpeed / (originalDistance * Settings::dashJump);
    }

    class Scaled
    {
    public:
        void Apply(void* object, std::size_t offset, float factor)
        {
            Restore();
            value = &Field<float>(object, offset);
            original = *value;
            changed = original * factor;
            *value = changed;
        }

        void Repeat(float factor)
        {
            if (!value)
                return;
            changed *= factor;
            *value = changed;
        }

        float Original() const { return original; }

        void Restore()
        {
            if (value && *value == changed)
                *value = original;
            Forget();
        }

        void Forget() { value = nullptr; }

    private:
        float* value = nullptr;
        float original = 0.0f;
        float changed = 0.0f;
    };

    SafetyHookInline speedHook;
    SafetyHookInline gravityHook;
    ULONGLONG startedAt = 0;
    void* jumper = nullptr;
    float groundGravityScale = 1.0f;
    Scaled jumpSpeed;
    Scaled jumpHold;

    void Stop()
    {
        startedAt = 0;
        jumpSpeed.Restore();
        jumpHold.Restore();
    }

    void Start()
    {
        Stop();
        startedAt = GetTickCount64();
        jumper = Movement::playerMovement;
        jumpSpeed.Apply(Movement::playerMovement, fields.jumpSpeed, Quickness());
        jumpHold.Apply(Movement::player, fields.jumpHold, 1.0f / Quickness());
    }

    void ReturnToGround()
    {
        Field<std::uint8_t>(Movement::playerMovement, Movement::fields.mode) = Movement::walking;
        Field<int>(Movement::player, fields.jumpCount) = 0;
    }

    void ContinueJump(ULONGLONG heldMilliseconds)
    {
        constexpr float millisecondsPerSecond = 1000.0f;
        constexpr float originalHeight = 227.0f;
        constexpr float speedShare = 0.6f;
        const float heldSeconds = static_cast<float>(heldMilliseconds) / millisecondsPerSecond;
        const float climbed = heldSeconds * jumpSpeed.Original();
        ReturnToGround();
        jumpSpeed.Repeat(1.0f - speedShare * climbed / originalHeight);
        Field<float>(Movement::player, fields.jumpHeld) = heldSeconds / Quickness();
    }

    bool IsOver()
    {
        constexpr ULONGLONG takeoffMilliseconds = 100;
        constexpr std::uint8_t falling = 3;
        const bool isFalling = Field<std::uint8_t>(Movement::playerMovement, Movement::fields.mode) == falling;
        return Field<int>(Movement::player, fields.jumpCount) > 1 ||
               (!isFalling && GetTickCount64() - startedAt > takeoffMilliseconds);
    }

    void KeepTrail()
    {
        constexpr std::size_t effectSize = 0x60;
        constexpr int longestEffectList = 16;
        constexpr ULONGLONG restartMilliseconds = 120;
        static ULONGLONG nextRestart = 0;
        void* const animation = Field<void*>(Movement::player, fields.animation);
        if (!animation)
            return;
        const ULONGLONG now = GetTickCount64();
        const Array effects = Field<Array>(animation, fields.effects);
        for (int index = 0; index < (std::min)(effects.count, longestEffectList); ++index)
        {
            std::uint8_t* const effect = effects.items + index * effectSize;
            void* const component = Field<void*>(effect, fields.component);
            void* const particles = component ? Field<void*>(component, fields.particles) : nullptr;
            if (!particles || Names::Of(particles).find("Dash") == std::string_view::npos)
                continue;
            Field<float>(effect, fields.playedTime) = 0.0f;
            if (now < nextRestart)
                continue;
            nextRestart = now + restartMilliseconds;
            using Restart = void (*)(void* component, bool fromBeginning);
            Field<Restart>(Field<void*>(component, 0), fields.restart)(component, true);
        }
    }

    void Update()
    {
        if (startedAt == 0)
        {
            const float scale = Field<float>(Movement::playerMovement, fields.gravityScale);
            if (Movement::IsOnGround(Movement::playerMovement) && scale > 0.0f)
                groundGravityScale = scale;
            return;
        }
        if (jumper != Movement::playerMovement)
        {
            jumpSpeed.Forget();
            jumpHold.Forget();
        }
        if (jumper != Movement::playerMovement || !Settings::quickActions || IsOver())
            Stop();
        else
            KeepTrail();
    }

    bool IsFlying(void* movement)
    {
        return startedAt != 0 && movement == jumper && !Movement::IsOnGround(movement);
    }

    float MaxSpeed(void* movement)
    {
        const float original = speedHook.call<float>(movement);
        constexpr float millisecondsPerSecond = 1000.0f;
        const float flownSeconds = static_cast<float>(GetTickCount64() - startedAt) / millisecondsPerSecond;
        return IsFlying(movement) && flownSeconds < originalSeconds / Quickness() ? original * flyingPerRunSpeed : original;
    }

    float Gravity(void* movement)
    {
        const float original = gravityHook.call<float>(movement);
        if (!IsFlying(movement))
            return original;
        constexpr float halfTolerance = 0.02f;
        const float share = Field<float>(movement, fields.gravityScale) / groundGravityScale;
        const bool isFloating = std::abs(share - 0.5f) < halfTolerance;
        return original * Quickness() * Quickness() * (isFloating ? 1.0f / share : 1.0f);
    }

    std::uint8_t* FindVirtualFunction(const char* name, const Game::Pattern& ending)
    {
        std::set<std::uint8_t*> found;
        for (std::uint8_t* const match : ending.FindAll(Game::code))
            if (std::uint8_t* const start = Game::FunctionStart(match); start && !Game::VirtualTableEntries(start).empty())
                found.insert(start);
        return Game::Only(name, found);
    }

    std::uint8_t* FindSpeedFunction()
    {
        const std::size_t walkSpeed = Reflection::Offset("MaxWalkSpeed", "MaxWalkSpeedCrouched");
        return FindVirtualFunction("Speed", { "F3 0F 10 83", Game::Exactly(static_cast<std::uint32_t>(walkSpeed)), "48 83 C4 20 5B C3" });
    }

    std::uint8_t* FindGravityFunction()
    {
        const auto scale = static_cast<std::uint32_t>(fields.gravityScale);
        return FindVirtualFunction("Gravity", { "F3 0F 59 83", Game::Exactly(scale), "48 83 C4 20 5B C3" });
    }

    bool Install(std::uint8_t* activateScript)
    {
        using Reflection::Offset;
        constexpr std::size_t searchedLength = 0x90;
        constexpr std::size_t slotInCall = 5;
        const Game::Pattern callActivate("0F 95 C2 FF 90 ? ? ? ? 48 8B 5C 24");
        fields = { Offset("JumpCurrentCount", "JumpMaxCount"),
                   Offset("JumpMaxHoldTime", "JumpMaxCount"),
                   Offset("JumpKeyHoldTime", "JumpMaxHoldTime"),
                   Offset("JumpZVelocity", "MaxStepHeight"),
                   Offset("GravityScale", "MaxStepHeight"),
                   Offset("SpineSkeletonAnimation", "AbilitySystemComponent"),
                   Offset("VFXEventPSCs", "BoneAttachInfo"),
                   Offset("ParticleComp", "RotOffset"),
                   Offset("CurrentTime", "ParticleComp"),
                   Offset("Template", "EmitterMaterials"),
                   0 };
        if (activateScript)
            if (const auto calls = callActivate.FindAll(Game::Bytes{ activateScript, searchedLength }); calls.size() == 1)
                fields.restart = Field<std::uint32_t>(calls.front(), slotInCall);
        const auto all = { fields.jumpCount, fields.jumpHold,   fields.jumpHeld,  fields.jumpSpeed, fields.gravityScale, fields.animation, fields.effects,
                           fields.component, fields.playedTime, fields.particles, fields.restart };
        return std::ranges::find(all, std::size_t{}) == all.end() && Game::Hook(speedHook, FindSpeedFunction(), MaxSpeed) &&
               Game::Hook(gravityHook, FindGravityFunction(), Gravity);
    }
}

namespace Actions
{
    struct Attack
    {
        std::string_view name;
        int hits;
    };

    constexpr Attack attacks[] = {
        { "Dagger_MeleeAttack1", 2 },  { "Dagger_MeleeAttack2", 2 },  { "Dagger_MeleeAttack3", 2 }, { "Melee_DaggerAir", 4 },
        { "Melee_DaggerCrouch", 1 },   { "Sword_MeleeAttack1", 1 },   { "Sword_MeleeAttack2", 1 },  { "Melee_SwordAir", 1 },
        { "Melee_SwordCrouch", 1 },    { "GSword_MeleeAttack1", 1 },  { "GSword_MeleeAttack2", 1 }, { "Melee_GSwordAir", 1 },
        { "Melee_GSwordCrouch", 1 },   { "Scythe_MeleeAttack1", 1 },  { "Scythe_MeleeAttack2", 1 }, { "Scythe_MeleeAttack3", 1 },
        { "Melee_ScytheAir", 1 },      { "Melee_ScytheCrouch", 1 },   { "Katana_MeleeAttack1", 1 }, { "Melee_KatanaAir", 1 },
    };
    constexpr std::string_view dashes[] = { "Dash", "Slide" };
    constexpr int jumpButton = 0;
    constexpr int firstAttackButton = 1;
    constexpr int lastAttackButton = 3;
    constexpr ULONGLONG shortestDashBeforeAttackMilliseconds = 150;

    struct ActiveHits
    {
        Array slots;
        std::uint8_t bookkeeping[0x24];
        int freeSlots;

        bool Any() const { return slots.count > freeSlots; }
    };

    struct StoredKey
    {
        int key;
        float storedAt;

        bool operator==(const StoredKey&) const = default;
    };

    struct ScriptFrame
    {
        std::uint8_t unused[0x100];
    };

    using ScriptFunction = void (*)(void* object, ScriptFrame& frame, void* result);

    struct Fields
    {
        std::size_t controller;
        std::size_t abilitySystem;
        std::size_t abilities;
        std::size_t ability;
        std::size_t activeCount;
        std::size_t instances;
        std::size_t activeHits;
        std::size_t chains;
        std::size_t nodeAbility;
    };

    struct Running
    {
        void* instance = nullptr;
        ULONGLONG startedAt = 0;
        int finishedHits = 0;
        bool isHitting = false;
        bool isEnded = false;
        bool startedOnGround = false;
    };

    Fields fields{};
    ScriptFunction endAbility = nullptr;
    ScriptFunction isHoldingMove = nullptr;
    std::map<void*, Running> running;
    SafetyHookInline startHook;
    ULONGLONG groundJumpAt = 0;
    StoredKey* jumpBeforeDash = nullptr;

    class Stored
    {
    public:
        void Update(void* controller)
        {
            constexpr std::size_t chainSize = 0xB8;
            constexpr std::size_t storedKey = 0x4C;
            constexpr int longestChainList = 8;
            const auto& chains = Field<Array>(controller, fields.chains);
            for (int index = 0; index < (std::min)(chains.count, longestChainList); ++index)
            {
                const auto current = Field<StoredKey>(chains.items, index * chainSize + storedKey);
                Press& press = presses[index];
                if (current == press.stored)
                    continue;
                press = { current, GetTickCount64() };
            }
        }

        bool Any() const
        {
            return std::ranges::any_of(presses, [](const auto& press) { return IsWaiting(press.second); });
        }

        bool IsWaitingFor(int firstKey, int lastKey) const
        {
            return std::ranges::any_of(presses, [&](const auto& press) {
                return IsWaiting(press.second) && press.second.stored.key >= firstKey && press.second.stored.key <= lastKey;
            });
        }

    private:
        struct Press
        {
            StoredKey stored{ noKey, 0.0f };
            ULONGLONG seenAt = 0;
        };

        static constexpr int noKey = 25;
        static constexpr ULONGLONG keepMilliseconds = 400;

        static bool IsWaiting(const Press& press)
        {
            return press.stored.key != noKey && GetTickCount64() - press.seenAt < keepMilliseconds;
        }

        std::map<int, Press> presses;
    };

    Stored stored;

    std::string_view NameOf(void* ability)
    {
        constexpr std::string_view prefix = "Default__GA_";
        constexpr std::string_view suffix = "_C";
        std::string_view name = Names::Of(ability);
        if (!name.starts_with(prefix) || !name.ends_with(suffix))
            return {};
        name.remove_prefix(prefix.size());
        name.remove_suffix(suffix.size());
        return name;
    }

    bool Holds(ScriptFunction function, void* object)
    {
        ScriptFrame frame{};
        std::uint64_t result = 0;
        function(object, frame, &result);
        return (result & 0xFF) != 0;
    }

    void End(Running& action, std::string_view name)
    {
        ScriptFrame frame{};
        std::uint64_t result = 0;
        action.isEnded = true;
        SPDLOG_DEBUG("Ended {}.", name);
        endAbility(action.instance, frame, &result);
    }

    void TurnIntoJump(Running& action, std::string_view name)
    {
        *std::exchange(jumpBeforeDash, nullptr) = { jumpButton, 0.0f };
        DashJump::Start();
        DashJump::ReturnToGround();
        End(action, name);
        DashJump::ContinueJump(GetTickCount64() - groundJumpAt);
    }

    void Follow(Running& action, void* instance)
    {
        if (action.instance != instance)
        {
            constexpr ULONGLONG justNowMilliseconds = 50;
            action = { instance, GetTickCount64() };
            action.startedOnGround = action.startedAt - Movement::onGroundAt < justNowMilliseconds;
        }
        const bool isHitting = Field<ActiveHits>(instance, fields.activeHits).Any();
        if (action.isHitting && !isHitting)
            ++action.finishedHits;
        action.isHitting = isHitting;
    }

    bool IsDash(std::string_view name)
    {
        return std::ranges::find(dashes, name) != std::end(dashes);
    }

    bool IsKnown(std::string_view name)
    {
        return IsDash(name) || std::ranges::find(attacks, name, &Attack::name) != std::end(attacks);
    }

    bool CanEnd(const Running& action, std::string_view name, void* controller)
    {
        if (action.isEnded)
            return false;
        if (IsDash(name))
            return stored.IsWaitingFor(jumpButton, jumpButton) ||
                   (GetTickCount64() - action.startedAt >= shortestDashBeforeAttackMilliseconds &&
                    stored.IsWaitingFor(firstAttackButton, lastAttackButton));
        const auto attack = std::ranges::find(attacks, name, &Attack::name);
        return attack != std::end(attacks) && action.finishedHits >= attack->hits &&
               (stored.Any() || Holds(isHoldingMove, controller));
    }

    void Update()
    {
        constexpr ULONGLONG playerIsCurrentMilliseconds = 400;
        constexpr std::size_t specSize = 0xE0;
        const bool isPlayerCurrent = GetTickCount64() - Movement::playerSeenAt <= playerIsCurrentMilliseconds;
        if (fields.chains && isPlayerCurrent)
            DashJump::Update();
        if (!Settings::quickActions || !fields.chains || !isPlayerCurrent)
        {
            running.clear();
            jumpBeforeDash = nullptr;
            return;
        }
        void* const controller = Field<void*>(Movement::player, fields.controller);
        void* const abilitySystem = Field<void*>(Movement::player, fields.abilitySystem);
        if (!controller || !abilitySystem)
            return;
        stored.Update(controller);
        const Array abilities = Field<Array>(abilitySystem, fields.abilities);
        for (int index = 0; index < abilities.count; ++index)
        {
            std::uint8_t* const spec = abilities.items + index * specSize;
            void* const ability = Field<void*>(spec, fields.ability);
            const Array instances = Field<Array>(spec, fields.instances);
            if (!ability || !Field<std::uint8_t>(spec, fields.activeCount) || instances.count < 1)
            {
                running.erase(ability);
                continue;
            }
            const std::string_view name = NameOf(ability);
            if (!IsKnown(name))
                continue;
            Running& action = running[ability];
            Follow(action, Field<void*>(instances.items, (instances.count - 1) * sizeof(void*)));
            if (IsDash(name) && jumpBeforeDash)
            {
                TurnIntoJump(action, name);
                return;
            }
            if (CanEnd(action, name, controller))
            {
                if (IsDash(name) && action.startedOnGround && stored.IsWaitingFor(jumpButton, jumpButton))
                    DashJump::Start();
                End(action, name);
                return;
            }
        }
    }

    bool Start(void* controller, void* chain, void* node)
    {
        constexpr ULONGLONG togetherMilliseconds = 75;
        constexpr std::size_t storedKeyInChain = 0x3C;
        constexpr std::string_view jumpAbility = "GA_Jump_C";
        constexpr std::string_view dashAbility = "GA_Dash_C";
        void* const ability = node ? Field<void*>(node, fields.nodeAbility) : nullptr;
        const std::string_view name = ability ? Names::Of(ability) : std::string_view{};
        const ULONGLONG now = GetTickCount64();
        const bool wasOnGround = Movement::playerMovement && Movement::IsOnGround(Movement::playerMovement);
        const bool isStarted = startHook.call<bool>(controller, chain, node);
        jumpBeforeDash = nullptr;
        if (isStarted && wasOnGround && name == jumpAbility)
            groundJumpAt = now;
        if (isStarted && Settings::quickActions && name == dashAbility && now - groundJumpAt < togetherMilliseconds)
            jumpBeforeDash = &Field<StoredKey>(chain, storedKeyInChain);
        return isStarted;
    }

    bool InstallStart()
    {
        fields.nodeAbility = Reflection::Offset("AbilityToActivate", "ChildNodes");
        if (!fields.nodeAbility)
            return false;
        const Game::Pattern readAbility{ "49 8B 58", Game::Exactly(static_cast<std::uint8_t>(fields.nodeAbility)),
                                         "33 FF 4C 8B 72 ? 4D 8B F8" };
        std::set<std::uint8_t*> found;
        for (std::uint8_t* const match : readAbility.FindAll(Game::code))
            if (std::uint8_t* const start = Game::FunctionStart(match))
                found.insert(start);
        return Game::Hook(startHook, Game::Only("Action start", found), Start);
    }

    ScriptFunction FindScriptFunction(std::string_view name, std::string_view nextInClass)
    {
        struct Entry
        {
            const char* name;
            std::uint8_t* function;
        };
        const auto isNamed = [](const Entry& entry, std::string_view wanted) {
            return Game::IsCode(entry.function, 1) && Game::IsData(entry.name, wanted.size() + 1) &&
                   std::string_view(entry.name, wanted.size()) == wanted && entry.name[wanted.size()] == '\0';
        };
        constexpr std::size_t searchedLength = 0x10;
        constexpr std::size_t searchedLengthWithParameters = 0x60;
        const Game::Pattern readScript("48 8B 42 20");
        const Game::Pattern readScriptAfterParameters("48 8B 43 20");
        const auto isScriptFunction = [&](std::uint8_t* function) {
            return readScript.IsIn({ function, searchedLength }) ||
                   readScriptAfterParameters.IsIn({ function, searchedLengthWithParameters });
        };
        std::set<std::uint8_t*> found;
        for (const Game::Bytes area : Game::data)
            for (std::size_t at = 0; at + 2 * sizeof(Entry) <= area.size(); at += sizeof(void*))
            {
                const auto entries = reinterpret_cast<const Entry*>(&area[at]);
                if (isNamed(entries[0], name) && isNamed(entries[1], nextInClass) &&
                    isScriptFunction(entries[0].function))
                    found.insert(entries[0].function);
            }
        return reinterpret_cast<ScriptFunction>(Game::Only(std::string(name).c_str(), found));
    }

    bool Install()
    {
        using Reflection::Offset;
        constexpr std::size_t hitsAfterEquipType = 8;
        const Game::Pattern readStoredKey("83 7A 3C 19 0F 84 ? ? ? ? F3 0F 10 05 ? ? ? ? 0F 2E 42 40");
        endAbility = FindScriptFunction("K2_EndAbility", "K2_ExecuteGameplayCue");
        isHoldingMove = FindScriptFunction("IsHoldingMoveButton", "IsKeyPressed");
        Fields wanted{};
        wanted.controller = Offset("Controller", "PlayerState");
        wanted.abilitySystem = Offset("AbilitySystemComponent", "SpineSkeletonAnimation");
        wanted.abilities = Offset("ActivatableAbilities", "AllReplicatedInstancedAbilities");
        wanted.ability = Offset("Ability", "Level");
        wanted.activeCount = Offset("ActiveCount", "NonReplicatedInstances");
        wanted.instances = Offset("NonReplicatedInstances", "ReplicatedInstances");
        wanted.activeHits = Offset("EquipType", "RelatedCooldownSkills");
        const std::size_t abilityList = Offset("Items", "InputID");
        wanted.chains = Offset("ComboChains", "KeyStoreKeepTime");
        if (!endAbility || !isHoldingMove || !wanted.controller || !wanted.abilitySystem || !wanted.abilities || !wanted.ability ||
            !wanted.activeCount || !wanted.instances || !wanted.activeHits || !abilityList || !wanted.chains || readStoredKey.FindAll(Game::code).empty())
            return false;
        wanted.abilities += abilityList;
        wanted.activeHits += hitsAfterEquipType;
        fields = wanted;
        const auto activate = FindScriptFunction("Activate", "AddTickPrerequisiteActor");
        return DashJump::Install(reinterpret_cast<std::uint8_t*>(activate)) && InstallStart();
    }
}

namespace Camera
{

    struct Layout
    {
        std::uint8_t* projection = nullptr;
        std::size_t fov = 0;
        std::size_t viewRect = 0;
    };

    Layout layout;
    SafetyHookInline hook;

    float ScaledFov(float fov)
    {
        constexpr float maxFov = 170.0f;
        constexpr float halfRadians = std::numbers::pi_v<float> / 360.0f;
        return (std::min)(std::atan(std::tan(fov * halfRadians) * Settings::fovMultiplier) / halfRadians, maxFov);
    }

    bool IsUiLayerInset(std::uint8_t* returnAddress)
    {
        constexpr std::size_t searchedLength = 0x40;
        constexpr std::size_t conversionDistance = 0x30;
        const Game::Pattern testResult("84 C0");
        const Game::Pattern getViewportSize("FF 50 18");
        const Game::Pattern convertToFloat("0F 5B");
        if (!Game::IsCode(returnAddress, searchedLength + conversionDistance) ||
            !testResult.IsIn(Game::Bytes{ returnAddress, testResult.bytes.size() }))
            return false;
        const auto calls = getViewportSize.FindAll(Game::Bytes{ returnAddress, searchedLength });
        return !calls.empty() && convertToFloat.IsIn(Game::Bytes{ calls.front(), conversionDistance });
    }

    bool IsCalledForUiLayer()
    {
        constexpr std::ptrdiff_t projectionDataCaller = 1;
        static std::map<std::uint8_t*, bool> callers;
        void* frames[8]{};
        const USHORT count = RtlCaptureStackBackTrace(0, static_cast<ULONG>(std::size(frames)), frames, nullptr);
        const std::span trace(frames, count);
        const auto first = std::ranges::find_if(trace, [](void* frame) { return Game::IsCode(frame, 1); });
        if (trace.end() - first <= projectionDataCaller)
            return false;
        const auto caller = static_cast<std::uint8_t*>(first[projectionDataCaller]);
        const auto [known, isNew] = callers.try_emplace(caller, false);
        if (isNew)
        {
            known->second = IsUiLayerInset(caller);
            SPDLOG_INFO("Projection for game+0x{:X}, interface {}.", Game::Offset(caller), known->second);
        }
        return known->second;
    }

    constexpr std::size_t secondRow = 5 * sizeof(float);
    constexpr std::size_t depthRow = 8 * sizeof(float);

    struct Effects
    {
        std::size_t settings = 0;
        std::size_t materials = 0;
    };

    Effects effects;
    Size sceneSize;

    bool IsLoadingPictureShown(void* view)
    {
        struct Weighted
        {
            float weight;
            void* material;
        };
        constexpr int maxMaterials = 32;
        const auto list = static_cast<std::uint8_t*>(view) + effects.settings + effects.materials;
        const auto items = Field<Weighted*>(list, 0);
        const int count = Field<int>(list, sizeof(void*));
        if (!items || count <= 0 || count > maxMaterials)
            return false;
        return std::ranges::any_of(std::span(items, count), [](const Weighted& item) {
            return item.material && item.weight > 0.0f && Names::Of(item.material).find("Teleport") != std::string_view::npos;
        });
    }

    void StopAtRoomEdges(void* view, void* data, Size screen)
    {
        constexpr std::size_t projectionMatrix = 0x40;
        constexpr std::size_t constrainedRect = 0x10;
        if (IsCalledForUiLayer())
            return;
        const float cameraX = Field<float>(view, 0);
        auto& scale = Field<float>(data, layout.viewRect - projectionMatrix);
        auto& shift = Field<float>(data, layout.viewRect - projectionMatrix + depthRow);
        if (scale <= 0.0f)
            return;
        const float distance = std::abs(Field<float>(view, sizeof(float)));
        const float cameraZ = Field<float>(view, 2 * sizeof(float));
        Room::Update({ cameraX, cameraZ }, Room::OriginalReach(distance), distance / scale, IsLoadingPictureShown(view));
        const Room::Window part = Room::VisiblePart(cameraX, distance, distance / scale, screen);
        if (part.left == 0 && part.right == screen.width)
            return;
        const Room::Lens lens = Room::Narrowed({ scale, shift }, part, screen);
        scale = lens.scale;
        shift = lens.shift;
        auto& rect = Field<RECT>(data, layout.viewRect + constrainedRect);
        rect.right = rect.left + part.right;
        rect.left += part.left;
    }

    void OnCalculateProjection(void* view, std::uint8_t axis, void* viewport, void* data)
    {
        const RECT rect = Field<RECT>(data, layout.viewRect);
        const Size screen{ rect.right - rect.left, rect.bottom - rect.top };
        Resolution::Keep(screen, Settings::ReloadWhenChanged());
        if (screen.IsValid())
        {
            sceneSize = screen;
            Interface::Update(screen);
        }
        Actions::Update();
        auto& fov = Field<float>(view, layout.fov);
        {
            const Temporary scaled(fov, ScaledFov(fov));
            hook.call<void>(view, axis, viewport, data);
        }
        if (screen.IsValid())
            StopAtRoomEdges(view, data, screen);
    }

    bool FindLayout()
    {
        constexpr std::size_t maxStartDistance = 0x40;
        constexpr std::size_t searchedLength = 0x320;
        layout.fov = Reflection::Offset("FOV", "OrthoWidth");
        if (!layout.fov)
            return false;
        const Game::Pattern testConstrainFlag("F6 41 ? 01");
        const Game::Pattern loadAndLimitFov{ "F3 0F 10 ?", Game::Exactly(static_cast<std::uint8_t>(layout.fov)), "F3 0F 5F" };
        const Game::Pattern compareAxisByValue("80 FA 02");
        const Game::Pattern subtractRectLeft("41 2B 89");
        const Game::Pattern compareMode("80 7B ? 01");
        const Game::Pattern loadAspect("F3 0F 10 51 ?");
        std::set<std::uint8_t*> found;
        for (std::uint8_t* const test : testConstrainFlag.FindAll(Game::code))
        {
            std::uint8_t* const start = Game::FunctionStart(test);
            if (!start || test - start > maxStartDistance || !Game::IsCode(start, searchedLength))
                continue;
            const Game::Bytes body{ start, searchedLength };
            const auto rects = subtractRectLeft.FindAll(body);
            if (!loadAndLimitFov.IsIn(body) || !compareAxisByValue.IsIn(body) || rects.empty() ||
                !compareMode.IsIn(body) || !loadAspect.IsIn(body))
                continue;
            found.insert(start);
            layout.viewRect = Field<std::uint32_t>(rects.front(), 3);
        }
        layout.projection = Game::Only("Camera projection", found);
        SPDLOG_INFO("FOV +0x{:X}, view rect +0x{:X}.", layout.fov, layout.viewRect);
        return layout.projection != nullptr;
    }

    bool Install()
    {
        effects.settings = Reflection::Offset("PostProcessSettings", "OffCenterProjectionOffset");
        effects.materials = Reflection::Offset("WeightedBlendables", "WeightedBlendables");
        return effects.settings && effects.materials && FindLayout() && Game::Hook(hook, layout.projection, OnCalculateProjection);
    }
}

namespace FrontCamera
{
    struct Fields
    {
        std::size_t fov;
        std::size_t matrix;
        std::size_t position;
    };

    Fields fields{};
    SafetyHookMid drawHook;

    void MatchMainCamera(SafetyHookContext& context)
    {
        void* const camera = reinterpret_cast<void*>(context.rdi);
        const Size screen = Camera::sceneSize;
        if (!screen.IsValid())
            return;
        constexpr float halfRadians = std::numbers::pi_v<float> / 360.0f;
        const float scale = 1.0f / std::tan(Camera::ScaledFov(Field<float>(camera, fields.fov)) * halfRadians);
        const float cameraX = Field<float>(camera, fields.position);
        const float distance = std::abs(Field<float>(camera, fields.position + sizeof(float)));
        const Room::Window part = Room::VisiblePart(cameraX, distance, distance / scale, screen);
        const Room::Lens lens = Room::Narrowed({ scale, 0.0f }, part, screen);
        Field<float>(camera, fields.matrix) = lens.scale;
        Field<float>(camera, fields.matrix + Camera::secondRow) = scale * screen.Aspect();
        Field<float>(camera, fields.matrix + Camera::depthRow) = lens.shift;
    }

    bool Install()
    {
        using Reflection::Offset;
        fields.fov = Offset("FOVAngle", "TextureTarget");
        fields.matrix = Offset("CustomProjectionMatrix", "bUseCustomProjectionMatrix");
        if (!fields.fov || !fields.matrix)
            return false;
        constexpr std::size_t searchedLength = 0x200;
        constexpr std::size_t drawAfterMatrix = 0x40;
        const Game::Pattern readPosition("0F 10 87 ? ? ? ? 48 8D 55 ? 0F 10 8F ? ? ? ?");
        const Game::Pattern loadMatrix{ "48 8D 87", Game::Exactly(static_cast<std::uint32_t>(fields.matrix)) };
        const Game::Pattern draw("48 8B 06 48 8B D7 48 8B CE FF 90");
        std::set<std::uint8_t*> found;
        for (std::uint8_t* const match : loadMatrix.FindAll(Game::code))
        {
            const auto draws = draw.FindAll(Game::Bytes{ match, drawAfterMatrix });
            const auto positions = readPosition.FindAll(Game::Bytes{ match - searchedLength, searchedLength });
            if (draws.size() != 1 || positions.size() != 1)
                continue;
            found.insert(draws.front());
            fields.position = Field<std::uint32_t>(positions.front(), 14);
        }
        std::uint8_t* const site = Game::Only("Front camera", found);
        if (site)
            drawHook = safetyhook::create_mid(site, MatchMainCamera);
        return static_cast<bool>(drawHook);
    }
}

namespace AspectLimit
{
    SafetyHookMid aspectHook;
    SafetyHookMid fovHook;

    void UseScreenAspect(SafetyHookContext& context)
    {
        const float width = context.xmm7.f32[0];
        const float height = context.xmm8.f32[0];
        if (width > 0.0f && height > 0.0f)
            context.xmm6.f32[0] = width / height;
    }

    void KeepNarrowWidth(SafetyHookContext& context)
    {
        const float aspect = context.xmm6.f32[0];
        context.xmm0.f32[0] *= (std::max)(1.0f, narrowestOriginalAspect / aspect);
    }

    bool ReadsConstant(std::uint8_t* displacement, float value)
    {
        return *reinterpret_cast<const float*>(Game::RipRelativeTarget(displacement)) == value;
    }

    bool Install()
    {
        const Game::Pattern limit("0F 28 F7 F3 41 0F 5E F0 0F 2F 35 ? ? ? ? 73 ? F3 0F 10 35 ? ? ? ? EB ? "
                                  "0F 2F 35 ? ? ? ? 72 ? F3 0F 10 35 ? ? ? ? 80 BE ? ? ? ? 00");
        const Game::Pattern scaleTangent("E8 ? ? ? ? F3 0F 59 C6");
        constexpr std::size_t lowerLimit = 11;
        constexpr std::size_t upperLimit = 30;
        constexpr std::size_t afterLimit = 44;
        constexpr std::size_t searchedLength = 0x50;
        constexpr std::size_t callLength = 5;
        std::set<std::uint8_t*> found;
        for (std::uint8_t* const match : limit.FindAll(Game::code))
            if (ReadsConstant(match + lowerLimit, narrowestOriginalAspect) && ReadsConstant(match + upperLimit, widestOriginalAspect))
                found.insert(match);
        std::uint8_t* const site = Game::Only("Aspect limit", found);
        if (!site)
            return false;
        const auto scales = scaleTangent.FindAll(Game::Bytes{ site + afterLimit, searchedLength });
        if (scales.size() != 1)
        {
            SPDLOG_ERROR("Camera FOV: {} candidates.", scales.size());
            return false;
        }
        aspectHook = safetyhook::create_mid(site + afterLimit, UseScreenAspect);
        fovHook = safetyhook::create_mid(scales.front() + callLength, KeepNarrowWidth);
        return aspectHook && fovHook;
    }
}

void InstallHooks()
{
    Reflection::Load();
    const bool resolutionKept = Resolution::Install();
    const bool introSkipped = Intro::Install();
    const bool videoFitted = Intro::InstallVideoShape();
    const bool interfaceFitted = Interface::Install();
    const bool namesFound = Names::Install();
    const bool movementFound = namesFound && Movement::Install();
    const bool actionsFound = movementFound && Actions::Install();
    const bool frontMatched = FrontCamera::Install();
    const bool roomsFound = frontMatched && namesFound && Room::Install();
    const bool viewFound = namesFound && Camera::Install();
    const bool cameraFixed = AspectLimit::Install();
    SPDLOG_INFO("Resolution {}, intro {}, startup video {}, interface {}, rooms {}, front camera {}, view {}, camera {}, movement {}, actions {}.", resolutionKept,
                introSkipped, videoFitted, interfaceFitted, roomsFound, frontMatched, viewFound, cameraFixed, movementFound, actionsFound);
    if (!cameraFixed)
        MessageBoxA(nullptr, "Unsupported game version. See the log.", sFixName.c_str(), MB_OK | MB_ICONERROR);
}

DWORD WINAPI InstallWhenUnpacked(void*)
{
    constexpr DWORD retryMilliseconds = 5;
    constexpr ULONGLONG timeoutMilliseconds = 60000;
    const ULONGLONG start = GetTickCount64();
    while (!Game::IsUnpacked() && GetTickCount64() - start < timeoutMilliseconds)
        Sleep(retryMilliseconds);
    InstallHooks();
    return 0;
}

bool IsGameProcess()
{
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return _wcsicmp(std::filesystem::path(path).filename().c_str(), gameExecutable) == 0;
}

}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason != DLL_PROCESS_ATTACH)
        return TRUE;
    DisableThreadLibraryCalls(module);
    if (!IsGameProcess())
        return TRUE;
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        SetProcessDPIAware();
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(module, path, MAX_PATH);
    const auto folder = std::filesystem::path(path).parent_path();
    try
    {
        spdlog::set_default_logger(spdlog::basic_logger_mt(sFixName, (folder / (sFixName + ".log")).string(), true));
        spdlog::flush_on(spdlog::level::info);
    }
    catch (const spdlog::spdlog_ex& error)
    {
        OutputDebugStringA(error.what());
    }
    Settings::Load(folder / (sFixName + ".ini"));
    Game::Load();
    if (Game::IsUnpacked())
        InstallHooks();
    else if (const HANDLE thread = CreateThread(nullptr, 0, InstallWhenUnpacked, nullptr, 0, nullptr))
        CloseHandle(thread);
    return TRUE;
}
