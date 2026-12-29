#include "stdafx.h"
#include "version.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <map>
#include <numbers>
#include <set>
#include <span>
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

constexpr float originalAspect = 16.0f / 9.0f;
constexpr wchar_t gameExecutable[] = L"Iris-Win64-Shipping.exe";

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
    std::filesystem::path file;
    FILETIME loadedWriteTime{};
    float fovMultiplier = 1.0f;
    float colorFringe = 1.0f;
    Size customResolution;
    bool fillMenus = true;
    float maxHudRatio = 0.0f;
    bool keepPeopleActive = true;
    bool fixAim = true;
    bool skipIntro = true;

    bool IsRunningOnMacOS()
    {
        using GetHostVersion = void(CDECL*)(const char** systemName, const char** release);
        const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        const auto getHostVersion =
            ntdll ? reinterpret_cast<GetHostVersion>(GetProcAddress(ntdll, "wine_get_host_version")) : nullptr;
        const char* systemName = nullptr;
        const char* release = nullptr;
        if (getHostVersion)
            getHostVersion(&systemName, &release);
        return systemName && std::strcmp(systemName, "Darwin") == 0;
    }

    bool ReadSwitch(const wchar_t* section, const wchar_t* key)
    {
        wchar_t text[16]{};
        GetPrivateProfileStringW(section, key, L"true", text, static_cast<DWORD>(std::size(text)), file.c_str());
        return _wcsicmp(text, L"false") != 0 && std::wcscmp(text, L"0") != 0;
    }

    float ReadNumber(const wchar_t* section, const wchar_t* key, float smallest, float largest)
    {
        wchar_t text[32]{};
        GetPrivateProfileStringW(section, key, L"1.0", text, static_cast<DWORD>(std::size(text)), file.c_str());
        const float number = std::wcstof(text, nullptr);
        return number >= smallest && number <= largest ? number : 1.0f;
    }

    float ReadAspect(const wchar_t* section, const wchar_t* key, const wchar_t* standard)
    {
        wchar_t text[32]{};
        GetPrivateProfileStringW(section, key, standard, text, static_cast<DWORD>(std::size(text)), file.c_str());
        wchar_t* separator = nullptr;
        const float width = std::wcstof(text, &separator);
        const float height = *separator == L':' ? std::wcstof(separator + 1, nullptr) : 1.0f;
        return width > 0.0f && height > 0.0f ? width / height : 0.0f;
    }

    Size ReadResolution()
    {
        constexpr int maxDimension = 16384;
        const Size size{ static_cast<int>(GetPrivateProfileIntW(L"Resolution", L"Width", 0, file.c_str())),
                         static_cast<int>(GetPrivateProfileIntW(L"Resolution", L"Height", 0, file.c_str())) };
        const bool isUsable = size.IsValid() && size.width <= maxDimension && size.height <= maxDimension;
        return isUsable && !IsRunningOnMacOS() ? size : Size{};
    }

    FILETIME WriteTime()
    {
        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &attributes);
        return attributes.ftLastWriteTime;
    }

    void Read()
    {
        loadedWriteTime = WriteTime();
        fovMultiplier = ReadNumber(L"FOV", L"Multiplier", 0.5f, 2.0f);
        colorFringe = ReadNumber(L"Picture", L"ColorFringe", 0.0f, 1.0f);
        customResolution = ReadResolution();
        fillMenus = ReadSwitch(L"Menus", L"FillScreen");
        maxHudRatio = ReadAspect(L"HUD", L"MaxRatio", L"21:9");
        keepPeopleActive = ReadSwitch(L"People", L"KeepActive");
        fixAim = ReadSwitch(L"Objects", L"FixAim");
        skipIntro = ReadSwitch(L"Intro", L"Skip");
        SPDLOG_INFO("Resolution {}x{} (0 = in-game), FOV multiplier {:.2f}, color fringe {:.2f}.", customResolution.width,
                    customResolution.height, fovMultiplier, colorFringe);
        SPDLOG_INFO("Fill menus {}, HUD ratio {:.2f}, people active {}, fix aim {}, skip intro {}.", fillMenus,
                    maxHudRatio, keepPeopleActive, fixAim, skipIntro);
    }

    bool ReloadWhenChanged()
    {
        constexpr ULONGLONG intervalMilliseconds = 1000;
        static ULONGLONG nextCheck = 0;
        if (GetTickCount64() < nextCheck)
            return false;
        nextCheck = GetTickCount64() + intervalMilliseconds;
        const FILETIME time = WriteTime();
        if (CompareFileTime(&time, &loadedWriteTime) == 0)
            return false;
        Read();
        return true;
    }
}

namespace Game
{
    using Bytes = std::span<std::uint8_t>;
    using Pattern = std::vector<int>;

    constexpr int any = -1;

    Bytes image;
    std::vector<Bytes> code;
    std::vector<Bytes> data;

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

    bool Contains(Bytes area, const void* address, std::size_t size)
    {
        const auto byte = static_cast<const std::uint8_t*>(address);
        return byte >= area.data() && byte + size <= area.data() + area.size();
    }

    bool IsCode(const void* address, std::size_t size)
    {
        return std::ranges::any_of(code, [&](Bytes section) { return Contains(section, address, size); });
    }

    Pattern PatternOf(const void* value, std::size_t size)
    {
        const auto bytes = static_cast<const std::uint8_t*>(value);
        return { bytes, bytes + size };
    }

