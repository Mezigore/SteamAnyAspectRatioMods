#include "stdafx.h"
#include "version.h"

#include <d3d11.h>
#ifdef small
#undef small // <rpcndr.h> pulled in by <d3d11.h> defines `small` as `char`
#endif
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <functional>
#include <mutex>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include <safetyhook.hpp>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/basic_file_sink.h>

#pragma comment(lib, "gdi32.lib")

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

    std::uint64_t PackSize(Size size)
    {
        return static_cast<std::uint32_t>(size.width) |
               (static_cast<std::uint64_t>(static_cast<std::uint32_t>(size.height)) << 32);
    }

    Size UnpackSize(std::uint64_t packed)
    {
        return { static_cast<int>(packed & 0xFFFFFFFF), static_cast<int>(packed >> 32) };
    }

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

        constexpr int typeString = 0x0E; // ECMA-335 ELEMENT_TYPE_STRING / IL2CPP_TYPE_STRING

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
            UnityObject (*newObject)(Class type);
            void* (*getField)(Class type, const char* name);
            std::size_t (*getFieldOffset)(void* field);
            std::uint32_t (*pinObject)(UnityObject object, bool pinned);
            void (*getStaticValue)(void* field, void* value);
            Array* (*newArray)(Class elementType, std::uintptr_t length);
            void (*setStaticValue)(void* field, void* value);
            String* (*newString)(const char* text);
            MethodInfo (*getMethods)(Class type, void** iterator);
            const char* (*getMethodName)(MethodInfo method);
            std::uint32_t (*getMethodParamCount)(MethodInfo method);
            const void* (*getMethodParam)(MethodInfo method, std::uint32_t index);
            int (*getTypeEnum)(const void* type);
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

        template <typename Function>
        void LoadOptionalExport(Function& function, const char* name)
        {
            function = reinterpret_cast<Function>(GetProcAddress(gameAssembly, name));
        }

        bool LoadExports()
        {
            const bool required =
                LoadExport(exports.getDomain, "il2cpp_domain_get") &&
                LoadExport(exports.getAssemblies, "il2cpp_domain_get_assemblies") &&
                LoadExport(exports.getImage, "il2cpp_assembly_get_image") &&
                LoadExport(exports.getClass, "il2cpp_class_from_name") &&
                LoadExport(exports.getMethod, "il2cpp_class_get_method_from_name") &&
                LoadExport(exports.classType, "il2cpp_class_get_type") &&
                LoadExport(exports.typeObject, "il2cpp_type_get_object") &&
                LoadExport(exports.resolveInternalCall, "il2cpp_resolve_icall") &&
                LoadExport(exports.runtimeInvoke, "il2cpp_runtime_invoke") &&
                LoadExport(exports.newObject, "il2cpp_object_new") &&
                LoadExport(exports.getField, "il2cpp_class_get_field_from_name") &&
                LoadExport(exports.getFieldOffset, "il2cpp_field_get_offset") &&
                LoadExport(exports.pinObject, "il2cpp_gchandle_new") &&
                LoadExport(exports.getStaticValue, "il2cpp_field_static_get_value") &&
                LoadExport(exports.newArray, "il2cpp_array_new") &&
                LoadExport(exports.setStaticValue, "il2cpp_field_static_set_value");
            if (!required)
                return false;

            LoadOptionalExport(exports.newString, "il2cpp_string_new");
            LoadOptionalExport(exports.getMethods, "il2cpp_class_get_methods");
            LoadOptionalExport(exports.getMethodName, "il2cpp_method_get_name");
            LoadOptionalExport(exports.getMethodParamCount, "il2cpp_method_get_param_count");
            LoadOptionalExport(exports.getMethodParam, "il2cpp_method_get_param");
            LoadOptionalExport(exports.getTypeEnum, "il2cpp_type_get_type");
            return true;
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

        void* FindMethodCodeByParamType(Class type, const char* name, std::uint32_t parameterCount, int firstParamType)
        {
            if (!type || !exports.getMethods || !exports.getMethodName || !exports.getMethodParamCount ||
                !exports.getMethodParam || !exports.getTypeEnum)
                return nullptr;
            void* iterator = nullptr;
            while (const MethodInfo method = exports.getMethods(type, &iterator))
            {
                const char* const methodName = exports.getMethodName(method);
                if (!methodName || std::strcmp(methodName, name) != 0)
                    continue;
                if (exports.getMethodParamCount(method) != parameterCount)
                    continue;
                if (parameterCount > 0)
                {
                    const void* const paramType = exports.getMethodParam(method, 0);
                    if (!paramType || exports.getTypeEnum(paramType) != firstParamType)
                        continue;
                }
                return *static_cast<void**>(method);
            }
            return nullptr;
        }

        template <typename Function>
        bool FindMethod(Function& function, Class type, const char* name, int parameterCount)
        {
            function = reinterpret_cast<Function>(FindMethodCode(type, name, parameterCount));
            if (!function)
                SPDLOG_ERROR("Method {} not found.", name);
            return function != nullptr;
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

        enum class CameraClearFlags : int
        {
            Skybox = 1,
            SolidColor = 2,
            Depth = 3,
            Nothing = 4
        };

        struct Vector3
        {
            float x;
            float y;
            float z;
        };

        struct Quaternion
        {
            float x;
            float y;
            float z;
            float w;
        };

        struct Color
        {
            float r;
            float g;
            float b;
            float a;
        };

        struct ScreenCalls
        {
            int (*getWidth)();
            int (*getHeight)();
            FullScreenMode (*getFullScreenMode)();
            void (*setResolution)(int width, int height, FullScreenMode mode, int refreshRate);
        };
        ScreenCalls screen{};

        struct ObjectMethods
        {
            Il2Cpp::Array* (*findObjects)(UnityObject type, MethodInfo);
            Il2Cpp::String* (*getName)(UnityObject object, MethodInfo);
            UnityObject (*getGameObject)(UnityObject component, MethodInfo);
            UnityObject (*getComponent)(UnityObject gameObject, UnityObject type);
            UnityObject (*getTransform)(UnityObject component, MethodInfo);
            bool (*isChildOf)(UnityObject transform, UnityObject parent, MethodInfo);
            void (*getLocalScale)(UnityObject transform, Vector3* outScale, MethodInfo);
            void (*setLocalScale)(UnityObject transform, const Vector3* scale, MethodInfo);
            void (*getLocalPosition)(UnityObject transform, Vector3* outPos, MethodInfo);
            void (*setLocalPosition)(UnityObject transform, const Vector3* pos, MethodInfo);
            void (*getPosition)(UnityObject transform, Vector3* outPos, MethodInfo);
            void (*setPosition)(UnityObject transform, const Vector3* pos, MethodInfo);
            void (*getRotation)(UnityObject transform, Quaternion* outRot, MethodInfo);
            UnityObject (*findChild)(UnityObject transform, Il2Cpp::String* name, MethodInfo);
            bool (*isAlive)(UnityObject object, MethodInfo);
        };
        ObjectMethods objects{};

        struct CameraMethods
        {
            UnityObject (*getMain)(MethodInfo);
            UnityObject (*getTargetTexture)(UnityObject camera, MethodInfo);
            void (*resetAspect)(UnityObject camera);
            bool (*getOrthographic)(UnityObject camera, MethodInfo);
            CameraClearFlags (*getClearFlags)(UnityObject camera, MethodInfo);
            void (*setClearFlags)(UnityObject camera, CameraClearFlags flags, MethodInfo);
            void (*getBackgroundColor)(UnityObject camera, Color* outColor, MethodInfo);
            void (*setBackgroundColor)(UnityObject camera, const Color* color, MethodInfo);
        };
        CameraMethods cameras{};

        struct TextureMethods
        {
            int (*getWidth)(UnityObject texture, MethodInfo);
            int (*getHeight)(UnityObject texture, MethodInfo);
            void (*setWidth)(UnityObject texture, int width, MethodInfo);
            void (*setHeight)(UnityObject texture, int height, MethodInfo);
            void (*setFilterMode)(UnityObject texture, int filterMode, MethodInfo);
            void (*release)(UnityObject texture, MethodInfo);
            bool (*create)(UnityObject texture, MethodInfo);
        };
        TextureMethods textures{};

        struct SceneMethods
        {
            int (*getBuildIndex)(int sceneHandle, MethodInfo);
            Il2Cpp::String* (*getName)(int sceneHandle, MethodInfo);
        };
        SceneMethods scenes{};

        UnityObject cameraType = nullptr;
        UnityObject skyboxType = nullptr;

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

            const bool required =
                cameraType &&
                FindMethod(objects.findObjects, object, "FindObjectsOfType", 1) &&
                FindMethod(objects.getName, object, "get_name", 0) &&
                FindMethod(objects.getGameObject, component, "get_gameObject", 0) &&
                FindMethod(objects.getTransform, component, "get_transform", 0) &&
                FindMethod(objects.isChildOf, transform, "IsChildOf", 1) &&
                FindMethod(cameras.getMain, camera, "get_main", 0) &&
                Il2Cpp::FindInternalCall(objects.getComponent, "UnityEngine.GameObject::GetComponent") &&
                FindMethod(objects.setLocalScale, transform, "set_localScale", 1) &&
                FindMethod(cameras.getTargetTexture, camera, "get_targetTexture", 0) &&
                Il2Cpp::FindInternalCall(cameras.resetAspect, "UnityEngine.Camera::ResetAspect") &&
                FindMethod(textures.getWidth, texture, "get_width", 0) &&
                FindMethod(textures.getHeight, texture, "get_height", 0) &&
                FindMethod(textures.setWidth, texture, "set_width", 1) &&
                FindMethod(textures.setHeight, texture, "set_height", 1) &&
                FindMethod(textures.release, texture, "Release", 0) &&
                FindMethod(textures.create, texture, "Create", 0);

            skyboxType = Il2Cpp::TypeOf(FindClass("UnityEngine", "Skybox"));
            FindMethod(objects.getLocalScale, transform, "get_localScale_Injected", 1);
            FindMethod(objects.getLocalPosition, transform, "get_localPosition_Injected", 1);
            FindMethod(objects.setLocalPosition, transform, "set_localPosition_Injected", 1);
            FindMethod(objects.getPosition, transform, "get_position_Injected", 1);
            FindMethod(objects.setPosition, transform, "set_position_Injected", 1);
            FindMethod(objects.getRotation, transform, "get_rotation_Injected", 1);
            FindMethod(objects.findChild, transform, "Find", 1);
            FindMethod(objects.isAlive, object, "op_Implicit", 1);
            FindMethod(textures.setFilterMode, FindClass("UnityEngine", "Texture"), "set_filterMode", 1);
            FindMethod(cameras.getOrthographic, camera, "get_orthographic", 0);
            FindMethod(cameras.getClearFlags, camera, "get_clearFlags", 0);
            FindMethod(cameras.setClearFlags, camera, "set_clearFlags", 1);
            FindMethod(cameras.getBackgroundColor, camera, "get_backgroundColor_Injected", 1);
            FindMethod(cameras.setBackgroundColor, camera, "set_backgroundColor", 1);

            if (const auto scene = FindClass("UnityEngine.SceneManagement", "Scene"))
            {
                FindMethod(scenes.getBuildIndex, scene, "GetBuildIndexInternal", 1);
                FindMethod(scenes.getName, scene, "GetNameInternal", 1);
            }

            return required;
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
            return object && (!objects.isAlive || objects.isAlive(object, nullptr));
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

        constexpr float minZoom = 0.5f;
        constexpr float maxZoom = 2.0f;

        enum class AutoZoomMode
        {
            Smart,
            Aspect,
            Classic
        };

        bool enabled = true;
        std::atomic<bool> autoResolution = false;
        std::atomic<bool> borderless = true;
        std::atomic<float> zoom = 1.0f;
        std::atomic<bool> autoZoom = true;
        std::atomic<AutoZoomMode> autoZoomMode = AutoZoomMode::Smart;
        std::atomic<bool> staticFittedRooms = true;
        std::atomic<bool> zoomDarkRooms = false;
        std::atomic<int> autoZoomKey = VK_F10;
        bool skipIntro = true;
        bool blackStartup = true;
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

        std::string ReadAscii(const std::filesystem::path& ini, const wchar_t* section, const wchar_t* key)
        {
            wchar_t wide[32]{};
            GetPrivateProfileStringW(section, key, L"", wide, static_cast<DWORD>(std::size(wide)), ini.c_str());
            std::string text;
            for (const wchar_t* character = wide; *character && *character < 0x80; ++character)
                text.push_back(static_cast<char>(*character));
            return text;
        }

        std::string TrimAndUpper(std::string_view raw)
        {
            while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t'))
                raw.remove_prefix(1);
            while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t'))
                raw.remove_suffix(1);
            std::string upper;
            upper.reserve(raw.size());
            for (const char c : raw)
                upper.push_back(c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c);
            return upper;
        }

        float ReadZoom(const std::filesystem::path& ini, const wchar_t* key, float fallback)
        {
            const std::string text = ReadAscii(ini, L"View", key);
            if (text.empty())
                return fallback;
            float value = 0.0f;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
            if (parsed.ec == std::errc{} && value >= minZoom && value <= maxZoom)
                return value;
            SPDLOG_WARN("View {} must be {}-{}; using {}.", text, minZoom, maxZoom, fallback);
            return fallback;
        }

        int ParseVirtualKey(std::string_view raw, int fallback)
        {
            const std::string upper = TrimAndUpper(raw);
            if (upper.empty())
                return fallback;

            if (upper == "NONE" || upper == "OFF" || upper == "DISABLED")
                return 0;
            if (upper.size() == 1)
            {
                const char c = upper[0];
                if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
                    return static_cast<unsigned char>(c);
                switch (c)
                {
                case '-': return VK_OEM_MINUS;
                case '=': return VK_OEM_PLUS;
                case '[': return VK_OEM_4;
                case ']': return VK_OEM_6;
                case '\\': return VK_OEM_5;
                case ';': return VK_OEM_1;
                case '\'': return VK_OEM_7;
                case ',': return VK_OEM_COMMA;
                case '.': return VK_OEM_PERIOD;
                case '/': return VK_OEM_2;
                case '`':
                case '~': return VK_OEM_3;
                default: break;
                }
            }
            if (upper.size() >= 2 && upper[0] == 'F')
            {
                int n = 0;
                const auto parsed = std::from_chars(upper.data() + 1, upper.data() + upper.size(), n);
                if (parsed.ec == std::errc{} && parsed.ptr == upper.data() + upper.size() && n >= 1 && n <= 24)
                    return VK_F1 + (n - 1);
            }
            if (upper.starts_with("NUMPAD") || upper.starts_with("NUM"))
            {
                const std::size_t prefix = upper.starts_with("NUMPAD") ? 6 : 3;
                int n = -1;
                const auto parsed = std::from_chars(upper.data() + prefix, upper.data() + upper.size(), n);
                if (parsed.ec == std::errc{} && parsed.ptr == upper.data() + upper.size() && n >= 0 && n <= 9)
                    return VK_NUMPAD0 + n;
            }
            if (upper.starts_with("0X"))
            {
                int vk = 0;
                const auto parsed = std::from_chars(upper.data() + 2, upper.data() + upper.size(), vk, 16);
                if (parsed.ec == std::errc{} && parsed.ptr == upper.data() + upper.size() && vk >= 0 && vk <= 254)
                    return vk;
            }

            struct NamedKey { const char* name; int vk; };
            constexpr NamedKey namedKeys[] = {
                { "INSERT", VK_INSERT }, { "INS", VK_INSERT },
                { "DELETE", VK_DELETE }, { "DEL", VK_DELETE },
                { "HOME", VK_HOME }, { "END", VK_END },
                { "PAGEUP", VK_PRIOR }, { "PGUP", VK_PRIOR },
                { "PAGEDOWN", VK_NEXT }, { "PGDN", VK_NEXT },
                { "PAUSE", VK_PAUSE }, { "SCROLLLOCK", VK_SCROLL },
                { "TAB", VK_TAB }, { "CAPSLOCK", VK_CAPITAL },
                { "SPACE", VK_SPACE }, { "BACKSPACE", VK_BACK },
                { "ENTER", VK_RETURN }, { "RETURN", VK_RETURN },
                { "UP", VK_UP }, { "DOWN", VK_DOWN },
                { "LEFT", VK_LEFT }, { "RIGHT", VK_RIGHT },
                { "MINUS", VK_OEM_MINUS }, { "PLUS", VK_OEM_PLUS }, { "EQUALS", VK_OEM_PLUS },
                { "BRACKETLEFT", VK_OEM_4 }, { "BRACKETRIGHT", VK_OEM_6 },
                { "BACKSLASH", VK_OEM_5 }, { "SEMICOLON", VK_OEM_1 },
                { "QUOTE", VK_OEM_7 }, { "COMMA", VK_OEM_COMMA },
                { "PERIOD", VK_OEM_PERIOD }, { "SLASH", VK_OEM_2 },
                { "GRAVE", VK_OEM_3 }, { "TILDE", VK_OEM_3 }
            };
            for (const auto& entry : namedKeys)
                if (upper == entry.name)
                    return entry.vk;

            SPDLOG_WARN("Unknown View AutoZoomKey '{}'; using default (VK 0x{:02X}).", raw, fallback);
            return fallback;
        }

        const char* AutoZoomModeName(AutoZoomMode mode)
        {
            switch (mode)
            {
            case AutoZoomMode::Smart: return "Smart";
            case AutoZoomMode::Aspect: return "Aspect";
            case AutoZoomMode::Classic: return "Classic";
            }
            return "Smart";
        }

        AutoZoomMode ParseAutoZoomMode(std::string_view raw, AutoZoomMode fallback)
        {
            const std::string upper = TrimAndUpper(raw);
            if (upper.empty())
                return fallback;

            if (upper == "SMART" || upper == "BOTH" || upper == "FULL")
                return AutoZoomMode::Smart;
            if (upper == "ASPECT" || upper == "FIXED" || upper == "RATIO")
                return AutoZoomMode::Aspect;
            if (upper == "CLASSIC" || upper == "ZOOMIN" || upper == "OG")
                return AutoZoomMode::Classic;

            SPDLOG_WARN("View AutoZoomMode '{}' is unknown (use Smart, Aspect, or Classic); using {}.",
                        raw, AutoZoomModeName(fallback));
            return fallback;
        }

        AutoZoomMode ReadAutoZoomMode(const std::filesystem::path& ini, AutoZoomMode fallback)
        {
            return ParseAutoZoomMode(ReadAscii(ini, L"View", L"AutoZoomMode"), fallback);
        }

        AutoZoomMode GetAutoZoomMode()
        {
            return autoZoomMode.load();
        }

        int ReadAutoZoomKey(const std::filesystem::path& ini, int fallback)
        {
            return ParseVirtualKey(ReadAscii(ini, L"View", L"AutoZoomKey"), fallback);
        }

        int AutoZoomKey()
        {
            return autoZoomKey.load();
        }

        float Zoom()
        {
            return zoom.load();
        }

        void ToggleAutoZoom()
        {
            autoZoom = !autoZoom;
            SPDLOG_INFO("AutoZoom {} (mode={}).", autoZoom.load(), AutoZoomModeName(GetAutoZoomMode()));
        }

        std::optional<Size> ReadCustomResolution(const std::filesystem::path& ini)
        {
            const Size size{ static_cast<int>(GetPrivateProfileIntW(L"Resolution", L"Width", 0, ini.c_str())),
                             static_cast<int>(GetPrivateProfileIntW(L"Resolution", L"Height", 0, ini.c_str())) };
            if (!size.IsValid() || size.width > maxDimension || size.height > maxDimension)
                return std::nullopt;
            if (RunningOnMacOS())
            {
                SPDLOG_INFO("macOS host: using the screen size instead of {}x{}.", size.width, size.height);
                return std::nullopt;
            }
            return size;
        }

        std::optional<Size> CustomResolution()
        {
            const Size size = UnpackSize(packedResolution.load());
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
            const bool autoRes = ReadBool(iniPath, L"Resolution", L"AutoResolution", false);
            autoResolution = autoRes;
            borderless = ReadBool(iniPath, L"Resolution", L"Borderless", true);
            const Size size = autoRes ? Size{} : ReadCustomResolution(iniPath).value_or(Size{});
            packedResolution = PackSize(size);
            zoom = ReadZoom(iniPath, L"Zoom", 1.0f);
            autoZoom = ReadBool(iniPath, L"View", L"AutoZoom", true);
            autoZoomMode = ReadAutoZoomMode(iniPath, AutoZoomMode::Smart);
            staticFittedRooms = ReadBool(iniPath, L"View", L"StaticFittedRooms", true);
            zoomDarkRooms = ReadBool(iniPath, L"View", L"AutoZoomDarkRooms", false);
            autoZoomKey = ReadAutoZoomKey(iniPath, VK_F10);
            SPDLOG_INFO("AutoResolution={}, Borderless={}, Resolution={}x{} (0 = auto/screen), Zoom={:.3f}, AutoZoom={}, AutoZoomMode={}, StaticFittedRooms={}, AutoZoomKey=0x{:02X}.",
                        autoRes, borderless.load(), size.width, size.height, zoom.load(), autoZoom.load(),
                        AutoZoomModeName(autoZoomMode.load()), staticFittedRooms.load(), autoZoomKey.load());
        }

        void Load(const std::filesystem::path& ini)
        {
            iniPath = ini;
            loadedWriteTime = WriteTime();
            enabled = ReadBool(ini, L"AspectRatio", L"Enabled", true);
            skipIntro = ReadBool(ini, L"Intro", L"Skip", true);
            blackStartup = ReadBool(ini, L"Intro", L"BlackScreen", true);
            SPDLOG_INFO("AspectRatio Enabled={}, Intro Skip={}, BlackScreen={}.", enabled, skipIntro, blackStartup);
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
        constexpr LONG_PTR frameStyles = WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
        constexpr DWORD frameExStyles = WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME;

        SafetyHookInline createWindowHook;
        SafetyHookInline setWindowLongPtrHook;
        SafetyHookInline setWindowPosHook;
        std::atomic<HWND> createdWindow = nullptr;
        std::atomic<std::uint64_t> packedAutoSize = 0;
        std::atomic<bool> windowCloaked = false;
        std::atomic<ULONGLONG> cloakedAt = 0;
        std::atomic<bool> startupActive = false;

        void RecordAutoSize(Size size)
        {
            if (size.IsValid() && size.width <= Config::maxDimension && size.height <= Config::maxDimension)
                packedAutoSize.store(PackSize(size), std::memory_order_release);
        }

        std::optional<Size> AutoSize()
        {
            const Size size = UnpackSize(packedAutoSize.load(std::memory_order_acquire));
            return size.IsValid() ? std::optional<Size>(size) : std::nullopt;
        }

        bool WantsBorderless()
        {
            return Config::borderless.load() || (!Config::autoResolution.load() && !Config::CustomResolution());
        }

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
            if (const HWND known = createdWindow.load(std::memory_order_acquire); known && IsWindow(known))
                return known;
            HWND window = nullptr;
            EnumWindows(StoreIfGameWindow, reinterpret_cast<LPARAM>(&window));
            return window;
        }

        RECT MonitorAreaFromHandle(HMONITOR monitor)
        {
            MONITORINFO info{ sizeof(info) };
            return monitor && GetMonitorInfoW(monitor, &info) ? info.rcMonitor : RECT{};
        }

        RECT MonitorArea(HWND window)
        {
            const HMONITOR monitor = window ? MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)
                                            : MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
            return MonitorAreaFromHandle(monitor);
        }

        RECT MonitorAreaForPoint(POINT point)
        {
            const HMONITOR monitor = MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST);
            return MonitorAreaFromHandle(monitor);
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

        Size WantedSizeForMonitor(const RECT& monitorRect)
        {
            const Size monitor = SizeOf(monitorRect);
            const auto custom = Config::CustomResolution();
            if (!custom || !monitor.IsValid())
                return monitor;
            return ShrinkToFit(*custom, monitor);
        }

        Size WantedSize(HWND window)
        {
            return WantedSizeForMonitor(MonitorArea(window));
        }

        RECT CenteredArea(Size size, const RECT& bounds)
        {
            const Size outer = SizeOf(bounds);
            const LONG left = bounds.left + (outer.width - size.width) / 2;
            const LONG top = bounds.top + (outer.height - size.height) / 2;
            return { left, top, left + size.width, top + size.height };
        }

        Size AdjustForFrame(Size clientSize, DWORD style, DWORD exStyle)
        {
            RECT rect{ 0, 0, clientSize.width, clientSize.height };
            using AdjustForDpiFn = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
            using GetSystemDpiFn = UINT(WINAPI*)();
            const HMODULE user32 = GetModuleHandleW(L"user32.dll");
            const auto adjustForDpi = user32
                ? reinterpret_cast<AdjustForDpiFn>(GetProcAddress(user32, "AdjustWindowRectExForDpi"))
                : nullptr;
            const auto getSystemDpi = user32
                ? reinterpret_cast<GetSystemDpiFn>(GetProcAddress(user32, "GetDpiForSystem"))
                : nullptr;
            if (adjustForDpi && getSystemDpi)
                adjustForDpi(&rect, style, FALSE, exStyle, getSystemDpi());
            else
                AdjustWindowRectEx(&rect, style, FALSE, exStyle);
            return SizeOf(rect);
        }

        HRESULT SetDwmAttribute(HWND window, DWORD attribute, BOOL value)
        {
            using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
            HMODULE dwmapi = GetModuleHandleW(L"dwmapi.dll");
            if (!dwmapi)
                dwmapi = LoadLibraryW(L"dwmapi.dll");
            const auto setAttribute = dwmapi
                ? reinterpret_cast<DwmSetWindowAttributeFn>(GetProcAddress(dwmapi, "DwmSetWindowAttribute"))
                : nullptr;
            if (!setAttribute)
                return E_NOINTERFACE;
            return setAttribute(window, attribute, &value, sizeof(value));
        }

        void ApplyDarkTitleBar(HWND window)
        {
            if (!window || !Config::skipIntro || !Config::blackStartup)
                return;
            constexpr DWORD dwmwaUseImmersiveDarkMode = 20;
            SetDwmAttribute(window, dwmwaUseImmersiveDarkMode, TRUE);
        }

        bool IsCloaked()
        {
            return windowCloaked.load(std::memory_order_acquire);
        }

        void Cloak(HWND window)
        {
            if (!window || !Config::skipIntro || !Config::blackStartup)
                return;
            constexpr DWORD dwmwaCloak = 13;
            if (SUCCEEDED(SetDwmAttribute(window, dwmwaCloak, TRUE)))
            {
                cloakedAt.store(GetTickCount64(), std::memory_order_relaxed);
                windowCloaked.store(true, std::memory_order_release);
                SPDLOG_INFO("Cloaked Unity window during startup.");
            }
        }

        void Uncloak([[maybe_unused]] const char* reason)
        {
            if (!windowCloaked.exchange(false, std::memory_order_acq_rel))
                return;
            if (const HWND window = Find())
            {
                constexpr DWORD dwmwaCloak = 13;
                SetDwmAttribute(window, dwmwaCloak, FALSE);
                SPDLOG_INFO("Uncloaked Unity window ({}).", reason);
            }
        }

        void PaintBlack(HWND window)
        {
            if (!window || !Config::skipIntro || !Config::blackStartup)
                return;
            const auto blackBrush = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
            SetClassLongPtrW(window, GCLP_HBRBACKGROUND, reinterpret_cast<LONG_PTR>(blackBrush));
            RECT client{};
            if (GetClientRect(window, &client) && !IsRectEmpty(&client))
            {
                if (const HDC dc = GetDC(window))
                {
                    FillRect(dc, &client, blackBrush);
                    ReleaseDC(window, dc);
                }
            }
        }

        LONG_PTR SetWindowLongPtrDirect(HWND window, int index, LONG_PTR value)
        {
            return setWindowLongPtrHook
                ? setWindowLongPtrHook.unsafe_call<LONG_PTR>(window, index, value)
                : SetWindowLongPtrW(window, index, value);
        }

        BOOL SetWindowPosDirect(HWND window, HWND insertAfter, int x, int y, int cx, int cy, UINT flags)
        {
            return setWindowPosHook
                ? setWindowPosHook.unsafe_call<BOOL>(window, insertAfter, x, y, cx, cy, flags)
                : SetWindowPos(window, insertAfter, x, y, cx, cy, flags);
        }

        HWND WINAPI OnCreateWindowExW(DWORD exStyle, LPCWSTR className, LPCWSTR windowName, DWORD style,
                                      int x, int y, int width, int height, HWND parent, HMENU menu,
                                      HINSTANCE instance, LPVOID param)
        {
            const bool isGameWindow = className && !IS_INTRESOURCE(className) &&
                                      _wcsicmp(className, unityWindowClass) == 0 &&
                                      !parent && (style & WS_CHILD) == 0 &&
                                      width != 0 && height != 0;
            if (isGameWindow)
            {
                const bool hasCoords = x != CW_USEDEFAULT && y != CW_USEDEFAULT &&
                                       width != CW_USEDEFAULT && height != CW_USEDEFAULT;
                const RECT monitor = hasCoords
                    ? MonitorAreaForPoint({ x + width / 2, y + height / 2 })
                    : MonitorArea(nullptr);
                const bool wantBorderless = WantsBorderless();

                if (!Config::autoResolution.load())
                {
                    const Size wanted = WantedSizeForMonitor(monitor);
                    if (wanted.IsValid())
                    {
                        if (wantBorderless)
                        {
                            style = (style & ~static_cast<DWORD>(frameStyles)) | WS_POPUP;
                            exStyle &= ~frameExStyles;
                            const RECT area = CenteredArea(wanted, monitor);
                            x = area.left;
                            y = area.top;
                            width = wanted.width;
                            height = wanted.height;
                        }
                        else
                        {
                            const Size outer = AdjustForFrame(wanted, style, exStyle);
                            const RECT area = CenteredArea(outer, monitor);
                            x = area.left;
                            y = area.top;
                            width = outer.width;
                            height = outer.height;
                        }
                    }
                }
                else if (wantBorderless)
                {
                    // Unity initially creates a small 320x240 placeholder window and resizes it via
                    // SetWindowPos before showing it. Strip the frame here, but do not lock AutoSize
                    // to the placeholder dimensions.
                    style = (style & ~static_cast<DWORD>(frameStyles)) | WS_POPUP;
                    exStyle &= ~frameExStyles;
                }
            }

            const HWND window = createWindowHook.unsafe_call<HWND>(
                exStyle, className, windowName, style, x, y, width, height, parent, menu, instance, param);
            if (isGameWindow && window)
            {
                createdWindow.store(window, std::memory_order_release);
                ApplyDarkTitleBar(window);
                PaintBlack(window);
                Cloak(window);
                SPDLOG_INFO("Created Unity window {}x{} at {},{} ({}).", width, height, x, y,
                            (style & static_cast<DWORD>(frameStyles)) ? "framed" : "borderless");
            }
            return window;
        }

        LONG_PTR WINAPI OnSetWindowLongPtrW(HWND window, int index, LONG_PTR newLong)
        {
            if (window && window == createdWindow.load(std::memory_order_acquire) &&
                index == GWL_STYLE && WantsBorderless())
            {
                newLong = (newLong & ~frameStyles) | WS_POPUP;
            }
            return setWindowLongPtrHook.unsafe_call<LONG_PTR>(window, index, newLong);
        }

        BOOL WINAPI OnSetWindowPos(HWND window, HWND insertAfter, int x, int y, int cx, int cy, UINT flags)
        {
            const bool isGameWindow = window && window == createdWindow.load(std::memory_order_acquire);
            if (isGameWindow && !(flags & SWP_NOSIZE) && cx > 0 && cy > 0 && !IsIconic(window) && WantsBorderless())
            {
                const RECT monitor = MonitorArea(window);
                const Size monitorSize = SizeOf(monitor);
                Size target{};
                if (!Config::autoResolution.load())
                {
                    target = WantedSizeForMonitor(monitor);
                }
                else if (const auto recorded = AutoSize())
                {
                    target = monitorSize.IsValid() ? ShrinkToFit(*recorded, monitorSize) : *recorded;
                }
                if (target.IsValid())
                {
                    const RECT area = CenteredArea(target, monitor);
                    x = area.left;
                    y = area.top;
                    cx = target.width;
                    cy = target.height;
                    flags &= ~SWP_NOMOVE;
                }
            }
            const BOOL ok = setWindowPosHook.unsafe_call<BOOL>(window, insertAfter, x, y, cx, cy, flags);
            if (ok && isGameWindow && !(flags & SWP_NOSIZE) && cx > 0 && cy > 0 &&
                startupActive.load(std::memory_order_acquire))
            {
                PaintBlack(window);
            }
            return ok;
        }

        void InstallEarlyHooks()
        {
            const HMODULE user32 = GetModuleHandleW(L"user32.dll");
            if (!user32)
                return;
            InstallHook(createWindowHook, reinterpret_cast<void*>(GetProcAddress(user32, "CreateWindowExW")),
                        OnCreateWindowExW, "user32!CreateWindowExW");
            InstallHook(setWindowLongPtrHook, reinterpret_cast<void*>(GetProcAddress(user32, "SetWindowLongPtrW")),
                        OnSetWindowLongPtrW, "user32!SetWindowLongPtrW");
            InstallHook(setWindowPosHook, reinterpret_cast<void*>(GetProcAddress(user32, "SetWindowPos")),
                        OnSetWindowPos, "user32!SetWindowPos");
        }

        void MakeBorderless(HWND window, Size size)
        {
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
                SetWindowLongPtrDirect(window, GWL_STYLE, (style & ~frameStyles) | WS_POPUP);
            SetWindowPosDirect(window, nullptr, wanted.left, wanted.top, size.width, size.height,
                               SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
            SPDLOG_INFO("Borderless window {}x{} at {},{}.", size.width, size.height, wanted.left, wanted.top);
        }

        void SyncBorderless(HWND window)
        {
            if (!window || IsIconic(window) || !WantsBorderless())
                return;
            if (Config::autoResolution)
            {
                const Size monitor = SizeOf(MonitorArea(window));
                if (const auto recorded = AutoSize())
                {
                    const Size target = monitor.IsValid() ? ShrinkToFit(*recorded, monitor) : *recorded;
                    if (target.IsValid())
                        MakeBorderless(window, target);
                }
                else
                {
                    RECT client{};
                    if (GetClientRect(window, &client))
                    {
                        Size target = SizeOf(client);
                        if (target.width >= 640 && target.height >= 360)
                        {
                            if (monitor.IsValid())
                                target = ShrinkToFit(target, monitor);
                            MakeBorderless(window, target);
                        }
                    }
                }
            }
            else
            {
                MakeBorderless(window, WantedSize(window));
            }
        }

        void KeepBorderlessForever()
        {
            constexpr ULONGLONG maxCloakMilliseconds = 15000;
            bool paintedFallback = false;
            for (;; Sleep(250))
            {
                if (IsCloaked() && GetTickCount64() - cloakedAt.load(std::memory_order_relaxed) > maxCloakMilliseconds)
                    Uncloak("startup timeout");
                const HWND window = Find();
                if (!window || !IsWindowVisible(window))
                    continue;
                if (!paintedFallback)
                {
                    paintedFallback = true;
                    ApplyDarkTitleBar(window);
                    if (Config::skipIntro && Config::blackStartup)
                        SetClassLongPtrW(window, GCLP_HBRBACKGROUND,
                                         reinterpret_cast<LONG_PTR>(GetStockObject(BLACK_BRUSH)));
                }
                SyncBorderless(window);
            }
        }
    }
}

