#include "stdafx.h"
#include "version.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <functional>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <safetyhook.hpp>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/basic_file_sink.h>

static_assert(sizeof(void*) == 8, "Build for Windows x64.");

namespace
{
    constexpr const wchar_t* gameExecutable = L"1000xRESIST.exe";
    constexpr const wchar_t* unityWindowClass = L"UnityWndClass";
    constexpr const char* gameNamespace = "SunsetVisitor._1000xRESIST";
    constexpr const char* coreNamespace = "SunsetVisitor.Core";
    constexpr float gameAspect = 16.0f / 9.0f;

    using UnityObject = void*;
    using MethodInfo = void*;

    struct Vector2
    {
        float x;
        float y;

        bool operator==(const Vector2&) const = default;
    };

    struct Size
    {
        int width = 0;
        int height = 0;

        bool operator==(const Size&) const = default;

        bool IsValid() const
        {
            return width > 0 && height > 0;
        }

        float Aspect() const
        {
            return static_cast<float>(width) / static_cast<float>(height);
        }
    };

    HMODULE thisModule = nullptr;

    void ReportFailure(const char* message)
    {
        SPDLOG_ERROR("{}", message);
        MessageBoxA(nullptr, message, sFixName.c_str(), MB_OK | MB_ICONERROR);
    }

    std::optional<std::filesystem::path> ModulePath(HMODULE module)
    {
        wchar_t path[32768]{};
        const DWORD length = GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
        if (length == 0 || length >= std::size(path))
            return std::nullopt;
        return std::filesystem::path(path);
    }

    bool WaitUntil(const std::function<bool()>& condition)
    {
        constexpr DWORD pollMilliseconds = 5;
        constexpr int maxPolls = 12000;
        for (int poll = 0; poll < maxPolls; ++poll)
        {
            if (condition())
                return true;
            Sleep(pollMilliseconds);
        }
        return false;
    }

    template <typename Detour>
    bool InstallHook(SafetyHookInline& hook, void* target, Detour detour, const char* name)
    {
        if (!target)
        {
            SPDLOG_ERROR("{} not found.", name);
            return false;
        }
        auto created = SafetyHookInline::create(target, reinterpret_cast<void*>(detour), SafetyHookInline::StartDisabled);
        if (!created)
        {
            SPDLOG_ERROR("Cannot hook {}: error {}.", name, static_cast<int>(created.error().type));
            return false;
        }
        hook = std::move(*created);
        if (const auto enabled = hook.enable(); !enabled)
        {
            SPDLOG_ERROR("Cannot enable {} hook: error {}.", name, static_cast<int>(enabled.error().type));
            return false;
        }
        SPDLOG_INFO("Hooked {}.", name);
        return true;
    }

    template <typename T>
    T& FieldAt(void* object, std::size_t offset)
    {
        return *reinterpret_cast<T*>(static_cast<std::uint8_t*>(object) + offset);
    }
}

namespace Il2Cpp
{
    namespace
    {
        using Class = void*;
        using Handle = std::uintptr_t;

        HMODULE gameAssembly = nullptr;

        struct Exports
        {
            void* (*getDomain)();
            const void** (*getAssemblies)(const void* domain, std::size_t* count);
            const void* (*getImage)(const void* assembly);
            Class (*getClass)(const void* image, const char* space, const char* name);
            MethodInfo (*getMethod)(Class type, const char* name, int parameterCount);
            void* (*getField)(Class type, const char* name);
            std::size_t (*getFieldOffset)(void* field);
            void* (*resolveInternalCall)(const char* name);
            void* runtimeInvoke;
            Class (*getObjectClass)(UnityObject object);
            std::int32_t (*getValueSize)(Class type, std::uint32_t* alignment);
            const void* (*getClassType)(Class type);
            UnityObject (*getTypeObject)(const void* type);
            Handle (*newWeakHandle)(UnityObject object, bool trackResurrection);
            UnityObject (*getHandleTarget)(Handle handle);
            void (*freeHandle)(Handle handle);
        };
        Exports exports{};

        template <typename Function>
        bool LoadExport(Function& function, const char* name)
        {
            function = reinterpret_cast<Function>(GetProcAddress(gameAssembly, name));
            if (!function)
                SPDLOG_ERROR("{} is not exported.", name);
            return function != nullptr;
        }

        bool LoadExports()
        {
            return LoadExport(exports.getDomain, "il2cpp_domain_get") &&
                   LoadExport(exports.getAssemblies, "il2cpp_domain_get_assemblies") &&
                   LoadExport(exports.getImage, "il2cpp_assembly_get_image") &&
                   LoadExport(exports.getClass, "il2cpp_class_from_name") &&
                   LoadExport(exports.getMethod, "il2cpp_class_get_method_from_name") &&
                   LoadExport(exports.getField, "il2cpp_class_get_field_from_name") &&
                   LoadExport(exports.getFieldOffset, "il2cpp_field_get_offset") &&
                   LoadExport(exports.resolveInternalCall, "il2cpp_resolve_icall") &&
                   LoadExport(exports.runtimeInvoke, "il2cpp_runtime_invoke") &&
                   LoadExport(exports.getObjectClass, "il2cpp_object_get_class") &&
                   LoadExport(exports.getValueSize, "il2cpp_class_value_size") &&
                   LoadExport(exports.getClassType, "il2cpp_class_get_type") &&
                   LoadExport(exports.getTypeObject, "il2cpp_type_get_object") &&
                   LoadExport(exports.newWeakHandle, "il2cpp_gchandle_new_weakref") &&
                   LoadExport(exports.getHandleTarget, "il2cpp_gchandle_get_target") &&
                   LoadExport(exports.freeHandle, "il2cpp_gchandle_free");
        }

        void ReserveMemoryForHooks()
        {
            constexpr std::size_t reservedBytes = 0x10000;
            const auto target = reinterpret_cast<std::uint8_t*>(gameAssembly);
            if (!safetyhook::Allocator::global()->allocate_near({ target }, reservedBytes))
                SPDLOG_WARN("No free memory near GameAssembly.dll.");
        }

        bool WaitForGameAssembly()
        {
            return WaitUntil([] { return (gameAssembly = GetModuleHandleW(L"GameAssembly.dll")) != nullptr; });
        }

        template <typename Function>
        bool FindInternalCall(Function& function, const char* name)
        {
            function = reinterpret_cast<Function>(exports.resolveInternalCall(name));
            if (!function)
                SPDLOG_ERROR("{} not found.", name);
            return function != nullptr;
        }

        Class FindClass(const char* space, const char* name)
        {
            std::size_t count = 0;
            const void** const assemblies = exports.getAssemblies(exports.getDomain(), &count);
            for (std::size_t i = 0; assemblies && i < count; ++i)
            {
                const void* const image = exports.getImage(assemblies[i]);
                if (const Class found = image ? exports.getClass(image, space, name) : nullptr)
                    return found;
            }
            SPDLOG_ERROR("Class {}.{} not found.", space, name);
            return nullptr;
        }

        void* FindMethodCode(Class type, const char* name, int parameterCount)
        {
            const MethodInfo method = type ? exports.getMethod(type, name, parameterCount) : nullptr;
            return method ? *static_cast<void**>(method) : nullptr;
        }