    std::vector<std::uint8_t*> FindAll(Bytes area, const Pattern& pattern)
    {
        const auto isSame = [](std::uint8_t actual, int wanted) { return wanted == any || wanted == actual; };
        std::vector<std::uint8_t*> found;
        for (auto from = area.begin();; ++from)
        {
            from = std::search(from, area.end(), pattern.begin(), pattern.end(), isSame);
            if (from == area.end())
                return found;
            found.push_back(&*from);
        }
    }

    std::vector<std::uint8_t*> FindInFirstSection(const std::vector<Bytes>& sections, const Pattern& pattern)
    {
        for (const Bytes section : sections)
            if (auto found = FindAll(section, pattern); !found.empty())
                return found;
        return {};
    }

    std::uint8_t* RipRelativeTarget(std::uint8_t* displacement)
    {
        return displacement + sizeof(std::int32_t) + Field<std::int32_t>(displacement, 0);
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
}

namespace Window
{
    BOOL CALLBACK StoreIfGameWindow(HWND window, LPARAM result)
    {
        DWORD processId = 0;
        wchar_t className[32]{};
        GetWindowThreadProcessId(window, &processId);
        GetClassNameW(window, className, static_cast<int>(std::size(className)));
        const bool isTopLevel = IsWindowVisible(window) && !GetWindow(window, GW_OWNER);
        if (processId != GetCurrentProcessId() || !isTopLevel || std::wcscmp(className, L"UnrealWindow") != 0)
            return TRUE;
        *reinterpret_cast<HWND*>(result) = window;
        return FALSE;
    }

    HWND Find()
    {
        HWND window = nullptr;
        EnumWindows(StoreIfGameWindow, reinterpret_cast<LPARAM>(&window));
        return window;
    }

    Size SizeOf(const RECT& area)
    {
        return { area.right - area.left, area.bottom - area.top };
    }

    RECT MonitorArea(HWND window)
    {
        MONITORINFO info{ sizeof(info) };
        GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY), &info);
        return info.rcMonitor;
    }

    Size ClientSize()
    {
        RECT client{};
        const HWND window = Find();
        return window && GetClientRect(window, &client) ? SizeOf(client) : Size{};
    }

    void MakeBorderless(HWND window, Size size)
    {
        constexpr LONG_PTR frame = WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
        constexpr UINT keepOrder = SWP_NOZORDER | SWP_NOACTIVATE;
        const RECT monitor = MonitorArea(window);
        const Size screen = SizeOf(monitor);
        const int left = monitor.left + (screen.width - size.width) / 2;
        const int top = monitor.top + (screen.height - size.height) / 2;
        const RECT wanted{ left, top, left + size.width, top + size.height };
        const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
        RECT current{};
        if (!(style & WS_CAPTION) && GetWindowRect(window, &current) && EqualRect(&current, &wanted))
            return;
        SetWindowLongPtrW(window, GWL_STYLE, style & ~frame);
        SetWindowPos(window, nullptr, left, top, size.width + 1, size.height, keepOrder | SWP_FRAMECHANGED);
        SetWindowPos(window, nullptr, left, top, size.width, size.height, keepOrder);
        SPDLOG_INFO("Borderless window {}x{} at {},{}.", size.width, size.height, left, top);
    }
}

namespace Resolution
{
    using SetFunction = void (*)(void* variable, const wchar_t* value, std::uint32_t setBy, std::uint64_t tag);

    void** setResVariable = nullptr;
    void (*onChanged)() = nullptr;
    void (*onFrame)() = nullptr;
    Size screen;

    void FindVariable()
    {
        const Game::Pattern loadName{ 0x48, 0x8D, 0x15, Game::any, Game::any, Game::any, Game::any };
        const Game::Pattern storeVariable{ 0x48, 0x89, 0x05, Game::any, Game::any, Game::any, Game::any };
        constexpr std::size_t displacementOffset = 3;
        constexpr std::size_t registrationLength = 0x30;
        constexpr std::wstring_view name(L"r.SetRes\0", 9);
        constexpr std::size_t nameBytes = name.size() * sizeof(wchar_t);

        for (std::uint8_t* const load : Game::FindInFirstSection(Game::code, loadName))
        {
            const void* const text = Game::RipRelativeTarget(load + displacementOffset);
            if (!Game::Contains(Game::image, text, nameBytes) || std::memcmp(text, name.data(), nameBytes) != 0)
                continue;
            const auto stores = Game::FindAll({ load + loadName.size(), registrationLength }, storeVariable);
            if (stores.empty())
                continue;
            setResVariable = reinterpret_cast<void**>(Game::RipRelativeTarget(stores.front() + displacementOffset));
            return;
        }
        SPDLOG_ERROR("r.SetRes not found; the game keeps its own resolution.");
    }

    SetFunction FindSetAfterRelease(void* variable)
    {
        const Game::Pattern releaseBody{ 0x48, 0x85, 0xC9, 0x74, Game::any, 0x48, 0x8B, 0x01, 0xBA, 1, 0, 0, 0 };
        constexpr std::size_t searchedSlots = 31;
        const auto virtualTable = Field<std::uint8_t**>(variable, 0);
        if (!Game::Contains(Game::image, virtualTable, (searchedSlots + 1) * sizeof(void*)))
            return nullptr;
        for (std::size_t slot = 0; slot < searchedSlots; ++slot)
        {
            const Game::Bytes method{ virtualTable[slot], releaseBody.size() };
            if (Game::IsCode(method.data(), method.size()) && !Game::FindAll(method, releaseBody).empty())
                return reinterpret_cast<SetFunction>(virtualTable[slot + 1]);
        }
        return nullptr;
    }