namespace StartupBlack
{
    namespace
    {
        constexpr std::size_t clearRenderTargetViewSlot = 50; // ID3D11DeviceContext::ClearRenderTargetView
        constexpr ULONGLONG maxClearFilterMilliseconds = 30000;
        constexpr int firstGameplaySceneBuildIndex = 2; // 0 = StartupPC, 1 = OpeningCard, 5 = MainMenu

        SafetyHookInline registerClassHook;
        SafetyHookInline createDeviceHook;
        SafetyHookInline clearRtvHook;
        SafetyHookInline isFocusedHook;
        std::mutex clearHookMutex;
        bool clearHookInstalled = false;

        std::atomic<bool> suppressWhiteClears = false;
        std::atomic<bool> inStartupScene = false;
        std::atomic<int> uncloakFramesLeft = 0;
        std::atomic<ULONGLONG> startedAt = 0;

        bool Enabled()
        {
            return Config::skipIntro && Config::blackStartup;
        }

        void STDMETHODCALLTYPE OnClearRenderTargetView(ID3D11DeviceContext* context,
                                                       ID3D11RenderTargetView* view,
                                                       const FLOAT color[4])
        {
            if (suppressWhiteClears.load(std::memory_order_acquire) && color)
            {
                if (GetTickCount64() - startedAt.load(std::memory_order_relaxed) > maxClearFilterMilliseconds)
                {
                    suppressWhiteClears.store(false, std::memory_order_release);
                }
                else if (color[0] > 0.9f && color[1] > 0.9f && color[2] > 0.9f)
                {
                    const FLOAT black[4] = { 0.0f, 0.0f, 0.0f, color[3] };
                    clearRtvHook.unsafe_call<void>(context, view, black);
                    return;
                }
            }
            clearRtvHook.unsafe_call<void>(context, view, color);
        }

