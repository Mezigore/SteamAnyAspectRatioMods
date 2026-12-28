#include "stdafx.h"
#include "version.h"

#include <dwmapi.h>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <functional>
#include <initializer_list>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include <safetyhook.hpp>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/basic_file_sink.h>

#pragma comment(lib, "dwmapi.lib")

static_assert(sizeof(void*) == 8, "Build for Windows x64.");

namespace
{
    constexpr const wchar_t* gameExecutable = L"SIGNALIS.exe";
    constexpr const wchar_t* unityWindowClass = L"UnityWndClass";
    constexpr float gameAspect = 16.0f / 9.0f;

    using UnityObject = void*;
    using MethodInfo = void*;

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

    template <typename T>
    T& FieldAt(UnityObject object, std::size_t offset)
    {
        return *reinterpret_cast<T*>(static_cast<std::uint8_t*>(object) + offset);
    }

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
}

namespace Il2Cpp
{
    namespace
    {
        using Class = void*;

        struct Array
        {
            void* klass;
            void* monitor;
            void* bounds;
            std::uintptr_t length;
            UnityObject items[1];
        };

        struct String
        {
            void* klass;
            void* monitor;
            int length;
            wchar_t characters[1];
        };

        HMODULE gameAssembly = nullptr;

        struct Exports
        {
            void* (*getDomain)();
            const void** (*getAssemblies)(const void* domain, std::size_t* count);
            const void* (*getImage)(const void* assembly);
            Class (*getClass)(const void* image, const char* space, const char* name);
            MethodInfo (*getMethod)(Class type, const char* name, int parameterCount);
            const void* (*classType)(Class type);
            UnityObject (*typeObject)(const void* type);
            void* (*resolveInternalCall)(const char* name);
            void* runtimeInvoke;
            void* (*getField)(Class type, const char* name);
            std::size_t (*getFieldOffset)(void* field);
            std::uint32_t (*pinObject)(UnityObject object, bool pinned);
            void (*getStaticValue)(void* field, void* value);
            Array* (*newArray)(Class elementType, std::uintptr_t length);
            void (*setStaticValue)(void* field, void* value);
            String* (*newString)(const char* text);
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
                   LoadExport(exports.classType, "il2cpp_class_get_type") &&
                   LoadExport(exports.typeObject, "il2cpp_type_get_object") &&
                   LoadExport(exports.resolveInternalCall, "il2cpp_resolve_icall") &&
                   LoadExport(exports.runtimeInvoke, "il2cpp_runtime_invoke") &&
                   LoadExport(exports.getField, "il2cpp_class_get_field_from_name") &&
                   LoadExport(exports.getFieldOffset, "il2cpp_field_get_offset") &&
                   LoadExport(exports.pinObject, "il2cpp_gchandle_new") &&
                   LoadExport(exports.getStaticValue, "il2cpp_field_static_get_value") &&
                   LoadExport(exports.newArray, "il2cpp_array_new") &&
                   LoadExport(exports.setStaticValue, "il2cpp_field_static_set_value") &&
                   LoadExport(exports.newString, "il2cpp_string_new");
        }

        bool WaitForGameAssembly()
        {
            return WaitUntil([] { return (gameAssembly = GetModuleHandleW(L"GameAssembly.dll")) != nullptr; });
        }

        void* FindInternalCallAddress(const char* name)
        {
            void* const function = exports.resolveInternalCall(name);
            if (!function)
                SPDLOG_ERROR("{} not found.", name);
            return function;
        }

        template <typename Function>
        bool FindInternalCall(Function& function, const char* name)
        {
            function = reinterpret_cast<Function>(FindInternalCallAddress(name));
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

        bool FindOffset(std::size_t& offset, Class type, const char* name)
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

        UnityObject TypeOf(Class type)
        {
            return type ? exports.typeObject(exports.classType(type)) : nullptr;
        }

        bool Equals(const String* text, std::string_view ascii)
        {
            if (!text || text->length != static_cast<int>(ascii.size()))
                return false;
            for (std::size_t i = 0; i < ascii.size(); ++i)
                if (text->characters[i] != static_cast<wchar_t>(ascii[i]))
                    return false;
            return true;
        }
    }
}

namespace Unity
{
    namespace
    {
        enum class FullScreenMode : int
        {
            FullScreenWindow = 1,
            Windowed = 3
        };

        enum class ClearFlags : int
        {
            Skybox = 1,
            SolidColor = 2
        };

        struct Color
        {
            float r;
            float g;
            float b;
            float a;

            bool operator==(const Color&) const = default;
        };

        struct Vector2
        {
            float x;
            float y;
        };

        struct Vector3
        {
            float x;
            float y;
            float z;

            bool operator==(const Vector3&) const = default;
        };

        struct ScreenCalls
        {
            int (*getWidth)();
            int (*getHeight)();
            FullScreenMode (*getFullScreenMode)();
            void (*setResolution)(int width, int height, FullScreenMode mode, int refreshRate);
        };
        ScreenCalls screen{};

        std::size_t nativeObjectOffset = 0;

        struct ObjectMethods
        {
            Il2Cpp::Array* (*findObjects)(UnityObject type, MethodInfo);
            Il2Cpp::String* (*getName)(UnityObject object, MethodInfo);
            UnityObject (*getGameObject)(UnityObject component, MethodInfo);
            UnityObject (*getComponent)(UnityObject gameObject, UnityObject type);
            UnityObject (*getTransform)(UnityObject component, MethodInfo);
            bool (*isChildOf)(UnityObject transform, UnityObject parent, MethodInfo);
            void (*getLocalScale)(UnityObject transform, Vector3* scale, MethodInfo);
            void (*setLocalScale)(UnityObject transform, const Vector3* scale, MethodInfo);
            UnityObject (*getRoot)(UnityObject transform, MethodInfo);
            UnityObject (*getParent)(UnityObject transform, MethodInfo);
            void (*getPosition)(UnityObject transform, Vector3* position, MethodInfo);
            void (*setPosition)(UnityObject transform, const Vector3* position, MethodInfo);
            void (*getLocalPosition)(UnityObject transform, Vector3* position, MethodInfo);
            void (*setLocalPosition)(UnityObject transform, const Vector3* position, MethodInfo);
            UnityObject (*findChild)(UnityObject transform, Il2Cpp::String* name, MethodInfo);
        };
        ObjectMethods objects{};

        struct CameraMethods
        {
            UnityObject (*getMain)(MethodInfo);
            UnityObject (*getTargetTexture)(UnityObject camera, MethodInfo);
            void (*resetAspect)(UnityObject camera);
            bool (*isOrthographic)(UnityObject camera, MethodInfo);
            float (*getDepth)(UnityObject camera, MethodInfo);
            ClearFlags (*getClearFlags)(UnityObject camera, MethodInfo);
            void (*setClearFlags)(UnityObject camera, ClearFlags flags, MethodInfo);
            void (*getBackground)(UnityObject camera, Color* color, MethodInfo);
            void (*setBackground)(UnityObject camera, const Color* color, MethodInfo);
        };
        CameraMethods cameras{};

        struct TextureMethods
        {
            int (*getWidth)(UnityObject texture, MethodInfo);
            int (*getHeight)(UnityObject texture, MethodInfo);
            void (*setWidth)(UnityObject texture, int width, MethodInfo);
            void (*setHeight)(UnityObject texture, int height, MethodInfo);
            void (*release)(UnityObject texture, MethodInfo);
            bool (*create)(UnityObject texture, MethodInfo);
        };
        TextureMethods textures{};

        UnityObject cameraType = nullptr;

        bool ResolveScreen()
        {
            using Il2Cpp::FindInternalCall;
            return FindInternalCall(screen.getWidth, "UnityEngine.Screen::get_width") &&
                   FindInternalCall(screen.getHeight, "UnityEngine.Screen::get_height") &&
                   FindInternalCall(screen.getFullScreenMode, "UnityEngine.Screen::get_fullScreenMode") &&
                   FindInternalCall(screen.setResolution, "UnityEngine.Screen::SetResolution");
        }

        bool ResolveObjects()
        {
            using Il2Cpp::FindClass;
            using Il2Cpp::FindMethod;
            const auto object = FindClass("UnityEngine", "Object");
            const auto component = FindClass("UnityEngine", "Component");
            const auto camera = FindClass("UnityEngine", "Camera");
            const auto texture = FindClass("UnityEngine", "RenderTexture");
            const auto transform = FindClass("UnityEngine", "Transform");
            cameraType = Il2Cpp::TypeOf(camera);
            return cameraType && Il2Cpp::FindOffset(nativeObjectOffset, object, "m_CachedPtr") &&
                   FindMethod(objects.findObjects, object, "FindObjectsOfType", 1) &&
                   FindMethod(objects.getLocalScale, transform, "get_localScale_Injected", 1) &&
                   FindMethod(objects.getRoot, transform, "get_root", 0) &&
                   FindMethod(objects.getParent, transform, "get_parent", 0) &&
                   FindMethod(objects.getPosition, transform, "get_position_Injected", 1) &&
                   FindMethod(objects.setPosition, transform, "set_position_Injected", 1) &&
                   FindMethod(objects.getLocalPosition, transform, "get_localPosition_Injected", 1) &&
                   FindMethod(objects.setLocalPosition, transform, "set_localPosition_Injected", 1) &&
                   FindMethod(objects.findChild, transform, "Find", 1) &&
                   FindMethod(cameras.isOrthographic, camera, "get_orthographic", 0) &&
                   FindMethod(cameras.getDepth, camera, "get_depth", 0) &&
                   FindMethod(cameras.getClearFlags, camera, "get_clearFlags", 0) &&
                   FindMethod(cameras.setClearFlags, camera, "set_clearFlags", 1) &&
                   FindMethod(cameras.getBackground, camera, "get_backgroundColor_Injected", 1) &&
                   FindMethod(cameras.setBackground, camera, "set_backgroundColor_Injected", 1) &&
                   FindMethod(objects.getName, object, "get_name", 0) &&
                   FindMethod(objects.getGameObject, component, "get_gameObject", 0) &&
                   FindMethod(objects.getTransform, component, "get_transform", 0) &&
                   FindMethod(objects.isChildOf, FindClass("UnityEngine", "Transform"), "IsChildOf", 1) &&
                   FindMethod(cameras.getMain, camera, "get_main", 0) &&
                   Il2Cpp::FindInternalCall(objects.getComponent, "UnityEngine.GameObject::GetComponent") &&
                   FindMethod(objects.setLocalScale, FindClass("UnityEngine", "Transform"), "set_localScale", 1) &&
                   FindMethod(cameras.getTargetTexture, camera, "get_targetTexture", 0) &&
                   Il2Cpp::FindInternalCall(cameras.resetAspect, "UnityEngine.Camera::ResetAspect") &&
                   FindMethod(textures.getWidth, texture, "get_width", 0) &&
                   FindMethod(textures.getHeight, texture, "get_height", 0) &&
                   FindMethod(textures.setWidth, texture, "set_width", 1) &&
                   FindMethod(textures.setHeight, texture, "set_height", 1) &&
                   FindMethod(textures.release, texture, "Release", 0) &&
                   FindMethod(textures.create, texture, "Create", 0);
        }