    void Set(Size size)
    {
        constexpr std::uint32_t setByConsole = 0x09000000;
        constexpr std::uint64_t noTag = 0;
        void* const variable = setResVariable ? *setResVariable : nullptr;
        const SetFunction set = variable ? FindSetAfterRelease(variable) : nullptr;
        if (!set)
            return;
        const std::wstring value = std::to_wstring(size.width) + L"x" + std::to_wstring(size.height) + L"w";
        set(variable, value.c_str(), setByConsole, noTag);
        SPDLOG_INFO("Resolution set to {}x{}.", size.width, size.height);
    }

    Size Screen()
    {
        if (screen.IsValid())
            return screen;
        const Size client = Window::ClientSize();
        return client.IsValid() ? client : Size{ GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    }

    Size FitToMonitor(Size size, HWND window)
    {
        const Size monitor = Window::SizeOf(Window::MonitorArea(window));
        if (!monitor.IsValid() || (size.width <= monitor.width && size.height <= monitor.height))
            return size;
        const double scale = (std::min)(static_cast<double>(monitor.width) / size.width,
                                        static_cast<double>(monitor.height) / size.height);
        return { static_cast<int>(std::lround(size.width * scale)), static_cast<int>(std::lround(size.height * scale)) };
    }

    void KeepCustomSize()
    {
        for (;; Sleep(1000))
        {
            static Size requested;
            static int failedAttempts = 0;
            constexpr int maxFailedAttempts = 10;
            const HWND window = Window::Find();
            if (!Settings::customResolution.IsValid() || !window || IsIconic(window) || !screen.IsValid())
                continue;
            const Size wanted = FitToMonitor(Settings::customResolution, window);
            if (std::exchange(requested, wanted) != wanted || screen == wanted)
                failedAttempts = 0;
            if (screen != wanted && failedAttempts++ < maxFailedAttempts)
                Set(wanted);
            else if (screen == wanted)
                Window::MakeBorderless(window, wanted);
        }
    }

    void Remember(Size viewport)
    {
        const bool isSame = viewport == std::exchange(screen, viewport);
        if (onFrame)
            onFrame();
        if (isSame)
            return;
        SPDLOG_INFO("Viewport {}x{}.", viewport.width, viewport.height);
        if (onChanged)
            onChanged();
    }
}

namespace Camera
{
    struct ReflectedProperty
    {
        std::uint8_t* entry;

        bool IsNamed(std::string_view name) const
        {
            const auto text = Field<const char*>(entry, 0);
            return Game::Contains(Game::image, text, name.size() + 1) && name == std::string_view(text);
        }

        std::size_t Offset() const { return Field<std::uint16_t>(entry, 0x32); }
        std::uint8_t* BitSetter() const { return Field<std::uint8_t*>(entry, 0x38); }
    };

    struct Layout
    {
        std::size_t fov = 0;
        std::size_t aspect = 0;
        std::size_t flags = 0;
        std::uint8_t constrainAspectBit = 0;

        std::size_t HasAxisOverride() const { return aspect + 8; }
        bool IsSupported() const { return fov && aspect && constrainAspectBit && flags == aspect + 0xC; }
    };

    Layout layout;
    SafetyHookInline hook;
    std::atomic<float> cosineToCorner = 1.0f;

    void Read(ReflectedProperty property)
    {
        constexpr std::size_t orInstructionLength = 4;
        if (property.IsNamed("FOV"))
            layout.fov = property.Offset();
        else if (property.IsNamed("AspectRatio"))
            layout.aspect = property.Offset();
        else if (property.IsNamed("bConstrainAspectRatio") && Game::IsCode(property.BitSetter(), orInstructionLength))
        {
            layout.flags = property.BitSetter()[2];
            layout.constrainAspectBit = property.BitSetter()[3];
        }
    }

    void FindLayout()
    {
        constexpr std::string_view lastProperty("\0OffCenterProjectionOffset\0", 27);
        constexpr std::size_t tableLength = 0x800;
        const Game::Pattern lastName = Game::PatternOf(lastProperty.data(), lastProperty.size());
        for (std::uint8_t* const match : Game::FindInFirstSection(Game::data, lastName))
        {
            const std::uint8_t* const name = match + 1;
            for (std::uint8_t* const last : Game::FindInFirstSection(Game::data, Game::PatternOf(&name, sizeof(name))))
                for (std::uint8_t* entry = last - tableLength; entry < last; entry += sizeof(void*))
                    Read({ entry });
        }
        SPDLOG_INFO("Camera FOV +0x{:X}, aspect +0x{:X}, flags +0x{:X}.", layout.fov, layout.aspect, layout.flags);
    }

    std::uint8_t* FindProjectionFunction()
    {
        constexpr std::size_t maxStartDistance = 0x100;
        constexpr std::size_t searchedLength = 0x500;
        const Game::Pattern testConstrainAspect{ 0xF6, Game::any, static_cast<int>(layout.flags),
                                                 layout.constrainAspectBit };
        const Game::Pattern loadAndLimitFov{ 0xF3, 0x0F, 0x10, Game::any, static_cast<int>(layout.fov),
                                             0xF3, 0x0F, 0x5F };
        std::set<std::uint8_t*> functions;
        for (std::uint8_t* const test : Game::FindInFirstSection(Game::code, testConstrainAspect))
        {
            std::uint8_t* const start = Game::FunctionStart(test);
            if (!start || start > test || test - start > maxStartDistance || !Game::IsCode(start, searchedLength))
                continue;
            if (!Game::FindAll({ start, searchedLength }, loadAndLimitFov).empty())
                functions.insert(start);
        }
        SPDLOG_INFO("Projection function: {} found.", functions.size());
        return functions.size() == 1 ? *functions.begin() : nullptr;
    }