        template <typename Function>
        bool FindMethod(Function& function, Class type, const char* name, int parameterCount)
        {
            function = reinterpret_cast<Function>(FindMethodCode(type, name, parameterCount));
            if (!function)
                SPDLOG_ERROR("Method {} not found.", name);
            return function != nullptr;
        }

        bool FindFieldOffset(std::size_t& offset, Class type, const char* name)
        {
            void* const field = type ? exports.getField(type, name) : nullptr;
            if (!field)
            {
                SPDLOG_ERROR("Field {} not found.", name);
                return false;
            }
            offset = exports.getFieldOffset(field);
            return true;
        }

        bool FindStructFieldOffset(std::size_t& offset, Class type, const char* name)
        {
            constexpr std::size_t boxedHeaderSize = 0x10;
            if (!FindFieldOffset(offset, type, name))
                return false;
            offset -= boxedHeaderSize;
            return true;
        }
    }
}

namespace Unity
{
    namespace
    {
        int (*getScreenWidth)() = nullptr;
        int (*getScreenHeight)() = nullptr;

        bool IsAlive(UnityObject object)
        {
            constexpr std::size_t nativeObjectOffset = 0x10;
            return object && FieldAt<void*>(object, nativeObjectOffset) != nullptr;
        }

        Size ScreenSize()
        {
            return { getScreenWidth(), getScreenHeight() };
        }

        float RelativeAspect()
        {
            const Size screen = ScreenSize();
            return screen.IsValid() ? screen.Aspect() / gameAspect : 1.0f;
        }

        bool ResolveCalls()
        {
            return Il2Cpp::FindInternalCall(getScreenWidth, "UnityEngine.Screen::get_width") &&
                   Il2Cpp::FindInternalCall(getScreenHeight, "UnityEngine.Screen::get_height");
        }
    }
}

namespace Config
{
    namespace
    {
        constexpr float maxEffectStrength = 2.0f;
        constexpr float maxSharpness = 3.0f;
        constexpr int gameDefault = -1;
        constexpr float minFovMultiplier = 0.5f;
        constexpr float maxFovMultiplier = 2.0f;
        constexpr float defaultMaxHudAspect = 21.0f / 9.0f;
        constexpr float unlimitedAspect = 1000.0f;
        constexpr int maxDimension = 16384;

        std::atomic<float> fovMultiplier = 1.0f;
        std::atomic<float> colorFringe = 1.0f;
        std::atomic<float> vignette = 1.0f;
        std::atomic<float> lensDistortion = 1.0f;
        std::atomic<float> depthOfField = 1.0f;
        std::atomic<float> bloom = 1.0f;
        std::atomic<float> filmGrain = 1.0f;
        std::atomic<float> sharpness = 0.0f;
        std::atomic<int> antiAliasing = gameDefault;
        std::atomic<float> maxHudAspect = defaultMaxHudAspect;
        std::atomic<bool> skipIntro = true;
        std::atomic<std::uint64_t> packedResolution = 0;
        std::filesystem::path iniPath;
        std::optional<std::filesystem::file_time_type> loadedWriteTime;

        bool RunningOnMacOS()
        {
            using GetHostVersion = void(CDECL*)(const char** systemName, const char** release);
            const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
            const auto getHostVersion = ntdll
                ? reinterpret_cast<GetHostVersion>(GetProcAddress(ntdll, "wine_get_host_version"))
                : nullptr;
            if (!getHostVersion)
                return false;
            const char* systemName = nullptr;
            const char* release = nullptr;
            getHostVersion(&systemName, &release);
            return systemName && std::strcmp(systemName, "Darwin") == 0;
        }

        std::string ReadText(const wchar_t* section, const wchar_t* key)
        {
            wchar_t wide[64]{};
            GetPrivateProfileStringW(section, key, L"", wide, static_cast<DWORD>(std::size(wide)), iniPath.c_str());
            std::string ascii;
            for (const wchar_t* character = wide; *character && *character < 0x80; ++character)
                ascii.push_back(static_cast<char>(*character));
            return ascii;
        }

        std::optional<float> ParseNumber(const std::string& text)
        {
            float value = 0.0f;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
            return parsed.ec == std::errc{} && std::isfinite(value) ? std::optional(value) : std::nullopt;
        }

        bool ReadBool(const wchar_t* section, const wchar_t* key, bool fallback)
        {
            const std::string text = ReadText(section, key);
            return text.empty() ? fallback : _stricmp(text.c_str(), "true") == 0 || text == "1";
        }

        float ReadNumber(const wchar_t* section, const wchar_t* key, float minimum, float maximum, float fallback)
        {
            const std::string text = ReadText(section, key);
            const float value = ParseNumber(text).value_or(fallback);
            if (value >= minimum && value <= maximum)
                return value;
            SPDLOG_WARN("{} must be {}-{}; using {}.", text, minimum, maximum, fallback);
            return fallback;
        }

        float ReadStrength(const wchar_t* key, float maximum = maxEffectStrength)
        {
            return ReadNumber(L"Picture", key, 0.0f, maximum, 1.0f);
        }

        int ReadAntiAliasing()
        {
            constexpr const char* names[]{ "off", "fxaa", "smaa", "taa" };
            const std::string text = ReadText(L"Picture", L"AntiAliasing");
            for (int mode = 0; mode < static_cast<int>(std::size(names)); ++mode)
                if (_stricmp(text.c_str(), names[mode]) == 0)
                    return mode;
            return gameDefault;
        }

        float ReadMaxHudAspect()
        {
            const std::string text = ReadText(L"HUD", L"MaxRatio");
            if (text == "0")
                return unlimitedAspect;
            const std::size_t separator = text.find(':');
            if (separator == std::string::npos)
                return defaultMaxHudAspect;
            const float width = ParseNumber(text.substr(0, separator)).value_or(0.0f);
            const float height = ParseNumber(text.substr(separator + 1)).value_or(0.0f);
            return width > 0.0f && height > 0.0f ? (std::max)(gameAspect, width / height) : defaultMaxHudAspect;
        }

        Size ReadResolution()
        {
            const Size size{ static_cast<int>(GetPrivateProfileIntW(L"Resolution", L"Width", 0, iniPath.c_str())),
                             static_cast<int>(GetPrivateProfileIntW(L"Resolution", L"Height", 0, iniPath.c_str())) };
            if (!size.IsValid() || size.width > maxDimension || size.height > maxDimension)
                return {};
            if (!RunningOnMacOS())
                return size;
            SPDLOG_INFO("macOS host: using the in-game resolution instead of {}x{}.", size.width, size.height);
            return {};
        }

        std::optional<Size> CustomResolution()
        {
            const std::uint64_t packed = packedResolution.load();
            const Size size{ static_cast<int>(packed & 0xFFFFFFFF), static_cast<int>(packed >> 32) };
            return size.IsValid() ? std::optional(size) : std::nullopt;
        }

        std::optional<std::filesystem::file_time_type> WriteTime()
        {
            std::error_code error;
            const auto time = std::filesystem::last_write_time(iniPath, error);
            return error ? std::nullopt : std::optional(time);
        }