        bool HasComponent(UnityObject component, UnityObject type)
        {
            return objects.getComponent(objects.getGameObject(component, nullptr), type) != nullptr;
        }

        bool BelongsTo(UnityObject camera, UnityObject main)
        {
            if (!main)
                return false;
            if (camera == main)
                return true;
            const UnityObject transform = objects.getTransform(camera, nullptr);
            return transform && objects.isChildOf(transform, objects.getTransform(main, nullptr), nullptr);
        }

        bool IsAlive(UnityObject object)
        {
            return object && FieldAt<void*>(object, nativeObjectOffset);
        }

        Size TextureSize(UnityObject texture)
        {
            return { textures.getWidth(texture, nullptr), textures.getHeight(texture, nullptr) };
        }
    }
}

namespace Config
{
    namespace
    {
        constexpr int maxDimension = 16384;
        constexpr int gameResolutionValue = 1;

        constexpr float minZoom = 0.5f;
        constexpr float maxZoom = 2.0f;
        constexpr float ultrawideAspect = 2.0f;

        enum class AutoZoomOut { Never, OnUltrawide, Always };

        const char* AutoZoomOutName(AutoZoomOut value)
        {
            return value == AutoZoomOut::Never ? "false" : value == AutoZoomOut::Always ? "true" : "auto";
        }

        bool enabled = true;
        std::atomic<float> zoom = 1.0f;
        std::atomic<bool> autoZoom = true;
        std::atomic<AutoZoomOut> autoZoomOut = AutoZoomOut::OnUltrawide;
        std::atomic<int> autoZoomKey = VK_F9;
        std::atomic<bool> gameResolution = true;
        bool skipIntro = true;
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

        bool ReadBool(const std::filesystem::path& ini, const wchar_t* section, const wchar_t* key, bool fallback)
        {
            wchar_t text[16]{};
            GetPrivateProfileStringW(section, key, fallback ? L"true" : L"false", text,
                                     static_cast<DWORD>(std::size(text)), ini.c_str());
            return _wcsicmp(text, L"false") != 0 && std::wcscmp(text, L"0") != 0;
        }

        std::string ReadText(const std::filesystem::path& ini, const wchar_t* section, const wchar_t* key)
        {
            wchar_t wide[32]{};
            GetPrivateProfileStringW(section, key, L"", wide, static_cast<DWORD>(std::size(wide)), ini.c_str());
            std::string text;
            for (const wchar_t* character = wide; *character && *character < 0x80; ++character)
                text.push_back(static_cast<char>(*character));
            return text;
        }

        bool IsAuto(const std::string& text)
        {
            return text.empty() || _stricmp(text.c_str(), "auto") == 0;
        }

        AutoZoomOut ReadAutoZoomOut(const std::filesystem::path& ini)
        {
            if (IsAuto(ReadText(ini, L"View", L"AutoZoomOut")))
                return AutoZoomOut::OnUltrawide;
            return ReadBool(ini, L"View", L"AutoZoomOut", false) ? AutoZoomOut::Always : AutoZoomOut::Never;
        }

        int ReadFunctionKey(const std::filesystem::path& ini, const wchar_t* key, int fallback)
        {
            const std::string text = ReadText(ini, L"View", key);
            if (text.empty())
                return fallback;
            if (_stricmp(text.c_str(), "None") == 0)
                return 0;
            int number = 0;
            if (text.front() == 'F' || text.front() == 'f')
                std::from_chars(text.data() + 1, text.data() + text.size(), number);
            if (number >= 1 && number <= 24)
                return VK_F1 + number - 1;
            SPDLOG_WARN("View key {} must be F1-F24 or None; using F{}.", text, fallback - VK_F1 + 1);
            return fallback;
        }

        float ReadZoom(const std::filesystem::path& ini, const wchar_t* key, float fallback)
        {
            const std::string text = ReadText(ini, L"View", key);
            if (text.empty())
                return fallback;
            float value = 0.0f;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
            if (parsed.ec == std::errc{} && value >= minZoom && value <= maxZoom)
                return value;
            SPDLOG_WARN("View {} must be {}-{}; using {}.", text, minZoom, maxZoom, fallback);
            return fallback;
        }

        float Zoom()
        {
            return zoom.load();
        }

        bool ZoomsOut(Size frame)
        {
            const AutoZoomOut wanted = autoZoomOut;
            return wanted == AutoZoomOut::Always ||
                   (wanted == AutoZoomOut::OnUltrawide && frame.Aspect() >= ultrawideAspect);
        }

        void ToggleAutoZoom()
        {
            autoZoom = !autoZoom;
            SPDLOG_INFO("AutoZoom {}.", autoZoom.load());
        }

        std::optional<Size> ReadResolution(const std::filesystem::path& ini)
        {
            const Size size{ static_cast<int>(GetPrivateProfileIntW(L"Resolution", L"Width", gameResolutionValue, ini.c_str())),
                             static_cast<int>(GetPrivateProfileIntW(L"Resolution", L"Height", gameResolutionValue, ini.c_str())) };
            if ((std::min)(size.width, size.height) <= gameResolutionValue || (std::max)(size.width, size.height) > maxDimension)
                return std::nullopt;
            return size;
        }

        std::optional<Size> CustomResolution()
        {
            const std::uint64_t packed = packedResolution.load();
            const Size size{ static_cast<int>(packed & 0xFFFFFFFF), static_cast<int>(packed >> 32) };
            return size.IsValid() ? std::optional<Size>(size) : std::nullopt;
        }

        std::optional<std::filesystem::file_time_type> WriteTime()
        {
            std::error_code error;
            const auto time = std::filesystem::last_write_time(iniPath, error);
            return error ? std::nullopt : std::optional(time);
        }

        void LoadLiveSettings()
        {
            const bool usesScreenSize = RunningOnMacOS();
            const auto custom = ReadResolution(iniPath);
            const Size size = usesScreenSize ? Size{} : custom.value_or(Size{});
            gameResolution = !custom && !usesScreenSize;
            packedResolution = static_cast<std::uint32_t>(size.width) |
                               (static_cast<std::uint64_t>(static_cast<std::uint32_t>(size.height)) << 32);
            zoom = ReadZoom(iniPath, L"Zoom", 1.0f);
            autoZoom = ReadBool(iniPath, L"View", L"AutoZoom", true);
            autoZoomOut = ReadAutoZoomOut(iniPath);
            autoZoomKey = ReadFunctionKey(iniPath, L"AutoZoomKey", VK_F9);
            SPDLOG_INFO("Game resolution={}, Resolution={}x{} (0 = screen), Zoom={:.3f}, AutoZoom={}, AutoZoomOut={}.",
                        gameResolution.load(), size.width, size.height, zoom.load(), autoZoom.load(),
                        AutoZoomOutName(autoZoomOut.load()));
        }

        void Load(const std::filesystem::path& ini)
        {
            iniPath = ini;
            loadedWriteTime = WriteTime();
            enabled = ReadBool(ini, L"AspectRatio", L"Enabled", true);
            skipIntro = ReadBool(ini, L"Intro", L"Skip", true);
            SPDLOG_INFO("AspectRatio Enabled={}, Intro Skip={}.", enabled, skipIntro);
            LoadLiveSettings();
        }

        bool ReloadIfEdited()
        {
            const auto time = WriteTime();
            if (!time || time == loadedWriteTime)
                return false;
            loadedWriteTime = time;
            SPDLOG_INFO("{}.ini changed.", sFixName);
            LoadLiveSettings();
            return true;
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
            if (processId != GetCurrentProcessId() || GetWindow(window, GW_OWNER))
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

        Size SizeOf(const RECT& area)
        {
            return { area.right - area.left, area.bottom - area.top };
        }

        Size ShrinkToFit(Size size, Size bounds)
        {
            const float scale = (std::min)({ 1.0f, static_cast<float>(bounds.width) / size.width,
                                             static_cast<float>(bounds.height) / size.height });
            return { (std::max)(1, static_cast<int>(std::lround(size.width * scale))),
                     (std::max)(1, static_cast<int>(std::lround(size.height * scale))) };
        }

        Size WantedSize(HWND window)
        {
            const Size monitor = SizeOf(MonitorArea(window));
            const auto custom = Config::CustomResolution();
            if (!custom || !monitor.IsValid())
                return monitor;
            return ShrinkToFit(*custom, monitor);
        }

        RECT CenteredArea(Size size, const RECT& bounds)
        {
            const Size outer = SizeOf(bounds);
            const LONG left = bounds.left + (outer.width - size.width) / 2;
            const LONG top = bounds.top + (outer.height - size.height) / 2;
            return { left, top, left + size.width, top + size.height };
        }

        void MakeBorderless(HWND window)
        {
            constexpr LONG_PTR frameStyles = WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
            const Size size = WantedSize(window);
            if (!size.IsValid())
                return;
            const RECT wanted = CenteredArea(size, MonitorArea(window));
            RECT current{};
            GetWindowRect(window, &current);
            const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
            const bool hasFrame = (style & frameStyles) != 0;
            if (!hasFrame && EqualRect(&current, &wanted))
                return;
            if (hasFrame)
                SetWindowLongPtrW(window, GWL_STYLE, (style & ~frameStyles) | WS_POPUP);
            SetWindowPos(window, nullptr, wanted.left, wanted.top, size.width, size.height,
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
            SPDLOG_INFO("Borderless window {}x{} at {},{}.", size.width, size.height, wanted.left, wanted.top);
        }

        std::atomic<HWND> hiddenWindow = nullptr;

        void SetHidden(HWND window, BOOL hidden)
        {
            DwmSetWindowAttribute(window, DWMWA_CLOAK, &hidden, sizeof(hidden));
        }

        void Hide(HWND window)
        {
            hiddenWindow = window;
            SetHidden(window, TRUE);
        }

        bool IsHidden()
        {
            return hiddenWindow != nullptr;
        }

        void Reveal()
        {
            if (const HWND window = hiddenWindow.exchange(nullptr))
                SetHidden(window, FALSE);
        }

        void KeepBorderlessForever()
        {
            constexpr ULONGLONG longestStartMilliseconds = 10000;
            const ULONGLONG revealAt = GetTickCount64() + longestStartMilliseconds;
            for (;; Sleep(250))
            {
                if (GetTickCount64() >= revealAt)
                    Reveal();
                const HWND window = Find();
                if (window && IsWindowVisible(window) && !IsIconic(window) && Config::CustomResolution())
                    MakeBorderless(window);
            }
        }
    }
}

namespace Resolution
{
    namespace
    {
        SafetyHookInline setResolutionHook;