    float AdjustedFov(float fov, float cameraAspect, float screenAspect)
    {
        constexpr float maxFov = 170.0f;
        constexpr float halfRadians = std::numbers::pi_v<float> / 360.0f;
        const float scaled = (std::min)(fov * Settings::fovMultiplier, maxFov);
        const float widening = (std::max)(1.0f, screenAspect / cameraAspect);
        return std::atan(std::tan(scaled * halfRadians) * widening) / halfRadians;
    }

    void RememberCorner(float fov, float screenAspect)
    {
        constexpr float halfRadians = std::numbers::pi_v<float> / 360.0f;
        const float horizontal = std::tan(fov * halfRadians);
        const float vertical = horizontal / screenAspect;
        cosineToCorner = 1.0f / std::sqrt(1.0f + horizontal * horizontal + vertical * vertical);
    }

    bool IsPhotoCamera(void* view, float screenAspect)
    {
        constexpr float tolerance = 0.01f;
        constexpr float widestPhoto = 1.2f;
        const bool hasOwnAspect = (Field<std::uint8_t>(view, layout.flags) & layout.constrainAspectBit) != 0;
        const float aspect = Field<float>(view, layout.aspect);
        return hasOwnAspect && aspect < widestPhoto && std::abs(aspect - screenAspect) > tolerance;
    }

    void OnCalculateProjection(void* view, std::uint8_t axisConstraint, void* rectangle, void* data)
    {
        constexpr std::uint8_t maintainHorizontalFov = 1;
        constexpr std::size_t dataViewRect = 0x120;
        const RECT rect = Field<RECT>(data, dataViewRect);
        const Size screen{ rect.right - rect.left, rect.bottom - rect.top };
        if (!screen.IsValid())
            return hook.call<void>(view, axisConstraint, rectangle, data);
        if (Settings::ReloadWhenChanged() && Resolution::onChanged)
            Resolution::onChanged();
        if (IsPhotoCamera(view, screen.Aspect()))
            return hook.call<void>(view, axisConstraint, rectangle, data);
        Resolution::Remember(screen);

        auto& fov = Field<float>(view, layout.fov);
        auto& flags = Field<std::uint8_t>(view, layout.flags);
        const bool hasOwnAspect = (flags & layout.constrainAspectBit) != 0;
        const float cameraAspect = hasOwnAspect ? (std::min)(Field<float>(view, layout.aspect), originalAspect) : originalAspect;

        const Temporary newFov(fov, AdjustedFov(fov, cameraAspect, screen.Aspect()));
        RememberCorner(fov, screen.Aspect());
        const Temporary newFlags(flags, static_cast<std::uint8_t>(flags & ~layout.constrainAspectBit));
        const Temporary noAxisOverride(Field<bool>(view, layout.HasAxisOverride()), false);
        hook.call<void>(view, maintainHorizontalFov, rectangle, data);
    }

    bool Install()
    {
        FindLayout();
        std::uint8_t* const function = layout.IsSupported() ? FindProjectionFunction() : nullptr;
        if (function)
            hook = safetyhook::create_inline(function, OnCalculateProjection, SafetyHookInline::StartDisabled);
        return hook && hook.enable();
    }
}

namespace Names
{
    using Constructor = void* (*)(std::uint64_t* name, const wchar_t* text, int findType);

    Constructor construct = nullptr;

    void Find()
    {
        const Game::Pattern staticName{ 0x41, 0xB8, 1, 0, 0, 0, 0x48, 0x8D, 0x15, Game::any, Game::any, Game::any, Game::any,
                                        0x48, 0x8D, 0x0D, Game::any, Game::any, Game::any, Game::any, 0xE9 };
        constexpr std::size_t textDisplacement = 9;
        constexpr int minVotes = 100;
        std::map<std::uint8_t*, int> votes;
        for (std::uint8_t* const site : Game::FindInFirstSection(Game::code, staticName))
        {
            const auto text = reinterpret_cast<const wchar_t*>(Game::RipRelativeTarget(site + textDisplacement));
            const bool isWide = Game::Contains(Game::image, text, 2 * sizeof(wchar_t)) && text[0] > 0 && text[0] < 0x80 &&
                                text[1] < 0x80;
            if (isWide)
                ++votes[Game::RipRelativeTarget(site + staticName.size())];
        }
        const auto best = std::ranges::max_element(votes, {}, [](const auto& vote) { return vote.second; });
        if (best != votes.end() && best->second >= minVotes && Game::IsCode(best->first, 1))
            construct = reinterpret_cast<Constructor>(best->first);
    }

    std::uint32_t Make(const wchar_t* text)
    {
        constexpr int addName = 1;
        std::uint64_t name = 0;
        construct(&name, text, addName);
        return static_cast<std::uint32_t>(name);
    }
}

namespace Backgrounds
{
    struct Vector
    {
        double x;
        double y;

        bool operator==(const Vector&) const = default;
    };

    constexpr Vector windowSize{ 3840.0, 2160.0 };

    struct CanvasLayout
    {
        float left;
        float top;
        float right;
        float bottom;
        Vector anchorMin;
        Vector anchorMax;
        Vector alignment;

