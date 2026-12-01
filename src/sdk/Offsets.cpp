#include "Offsets.h"
#include "Config.h"
#include "utils/Memory.h"

#include <cstdio>
#include <cstring>

Offsets g_offsets;

namespace
{
    std::string Narrow(const std::wstring& wide)
    {
        const int size = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(),
            static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
        if (size <= 0) return {};
        std::string result(static_cast<size_t>(size), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
                            result.data(), size, nullptr, nullptr);
        return result;
    }

    std::wstring Widen(const std::string& narrow)
    {
        const int size = MultiByteToWideChar(CP_UTF8, 0, narrow.c_str(),
            static_cast<int>(narrow.size()), nullptr, 0);
        if (size <= 0) return {};
        std::wstring result(static_cast<size_t>(size), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, narrow.c_str(), static_cast<int>(narrow.size()),
                            result.data(), size);
        return result;
    }

    uintptr_t ReadRvaFrom(const std::wstring& path, const wchar_t* section,
                          const wchar_t* key)
    {
        wchar_t buf[128] = {};
        GetPrivateProfileStringW(section, key, L"0", buf, 128, path.c_str());
        const uintptr_t rva = ParseInt(Narrow(std::wstring(buf)));
        // Write back a normalized 0x-prefixed value so the user sees a template.
        wchar_t normalized[32] = {};
        swprintf_s(normalized, L"0x%llX", static_cast<unsigned long long>(rva));
        WritePrivateProfileStringW(section, key, normalized, path.c_str());
        return rva;
    }

    std::string ReadPatternFrom(const std::wstring& path, const wchar_t* key)
    {
        wchar_t buf[256] = {};
        GetPrivateProfileStringW(L"Patterns", key, L"", buf, 256, path.c_str());
        return Narrow(std::wstring(buf));
    }

    // Patterns usually point at an instruction like `48 8B 05 ?? ?? ?? ??` (mov rax, [rip+X]).
    // Resolve the RIP-relative operand when present; otherwise use the match address itself.
    uintptr_t ResolvePattern(const std::string& pattern)
    {
        if (pattern.empty()) return 0;
        const uintptr_t match = Memory::ScanGame(pattern);
        if (!match) return 0;

        if (!CanRead(reinterpret_cast<const void*>(match), 6)) return match;
        const auto* bytes = reinterpret_cast<const uint8_t*>(match);
        const bool isCall = bytes[0] == 0xE8 || bytes[0] == 0xE9;
        const bool isRipMov = (bytes[0] == 0x48 || bytes[0] == 0x4C) &&
                              (bytes[1] == 0x8B || bytes[1] == 0x8D || bytes[1] == 0x89) &&
                              ((bytes[2] & 0xC7) == 0x05);
        return (isRipMov || isCall) ? Memory::FollowRipRelative(match) : match;
    }

    void WriteRvaTo(const std::wstring& path, const wchar_t* section,
                    const wchar_t* key, uint64_t value)
    {
        wchar_t normalized[32] = {};
        swprintf_s(normalized, L"0x%llX", static_cast<unsigned long long>(value));
        WritePrivateProfileStringW(section, key, normalized, path.c_str());
    }

    void CopyPattern(char* destination, size_t size, const std::string& value)
    {
        std::strncpy(destination, value.c_str(), size - 1);
        destination[size - 1] = '\0';
    }

    struct ModuleIdentity
    {
        DWORD timeDateStamp = 0;
        DWORD sizeOfImage = 0;
        DWORD checkSum = 0;
    };

    bool ReadModuleIdentity(ModuleIdentity& identity)
    {
        if (!g_gameBase) return false;

        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_gameBase);
        if (!CanRead(dos, sizeof(*dos)) || dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        if (dos->e_lfanew <= 0) return false;

        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
            g_gameBase + static_cast<uintptr_t>(dos->e_lfanew));
        if (!CanRead(nt, sizeof(*nt)) || nt->Signature != IMAGE_NT_SIGNATURE) return false;

        identity.timeDateStamp = nt->FileHeader.TimeDateStamp;
        identity.sizeOfImage = nt->OptionalHeader.SizeOfImage;
        identity.checkSum = nt->OptionalHeader.CheckSum;
        return identity.sizeOfImage != 0;
    }

    std::string Hex(DWORD value)
    {
        char buffer[16] = {};
        std::snprintf(buffer, sizeof(buffer), "%08lX", static_cast<unsigned long>(value));
        return buffer;
    }

    std::wstring ProfileSection(const std::string& key)
    {
        return L"Profile." + Widen(key);
    }
}