        Size Current()
        {
            return { Unity::screen.getWidth(), Unity::screen.getHeight() };
        }

        void OnSetResolution(int width, int height, Unity::FullScreenMode mode, int refreshRate)
        {
            const Size wanted = Window::WantedSize(Window::Find());
            if (Config::gameResolution || !wanted.IsValid())
            {
                setResolutionHook.call<void>(width, height, mode, refreshRate);
                return;
            }
            const auto wantedMode = Config::CustomResolution() ? Unity::FullScreenMode::Windowed
                                                             : Unity::FullScreenMode::FullScreenWindow;
            if (Current() == wanted && Unity::screen.getFullScreenMode() == wantedMode)
                return;
            SPDLOG_INFO("Resolution request {}x{} (mode {}) -> {}x{} (mode {}).", width, height,
                        static_cast<int>(mode), wanted.width, wanted.height, static_cast<int>(wantedMode));
            setResolutionHook.call<void>(wanted.width, wanted.height, wantedMode, 0);
        }

        void ReapplyIfChanged()
        {
            constexpr ULONGLONG checkIntervalMilliseconds = 1000;
            constexpr int maxFailedAttempts = 10;
            static ULONGLONG nextCheck = 0;
            static int failedAttempts = 0;

            const ULONGLONG now = GetTickCount64();
            if (now < nextCheck)
                return;
            nextCheck = now + checkIntervalMilliseconds;
            if (Config::ReloadIfEdited())
                failedAttempts = 0;
            if (Config::gameResolution || failedAttempts >= maxFailedAttempts)
                return;

            const Size wanted = Window::WantedSize(Window::Find());
            if (!wanted.IsValid() || Current() == wanted)
            {
                failedAttempts = 0;
                return;
            }
            ++failedAttempts;
            const Size current = Current();
            OnSetResolution(current.width, current.height, Unity::screen.getFullScreenMode(), 0);
        }

        bool Install()
        {
            return InstallHook(setResolutionHook, reinterpret_cast<void*>(Unity::screen.setResolution),
                               OnSetResolution, "Screen.SetResolution");
        }
    }
}

namespace View
{
    namespace
    {
        constexpr Size baseFrame{ 640, 360 };
        constexpr float quadUnitsPerPixel = 0.1f;
        constexpr ULONGLONG trackIntervalMilliseconds = 250;
        constexpr std::size_t maxDormantCameras = 64;
        constexpr std::string_view roomTextureName = "MainScreen";
        constexpr std::string_view screenTextureNames[] = { roomTextureName, "Enemy FX", "UI Overlay" };
        constexpr const char* selfSizingCameras[] = { "PixelPerfectCamera", "PixelPerfectCameraLocal",
                                                      "PixelPerfectCameraNu" };

        struct Camera
        {
            UnityObject camera;
            float gameSize;
            float gameFov;
            bool sizesItself;
            bool showsWorld;
            bool keepsFrame = false;
            float appliedSize = 0.0f;
            float appliedFov = 0.0f;
            bool coversRoom = false;
        };

        SafetyHookInline getSizeHook;
        SafetyHookInline setSizeHook;
        SafetyHookInline getFovHook;
        SafetyHookInline setFovHook;
        SafetyHookInline setAspectHook;
        SafetyHookInline setTargetHook;
        SafetyHookInline screenQuadHook;
        std::size_t screenQuadOffset = 0;
        UnityObject screenQuad = nullptr;
        Il2Cpp::String* uiOverlayName = nullptr;
        bool trackNow = false;
        std::vector<UnityObject> selfSizingTypes;
        std::vector<UnityObject> screenTextures;
        std::vector<Camera> tracked;
        std::vector<Camera> dormantCameras;
        std::vector<UnityObject> activeCameras;
        float heightScale = 1.0f;
        float zoom = 1.0f;
        float roomFit = 1.0f;
        bool inRoom = false;
        void* currentRoomField = nullptr;

        UnityObject CurrentRoom()
        {
            UnityObject room = nullptr;
            if (currentRoomField)
                Il2Cpp::exports.getStaticValue(currentRoomField, &room);
            return Unity::IsAlive(room) ? room : nullptr;
        }

        UnityObject RootOf(UnityObject component)
        {
            return component ? Unity::objects.getRoot(Unity::objects.getTransform(component, nullptr), nullptr) : nullptr;
        }

        bool IsInWorld(UnityObject component)
        {
            const UnityObject root = RootOf(component);
            return root == RootOf(CurrentRoom()) || root == RootOf(Unity::cameras.getMain(nullptr));
        }

        float WantedZoom()
        {
            if (!inRoom)
                return 1.0f;
            return Config::Zoom() * (Config::autoZoom ? roomFit : 1.0f);
        }

        Camera* Find(UnityObject camera)
        {
            for (auto* list : { &tracked, &dormantCameras })
                for (auto& entry : *list)
                    if (entry.camera == camera)
                        return &entry;
            return nullptr;
        }

        float ZoomOf(const Camera& entry)
        {
            return entry.showsWorld ? zoom : 1.0f;
        }

        float WidenedFov(const Camera& entry, float fov)
        {
            constexpr float degreesToRadians = std::numbers::pi_v<float> / 180.0f;
            const float scale = (entry.keepsFrame ? 1.0f : heightScale) * ZoomOf(entry);
            return 2.0f * std::atan(std::tan(fov * degreesToRadians / 2.0f) * scale) / degreesToRadians;
        }

        float RealSize(const Camera& entry, float gameSize)
        {
            return (entry.sizesItself || entry.keepsFrame ? gameSize : gameSize * heightScale) * ZoomOf(entry);
        }

        void Write(Camera& entry)
        {
            setSizeHook.call<void>(entry.camera, RealSize(entry, entry.gameSize));
            setFovHook.call<void>(entry.camera, WidenedFov(entry, entry.gameFov));
            entry.appliedSize = getSizeHook.call<float>(entry.camera);
            entry.appliedFov = getFovHook.call<float>(entry.camera);
        }

        float OnGetSize(UnityObject camera)
        {
            const Camera* const entry = Find(camera);
            return entry ? entry->gameSize : getSizeHook.call<float>(camera);
        }

        void OnSetSize(UnityObject camera, float size)
        {
            Camera* const entry = Find(camera);
            if (!entry)
            {
                setSizeHook.call<void>(camera, size);
                return;
            }
            entry->gameSize = size;
            Write(*entry);
        }

        float OnGetFov(UnityObject camera)
        {
            const Camera* const entry = Find(camera);
            return entry ? entry->gameFov : getFovHook.call<float>(camera);
        }

        void OnSetFov(UnityObject camera, float fov)
        {
            Camera* const entry = Find(camera);
            if (!entry)
            {
                setFovHook.call<void>(camera, fov);
                return;
            }
            entry->gameFov = fov;
            Write(*entry);
        }

        void OnSetAspect(UnityObject camera, float aspect)
        {
            if (Find(camera))
                Unity::cameras.resetAspect(camera);
            else
                setAspectHook.call<void>(camera, aspect);
        }

        void Apply(Camera& entry)
        {
            Write(entry);
            Unity::cameras.resetAspect(entry.camera);
        }

        int RoundUpToEven(float value)
        {
            constexpr float roundingError = 0.001f;
            return 2 * static_cast<int>(std::ceil(value / 2.0f - roundingError));
        }

        Size WantedFrame()
        {
            const Size screen = Resolution::Current();
            if (!screen.IsValid())
                return baseFrame;
            const float aspect = screen.Aspect();
            if (aspect >= gameAspect)
                return { RoundUpToEven(baseFrame.height * aspect), baseFrame.height };
            return { baseFrame.width, RoundUpToEven(baseFrame.width / aspect) };
        }

        bool IsScreenTexture(UnityObject texture)
        {
            return texture && std::find(screenTextures.begin(), screenTextures.end(), texture) != screenTextures.end();
        }

        bool IsNamedScreenTexture(UnityObject texture)
        {
            if (!texture)
                return false;
            const Il2Cpp::String* const name = Unity::objects.getName(texture, nullptr);
            return std::any_of(std::begin(screenTextureNames), std::end(screenTextureNames),
                               [&](std::string_view wanted) { return Il2Cpp::Equals(name, wanted); });
        }

        void OnSetTarget(UnityObject camera, UnityObject texture)
        {
            setTargetHook.call<void>(camera, texture);
            if (texture && !Find(camera) && (IsScreenTexture(texture) || IsNamedScreenTexture(texture)))
                trackNow = true;
        }

        bool SizesItself(UnityObject camera)
        {
            return std::any_of(selfSizingTypes.begin(), selfSizingTypes.end(),
                               [&](UnityObject type) { return Unity::HasComponent(camera, type); });
        }

        bool StillApplied(const Camera& entry)
        {
            return getSizeHook.call<float>(entry.camera) == entry.appliedSize &&
                   getFovHook.call<float>(entry.camera) == entry.appliedFov;
        }

        void TakeGameChanges(Camera& entry)
        {
            const float size = getSizeHook.call<float>(entry.camera);
            const float fov = getFovHook.call<float>(entry.camera);
            if (size != entry.appliedSize)
                entry.gameSize = size;
            if (fov != entry.appliedFov)
                entry.gameFov = fov;
        }