        bool SpansWidth() const { return anchorMin.x == 0.0 && anchorMax.x == 1.0; }
        bool SpansHeight() const { return anchorMin.y == 0.0 && anchorMax.y == 1.0; }
        bool IsPinnedToTop() const { return anchorMin.y == 0.0 && anchorMax.y == 0.0 && alignment.y == 0.0 && top == 0.0f; }
        bool IsPinnedToBottom() const { return anchorMin.y == 1.0 && anchorMax.y == 1.0 && alignment.y == 1.0 && top == 0.0f; }
        bool HasWindowSizeAt(Vector position) const
        {
            return anchorMin == position && anchorMax == position && alignment == position && left == 0.0f && top == 0.0f &&
                   right >= windowSize.x && bottom >= windowSize.y;
        }
    };

    constexpr Vector topLeft{ 0.0, 0.0 };
    constexpr Vector center{ 0.5, 0.5 };
    constexpr std::size_t slotLayout = 0x38;

    SafetyHookInline hook;
    void (*updateTransform)(void* widget) = nullptr;

    std::uint32_t NameOf(void* object)
    {
        constexpr std::size_t objectName = 0x18;
        return object ? Field<std::uint32_t>(object, objectName) : 0;
    }

    std::uint32_t ClassNameOf(void* object)
    {
        constexpr std::size_t objectClass = 0x10;
        return object ? NameOf(Field<void*>(object, objectClass)) : 0;
    }

    void* OuterOf(void* object)
    {
        constexpr std::size_t objectOuter = 0x20;
        return object ? Field<void*>(object, objectOuter) : nullptr;
    }

    void* ParentOf(void* slot)
    {
        constexpr std::size_t slotParent = 0x28;
        return Field<void*>(slot, slotParent);
    }

    void* ContentOf(void* slot)
    {
        constexpr std::size_t slotContent = 0x30;
        return Field<void*>(slot, slotContent);
    }

    void* SlotOf(void* widget)
    {
        constexpr std::size_t widgetSlot = 0x30;
        return Field<void*>(widget, widgetSlot);
    }

    void* OwnerOf(void* rootWidget)
    {
        static const std::uint32_t widgetTree = Names::Make(L"WidgetTree");
        void* const tree = OuterOf(rootWidget);
        return ClassNameOf(tree) == widgetTree ? OuterOf(tree) : nullptr;
    }

    bool IsNearEdge(float offset)
    {
        constexpr float maxDistance = 200.0f;
        return std::abs(offset) <= maxDistance;
    }

    bool FillsParent(const CanvasLayout& layout)
    {
        const bool reachesEdges = layout.SpansWidth() && layout.SpansHeight() && IsNearEdge(layout.left) &&
                                  IsNearEdge(layout.top) && IsNearEdge(layout.right) && IsNearEdge(layout.bottom);
        return reachesEdges || layout.HasWindowSizeAt(topLeft) || layout.HasWindowSizeAt(center);
    }

    bool IsFullWidth(const CanvasLayout& layout)
    {
        return (layout.SpansWidth() && IsNearEdge(layout.left) && IsNearEdge(layout.right)) || FillsParent(layout);
    }

    bool TakesSizeFromContent(void* slot)
    {
        constexpr std::size_t slotAutoSize = 0x78;
        const auto& layout = Field<CanvasLayout>(slot, slotLayout);
        return Field<bool>(slot, slotAutoSize) && !(layout.SpansWidth() && layout.SpansHeight());
    }

    bool FillsWindow(void* widget)
    {
        static const std::uint32_t canvasSlot = Names::Make(L"CanvasPanelSlot");
        static const std::uint32_t windowParent = Names::Make(L"WindowParent");
        constexpr int maxDepth = 40;
        for (int depth = 0; widget && depth < maxDepth; ++depth)
        {
            void* const slot = SlotOf(widget);
            if (NameOf(widget) == windowParent || (slot && NameOf(ParentOf(slot)) == windowParent))
                return true;
            const bool isOnCanvas = slot && ClassNameOf(slot) == canvasSlot;
            if (isOnCanvas && (TakesSizeFromContent(slot) || !FillsParent(Field<CanvasLayout>(slot, slotLayout))))
                return false;
            widget = slot ? ParentOf(slot) : OwnerOf(widget);
        }
        return false;
    }

    bool IsInVideoWindow(void* widget)
    {
        static const std::uint32_t videoWindow = Names::Make(L"VideoWindow");
        constexpr std::size_t objectClass = 0x10;
        constexpr std::size_t classParent = 0x40;
        void* const owner = OwnerOf(widget);
        for (void* type = owner ? Field<void*>(owner, objectClass) : nullptr; type; type = Field<void*>(type, classParent))
            if (NameOf(type) == videoWindow)
                return true;
        return false;
    }

    bool IsVideo(void* image)
    {
        static const std::uint32_t mediaTexture = Names::Make(L"MediaTexture");
        constexpr std::size_t imageResource = 0x1A8;
        void* const resource = Field<void*>(image, imageResource);
        return resource && (ClassNameOf(resource) == mediaTexture || IsInVideoWindow(image));
    }

    bool IsBackground(void* widget)
    {
        static const std::set<std::uint32_t> layers{ Names::Make(L"Image"), Names::Make(L"D9Image"),
                                                     Names::Make(L"BackgroundBlur") };
        static const std::uint32_t blur = Names::Make(L"BackgroundBlur");
        static const std::uint32_t polaroid = Names::Make(L"TestPolaroid");
        static const std::uint32_t pictureWindow = Names::Make(L"BP_ImageWindow_C");
        if (!layers.contains(ClassNameOf(widget)) || NameOf(widget) == polaroid)
            return false;
        const bool isVideo = ClassNameOf(widget) != blur && IsVideo(widget);
        return !isVideo && ClassNameOf(OwnerOf(widget)) != pictureWindow;
    }