        void Load()
        {
            loadedWriteTime = WriteTime();
            fovMultiplier = ReadNumber(L"FOV", L"Multiplier", minFovMultiplier, maxFovMultiplier, 1.0f);
            colorFringe = ReadStrength(L"ColorFringe");
            vignette = ReadStrength(L"Vignette", 1.0f);
            lensDistortion = ReadStrength(L"LensDistortion", 1.0f);
            bloom = ReadStrength(L"Bloom");
            filmGrain = ReadStrength(L"FilmGrain");
            depthOfField = ReadBool(L"Picture", L"DepthOfField", true) ? 1.0f : 0.0f;
            sharpness = ReadNumber(L"Picture", L"Sharpness", 0.0f, maxSharpness, 0.0f);
            antiAliasing = ReadAntiAliasing();
            maxHudAspect = ReadMaxHudAspect();
            skipIntro = ReadBool(L"Intro", L"Skip", true);
            const Size size = ReadResolution();
            packedResolution = static_cast<std::uint32_t>(size.width) |
                               (static_cast<std::uint64_t>(static_cast<std::uint32_t>(size.height)) << 32);
            SPDLOG_INFO("Resolution={}x{} (0 = in-game), FOV Multiplier={:.3f}, HUD MaxRatio={:.3f}, Skip intro={}.",
                        size.width, size.height, fovMultiplier.load(), maxHudAspect.load(), skipIntro.load());
            SPDLOG_INFO("ColorFringe={:.2f}, Vignette={:.2f}, LensDistortion={:.2f}, DepthOfField={}, Bloom={:.2f}, "
                        "FilmGrain={:.2f}, AntiAliasing={}, Sharpness={:.2f}.",
                        colorFringe.load(), vignette.load(), lensDistortion.load(), depthOfField.load() != 0.0f,
                        bloom.load(), filmGrain.load(), antiAliasing.load(), sharpness.load());
        }

        bool ReloadChangesResolution()
        {
            constexpr ULONGLONG checkIntervalMilliseconds = 1000;
            static ULONGLONG nextCheck = 0;
            const ULONGLONG now = GetTickCount64();
            if (now < nextCheck)
                return false;
            nextCheck = now + checkIntervalMilliseconds;
            const auto time = WriteTime();
            if (!time || time == loadedWriteTime)
                return false;
            SPDLOG_INFO("{}.ini changed.", sFixName);
            const std::uint64_t previousResolution = packedResolution;
            Load();
            return packedResolution != previousResolution;
        }
    }
}

namespace Window
{
    namespace
    {
        BOOL CALLBACK StoreIfGameWindow(HWND window, LPARAM result)
        {
            DWORD processId = 0;
            GetWindowThreadProcessId(window, &processId);
            const bool isTopLevel = IsWindowVisible(window) && !GetWindow(window, GW_OWNER);
            if (processId != GetCurrentProcessId() || !isTopLevel)
                return TRUE;
            wchar_t className[64]{};
            if (!GetClassNameW(window, className, static_cast<int>(std::size(className))) ||
                std::wcscmp(className, unityWindowClass) != 0)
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

        RECT MonitorArea(HWND window)
        {
            const HMONITOR monitor = window ? MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)
                                            : MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
            MONITORINFO info{ sizeof(info) };
            return GetMonitorInfoW(monitor, &info) ? info.rcMonitor : RECT{};
        }

        Size ShrinkToFit(Size size, const RECT& bounds)
        {
            const float scale = (std::min)({ 1.0f, static_cast<float>(bounds.right - bounds.left) / size.width,
                                             static_cast<float>(bounds.bottom - bounds.top) / size.height });
            return { (std::max)(1, static_cast<int>(std::lround(size.width * scale))),
                     (std::max)(1, static_cast<int>(std::lround(size.height * scale))) };
        }

        std::optional<Size> CustomSize()
        {
            const auto custom = Config::CustomResolution();
            const RECT monitor = MonitorArea(Find());
            if (!custom || IsRectEmpty(&monitor))
                return custom;
            return ShrinkToFit(*custom, monitor);
        }

        Size FitToScreenShape(Size size)
        {
            const RECT monitor = MonitorArea(Find());
            if (IsRectEmpty(&monitor))
                return size;
            const Size screen{ monitor.right - monitor.left, monitor.bottom - monitor.top };
            return { static_cast<int>(std::lround(size.height * screen.Aspect())), size.height };
        }

        void MakeBorderless(HWND window, Size size)
        {
            constexpr LONG_PTR frameStyles = WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
            const RECT monitor = MonitorArea(window);
            const int left = (monitor.left + monitor.right - size.width) / 2;
            const int top = (monitor.top + monitor.bottom - size.height) / 2;
            const RECT wanted{ left, top, left + size.width, top + size.height };
            RECT current{};
            GetWindowRect(window, &current);
            const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
            const bool hasFrame = (style & frameStyles) != 0;
            if (!hasFrame && EqualRect(&current, &wanted))
                return;
            if (hasFrame)
                SetWindowLongPtrW(window, GWL_STYLE, (style & ~frameStyles) | WS_POPUP);
            SetWindowPos(window, nullptr, left, top, size.width, size.height,
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
            SPDLOG_INFO("Borderless window {}x{} at {},{}.", size.width, size.height, left, top);
        }

        void KeepBorderlessForever()
        {
            constexpr DWORD checkIntervalMilliseconds = 250;
            for (;; Sleep(checkIntervalMilliseconds))
            {
                const HWND window = Find();
                const auto size = CustomSize();
                if (window && size && !IsIconic(window))
                    MakeBorderless(window, *size);
            }
        }
    }
}

namespace Resolution
{
    namespace
    {
        using Settings = std::vector<std::uint8_t>;

        SafetyHookInline applyHook;
        std::size_t settingsSize = 0;
        std::size_t fullscreenOffset = 0;
        std::size_t resolutionOffset = 0;
        Settings lastSettings;

        void OnApply(void* settings, float, MethodInfo method)
        {
            constexpr float keepAspect = 0.0f;
            const auto bytes = static_cast<const std::uint8_t*>(settings);
            Settings wanted(bytes, bytes + settingsSize);
            lastSettings = wanted;
            Size& resolution = FieldAt<Size>(wanted.data(), resolutionOffset);
            const Size requested = resolution;
            bool& isFullscreen = FieldAt<bool>(wanted.data(), fullscreenOffset);
            if (const auto custom = Window::CustomSize())
            {
                resolution = *custom;
                isFullscreen = false;
            }
            else if (isFullscreen)
            {
                resolution = Window::FitToScreenShape(requested);
            }
            applyHook.unsafe_call<void>(wanted.data(), keepAspect, method);
            SPDLOG_INFO("Resolution {}x{} -> {}x{}, full screen={}.", requested.width, requested.height,
                        resolution.width, resolution.height, isFullscreen);
        }

        void Reapply()
        {
            if (lastSettings.empty())
                return;
            Settings settings = lastSettings;
            OnApply(settings.data(), 0.0f, nullptr);
        }