        void FollowAnimatedCameras()
        {
            for (const UnityObject camera : activeCameras)
                if (Camera* const entry = Find(camera); entry && !StillApplied(*entry))
                {
                    TakeGameChanges(*entry);
                    Write(*entry);
                }
        }

        bool AppliedNow(const Camera& entry)
        {
            return entry.appliedSize == RealSize(entry, entry.gameSize) &&
                   entry.appliedFov == WidenedFov(entry, entry.gameFov);
        }

        void RememberDormant(const Camera& entry)
        {
            std::erase_if(dormantCameras, [&](const Camera& old) { return old.camera == entry.camera; });
            if (dormantCameras.size() >= maxDormantCameras)
                dormantCameras.erase(dormantCameras.begin());
            dormantCameras.push_back(entry);
        }

        void HideUnusedBackground(UnityObject camera)
        {
            constexpr Unity::Color white{ 1.0f, 1.0f, 1.0f, 1.0f };
            constexpr Unity::Color black{ 0.0f, 0.0f, 0.0f, 1.0f };
            constexpr Unity::Color placeholderOrange{ 1.0f, 0.109509379f, 0.0f, 1.0f };
            const auto clearing = Unity::cameras.getClearFlags(camera, nullptr);
            if (!Unity::cameras.isOrthographic(camera, nullptr) || clearing > Unity::ClearFlags::SolidColor)
                return;
            Unity::Color background{};
            Unity::cameras.getBackground(camera, &background, nullptr);
            background.a = 1.0f;
            const bool fromSkybox = clearing == Unity::ClearFlags::Skybox;
            if (background == placeholderOrange || (fromSkybox && background == white))
                Unity::cameras.setBackground(camera, &black, nullptr);
            if (fromSkybox)
                Unity::cameras.setClearFlags(camera, Unity::ClearFlags::SolidColor, nullptr);
        }

        bool StretchUiOverlay(UnityObject camera, Size frame)
        {
            const UnityObject quad = Unity::objects.findChild(Unity::objects.getTransform(camera, nullptr), uiOverlayName, nullptr);
            const Unity::Vector3 scale{ frame.width * quadUnitsPerPixel, frame.height * quadUnitsPerPixel, 1.0f };
            if (quad)
                Unity::objects.setLocalScale(quad, &scale, nullptr);
            return quad != nullptr;
        }

        void Track()
        {
            const Size frame = WantedFrame();
            Il2Cpp::Array* const all = Unity::objects.findObjects(Unity::cameraType, nullptr);
            const UnityObject main = Unity::cameras.getMain(nullptr);
            std::vector<Camera> next;
            std::vector<UnityObject> added;
            screenTextures.clear();
            for (std::uintptr_t i = 0; all && i < all->length; ++i)
            {
                const UnityObject camera = all->items[i];
                const UnityObject target = Unity::cameras.getTargetTexture(camera, nullptr);
                const bool showsWorld = Unity::BelongsTo(camera, main);
                bool keepsFrame = false;
                bool coversRoom = false;
                if (!IsScreenTexture(target))
                {
                    if (IsNamedScreenTexture(target))
                        screenTextures.push_back(target);
                    else if (showsWorld)
                        keepsFrame = true;
                    else
                        continue;
                }
                if (!keepsFrame)
                {
                    if (frame != baseFrame)
                        HideUnusedBackground(camera);
                    const bool drawsUi = StretchUiOverlay(camera, frame);
                    const bool erasesPicture = Unity::cameras.getClearFlags(camera, nullptr) <= Unity::ClearFlags::SolidColor;
                    coversRoom = erasesPicture && !drawsUi && !showsWorld && Il2Cpp::Equals(Unity::objects.getName(target, nullptr), roomTextureName);
                }
                if (const Camera* const known = Find(camera))
                {
                    next.push_back(*known);
                    next.back().showsWorld = showsWorld;
                    next.back().keepsFrame = keepsFrame;
                    next.back().coversRoom = coversRoom;
                    TakeGameChanges(next.back());
                    if (!AppliedNow(next.back()))
                        added.push_back(camera);
                    continue;
                }
                next.push_back({ camera, getSizeHook.call<float>(camera), getFovHook.call<float>(camera),
                                 SizesItself(camera), showsWorld, keepsFrame });
                next.back().coversRoom = coversRoom;
                added.push_back(camera);
            }
            for (const Camera& old : tracked)
                if (std::none_of(next.begin(), next.end(), [&](const Camera& kept) { return kept.camera == old.camera; }))
                    RememberDormant(old);
            std::erase_if(dormantCameras, [&](const Camera& old) {
                return std::any_of(next.begin(), next.end(), [&](const Camera& kept) { return kept.camera == old.camera; });
            });
            tracked = std::move(next);
            for (Camera& entry : tracked)
                if (std::find(added.begin(), added.end(), entry.camera) != added.end())
                    Apply(entry);
        }

        bool ResizeScreenTextures()
        {
            const Size wanted = WantedFrame();
            bool resized = false;
            for (const UnityObject texture : screenTextures)
            {
                if (Unity::TextureSize(texture) == wanted)
                    continue;
                Unity::textures.release(texture, nullptr);
                Unity::textures.setWidth(texture, wanted.width, nullptr);
                Unity::textures.setHeight(texture, wanted.height, nullptr);
                Unity::textures.create(texture, nullptr);
                resized = true;
            }
            if (resized)
                SPDLOG_INFO("Screen frame {}x{} on {} render textures.", wanted.width, wanted.height, screenTextures.size());
            return resized;
        }

        bool RoomIsOnScreen()
        {
            return Unity::cameras.getMain(nullptr) && std::ranges::none_of(activeCameras, [](UnityObject camera) {
                const Camera* const entry = Find(camera);
                return entry && entry->coversRoom;
            });
        }

        bool ActiveCamerasChanged()
        {
            constexpr std::uintptr_t maxActiveCameras = 64;
            static int (*getAll)(Il2Cpp::Array* cameras, MethodInfo) = nullptr;
            static Il2Cpp::Array* list = nullptr;
            static bool resolved = false;
            if (!resolved)
            {
                resolved = true;
                const auto cameraClass = Il2Cpp::FindClass("UnityEngine", "Camera");
                if (Il2Cpp::FindMethod(getAll, cameraClass, "GetAllCameras", 1))
                {
                    list = Il2Cpp::exports.newArray(cameraClass, maxActiveCameras);
                    if (list)
                        Il2Cpp::exports.pinObject(list, false);
                }
            }
            if (!getAll || !list)
                return false;
            const int count = getAll(list, nullptr);
            const std::size_t active = static_cast<std::size_t>(std::clamp(count, 0, static_cast<int>(maxActiveCameras)));
            if (active == activeCameras.size() && std::equal(activeCameras.begin(), activeCameras.end(), list->items))
                return false;
            activeCameras.assign(list->items, list->items + active);
            return true;
        }

        namespace RoomFit
        {
            void Update();
        }

        namespace CutsceneFrame
        {
            bool Changed();
        }

        void FitScreenQuad(UnityObject quad);

        void Update()
        {
            static ULONGLONG nextTrack = 0;
            static Size trackedScreen{};
            const bool camerasChanged = ActiveCamerasChanged();
            const ULONGLONG now = GetTickCount64();
            const Size screen = Resolution::Current();
            const bool trackingDue = camerasChanged || trackNow || now >= nextTrack || screen != trackedScreen;
            if (trackingDue)
            {
                trackNow = false;
                nextTrack = now + trackIntervalMilliseconds;
                trackedScreen = screen;
                Track();
            }
            FollowAnimatedCameras();
            RoomFit::Update();
            const UnityObject quad = std::exchange(screenQuad, nullptr);
            if (trackingDue && CutsceneFrame::Changed())
                FitScreenQuad(quad);
            if (trackingDue && ResizeScreenTextures())
                for (const Camera& entry : tracked)
                    Unity::cameras.resetAspect(entry.camera);
            const float wanted = static_cast<float>(WantedFrame().height) / baseFrame.height;
            const float wantedZoom = WantedZoom();
            if (wanted == heightScale && wantedZoom == zoom)
                return;
            heightScale = wanted;
            zoom = wantedZoom;
            for (Camera& entry : tracked)
                Apply(entry);
            SPDLOG_INFO("Vertical view scale {:.3f}, zoom {:.3f} on {} cameras.", heightScale, zoom, tracked.size());
        }

        namespace EventPick
        {
            SafetyHookInline pickHook;
            SafetyHookInline handHook;
            void* cursorField = nullptr;

            void CallWithCursor(SafetyHookInline& hook, UnityObject instance, MethodInfo method, Unity::Vector2 scale, Unity::Vector2 shift)
            {
                Unity::Vector2 cursor{};
                Il2Cpp::exports.getStaticValue(cursorField, &cursor);
                Unity::Vector2 moved{ 0.5f + (cursor.x - 0.5f) * scale.x + shift.x, 0.5f + (cursor.y - 0.5f) * scale.y + shift.y };
                Il2Cpp::exports.setStaticValue(cursorField, &moved);
                hook.call<void>(instance, method);
                Il2Cpp::exports.setStaticValue(cursorField, &cursor);
            }

            Unity::Vector2 FrameInBaseFrames()
            {
                const Size frame = WantedFrame();
                return { static_cast<float>(frame.width) / baseFrame.width, static_cast<float>(frame.height) / baseFrame.height };
            }

            void OnPick(UnityObject eventCamera, MethodInfo method)
            {
                const Unity::Vector2 frame = FrameInBaseFrames();
                CallWithCursor(pickHook, eventCamera, method, { 1.0f / frame.x, 1.0f / frame.y }, {});
            }

            void OnHandUpdate(UnityObject hand, MethodInfo method)
            {
                const Unity::Vector2 frame = FrameInBaseFrames();
                CallWithCursor(handHook, hand, method, { 1.0f, 1.0f }, { (frame.x - 1.0f) / 2.0f, (frame.y - 1.0f) / 2.0f });
            }