        void HookContextClear(ID3D11DeviceContext* context)
        {
            if (!context)
                return;
            std::lock_guard lock(clearHookMutex);
            if (clearHookInstalled)
                return;
            void** const vtable = *reinterpret_cast<void***>(context);
            if (!vtable || !vtable[clearRenderTargetViewSlot])
                return;
            if (InstallHook(clearRtvHook, vtable[clearRenderTargetViewSlot], OnClearRenderTargetView,
                            "ID3D11DeviceContext::ClearRenderTargetView"))
                clearHookInstalled = true;
        }

        HRESULT WINAPI OnD3D11CreateDevice(IDXGIAdapter* adapter,
                                           D3D_DRIVER_TYPE driverType,
                                           HMODULE software,
                                           UINT flags,
                                           const D3D_FEATURE_LEVEL* featureLevels,
                                           UINT featureLevelCount,
                                           UINT sdkVersion,
                                           ID3D11Device** device,
                                           D3D_FEATURE_LEVEL* featureLevel,
                                           ID3D11DeviceContext** immediateContext)
        {
            const HRESULT result = createDeviceHook.unsafe_call<HRESULT>(
                adapter, driverType, software, flags, featureLevels, featureLevelCount,
                sdkVersion, device, featureLevel, immediateContext);
            if (SUCCEEDED(result) && driverType != D3D_DRIVER_TYPE_NULL &&
                suppressWhiteClears.load(std::memory_order_acquire))
            {
                if (immediateContext && *immediateContext)
                {
                    HookContextClear(*immediateContext);
                }
                else if (device && *device)
                {
                    ID3D11DeviceContext* context = nullptr;
                    (*device)->GetImmediateContext(&context);
                    if (context)
                    {
                        HookContextClear(context);
                        context->Release();
                    }
                }
            }
            return result;
        }

        ATOM WINAPI OnRegisterClassExW(const WNDCLASSEXW* windowClass)
        {
            if (windowClass && windowClass->lpszClassName && !IS_INTRESOURCE(windowClass->lpszClassName) &&
                _wcsicmp(windowClass->lpszClassName, unityWindowClass) == 0)
            {
                WNDCLASSEXW modified = *windowClass;
                modified.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
                SPDLOG_INFO("Set black background brush on {} class.", "UnityWndClass");
                return registerClassHook.unsafe_call<ATOM>(&modified);
            }
            return registerClassHook.unsafe_call<ATOM>(windowClass);
        }

        void InstallEarlyHooks()
        {
            if (!Enabled())
                return;
            startedAt.store(GetTickCount64(), std::memory_order_relaxed);
            suppressWhiteClears.store(true, std::memory_order_release);
            inStartupScene.store(true, std::memory_order_release);
            Window::startupActive.store(true, std::memory_order_release);

            if (const HMODULE user32 = GetModuleHandleW(L"user32.dll"))
                InstallHook(registerClassHook, reinterpret_cast<void*>(GetProcAddress(user32, "RegisterClassExW")),
                            OnRegisterClassExW, "user32!RegisterClassExW");

            HMODULE d3d11 = GetModuleHandleW(L"d3d11.dll");
            if (!d3d11)
                d3d11 = LoadLibraryW(L"d3d11.dll");
            if (d3d11)
                InstallHook(createDeviceHook, reinterpret_cast<void*>(GetProcAddress(d3d11, "D3D11CreateDevice")),
                            OnD3D11CreateDevice, "d3d11!D3D11CreateDevice");
        }

        // StartupInitializer waits for Application.isFocused before leaving StartupPC.
        // Reporting focused while the window is DWM-cloaked ensures boot never stalls.
        bool OnGetIsFocused(MethodInfo method)
        {
            if (Window::IsCloaked())
                return true;
            return isFocusedHook.call<bool>(method);
        }

        void InstallManagedHooks()
        {
            if (!Enabled())
                return;
            void (*cancelSplash)() = nullptr;
            if (Il2Cpp::FindInternalCall(cancelSplash, "UnityEngine.Rendering.SplashScreen::CancelSplashScreen"))
            {
                cancelSplash();
                SPDLOG_INFO("Canceled Unity splash screen.");
            }
            if (const auto app = Il2Cpp::FindClass("UnityEngine", "Application"))
                InstallHook(isFocusedHook, Il2Cpp::FindMethodCode(app, "get_isFocused", 0),
                            OnGetIsFocused, "Application.get_isFocused");
        }

        // Keeps StartupPC / OpeningCard cameras clearing to black even if the game starts unfocused
        // and waits on StartupPC before loading MainMenu.
        // Never touch Depth/Nothing overlay cameras (e.g. persistent DontDestroyOnLoad UI cameras)
        // or non-white cameras.
        void DarkenStartupCameras()
        {
            if (!inStartupScene.load(std::memory_order_relaxed))
                return;
            if (!Unity::cameraType || !Unity::objects.findObjects ||
                !Unity::cameras.getClearFlags || !Unity::cameras.setClearFlags ||
                !Unity::cameras.getBackgroundColor || !Unity::cameras.setBackgroundColor ||
                !Unity::cameras.getTargetTexture)
                return;
            constexpr Unity::Color black{ 0.0f, 0.0f, 0.0f, 1.0f };
            Il2Cpp::Array* const all = Unity::objects.findObjects(Unity::cameraType, nullptr);
            for (std::uintptr_t i = 0; all && i < all->length; ++i)
            {
                const UnityObject camera = all->items[i];
                if (!camera)
                    continue;
                const auto flags = Unity::cameras.getClearFlags(camera, nullptr);
                if (flags != Unity::CameraClearFlags::Skybox && flags != Unity::CameraClearFlags::SolidColor)
                    continue;
                const UnityObject target = Unity::cameras.getTargetTexture(camera, nullptr);
                if (target)
                {
                    const Il2Cpp::String* const name = Unity::objects.getName(target, nullptr);
                    if (!Il2Cpp::Equals(name, "MainScreen"))
                        continue;
                }
                Unity::Color current{};
                Unity::cameras.getBackgroundColor(camera, &current, nullptr);
                if (current.r <= 0.8f || current.g <= 0.8f || current.b <= 0.8f)
                    continue;
                Unity::cameras.setClearFlags(camera, Unity::CameraClearFlags::SolidColor, nullptr);
                Unity::cameras.setBackgroundColor(camera, &black, nullptr);
            }
        }