    Vector Margins()
    {
        const Size screen = Resolution::Screen();
        const double scale = (std::min)(screen.width / windowSize.x, screen.height / windowSize.y);
        return { (screen.width / scale - windowSize.x) / 2.0, (screen.height / scale - windowSize.y) / 2.0 };
    }

    Vector HudMargins()
    {
        constexpr double tolerance = 1.05;
        Vector margins = Margins();
        const double widest = Settings::maxHudRatio;
        const bool isTooWide = widest > 0.0 && Resolution::Screen().Aspect() > widest * tolerance;
        if (isTooWide)
            margins.x = (std::max)(0.0, (windowSize.y * widest - windowSize.x) / 2.0);
        return margins;
    }

    CanvasLayout Widened(CanvasLayout layout, Vector margins)
    {
        const auto sides = static_cast<float>(margins.x);
        const auto ends = static_cast<float>(margins.y);
        const bool isCentered = layout.HasWindowSizeAt(center);
        if (isCentered || layout.HasWindowSizeAt(topLeft))
        {
            layout.left -= isCentered ? 0.0f : sides;
            layout.top -= isCentered ? 0.0f : ends;
            layout.right += 2.0f * sides;
            layout.bottom += 2.0f * ends;
            return layout;
        }
        const auto widen = [](float& offset, float margin) {
            if (IsNearEdge(offset))
                offset -= margin;
        };
        widen(layout.left, sides);
        widen(layout.right, sides);
        if (layout.SpansHeight())
        {
            widen(layout.top, ends);
            widen(layout.bottom, ends);
        }
        else if (layout.IsPinnedToTop() || layout.IsPinnedToBottom())
        {
            layout.top = layout.IsPinnedToTop() ? -ends : ends;
            layout.bottom += ends;
        }
        return layout;
    }

    bool IsReadable(const void* address)
    {
        constexpr std::size_t checkedBytes = 0x90;
        MEMORY_BASIC_INFORMATION region{};
        if (!VirtualQuery(address, &region, sizeof(region)) || region.State != MEM_COMMIT)
            return false;
        const auto end = static_cast<const std::uint8_t*>(region.BaseAddress) + region.RegionSize;
        const bool isBlocked = (region.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0;
        return !isBlocked && static_cast<const std::uint8_t*>(address) + checkedBytes <= end;
    }

    bool IsMarkerWindow(void* widget)
    {
        static const std::uint32_t markerWindow = Names::Make(L"BP_HotspotWindow_C");
        return ClassNameOf(widget) == markerWindow;
    }

    void* FirstChildOf(void* panel)
    {
        constexpr std::size_t panelSlots = 0x168;
        const auto slots = panel ? Field<void**>(panel, panelSlots) : nullptr;
        const int count = panel ? Field<int>(panel, panelSlots + sizeof(void*)) : 0;
        return slots && count > 0 && slots[0] ? ContentOf(slots[0]) : nullptr;
    }

    bool IsCornerWindow(void* widget)
    {
        static const std::set<std::uint32_t> windows{
            Names::Make(L"BP_InventoryWindow_C"), Names::Make(L"BP_NotificationWindow_C"),
            Names::Make(L"BP_TutorialWindow_C"), Names::Make(L"BP_SavingWindow_C")
        };
        return windows.contains(ClassNameOf(widget));
    }

    void KeepMarkersInPlace(void* window)
    {
        constexpr std::size_t windowTree = 0x268;
        constexpr std::size_t treeRoot = 0x30;
        constexpr std::size_t widgetTranslation = 0x90;
        void* const tree = Field<void*>(window, windowTree);
        void* const markers = FirstChildOf(tree ? Field<void*>(tree, treeRoot) : nullptr);
        if (!markers)
            return;
        Field<Vector>(markers, widgetTranslation) = Margins();
        updateTransform(markers);
    }

    struct SlotIdentity
    {
        void* virtualTable;
        std::uint32_t objectIndex;
        void* widget;

        static SlotIdentity Of(void* slot)
        {
            constexpr std::size_t internalIndex = 0x0C;
            return { Field<void*>(slot, 0), Field<std::uint32_t>(slot, internalIndex), ContentOf(slot) };
        }

        bool operator==(const SlotIdentity&) const = default;

        bool StillAt(void* slot) const
        {
            return IsReadable(slot) && Of(slot) == *this && IsReadable(widget) && SlotOf(widget) == slot;
        }
    };

    std::map<void*, SlotIdentity> widenedSlots;
    std::map<void*, SlotIdentity> newWindows;

    void OnSynchronizeSlot(void* slot)
    {
        auto& layout = Field<CanvasLayout>(slot, slotLayout);
        void* const widget = ContentOf(slot);
        const bool hasMarkers = updateTransform && IsMarkerWindow(widget);
        const bool isCornerWindow = IsCornerWindow(widget);
        const bool isWide = hasMarkers || isCornerWindow || (Settings::fillMenus && IsBackground(widget));
        if ((hasMarkers || isCornerWindow) && !IsFullWidth(layout))
            newWindows.insert_or_assign(slot, SlotIdentity::Of(slot));
        if (!widget || !isWide || !IsFullWidth(layout) || !Resolution::Screen().IsValid() || !FillsWindow(ParentOf(slot)))
            return hook.call<void>(slot);
        widenedSlots.insert_or_assign(slot, SlotIdentity::Of(slot));
        const Temporary widened(layout, Widened(layout, isCornerWindow ? HudMargins() : Margins()));
        hook.call<void>(slot);
        if (hasMarkers)
            KeepMarkersInPlace(widget);
    }

    void WidenNewWindows()
    {
        if (newWindows.empty())
            return;
        const auto windows = std::exchange(newWindows, {});
        for (const auto& [slot, identity] : windows)
            if (identity.StillAt(slot))
                OnSynchronizeSlot(slot);
    }

    void RefreshAll()
    {
        const auto previous = std::exchange(widenedSlots, {});
        for (const auto& [slot, identity] : previous)
            if (identity.StillAt(slot))
                OnSynchronizeSlot(slot);
        SPDLOG_INFO("Menu backgrounds refreshed: {} of {}.", widenedSlots.size(), previous.size());
    }

    void FindUpdateTransform()
    {
        const Game::Pattern storeTranslation{ 0x48, 0x8B, 0xCF, 0x0F, 0x11, 0x87, 0x90, 0, 0, 0, 0xE8 };
        const auto matches = Game::FindInFirstSection(Game::code, storeTranslation);
        SPDLOG_INFO("Widget position function: {} found.", matches.size());
        if (matches.size() == 1)
            updateTransform =
                reinterpret_cast<void (*)(void*)>(Game::RipRelativeTarget(matches.front() + storeTranslation.size()));
    }

    bool Install()
    {
        const Game::Pattern readLayout{ 0x0F, 0x10, 0x41, 0x38, 0x48, 0x8B, 0xD9, 0x33, 0xFF, 0x48, 0x8B,
                                        0x89, 0x80, 0,    0,    0,    0x48, 0x85, 0xC9, 0x74 };
        const auto matches = Game::FindInFirstSection(Game::code, readLayout);
        std::uint8_t* const function = matches.size() == 1 ? Game::FunctionStart(matches.front()) : nullptr;
        SPDLOG_INFO("Canvas slot function: {} found.", matches.size());
        Names::Find();
        FindUpdateTransform();
        if (function && Names::construct)
            hook = safetyhook::create_inline(function, OnSynchronizeSlot, SafetyHookInline::StartDisabled);
        Resolution::onChanged = RefreshAll;
        Resolution::onFrame = WidenNewWindows;
        return hook && hook.enable();
    }
}

namespace Characters
{
    struct Vector
    {
        double x;
        double y;
        double z;
    };