            void Install()
            {
                const auto type = Il2Cpp::FindClass("", "EventScreen3DCam");
                cursorField = type ? Il2Cpp::exports.getField(type, "cursorPosition") : nullptr;
                if (!cursorField)
                {
                    SPDLOG_WARN("Event screen cursor fix is not available for this game version.");
                    return;
                }
                InstallHook(pickHook, Il2Cpp::FindMethodCode(type, "GetInteractionUnderCursor", 0), OnPick,
                            "EventScreen3DCam.GetInteractionUnderCursor");
                InstallHook(handHook, Il2Cpp::FindMethodCode(Il2Cpp::FindClass("", "InteractionTypeIcon"), "Update", 0),
                            OnHandUpdate, "InteractionTypeIcon.Update");
            }
        }

        namespace CutsceneBars
        {
            SafetyHookInline awakeHook;
            std::size_t topOffset = 0;
            std::size_t bottomOffset = 0;
            void (*getSize)(UnityObject transform, Unity::Vector2* size, MethodInfo) = nullptr;
            void (*setSize)(UnityObject transform, const Unity::Vector2* size, MethodInfo) = nullptr;

            void Widen(UnityObject bar)
            {
                constexpr float widerThanAnyScreen = 4096.0f;
                Unity::Vector2 size{};
                getSize(bar, &size, nullptr);
                size.x = widerThanAnyScreen;
                setSize(bar, &size, nullptr);
            }

            void OnAwake(UnityObject bars, MethodInfo method)
            {
                awakeHook.call<void>(bars, method);
                Widen(FieldAt<UnityObject>(bars, topOffset));
                Widen(FieldAt<UnityObject>(bars, bottomOffset));
            }

            void Install()
            {
                const auto type = Il2Cpp::FindClass("", "BlackBars");
                const auto transform = Il2Cpp::FindClass("UnityEngine", "RectTransform");
                if (Il2Cpp::FindOffset(topOffset, type, "barTop") && Il2Cpp::FindOffset(bottomOffset, type, "barBottom") &&
                    Il2Cpp::FindMethod(getSize, transform, "get_sizeDelta_Injected", 1) &&
                    Il2Cpp::FindMethod(setSize, transform, "set_sizeDelta_Injected", 1))
                    InstallHook(awakeHook, Il2Cpp::FindMethodCode(type, "Awake", 0), OnAwake, "BlackBars.Awake");
            }
        }

        namespace AimCursor
        {
            SafetyHookInline updateHook;
            std::size_t safeZoneOffset = 0;
            Unity::Vector3 zoomedPosition{};

            void OnUpdate(UnityObject cursor, MethodInfo method)
            {
                constexpr float borderPixels = 1.0f;
                const Size frame = WantedFrame();
                FieldAt<Unity::Vector2>(cursor, safeZoneOffset) = { frame.width / 2.0f + borderPixels,
                                                                    frame.height / 2.0f + borderPixels };
                updateHook.call<void>(cursor, method);
                const UnityObject transform = Unity::objects.getTransform(cursor, nullptr);
                Unity::Vector3 position{};
                Unity::objects.getLocalPosition(transform, &position, nullptr);
                if (position == zoomedPosition)
                    return;
                zoomedPosition = { position.x * zoom, position.y * zoom, position.z };
                Unity::objects.setLocalPosition(transform, &zoomedPosition, nullptr);
            }

            void Install()
            {
                const auto type = Il2Cpp::FindClass("", "PersistentAimCursor");
                if (Il2Cpp::FindOffset(safeZoneOffset, type, "safeZone"))
                    InstallHook(updateHook, Il2Cpp::FindMethodCode(type, "Update", 0), OnUpdate, "PersistentAimCursor.Update");
            }
        }

        namespace MenuCursor
        {
            SafetyHookInline updateHook;
            std::size_t safeZoneOffset = 0;
            void* pixelScaleField = nullptr;
            Unity::Vector2 reach{};
            bool shown = false;
            bool locked = false;
            RECT gameLock{};

            void OnUpdate(UnityObject cursor, MethodInfo method)
            {
                reach = FieldAt<Unity::Vector2>(cursor, safeZoneOffset);
                shown = true;
                updateHook.call<void>(cursor, method);
            }

            RECT MenuArea(HWND window)
            {
                int pixelScale = 1;
                Il2Cpp::exports.getStaticValue(pixelScaleField, &pixelScale);
                RECT client{};
                GetClientRect(window, &client);
                MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&client), 2);
                const Size size{ static_cast<int>(2.0f * reach.x * pixelScale), static_cast<int>(2.0f * reach.y * pixelScale) };
                const RECT menu = Window::CenteredArea(size, client);
                RECT area{};
                IntersectRect(&area, &menu, &client);
                return area;
            }

            void LockToMenu()
            {
                const bool wasShown = std::exchange(shown, false);
                if (!wasShown && !locked)
                    return;
                const HWND window = Window::Find();
                const bool focused = window && GetForegroundWindow() == window;
                if (wasShown && focused)
                {
                    if (!locked)
                        GetClipCursor(&gameLock);
                    const RECT area = MenuArea(window);
                    ClipCursor(&area);
                    locked = true;
                }
                else if (locked)
                {
                    ClipCursor(focused ? &gameLock : nullptr);
                    locked = false;
                }
            }

            void Install()
            {
                const auto type = Il2Cpp::FindClass("", "FakeCursor2");
                const auto scaling = Il2Cpp::FindClass("", "ScalingManager");
                pixelScaleField = scaling ? Il2Cpp::exports.getField(scaling, "scale") : nullptr;
                if (pixelScaleField && Il2Cpp::FindOffset(safeZoneOffset, type, "safeZone"))
                    InstallHook(updateHook, Il2Cpp::FindMethodCode(type, "Update", 0), OnUpdate, "FakeCursor2.Update");
            }
        }

        namespace Prompts
        {
            struct Scale
            {
                Unity::Vector3 game;
                Unity::Vector3 applied;
            };

            SafetyHookInline doorHook;
            SafetyHookInline interactionHook;
            SafetyHookInline automaticHook;
            std::size_t interactionTransformOffset = 0;
            std::unordered_map<UnityObject, Scale> scales;

            void UpdateAtScreenSize(SafetyHookInline& hook, UnityObject popup, UnityObject transform, MethodInfo method)
            {
                if (!transform)
                {
                    hook.call<void>(popup, method);
                    return;
                }
                Unity::Vector3 current{};
                if (const auto known = scales.find(popup); known != scales.end())
                {
                    Unity::objects.getLocalScale(transform, &current, nullptr);
                    if (current == known->second.applied)
                        Unity::objects.setLocalScale(transform, &known->second.game, nullptr);
                    scales.erase(known);
                }
                hook.call<void>(popup, method);
                if (zoom == 1.0f)
                    return;
                Unity::objects.getLocalScale(transform, &current, nullptr);
                const Unity::Vector3 scaled{ current.x * zoom, current.y * zoom, current.z * zoom };
                Unity::objects.setLocalScale(transform, &scaled, nullptr);
                scales[popup] = { current, scaled };
            }

            void OnDoor(UnityObject popup, MethodInfo method)
            {
                UpdateAtScreenSize(doorHook, popup, Unity::objects.getTransform(popup, nullptr), method);
            }

            void OnInteraction(UnityObject popup, MethodInfo method)
            {
                UpdateAtScreenSize(interactionHook, popup, FieldAt<UnityObject>(popup, interactionTransformOffset), method);
            }

            void OnAutomatic(UnityObject popup, MethodInfo method)
            {
                const UnityObject transform = IsInWorld(popup) ? Unity::objects.getTransform(popup, nullptr) : nullptr;
                UpdateAtScreenSize(automaticHook, popup, transform, method);
            }

            void Install()
            {
                const auto interaction = Il2Cpp::FindClass("", "interactionPopup");
                const auto update = [](Il2Cpp::Class type) { return Il2Cpp::FindMethodCode(type, "Update", 0); };
                InstallHook(doorHook, update(Il2Cpp::FindClass("", "DoorInteractionPopup")), OnDoor, "DoorInteractionPopup.Update");
                InstallHook(automaticHook, update(Il2Cpp::FindClass("", "AutomaticPopup")), OnAutomatic, "AutomaticPopup.Update");
                if (Il2Cpp::FindOffset(interactionTransformOffset, interaction, "_transform"))
                    InstallHook(interactionHook, update(interaction), OnInteraction, "interactionPopup.Update");
            }
        }

        namespace CameraScroll
        {
            struct Limits
            {
                float negative = 0.0f;
                float positive = 0.0f;

                float Range() const
                {
                    return negative + positive;
                }
            };

            struct Travel
            {
                Limits x;
                Limits y;
            };

            struct Area
            {
                float width;
                float height;
            };

            constexpr float maxZoomOut = 1.25f;
            constexpr float floorHeightOnScreen = 0.576f;

            SafetyHookInline moveHook;
            std::size_t cameraCatcherOffset = 0;
            std::size_t leftOffset = 0;
            std::size_t rightOffset = 0;
            std::size_t downOffset = 0;
            std::size_t upOffset = 0;
            std::size_t targetOffset = 0;
            std::size_t targetXOffset = 0;
            std::size_t targetYOffset = 0;
            bool available = false;

            Area FloorInView(Size frame, float scale)
            {
                return { frame.width * quadUnitsPerPixel * scale, frame.height * quadUnitsPerPixel * scale / floorHeightOnScreen };
            }

            UnityObject CurrentCatcher()
            {
                const UnityObject room = available ? CurrentRoom() : nullptr;
                return room ? FieldAt<UnityObject>(room, cameraCatcherOffset) : nullptr;
            }

            Limits Horizontal(UnityObject catcher)
            {
                return { FieldAt<float>(catcher, leftOffset), FieldAt<float>(catcher, rightOffset) };
            }

            Limits Vertical(UnityObject catcher)
            {
                return { FieldAt<float>(catcher, downOffset), FieldAt<float>(catcher, upOffset) };
            }

            bool RoomExceedsGameView()
            {
                const UnityObject catcher = CurrentCatcher();
                return catcher && (Horizontal(catcher).Range() > 0.0f || Vertical(catcher).Range() > 0.0f);
            }