        void Finish([[maybe_unused]] const char* reason, bool immediateUncloak = true)
        {
            inStartupScene.store(false, std::memory_order_release);
            Window::startupActive.store(false, std::memory_order_release);
            if (suppressWhiteClears.exchange(false, std::memory_order_acq_rel))
                SPDLOG_INFO("Startup white-flash suppression ended ({}).", reason);
            if (immediateUncloak)
            {
                uncloakFramesLeft.store(0, std::memory_order_release);
                Window::Uncloak(reason);
            }
            else if (Window::IsCloaked())
            {
                // Wait 2 MainMenu frames so MainScreen and the final borderless window rect
                // settle completely before revealing the window.
                uncloakFramesLeft.store(2, std::memory_order_release);
            }
        }

        void TickUncloak()
        {
            const int remaining = uncloakFramesLeft.load(std::memory_order_acquire);
            if (remaining <= 0)
                return;
            if (uncloakFramesLeft.fetch_sub(1, std::memory_order_acq_rel) == 1)
            {
                if (const HWND window = Window::Find())
                    Window::SyncBorderless(window);
                Window::Uncloak("MainMenu ready");
            }
        }

        void OnSceneChanged(int nextScene)
        {
            if (!inStartupScene.load(std::memory_order_relaxed) && !suppressWhiteClears.load(std::memory_order_relaxed))
                return;
            if (Unity::scenes.getBuildIndex)
            {
                const int buildIndex = Unity::scenes.getBuildIndex(nextScene, nullptr);
                if (buildIndex >= firstGameplaySceneBuildIndex)
                    Finish("active scene transitioned past startup", false);
                return;
            }
            if (Unity::scenes.getName)
            {
                const Il2Cpp::String* const name = Unity::scenes.getName(nextScene, nullptr);
                if (name && !Il2Cpp::Equals(name, "StartupPC") && !Il2Cpp::Equals(name, "OpeningCard"))
                    Finish("active scene transitioned past startup", false);
                return;
            }
            Finish("scene changed", false);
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
            if (Config::autoResolution)
            {
                if (width > 0 && height > 0)
                    Window::RecordAutoSize({ width, height });
                setResolutionHook.call<void>(width, height, mode, refreshRate);
                return;
            }
            const Size wanted = Window::WantedSize(Window::Find());
            if (!wanted.IsValid())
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
            if (Config::autoResolution || failedAttempts >= maxFailedAttempts)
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
        constexpr std::size_t screenQuadOffset = 0x30;
        constexpr std::string_view screenTextureNames[] = { "MainScreen", "Enemy FX", "UI Overlay" };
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
        };

        SafetyHookInline getSizeHook;
        SafetyHookInline setSizeHook;
        SafetyHookInline getFovHook;
        SafetyHookInline setFovHook;
        SafetyHookInline setAspectHook;
        SafetyHookInline setTargetHook;
        SafetyHookInline screenQuadHook;
        bool trackNow = false;
        std::vector<UnityObject> selfSizingTypes;
        std::vector<UnityObject> screenTextures;
        std::vector<Camera> tracked;
        std::vector<Camera> dormantCameras;
        UnityObject uiOverlayQuad = nullptr;
        Size uiOverlayQuadFrame{};
        float heightScale = 1.0f;
        float zoom = 1.0f;
        float roomFit = 1.0f;
        bool inGameplayScene = false;
        bool cutsceneActive = false;
        bool roomFitMeasuring = false;
        void* gameStateField = nullptr;

        bool IsGameplayScene(int sceneHandle)
        {
            if (Unity::scenes.getBuildIndex)
            {
                const int index = Unity::scenes.getBuildIndex(sceneHandle, nullptr);
                // Signalis v1.2.2 gameplay levels are build indices 8..18 and 20..24;
                // 0..7, 19 (DeadMenu), and 25..29 (EndCredits/Profile/Calibration/Handbuch) are non-gameplay.
                return (index >= 8 && index <= 18) || (index >= 20 && index <= 24);
            }
            if (Unity::scenes.getName)
            {
                const Il2Cpp::String* const name = Unity::scenes.getName(sceneHandle, nullptr);
                if (!name || name->length <= 0)
                    return false;
                constexpr std::string_view nonGameplay[] = {
                    "StartupPC", "OpeningCard", "HumbleCard", "Fmod", "Disclaimer",
                    "MainMenu", "LoadingScreen", "Credits", "DeadMenu", "EndCredits",
                    "scenes_", "Profile Select", "Calibration", "Handbuch"
                };
                for (const std::string_view skip : nonGameplay)
                    if (Il2Cpp::Equals(name, skip))
                        return false;
                return true;
            }
            return true;
        }

        bool InGameplay()
        {
            if (!inGameplayScene)
                return false;
            if (gameStateField)
            {
                constexpr int menuState = 1;
                int state = 0;
                Il2Cpp::exports.getStaticValue(gameStateField, &state);
                if (state == menuState)
                    return false;
            }
            return true;
        }

        float AspectFreedom()
        {
            const Size screen = Resolution::Current();
            if (!screen.IsValid())
                return 1.0f;
            const float aspect = screen.Aspect();
            const float ratio = (std::max)(aspect / gameAspect, gameAspect / aspect);
            return ratio > 1.01f ? std::clamp(ratio, 1.0f, 1.75f) : 1.0f;
        }

        float WantedZoom()
        {
            if (!InGameplay())
                return 1.0f;
            if (!Config::autoZoom || cutsceneActive)
                return Config::Zoom();
            if (Config::GetAutoZoomMode() == Config::AutoZoomMode::Aspect)
                return Config::Zoom() * AspectFreedom();
            return Config::Zoom() * roomFit;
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
            entry->appliedSize = RealSize(*entry, size);
            setSizeHook.call<void>(camera, entry->appliedSize);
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
            entry->appliedFov = WidenedFov(*entry, fov);
            setFovHook.call<void>(camera, entry->appliedFov);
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
            entry.appliedSize = RealSize(entry, entry.gameSize);
            entry.appliedFov = WidenedFov(entry, entry.gameFov);
            setSizeHook.call<void>(entry.camera, entry.appliedSize);
            setFovHook.call<void>(entry.camera, entry.appliedFov);
            Unity::cameras.resetAspect(entry.camera);
        }

        // Rounds up to an even integer so:
        // 1) Centered 640x360 UI planes (e.g. InventoryScreen, which uses Trilinear filtering)
        //    land on exact integer texel centers with zero 0.5-texel horizontal/vertical smear.
        // 2) Uniform quad scaling preserves exact integer NxN pixel mapping on all standard
        //    resolutions (1080p, 1440p, 2160p, 2560x1080, 3440x1440, 5120x2160, 5120x1440,
        //    16:10, 3:2, 4:3) while cropping at most 1-2px symmetrically at outer edges.
        int CeilEven(std::int64_t numerator, std::int64_t denominator)
        {
            const std::int64_t quotient = (numerator + denominator - 1) / denominator;
            return static_cast<int>((quotient + 1) & ~std::int64_t{ 1 });
        }