        bool Install()
        {
            const auto settings = Il2Cpp::FindClass(coreNamespace, "GraphicsSettings");
            settingsSize = settings ? Il2Cpp::exports.getValueSize(settings, nullptr) : 0;
            return Il2Cpp::FindStructFieldOffset(fullscreenOffset, settings, "Fullscreen") &&
                   Il2Cpp::FindStructFieldOffset(resolutionOffset, settings, "Resolution") &&
                   InstallHook(applyHook, Il2Cpp::FindMethodCode(settings, "Apply", 1), OnApply, "GraphicsSettings.Apply");
        }
    }
}

namespace View
{
    namespace
    {
        struct AppliedView
        {
            float original = 0.0f;
            float applied = 0.0f;
        };

        SafetyHookInline pushStateHook;
        SafetyHookInline snapshotLensHook;
        UnityObject (*getOutputCamera)(UnityObject brain, MethodInfo) = nullptr;
        float (*getFieldOfView)(UnityObject camera, MethodInfo) = nullptr;
        void (*setFieldOfView)(UnityObject camera, float degrees, MethodInfo) = nullptr;
        void (*setAspect)(UnityObject camera, float aspect, MethodInfo) = nullptr;
        void (*resetAspect)(UnityObject camera, MethodInfo) = nullptr;
        bool (*mainCameraExists)(MethodInfo) = nullptr;
        UnityObject (*getMainCamera)(MethodInfo) = nullptr;
        UnityObject (*getTimeShiftMaskCamera)(MethodInfo) = nullptr;
        std::size_t sensorSizeOffset = 0;
        std::size_t isPhysicalOffset = 0;
        std::unordered_map<UnityObject, AppliedView> appliedViews;

        float Widen(float verticalDegrees, float multiplier)
        {
            constexpr float degreesToRadians = std::numbers::pi_v<float> / 180.0f;
            const float halfTangent = std::tan(verticalDegrees * 0.5f * degreesToRadians) * multiplier;
            return 2.0f * std::atan(halfTangent) / degreesToRadians;
        }

        void MatchTimeShiftMask()
        {
            const UnityObject mask = mainCameraExists(nullptr) ? getTimeShiftMaskCamera(nullptr) : nullptr;
            if (Unity::IsAlive(mask))
                setAspect(mask, Unity::ScreenSize().Aspect(), nullptr);
        }

        void OnPushState(UnityObject brain, void* state, MethodInfo method)
        {
            const UnityObject camera = getOutputCamera(brain, nullptr);
            if (!Unity::IsAlive(camera))
            {
                pushStateHook.unsafe_call<void>(brain, state, method);
                return;
            }
            AppliedView& view = appliedViews[camera];
            if (getFieldOfView(camera, nullptr) == view.applied)
                setFieldOfView(camera, view.original, nullptr);
            pushStateHook.unsafe_call<void>(brain, state, method);
            const float keepWidth = (std::max)(1.0f, 1.0f / Unity::RelativeAspect());
            view.original = getFieldOfView(camera, nullptr);
            setFieldOfView(camera, Widen(view.original, keepWidth * Config::fovMultiplier), nullptr);
            view.applied = getFieldOfView(camera, nullptr);
            MatchTimeShiftMask();
        }

        void OnSnapshotLens(void* lens, UnityObject camera, MethodInfo method)
        {
            snapshotLensHook.unsafe_call<void>(lens, camera, method);
            if (!FieldAt<bool>(lens, isPhysicalOffset))
                FieldAt<Vector2>(lens, sensorSizeOffset) = { gameAspect, 1.0f };
        }

        class ScopedGameView
        {
        public:
            explicit ScopedGameView(float multiplier)
            {
                const UnityObject main = mainCameraExists(nullptr) ? getMainCamera(nullptr) : nullptr;
                const auto view = Unity::IsAlive(main) ? appliedViews.find(main) : appliedViews.end();
                if (view == appliedViews.end() || getFieldOfView(main, nullptr) != view->second.applied)
                    return;
                camera = main;
                applied = view->second.applied;
                setFieldOfView(camera, Widen(view->second.original, multiplier), nullptr);
                setAspect(camera, gameAspect, nullptr);
            }

            ~ScopedGameView()
            {
                if (!Unity::IsAlive(camera))
                    return;
                setFieldOfView(camera, applied, nullptr);
                resetAspect(camera, nullptr);
            }

            ScopedGameView(const ScopedGameView&) = delete;
            ScopedGameView& operator=(const ScopedGameView&) = delete;

        private:
            UnityObject camera = nullptr;
            float applied = 0.0f;
        };

        bool Install()
        {
            const auto camera = Il2Cpp::FindClass("UnityEngine", "Camera");
            const auto brain = Il2Cpp::FindClass("Cinemachine", "CinemachineBrain");
            const auto lens = Il2Cpp::FindClass("Cinemachine", "LensSettings");
            const auto mainCamera = Il2Cpp::FindClass(gameNamespace, "MainCamera");
            return Il2Cpp::FindMethod(getFieldOfView, camera, "get_fieldOfView", 0) &&
                   Il2Cpp::FindMethod(setFieldOfView, camera, "set_fieldOfView", 1) &&
                   Il2Cpp::FindMethod(setAspect, camera, "set_aspect", 1) &&
                   Il2Cpp::FindMethod(resetAspect, camera, "ResetAspect", 0) &&
                   Il2Cpp::FindMethod(getOutputCamera, brain, "get_OutputCamera", 0) &&
                   Il2Cpp::FindMethod(mainCameraExists, mainCamera, "get_Exists", 0) &&
                   Il2Cpp::FindMethod(getMainCamera, mainCamera, "get_Camera", 0) &&
                   Il2Cpp::FindMethod(getTimeShiftMaskCamera, mainCamera, "get_WatcherEffectsCamera", 0) &&
                   Il2Cpp::FindStructFieldOffset(sensorSizeOffset, lens, "<SensorSize>k__BackingField") &&
                   Il2Cpp::FindStructFieldOffset(isPhysicalOffset, lens, "<IsPhysicalCamera>k__BackingField") &&
                   InstallHook(pushStateHook, Il2Cpp::FindMethodCode(brain, "PushStateToUnityCamera", 1), OnPushState,
                               "CinemachineBrain.PushStateToUnityCamera") &&
                   InstallHook(snapshotLensHook, Il2Cpp::FindMethodCode(lens, "SnapshotCameraReadOnlyProperties", 1),
                               OnSnapshotLens, "LensSettings.SnapshotCameraReadOnlyProperties");
        }
    }
}

namespace WorldInterface
{
    namespace
    {
        constexpr Vector2 gameCanvasSize{ 1920.0f, 1080.0f };

        SafetyHookInline canvasSizeHook;
        SafetyHookInline subtitleHook;
        SafetyHookInline responseHook;
        SafetyHookInline responseSetupHook;
        SafetyHookInline taskListHook;
        SafetyHookInline cameraCopyHook;
        SafetyHookInline compassIconHook;
        int gameCanvasUsers = 0;
        bool placesDialogue = false;

        class ScopedGameCanvas
        {
        public:
            ScopedGameCanvas()
            {
                ++gameCanvasUsers;
            }

            ~ScopedGameCanvas()
            {
                --gameCanvasUsers;
            }

            ScopedGameCanvas(const ScopedGameCanvas&) = delete;
            ScopedGameCanvas& operator=(const ScopedGameCanvas&) = delete;

        private:
            View::ScopedGameView view{ Config::fovMultiplier };
        };