            float WholeRoomFit()
            {
                const UnityObject catcher = CurrentCatcher();
                const Size frame = WantedFrame();
                if (!Config::ZoomsOut(frame) || !catcher || frame == baseFrame)
                    return 1.0f;
                const Area gameView = FloorInView(baseFrame, 1.0f);
                const Area view = FloorInView(frame, 1.0f);
                const float fit = (std::max)((gameView.width + Horizontal(catcher).Range()) / view.width,
                                             (gameView.height + Vertical(catcher).Range()) / view.height);
                return fit <= maxZoomOut ? (std::max)(1.0f, fit) : 1.0f;
            }

            Limits Narrow(Limits limits, float extraView)
            {
                if (extraView <= 0.0f || limits.Range() <= 0.0f)
                    return limits;
                if (limits.Range() > extraView)
                    return { limits.negative - extraView / 2.0f, limits.positive - extraView / 2.0f };
                const float middle = (limits.positive - limits.negative) / 2.0f;
                return { -middle, middle };
            }

            Travel NarrowedTravel(UnityObject catcher)
            {
                const Area gameView = FloorInView(baseFrame, 1.0f);
                const Area view = FloorInView(WantedFrame(), zoom);
                return { Narrow(Horizontal(catcher), view.width - gameView.width),
                         Narrow(Vertical(catcher), view.height - gameView.height) };
            }

            void SetTravel(UnityObject catcher, const Travel& travel)
            {
                FieldAt<float>(catcher, leftOffset) = travel.x.negative;
                FieldAt<float>(catcher, rightOffset) = travel.x.positive;
                FieldAt<float>(catcher, downOffset) = travel.y.negative;
                FieldAt<float>(catcher, upOffset) = travel.y.positive;
            }

            float MoveIntoLimits(float position, float origin, Limits game, Limits narrowed)
            {
                if (game.Range() <= 0.0f)
                    return position;
                const float inside = std::clamp(position, origin - narrowed.negative, origin + narrowed.positive);
                if (std::abs(inside - position) < quadUnitsPerPixel)
                    return position;
                return std::round(inside / quadUnitsPerPixel) * quadUnitsPerPixel;
            }

            void MoveIntoTravel(UnityObject catcher, const Travel& game, const Travel& narrowed)
            {
                const UnityObject target = FieldAt<UnityObject>(catcher, targetOffset);
                if (!target)
                    return;
                Unity::Vector3 origin{};
                Unity::Vector3 current{};
                Unity::objects.getPosition(Unity::objects.getTransform(catcher, nullptr), &origin, nullptr);
                Unity::objects.getPosition(target, &current, nullptr);
                const Unity::Vector3 wanted{ MoveIntoLimits(current.x, origin.x, game.x, narrowed.x),
                                             MoveIntoLimits(current.y, origin.y, game.y, narrowed.y), current.z };
                if (wanted == current)
                    return;
                FieldAt<float>(catcher, targetXOffset) = wanted.x;
                FieldAt<float>(catcher, targetYOffset) = wanted.y;
                Unity::objects.setPosition(target, &wanted, nullptr);
            }

            void OnMove(UnityObject catcher, MethodInfo method)
            {
                if (!Config::autoZoom || !Config::ZoomsOut(WantedFrame()))
                {
                    moveHook.call<void>(catcher, method);
                    return;
                }
                const Travel game{ Horizontal(catcher), Vertical(catcher) };
                const Travel narrowed = NarrowedTravel(catcher);
                MoveIntoTravel(catcher, game, narrowed);
                SetTravel(catcher, narrowed);
                moveHook.call<void>(catcher, method);
                SetTravel(catcher, game);
            }

            void Install()
            {
                const auto type = Il2Cpp::FindClass("", "NewCameraCatcher");
                available = currentRoomField && Il2Cpp::FindOffset(cameraCatcherOffset, Il2Cpp::FindClass("", "Room"), "cameraCatcher") &&
                            Il2Cpp::FindOffset(leftOffset, type, "maxDistanceLeft") &&
                            Il2Cpp::FindOffset(rightOffset, type, "maxDistanceRight") &&
                            Il2Cpp::FindOffset(downOffset, type, "maxDistanceDown") &&
                            Il2Cpp::FindOffset(upOffset, type, "maxDistanceUp") &&
                            Il2Cpp::FindOffset(targetOffset, type, "CameraTarget") &&
                            Il2Cpp::FindOffset(targetXOffset, type, "X") &&
                            Il2Cpp::FindOffset(targetYOffset, type, "Y") &&
                            InstallHook(moveHook, Il2Cpp::FindMethodCode(type, "percentMovement", 0), OnMove,
                                        "NewCameraCatcher.percentMovement");
            }
        }

        namespace RoomFit
        {
            struct Room
            {
                std::string_view level;
                std::string_view name;
                int reachX;
                int reachY;
            };

            constexpr Room rooms[] = {
                { "BIO_Reeducation", "Aula", 260, 176 },
                { "BIO_Reeducation", "Overlook Bathroom", 223, 150 },
                { "BIO_Reeducation", "Safe Classroom", 227, 169 },
                { "BIO_Reeducation", "South Corridor", 291, 175 },
                { "BIO_Reeducation", "Staff Room", 195, 172 },
                { "BIO_Reeducation", "Surface Access", 291, 178 },
                { "BOS_Adler", "Adlers Study", 164, 181 },
                { "BOS_Adler", "Falkes Bedroom", 196, 176 },
                { "BOS_Adler", "Medical", 225, 137 },
                { "BOS_Adler", "Personell S", 163, 138 },
                { "BOS_Adler", "Reaktor", 180, 145 },
                { "BOS_Adler", "Upper Gallery", 164, 164 },
                { "BOS_Adler", "Yeong Apartment (Save Room)", 236, 154 },
                { "DET_Detention", "Cell A61", 293, 158 },
                { "DET_Detention", "Cell A64", 268, 158 },
                { "DET_Detention", "Elevator Lobby", 259, 174 },
                { "DET_Detention", "Elevator Lobby (Overlook)", 259, 174 },
                { "DET_Detention", "Evidence Storage", 99, 177 },
                { "DET_Detention", "First Aid Room", 164, 119 },
                { "DET_Detention", "Inmate Showers", 163, 175 },
                { "DET_Detention", "Interrogation", 99, 174 },
                { "DET_Detention", "Isolation", 196, 177 },
                { "DET_Detention", "Kitchen", 279, 161 },
                { "DET_Detention", "Lockers", 164, 164 },
                { "DET_Detention", "North West Corridor", 247, 131 },
                { "DET_Detention", "Office", 250, 174 },
                { "DET_Detention", "Rationing", 180, 174 },
                { "DET_Detention", "Registration Office", 135, 178 },
                { "DET_Detention", "South Inmate Bathroom", 116, 167 },
                { "DET_Detention", "Staff Bathroom", 102, 176 },
                { "DET_Detention", "Storage Unit", 214, 176 },
                { "EXC_Mines", "Office", 260, 180 },
                { "LAB_Labyrinth", "Arrival Room", 99, 166 },
                { "LAB_Labyrinth", "Bedroom (Save Room)", 218, 189 },
                { "LAB_Labyrinth", "Falke", 191, 176 },
                { "LAB_Labyrinth", "Meat Ladder Room", 89, 196 },
                { "LAB_Labyrinth", "Mid Ladder Room", 131, 167 },
                { "LAB_Labyrinth", "Morgue Holes", 195, 176 },
                { "LAB_Labyrinth", "OBGYN", 195, 174 },
                { "LAB_Labyrinth", "Organ Music Room", 214, 171 },
                { "LAB_Labyrinth", "Pattern Viewer", 194, 188 },
                { "LAB_Labyrinth", "Radio Room", 195, 152 },
                { "LAB_Labyrinth", "Shrine Room", 131, 176 },
                { "LAB_Labyrinth", "Torture Room", 196, 188 },
                { "LOV_Reeducation", "Aula", 260, 176 },
                { "LOV_Reeducation", "Hole Classroom", 227, 180 },
                { "LOV_Reeducation", "Library", 227, 173 },
                { "LOV_Reeducation", "Overlook Bathroom", 223, 150 },
                { "LOV_Reeducation", "Overlook Office", 100, 160 },
                { "LOV_Reeducation", "Safe Classroom", 227, 168 },
                { "LOV_Reeducation", "South Corridor", 291, 175 },
                { "LOV_Reeducation", "Staff Room", 195, 172 },
                { "LOV_Reeducation", "Surface Access", 291, 174 },
                { "MED_Medical", "Back Office", 291, 143 },
                { "MED_Medical", "Exam Room", 179, 176 },
                { "MED_Medical", "Flooded Bathroom", 174, 171 },
                { "MED_Medical", "Flooded Office", 291, 159 },
                { "MED_Medical", "Flooded Store Room", 290, 172 },
                { "MED_Medical", "HDU 2", 229, 179 },
                { "MED_Medical", "ICU 1", 229, 178 },
                { "MED_Medical", "ICU 2", 229, 178 },
                { "MED_Medical", "Imaging Room", 226, 176 },
                { "MED_Medical", "Incinerator", 195, 218 },
                { "MED_Medical", "Nurse Station", 229, 179 },
                { "MED_Medical", "Pipe Room Upper", 291, 175 },
                { "MED_Medical", "Pump Room", 180, 139 },
                { "MED_Medical", "Reception Office", 291, 143 },
                { "MED_Medical", "Upper Store Room", 232, 135 },
                { "MED_Medical", "Ventilation Room", 163, 175 },
                { "MEM_Memory", "Cryogenics", 163, 178 },
                { "MEM_Memory", "Lower Gallery", 163, 164 },
                { "MEM_Memory", "Maintenance", 226, 182 },
                { "MEM_Memory", "Medical", 226, 138 },
                { "MEM_Memory", "Mess Hall", 163, 147 },
                { "MEM_Memory", "Observation", 163, 163 },
                { "MEM_Memory", "Personell", 163, 137 },
                { "MEM_Memory", "Personell S", 163, 147 },
                { "MEM_Memory", "Reaktor", 179, 144 },
                { "MEM_Memory", "Salvaging", 163, 178 },
                { "MEM_Memory", "Storage", 169, 147 },
                { "MEM_Memory", "Upper Gallery", 163, 164 },
                { "MEM_Memory", "Upper Gallery Hole", 163, 151 },
                { "PEN_Wreck", "Cryogenics", 163, 179 },
                { "PEN_Wreck", "Lower Gallery", 163, 169 },
                { "PEN_Wreck", "Maintenance", 226, 182 },
                { "PEN_Wreck", "Medical", 226, 138 },
                { "PEN_Wreck", "Mess Hall", 163, 141 },
                { "PEN_Wreck", "Personell", 163, 147 },
                { "PEN_Wreck", "Reaktor", 179, 144 },
                { "PEN_Wreck", "Storage", 169, 147 },
                { "PEN_Wreck", "Upper Gallery", 163, 164 },
                { "RES_Residential", "5F Elevator Lobby", 308, 170 },
                { "RES_Residential", "Adlers Bedroom", 164, 172 },
                { "RES_Residential", "Adlers Study", 164, 176 },
                { "RES_Residential", "Briefing Room", 164, 172 },
                { "RES_Residential", "EULR Dorm", 196, 176 },
                { "RES_Residential", "Falkes Bedroom", 196, 176 },
                { "RES_Residential", "Falkes Office", 196, 173 },
                { "RES_Residential", "Falkes Study", 164, 176 },
                { "RES_Residential", "Kolibris Bedroom", 305, 173 },
                { "RES_Residential", "Kolibris Study", 196, 176 },
                { "RES_Residential", "Library", 268, 176 },
                { "RES_Residential", "Maintenance Office", 291, 171 },
                { "RES_Residential", "Management Office", 164, 176 },
                { "RES_Residential", "Mineshaft Access", 243, 166 },
                { "RES_Residential", "Protektor Office", 196, 172 },
                { "RES_Residential", "Rec Room", 212, 176 },
                { "RES_Residential", "Repair Bay", 195, 171 },
                { "RES_Residential", "STAR Dorm", 196, 173 },
                { "RES_Residential", "STAR Dorm North", 196, 173 },
                { "RES_Residential", "Shooting Range", 195, 176 },
                { "RES_Residential", "Workshop", 196, 176 },
                { "ROT_Rotfront", "Backroom", 306, 138 },
                { "ROT_Rotfront", "Backyard", 179, 173 },
                { "ROT_Rotfront", "Blockwart Bedroom (Save Room)", 213, 145 },
                { "ROT_Rotfront", "Blockwart Office", 179, 176 },
                { "ROT_Rotfront", "Book Store", 227, 181 },
                { "ROT_Rotfront", "Butterfly Apartment", 115, 177 },
                { "ROT_Rotfront", "Computer Store (Save Room)", 179, 176 },
                { "ROT_Rotfront", "Cooling Room", 179, 176 },
                { "ROT_Rotfront", "Dark Room", 294, 176 },
                { "ROT_Rotfront", "Dentist Office", 179, 202 },
                { "ROT_Rotfront", "Disinfection Room", 179, 172 },
                { "ROT_Rotfront", "Fire Ladder (Down)", 83, 188 },
                { "ROT_Rotfront", "Garbage Chute (Down)", 83, 176 },
                { "ROT_Rotfront", "Home", 72, 118 },
                { "ROT_Rotfront", "Hospital Room", 229, 178 },
                { "ROT_Rotfront", "Ladder Room (Down)", 83, 198 },
                { "ROT_Rotfront", "Ladder Room (Top)", 122, 118 },
                { "ROT_Rotfront", "Lobby", 262, 183 },
                { "ROT_Rotfront", "Lobby Gallery", 227, 184 },
                { "ROT_Rotfront", "Meat Grinder", 220, 153 },
                { "ROT_Rotfront", "Packstation", 147, 176 },
                { "ROT_Rotfront", "Photo Store", 139, 176 },
                { "ROT_Rotfront", "Student Dorm", 179, 173 },
                { "ROT_Rotfront", "Tooth Apartment", 179, 176 },
                { "ROT_Rotfront", "Train Apartment", 233, 173 },
                { "ROT_Rotfront", "Water Room (Down)", 179, 221 },
                { "ROT_Rotfront", "Water Room (Top)", 179, 141 },
                { "ROT_Rotfront", "Worker Apartment", 245, 176 },
            };