        Size WantedFrame()
        {
            const Size screen = Resolution::Current();
            if (!screen.IsValid())
                return baseFrame;
            const auto sw = static_cast<std::int64_t>(screen.width);
            const auto sh = static_cast<std::int64_t>(screen.height);
            if (sw * baseFrame.height >= sh * baseFrame.width)
                return { CeilEven(static_cast<std::int64_t>(baseFrame.height) * sw, sh), baseFrame.height };
            return { baseFrame.width, CeilEven(static_cast<std::int64_t>(baseFrame.width) * sh, sw) };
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

        // Across all 30 scenes in SIGNALIS, 2D orthographic MainScreen cameras (RenTexCamInventory,
        // Minimap Preview, BathroomCam, LoadingScreenCamera, PC fullscreen cams, etc.) were left on
        // Unity's default Skybox clear flag with black/dark backgroundColor. In scenes with a scene
        // skybox (e.g. level12 Xray2 white skybox, level16/21 ythillSkybox), the skybox leaks into
        // the sidebars outside 16:9 content. Switching orthographic MainScreen cameras without an
        // explicit Skybox component to SolidColor uses their intended backgroundColor cleanly.
        void FixOrthographicClear(UnityObject camera)
        {
            if (!Unity::cameras.getOrthographic || !Unity::cameras.getClearFlags || !Unity::cameras.setClearFlags)
                return;
            if (!Unity::cameras.getOrthographic(camera, nullptr))
                return;
            if (Unity::cameras.getClearFlags(camera, nullptr) != Unity::CameraClearFlags::Skybox)
                return;
            if (Unity::skyboxType && Unity::HasComponent(camera, Unity::skyboxType))
                return;
            Unity::cameras.setClearFlags(camera, Unity::CameraClearFlags::SolidColor, nullptr);
            SPDLOG_INFO("Switched orthographic MainScreen camera from Skybox to SolidColor clear.");
        }

        void UpdateUiOverlayQuad(const Size& frame)
        {
            if (!uiOverlayQuad || !frame.IsValid())
                return;
            if (!Unity::IsAlive(uiOverlayQuad))
            {
                uiOverlayQuad = nullptr;
                uiOverlayQuadFrame = {};
                return;
            }
            if (frame == uiOverlayQuadFrame)
                return;
            const Unity::Vector3 scale{ frame.width * quadUnitsPerPixel,
                                        frame.height * quadUnitsPerPixel, 1.0f };
            Unity::objects.setLocalScale(uiOverlayQuad, &scale, nullptr);
            uiOverlayQuadFrame = frame;
            SPDLOG_INFO("Scaled UI_overlay quad to {:.1f}x{:.1f}.", scale.x, scale.y);
        }

        void Track()
        {
            Il2Cpp::Array* const all = Unity::objects.findObjects(Unity::cameraType, nullptr);
            const UnityObject main = Unity::cameras.getMain(nullptr);
            std::vector<Camera> next;
            std::vector<UnityObject> added;
            screenTextures.clear();
            if (uiOverlayQuad && !Unity::IsAlive(uiOverlayQuad))
            {
                uiOverlayQuad = nullptr;
                uiOverlayQuadFrame = {};
            }
            for (std::uintptr_t i = 0; all && i < all->length; ++i)
            {
                const UnityObject camera = all->items[i];
                const UnityObject target = Unity::cameras.getTargetTexture(camera, nullptr);
                const bool showsWorld = Unity::BelongsTo(camera, main);
                bool keepsFrame = false;
                if (!IsScreenTexture(target))
                {
                    if (IsNamedScreenTexture(target))
                        screenTextures.push_back(target);
                    else if (showsWorld)
                        keepsFrame = true;
                    else
                        continue;
                }
                if (!uiOverlayQuad && Unity::objects.findChild && Il2Cpp::exports.newString)
                {
                    const Il2Cpp::String* const camName = Unity::objects.getName(camera, nullptr);
                    if (Il2Cpp::Equals(camName, "Diag/Effects Camera") || Il2Cpp::Equals(camName, "Effects Camera"))
                    {
                        if (const UnityObject tr = Unity::objects.getTransform(camera, nullptr))
                        {
                            if (Il2Cpp::String* const childName = Il2Cpp::exports.newString("UI_overlay"))
                                uiOverlayQuad = Unity::objects.findChild(tr, childName, nullptr);
                        }
                    }
                }
                if (!keepsFrame)
                    FixOrthographicClear(camera);
                if (const Camera* const known = Find(camera); known && StillApplied(*known))
                {
                    next.push_back(*known);
                    next.back().showsWorld = showsWorld;
                    next.back().keepsFrame = keepsFrame;
                    if (!AppliedNow(next.back()))
                        added.push_back(camera);
                    continue;
                }
                next.push_back({ camera, getSizeHook.call<float>(camera), getFovHook.call<float>(camera),
                                 SizesItself(camera), showsWorld, keepsFrame });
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
                if (Unity::textures.setFilterMode)
                    Unity::textures.setFilterMode(texture, 0, nullptr); // Point filtering for crisp 1:1 pixel UI
                resized = true;
            }
            if (resized)
                SPDLOG_INFO("Screen frame {}x{} on {} render textures.", wanted.width, wanted.height, screenTextures.size());
            return resized;
        }

        bool ActiveCamerasChanged()
        {
            constexpr std::uintptr_t maxActiveCameras = 64;
            static int (*getAll)(Il2Cpp::Array* cameras, MethodInfo) = nullptr;
            static Il2Cpp::Array* list = nullptr;
            static std::vector<UnityObject> previous;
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
            if (active == previous.size() && std::equal(previous.begin(), previous.end(), list->items))
                return false;
            previous.assign(list->items, list->items + active);
            return true;
        }

        void Update()
        {
            static ULONGLONG nextTrack = 0;
            static Size trackedScreen{};
            static float trackedZoom = 1.0f;
            const bool camerasChanged = ActiveCamerasChanged();
            const ULONGLONG now = GetTickCount64();
            const Size screen = Resolution::Current();
            if (now < nextTrack && screen == trackedScreen && WantedZoom() == trackedZoom && !camerasChanged && !trackNow)
                return;
            trackNow = false;
            nextTrack = now + trackIntervalMilliseconds;
            trackedScreen = screen;
            trackedZoom = WantedZoom();
            Track();
            if (ResizeScreenTextures())
                for (const Camera& entry : tracked)
                    Unity::cameras.resetAspect(entry.camera);
            // Match MainScreen's exact vertical texel grid so non-PixelPerfectCamera ortho cameras
            // stay 1:1 with PixelPerfectCamera on tall aspect ratios (< 16:9).
            const Size frame = WantedFrame();
            UpdateUiOverlayQuad(frame);
            const float wanted = static_cast<float>(frame.height) / static_cast<float>(baseFrame.height);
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
            struct Vector2
            {
                float x, y;
            };

            SafetyHookInline pickHook;
            void* cursorField = nullptr;

            void OnPick(UnityObject eventCamera, MethodInfo method)
            {
                const Size frame = WantedFrame();
                Vector2 cursor{};
                Il2Cpp::exports.getStaticValue(cursorField, &cursor);
                Vector2 picked{ 0.5f + (cursor.x - 0.5f) * baseFrame.width / frame.width,
                                0.5f + (cursor.y - 0.5f) * baseFrame.height / frame.height };
                Il2Cpp::exports.setStaticValue(cursorField, &picked);
                pickHook.call<void>(eventCamera, method);
                Il2Cpp::exports.setStaticValue(cursorField, &cursor);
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
            }
        }

        namespace AimCursor
        {
            SafetyHookInline updateHook;
            std::size_t safeZoneOffset = 0;

            void OnUpdate(UnityObject cursor, MethodInfo method)
            {
                const Size frame = WantedFrame();
                if (cursor && frame.IsValid())
                {
                    // PersistentAimCursor defaults safeZone to (321, 181) for 640x360; expand it to
                    // the active frame so the crosshair reaches the full ultrawide/tall edges cleanly.
                    FieldAt<float>(cursor, safeZoneOffset) = frame.width * 0.5f + 1.0f;
                    FieldAt<float>(cursor, safeZoneOffset + sizeof(float)) = frame.height * 0.5f + 1.0f;
                }
                updateHook.call<void>(cursor, method);
            }

            void Install()
            {
                const auto type = Il2Cpp::FindClass("", "PersistentAimCursor");
                void* const field = type ? Il2Cpp::exports.getField(type, "safeZone") : nullptr;
                if (!field)
                    return;
                safeZoneOffset = Il2Cpp::exports.getFieldOffset(field);
                InstallHook(updateHook, Il2Cpp::FindMethodCode(type, "Update", 0), OnUpdate,
                            "PersistentAimCursor.Update");
            }
        }

        namespace MenuCursor
        {
            SafetyHookInline updateHook;
            std::size_t safeZoneOffset = 0;
            void* scalingScaleField = nullptr;
            bool activeThisFrame = false;
            bool clipApplied = false;

            void ReleaseClip()
            {
                if (!clipApplied)
                    return;
                ClipCursor(nullptr);
                clipApplied = false;
            }

            void OnUpdate(UnityObject cursor, MethodInfo method)
            {
                activeThisFrame = true;
                const HWND hwnd = Window::Find();
                if (cursor && hwnd && GetForegroundWindow() == hwnd)
                {
                    RECT client{};
                    POINT origin{ 0, 0 };
                    if (GetClientRect(hwnd, &client) && client.right > 0 && client.bottom > 0 &&
                        ClientToScreen(hwnd, &origin))
                    {
                        int scale = 0;
                        if (scalingScaleField)
                            Il2Cpp::exports.getStaticValue(scalingScaleField, &scale);
                        if (scale <= 0)
                            scale = (std::max)(1, (std::min)(static_cast<int>(client.right) / baseFrame.width,
                                                             static_cast<int>(client.bottom) / baseFrame.height));
                        const float safeX = FieldAt<float>(cursor, safeZoneOffset);
                        const float safeY = FieldAt<float>(cursor, safeZoneOffset + sizeof(float));
                        const int cx = client.right / 2;
                        const int cy = client.bottom / 2;
                        const int halfW = (std::min)(cx, static_cast<int>(std::floor(safeX * scale)));
                        const int halfH = (std::min)(cy, static_cast<int>(std::floor(safeY * scale)));
                        if (halfW > 0 && halfH > 0 && (halfW < cx || halfH < cy))
                        {
                            RECT clip{
                                origin.x + (std::max)(0, cx - halfW),
                                origin.y + (std::max)(0, cy - halfH),
                                origin.x + (std::min)(static_cast<int>(client.right), cx + halfW + 1),
                                origin.y + (std::min)(static_cast<int>(client.bottom), cy + halfH + 1),
                            };
                            if (ClipCursor(&clip))
                                clipApplied = true;
                        }
                        else
                        {
                            ReleaseClip();
                        }
                    }
                }
                else
                {
                    ReleaseClip();
                }
                updateHook.call<void>(cursor, method);
            }

            void Tick()
            {
                const HWND hwnd = Window::Find();
                if (!activeThisFrame || !hwnd || GetForegroundWindow() != hwnd)
                    ReleaseClip();
                activeThisFrame = false;
            }

            void Install()
            {
                const auto type = Il2Cpp::FindClass("", "FakeCursor2");
                void* const field = type ? Il2Cpp::exports.getField(type, "safeZone") : nullptr;
                if (!field)
                    return;
                safeZoneOffset = Il2Cpp::exports.getFieldOffset(field);
                if (const auto scaling = Il2Cpp::FindClass("", "ScalingManager"))
                    scalingScaleField = Il2Cpp::exports.getField(scaling, "scale");
                InstallHook(updateHook, Il2Cpp::FindMethodCode(type, "Update", 0), OnUpdate,
                            "FakeCursor2.Update");
            }
        }

        // World-space Layer 23 prompts (DoorInteractionPopup, interactionPopup, AutomaticPopup) are
        // authored as 1:1 point-filtered pixel art at orthoSize 18 (10 px/unit). When Main Camera/VHS UI
        // zooms to orthoSize = 18 * heightScale * zoom, scaling each prompt transform by zoom cancels
        // 1/zoom identically on every aspect ratio so tiny 3x5 prompt text ("NEED KEY", "LOCKED")
        // never drops or doubles pixel columns/rows.
        namespace WorldPrompts
        {
            struct DoorState
            {
                Unity::Vector3 origScale{ 1.0f, 1.0f, 1.0f };
                Unity::Vector3 origBlockPos{};
                Unity::Vector3 origBarPos{};
                bool hasBlockPos = false;
                bool hasBarPos = false;
                float appliedScale = 1.0f;
            };

            struct AnimatedScaleState
            {
                Unity::Vector3 origScale{ 1.0f, 1.0f, 1.0f };
                Unity::Vector3 writtenScale{ 1.0f, 1.0f, 1.0f };
            };

            SafetyHookInline doorUpdateHook;
            SafetyHookInline interactionUpdateHook;
            SafetyHookInline autoPopupUpdateHook;
            std::size_t doorBlockOffset = 0;
            std::size_t doorBarOffset = 0;
            bool hasDoorChildren = false;
            std::size_t interactionTransformOffset = 0;
            bool hasInteractionTransform = false;
            std::unordered_map<UnityObject, DoorState> doorStates;
            std::unordered_map<UnityObject, AnimatedScaleState> animatedStates;

            bool ApproxEqual(const Unity::Vector3& a, const Unity::Vector3& b)
            {
                return std::abs(a.x - b.x) < 1e-3f &&
                       std::abs(a.y - b.y) < 1e-3f &&
                       std::abs(a.z - b.z) < 1e-3f;
            }

            float TargetScale()
            {
                if (!InGameplay() || std::abs(zoom - 1.0f) <= 1e-4f)
                    return 1.0f;
                const UnityObject main = Unity::cameras.getMain(nullptr);
                if (!main || !Unity::cameras.getOrthographic || !Unity::cameras.getOrthographic(main, nullptr))
                    return 1.0f;
                return zoom;
            }

            UnityObject ChildTransform(UnityObject owner, std::size_t offset)
            {
                const UnityObject comp = FieldAt<UnityObject>(owner, offset);
                return Unity::IsAlive(comp) ? Unity::objects.getTransform(comp, nullptr) : nullptr;
            }

            void OnDoorUpdate(UnityObject popup, MethodInfo method)
            {
                doorUpdateHook.call<void>(popup, method);
                if (!popup || !Unity::objects.getLocalScale)
                    return;
                const UnityObject selfTr = Unity::objects.getTransform(popup, nullptr);
                if (!Unity::IsAlive(selfTr))
                    return;

                const UnityObject blockTr = hasDoorChildren ? ChildTransform(popup, doorBlockOffset) : nullptr;
                const UnityObject barTr = hasDoorChildren ? ChildTransform(popup, doorBarOffset) : nullptr;
                if (selfTr == blockTr || selfTr == barTr)
                    return;

                auto [it, inserted] = doorStates.try_emplace(selfTr);
                DoorState& state = it->second;
                if (inserted)
                {
                    Unity::objects.getLocalScale(selfTr, &state.origScale, nullptr);
                    if (Unity::objects.getLocalPosition)
                    {
                        if (Unity::IsAlive(blockTr))
                        {
                            Unity::objects.getLocalPosition(blockTr, &state.origBlockPos, nullptr);
                            state.hasBlockPos = true;
                        }
                        if (Unity::IsAlive(barTr))
                        {
                            Unity::objects.getLocalPosition(barTr, &state.origBarPos, nullptr);
                            state.hasBarPos = true;
                        }
                    }
                    state.appliedScale = 1.0f;
                }

                const float target = TargetScale();
                if (std::abs(state.appliedScale - target) <= 1e-4f)
                    return;

                if (Unity::objects.setLocalPosition)
                {
                    if (state.hasBlockPos && Unity::IsAlive(blockTr))
                        Unity::objects.setLocalPosition(blockTr, &state.origBlockPos, nullptr);
                    if (state.hasBarPos && Unity::IsAlive(barTr))
                        Unity::objects.setLocalPosition(barTr, &state.origBarPos, nullptr);
                }

                const Unity::Vector3 scaled{
                    state.origScale.x * target,
                    state.origScale.y * target,
                    state.origScale.z * target,
                };
                Unity::objects.setLocalScale(selfTr, &scaled, nullptr);
                state.appliedScale = target;
            }

            void RestoreAnimatedBeforeUpdate(UnityObject tr)
            {
                const auto it = animatedStates.find(tr);
                if (it == animatedStates.end())
                    return;
                Unity::Vector3 current{};
                Unity::objects.getLocalScale(tr, &current, nullptr);
                if (ApproxEqual(current, it->second.writtenScale))
                    Unity::objects.setLocalScale(tr, &it->second.origScale, nullptr);
                else
                    animatedStates.erase(it);
            }

            void ApplyAnimatedAfterUpdate(UnityObject tr)
            {
                const float target = TargetScale();
                if (std::abs(target - 1.0f) <= 1e-4f)
                {
                    animatedStates.erase(tr);
                    return;
                }
                Unity::Vector3 orig{};
                Unity::objects.getLocalScale(tr, &orig, nullptr);
                const Unity::Vector3 scaled{ orig.x * target, orig.y * target, orig.z * target };
                Unity::objects.setLocalScale(tr, &scaled, nullptr);
                animatedStates[tr] = { orig, scaled };
            }

            void OnInteractionUpdate(UnityObject popup, MethodInfo method)
            {
                UnityObject tr = nullptr;
                if (popup && Unity::objects.getLocalScale)
                {
                    if (hasInteractionTransform)
                        tr = FieldAt<UnityObject>(popup, interactionTransformOffset);
                    if (!Unity::IsAlive(tr))
                        tr = Unity::objects.getTransform(popup, nullptr);
                    if (Unity::IsAlive(tr))
                        RestoreAnimatedBeforeUpdate(tr);
                    else
                        tr = nullptr;
                }
                interactionUpdateHook.call<void>(popup, method);
                if (Unity::IsAlive(tr))
                    ApplyAnimatedAfterUpdate(tr);
            }

            void OnAutoPopupUpdate(UnityObject popup, MethodInfo method)
            {
                UnityObject tr = nullptr;
                if (popup && Unity::objects.getLocalScale)
                {
                    tr = Unity::objects.getTransform(popup, nullptr);
                    if (Unity::IsAlive(tr))
                        RestoreAnimatedBeforeUpdate(tr);
                    else
                        tr = nullptr;
                }
                autoPopupUpdateHook.call<void>(popup, method);
                if (Unity::IsAlive(tr))
                    ApplyAnimatedAfterUpdate(tr);
            }

            void OnSceneChanged()
            {
                doorStates.clear();
                animatedStates.clear();
            }

            void Install()
            {
                if (!Unity::objects.getLocalScale)
                    return;
                if (const auto door = Il2Cpp::FindClass("", "DoorInteractionPopup"))
                {
                    void* const block = Il2Cpp::exports.getField(door, "block");
                    void* const bar = Il2Cpp::exports.getField(door, "bar");
                    if (block && bar)
                    {
                        doorBlockOffset = Il2Cpp::exports.getFieldOffset(block);
                        doorBarOffset = Il2Cpp::exports.getFieldOffset(bar);
                        hasDoorChildren = true;
                    }
                    InstallHook(doorUpdateHook, Il2Cpp::FindMethodCode(door, "Update", 0),
                                OnDoorUpdate, "DoorInteractionPopup.Update");
                }
                if (const auto inter = Il2Cpp::FindClass("", "interactionPopup"))
                {
                    if (void* const trField = Il2Cpp::exports.getField(inter, "_transform"))
                    {
                        interactionTransformOffset = Il2Cpp::exports.getFieldOffset(trField);
                        hasInteractionTransform = true;
                    }
                    InstallHook(interactionUpdateHook, Il2Cpp::FindMethodCode(inter, "Update", 0),
                                OnInteractionUpdate, "interactionPopup.Update");
                }
                if (const auto autoPop = Il2Cpp::FindClass("", "AutomaticPopup"))
                {
                    InstallHook(autoPopupUpdateHook, Il2Cpp::FindMethodCode(autoPop, "Update", 0),
                                OnAutoPopupUpdate, "AutomaticPopup.Update");
                }
            }
        }

        namespace CameraScroll
        {
            struct SavedBounds
            {
                float left = 0.0f;
                float right = 0.0f;
                float down = 0.0f;
                float up = 0.0f;
            };

            SafetyHookInline onEnterHook;
            SafetyHookInline movementHook;
            std::size_t cameraTargetOffset = 0;
            std::size_t maxRightOffset = 0;
            std::size_t maxLeftOffset = 0;
            std::size_t maxUpOffset = 0;
            std::size_t maxDownOffset = 0;
            std::size_t xOffset = 0;
            std::size_t yOffset = 0;
            std::size_t staticCameraOffset = 0;
            bool available = false;
            UnityObject activeCatcher = nullptr;
            std::unordered_map<UnityObject, SavedBounds> savedBounds;
            UnityObject loggedCatcher = nullptr;
            float loggedL = -1.0f, loggedR = -1.0f, loggedD = -1.0f, loggedU = -1.0f;

            void RestoreOriginal(UnityObject catcher)
            {
                const auto it = savedBounds.find(catcher);
                if (it == savedBounds.end())
                    return;
                FieldAt<float>(catcher, maxLeftOffset) = it->second.left;
                FieldAt<float>(catcher, maxRightOffset) = it->second.right;
                FieldAt<float>(catcher, maxDownOffset) = it->second.down;
                FieldAt<float>(catcher, maxUpOffset) = it->second.up;
            }

            float CameraUpY(UnityObject main)
            {
                if (!Unity::objects.getRotation)
                    return 1.0f;
                const UnityObject camTr = Unity::objects.getTransform(main, nullptr);
                if (!camTr)
                    return 1.0f;
                Unity::Quaternion q{ 0.0f, 0.0f, 0.0f, 1.0f };
                Unity::objects.getRotation(camTr, &q, nullptr);
                return std::clamp(std::abs(1.0f - 2.0f * (q.x * q.x + q.z * q.z)), 0.35f, 1.0f);
            }

            void ApplyBounds(UnityObject catcher, bool snapCamera)
            {
                if (!available || !Unity::IsAlive(catcher))
                    return;
                auto [it, inserted] = savedBounds.try_emplace(
                    catcher,
                    SavedBounds{
                        FieldAt<float>(catcher, maxLeftOffset),
                        FieldAt<float>(catcher, maxRightOffset),
                        FieldAt<float>(catcher, maxDownOffset),
                        FieldAt<float>(catcher, maxUpOffset),
                    });
                const SavedBounds orig = it->second;
                if (orig.left <= 0.0f && orig.right <= 0.0f && orig.down <= 0.0f && orig.up <= 0.0f)
                    return;
                if (!Config::staticFittedRooms || !InGameplay() || cutsceneActive)
                {
                    RestoreOriginal(catcher);
                    return;
                }

                const UnityObject main = Unity::cameras.getMain(nullptr);
                const Camera* const mainEntry = main ? Find(main) : nullptr;
                if (!main || !mainEntry || mainEntry->gameSize <= 0.0f ||
                    !Unity::cameras.getOrthographic || !Unity::cameras.getOrthographic(main, nullptr))
                {
                    RestoreOriginal(catcher);
                    return;
                }

                const Size frame = WantedFrame();
                if (!frame.IsValid())
                    return;
                const float actualAspect = frame.Aspect();
                const float baseHalfH = mainEntry->gameSize;
                const float baseHalfW = baseHalfH * gameAspect;
                const float currentHeightScale = static_cast<float>(frame.height) / static_cast<float>(baseFrame.height);
                const float currentZoom = mainEntry->showsWorld ? WantedZoom() : 1.0f;
                const float actualHalfH = (mainEntry->sizesItself || mainEntry->keepsFrame
                                               ? mainEntry->gameSize
                                               : mainEntry->gameSize * currentHeightScale) *
                                          currentZoom;
                const float actualHalfW = actualHalfH * actualAspect;
                const float extraHalfW = (std::max)(0.0f, actualHalfW - baseHalfW);
                const float extraHalfH = (std::max)(0.0f, actualHalfH - baseHalfH) / CameraUpY(main);

                const auto adjustAxis = [](float neg, float pos, float extra, bool& locked) -> std::pair<float, float> {
                    locked = false;
                    if (neg <= 0.0f && pos <= 0.0f)
                        return { neg, pos };
                    if (neg + pos <= 2.0f * extra)
                    {
                        locked = true;
                        const float mid = (pos - neg) * 0.5f;
                        return { -mid, mid };
                    }
                    return { neg - extra, pos - extra };
                };

                bool lockedX = false;
                bool lockedY = false;
                const auto [newL, newR] = adjustAxis(orig.left, orig.right, extraHalfW, lockedX);
                const auto [newD, newU] = adjustAxis(orig.down, orig.up, extraHalfH, lockedY);

                FieldAt<float>(catcher, maxLeftOffset) = newL;
                FieldAt<float>(catcher, maxRightOffset) = newR;
                FieldAt<float>(catcher, maxDownOffset) = newD;
                FieldAt<float>(catcher, maxUpOffset) = newU;

                if (catcher != loggedCatcher ||
                    std::abs(newL - loggedL) > 0.05f || std::abs(newR - loggedR) > 0.05f ||
                    std::abs(newD - loggedD) > 0.05f || std::abs(newU - loggedU) > 0.05f)
                {
                    loggedCatcher = catcher;
                    loggedL = newL;
                    loggedR = newR;
                    loggedD = newD;
                    loggedU = newU;
                    SPDLOG_INFO("Camera scroll bounds L/R {:.1f}/{:.1f} -> {:.1f}/{:.1f}{}, D/U {:.1f}/{:.1f} -> {:.1f}/{:.1f}{}.",
                                orig.left, orig.right, newL, newR, lockedX ? " (static)" : "",
                                orig.down, orig.up, newD, newU, lockedY ? " (static)" : "");
                }

                if (!Unity::objects.getPosition)
                    return;
                const UnityObject anchorTr = Unity::objects.getTransform(catcher, nullptr);
                if (!anchorTr)
                    return;
                Unity::Vector3 anchor{};
                Unity::objects.getPosition(anchorTr, &anchor, nullptr);

                const float minX = anchor.x - newL;
                const float maxX = anchor.x + newR;
                const float minY = anchor.y - newD;
                const float maxY = anchor.y + newU;

                if (orig.left > 0.0f || orig.right > 0.0f)
                {
                    float& targetX = FieldAt<float>(catcher, xOffset);
                    targetX = std::clamp(targetX, minX, maxX);
                }
                if (orig.down > 0.0f || orig.up > 0.0f)
                {
                    float& targetY = FieldAt<float>(catcher, yOffset);
                    targetY = std::clamp(targetY, minY, maxY);
                }

                if (snapCamera && Unity::objects.setPosition)
                {
                    const UnityObject cameraTarget = FieldAt<UnityObject>(catcher, cameraTargetOffset);
                    if (Unity::IsAlive(cameraTarget))
                    {
                        Unity::Vector3 pos{};
                        Unity::objects.getPosition(cameraTarget, &pos, nullptr);
                        const float clampedX = (orig.left > 0.0f || orig.right > 0.0f) ? std::clamp(pos.x, minX, maxX) : pos.x;
                        const float clampedY = (orig.down > 0.0f || orig.up > 0.0f) ? std::clamp(pos.y, minY, maxY) : pos.y;
                        if (clampedX != pos.x || clampedY != pos.y)
                        {
                            pos.x = clampedX;
                            pos.y = clampedY;
                            Unity::objects.setPosition(cameraTarget, &pos, nullptr);
                        }
                    }
                }
            }

            float MinStaticFitForExpandedAxis()
            {
                if (!available || !Config::staticFittedRooms || !activeCatcher)
                    return 0.0f;
                const auto it = savedBounds.find(activeCatcher);
                if (it == savedBounds.end())
                    return 0.0f;
                const SavedBounds& orig = it->second;
                const UnityObject main = Unity::cameras.getMain(nullptr);
                const Camera* const mainEntry = main ? Find(main) : nullptr;
                if (!main || !mainEntry || mainEntry->gameSize <= 0.0f ||
                    !Unity::cameras.getOrthographic || !Unity::cameras.getOrthographic(main, nullptr))
                    return 0.0f;
                const Size frame = WantedFrame();
                if (!frame.IsValid())
                    return 0.0f;
                const auto wideDiff = static_cast<std::int64_t>(frame.width) * baseFrame.height -
                                      static_cast<std::int64_t>(frame.height) * baseFrame.width;
                const float baseHalfH = mainEntry->gameSize;
                const float currentHeightScale = static_cast<float>(frame.height) / static_cast<float>(baseFrame.height);
                const float unitHalfH = mainEntry->sizesItself || mainEntry->keepsFrame
                                            ? mainEntry->gameSize
                                            : mainEntry->gameSize * currentHeightScale;
                if (wideDiff > 0 && (orig.left > 0.0f || orig.right > 0.0f))
                {
                    const float baseHalfW = baseHalfH * gameAspect;
                    const float unitHalfW = unitHalfH * frame.Aspect();
                    const float needHalfW = baseHalfW + (orig.left + orig.right) * 0.5f;
                    return unitHalfW > 0.0f ? needHalfW / unitHalfW : 0.0f;
                }
                if (wideDiff < 0 && (orig.down > 0.0f || orig.up > 0.0f))
                {
                    const float needHalfH = baseHalfH + (orig.down + orig.up) * 0.5f * CameraUpY(main);
                    return unitHalfH > 0.0f ? needHalfH / unitHalfH : 0.0f;
                }
                return 0.0f;
            }

            void ApplyActive(bool snapCamera)
            {
                if (!available || !activeCatcher)
                    return;
                if (!Unity::IsAlive(activeCatcher))
                {
                    activeCatcher = nullptr;
                    return;
                }
                if (FieldAt<bool>(activeCatcher, staticCameraOffset))
                    return;
                ApplyBounds(activeCatcher, snapCamera);
            }

            void OnEnter(UnityObject catcher, MethodInfo method)
            {
                // Restore original bounds before OnEnter computes staticCamera so re-entering a
                // room always evaluates the room's true scrollability.
                if (catcher)
                    RestoreOriginal(catcher);
                onEnterHook.call<void>(catcher, method);
                activeCatcher = catcher;
                if (catcher && !FieldAt<bool>(catcher, staticCameraOffset))
                    ApplyBounds(catcher, true);
            }

            void OnMovement(UnityObject catcher, MethodInfo method)
            {
                if (catcher && catcher == activeCatcher && !FieldAt<bool>(catcher, staticCameraOffset))
                    ApplyBounds(catcher, roomFitMeasuring);
                movementHook.call<void>(catcher, method);
            }

            void OnSceneChanged()
            {
                activeCatcher = nullptr;
                loggedCatcher = nullptr;
                savedBounds.clear();
            }

            void Install()
            {
                const auto catcher = Il2Cpp::FindClass("", "NewCameraCatcher");
                if (!catcher)
                    return;
                const auto offsetOf = [&](const char* name, std::size_t& out) {
                    void* const field = Il2Cpp::exports.getField(catcher, name);
                    if (!field)
                        return false;
                    out = Il2Cpp::exports.getFieldOffset(field);
                    return true;
                };
                const bool fieldsOk =
                    offsetOf("CameraTarget", cameraTargetOffset) &&
                    offsetOf("maxDistanceRight", maxRightOffset) &&
                    offsetOf("maxDistanceLeft", maxLeftOffset) &&
                    offsetOf("maxDistanceUp", maxUpOffset) &&
                    offsetOf("maxDistanceDown", maxDownOffset) &&
                    offsetOf("X", xOffset) &&
                    offsetOf("Y", yOffset) &&
                    offsetOf("staticCamera", staticCameraOffset);
                if (!fieldsOk)
                {
                    SPDLOG_WARN("StaticFittedRooms is not available for this game version.");
                    return;
                }
                available =
                    InstallHook(onEnterHook, Il2Cpp::FindMethodCode(catcher, "OnEnter", 0),
                                OnEnter, "NewCameraCatcher.OnEnter") &&
                    InstallHook(movementHook, Il2Cpp::FindMethodCode(catcher, "Movement", 0),
                                OnMovement, "NewCameraCatcher.Movement");
            }
        }

        namespace RoomFit
        {
            struct Rect
            {
                float x, y, width, height;
            };

            struct Content
            {
                bool found = false;
                bool touchesEdge = false;
                bool touchesHorizontalEdge = false;
                bool touchesVerticalEdge = false;
                bool exact = false;
                int litPercent = 100;
                float need = 1.0f;
                int width = 0;
                int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            };

            struct Sampler
            {
                UnityObject texture = nullptr;
                int width = 0;
                int height = 0;
            };

            constexpr int sampleShortSide = 60;
            constexpr int brightness = 12;
            constexpr float margin = 1.03f;
            constexpr float minFit = 0.5f;
            constexpr float stepOut = 1.15f;
            constexpr int maxSamples = 24;
            constexpr int settleSlack = 1;
            constexpr int edgeSlack = 2;
            constexpr int exactSettleSlack = 2;
            constexpr int exactEdgeSlack = 1;
            constexpr int minContentPercent = 1;
            constexpr int coarseMinLine = 2;
            constexpr int exactMinLine = 4;
            constexpr int exactBrightness = 0;
            constexpr int litBrightness = 20;
            constexpr int darkRoomLitPercent = 10;
            constexpr int maxValidations = 6;
            constexpr float validateStep = 1.02f;
            constexpr float validateTolerance = 0.005f;
            constexpr std::size_t screenTextureOffset = 0x38;
            constexpr ULONGLONG settleGapMilliseconds = 50;
            constexpr int giveUpFrames = 240;
            constexpr ULONGLONG followUpMilliseconds[] = { 300, 800 };

            UnityObject (*getTemporary)(int width, int height, MethodInfo) = nullptr;
            void (*releaseTemporary)(UnityObject texture, MethodInfo) = nullptr;
            void (*blit)(UnityObject source, UnityObject destination) = nullptr;
            UnityObject (*getActive)() = nullptr;
            void (*setActive)(UnityObject texture) = nullptr;
            void (*readPixels)(UnityObject texture, const Rect* area, int x, int y, MethodInfo) = nullptr;
            Il2Cpp::Array* (*getPixels)(UnityObject texture, MethodInfo) = nullptr;
            void (*setHideFlags)(UnityObject object, int flags, MethodInfo) = nullptr;
            SafetyHookInline enterRoomHook;
            SafetyHookInline cutsceneHook;
            void* blackBarsField = nullptr;
            bool realCutsceneActive = false;
            bool cutsceneWas = false;
            bool hasSavedFit = false;
            float savedFit = 1.0f;
            bool hasMeasuredFit = false;
            float measuredFit = 1.0f;
            Content passivePrevious{};
            int passiveSampleFrame = -1;
            SafetyHookInline fadeHook;
            std::size_t fadeIntensityOffset = 0;
            int fadeSampleFrame = -1;
            Sampler coarseSampler;
            Sampler exactSampler;
            bool available = false;
            Size measuredFor{};
            bool inRoom = false;
            bool measuring = false;
            bool applied = false;
            bool lastExpandEdge = false;
            float minExpandEdgeFit = 0.0f;
            int samplesLeft = 0;
            int frame = 0;
            int appliedFrame = 0;
            int validationsLeft = 0;
            std::size_t followUp = 0;
            Content previous{};
            ULONGLONG enteredAt = 0;
            ULONGLONG nextMeasure = 0;
            bool autoZoomWas = true;
            Config::AutoZoomMode modeWas = Config::AutoZoomMode::Smart;

            float MaxFit()
            {
                if (Config::GetAutoZoomMode() != Config::AutoZoomMode::Smart)
                    return 1.0f;
                const float freedom = AspectFreedom();
                if (freedom <= 1.01f)
                    return 1.0f;
                return std::clamp(freedom * 1.25f, 1.15f, 1.75f);
            }

            // Only zoom out past 1.0 along the axis where this display is actually larger than 16:9
            // (horizontal on ultrawide, vertical on tall displays) so e.g. tall corridors never zoom out on 21:9.
            bool TouchesExpandEdge(const Content& content)
            {
                const Size screen = Resolution::Current();
                if (!screen.IsValid())
                    return false;
                const auto sw = static_cast<std::int64_t>(screen.width);
                const auto sh = static_cast<std::int64_t>(screen.height);
                const auto wideDiff = sw * baseFrame.height - sh * baseFrame.width;
                if (wideDiff > 0)
                    return content.touchesHorizontalEdge;
                if (wideDiff < 0)
                    return content.touchesVerticalEdge;
                return false;
            }

            void SetFit(float fit, const char* reason)
            {
                fit = std::clamp(fit, minFit, MaxFit());
                if (fit == roomFit)
                    return;
                roomFit = fit;
                SPDLOG_INFO("Room fit {:.3f} ({}).", roomFit, reason);
                CameraScroll::ApplyActive(measuring);
            }

            void Begin()
            {
                roomFit = 1.0f;
                measuring = Config::autoZoom && Config::GetAutoZoomMode() != Config::AutoZoomMode::Aspect;
                roomFitMeasuring = measuring;
                applied = false;
                lastExpandEdge = false;
                minExpandEdgeFit = 0.0f;
                samplesLeft = maxSamples;
                frame = 0;
                appliedFrame = 0;
                validationsLeft = 0;
                fadeSampleFrame = -1;
                followUp = 0;
                previous = {};
                enteredAt = GetTickCount64();
                nextMeasure = enteredAt;
            }

            void Finish()
            {
                measuring = false;
                roomFitMeasuring = false;
                if (inRoom)
                {
                    measuredFit = roomFit;
                    hasMeasuredFit = true;
                }
                SPDLOG_INFO("Room fit {:.3f} kept for this room ({} samples left).", roomFit, samplesLeft);
                CameraScroll::ApplyActive(false);
            }

            void OnEnterRoom(UnityObject room, MethodInfo method)
            {
                // Reset roomFit before Room.EnterRoom calls NewCameraCatcher.OnEnter so the new
                // room's initial camera bounds are calculated at 1.0 instead of the previous room's fit.
                roomFit = 1.0f;
                enterRoomHook.call<void>(room, method);
                inGameplayScene = true;
                inRoom = true;
                hasSavedFit = false;
                savedFit = 1.0f;
                hasMeasuredFit = false;
                measuredFit = 1.0f;
                passivePrevious = {};
                passiveSampleFrame = -1;
                Begin();
                if (cutsceneWas)
                {
                    measuring = false;
                    roomFitMeasuring = false;
                }
                CameraScroll::ApplyActive(true);
            }

            UnityObject OnCutscene(UnityObject manager, MethodInfo method)
            {
                realCutsceneActive = true;
                return cutsceneHook.call<UnityObject>(manager, method);
            }

            // Distinguish real cutscenes (CutsceneManager / BlackBars) from brief in-room
            // movement locks like StorageBox.Open(), which temporarily sets gameState = 4
            // without changing cameras or starting a cutscene.
            bool InCutscene()
            {
                constexpr int cutsceneState = 4;
                int state = 0;
                if (gameStateField)
                    Il2Cpp::exports.getStaticValue(gameStateField, &state);
                if (state != cutsceneState)
                {
                    realCutsceneActive = false;
                    return false;
                }
                if (realCutsceneActive)
                    return true;
                bool bars = false;
                if (blackBarsField)
                    Il2Cpp::exports.getStaticValue(blackBarsField, &bars);
                return bars;
            }

            void OnSceneChanged()
            {
                if (!available)
                    return;
                inRoom = false;
                measuring = false;
                roomFitMeasuring = false;
                realCutsceneActive = false;
                cutsceneWas = false;
                cutsceneActive = false;
                hasSavedFit = false;
                savedFit = 1.0f;
                SetFit(1.0f, "scene changed");
            }

            bool EnsureSample(Sampler& sampler, int width, int height)
            {
                constexpr int dontUnloadUnusedAsset = 32;
                if (sampler.texture && width == sampler.width && height == sampler.height && Unity::IsAlive(sampler.texture))
                    return true;
                static Il2Cpp::Class textureClass = Il2Cpp::FindClass("UnityEngine", "Texture2D");
                static void (*construct)(UnityObject, int, int, MethodInfo) = nullptr;
                if (!construct && !Il2Cpp::FindMethod(construct, textureClass, ".ctor", 2))
                    return false;
                const UnityObject created = Il2Cpp::exports.newObject(textureClass);
                if (!created)
                    return false;
                construct(created, width, height, nullptr);
                setHideFlags(created, dontUnloadUnusedAsset, nullptr);
                Il2Cpp::exports.pinObject(created, false);
                sampler = { created, width, height };
                return true;
            }

            bool ReadInto(Sampler& sampler, UnityObject source, bool exact)
            {
                const Size sourceFrame = Unity::TextureSize(source);
                if (!sourceFrame.IsValid())
                    return false;
                const bool wide = sourceFrame.width >= sourceFrame.height;
                const int width = exact ? sourceFrame.width : wide ? sampleShortSide * sourceFrame.width / sourceFrame.height : sampleShortSide;
                const int height = exact ? sourceFrame.height : wide ? sampleShortSide : sampleShortSide * sourceFrame.height / sourceFrame.width;
                if (!EnsureSample(sampler, width, height))
                    return false;
                const UnityObject small = exact ? nullptr : getTemporary(width, height, nullptr);
                if (!exact && !small)
                    return false;
                const UnityObject previousTarget = getActive();
                if (small)
                    blit(source, small);
                setActive(small ? small : source);
                const Rect area{ 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height) };
                readPixels(sampler.texture, &area, 0, 0, nullptr);
                setActive(previousTarget);
                if (small)
                    releaseTemporary(small, nullptr);
                return true;
            }

            Content Measure(UnityObject source, bool exact)
            {
                Content content;
                Sampler& sampler = exact ? exactSampler : coarseSampler;
                if (!ReadInto(sampler, source, exact))
                    return content;
                const int width = sampler.width;
                const int height = sampler.height;
                Il2Cpp::Array* const pixels = getPixels(sampler.texture, nullptr);
                if (!pixels || pixels->length < static_cast<std::uintptr_t>(width * height))
                    return content;
                const auto* rgba = reinterpret_cast<const std::uint8_t*>(pixels->items);
                // Measure across the full rendered width so wide rooms/corridors on ultrawide
                // displays are never cropped horizontally at their side doors.
                std::vector<int> columns(width), rows(height);
                for (int y = 0; y < height; ++y)
                    for (int x = 0; x < width; ++x)
                    {
                        const std::uint8_t* const pixel = rgba + 4 * (y * width + x);
                        if ((std::max)({ pixel[0], pixel[1], pixel[2] }) <= (exact ? exactBrightness : brightness))
                            continue;
                        ++columns[x];
                        ++rows[y];
                    }
                const int minLine = exact ? exactMinLine : coarseMinLine;
                const auto first = [minLine](const std::vector<int>& counts) {
                    const auto found = std::find_if(counts.begin(), counts.end(), [minLine](int n) { return n >= minLine; });
                    return found == counts.end() ? -1 : static_cast<int>(found - counts.begin());
                };
                const auto last = [minLine](const std::vector<int>& counts) {
                    const auto found = std::find_if(counts.rbegin(), counts.rend(), [minLine](int n) { return n >= minLine; });
                    return found == counts.rend() ? -1 : static_cast<int>(counts.rend() - found) - 1;
                };
                const int x0 = first(columns), x1 = last(columns), y0 = first(rows), y1 = last(rows);
                if (x1 < 0 || y1 < 0 || (x1 - x0 + 1) * (y1 - y0 + 1) * 100 < width * height * minContentPercent)
                    return content;
                content.found = true;
                content.exact = exact;
                content.width = width;
                content.x0 = x0;
                content.y0 = y0;
                content.x1 = x1;
                content.y1 = y1;
                const bool horizontalEdge = x0 == 0 || x1 == width - 1;
                const bool verticalEdge = y0 == 0 || y1 == height - 1;
                content.touchesHorizontalEdge = horizontalEdge;
                content.touchesVerticalEdge = verticalEdge;
                content.touchesEdge = horizontalEdge || verticalEdge;
                int lit = 0;
                for (int y = y0; y <= y1; ++y)
                    for (int x = x0; x <= x1; ++x)
                    {
                        const std::uint8_t* const pixel = rgba + 4 * (y * width + x);
                        if ((std::max)({ pixel[0], pixel[1], pixel[2] }) > litBrightness)
                            ++lit;
                    }
                content.litPercent = lit * 100 / ((x1 - x0 + 1) * (y1 - y0 + 1));
                const auto reach = [](int lo, int hi, int size) {
                    const float from = static_cast<float>(lo) / size;
                    const float to = static_cast<float>(hi + 1) / size;
                    return 2.0f * (std::max)(0.5f - from, to - 0.5f);
                };
                const int slack = exact ? exactEdgeSlack : edgeSlack;
                content.need = (std::max)(reach(x0 - slack, x1 + slack, width), reach(y0 - slack, y1 + slack, height)) *
                               (exact ? 1.0f : margin);
                return content;
            }

            bool SameBox(const Content& a, const Content& b)
            {
                const int slack = a.exact ? exactSettleSlack : settleSlack;
                const auto close = [slack](int p, int q) { return std::abs(p - q) <= slack; };
                return a.found && b.found && a.width == b.width && close(a.x0, b.x0) && close(a.x1, b.x1) && close(a.y0, b.y0) &&
                       close(a.y1, b.y1);
            }

            void StartValidation()
            {
                validationsLeft = maxValidations;
                appliedFrame = frame;
            }

            void Validate(const Content& content)
            {
                --validationsLeft;
                const float maxFit = MaxFit();
                const bool canExpand = Config::GetAutoZoomMode() == Config::AutoZoomMode::Smart &&
                                       maxFit > 1.0f && TouchesExpandEdge(content);
                if (content.touchesEdge)
                {
                    if (roomFit >= 1.0f && !canExpand)
                    {
                        lastExpandEdge = false;
                        Finish();
                        return;
                    }
                    lastExpandEdge = canExpand && roomFit >= 1.0f;
                    if (lastExpandEdge)
                        minExpandEdgeFit = (std::max)(minExpandEdgeFit, roomFit);
                    const float upper = canExpand ? maxFit : 1.0f;
                    const float edgeStep = (roomFit >= 1.0f && canExpand) ? stepOut : validateStep;
                    SetFit((std::min)(roomFit * edgeStep, upper), "validated: edge");
                    appliedFrame = frame;
                    if (validationsLeft <= 0 || roomFit >= upper)
                        Finish();
                    return;
                }
                lastExpandEdge = false;
                float floorFit = minExpandEdgeFit > 0.0f
                                     ? (std::min)(maxFit, minExpandEdgeFit * 1.05f)
                                     : minFit;
                if (minExpandEdgeFit > 0.0f)
                {
                    // When an expanded room can lock static within MaxFit, keep a small breathing
                    // margin past its static threshold so side-door prompts never clip at the screen edge.
                    const float staticFit = CameraScroll::MinStaticFitForExpandedAxis();
                    if (staticFit > 1.0f && staticFit * 1.02f <= maxFit)
                        floorFit = (std::max)(floorFit, staticFit * 1.02f);
                }
                const float target = std::clamp(roomFit * content.need, floorFit, maxFit);
                if (std::abs(target - roomFit) <= validateTolerance * roomFit)
                {
                    Finish();
                    return;
                }
                SetFit(target, "validated: refit");
                appliedFrame = frame;
                if (validationsLeft <= 0 || roomFit >= maxFit)
                    Finish();
            }

            void Judge(const Content& content, ULONGLONG now)
            {
                if (!content.found)
                    return;
                --samplesLeft;
                const float maxFit = MaxFit();
                if (content.exact && validationsLeft > 0)
                {
                    Validate(content);
                    return;
                }
                if (!applied)
                {
                    const bool settled = SameBox(content, previous);
                    previous = content;
                    nextMeasure = now + settleGapMilliseconds;
                    if (!settled)
                        return;
                    applied = true;
                    enteredAt = now;
                    if (content.touchesEdge)
                    {
                        const bool canExpand = Config::GetAutoZoomMode() == Config::AutoZoomMode::Smart &&
                                               maxFit > 1.0f && TouchesExpandEdge(content);
                        const float upper = canExpand ? maxFit : 1.0f;
                        lastExpandEdge = canExpand;
                        if (canExpand)
                            minExpandEdgeFit = (std::max)(minExpandEdgeFit, roomFit);
                        SetFit((std::min)(roomFit * stepOut, upper), "room larger than view");
                        if (roomFit >= upper)
                            Finish();
                        else if (content.exact)
                            StartValidation();
                        return;
                    }
                    lastExpandEdge = false;
                    SPDLOG_INFO("Room lit {}%.", content.litPercent);
                    if (content.exact && content.litPercent < darkRoomLitPercent && !Config::zoomDarkRooms)
                    {
                        SetFit(1.0f, "dark room");
                        Finish();
                        return;
                    }
                    SetFit(std::clamp(roomFit * content.need, minFit, maxFit), "room entered");
                    if (content.exact)
                        StartValidation();
                    else
                        nextMeasure = enteredAt + followUpMilliseconds[0];
                    return;
                }
                if (content.touchesEdge)
                {
                    const bool canExpand = Config::GetAutoZoomMode() == Config::AutoZoomMode::Smart &&
                                           maxFit > 1.0f && TouchesExpandEdge(content);
                    const float upper = canExpand ? maxFit : 1.0f;
                    lastExpandEdge = canExpand && roomFit >= 1.0f;
                    if (roomFit >= upper)
                    {
                        Finish();
                        return;
                    }
                    SetFit((std::min)(roomFit * stepOut, upper), "edge reached");
                    if (roomFit >= upper)
                        Finish();
                    nextMeasure = now + settleGapMilliseconds;
                    return;
                }
                lastExpandEdge = false;
                const float wanted = std::clamp(roomFit * content.need, minFit, maxFit);
                if (wanted > roomFit)
                    SetFit(wanted, "follow-up");
                if (++followUp >= std::size(followUpMilliseconds))
                {
                    Finish();
                    return;
                }
                nextMeasure = enteredAt + followUpMilliseconds[followUp];
            }

            bool WantsFadeSample()
            {
                if (!measuring || !Config::autoZoom || cutsceneWas || frame <= 0 || frame == fadeSampleFrame ||
                    Config::GetAutoZoomMode() == Config::AutoZoomMode::Aspect)
                    return false;
                return !applied || (validationsLeft > 0 && frame > appliedFrame);
            }

            void OnFade(UnityObject overlay, UnityObject source, UnityObject destination, MethodInfo method)
            {
                if (source && FieldAt<float>(overlay, fadeIntensityOffset) > 0.0f)
                {
                    const UnityObject main = Unity::cameras.getMain(nullptr);
                    if (main && Unity::objects.getGameObject(overlay, nullptr) == Unity::objects.getGameObject(main, nullptr))
                    {
                        if (WantsFadeSample())
                        {
                            fadeSampleFrame = frame;
                            Judge(Measure(source, true), GetTickCount64());
                        }
                        else if (!Config::autoZoom && Config::GetAutoZoomMode() != Config::AutoZoomMode::Aspect &&
                                 inRoom && !hasMeasuredFit && !cutsceneWas && frame > 0 && frame != passiveSampleFrame)
                        {
                            // Passively cache the clean room fit during fade-in after 2 settled frames
                            // without changing zoom, so toggling AutoZoom on mid-room snaps immediately.
                            passiveSampleFrame = frame;
                            const Content content = Measure(source, true);
                            if (content.found)
                            {
                                const bool settled = SameBox(content, passivePrevious);
                                passivePrevious = content;
                                if (settled)
                                {
                                    // In Smart mode on non-16:9 displays, a room touching the display's expanded
                                    // axis at 1.0x needs active zoom-out stepping when AutoZoom is toggled on.
                                    if (TouchesExpandEdge(content) && MaxFit() > 1.0f)
                                    {
                                        passivePrevious = {};
                                    }
                                    else
                                    {
                                        const bool skip = content.touchesEdge ||
                                                          (content.litPercent < darkRoomLitPercent && !Config::zoomDarkRooms);
                                        measuredFit = skip ? 1.0f : std::clamp(content.need, minFit, 1.0f);
                                        hasMeasuredFit = true;
                                    }
                                }
                            }
                        }
                    }
                }
                fadeHook.call<void>(overlay, source, destination, method);
            }

            void Watch()
            {
                if (!available)
                    return;
                if (const bool cutscene = InCutscene(); cutscene != cutsceneWas)
                {
                    cutsceneWas = cutscene;
                    cutsceneActive = cutscene;
                    if (cutscene)
                    {
                        if (inRoom && applied)
                        {
                            savedFit = roomFit;
                            hasSavedFit = true;
                        }
                        measuring = false;
                        roomFitMeasuring = false;
                        SetFit(1.0f, "cutscene");
                    }
                    else if (inRoom && Config::autoZoom && Config::GetAutoZoomMode() != Config::AutoZoomMode::Aspect)
                    {
                        if (hasSavedFit)
                        {
                            hasSavedFit = false;
                            SetFit(savedFit, "cutscene ended");
                        }
                        else
                        {
                            Begin();
                        }
                    }
                }
            }

            void Update(UnityObject screen)
            {
                if (!available || !screen)
                    return;
                const Config::AutoZoomMode mode = Config::GetAutoZoomMode();
                if (mode != modeWas)
                {
                    modeWas = mode;
                    hasMeasuredFit = false;
                    hasSavedFit = false;
                    passivePrevious = {};
                    passiveSampleFrame = -1;
                    if (mode == Config::AutoZoomMode::Aspect)
                    {
                        measuring = false;
                        roomFitMeasuring = false;
                        roomFit = 1.0f;
                    }
                    else if (inRoom && Config::autoZoom && !cutsceneWas)
                    {
                        Begin();
                    }
                }
                const Size current = Resolution::Current();
                if (current != measuredFor)
                {
                    measuredFor = current;
                    hasMeasuredFit = false;
                    passivePrevious = {};
                    passiveSampleFrame = -1;
                    if (inRoom && mode != Config::AutoZoomMode::Aspect)
                        Begin();
                }
                if (Config::autoZoom != autoZoomWas)
                {
                    autoZoomWas = Config::autoZoom;
                    if (!autoZoomWas)
                    {
                        measuring = false;
                        roomFitMeasuring = false;
                        roomFit = 1.0f;
                    }
                    else if (inRoom && mode != Config::AutoZoomMode::Aspect)
                    {
                        if (hasMeasuredFit)
                        {
                            measuring = false;
                            roomFitMeasuring = false;
                            applied = true;
                            roomFit = measuredFit;
                            SPDLOG_INFO("Room fit {:.3f} (toggled on).", roomFit);
                        }
                        else
                        {
                            Begin();
                        }
                    }
                }
                if (mode == Config::AutoZoomMode::Aspect)
                    return;
                if (inRoom && !cutsceneWas)
                    ++frame;
                if (!measuring || !Config::autoZoom || cutsceneWas)
                    return;
                const ULONGLONG now = GetTickCount64();
                if (!applied && frame >= giveUpFrames)
                {
                    Finish();
                    return;
                }
                if (validationsLeft > 0)
                {
                    if (frame - (std::max)(fadeSampleFrame, appliedFrame) > 2)
                    {
                        if (lastExpandEdge && roomFit < MaxFit())
                        {
                            validationsLeft = 0;
                            nextMeasure = now + settleGapMilliseconds;
                        }
                        else
                        {
                            Finish();
                            return;
                        }
                    }
                    else
                    {
                        return;
                    }
                }
                if (!applied && fadeSampleFrame >= 0 && frame - fadeSampleFrame <= 1)
                    return;
                if (now < nextMeasure)
                    return;
                if (samplesLeft <= 0)
                {
                    Finish();
                    return;
                }
                nextMeasure = now + settleGapMilliseconds;
                Judge(Measure(screen, false), now);
            }

            void InstallFadeSampling()
            {
                const auto overlay = Il2Cpp::FindClass("UnityStandardAssets.ImageEffects", "ScreenOverlay");
                void* const intensity = overlay ? Il2Cpp::exports.getField(overlay, "intensity") : nullptr;
                if (!intensity)
                    return;
                fadeIntensityOffset = Il2Cpp::exports.getFieldOffset(intensity);
                InstallHook(fadeHook, Il2Cpp::FindMethodCode(overlay, "OnRenderImage", 2), OnFade,
                            "ScreenOverlay.OnRenderImage");
            }

            void Install(bool sceneHookInstalled)
            {
                using Il2Cpp::FindClass;
                using Il2Cpp::FindMethod;
                const auto renderTexture = FindClass("UnityEngine", "RenderTexture");
                const auto texture2D = FindClass("UnityEngine", "Texture2D");
                const auto room = FindClass("", "Room");
                available = sceneHookInstalled &&
                            FindMethod(getTemporary, renderTexture, "GetTemporary", 2) &&
                            FindMethod(releaseTemporary, renderTexture, "ReleaseTemporary", 1) &&
                            Il2Cpp::FindInternalCall(blit, "UnityEngine.Graphics::Blit2") &&
                            Il2Cpp::FindInternalCall(getActive, "UnityEngine.RenderTexture::GetActive") &&
                            Il2Cpp::FindInternalCall(setActive, "UnityEngine.RenderTexture::SetActive") &&
                            FindMethod(readPixels, texture2D, "ReadPixels", 3) &&
                            FindMethod(getPixels, texture2D, "GetPixels32", 0) &&
                            Unity::objects.isAlive != nullptr &&
                            FindMethod(setHideFlags, FindClass("UnityEngine", "Object"), "set_hideFlags", 1) &&
                            InstallHook(enterRoomHook, Il2Cpp::FindMethodCode(room, "EnterRoom", 0),
                                        OnEnterRoom, "Room.EnterRoom");
                if (!available)
                {
                    SPDLOG_WARN("AutoZoom is not available for this game version.");
                    return;
                }
                InstallFadeSampling();
                modeWas = Config::GetAutoZoomMode();
                autoZoomWas = Config::autoZoom;
                if (const auto blackBars = FindClass("", "BlackBars"))
                    blackBarsField = Il2Cpp::exports.getField(blackBars, "bars");
                if (const auto cutsceneManager = FindClass("", "CutsceneManager"))
                    InstallHook(cutsceneHook, Il2Cpp::FindMethodCode(cutsceneManager, "Cutscene", 0),
                                OnCutscene, "CutsceneManager.Cutscene");
                if (!gameStateField)
                    SPDLOG_WARN("Cutscene detection is not available for this game version.");
            }
        }