        std::unique_ptr<ScopedGameCanvas> GameCanvasForDialogue()
        {
            return placesDialogue ? std::make_unique<ScopedGameCanvas>() : nullptr;
        }

        Vector2 OnGetCanvasSize(MethodInfo method)
        {
            return gameCanvasUsers > 0 ? gameCanvasSize : canvasSizeHook.unsafe_call<Vector2>(method);
        }

        void OnPlaceSubtitle(UnityObject controller, MethodInfo method)
        {
            const auto canvas = GameCanvasForDialogue();
            subtitleHook.unsafe_call<void>(controller, method);
        }

        void OnUpdateResponses(UnityObject menu, MethodInfo method)
        {
            const auto canvas = GameCanvasForDialogue();
            responseHook.unsafe_call<void>(menu, method);
        }

        void OnSetUpResponses(UnityObject switcher, int count, std::uint64_t isEditorPreview, MethodInfo method)
        {
            const auto canvas = GameCanvasForDialogue();
            responseSetupHook.unsafe_call<void>(switcher, count, isEditorPreview, method);
        }

        void OnPlaceTaskList(UnityObject positioner, MethodInfo method)
        {
            const ScopedGameCanvas canvas;
            taskListHook.unsafe_call<void>(positioner, method);
        }

        void OnCopyMainCamera(UnityObject matcher, MethodInfo method)
        {
            constexpr float originalView = 1.0f;
            const View::ScopedGameView view{ originalView };
            cameraCopyHook.unsafe_call<void>(matcher, method);
        }

        void OnPlaceCompassIcon(UnityObject icon, float canvasX, MethodInfo method)
        {
            const float sideWidth = (canvasSizeHook.unsafe_call<Vector2>(nullptr).x - gameCanvasSize.x) / 2.0f;
            compassIconHook.unsafe_call<void>(icon, canvasX - sideWidth, method);
        }

        template <typename Detour>
        bool HookGameMethod(SafetyHookInline& hook, const char* type, const char* method, int parameters, Detour detour)
        {
            return InstallHook(hook, Il2Cpp::FindMethodCode(Il2Cpp::FindClass(gameNamespace, type), method, parameters),
                               detour, (std::string(type) + "." + method).c_str());
        }

        void Install()
        {
            const auto rootCanvas = Il2Cpp::FindClass(coreNamespace, "RootCanvas");
            const bool knowsCanvasSize = InstallHook(canvasSizeHook, Il2Cpp::FindMethodCode(rootCanvas, "get_Size", 0),
                                                     OnGetCanvasSize, "RootCanvas.get_Size");
            placesDialogue =
                knowsCanvasSize &&
                HookGameMethod(subtitleHook, "FloatingSubtitleFitController", "LateUpdate", 0, OnPlaceSubtitle) &&
                HookGameMethod(responseHook, "FloatingResponseMenu", "Update", 0, OnUpdateResponses) &&
                HookGameMethod(responseSetupHook, "FloatingResponseMenuSwitcher", "Setup", 2, OnSetUpResponses);
            if (!placesDialogue)
                SPDLOG_WARN("Dialogue placement is off for this game version.");
            if (!HookGameMethod(taskListHook, "TaskListPositioner", "Update", 0, OnPlaceTaskList))
                SPDLOG_WARN("Task list placement is off for this game version.");
            if (!HookGameMethod(cameraCopyHook, "MainCameraCinemachineMatcher", "LateUpdate", 0, OnCopyMainCamera))
                SPDLOG_WARN("Copied cameras may look too wide in this game version.");
            if (!knowsCanvasSize ||
                !HookGameMethod(compassIconHook, "WaypointIconCompass", "SetAnchoredX", 1, OnPlaceCompassIcon))
                SPDLOG_WARN("Compass icon placement is off for this game version.");
        }
    }
}

namespace PictureEffects
{
    namespace
    {
        constexpr const char* postProcessing = "UnityEngine.Rendering.PostProcessing";

        struct Effect
        {
            const char* name;
            const char* strengthName;
            const std::atomic<float>* strength;
            bool isLimitedOnWideScreens = false;
            Il2Cpp::Class type = nullptr;
            std::size_t strengthOffset = 0;
            SafetyHookInline enabledHook{};
            SafetyHookInline renderHook{};
        };

        Effect effects[]{
            { "ChromaticAberration", "intensity", &Config::colorFringe, true },
            { "Vignette", "intensity", &Config::vignette },
            { "LensDistortion", "intensity", &Config::lensDistortion },
            { "Bloom", "intensity", &Config::bloom },
            { "Grain", "intensity", &Config::filmGrain },
            { "DepthOfField", nullptr, &Config::depthOfField }
        };
        std::size_t settingsOffset = 0;
        std::size_t valueOffset = 0;

        bool IsTurnedOff(UnityObject settings)
        {
            const auto type = Il2Cpp::exports.getObjectClass(settings);
            return std::ranges::any_of(effects, [type](const Effect& effect) {
                return effect.type == type && *effect.strength == 0.0f;
            });
        }

        template <std::size_t Index>
        bool OnIsEnabled(UnityObject settings, UnityObject context, MethodInfo method)
        {
            return !IsTurnedOff(settings) && effects[Index].enabledHook.unsafe_call<bool>(settings, context, method);
        }

        template <std::size_t Index>
        void OnRender(UnityObject renderer, UnityObject context, MethodInfo method)
        {
            Effect& effect = effects[Index];
            const UnityObject settings = FieldAt<UnityObject>(renderer, settingsOffset);
            const UnityObject parameter = settings ? FieldAt<UnityObject>(settings, effect.strengthOffset) : nullptr;
            if (!parameter)
            {
                effect.renderHook.unsafe_call<void>(renderer, context, method);
                return;
            }
            float& strength = FieldAt<float>(parameter, valueOffset);
            const float original = strength;
            const float wideScreenLimit = effect.isLimitedOnWideScreens ? (std::min)(1.0f, 1.0f / Unity::RelativeAspect()) : 1.0f;
            strength *= *effect.strength * wideScreenLimit;
            effect.renderHook.unsafe_call<void>(renderer, context, method);
            strength = original;
        }

        bool IsAlreadyHooked(void* code)
        {
            return std::ranges::any_of(effects, [code](const Effect& effect) {
                return effect.enabledHook && effect.enabledHook.target() == code;
            });
        }

        template <std::size_t Index>
        void InstallEffect()
        {
            Effect& effect = effects[Index];
            const std::string name = effect.name;
            effect.type = Il2Cpp::FindClass(postProcessing, effect.name);
            void* const isEnabled = Il2Cpp::FindMethodCode(effect.type, "IsEnabledAndSupported", 1);
            bool isInstalled = IsAlreadyHooked(isEnabled) ||
                               InstallHook(effect.enabledHook, isEnabled, OnIsEnabled<Index>, (name + ".IsEnabledAndSupported").c_str());
            if (effect.strengthName)
            {
                const auto renderer = Il2Cpp::FindClass(postProcessing, (name + "Renderer").c_str());
                isInstalled = isInstalled && Il2Cpp::FindFieldOffset(settingsOffset, renderer, "<settings>k__BackingField") &&
                              Il2Cpp::FindFieldOffset(effect.strengthOffset, effect.type, effect.strengthName) &&
                              InstallHook(effect.renderHook, Il2Cpp::FindMethodCode(renderer, "Render", 1), OnRender<Index>,
                                          (name + "Renderer.Render").c_str());
            }
            if (!isInstalled)
                SPDLOG_WARN("{} option is off for this game version.", name);
        }