            constexpr float minFit = 0.5f;

            Il2Cpp::String* (*getSceneName)(int scene, MethodInfo) = nullptr;
            std::string level;
            std::size_t roomNameOffset = 0;
            bool available = false;
            bool fitted = false;
            UnityObject currentRoom = nullptr;
            Size currentFrame{};

            float FitOf(UnityObject room)
            {
                const auto* const name = FieldAt<const Il2Cpp::String*>(room, roomNameOffset);
                const auto known = std::ranges::find_if(rooms, [name](const Room& entry) {
                    return entry.level == level && Il2Cpp::Equals(name, entry.name);
                });
                if (CameraScroll::RoomExceedsGameView() || known == std::end(rooms))
                    return CameraScroll::WholeRoomFit();
                const Size frame = WantedFrame();
                const float width = (std::min)(static_cast<float>(frame.width), frame.height * gameAspect);
                return std::clamp(2.0f * (std::max)(known->reachX / width, known->reachY / static_cast<float>(frame.height)), minFit, 1.0f);
            }

            void OnSceneChanged(int scene)
            {
                const Il2Cpp::String* const name = getSceneName ? getSceneName(scene, nullptr) : nullptr;
                level.clear();
                for (int i = 0; name && i < name->length; ++i)
                    level += static_cast<char>(name->characters[i]);
                inRoom = false;
                fitted = false;
                roomFit = 1.0f;
                Prompts::scales.clear();
            }

            void Update()
            {
                const UnityObject room = available ? CurrentRoom() : nullptr;
                const Size frame = WantedFrame();
                if (room != std::exchange(currentRoom, room))
                {
                    fitted = false;
                    roomFit = 1.0f;
                }
                if (frame != std::exchange(currentFrame, frame))
                    fitted = false;
                if (fitted || !room || !RoomIsOnScreen())
                    return;
                inRoom = true;
                fitted = true;
                roomFit = FitOf(room);
                SPDLOG_INFO("Room fit {:.3f}.", roomFit);
            }

            void Install()
            {
                available = currentRoomField && Il2Cpp::FindOffset(roomNameOffset, Il2Cpp::FindClass("", "Room"), "roomName") &&
                            Il2Cpp::FindMethod(getSceneName, Il2Cpp::FindClass("UnityEngine.SceneManagement", "Scene"), "GetNameInternal", 1);
                if (!available)
                    SPDLOG_WARN("Zoom and AutoZoom are not available for this game version.");
            }
        }

        namespace CutsceneFrame
        {
            constexpr float widestSceneAspect = 2.4f;
            constexpr std::string_view framedShots[] = { "LAB_Hatch_1 Hatch Grab", "MED_Adler_11 EV Shot",
                                                         "MED_Adler_14 EV Shot Push" };

            std::vector<UnityObject> cutsceneTypes;
            std::vector<UnityObject> shotTypes;
            std::vector<UnityObject> openingTypes;
            UnityObject rendererType = nullptr;
            UnityObject (*getMaterial)(UnityObject renderer, MethodInfo) = nullptr;
            void (*setTextureScale)(UnityObject material, int textureId, const Unity::Vector2* scale) = nullptr;
            void (*setTextureOffset)(UnityObject material, int textureId, const Unity::Vector2* offset) = nullptr;
            int textureId = 0;
            bool available = false;

            constexpr float unlimited = std::numeric_limits<float>::infinity();

            struct AspectLimits
            {
                float narrowest = 0.0f;
                float widest = unlimited;

                bool operator==(const AspectLimits&) const = default;
            };
            AspectLimits limits;

            std::vector<UnityObject> FindTypes(std::initializer_list<const char*> names)
            {
                std::vector<UnityObject> types;
                for (const char* name : names)
                    if (const UnityObject type = Il2Cpp::TypeOf(Il2Cpp::FindClass("", name)))
                        types.push_back(type);
                return types;
            }

            UnityObject ParentWith(UnityObject camera, const std::vector<UnityObject>& types)
            {
                const auto hasAny = [&types](UnityObject transform) {
                    return std::ranges::any_of(types, [transform](UnityObject type) { return Unity::HasComponent(transform, type); });
                };
                UnityObject transform = Unity::objects.getTransform(camera, nullptr);
                while (transform && !hasAny(transform))
                    transform = Unity::objects.getParent(transform, nullptr);
                return transform;
            }

            bool IsFramed(UnityObject shot)
            {
                const Il2Cpp::String* const name = Unity::objects.getName(shot, nullptr);
                return std::ranges::any_of(framedShots, [name](std::string_view framed) { return Il2Cpp::Equals(name, framed); });
            }

            AspectLimits LimitsNow()
            {
                if (RoomIsOnScreen() && !ParentWith(Unity::cameras.getMain(nullptr), shotTypes))
                    return {};
                AspectLimits found;
                float shotDepth = -unlimited;
                float menuDepth = -unlimited;
                for (const UnityObject camera : activeCameras)
                {
                    const Camera* const entry = Find(camera);
                    if (!entry)
                        continue;
                    const float depth = Unity::cameras.getDepth(camera, nullptr);
                    const UnityObject shot = ParentWith(camera, shotTypes);
                    const bool isOpening = !shot && ParentWith(camera, openingTypes);
                    if (shot || isOpening)
                    {
                        const bool isScene = shot && !Unity::cameras.isOrthographic(camera, nullptr) && !IsFramed(shot);
                        found.widest = isScene || found.widest == widestSceneAspect ? widestSceneAspect : gameAspect;
                        found.narrowest = isOpening ? gameAspect : 0.0f;
                        shotDepth = (std::max)(shotDepth, depth);
                    }
                    else if (entry->coversRoom && !ParentWith(camera, cutsceneTypes))
                        menuDepth = (std::max)(menuDepth, depth);
                }
                return menuDepth > shotDepth ? AspectLimits{} : found;
            }

            bool Changed()
            {
                if (!available)
                    return false;
                const AspectLimits wanted = LimitsNow();
                if (wanted == std::exchange(limits, wanted))
                    return false;
                SPDLOG_INFO("Picture aspect limited to {:.3f}-{:.3f}.", limits.narrowest, limits.widest);
                return true;
            }

            Unity::Vector2 VisiblePart(Size frame)
            {
                return { (std::min)(1.0f, limits.widest / frame.Aspect()),
                         limits.narrowest > 0.0f ? (std::min)(1.0f, frame.Aspect() / limits.narrowest) : 1.0f };
            }