void OffsetEditor::LoadFrom(const std::wstring& path)
{
    tick = static_cast<uint64_t>(ReadRvaFrom(path, L"Addresses", L"Tick"));
    localPlayer = static_cast<uint64_t>(ReadRvaFrom(path, L"Addresses", L"LocalPlayer"));
    gamma = static_cast<uint64_t>(ReadRvaFrom(path, L"Addresses", L"Gamma"));
    level = static_cast<uint64_t>(ReadRvaFrom(path, L"Addresses", L"Level"));
    camera = static_cast<uint64_t>(ReadRvaFrom(path, L"Addresses", L"Camera"));

    levelEntityList = static_cast<uint64_t>(ReadRvaFrom(path, L"Offsets", L"LevelEntityList"));
    levelTime = static_cast<uint64_t>(ReadRvaFrom(path, L"Offsets", L"LevelTime"));
    entityListStride = static_cast<int>(ReadRvaFrom(path, L"Offsets", L"EntityListStride"));
    if (entityListStride != 4 && entityListStride != 8) entityListStride = 8;

    entityPosition = static_cast<uint64_t>(ReadRvaFrom(path, L"Offsets", L"EntityPosition"));
    entityVelocity = static_cast<uint64_t>(ReadRvaFrom(path, L"Offsets", L"EntityVelocity"));
    entityOnGround = static_cast<uint64_t>(ReadRvaFrom(path, L"Offsets", L"EntityOnGround"));
    entityInWater = static_cast<uint64_t>(ReadRvaFrom(path, L"Offsets", L"EntityInWater"));
    entityHealth = static_cast<uint64_t>(ReadRvaFrom(path, L"Offsets", L"EntityHealth"));
    entityName = static_cast<uint64_t>(ReadRvaFrom(path, L"Offsets", L"EntityName"));
    playerVTable = static_cast<uint64_t>(ReadRvaFrom(path, L"Offsets", L"PlayerVTable"));
    viewProj = static_cast<uint64_t>(ReadRvaFrom(path, L"Offsets", L"ViewProj"));
    matrixTransposed = ReadRvaFrom(path, L"Offsets", L"MatrixTransposed") != 0;

    CopyPattern(levelPattern, sizeof(levelPattern), ReadPatternFrom(path, L"Level"));
    CopyPattern(cameraPattern, sizeof(cameraPattern), ReadPatternFrom(path, L"Camera"));
}

void OffsetEditor::SaveTo(const std::wstring& path) const
{
    WriteRvaTo(path, L"Addresses", L"Tick", tick);
    WriteRvaTo(path, L"Addresses", L"LocalPlayer", localPlayer);
    WriteRvaTo(path, L"Addresses", L"Gamma", gamma);
    WriteRvaTo(path, L"Addresses", L"Level", level);
    WriteRvaTo(path, L"Addresses", L"Camera", camera);

    WriteRvaTo(path, L"Offsets", L"LevelEntityList", levelEntityList);
    WriteRvaTo(path, L"Offsets", L"LevelTime", levelTime);
    WriteRvaTo(path, L"Offsets", L"EntityPosition", entityPosition);
    WriteRvaTo(path, L"Offsets", L"EntityVelocity", entityVelocity);
    WriteRvaTo(path, L"Offsets", L"EntityOnGround", entityOnGround);
    WriteRvaTo(path, L"Offsets", L"EntityInWater", entityInWater);
    WriteRvaTo(path, L"Offsets", L"EntityHealth", entityHealth);
    WriteRvaTo(path, L"Offsets", L"EntityName", entityName);
    WriteRvaTo(path, L"Offsets", L"PlayerVTable", playerVTable);
    WriteRvaTo(path, L"Offsets", L"ViewProj", viewProj);

    wchar_t number[32] = {};
    swprintf_s(number, L"%d", entityListStride);
    WritePrivateProfileStringW(L"Offsets", L"EntityListStride", number, path.c_str());
    WritePrivateProfileStringW(L"Offsets", L"MatrixTransposed",
                               matrixTransposed ? L"1" : L"0", path.c_str());

    WritePrivateProfileStringW(L"Patterns", L"Level", Widen(levelPattern).c_str(), path.c_str());
    WritePrivateProfileStringW(L"Patterns", L"Camera", Widen(cameraPattern).c_str(), path.c_str());
}

bool OffsetEditor::HasAnyOffset() const
{
    return tick || localPlayer || gamma || level || camera ||
           levelEntityList || levelTime || entityListStride != 8 ||
           entityPosition || entityVelocity || entityOnGround || entityInWater ||
           entityHealth || entityName || playerVTable || viewProj || matrixTransposed ||
           levelPattern[0] || cameraPattern[0];
}