        void Install()
        {
            if (!Il2Cpp::FindFieldOffset(valueOffset, Il2Cpp::FindClass(postProcessing, "FloatParameter"), "value"))
                return;
            [&]<std::size_t... Index>(std::index_sequence<Index...>) {
                (InstallEffect<Index>(), ...);
            }(std::make_index_sequence<std::size(effects)>{});
        }
    }
}

namespace AntiAliasing
{
    namespace
    {
        enum class Mode : int
        {
            None = 0,
            Temporal = 3
        };

        struct Original
        {
            Mode mode;
            float sharpness;
            float jitterSpread;
        };

        SafetyHookInline preCullHook;
        std::size_t modeOffset = 0;
        std::size_t temporalOffset = 0;
        std::size_t sharpnessOffset = 0;
        std::size_t jitterSpreadOffset = 0;
        std::unordered_map<UnityObject, Original> originals;

        constexpr float fullJitterSpread = 0.75f;

        void OnPreCull(UnityObject layer, MethodInfo method)
        {
            Mode& mode = FieldAt<Mode>(layer, modeOffset);
            const UnityObject temporal = FieldAt<UnityObject>(layer, temporalOffset);
            if (!temporal)
            {
                preCullHook.unsafe_call<void>(layer, method);
                return;
            }
            float& sharpness = FieldAt<float>(temporal, sharpnessOffset);
            float& jitterSpread = FieldAt<float>(temporal, jitterSpreadOffset);
            const Original& original = originals.try_emplace(layer, Original{ mode, sharpness, jitterSpread }).first->second;
            if (original.mode != Mode::None)
            {
                const int wanted = Config::antiAliasing;
                mode = wanted == Config::gameDefault ? original.mode : static_cast<Mode>(wanted);
                sharpness = original.sharpness + Config::sharpness;
                jitterSpread = mode == Mode::Temporal && wanted != Config::gameDefault ? fullJitterSpread : original.jitterSpread;
            }
            preCullHook.unsafe_call<void>(layer, method);
        }

        bool Install()
        {
            const auto layer = Il2Cpp::FindClass(PictureEffects::postProcessing, "PostProcessLayer");
            const auto temporal = Il2Cpp::FindClass(PictureEffects::postProcessing, "TemporalAntialiasing");
            return Il2Cpp::FindFieldOffset(modeOffset, layer, "antialiasingMode") &&
                   Il2Cpp::FindFieldOffset(temporalOffset, layer, "temporalAntialiasing") &&
                   Il2Cpp::FindFieldOffset(sharpnessOffset, temporal, "sharpness") &&
                   Il2Cpp::FindFieldOffset(jitterSpreadOffset, temporal, "jitterSpread") &&
                   InstallHook(preCullHook, Il2Cpp::FindMethodCode(layer, "OnPreCull", 0), OnPreCull, "PostProcessLayer.OnPreCull");
        }
    }
}

namespace Layout
{
    namespace
    {
        enum class Area
        {
            GameFrame,
            GameWidth,
            HudWidth
        };

        struct Anchors
        {
            Vector2 min;
            Vector2 max;

            bool operator==(const Anchors&) const = default;
        };

        enum class Method
        {
            Contents,
            Whole,
            WholeClipped,
            Dialogue
        };

        struct Panel
        {
            const char* name;
            Area area;
            Method method = Method::Contents;
        };

        struct Element
        {
            Il2Cpp::Handle handle;
            Anchors original;
            Area area;
        };

        constexpr Anchors fullScreen{ { 0.0f, 0.0f }, { 1.0f, 1.0f } };
        constexpr Panel panels[]{
            { "PauseMenu", Area::GameFrame },
            { "MainMenu", Area::GameFrame },
            { "EndChapterMenu", Area::GameFrame },
            { "LoadingPanel", Area::GameWidth },
            { "TimelineHUD", Area::HudWidth },
            { "TutorialPanel", Area::HudWidth, Method::WholeClipped },
            { "TaskNotificationPanel", Area::HudWidth, Method::WholeClipped },
            { "DialoguePanel_ScreenspaceFloating_Glass", Area::GameFrame, Method::Dialogue },
            { "FullscreenVideoImage", Area::GameFrame, Method::Whole }
        };

        UnityObject (*getTransform)(UnityObject component, MethodInfo) = nullptr;
        UnityObject (*getGameObject)(UnityObject component, MethodInfo) = nullptr;
        UnityObject (*addComponent)(UnityObject gameObject, UnityObject type, MethodInfo) = nullptr;
        UnityObject (*getComponent)(UnityObject component, UnityObject type, MethodInfo) = nullptr;
        UnityObject (*getChild)(UnityObject transform, int index, MethodInfo) = nullptr;
        int (*getChildCount)(UnityObject transform, MethodInfo) = nullptr;
        UnityObject (*getName)(UnityObject object, MethodInfo) = nullptr;
        Vector2 (*getAnchorMin)(UnityObject transform, MethodInfo) = nullptr;
        Vector2 (*getAnchorMax)(UnityObject transform, MethodInfo) = nullptr;
        Vector2 (*getSizeDelta)(UnityObject transform, MethodInfo) = nullptr;
        void (*setAnchorMin)(UnityObject transform, Vector2 value, MethodInfo) = nullptr;
        void (*setAnchorMax)(UnityObject transform, Vector2 value, MethodInfo) = nullptr;
        void (*setMaskable)(UnityObject graphic, bool value, MethodInfo) = nullptr;
        void (*recalculateClipping)(UnityObject graphic, MethodInfo) = nullptr;
        Il2Cpp::Class rectTransformType = nullptr;
        Il2Cpp::Class graphicType = nullptr;
        Il2Cpp::Class clipType = nullptr;
        Il2Cpp::Class maskableType = nullptr;

        SafetyHookInline scaleHook;
        std::size_t screenMatchModeOffset = 0;
        std::unordered_map<UnityObject, Il2Cpp::Handle> knownCanvases;
        std::vector<Element> elements;
        Size appliedScreen;
        float appliedMaxHudAspect = 0.0f;

        bool NameIs(UnityObject object, const char* expected)
        {
            constexpr std::size_t lengthOffset = 0x10;
            constexpr std::size_t charactersOffset = 0x14;
            const UnityObject name = getName(object, nullptr);
            const std::size_t length = std::strlen(expected);
            if (!name || FieldAt<int>(name, lengthOffset) != static_cast<int>(length))
                return false;
            return std::equal(expected, expected + length, &FieldAt<char16_t>(name, charactersOffset),
                              [](char left, char16_t right) { return static_cast<char16_t>(left) == right; });
        }

        UnityObject TypeObject(Il2Cpp::Class type)
        {
            return Il2Cpp::exports.getTypeObject(Il2Cpp::exports.getClassType(type));
        }

        bool HasComponent(UnityObject transform, Il2Cpp::Class type)
        {
            return Unity::IsAlive(getComponent(transform, TypeObject(type), nullptr));
        }