        void OnSceneChanged(int nextScene)
        {
            inGameplayScene = IsGameplayScene(nextScene);
            WorldPrompts::OnSceneChanged();
            CameraScroll::OnSceneChanged();
            RoomFit::OnSceneChanged();
        }

        void OnScreenQuadUpdate(UnityObject scaler, MethodInfo method)
        {
            screenQuadHook.call<void>(scaler, method);
            RoomFit::Update(FieldAt<UnityObject>(scaler, RoomFit::screenTextureOffset));
            const UnityObject quad = FieldAt<UnityObject>(scaler, screenQuadOffset);
            const Size screen = Resolution::Current();
            if (!quad || !screen.IsValid())
                return;
            // Scale both axes uniformly by the exact pixel scale of the MainScreen render texture
            // so texels remain square and integer-aligned without stretching.
            const Size frame = WantedFrame();
            const float pixelScale = (std::max)(static_cast<float>(screen.width) / static_cast<float>(frame.width),
                                                static_cast<float>(screen.height) / static_cast<float>(frame.height));
            const Unity::Vector3 scale{ frame.width * pixelScale * quadUnitsPerPixel,
                                        frame.height * pixelScale * quadUnitsPerPixel, 1.0f };
            Unity::objects.setLocalScale(quad, &scale, nullptr);
        }