    struct View
    {
        double x;
        double y;
        double z;
        double w;
        Vector position;

        Vector Forward() const
        {
            return { 1.0 - 2.0 * (y * y + z * z), 2.0 * (x * y + z * w), 2.0 * (x * z - y * w) };
        }
    };

    SafetyHookInline hook;

    bool IsOnScreen(const View& view, const Vector& position)
    {
        constexpr double bodyMargin = 0.1;
        const Vector way{ position.x - view.position.x, position.y - view.position.y, position.z - view.position.z };
        const Vector forward = view.Forward();
        const double distance = std::sqrt(way.x * way.x + way.y * way.y + way.z * way.z);
        const double ahead = way.x * forward.x + way.y * forward.y + way.z * forward.z;
        return ahead > 0.0 && ahead >= distance * (Camera::cosineToCorner - bodyMargin);
    }

    float OnRateCharacter(void* context, void* manager, void* character, const View* view)
    {
        constexpr std::size_t managerTime = 0x230;
        constexpr std::size_t characterPosition = 0xA0;
        constexpr std::size_t characterLastSeen = 0xB8;
        constexpr std::size_t characterIsVisible = 0xC4;
        if (Settings::keepPeopleActive && IsOnScreen(*view, Field<Vector>(character, characterPosition)))
        {
            Field<bool>(character, characterIsVisible) = true;
            Field<float>(character, characterLastSeen) = Field<float>(manager, managerTime);
        }
        return hook.call<float>(context, manager, character, view);
    }

    bool Install()
    {
        const Game::Pattern markVisible{ 0x41, 0xC6, 0x80, 0xC4, 0, 0, 0,    1,    0x8B, 0x82, 0x30,
                                         0x02, 0,    0,    0x41, 0x89, 0x80, 0xB8, 0,    0,    0 };
        const auto matches = Game::FindInFirstSection(Game::code, markVisible);
        std::uint8_t* const function = matches.size() == 1 ? Game::FunctionStart(matches.front()) : nullptr;
        SPDLOG_INFO("Character rating function: {} found.", matches.size());
        if (function)
            hook = safetyhook::create_inline(function, OnRateCharacter, SafetyHookInline::StartDisabled);
        return hook && hook.enable();
    }
}

namespace Objects
{
    SafetyHookMid hook;

    void OnMeasureDistanceToAim(SafetyHookContext& context)
    {
        constexpr std::uintptr_t horizontalDistance = 0xE8;
        if (Settings::fixAim)
            *reinterpret_cast<double*>(context.rsp + horizontalDistance) *= Resolution::Screen().Aspect() / originalAspect;
    }