        Anchors GetAnchors(UnityObject transform)
        {
            return { getAnchorMin(transform, nullptr), getAnchorMax(transform, nullptr) };
        }

        bool FillsParent(UnityObject transform)
        {
            return GetAnchors(transform) == fullScreen && getSizeDelta(transform, nullptr) == Vector2{ 0.0f, 0.0f };
        }

        template <typename Action>
        void ForEachChild(UnityObject transform, Action action)
        {
            const int count = getChildCount(transform, nullptr);
            for (int i = 0; i < count; ++i)
            {
                const UnityObject child = getChild(transform, i, nullptr);
                if (HasComponent(child, rectTransformType))
                    action(child);
            }
        }

        void AddElement(UnityObject transform, Area area)
        {
            elements.push_back({ Il2Cpp::exports.newWeakHandle(transform, false), GetAnchors(transform), area });
        }

        void AddContents(UnityObject transform, Area area)
        {
            if (!FillsParent(transform))
                AddElement(transform, area);
            else if (!HasComponent(transform, graphicType))
                ForEachChild(transform, [area](UnityObject child) { AddContents(child, area); });
        }

        void MakeClippable(UnityObject transform)
        {
            const UnityObject graphic = getComponent(transform, TypeObject(maskableType), nullptr);
            if (Unity::IsAlive(graphic))
            {
                setMaskable(graphic, true, nullptr);
                recalculateClipping(graphic, nullptr);
            }
            ForEachChild(transform, MakeClippable);
        }

        void AddPanel(UnityObject transform, const Panel& panel)
        {
            if (panel.method == Method::Contents)
            {
                AddContents(transform, panel.area);
                return;
            }
            AddElement(transform, panel.area);
            if (panel.method != Method::WholeClipped || HasComponent(transform, clipType))
                return;
            addComponent(getGameObject(transform, nullptr), TypeObject(clipType), nullptr);
            MakeClippable(transform);
        }

        void FindPanels(UnityObject transform, int remainingDepth)
        {
            for (const Panel& panel : panels)
            {
                if (!NameIs(transform, panel.name))
                    continue;
                const bool isDialogue = panel.method == Method::Dialogue;
                if (!isDialogue || WorldInterface::placesDialogue)
                    AddPanel(transform, panel);
                return;
            }
            if (remainingDepth > 0)
                ForEachChild(transform, [=](UnityObject child) { FindPanels(child, remainingDepth - 1); });
        }

        void AddCanvas(UnityObject canvas)
        {
            constexpr int panelDepth = 4;
            const std::size_t knownElements = elements.size();
            FindPanels(canvas, panelDepth);
            const bool belongsToLevel = elements.size() == knownElements;
            if (belongsToLevel)
                ForEachChild(canvas, [](UnityObject child) { AddContents(child, Area::GameWidth); });
        }

        Vector2 UsedPart(Area area)
        {
            const float relative = Unity::RelativeAspect();
            const float gameWidth = (std::min)(1.0f, 1.0f / relative);
            switch (area)
            {
            case Area::GameFrame:
                return { gameWidth, (std::min)(1.0f, relative) };
            case Area::HudWidth:
                return { (std::min)(1.0f, gameWidth * Config::maxHudAspect / gameAspect), 1.0f };
            default:
                return { gameWidth, 1.0f };
            }
        }

        Anchors Place(const Anchors& original, Vector2 part)
        {
            const auto map = [part](Vector2 point) {
                return Vector2{ 0.5f + (point.x - 0.5f) * part.x, 0.5f + (point.y - 0.5f) * part.y };
            };
            return { map(original.min), map(original.max) };
        }

        void ApplyLayout()
        {
            std::erase_if(elements, [](const Element& element) {
                const UnityObject transform = Il2Cpp::exports.getHandleTarget(element.handle);
                if (!Unity::IsAlive(transform))
                {
                    Il2Cpp::exports.freeHandle(element.handle);
                    return true;
                }
                const Anchors placed = Place(element.original, UsedPart(element.area));
                if (GetAnchors(transform) != placed)
                {
                    setAnchorMin(transform, placed.min, nullptr);
                    setAnchorMax(transform, placed.max, nullptr);
                }
                return false;
            });
        }

        bool IsNewCanvas(UnityObject scaler)
        {
            const auto known = knownCanvases.find(scaler);
            if (known != knownCanvases.end())
            {
                if (Il2Cpp::exports.getHandleTarget(known->second) == scaler)
                    return false;
                Il2Cpp::exports.freeHandle(known->second);
            }
            knownCanvases[scaler] = Il2Cpp::exports.newWeakHandle(scaler, false);
            return true;
        }

        void OnScaleWithScreenSize(UnityObject scaler, MethodInfo method)
        {
            constexpr int expandToFit = 1;
            FieldAt<int>(scaler, screenMatchModeOffset) = expandToFit;
            scaleHook.unsafe_call<void>(scaler, method);
            if (!IsNewCanvas(scaler))
                return;
            AddCanvas(getTransform(scaler, nullptr));
            ApplyLayout();
        }

        void ApplyIfScreenChanged()
        {
            const Size screen = Unity::ScreenSize();
            if (screen == appliedScreen && appliedMaxHudAspect == Config::maxHudAspect)
                return;
            appliedScreen = screen;
            appliedMaxHudAspect = Config::maxHudAspect;
            ApplyLayout();
            SPDLOG_INFO("Screen {}x{}: {} menu and HUD elements placed.", screen.width, screen.height, elements.size());
        }

        bool Install()
        {
            using Il2Cpp::FindClass;
            using Il2Cpp::FindMethod;
            const auto component = FindClass("UnityEngine", "Component");
            const auto transform = FindClass("UnityEngine", "Transform");
            const auto scaler = FindClass("UnityEngine.UI", "CanvasScaler");
            rectTransformType = FindClass("UnityEngine", "RectTransform");
            graphicType = FindClass("UnityEngine.UI", "Graphic");
            clipType = FindClass("UnityEngine.UI", "RectMask2D");
            maskableType = FindClass("UnityEngine.UI", "MaskableGraphic");
            return rectTransformType && graphicType && clipType && maskableType &&
                   FindMethod(setMaskable, maskableType, "set_maskable", 1) &&
                   FindMethod(recalculateClipping, maskableType, "RecalculateClipping", 0) &&
                   FindMethod(getTransform, component, "get_transform", 0) &&
                   FindMethod(getGameObject, component, "get_gameObject", 0) &&
                   FindMethod(addComponent, FindClass("UnityEngine", "GameObject"), "AddComponent", 1) &&
                   FindMethod(getComponent, component, "GetComponent", 1) &&
                   FindMethod(getChild, transform, "GetChild", 1) &&
                   FindMethod(getChildCount, transform, "get_childCount", 0) &&
                   FindMethod(getName, FindClass("UnityEngine", "Object"), "get_name", 0) &&
                   FindMethod(getAnchorMin, rectTransformType, "get_anchorMin", 0) &&
                   FindMethod(getAnchorMax, rectTransformType, "get_anchorMax", 0) &&
                   FindMethod(getSizeDelta, rectTransformType, "get_sizeDelta", 0) &&
                   FindMethod(setAnchorMin, rectTransformType, "set_anchorMin", 1) &&
                   FindMethod(setAnchorMax, rectTransformType, "set_anchorMax", 1) &&
                   Il2Cpp::FindFieldOffset(screenMatchModeOffset, scaler, "m_ScreenMatchMode") &&
                   InstallHook(scaleHook, Il2Cpp::FindMethodCode(scaler, "HandleScaleWithScreenSize", 0),
                               OnScaleWithScreenSize, "CanvasScaler.HandleScaleWithScreenSize");
        }
    }
}

namespace Intro
{
    namespace
    {
        UnityObject (*findObject)(UnityObject type, bool includeInactive, MethodInfo) = nullptr;
        bool (*isSplashFinished)(MethodInfo) = nullptr;
        void (*finishSplash)(UnityObject splash, MethodInfo) = nullptr;
        void (*stopAnimation)(UnityObject director, MethodInfo) = nullptr;
        void (*unblockControls)(MethodInfo) = nullptr;
        void (*setActive)(UnityObject gameObject, bool active, MethodInfo) = nullptr;
        Il2Cpp::Class splashType = nullptr;
        Il2Cpp::Class directorType = nullptr;
        bool isPending = false;