        bool Install(bool sceneHookInstalled)
        {
            if (const auto playerState = Il2Cpp::FindClass("", "PlayerState"))
                gameStateField = Il2Cpp::exports.getField(playerState, "gameState");
            for (const char* name : selfSizingCameras)
                if (const UnityObject type = Il2Cpp::TypeOf(Il2Cpp::FindClass("", name)))
                    selfSizingTypes.push_back(type);
            if (selfSizingTypes.empty())
                return false;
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
                   InstallHook(screenQuadHook, Il2Cpp::FindMethodCode(Il2Cpp::FindClass("", "ScalePPCamera"), "Update", 0),
                               OnScreenQuadUpdate, "ScalePPCamera.Update") &&
                   (InstallHook(setTargetHook, icall("UnityEngine.Camera::set_targetTexture"), OnSetTarget,
                                "Camera.set_targetTexture"),
                    EventPick::Install(), AimCursor::Install(), MenuCursor::Install(), WorldPrompts::Install(),
                    CameraScroll::Install(), RoomFit::Install(sceneHookInstalled), true);
        }
    }
}

namespace SceneEvents
{
    namespace
    {
        SafetyHookInline sceneChangedHook;

        void OnSceneChanged(int previousScene, int nextScene, MethodInfo method)
        {
            sceneChangedHook.call<void>(previousScene, nextScene, method);
            StartupBlack::OnSceneChanged(nextScene);
            View::OnSceneChanged(nextScene);
        }