    bool Install()
    {
        const Game::Pattern squareDistances{ 0xF2, 0x0F, 0x10, 0x84, 0x24, 0x08, 0x01, 0, 0,    0xF2, 0x0F, 0x59, 0x84, 0x24,
                                             0x08, 0x01, 0,    0,    0xF2, 0x0F, 0x10, 0x8C, 0x24, 0xE8, 0,    0,    0,
                                             0xF2, 0x0F, 0x59, 0x8C, 0x24, 0xE8, 0,    0,    0,    0xF2, 0x0F, 0x58, 0xC8 };
        const auto matches = Game::FindInFirstSection(Game::code, squareDistances);
        SPDLOG_INFO("Object selection: {} found.", matches.size());
        if (matches.size() == 1)
            hook = safetyhook::create_mid(matches.front(), OnMeasureDistanceToAim);
        return static_cast<bool>(hook);
    }
}

namespace Lens
{
    SafetyHookMid hook;

    void OnSetColorFringe(SafetyHookContext& context)
    {
        const float wideness = (std::max)(1.0f, Resolution::Screen().Aspect() / originalAspect);
        context.xmm12.f32[0] *= Settings::colorFringe / wideness;
    }

    bool Install()
    {
        const Game::Pattern spreadColors{ 0x45, 0x0F, 0x28, 0xEC, 0x48, 0x8D, 0x8D, Game::any, Game::any, Game::any, Game::any,
                                          0xF3, 0x44, 0x0F, 0x59, 0x2D, Game::any, Game::any, Game::any, Game::any,
                                          0xF3, 0x44, 0x0F, 0x59, 0x25, Game::any, Game::any, Game::any, Game::any,
                                          0xF3, 0x44, 0x0F, 0x59, 0xE9 };
        const auto matches = Game::FindInFirstSection(Game::code, spreadColors);
        SPDLOG_INFO("Color fringe: {} found.", matches.size());
        if (matches.size() == 1)
            hook = safetyhook::create_mid(matches.front(), OnSetColorFringe);
        return static_cast<bool>(hook);
    }
}

namespace Intro
{
    SafetyHookInline hook;

    void OnUpdateLogos(void* window, float, bool isPaused)
    {
        constexpr float longerThanAnyLogo = 1000.0f;
        hook.call<void>(window, longerThanAnyLogo, isPaused);
    }

    bool Install()
    {
        const Game::Pattern countDownLogo{
            0xF3, 0x0F, 0x10, 0x4C, 0x24, 0x48, 0x48, 0x8B, 0x4C, 0x24, 0x20, 0xE8, Game::any, Game::any, Game::any,
            Game::any, 0x48, 0x8B, 0x44, 0x24, 0x40, 0x48, 0x05, Game::any, Game::any, 0, 0, 0x48, 0x8B, 0xC8, 0xE8,
            Game::any, Game::any, Game::any, Game::any, 0x0F, 0x2E, 0x05, Game::any, Game::any, Game::any, Game::any,
            0x75, 0x0A, 0x48, 0x8B, 0x4C, 0x24, 0x40, 0xE8
        };
        const auto matches = Game::FindInFirstSection(Game::code, countDownLogo);
        std::uint8_t* const function = matches.size() == 1 ? Game::FunctionStart(matches.front()) : nullptr;
        SPDLOG_INFO("Logo function: {} found.", matches.size());
        if (function)
            hook = safetyhook::create_inline(function, OnUpdateLogos, SafetyHookInline::StartDisabled);
        return hook && hook.enable();
    }
}

DWORD WINAPI Setup(void*)
{
    Game::Load();
    const ULONGLONG start = GetTickCount64();
    if (Settings::skipIntro && !Intro::Install())
        SPDLOG_ERROR("Startup logos not found; they play as usual.");
    Resolution::FindVariable();
    if (!Camera::Install())
        MessageBoxA(nullptr, "Unsupported game version. See the log.", sFixName.c_str(), MB_OK | MB_ICONERROR);
    if (!Characters::Install())
        SPDLOG_ERROR("Character rating not found; people at the far sides may stand still.");
    if (!Objects::Install())
        SPDLOG_ERROR("Object selection not found; objects are chosen as on a 16:9 screen.");
    if (!Lens::Install())
        SPDLOG_ERROR("Color fringe not found; the sides of an ultrawide screen may look blurry.");
    if (!Backgrounds::Install())
        SPDLOG_ERROR("Interface layout not found; menu backgrounds and object markers stay 16:9.");
    SPDLOG_INFO("Setup took {} ms.", GetTickCount64() - start);
    Resolution::KeepCustomSize();
    return 0;
}

void OpenLog(const std::filesystem::path& file)
{
    try
    {
        spdlog::set_default_logger(spdlog::basic_logger_mt(sFixName, file.string(), true));
        spdlog::flush_on(spdlog::level::info);
        SPDLOG_INFO("{} {}", sFixName, sFixVersion);
    }
    catch (const spdlog::spdlog_ex& error)
    {
        OutputDebugStringA(error.what());
    }
}

std::filesystem::path PathOf(HMODULE module)
{
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(module, path, MAX_PATH);
    return path;
}

}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason != DLL_PROCESS_ATTACH)
        return TRUE;
    DisableThreadLibraryCalls(module);
    if (_wcsicmp(PathOf(nullptr).filename().c_str(), gameExecutable) != 0)
        return TRUE;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto folder = PathOf(module).parent_path();
    OpenLog(folder / (sFixName + ".log"));
    Settings::file = folder / (sFixName + ".ini");
    Settings::Read();
    if (const HANDLE thread = CreateThread(nullptr, 0, Setup, nullptr, 0, nullptr))
        CloseHandle(thread);
    return TRUE;
}