        void HideLogos(UnityObject splash)
        {
            Layout::ForEachChild(Layout::getTransform(splash, nullptr), [](UnityObject child) {
                const bool isBackground = Layout::FillsParent(child) && Layout::HasComponent(child, Layout::graphicType);
                if (!isBackground)
                    setActive(Layout::getGameObject(child, nullptr), false, nullptr);
            });
        }

        void SkipIfShown()
        {
            if (!isPending || !Config::skipIntro)
                return;
            if (isSplashFinished(nullptr))
            {
                isPending = false;
                return;
            }
            const UnityObject splash = findObject(Layout::TypeObject(splashType), false, nullptr);
            const UnityObject animation = findObject(Layout::TypeObject(directorType), false, nullptr);
            if (!Unity::IsAlive(splash) || !Unity::IsAlive(animation))
                return;
            isPending = false;
            stopAnimation(animation, nullptr);
            HideLogos(splash);
            unblockControls(nullptr);
            finishSplash(splash, nullptr);
            SPDLOG_INFO("Startup logo skipped.");
        }

        bool Install()
        {
            splashType = Il2Cpp::FindClass(coreNamespace, "SplashScreen");
            directorType = Il2Cpp::FindClass("UnityEngine.Playables", "PlayableDirector");
            const auto controls = Il2Cpp::FindClass(gameNamespace, "ControlsManager");
            isPending = splashType && directorType &&
                        Il2Cpp::FindMethod(stopAnimation, directorType, "Stop", 0) &&
                        Il2Cpp::FindMethod(unblockControls, controls, "UnblockAllControls", 0) &&
                        Il2Cpp::FindMethod(setActive, Il2Cpp::FindClass("UnityEngine", "GameObject"), "SetActive", 1) &&
                        Il2Cpp::FindMethod(findObject, Il2Cpp::FindClass("UnityEngine", "Object"), "FindObjectOfType", 2) &&
                        Il2Cpp::FindMethod(isSplashFinished, splashType, "get_SplashFinished", 0) &&
                        Il2Cpp::FindMethod(finishSplash, splashType, "Signal_OnSplashFinished", 0);
            return isPending;
        }
    }
}

namespace Frame
{
    namespace
    {
        SafetyHookInline beforeCanvasesHook;

        void OnBeforeCanvases(MethodInfo method)
        {
            if (Config::ReloadChangesResolution())
                Resolution::Reapply();
            Layout::ApplyIfScreenChanged();
            beforeCanvasesHook.unsafe_call<void>(method);
            Intro::SkipIfShown();
        }

        bool Install()
        {
            return InstallHook(beforeCanvasesHook,
                               Il2Cpp::FindMethodCode(Il2Cpp::FindClass("UnityEngine", "Canvas"),
                                                      "SendPreWillRenderCanvases", 0),
                               OnBeforeCanvases, "Canvas.SendPreWillRenderCanvases");
        }
    }
}

namespace Startup
{
    namespace
    {
        SafetyHookInline runtimeInvokeHook;
        std::once_flag firstInvoke;

        void InstallHooks()
        {
            if (!Unity::ResolveCalls() || !Resolution::Install() || !View::Install() || !Layout::Install() || !Frame::Install())
            {
                ReportFailure("1000xRESIST_ARFix: unsupported game version. See 1000xRESIST_ARFix.log.");
                return;
            }
            WorldInterface::Install();
            PictureEffects::Install();
            if (!AntiAliasing::Install())
                SPDLOG_WARN("Anti-aliasing options are off for this game version.");
            if (!Intro::Install())
                SPDLOG_WARN("Intro skip is off for this game version.");
        }

        UnityObject OnRuntimeInvoke(MethodInfo method, UnityObject object, void** arguments, UnityObject* exception)
        {
            std::call_once(firstInvoke, InstallHooks);
            return runtimeInvokeHook.unsafe_call<UnityObject>(method, object, arguments, exception);
        }

        bool Install()
        {
            return InstallHook(runtimeInvokeHook, Il2Cpp::exports.runtimeInvoke, OnRuntimeInvoke, "il2cpp_runtime_invoke");
        }
    }
}

namespace
{
    DWORD WINAPI Setup(void*)
    {
        if (!Il2Cpp::WaitForGameAssembly() || !Il2Cpp::LoadExports())
        {
            ReportFailure("1000xRESIST_ARFix: GameAssembly.dll is not usable. The fix is not active.");
            return 1;
        }
        Il2Cpp::ReserveMemoryForHooks();
        if (!Startup::Install())
        {
            ReportFailure("1000xRESIST_ARFix: the game could not be hooked. The fix is not active.");
            return 1;
        }
        if (WaitUntil([] { return Window::Find() != nullptr; }))
            Window::KeepBorderlessForever();
        return 0;
    }

    bool IsGameProcess()
    {
        const auto executable = ModulePath(nullptr);
        return executable && _wcsicmp(executable->filename().c_str(), gameExecutable) == 0;
    }

    bool OpenLog(const std::filesystem::path& file)
    {
        try
        {
            spdlog::set_default_logger(spdlog::basic_logger_mt(sFixName, file.string(), true));
            spdlog::set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] %v");
            spdlog::flush_on(spdlog::level::info);
            return true;
        }
        catch (const std::exception& error)
        {
            OutputDebugStringA(error.what());
            return false;
        }
    }

    bool Configure()
    {
        const auto module = ModulePath(thisModule);
        if (!module)
            return false;
        const auto folder = module->parent_path();
        if (!OpenLog(folder / (sFixName + ".log")))
            return false;
        SPDLOG_INFO("{} v{}.", sFixName, sFixVersion);
        Config::iniPath = folder / (sFixName + ".ini");
        Config::Load();
        return true;
    }
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason != DLL_PROCESS_ATTACH)
        return TRUE;
    thisModule = module;
    DisableThreadLibraryCalls(module);
    if (!IsGameProcess() || !Configure())
        return TRUE;
    if (const HANDLE thread = CreateThread(nullptr, 0, Setup, nullptr, 0, nullptr))
        CloseHandle(thread);
    return TRUE;
}