void OffsetEditor::LoadFromIni()
{
    LoadFrom(Config::IniPath());
}

void OffsetEditor::SaveToIni() const
{
    SaveTo(Config::IniPath());
}

namespace OffsetProfiles
{
    std::string CurrentKey()
    {
        ModuleIdentity identity{};
        if (!ReadModuleIdentity(identity)) return {};
        return "M" + Hex(identity.timeDateStamp) + "-" + Hex(identity.sizeOfImage) +
               "-" + Hex(identity.checkSum);
    }

    bool LoadForCurrentModule(OffsetEditor& editor)
    {
        const std::string key = CurrentKey();
        if (key.empty()) return false;

        const std::wstring path = Config::ProfilesIniPath();
        const std::wstring section = ProfileSection(key);
        wchar_t stored[128] = {};
        GetPrivateProfileStringW(section.c_str(), L"Identity", L"", stored, 128, path.c_str());
        if (Narrow(std::wstring(stored)) != key) return false;

        editor.LoadFrom(path);
        Log("Offsets: loaded version profile %s", key.c_str());
        return true;
    }

    void SaveForCurrentModule(const OffsetEditor& editor)
    {
        const std::string key = CurrentKey();
        if (key.empty()) return;

        const std::wstring path = Config::ProfilesIniPath();
        editor.SaveTo(path);
        const std::wstring section = ProfileSection(key);
        WritePrivateProfileStringW(section.c_str(), L"Identity", Widen(key).c_str(), path.c_str());
        Log("Offsets: saved version profile %s", key.c_str());
    }
}

void Offsets::Load()
{
    OffsetEditor editor;
    const std::string profileKey = OffsetProfiles::CurrentKey();
    if (!OffsetProfiles::LoadForCurrentModule(editor))
    {
        editor.LoadFromIni();
        if (!profileKey.empty())
            Log("Offsets: no version profile for %s; using BedrockMenu.ini", profileKey.c_str());
    }

    const uintptr_t tickRva = static_cast<uintptr_t>(editor.tick);
    const uintptr_t localPlayerRva = static_cast<uintptr_t>(editor.localPlayer);
    const uintptr_t gammaRva = static_cast<uintptr_t>(editor.gamma);
    const uintptr_t levelRva = static_cast<uintptr_t>(editor.level);
    const uintptr_t cameraRva = static_cast<uintptr_t>(editor.camera);

    levelEntityList = static_cast<uintptr_t>(editor.levelEntityList);
    levelTime = static_cast<uintptr_t>(editor.levelTime);
    entityListStride = editor.entityListStride;
    if (entityListStride != 4 && entityListStride != 8) entityListStride = 8;

    entityPosition = static_cast<uintptr_t>(editor.entityPosition);
    entityVelocity = static_cast<uintptr_t>(editor.entityVelocity);
    entityOnGround = static_cast<uintptr_t>(editor.entityOnGround);
    entityInWater = static_cast<uintptr_t>(editor.entityInWater);
    entityHealth = static_cast<uintptr_t>(editor.entityHealth);
    entityName = static_cast<uintptr_t>(editor.entityName);
    playerVTable = static_cast<uintptr_t>(editor.playerVTable);
    viewProj = static_cast<uintptr_t>(editor.viewProj);
    matrixTransposed = editor.matrixTransposed;

    tickFunction = Absolute(tickRva);
    localPlayerPointer = Absolute(localPlayerRva);
    gammaAddress = Absolute(gammaRva);
    levelPointer = Absolute(levelRva);
    cameraPointer = Absolute(cameraRva);

    const uintptr_t levelFromPattern = ResolvePattern(editor.levelPattern);
    const uintptr_t cameraFromPattern = ResolvePattern(editor.cameraPattern);
    if (levelPointer == 0 && levelFromPattern) levelPointer = levelFromPattern;
    if (cameraPointer == 0 && cameraFromPattern) cameraPointer = cameraFromPattern;

    Log("Offsets: base=0x%llX tick=0x%llX localPlayer=0x%llX level=0x%llX camera=0x%llX profile=%s",
        static_cast<unsigned long long>(g_gameBase),
        static_cast<unsigned long long>(tickFunction),
        static_cast<unsigned long long>(localPlayerPointer),
        static_cast<unsigned long long>(levelPointer),
        static_cast<unsigned long long>(cameraPointer),
        profileKey.empty() ? "none" : profileKey.c_str());
}