            void Crop(UnityObject quad, Unity::Vector2 part)
            {
                if (!available)
                    return;
                const UnityObject renderer = Unity::objects.getComponent(Unity::objects.getGameObject(quad, nullptr), rendererType);
                const UnityObject material = renderer ? getMaterial(renderer, nullptr) : nullptr;
                if (!material)
                    return;
                const Unity::Vector2 offset{ (1.0f - part.x) / 2.0f, (1.0f - part.y) / 2.0f };
                setTextureScale(material, textureId, &part);
                setTextureOffset(material, textureId, &offset);
            }

            void Install()
            {
                cutsceneTypes = FindTypes({ "CutsceneManager" });
                shotTypes = FindTypes({ "CutsceneCut", "PEN_HoleSnowblind" });
                openingTypes = FindTypes({ "PEN_Awakening", "PEN_Titles" });
                const auto renderer = Il2Cpp::FindClass("UnityEngine", "Renderer");
                int (*propertyToId)(Il2Cpp::String* name, MethodInfo) = nullptr;
                rendererType = Il2Cpp::TypeOf(renderer);
                available = !cutsceneTypes.empty() && !shotTypes.empty() && rendererType &&
                            Il2Cpp::FindMethod(getMaterial, renderer, "get_sharedMaterial", 0) &&
                            Il2Cpp::FindMethod(propertyToId, Il2Cpp::FindClass("UnityEngine", "Shader"), "PropertyToID", 1) &&
                            Il2Cpp::FindInternalCall(setTextureScale, "UnityEngine.Material::SetTextureScaleImpl_Injected") &&
                            Il2Cpp::FindInternalCall(setTextureOffset, "UnityEngine.Material::SetTextureOffsetImpl_Injected");
                if (available)
                    textureId = propertyToId(Il2Cpp::exports.newString("_MainTex"), nullptr);
                else
                    SPDLOG_WARN("Cutscene sides are not cropped for this game version.");
            }
        }

        void FitScreenQuad(UnityObject quad)
        {
            const Size screen = Resolution::Current();
            if (!quad || !screen.IsValid())
                return;
            const Size frame = WantedFrame();
            const float screenUnitsPerPixel = quadUnitsPerPixel * (std::max)(static_cast<float>(screen.width) / frame.width,
                                                                             static_cast<float>(screen.height) / frame.height);
            const Unity::Vector2 visiblePart = CutsceneFrame::VisiblePart(frame);
            const Unity::Vector3 scale{ frame.width * screenUnitsPerPixel * visiblePart.x,
                                        frame.height * screenUnitsPerPixel * visiblePart.y, 1.0f };
            Unity::objects.setLocalScale(quad, &scale, nullptr);
            CutsceneFrame::Crop(quad, visiblePart);
        }

        void OnScreenQuadUpdate(UnityObject scaler, MethodInfo method)
        {
            screenQuadHook.call<void>(scaler, method);
            screenQuad = FieldAt<UnityObject>(scaler, screenQuadOffset);
            FitScreenQuad(screenQuad);
        }

        bool Install()
        {
            if (const auto playerState = Il2Cpp::FindClass("", "PlayerState"))
                currentRoomField = Il2Cpp::exports.getField(playerState, "currentRoom");
            for (const char* name : selfSizingCameras)
                if (const UnityObject type = Il2Cpp::TypeOf(Il2Cpp::FindClass("", name)))
                    selfSizingTypes.push_back(type);
            const auto screenScaler = Il2Cpp::FindClass("", "ScalePPCamera");
            if (selfSizingTypes.empty() || !Il2Cpp::FindOffset(screenQuadOffset, screenScaler, "Screen"))
                return false;
            uiOverlayName = Il2Cpp::exports.newString("UI_overlay");
            Il2Cpp::exports.pinObject(uiOverlayName, false);
            const auto icall = Il2Cpp::FindInternalCallAddress;
            return InstallHook(getSizeHook, icall("UnityEngine.Camera::get_orthographicSize"), OnGetSize,
                               "Camera.get_orthographicSize") &&
                   InstallHook(setSizeHook, icall("UnityEngine.Camera::set_orthographicSize"), OnSetSize,
                               "Camera.set_orthographicSize") &&
                   InstallHook(getFovHook, icall("UnityEngine.Camera::get_fieldOfView"), OnGetFov,
                               "Camera.get_fieldOfView") &&
                   InstallHook(setFovHook, icall("UnityEngine.Camera::set_fieldOfView"), OnSetFov,
                               "Camera.set_fieldOfView") &&
                   InstallHook(setAspectHook, icall("UnityEngine.Camera::set_aspect"), OnSetAspect, "Camera.set_aspect") &&
                   InstallHook(screenQuadHook, Il2Cpp::FindMethodCode(screenScaler, "Update", 0),
                               OnScreenQuadUpdate, "ScalePPCamera.Update") &&
                   (InstallHook(setTargetHook, icall("UnityEngine.Camera::set_targetTexture"), OnSetTarget,
                                "Camera.set_targetTexture"),
                    EventPick::Install(), CutsceneBars::Install(), AimCursor::Install(), MenuCursor::Install(),
                    Prompts::Install(), CameraScroll::Install(), RoomFit::Install(),
                    CutsceneFrame::Install(), true);
        }
    }
}

namespace Intro
{
    namespace
    {
        SafetyHookInline cardsHook;
        SafetyHookInline focusHook;
        void (*skipCards)(UnityObject cards, MethodInfo) = nullptr;
        void (*setRunInBackground)(bool run, MethodInfo) = nullptr;
        bool gameRunsInBackground = false;

        bool OnGetFocused(MethodInfo method)
        {
            return Window::IsHidden() || focusHook.call<bool>(method);
        }

        bool cardsSkipped = false;
        int framesUntilTitle = 0;

        void OnSceneChanged()
        {
            constexpr int settlingFrames = 3;
            if (std::exchange(cardsSkipped, false))
                framesUntilTitle = settlingFrames;
        }

        void OnFrame()
        {
            if (framesUntilTitle == 0 || --framesUntilTitle > 0)
                return;
            Window::Reveal();
            if (setRunInBackground)
                setRunInBackground(gameRunsInBackground, nullptr);
        }

        void OnCardsStart(UnityObject cards, MethodInfo)
        {
            SPDLOG_INFO("Skipping OpeningCards.");
            cardsSkipped = true;
            skipCards(cards, nullptr);
        }

        void Install()
        {
            void (*cancelSplashScreen)() = nullptr;
            if (Il2Cpp::FindInternalCall(cancelSplashScreen, "UnityEngine.Rendering.SplashScreen::CancelSplashScreen"))
                cancelSplashScreen();
            const auto application = Il2Cpp::FindClass("UnityEngine", "Application");
            bool (*getRunInBackground)(MethodInfo) = nullptr;
            if (Il2Cpp::FindMethod(getRunInBackground, application, "get_runInBackground", 0) &&
                Il2Cpp::FindMethod(setRunInBackground, application, "set_runInBackground", 1))
            {
                gameRunsInBackground = getRunInBackground(nullptr);
                setRunInBackground(true, nullptr);
            }
            InstallHook(focusHook, Il2Cpp::FindMethodCode(application, "get_isFocused", 0), OnGetFocused,
                        "Application.get_isFocused");
            const auto cards = Il2Cpp::FindClass("", "OpeningCards");
            if (Il2Cpp::FindMethod(skipCards, cards, "Skip", 0))
                InstallHook(cardsHook, Il2Cpp::FindMethodCode(cards, "Start", 0), OnCardsStart, "OpeningCards.Start");
        }
    }
}

namespace Frame
{
    namespace
    {
        SafetyHookInline beforeCanvasesHook;

        void ToggleZoomOnKey()
        {
            static bool wasDown = false;
            const int toggleKey = Config::autoZoomKey;
            const bool down = toggleKey && (GetAsyncKeyState(toggleKey) & 0x8000) != 0;
            if (down && !wasDown && GetForegroundWindow() == Window::Find())
                Config::ToggleAutoZoom();
            wasDown = down;
        }

        void OnBeforeCanvases(MethodInfo method)
        {
            Resolution::ReapplyIfChanged();
            ToggleZoomOnKey();
            if (Config::enabled)
            {
                View::MenuCursor::LockToMenu();
                View::Update();
            }
            Intro::OnFrame();
            beforeCanvasesHook.call<void>(method);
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

namespace Scenes
{
    namespace
    {
        SafetyHookInline changedHook;

        void OnChanged(int previousScene, int nextScene, MethodInfo method)
        {
            changedHook.call<void>(previousScene, nextScene, method);
            View::RoomFit::OnSceneChanged(nextScene);
            Intro::OnSceneChanged();
        }

        bool Install()
        {
            const auto manager = Il2Cpp::FindClass("UnityEngine.SceneManagement", "SceneManager");
            return InstallHook(changedHook, Il2Cpp::FindMethodCode(manager, "Internal_ActiveSceneChanged", 2), OnChanged,
                               "SceneManager.Internal_ActiveSceneChanged");
        }
    }
}

namespace Startup
{
    namespace
    {
        SafetyHookInline runtimeInvokeHook;
        std::once_flag firstInvoke;

        bool InstallRequiredHooks()
        {
            if (!Unity::ResolveScreen() || !Resolution::Install())
                return false;
            if (Config::enabled && (!Unity::ResolveObjects() || !View::Install()))
                return false;
            if (Config::skipIntro)
                Intro::Install();
            return Scenes::Install() && Frame::Install();
        }

        UnityObject OnRuntimeInvoke(MethodInfo method, UnityObject object, void** arguments, UnityObject* exception)
        {
            std::call_once(firstInvoke, [] {
                if (!InstallRequiredHooks())
                    ReportFailure("SIGNALIS_ARFix: unsupported game version. See SIGNALIS_ARFix.log.");
            });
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
        if (!Il2Cpp::WaitForGameAssembly() || !Il2Cpp::LoadExports() || !Startup::Install())
        {
            ReportFailure("SIGNALIS_ARFix: GameAssembly.dll is not usable. The fix is not active.");
            return 1;
        }
        if (WaitUntil([] { return Window::Find() != nullptr; }))
        {
            if (Config::skipIntro)
                Window::Hide(Window::Find());
            Window::KeepBorderlessForever();
        }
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
        Config::Load(folder / (sFixName + ".ini"));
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