        bool Install()
        {
            return InstallHook(
                sceneChangedHook,
                Il2Cpp::FindMethodCode(Il2Cpp::FindClass("UnityEngine.SceneManagement", "SceneManager"),
                                       "Internal_ActiveSceneChanged", 2),
                OnSceneChanged, "SceneManager.Internal_ActiveSceneChanged");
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
            const int toggleKey = Config::AutoZoomKey();
            static int lastKey = 0;
            static bool wasDown = false;
            if (toggleKey != lastKey)
            {
                lastKey = toggleKey;
                wasDown = false;
            }
            if (toggleKey <= 0)
                return;
            const bool down = (GetAsyncKeyState(toggleKey) & 0x8000) != 0;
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
                View::MenuCursor::Tick();
                View::RoomFit::Watch();
                View::Update();
            }
            StartupBlack::DarkenStartupCameras();
            StartupBlack::TickUncloak();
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

namespace Intro
{
    namespace
    {
        SafetyHookInline loadLevelHook;
        SafetyHookInline openingCardsStartHook;
        void (*openingCardsSkip)(UnityObject screen, MethodInfo) = nullptr;
        bool redirected = false;
        UnityObject skippedInstance = nullptr;

        // StartupInitializer finishes preloading and calls NewApplication.LoadLevel("OpeningCard").
        // Redirecting straight to "MainMenu" prevents OpeningCard and its white sprites from loading at all.
        void OnLoadLevel(Il2Cpp::String* scene, MethodInfo method)
        {
            if (!redirected && Il2Cpp::exports.newString && Il2Cpp::Equals(scene, "OpeningCard"))
            {
                redirected = true;
                if (Il2Cpp::String* const mainMenu = Il2Cpp::exports.newString("MainMenu"))
                {
                    SPDLOG_INFO("Redirecting OpeningCard -> MainMenu.");
                    loadLevelHook.call<void>(mainMenu, method);
                    return;
                }
            }
            loadLevelHook.call<void>(scene, method);
        }

        // Fallback in case OpeningCard is entered via another code path: skip before Start() shows white masks.
        void OnOpeningCardsStart(UnityObject instance, MethodInfo method)
        {
            if (instance != skippedInstance && openingCardsSkip)
            {
                skippedInstance = instance;
                SPDLOG_INFO("Skipping OpeningCards.");
                openingCardsSkip(instance, nullptr);
                return;
            }
            openingCardsStartHook.call<void>(instance, method);
        }

        void Install()
        {
            if (const auto newApp = Il2Cpp::FindClass("", "NewApplication"))
            {
                if (void* const loadLevelString = Il2Cpp::FindMethodCodeByParamType(newApp, "LoadLevel", 1, Il2Cpp::typeString))
                    InstallHook(loadLevelHook, loadLevelString, OnLoadLevel, "NewApplication.LoadLevel(string)");
            }

            const auto cardsType = Il2Cpp::FindClass("", "OpeningCards");
            if (!Il2Cpp::FindMethod(openingCardsSkip, cardsType, "Skip", 0))
            {
                SPDLOG_WARN("OpeningCards.Skip not found for fallback skip.");
                return;
            }
            InstallHook(openingCardsStartHook, Il2Cpp::FindMethodCode(cardsType, "Start", 0),
                        OnOpeningCardsStart, "OpeningCards.Start");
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
            StartupBlack::InstallManagedHooks();
            if (!Unity::ResolveScreen() || !Resolution::Install())
                return false;
            const bool objectsResolved = Unity::ResolveObjects();
            if (Config::enabled && !objectsResolved)
                return false;
            const bool sceneHookInstalled = SceneEvents::Install();
            if (Config::enabled && !View::Install(sceneHookInstalled))
                return false;
            if (Config::skipIntro)
                Intro::Install();
            return Frame::Install();
        }

        UnityObject OnRuntimeInvoke(MethodInfo method, UnityObject object, void** arguments, UnityObject* exception)
        {
            std::call_once(firstInvoke, [] {
                if (!InstallRequiredHooks())
                {
                    StartupBlack::Finish("initialization failed");
                    ReportFailure("SIGNALIS_ARFix: unsupported game version. See SIGNALIS_ARFix.log.");
                }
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
        Window::InstallEarlyHooks();
        StartupBlack::InstallEarlyHooks();
        if (!Il2Cpp::WaitForGameAssembly() || !Il2Cpp::LoadExports() || !Startup::Install())
        {
            StartupBlack::Finish("GameAssembly unavailable");
            ReportFailure("SIGNALIS_ARFix: GameAssembly.dll is not usable. The fix is not active.");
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
        const auto ini = folder / (sFixName + ".ini");
        if (!Config::ReadBool(ini, L"Log", L"Enabled", true))
            spdlog::set_level(spdlog::level::off);
        else if (!OpenLog(folder / (sFixName + ".log")))
            return false;
        SPDLOG_INFO("{} v{}.", sFixName, sFixVersion);
        Config::Load(ini);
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
