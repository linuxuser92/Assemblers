#include "Menu.h"
#include "common.h"
#include "Config.h"
#include "Game.h"
#include "Features.h"
#include "GameHook.h"
#include "AutoDetect.h"
#include "DetectScoring.h"
#include "sdk/Offsets.h"
#include "sdk/Player.h"
#include "sdk/SignatureResolver.h"
#include "sdk/Types.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

static bool s_debugConsoleOpen = false;
static ImVec2 s_consolePos(200.0f, 160.0f);
static bool s_espWindowOpen = true;
static bool s_movementWindowOpen = true;
static bool s_combatWindowOpen = true;
static bool s_worldWindowOpen = true;
static bool s_offsetsWindowOpen = false;
static bool s_settingsWindowOpen = false;
static OffsetEditor s_offsetEditor;
static bool s_offsetEditorLoaded = false;
static SignatureResolver::Report s_signatureReport;

static std::vector<AutoDetect::PlayerCandidate> s_playerCandidates;
static AutoDetect::VelocitySession s_velocitySession;
static AutoDetect::PositionSession s_positionSession;
static bool s_velocityAutoPrompted = false;
static bool s_flyPositionPrompted = false;
static uintptr_t s_selectedPlayer = 0;
static Vec3 s_selectedPosition{};
static bool s_filterByCoordinates = false;
static float s_detectX = 0.0f;
static float s_detectY = 0.0f;
static float s_detectZ = 0.0f;
static std::string s_setupStatus = "idle";

namespace
{
    void HandleWindowMovement()
    {
        const auto down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
        if (!down(VK_CONTROL)) return;

        // Feature windows are moved by dragging their title bars. Ctrl + Shift + arrows
        // remains as a keyboard fallback for the debug console.
        if (!down(VK_SHIFT) || !s_debugConsoleOpen) return;
        ImVec2* target = &s_consolePos;

        constexpr float step = 14.0f;
        if (down(VK_LEFT)) target->x -= step;
        if (down(VK_RIGHT)) target->x += step;
        if (down(VK_UP)) target->y -= step;
        if (down(VK_DOWN)) target->y += step;
    }

    ImVec4 AccentColor()
    {
        return ImVec4(0.32f, 0.79f, 1.0f, 1.0f);
    }

    void SectionHeader(const char* label)
    {
        ImGui::Spacing();
        ImFont* header = UiHeaderFont();
        if (header) ImGui::PushFont(header);

        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float height = ImGui::GetFontSize();
        ImGui::GetWindowDrawList()->AddRectFilled(
            pos, ImVec2(pos.x + 3.0f * UiScale(), pos.y + height),
            IM_COL32(82, 201, 255, 235), 1.5f * UiScale());
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 10.0f * UiScale());
        ImGui::TextColored(AccentColor(), "%s", label);

        if (header) ImGui::PopFont();
        ImGui::Spacing();
    }

    struct RequirementRow
    {
        const char* label;
        bool ok;
        bool optional;
    };

    void DrawRequirementTable(const char* id, const RequirementRow* rows, int count)
    {
        const ImGuiTableFlags flags = ImGuiTableFlags_SizingStretchProp |
                                      ImGuiTableFlags_NoSavedSettings;
        if (!ImGui::BeginTable(id, 2, flags)) return;

        ImGui::TableSetupColumn("##name", ImGuiTableColumnFlags_WidthStretch, 0.72f);
        ImGui::TableSetupColumn("##state", ImGuiTableColumnFlags_WidthStretch, 0.28f);

        const float scale = UiScale();
        ImDrawList* draw = ImGui::GetWindowDrawList();

        for (int i = 0; i < count; ++i)
        {
            const auto& row = rows[i];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();

            const ImVec2 start = ImGui::GetCursorScreenPos();
            const float lineH = ImGui::GetTextLineHeight();
            const float radius = 3.0f * scale;
            const ImU32 dot = row.ok ? IM_COL32(84, 232, 140, 255)
                                     : (row.optional ? IM_COL32(126, 132, 148, 255)
                                                     : IM_COL32(250, 104, 94, 255));
            draw->AddCircleFilled(ImVec2(start.x + radius, start.y + lineH * 0.5f),
                                  radius, dot);

            ImGui::Dummy(ImVec2(radius * 2.0f + 6.0f * scale, lineH));
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::TextUnformatted(row.label);

            ImGui::TableNextColumn();
            if (row.ok)
                ImGui::TextColored(ImVec4(0.38f, 0.92f, 0.60f, 1.0f), "OK");
            else if (row.optional)
                ImGui::TextDisabled("OPTIONAL");
            else
                ImGui::TextColored(ImVec4(1.0f, 0.46f, 0.42f, 1.0f), "MISSING");
        }

        ImGui::EndTable();
    }

    struct CheckboxRow
    {
        const char* label;
        bool* value;
    };

    void DrawCheckboxGrid(const char* id, const CheckboxRow* rows, int count, int columns = 2)
    {
        const ImGuiTableFlags flags = ImGuiTableFlags_SizingStretchSame |
                                      ImGuiTableFlags_NoSavedSettings;
        if (!ImGui::BeginTable(id, columns, flags)) return;
        for (int i = 0; i < count; ++i)
        {
            if (i % columns == 0) ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Checkbox(rows[i].label, rows[i].value);
        }
        ImGui::EndTable();
    }

    void Hint(const char* text)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.56f, 0.62f, 0.72f, 1.0f));
        ImGui::TextWrapped("%s", text);
        ImGui::PopStyleColor();
    }

    void WarningText(const char* text)
    {
        ImGui::TextColored(ImVec4(1.0f, 0.46f, 0.42f, 1.0f), "%s", text);
    }

    void NoticeText(const char* text)
    {
        ImGui::TextColored(ImVec4(1.0f, 0.74f, 0.34f, 1.0f), "%s", text);
    }

    template <typename T, size_t N>
    constexpr int Count(const T (&)[N])
    {
        return static_cast<int>(N);
    }

    // Window positions/sizes are authored at 96 DPI; scale them with the same factor
    // applied to the ImGui style so the first-use layout stays proportional.
    ImVec2 UiSize(float width, float height)
    {
        return ImVec2(width * UiScale(), height * UiScale());
    }

    bool MovementKeysHeld()
    {
        const auto down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
        return down('W') || down('A') || down('S') || down('D');
    }

    void ReloadEditorOffsets()
    {
        // A saved profile for this game build wins; the generic INI is the fallback for
        // manual edits before the first successful detection/save.
        if (!OffsetProfiles::LoadForCurrentModule(s_offsetEditor))
            s_offsetEditor.LoadFromIni();
        s_signatureReport = SignatureResolver::Resolve(s_offsetEditor, false);
    }

    void ApplyEditorOffsets(bool learnPatterns = true)
    {
        // Resolve patterns first. This fills only fields that are still zero, so manual
        // values and the current version profile keep precedence.
        s_signatureReport = SignatureResolver::Resolve(s_offsetEditor, true);

        // Every known root RVA gets a signature once, so a future game update can resolve
        // it again automatically. Existing patterns are never replaced here.
        if (learnPatterns)
        {
            const int learned = SignatureResolver::LearnPatterns(s_offsetEditor);
            if (learned) Log("Signature learn: wrote %d new pattern(s) for known RVAs", learned);
        }

        s_offsetEditor.SaveToIni();
        if (s_offsetEditor.HasAnyOffset())
            OffsetProfiles::SaveForCurrentModule(s_offsetEditor);
        g_offsets.Load();
        GameHook::Refresh();
        Log("Offsets applied and saved to the current version profile; tick hook refreshed");
    }

    void FilterPlayerCandidates(std::vector<AutoDetect::PlayerCandidate>& candidates,
                                bool filter, float x, float y, float z)
    {
        if (!filter) return;
        const Vec3 target{ x, y, z };
        candidates.erase(
            std::remove_if(candidates.begin(), candidates.end(),
                [&](const AutoDetect::PlayerCandidate& c) {
                    const Vec3& p = c.position;
                    return std::fabs(p.x - target.x) >= 3.0f ||
                           std::fabs(p.y - target.y) >= 3.0f ||
                           std::fabs(p.z - target.z) >= 3.0f;
                }),
            candidates.end());
    }

    struct Toast
    {
        std::string text;
        ImU32 color = IM_COL32(210, 230, 255, 255);
        ULONGLONG created = 0;
        ULONGLONG duration = 2600;
    };
    std::vector<Toast> s_toasts;

    void NotifyColored(ImU32 color, const char* fmt, ...)
    {
        if (!Config::g_settings.notificationsEnabled) return;

        char buffer[256] = {};
        va_list args = {};
        va_start(args, fmt);
        std::vsnprintf(buffer, sizeof(buffer), fmt, args);
        va_end(args);

        s_toasts.push_back({ buffer, color, GetTickCount64(), 2600 });
        if (s_toasts.size() > 6) s_toasts.erase(s_toasts.begin());
    }

    void Notify(const char* fmt, ...)
    {
        char buffer[256] = {};
        va_list args = {};
        va_start(args, fmt);
        std::vsnprintf(buffer, sizeof(buffer), fmt, args);
        va_end(args);
        NotifyColored(IM_COL32(210, 230, 255, 255), "%s", buffer);
    }

    ImU32 WithAlpha(ImU32 color, float alpha)
    {
        ImVec4 value = ImGui::ColorConvertU32ToFloat4(color);
        value.w *= (std::max)(0.0f, (std::min)(1.0f, alpha));
        return ImGui::ColorConvertFloat4ToU32(value);
    }

    void StartFlySetupIfNeeded(bool quiet = false)
    {
        // Fly is position-only. It does not need EntityVelocity and does not use CanFly.
        if (g_offsets.entityPosition || s_flyPositionPrompted || s_positionSession.active) return;

        uintptr_t player = Bedrock::Player::Local().Address();
        if (!player) player = s_selectedPlayer;

        if (!player || !CanRead(reinterpret_cast<const void*>(player), sizeof(Vec3)))
        {
            Log("Fly setup skipped: LocalPlayer 0x%llX is not readable",
                static_cast<unsigned long long>(player));
            if (!quiet)
                NotifyColored(IM_COL32(255, 120, 110, 255),
                              "Fly: LocalPlayer is missing - run auto-setup first");
            return;
        }

        s_flyPositionPrompted = true;
        uint64_t positionOffset = 0;
        bool detected = AutoDetect::DetectEntityPositionFromPlayer(player, positionOffset);
        if (!detected)
        {
            const Vec3 expected{ s_detectX, s_detectY, s_detectZ };
            detected = AutoDetect::DetectEntityPosition(player, expected, positionOffset);
        }

        if (!detected)
        {
            // Coordinates did not match, so fall back to movement-based detection. The user
            // only needs to walk; velocity is excluded using the existing offset.
            if (!s_positionSession.active)
            {
                s_flyPositionPrompted = false;
                AutoDetect::StartPositionScan(s_positionSession, player,
                                              g_offsets.entityVelocity);
                s_setupStatus = "Release movement keys, then walk with W/A/S/D.";
                if (!quiet)
                    NotifyColored(IM_COL32(255, 200, 110, 255),
                                  "Release movement keys, then walk to detect position");
            }
            return;
        }

        s_offsetEditor.entityPosition = positionOffset;
        ApplyEditorOffsets();
        s_setupStatus = "Fly ready (position mode). Hold Space to climb, Ctrl to descend.";
        NotifyColored(IM_COL32(110, 255, 140, 255), "Fly ready (position mode)");
    }

    // Fills missing offsets without any menu interaction. Runs from the render loop while
    // Fly or ESP is enabled. Manual/profile values are never replaced; only zero fields are
    // filled, and results are validated by the same conservative AutoDetect heuristics.
    bool BootstrapOffsets(bool wantEsp, bool quiet)
    {
        if (!s_offsetEditorLoaded)
        {
            ReloadEditorOffsets();
            s_offsetEditorLoaded = true;
        }

        uintptr_t player = Bedrock::Player::Local().Address();
        if (!player) player = s_selectedPlayer;
        if (!player || !CanRead(reinterpret_cast<const void*>(player), sizeof(Vec3)))
            return false;

        bool changed = false;
        Vec3 position{};
        bool havePosition = s_offsetEditor.entityPosition != 0 &&
                            Bedrock::ReadValue(player + s_offsetEditor.entityPosition, position) &&
                            AutoDetectScore::IsPlausiblePlayerPosition(position);
        if (!havePosition)
        {
            uint64_t detected = 0;
            if (AutoDetect::DetectEntityPositionFromPlayer(player, detected) &&
                Bedrock::ReadValue(player + detected, position) &&
                AutoDetectScore::IsPlausiblePlayerPosition(position))
            {
                s_offsetEditor.entityPosition = detected;
                havePosition = true;
                changed = true;
                Log("Bootstrap: EntityPosition 0x%llX",
                    static_cast<unsigned long long>(detected));
            }
        }

        if (!havePosition)
        {
            Log("Bootstrap: player 0x%llX has no detectable position yet",
                static_cast<unsigned long long>(player));
            return changed;
        }

        bool espChanged = false;
        if (wantEsp && (!s_offsetEditor.level || !s_offsetEditor.levelEntityList ||
                        !s_offsetEditor.camera || !s_offsetEditor.viewProj))
        {
            AutoDetect::PlayerCandidate candidate{};
            candidate.rva = s_offsetEditor.localPlayer;
            candidate.player = player;
            candidate.position = position;

            AutoDetect::EspDetection detected{};
            const ImVec2 viewport = g_game.Viewport();
            AutoDetect::DetectEsp(candidate, viewport.x, viewport.y, detected);

            if (!s_offsetEditor.level && detected.level)
            {
                s_offsetEditor.level = detected.level;
                espChanged = true;
            }
            if (!s_offsetEditor.levelEntityList && detected.levelEntityList)
            {
                s_offsetEditor.levelEntityList = detected.levelEntityList;
                s_offsetEditor.entityListStride = detected.entityListStride;
                espChanged = true;
            }
            if (!s_offsetEditor.camera && detected.camera)
            {
                s_offsetEditor.camera = detected.camera;
                espChanged = true;
            }
            if (!s_offsetEditor.viewProj && detected.viewProj)
            {
                s_offsetEditor.viewProj = detected.viewProj;
                s_offsetEditor.matrixTransposed = detected.matrixTransposed;
                espChanged = true;
            }

            if (espChanged)
            {
                changed = true;
                Log("Bootstrap: Level 0x%llX list 0x%llX stride %d Camera 0x%llX ViewProj 0x%llX",
                    static_cast<unsigned long long>(s_offsetEditor.level),
                    static_cast<unsigned long long>(s_offsetEditor.levelEntityList),
                    s_offsetEditor.entityListStride,
                    static_cast<unsigned long long>(s_offsetEditor.camera),
                    static_cast<unsigned long long>(s_offsetEditor.viewProj));
            }
        }

        if (changed)
        {
            // Learn later on an explicit Save & apply so the automatic path stays quick.
            ApplyEditorOffsets(false);
            if (!quiet)
            {
                NotifyColored(IM_COL32(110, 255, 140, 255),
                              "Auto-setup applied%s",
                              espChanged ? " (Fly + ESP)" : " (Fly)");
            }
        }

        return changed;
    }

    struct HudLine
    {
        std::string text;
        ImU32 color = IM_COL32(235, 240, 250, 255);
    };

    void DrawHud(ImDrawList* drawList, const ImVec2& viewport)
    {
        static ULONGLONG lastTick = 0;
        static float smoothedFps = 0.0f;

        const ULONGLONG now = GetTickCount64();
        if (lastTick != 0)
        {
            const float delta = static_cast<float>(now - lastTick) / 1000.0f;
            if (delta > 0.0f && delta < 1.0f)
            {
                const float instant = 1.0f / delta;
                smoothedFps = smoothedFps <= 0.0f ? instant
                                                  : smoothedFps * 0.9f + instant * 0.1f;
            }
        }
        lastTick = now;

        const auto& s = Config::g_settings;
        std::vector<HudLine> lines;

        if (s.hudShowFps)
            lines.push_back({ "FPS  " + std::to_string(static_cast<int>(smoothedFps)),
                              IM_COL32(206, 228, 255, 255) });

        if (s.hudShowCoords)
        {
            if (g_offsets.localPlayerPointer && g_offsets.entityPosition)
            {
                const Vec3 p = g_game.LocalPosition();
                char text[96] = {};
                std::snprintf(text, sizeof(text), "XYZ  %.1f / %.1f / %.1f",
                              p.x, p.y, p.z);
                lines.push_back({ text, IM_COL32(168, 248, 208, 255) });
            }
            else
            {
                lines.push_back({ "XYZ  unavailable", IM_COL32(148, 152, 164, 255) });
            }
        }

        if (s.hudShowSpeed)
        {
            if (g_offsets.localPlayerPointer && g_offsets.entityVelocity)
            {
                const Vec3 v = g_game.LocalVelocity();
                const float speed = std::sqrt(v.x * v.x + v.z * v.z);
                char text[64] = {};
                std::snprintf(text, sizeof(text), "SPEED  %.1f b/s", speed);
                lines.push_back({ text, IM_COL32(255, 208, 148, 255) });
            }
            else
            {
                lines.push_back({ "SPEED  unavailable", IM_COL32(148, 152, 164, 255) });
            }
        }

        if (s.hudShowStatus)
        {
            const auto statusColor = [](bool on) {
                return on ? IM_COL32(104, 250, 168, 255) : IM_COL32(132, 138, 150, 255);
            };
            char text[128] = {};
            std::snprintf(text, sizeof(text),
                          "FLY %s   JESUS %s   KA %s   ESP %s   LIGHT %s",
                          s.fly ? "ON" : "OFF",
                          s.jesus ? "ON" : "OFF",
                          s.killAura ? "ON" : "OFF",
                          s.espEnabled ? "ON" : "OFF",
                          s.fullbright ? "ON" : "OFF");
            lines.push_back({ text, statusColor(s.fly || s.jesus || s.killAura ||
                                                s.espEnabled || s.fullbright) });

            if (s.speedMultiplier > 1.01f)
            {
                std::snprintf(text, sizeof(text), "SPEED MULTIPLIER  %.2fx",
                              s.speedMultiplier);
                lines.push_back({ text, IM_COL32(255, 208, 148, 255) });
            }
        }

        if (lines.empty()) return;

        const float scale = UiScale();
        const float pad = 11.0f * scale;
        const float lineGap = 3.0f * scale;

        ImFont* header = UiHeaderFont();
        if (header) ImGui::PushFont(header);
        const ImVec2 titleSize = ImGui::CalcTextSize("ASSEMBLERS");
        const float titleHeight = ImGui::GetFontSize();
        if (header) ImGui::PopFont();

        float width = titleSize.x;
        float bodyHeight = 0.0f;
        for (const auto& line : lines)
        {
            const ImVec2 size = ImGui::CalcTextSize(line.text.c_str());
            width = (std::max)(width, size.x);
            bodyHeight += size.y + lineGap;
        }

        const float separatorGap = 6.0f * scale;
        const float height = titleHeight + separatorGap * 2.0f + bodyHeight;
        const ImVec2 pos((std::max)(0.0f, (std::min)(s.hudX, viewport.x - width - pad * 2.0f - 20.0f)),
                         (std::max)(0.0f, (std::min)(s.hudY, viewport.y - height - pad * 2.0f - 20.0f)));
        const ImVec2 maxPos(pos.x + width + pad * 2.0f, pos.y + height + pad * 2.0f);

        // Soft drop shadow, card, accent rail and hairline border.
        drawList->AddRectFilled({ pos.x + 2.0f * scale, pos.y + 4.0f * scale },
                                { maxPos.x + 2.0f * scale, maxPos.y + 4.0f * scale },
                                IM_COL32(0, 0, 0, 90), 7.0f * scale);
        drawList->AddRectFilled(pos, maxPos, IM_COL32(9, 13, 21, 214), 7.0f * scale);
        drawList->AddRectFilled(pos, { pos.x + 3.0f * scale, maxPos.y },
                                IM_COL32(82, 201, 255, 235), 7.0f * scale);
        drawList->AddRect(pos, maxPos, IM_COL32(92, 160, 220, 120), 7.0f * scale, 0, 1.0f);

        float y = pos.y + pad;
        if (header) ImGui::PushFont(header);
        drawList->AddText({ pos.x + pad + 4.0f * scale, y }, IM_COL32(120, 210, 255, 255),
                          "ASSEMBLERS");
        if (header) ImGui::PopFont();
        y += titleHeight + separatorGap;

        drawList->AddLine({ pos.x + pad + 4.0f * scale, y },
                          { maxPos.x - pad, y }, IM_COL32(70, 110, 150, 140), 1.0f);
        y += separatorGap;

        for (const auto& line : lines)
        {
            drawList->AddText({ pos.x + pad + 4.0f * scale, y }, line.color,
                              line.text.c_str());
            y += ImGui::CalcTextSize(line.text.c_str()).y + lineGap;
        }
    }

    void DrawNotifications(ImDrawList* drawList, const ImVec2& viewport)
    {
        const ULONGLONG now = GetTickCount64();
        s_toasts.erase(
            std::remove_if(s_toasts.begin(), s_toasts.end(),
                [now](const Toast& toast) {
                    return now >= toast.created + toast.duration;
                }),
            s_toasts.end());

        const float scale = UiScale();
        const float pad = 10.0f * scale;
        float y = 12.0f * scale;

        for (const auto& toast : s_toasts)
        {
            const ImVec2 textSize = ImGui::CalcTextSize(toast.text.c_str());
            const ImVec2 size(textSize.x + pad * 2.0f, textSize.y + pad * 0.9f);
            const ImVec2 pos(viewport.x - size.x - 14.0f * scale, y);

            const ULONGLONG age = now - toast.created;
            const ULONGLONG remaining = toast.created + toast.duration - now;
            float alpha = 1.0f;
            if (age < 180)
                alpha = static_cast<float>(age) / 180.0f;
            if (remaining < 400)
                alpha = (std::min)(alpha, static_cast<float>(remaining) / 400.0f);
            alpha = (std::max)(0.0f, (std::min)(1.0f, alpha));

            const ImVec2 maxPos(pos.x + size.x, pos.y + size.y);
            drawList->AddRectFilled({ pos.x + 2.0f * scale, pos.y + 3.0f * scale },
                                    { maxPos.x + 2.0f * scale, maxPos.y + 3.0f * scale },
                                    WithAlpha(IM_COL32(0, 0, 0, 90), alpha), 6.0f * scale);
            drawList->AddRectFilled(pos, maxPos,
                                    WithAlpha(IM_COL32(13, 18, 28, 236), alpha), 6.0f * scale);
            drawList->AddRectFilled(pos, { pos.x + 3.0f * scale, maxPos.y },
                                    WithAlpha(toast.color, alpha), 6.0f * scale);
            drawList->AddRect(pos, maxPos, WithAlpha(toast.color, alpha * 0.65f),
                              6.0f * scale, 0, 1.0f);
            drawList->AddText({ pos.x + pad, pos.y + pad * 0.45f },
                              WithAlpha(toast.color, alpha), toast.text.c_str());

            y += size.y + 7.0f * scale;
        }
    }

    void DrawDebugConsole(bool* open)
    {
        ImGui::SetNextWindowSize(UiSize(760.0f, 420.0f), ImGuiCond_FirstUseEver);
        ImGui::SetWindowPos("Assemblers Debug Console", s_consolePos, ImGuiCond_Always);
        if (!ImGui::Begin("Assemblers Debug Console", open))
        {
            s_consolePos = ImGui::GetWindowPos();
            return;
        }
        s_consolePos = ImGui::GetWindowPos();

        const std::string logPath = PathToString(DataDir() / "BedrockMenu.log");
        ImGui::TextUnformatted(logPath.c_str());
        ImGui::TextDisabled("F9: show/hide   |   latest 200 log lines");
        ImGui::Separator();

        const auto lines = LogLines(200);
        ImGui::BeginChild("##LogLines", { 0.0f, -ImGui::GetFrameHeightWithSpacing() * 2.0f },
                          true, ImGuiWindowFlags_HorizontalScrollbar);
        const bool atBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { 4.0f, 2.0f });
        for (const auto& line : lines)
            ImGui::TextUnformatted(line.c_str());
        ImGui::PopStyleVar();
        if (atBottom) ImGui::SetScrollHereY(1.0f);
        ImGui::EndChild();

        ImGui::End();
    }

    void DrawRadar(ImDrawList* drawList, const ImVec2& viewport)
    {
        const auto& s = Config::g_settings;
        const float ui = UiScale();
        const float radius = 86.0f * ui;
        const ImVec2 center(viewport.x - radius - 18.0f * ui,
                            viewport.y - radius - 18.0f * ui);

        drawList->AddCircleFilled(center, radius, IM_COL32(8, 12, 20, 200), 64);
        drawList->AddCircle(center, radius, IM_COL32(110, 180, 245, 170), 64, 1.0f * ui);
        drawList->AddCircle(center, radius * 0.5f, IM_COL32(110, 180, 245, 55), 64,
                            1.0f * ui);
        drawList->AddLine({ center.x - radius, center.y }, { center.x + radius, center.y },
                          IM_COL32(110, 180, 245, 60), 1.0f * ui);
        drawList->AddLine({ center.x, center.y - radius }, { center.x, center.y + radius },
                          IM_COL32(110, 180, 245, 60), 1.0f * ui);

        const Vec3 origin = g_game.LocalPosition();
        const float range = (std::max)(1.0f, s.espRadarRange);
        const float scale = radius / range;
        for (const auto& entity : g_game.Entities(range))
        {
            if (entity.isPlayer ? !s.espFilterPlayers : !s.espFilterMobs) continue;

            const float dx = (entity.position.x - origin.x) * scale;
            const float dz = (entity.position.z - origin.z) * scale;
            if (dx * dx + dz * dz > radius * radius) continue;

            const ImU32 color = ImGui::ColorConvertFloat4ToU32(
                entity.isPlayer ? s.espColorPlayer : s.espColorOther);
            drawList->AddCircleFilled({ center.x + dx, center.y + dz },
                                      (entity.isPlayer ? 4.0f : 3.0f) * ui, color, 12);
        }

        drawList->AddCircleFilled(center, 3.0f * ui, IM_COL32(255, 255, 255, 255), 12);
        drawList->AddText({ center.x - 18.0f * ui, center.y + radius + 4.0f * ui },
                          IM_COL32(186, 212, 245, 210), "RADAR");
    }

    void DrawEsp(ImDrawList* drawList, const ImVec2& viewport)
    {
        const auto& s = Config::g_settings;
        auto entities = g_game.Entities(s.espMaxDistance);

        entities.erase(
            std::remove_if(entities.begin(), entities.end(), [&](const EntityInfo& entity) {
                return entity.isPlayer ? !s.espFilterPlayers : !s.espFilterMobs;
            }),
            entities.end());

        // Draw farther entities first so the nearest ones stay on top.
        if (s.espSortByDistance)
        {
            std::sort(entities.begin(), entities.end(),
                      [](const EntityInfo& a, const EntityInfo& b) {
                          return a.distance > b.distance;
                      });
        }

        for (const auto& entity : entities)
        {
            ImVec2 feet;
            ImVec2 head;
            if (!g_game.WorldToScreen(entity.position, feet)) continue;

            Vec3 headPosition = entity.position;
            headPosition.y += 1.8f; // approx. player height in blocks
            if (!g_game.WorldToScreen(headPosition, head)) continue;

            if (feet.x < -100 || feet.x > viewport.x + 100 ||
                feet.y < -100 || feet.y > viewport.y + 100) continue;

            const ImU32 color = ImGui::ColorConvertFloat4ToU32(
                entity.isPlayer ? s.espColorPlayer : s.espColorOther);
            const float height = feet.y - head.y;
            if (height <= 2.0f || height > viewport.y * 2.0f) continue;
            const float width = (std::max)(6.0f, height * 0.32f);

            const ImVec2 boxMin(head.x - width * 0.5f, head.y);
            const ImVec2 boxMax(head.x + width * 0.5f, feet.y);

            if (s.espBoxes)
                drawList->AddRect(boxMin, boxMax, color, 0.0f, 0, 1.5f);

            if (s.espHealth && entity.hasHealth)
            {
                const float ratio = (std::max)(0.0f, (std::min)(1.0f, entity.health / 20.0f));
                const ImVec2 barMin(boxMin.x, boxMax.y + 3.0f);
                const ImVec2 barMax(boxMax.x, boxMax.y + 7.0f);
                const ImU32 healthColor = ratio > 0.5f
                    ? IM_COL32(90, 235, 120, 255)
                    : (ratio > 0.25f ? IM_COL32(250, 200, 80, 255)
                                     : IM_COL32(250, 90, 80, 255));
                drawList->AddRectFilled(barMin, barMax, IM_COL32(0, 0, 0, 190), 1.0f);
                drawList->AddRectFilled(barMin,
                                        { barMin.x + (barMax.x - barMin.x) * ratio, barMax.y },
                                        healthColor, 1.0f);
                drawList->AddRect(barMin, barMax, IM_COL32(255, 255, 255, 90), 1.0f, 0, 1.0f);
            }

            if (s.espSnaplines)
                drawList->AddLine({ viewport.x * 0.5f, viewport.y }, feet, color, 1.0f);

            const char* name = entity.name.empty()
                ? (entity.isPlayer ? "Player" : "Entity") : entity.name.c_str();
            char label[128] = {};

            if (s.espNames && s.espDistance)
                std::snprintf(label, sizeof(label), "%s  %.0fm", name, entity.distance);
            else if (s.espNames)
                std::snprintf(label, sizeof(label), "%s", name);
            else if (s.espDistance)
                std::snprintf(label, sizeof(label), "%.0fm", entity.distance);

            if (label[0])
            {
                const ImVec2 textSize = ImGui::CalcTextSize(label);
                const ImVec2 textPos(boxMin.x, boxMin.y - textSize.y - 2.0f);
                drawList->AddRectFilled(textPos, { textPos.x + textSize.x + 4.0f,
                                                   textPos.y + textSize.y + 2.0f },
                                        IM_COL32(0, 0, 0, 150));
                drawList->AddText({ textPos.x + 2.0f, textPos.y + 1.0f }, color, label);
            }
        }

        if (s.espRadar) DrawRadar(drawList, viewport);
    }

    void DrawMenuWindows()
    {
        auto& s = Config::g_settings;
        if (!s.menuOpen) return;

        // Each section is an independent ImGui window: draggable, resizable, and
        // individually closable. Insert restores all of them after a title-bar X.
        // The first-use layout is computed from the viewport so no window starts off-screen.
        // The reset flag is consumed at the start of the following frame so every window
        // can be repositioned with ImGuiCond_Always before it is cleared.
        static bool s_resetLayout = false;
        const bool applyResetLayout = s_resetLayout;
        s_resetLayout = false;

        const ImVec2 viewport = g_game.Viewport();
        const float scale = UiScale();
        const float gap = 14.0f * scale;
        // Keep the hotkey marker and the top of the HUD clear on first use.
        const float topOffset = 76.0f * scale;

        const int columns = viewport.x >= 1180.0f * scale ? 3
                          : (viewport.x >= 760.0f * scale ? 2 : 1);
        const int rows = (6 + columns - 1) / columns;
        const float cellW = (std::max)(280.0f * scale,
                                       (viewport.x - gap * (columns + 1)) / columns);
        const float cellH = (std::max)(190.0f * scale,
                                       (viewport.y - topOffset - gap * (rows + 1)) / rows);

        const ImGuiCond layoutCond = applyResetLayout ? ImGuiCond_Always
                                                     : ImGuiCond_FirstUseEver;
        const auto slot = [&](int index) {
            const int col = index % columns;
            const int row = index / columns;
            return ImVec2(gap + col * (cellW + gap), topOffset + row * (cellH + gap));
        };
        const auto prepare = [&](int index, ImGuiWindowFlags flags) {
            ImGui::SetNextWindowPos(slot(index), layoutCond);
            ImGui::SetNextWindowSize(ImVec2(cellW, cellH), layoutCond);
            ImGui::SetNextWindowSizeConstraints(UiSize(260.0f, 180.0f),
                                                ImVec2(100000.0f, 100000.0f));
            ImGui::SetNextWindowBgAlpha(0.97f);
            return flags;
        };

        if (s_espWindowOpen)
        {
            if (!ImGui::Begin("Assemblers - ESP", &s_espWindowOpen,
                              prepare(0, ImGuiWindowFlags_NoCollapse)))
            {
                ImGui::End();
            }
            else
            {
                SectionHeader("ENTITY VISUALS");
                ImGui::Checkbox("Enable ESP", &s.espEnabled);

                SectionHeader("REQUIREMENTS");
                const RequirementRow requirements[] = {
                    { "LocalPlayer", g_offsets.localPlayerPointer != 0, false },
                    { "Level", g_offsets.levelPointer != 0, false },
                    { "LevelEntityList", g_offsets.levelEntityList != 0, false },
                    { "EntityPosition", g_offsets.entityPosition != 0, false },
                    { "Camera", g_offsets.cameraPointer != 0, false },
                    { "ViewProj", g_offsets.viewProj != 0, false },
                    { "Health (bars)", g_offsets.entityHealth != 0, true },
                };
                DrawRequirementTable("##esp.requirements", requirements, Count(requirements));

                SectionHeader("OVERLAY");
                const CheckboxRow overlay[] = {
                    { "Boxes", &s.espBoxes },
                    { "Names", &s.espNames },
                    { "Distance", &s.espDistance },
                    { "Snaplines", &s.espSnaplines },
                    { "Health bars", &s.espHealth },
                    { "Show players", &s.espFilterPlayers },
                    { "Show entities", &s.espFilterMobs },
                    { "Sort by distance", &s.espSortByDistance },
                    { "Radar", &s.espRadar },
                };
                DrawCheckboxGrid("##esp.overlay", overlay, Count(overlay));

                ImGui::SliderFloat("Max distance", &s.espMaxDistance, 5.0f, 200.0f, "%.0f m");
                if (s.espRadar)
                    ImGui::SliderFloat("Radar range", &s.espRadarRange, 10.0f, 160.0f, "%.0f m");

                SectionHeader("COLORS");
                ImGui::ColorEdit4("Players", reinterpret_cast<float*>(&s.espColorPlayer));
                ImGui::ColorEdit4("Entities", reinterpret_cast<float*>(&s.espColorOther));

                ImGui::End();
            }
        }

        if (s_movementWindowOpen)
        {
            if (!ImGui::Begin("Assemblers - Movement", &s_movementWindowOpen,
                              prepare(1, ImGuiWindowFlags_NoCollapse)))
            {
                ImGui::End();
            }
            else
            {
                SectionHeader("STATUS");
                const RequirementRow requirements[] = {
                    { "LocalPlayer", g_offsets.localPlayerPointer != 0, false },
                    { "Position (fly)", g_offsets.entityPosition != 0, false },
                    { "InWater (Jesus)", g_offsets.entityInWater != 0, false },
                    { "Velocity (speed only)", g_offsets.entityVelocity != 0, true },
                    { "OnGround (no fall)", g_offsets.entityOnGround != 0, true },
                };
                DrawRequirementTable("##movement.requirements", requirements,
                                     Count(requirements));

                if (GameHook::IsInstalled())
                    ImGui::TextColored(ImVec4(0.38f, 0.92f, 0.60f, 1.0f),
                                       "Tick hook: active");
                else
                    NoticeText("Tick hook: off (frame fallback)");

                SectionHeader("FLIGHT");
                ImGui::Checkbox("Fly  (Space up / Ctrl down)", &s.fly);
                if (s.fly) StartFlySetupIfNeeded();
                ImGui::Checkbox("Jesus (walk on water)", &s.jesus);

                SectionHeader("TUNING");
                ImGui::SliderFloat("Fly speed", &s.flySpeed, -1.0f, 2.0f, "%.2f");
                ImGui::SliderFloat("Jesus height", &s.jesusHeight, 0.0f, 2.0f, "%.2f");
                ImGui::SliderFloat("Speed multiplier", &s.speedMultiplier, 0.1f, 5.0f, "%.2fx");
                ImGui::SliderFloat("Step height", &s.stepHeight, 0.0f, 2.0f, "%.2f");

                const CheckboxRow toggles[] = {
                    { "No fall damage", &s.noFallDamage },
                };
                DrawCheckboxGrid("##movement.toggles", toggles, Count(toggles));

                const bool flyReady = g_offsets.localPlayerPointer && g_offsets.entityPosition;
                const bool speedReady = g_offsets.localPlayerPointer && g_offsets.entityVelocity;
                const bool jesusReady = g_offsets.localPlayerPointer &&
                                        g_offsets.entityPosition && g_offsets.entityInWater;

                if (s.fly && !flyReady)
                    WarningText("Fly inactive: needs LocalPlayer + EntityPosition.");
                else if (s.fly)
                    ImGui::TextColored(ImVec4(0.38f, 0.92f, 0.60f, 1.0f),
                                       "Fly ready - position mode.");
                if (s.speedMultiplier != 1.0f && !speedReady)
                    WarningText("Speed multiplier needs LocalPlayer + EntityVelocity.");
                if (s.jesus && !jesusReady)
                    WarningText("Jesus inactive: needs LocalPlayer + EntityPosition + "
                                "EntityInWater.");
                if (s.jesus && s.fly)
                    NoticeText("Fly takes priority over Jesus; turn Fly off to walk on water.");

                ImGui::End();
            }
        }

        if (s_combatWindowOpen)
        {
            if (!ImGui::Begin("Assemblers - Combat", &s_combatWindowOpen,
                              prepare(2, ImGuiWindowFlags_NoCollapse)))
            {
                ImGui::End();
            }
            else
            {
                SectionHeader("KILL AURA");
                Hint("Single-player only. Uses a health write, so no attack function RVA is "
                     "needed and vanilla loot/death effects are not triggered.");
                ImGui::Checkbox("Enable Kill Aura", &s.killAura);
                ImGui::SliderFloat("Range", &s.killAuraRange, 1.0f, 12.0f, "%.1f m");
                ImGui::SliderFloat("Rate", &s.killAuraCps, 1.0f, 20.0f, "%.0f/s");

                const CheckboxRow targets[] = {
                    { "Target mobs", &s.killAuraMobs },
                    { "Target players", &s.killAuraPlayers },
                };
                DrawCheckboxGrid("##combat.targets", targets, Count(targets));

                SectionHeader("REQUIREMENTS");
                const RequirementRow requirements[] = {
                    { "LocalPlayer", g_offsets.localPlayerPointer != 0, false },
                    { "Level", g_offsets.levelPointer != 0, false },
                    { "LevelEntityList", g_offsets.levelEntityList != 0, false },
                    { "EntityPosition", g_offsets.entityPosition != 0, false },
                    { "EntityHealth", g_offsets.entityHealth != 0, false },
                    { "PlayerVTable (player filter)", g_offsets.playerVTable != 0, true },
                    { "EntityName", g_offsets.entityName != 0, true },
                };
                DrawRequirementTable("##combat.requirements", requirements,
                                     Count(requirements));

                const bool killAuraReady = g_offsets.localPlayerPointer &&
                                           g_offsets.levelPointer &&
                                           g_offsets.levelEntityList &&
                                           g_offsets.entityPosition && g_offsets.entityHealth;
                if (s.killAura && !killAuraReady)
                    WarningText("Kill Aura inactive: needs LocalPlayer + Level + "
                                "LevelEntityList + EntityPosition + EntityHealth.");
                if (s.killAura && s.killAuraPlayers && !g_offsets.playerVTable)
                    NoticeText("Player targeting needs PlayerVTable to separate players "
                               "from mobs.");
                if (!s.killAuraMobs && !s.killAuraPlayers)
                    NoticeText("Enable at least one target type.");

                SectionHeader("PLANNED");
                ImGui::TextDisabled("Auto Attack");
                ImGui::SameLine();
                ImGui::TextDisabled("|");
                ImGui::SameLine();
                ImGui::TextDisabled("Aimbot");
                ImGui::SameLine();
                ImGui::TextDisabled("|");
                ImGui::SameLine();
                ImGui::TextDisabled("Reach");

                ImGui::End();
            }
        }

        if (s_worldWindowOpen)
        {
            if (!ImGui::Begin("Assemblers - World", &s_worldWindowOpen,
                              prepare(3, ImGuiWindowFlags_NoCollapse)))
            {
                ImGui::End();
            }
            else
            {
                SectionHeader("LIGHTING");
                ImGui::Checkbox("Fullbright", &s.fullbright);
                ImGui::SliderFloat("Brightness", &s.brightness, 0.5f, 5.0f, "%.2f");

                SectionHeader("TIME");
                ImGui::Checkbox("Set time", &s.setTime);
                ImGui::SliderFloat("Time of day", &s.timeOfDay, 0.0f, 1.0f, "%.2f");
                ImGui::TextDisabled("0.0 sunrise  |  0.5 noon  |  1.0 sunset");

                SectionHeader("INTERFACE");
                ImGui::Checkbox("Show coordinates", &s.showCoords);

                SectionHeader("REQUIREMENTS");
                const RequirementRow requirements[] = {
                    { "Gamma address", g_offsets.gammaAddress != 0, false },
                    { "Level", g_offsets.levelPointer != 0, false },
                    { "LevelTime", g_offsets.levelTime != 0, false },
                };
                DrawRequirementTable("##world.requirements", requirements,
                                     Count(requirements));

                ImGui::End();
            }
        }

        if (s_offsetsWindowOpen)
        {
            if (!ImGui::Begin("Assemblers - Offsets", &s_offsetsWindowOpen,
                              prepare(4, ImGuiWindowFlags_NoCollapse)))
            {
                ImGui::End();
            }
            else
            {
                if (!s_offsetEditorLoaded)
                {
                    ReloadEditorOffsets();
                    s_offsetEditorLoaded = true;
                }

                SectionHeader("PROFILE");
                const std::string profileKey = OffsetProfiles::CurrentKey();
                ImGui::Text("Game build: %s",
                            profileKey.empty() ? "unavailable" : profileKey.c_str());
                Hint("All addresses are RVAs relative to Minecraft.Windows.exe. Save & apply "
                     "writes BedrockMenu.ini and the profile for this game build, then reloads "
                     "live. The matching profile wins over the generic INI.");

                if (ImGui::Button("Reload offsets")) ReloadEditorOffsets();
                ImGui::SameLine();
                if (ImGui::Button("Save & apply")) ApplyEditorOffsets();

                SectionHeader("ADDRESSES");
                const auto Hex = [](const char* label, uint64_t& value) {
                    ImGui::InputScalar(label, ImGuiDataType_U64, &value, nullptr, nullptr,
                                       "0x%llX", ImGuiInputTextFlags_CharsHexadecimal);
                };

                ImGui::Columns(2, "##OffsetFields", false);
                ImGui::TextDisabled("Root RVAs");
                Hex("Tick", s_offsetEditor.tick);
                Hex("LocalPlayer", s_offsetEditor.localPlayer);
                Hex("Gamma", s_offsetEditor.gamma);
                Hex("Level", s_offsetEditor.level);
                Hex("Camera", s_offsetEditor.camera);

                ImGui::NextColumn();
                ImGui::TextDisabled("Entity / level offsets");
                Hex("LevelEntityList", s_offsetEditor.levelEntityList);
                Hex("LevelTime", s_offsetEditor.levelTime);
                Hex("EntityPosition", s_offsetEditor.entityPosition);
                Hex("EntityVelocity", s_offsetEditor.entityVelocity);
                Hex("EntityOnGround", s_offsetEditor.entityOnGround);
                Hex("EntityInWater", s_offsetEditor.entityInWater);
                Hex("EntityHealth", s_offsetEditor.entityHealth);
                Hex("EntityName", s_offsetEditor.entityName);
                Hex("PlayerVTable", s_offsetEditor.playerVTable);
                Hex("ViewProj", s_offsetEditor.viewProj);
                ImGui::InputInt("EntityListStride", &s_offsetEditor.entityListStride);
                ImGui::Checkbox("MatrixTransposed", &s_offsetEditor.matrixTransposed);
                ImGui::Columns(1);

                SectionHeader("SIGNATURE RESOLVER");
                Hint("Patterns fill only missing root RVAs. Manual and profile values always "
                     "win. A pattern normally points at a RIP-relative instruction; use "
                     "rip: to force that, or direct: when the match address itself is the "
                     "RVA. Save & apply persists resolved values and signatures, and learns "
                     "missing signatures for every known root RVA.");
                ImGui::InputText("Tick pattern", s_offsetEditor.tickPattern,
                                 static_cast<int>(sizeof(s_offsetEditor.tickPattern)));
                ImGui::InputText("LocalPlayer pattern", s_offsetEditor.localPlayerPattern,
                                 static_cast<int>(sizeof(s_offsetEditor.localPlayerPattern)));
                ImGui::InputText("Gamma pattern", s_offsetEditor.gammaPattern,
                                 static_cast<int>(sizeof(s_offsetEditor.gammaPattern)));
                ImGui::InputText("Level pattern", s_offsetEditor.levelPattern,
                                 static_cast<int>(sizeof(s_offsetEditor.levelPattern)));
                ImGui::InputText("Camera pattern", s_offsetEditor.cameraPattern,
                                 static_cast<int>(sizeof(s_offsetEditor.cameraPattern)));

                if (ImGui::Button("Resolve signatures"))
                {
                    s_signatureReport = SignatureResolver::Resolve(s_offsetEditor, true);
                    if (s_signatureReport.applied)
                    {
                        s_setupStatus = "Signatures filled missing RVAs. Press Save & apply.";
                        NotifyColored(IM_COL32(110, 255, 140, 255),
                                      "Resolved %d missing RVA(s)", s_signatureReport.applied);
                    }
                    else
                    {
                        s_setupStatus = "No missing RVA was filled. Check the pattern status.";
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("Learn from current RVAs"))
                {
                    const int learned = SignatureResolver::LearnPatterns(s_offsetEditor);
                    s_signatureReport = SignatureResolver::Resolve(s_offsetEditor, true);
                    s_setupStatus = learned
                        ? "Learned signatures for known RVAs. Press Save & apply."
                        : "No unique code reference was found for the known RVAs.";
                    if (learned)
                        NotifyColored(IM_COL32(110, 255, 140, 255),
                                      "Learned %d signature(s)", learned);
                    else
                        NotifyColored(IM_COL32(255, 190, 100, 255),
                                      "No unique signature could be learned");
                }

                if (!s_signatureReport.entries.empty())
                {
                    const ImGuiTableFlags flags = ImGuiTableFlags_SizingStretchProp |
                                                  ImGuiTableFlags_RowBg |
                                                  ImGuiTableFlags_NoSavedSettings;
                    if (ImGui::BeginTable("##signature.status", 4, flags))
                    {
                        ImGui::TableSetupColumn("##target", ImGuiTableColumnFlags_WidthStretch,
                                                0.34f);
                        ImGui::TableSetupColumn("##state", ImGuiTableColumnFlags_WidthStretch,
                                                0.28f);
                        ImGui::TableSetupColumn("##rva", ImGuiTableColumnFlags_WidthStretch,
                                                0.22f);
                        ImGui::TableSetupColumn("##match", ImGuiTableColumnFlags_WidthStretch,
                                                0.16f);
                        ImGui::TableHeadersRow();
                        for (const auto& entry : s_signatureReport.entries)
                        {
                            ImGui::TableNextRow();
                            ImGui::TableNextColumn();
                            ImGui::TextUnformatted(entry.name);
                            ImGui::TableNextColumn();

                            const bool good = entry.state == SignatureResolver::State::Applied ||
                                              entry.state == SignatureResolver::State::Matches;
                            const bool bad = entry.state == SignatureResolver::State::Invalid ||
                                             entry.state == SignatureResolver::State::NotFound ||
                                             entry.state == SignatureResolver::State::Ambiguous ||
                                             entry.state == SignatureResolver::State::Rejected;
                            const ImVec4 color = good ? ImVec4(0.38f, 0.92f, 0.60f, 1.0f)
                                              : bad ? ImVec4(1.0f, 0.46f, 0.42f, 1.0f)
                                                    : ImVec4(0.64f, 0.69f, 0.78f, 1.0f);
                            ImGui::TextColored(color, "%s",
                                               SignatureResolver::StateLabel(entry.state));
                            if (ImGui::IsItemHovered() && !entry.detail.empty())
                                ImGui::SetTooltip("%s", entry.detail.c_str());

                            ImGui::TableNextColumn();
                            if (entry.resolvedRva)
                                ImGui::Text("0x%llX",
                                            static_cast<unsigned long long>(entry.resolvedRva));
                            else
                                ImGui::TextDisabled("-");

                            ImGui::TableNextColumn();
                            if (entry.match)
                                ImGui::Text("0x%llX",
                                            static_cast<unsigned long long>(entry.match));
                            else
                                ImGui::TextDisabled("-");
                        }
                        ImGui::EndTable();
                    }
                }

                SectionHeader("AUTO-DETECT");
                Hint("Scans game memory for a player-like position. Filter by your current "
                     "in-game coordinates to avoid false positives, then pick the best match.");
                ImGui::Checkbox("Filter by coordinates", &s_filterByCoordinates);
                ImGui::Columns(3, "##DetectCoords", false);
                ImGui::InputFloat("Detect X", &s_detectX, 0.0f, 0.0f, "%.1f");
                ImGui::NextColumn();
                ImGui::InputFloat("Detect Y", &s_detectY, 0.0f, 0.0f, "%.1f");
                ImGui::NextColumn();
                ImGui::InputFloat("Detect Z", &s_detectZ, 0.0f, 0.0f, "%.1f");
                ImGui::Columns(1);

                if (ImGui::Button("One-click full setup"))
                {
                    AutoDetect::PlayerCandidate candidate{};
                    bool havePlayer = false;

                    if (s_selectedPlayer && s_offsetEditor.localPlayer)
                    {
                        candidate = { s_offsetEditor.localPlayer, s_selectedPlayer,
                                      s_selectedPosition };
                        havePlayer = true;
                    }
                    else
                    {
                        auto candidates = AutoDetect::FindPlayerCandidates();
                        FilterPlayerCandidates(candidates, s_filterByCoordinates,
                                               s_detectX, s_detectY, s_detectZ);
                        if (!candidates.empty())
                        {
                            candidate = candidates.front();
                            s_selectedPlayer = candidate.player;
                            s_selectedPosition = candidate.position;
                            s_offsetEditor.localPlayer = candidate.rva;
                            havePlayer = true;
                        }
                    }

                    if (!havePlayer)
                    {
                        s_setupStatus = "No player candidate found. Enable coordinates and rescan.";
                        Log("AutoDetect full setup: no player candidate");
                        NotifyColored(IM_COL32(255, 120, 110, 255),
                                      "Setup failed: no player candidate");
                    }
                    else
                    {
                        const ImVec2 viewport = g_game.Viewport();
                        uint64_t detectedPosition = 0;
                        if (AutoDetect::DetectEntityPosition(candidate.player,
                                                             candidate.position,
                                                             detectedPosition))
                        {
                            s_offsetEditor.entityPosition = detectedPosition;
                        }

                        uint64_t detectedHealth = 0;
                        if (AutoDetect::DetectEntityHealth(candidate.player, detectedHealth))
                            s_offsetEditor.entityHealth = detectedHealth;

                        AutoDetect::EspDetection detected{};
                        const bool espOk = AutoDetect::DetectEsp(candidate,
                                                                viewport.x, viewport.y,
                                                                detected);
                        if (espOk)
                        {
                            if (detected.entityPosition)
                                s_offsetEditor.entityPosition = detected.entityPosition;
                            s_offsetEditor.level = detected.level;
                            s_offsetEditor.levelEntityList = detected.levelEntityList;
                            s_offsetEditor.entityListStride = detected.entityListStride;
                            s_offsetEditor.camera = detected.camera;
                            s_offsetEditor.viewProj = detected.viewProj;
                            s_offsetEditor.matrixTransposed = detected.matrixTransposed;
                        }
                        ApplyEditorOffsets();

                        if (s_offsetEditor.entityPosition)
                        {
                            s_flyPositionPrompted = false;
                            s_setupStatus = espOk
                                ? "Done: fly (position mode) + ESP offsets applied."
                                : "Done: fly ready. ESP incomplete (see F9).";
                            NotifyColored(espOk ? IM_COL32(110, 255, 140, 255)
                                                : IM_COL32(255, 190, 100, 255),
                                          espOk ? "Full setup complete"
                                                : "Fly ready; ESP incomplete");
                        }
                        else
                        {
                            s_setupStatus = "LocalPlayer applied, but EntityPosition was not "
                                            "found. Enable coordinates and detect position.";
                            NotifyColored(IM_COL32(255, 200, 110, 255),
                                          "Fly needs EntityPosition - enable coordinates");
                        }
                    }
                }
                ImGui::Spacing();
                ImGui::TextColored(AccentColor(), "Setup status");
                ImGui::TextWrapped("%s", s_setupStatus.c_str());

                SectionHeader("PLAYER SCAN");
                if (ImGui::Button("Scan for LocalPlayer"))
                {
                    s_playerCandidates = AutoDetect::FindPlayerCandidates();
                    FilterPlayerCandidates(s_playerCandidates, s_filterByCoordinates,
                                           s_detectX, s_detectY, s_detectZ);
                    Log("AutoDetect: %zu LocalPlayer candidates found",
                        s_playerCandidates.size());
                }

                const size_t shown = (std::min)(s_playerCandidates.size(), size_t(12));
                for (size_t i = 0; i < shown; ++i)
                {
                    const auto& c = s_playerCandidates[i];
                    ImGui::PushID(static_cast<int>(i));
                    ImGui::BulletText("0x%llX  pos %.1f, %.1f, %.1f",
                                      static_cast<unsigned long long>(c.rva),
                                      c.position.x, c.position.y, c.position.z);
                    ImGui::SameLine();
                    if (ImGui::Button("Use"))
                    {
                        s_offsetEditor.localPlayer = c.rva;
                        s_selectedPlayer = c.player;
                        s_selectedPosition = c.position;
                        ApplyEditorOffsets();
                    }
                    ImGui::PopID();
                }
                if (s_playerCandidates.empty())
                    ImGui::TextDisabled("No candidates yet. Enable coordinates in Minecraft "
                                        "and rescan.");

                SectionHeader("DETECTION SESSIONS");
                uintptr_t scanPlayer = s_selectedPlayer;
                if (!scanPlayer && s_offsetEditor.localPlayer && g_gameBase)
                {
                    const uintptr_t slot = g_gameBase + s_offsetEditor.localPlayer;
                    if (CanRead(reinterpret_cast<const void*>(slot), sizeof(uintptr_t)))
                        std::memcpy(&scanPlayer,
                                    reinterpret_cast<const void*>(slot),
                                    sizeof(scanPlayer));
                }

                ImGui::Text("Scan player: %s", scanPlayer ? "selected" : "none");
                Hint("Fly uses position only. Velocity is used only by the speed multiplier.");

                if (ImGui::Button("Detect position (Fly)") && scanPlayer)
                {
                    uint64_t positionOffset = 0;
                    if (AutoDetect::DetectEntityPositionFromPlayer(scanPlayer,
                                                                  positionOffset))
                    {
                        s_offsetEditor.entityPosition = positionOffset;
                        ApplyEditorOffsets();
                        NotifyColored(IM_COL32(110, 255, 140, 255),
                                      "Fly position offset set");
                    }
                    else
                    {
                        NotifyColored(IM_COL32(255, 120, 110, 255),
                                      "Position detect failed - see F9");
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("Detect position (move)") && scanPlayer)
                {
                    s_flyPositionPrompted = false;
                    AutoDetect::StartPositionScan(s_positionSession, scanPlayer,
                                                  g_offsets.entityVelocity);
                }
                ImGui::SameLine();
                if (ImGui::Button("Detect health") && scanPlayer)
                {
                    uint64_t healthOffset = 0;
                    if (AutoDetect::DetectEntityHealth(scanPlayer, healthOffset))
                    {
                        s_offsetEditor.entityHealth = healthOffset;
                        ApplyEditorOffsets();
                        NotifyColored(IM_COL32(110, 255, 140, 255),
                                      "Health offset detected");
                    }
                    else
                    {
                        NotifyColored(IM_COL32(255, 120, 110, 255),
                                      "Health detect failed - see F9");
                    }
                }

                ImGui::Spacing();
                ImGui::Text("Position scan: %s",
                            AutoDetect::PositionScanStatus(s_positionSession));
                ImGui::Text("Velocity scan: %s",
                            AutoDetect::VelocityScanStatus(s_velocitySession));

                if (ImGui::Button("Detect velocity (hold Space)") && scanPlayer)
                {
                    s_velocityAutoPrompted = false;
                    AutoDetect::StartVelocityScan(s_velocitySession, scanPlayer,
                                                  s_selectedPosition);
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel velocity"))
                    AutoDetect::CancelVelocityScan(s_velocitySession);
                ImGui::SameLine();
                if (ImGui::Button("Cancel move"))
                {
                    AutoDetect::CancelPositionScan(s_positionSession);
                    s_flyPositionPrompted = false;
                }

                SectionHeader("ESP SCAN");
                ImGui::Button("Detect all ESP offsets");
                if (ImGui::IsItemClicked() && s_selectedPlayer)
                {
                    const ImVec2 viewport = g_game.Viewport();
                    AutoDetect::PlayerCandidate candidate{
                        s_offsetEditor.localPlayer, s_selectedPlayer, s_selectedPosition };
                    uint64_t detectedHealth = 0;
                    if (AutoDetect::DetectEntityHealth(s_selectedPlayer, detectedHealth))
                        s_offsetEditor.entityHealth = detectedHealth;

                    AutoDetect::EspDetection detected{};
                    if (AutoDetect::DetectEsp(candidate, viewport.x, viewport.y, detected))
                    {
                        s_offsetEditor.localPlayer = detected.localPlayer;
                        s_offsetEditor.entityPosition = detected.entityPosition;
                        s_offsetEditor.level = detected.level;
                        s_offsetEditor.levelEntityList = detected.levelEntityList;
                        s_offsetEditor.entityListStride = detected.entityListStride;
                        s_offsetEditor.camera = detected.camera;
                        s_offsetEditor.viewProj = detected.viewProj;
                        s_offsetEditor.matrixTransposed = detected.matrixTransposed;
                        ApplyEditorOffsets();
                        Log("AutoDetect: all ESP offsets applied");
                    }
                    else
                    {
                        Log("AutoDetect: ESP detection incomplete; check the log for details");
                    }
                }
                if (!s_selectedPlayer)
                    ImGui::TextDisabled("Pick a LocalPlayer candidate first.");

                ImGui::End();
            }
        }

        if (s_settingsWindowOpen)
        {
            if (!ImGui::Begin("Assemblers - Settings", &s_settingsWindowOpen,
                              prepare(5, ImGuiWindowFlags_NoCollapse)))
            {
                ImGui::End();
            }
            else
            {
                SectionHeader("KEYBINDS");
                struct Keybind { const char* key; const char* action; };
                const Keybind binds[] = {
                    { "Insert", "Open / restore all windows" },
                    { "F1", "Fly" },
                    { "F2", "Speed multiplier" },
                    { "F3", "ESP" },
                    { "F4", "Fullbright" },
                    { "F5", "Coordinates" },
                    { "F6", "Jesus" },
                    { "F7", "Kill Aura" },
                    { "F9", "Debug console" },
                    { "End", "Unload" },
                    { "Space / Ctrl", "Fly up / down" },
                };
                if (ImGui::BeginTable("##settings.binds", 2, ImGuiTableFlags_SizingStretchProp |
                                                           ImGuiTableFlags_NoSavedSettings))
                {
                    ImGui::TableSetupColumn("##key", ImGuiTableColumnFlags_WidthStretch, 0.38f);
                    ImGui::TableSetupColumn("##action", ImGuiTableColumnFlags_WidthStretch,
                                            0.62f);
                    for (const auto& bind : binds)
                    {
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::TextColored(AccentColor(), "%s", bind.key);
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(bind.action);
                    }
                    ImGui::EndTable();
                }
                ImGui::TextDisabled("Drag a title bar to move a window; drag the corner to resize.");

                SectionHeader("HUD");
                const CheckboxRow hud[] = {
                    { "Enable HUD", &s.hudEnabled },
                    { "Show FPS", &s.hudShowFps },
                    { "Show coordinates", &s.hudShowCoords },
                    { "Show speed", &s.hudShowSpeed },
                    { "Show status", &s.hudShowStatus },
                    { "Notifications", &s.notificationsEnabled },
                };
                DrawCheckboxGrid("##settings.hud", hud, Count(hud));
                ImGui::InputFloat("HUD X", &s.hudX, 1.0f, 10.0f, "%.0f");
                ImGui::InputFloat("HUD Y", &s.hudY, 1.0f, 10.0f, "%.0f");

                SectionHeader("INTERFACE");
                ImGui::SliderFloat("UI scale", &s.uiScale, 0.75f, 2.0f, "%.2fx");
                ImGui::Checkbox("Scale with Windows DPI", &s.uiDpiScale);
                ImGui::TextDisabled("Applies immediately. DPI is read from the game window.");
                if (ImGui::Button("Reset window layout"))
                {
                    // Reopen every section so the grid applies to all six windows.
                    s_espWindowOpen = true;
                    s_movementWindowOpen = true;
                    s_combatWindowOpen = true;
                    s_worldWindowOpen = true;
                    s_offsetsWindowOpen = true;
                    s_settingsWindowOpen = true;
                    s_resetLayout = true;
                }

                SectionHeader("CONFIGURATION");
                if (ImGui::Button("Save config")) Config::Save();
                ImGui::SameLine();
                if (ImGui::Button("Load config")) Config::Load();
                ImGui::SameLine();
                if (ImGui::Button("Reload offsets"))
                {
                    ReloadEditorOffsets();
                    g_offsets.Load();
                    GameHook::Refresh();
                }

                ImGui::Spacing();
                if (ImGui::Button("Unload"))
                {
                    Config::Save();
                    g_shouldUnload = true;
                }
                Hint("Single-player use only. All game addresses live in BedrockMenu.ini.");

                ImGui::End();
            }
        }
    }
}

bool Menu::AnyWindowOpen()
{
    return s_debugConsoleOpen ||
           (Config::g_settings.menuOpen &&
            (s_espWindowOpen || s_movementWindowOpen || s_combatWindowOpen || s_worldWindowOpen ||
             s_offsetsWindowOpen || s_settingsWindowOpen));
}

void Menu::PollHotkeys()
{
    // Polling works even when the game's UWP/CoreWindow input never reaches ImGui.
    static bool insertHeld = false;
    static bool endHeld = false;
    static bool f9Held = false;
    static bool f1Held = false;
    static bool f2Held = false;
    static bool f3Held = false;
    static bool f4Held = false;
    static bool f5Held = false;
    static bool f6Held = false;
    static bool f7Held = false;
    static float savedSpeedMultiplier = 1.0f;

    const bool insertDown = (GetAsyncKeyState(VK_INSERT) & 0x8000) != 0;
    if (insertDown && !insertHeld)
    {
        Config::g_settings.menuOpen = !Config::g_settings.menuOpen;
        if (Config::g_settings.menuOpen)
        {
            // Insert is the only reopen path now that the navigation buttons are gone, so it
            // restores every window after the user closes any of them with the title-bar X.
            s_espWindowOpen = true;
            s_movementWindowOpen = true;
            s_combatWindowOpen = true;
            s_worldWindowOpen = true;
            s_offsetsWindowOpen = true;
            s_settingsWindowOpen = true;
        }
        else
        {
            s_espWindowOpen = false;
            s_movementWindowOpen = false;
            s_combatWindowOpen = false;
            s_worldWindowOpen = false;
            s_offsetsWindowOpen = false;
            s_settingsWindowOpen = false;
        }
        Log("Hotkey: Insert -> menu %s", Config::g_settings.menuOpen ? "open" : "closed");
    }
    insertHeld = insertDown;

    const bool f9Down = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
    if (f9Down && !f9Held)
    {
        s_debugConsoleOpen = !s_debugConsoleOpen;
        Log("Hotkey: F9 -> debug console %s", s_debugConsoleOpen ? "open" : "closed");
    }
    f9Held = f9Down;

    const bool endDown = (GetAsyncKeyState(VK_END) & 0x8000) != 0;
    if (endDown && !endHeld)
    {
        Log("Hotkey: End -> unload requested");
        g_shouldUnload = true;
    }
    endHeld = endDown;

    auto& settings = Config::g_settings;
    if (settings.speedMultiplier > 1.01f)
        savedSpeedMultiplier = settings.speedMultiplier;

    const bool f1Down = (GetAsyncKeyState(VK_F1) & 0x8000) != 0;
    if (f1Down && !f1Held)
    {
        settings.fly = !settings.fly;
        Log("Hotkey: F1 -> fly %s", settings.fly ? "ON" : "OFF");
        Notify("Fly %s", settings.fly ? "ON" : "OFF");
        if (settings.fly)
            StartFlySetupIfNeeded();
        else
        {
            s_flyPositionPrompted = false;  // allow a fresh position detect next time
            s_velocityAutoPrompted = false;
            AutoDetect::CancelPositionScan(s_positionSession);
        }
        Config::Save();
    }
    f1Held = f1Down;

    const bool f2Down = (GetAsyncKeyState(VK_F2) & 0x8000) != 0;
    if (f2Down && !f2Held)
    {
        if (settings.speedMultiplier > 1.01f)
        {
            settings.speedMultiplier = 1.0f;
            Log("Hotkey: F2 -> speed OFF");
            Notify("Speed OFF");
        }
        else
        {
            if (savedSpeedMultiplier <= 1.01f) savedSpeedMultiplier = 2.0f;
            settings.speedMultiplier = savedSpeedMultiplier;
            Log("Hotkey: F2 -> speed ON (%.2fx)", settings.speedMultiplier);
            Notify("Speed ON  %.2fx", settings.speedMultiplier);
        }
        Config::Save();
    }
    f2Held = f2Down;

    const bool f3Down = (GetAsyncKeyState(VK_F3) & 0x8000) != 0;
    if (f3Down && !f3Held)
    {
        settings.espEnabled = !settings.espEnabled;
        Log("Hotkey: F3 -> ESP %s", settings.espEnabled ? "ON" : "OFF");
        Notify("ESP %s", settings.espEnabled ? "ON" : "OFF");
        Config::Save();
    }
    f3Held = f3Down;

    const bool f4Down = (GetAsyncKeyState(VK_F4) & 0x8000) != 0;
    if (f4Down && !f4Held)
    {
        settings.fullbright = !settings.fullbright;
        Log("Hotkey: F4 -> fullbright %s", settings.fullbright ? "ON" : "OFF");
        Notify("Fullbright %s", settings.fullbright ? "ON" : "OFF");
        Config::Save();
    }
    f4Held = f4Down;

    const bool f5Down = (GetAsyncKeyState(VK_F5) & 0x8000) != 0;
    if (f5Down && !f5Held)
    {
        settings.showCoords = !settings.showCoords;
        Log("Hotkey: F5 -> coordinates %s", settings.showCoords ? "ON" : "OFF");
        Notify("Coordinates %s", settings.showCoords ? "ON" : "OFF");
        Config::Save();
    }
    f5Held = f5Down;

    const bool f6Down = (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
    if (f6Down && !f6Held)
    {
        settings.jesus = !settings.jesus;
        Log("Hotkey: F6 -> Jesus %s", settings.jesus ? "ON" : "OFF");
        Notify("Jesus %s", settings.jesus ? "ON" : "OFF");
        Config::Save();
    }
    f6Held = f6Down;

    const bool f7Down = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
    if (f7Down && !f7Held)
    {
        settings.killAura = !settings.killAura;
        Log("Hotkey: F7 -> Kill Aura %s", settings.killAura ? "ON" : "OFF");
        Notify("Kill Aura %s", settings.killAura ? "ON" : "OFF");
        Config::Save();
    }
    f7Held = f7Down;
}

void Menu::Draw()
{
    Features::ApplyWorld();

    // Velocity detection must keep running while the user holds Space, even if the Offsets
    // window is not open. Previously it only updated inside that window and silently failed.
    if (s_velocitySession.active)
    {
        uint64_t detectedVelocity = 0;
        const bool jumpHeld = (GetAsyncKeyState(VK_SPACE) & 0x8000) != 0;
        if (AutoDetect::UpdateVelocityScan(s_velocitySession, jumpHeld, detectedVelocity))
        {
            s_offsetEditor.entityVelocity = detectedVelocity;
            s_velocityAutoPrompted = false;
            ApplyEditorOffsets();
            s_setupStatus = "Velocity offset detected (speed multiplier only).";
            NotifyColored(IM_COL32(110, 255, 140, 255), "Velocity offset detected");
        }
    }

    // Movement-based position detection must run every frame even when Offsets is closed.
    if (s_positionSession.active)
    {
        uint64_t detectedPosition = 0;
        if (AutoDetect::UpdatePositionScan(s_positionSession, MovementKeysHeld(),
                                           detectedPosition))
        {
            s_offsetEditor.entityPosition = detectedPosition;
            s_flyPositionPrompted = false;
            ApplyEditorOffsets();
            s_setupStatus = "Fly ready (position mode). Hold Space to climb, Ctrl to descend.";
            NotifyColored(IM_COL32(110, 255, 140, 255), "Fly ready (position mode)");
        }
    }

    // Retry quietly until the player/world is ready. A fresh launch can otherwise produce an
    // empty scan and waste the one-time prompt.
    static ULONGLONG lastBootstrapAttempt = 0;
    static unsigned bootstrapMisses = 0;
    static uintptr_t bootstrapPlayer = 0;
    const bool bootstrapEsp = Config::g_settings.espEnabled &&
        (!s_offsetEditor.entityPosition || !s_offsetEditor.level ||
         !s_offsetEditor.levelEntityList || !s_offsetEditor.camera ||
         !s_offsetEditor.viewProj);
    const bool bootstrapFly = Config::g_settings.fly && !s_offsetEditor.entityPosition;
    if ((bootstrapEsp || bootstrapFly) && !s_positionSession.active)
    {
        const uintptr_t player = Bedrock::Player::Local().Address();
        if (player && CanRead(reinterpret_cast<const void*>(player), sizeof(Vec3)))
        {
            if (player != bootstrapPlayer)
            {
                bootstrapPlayer = player;
                bootstrapMisses = 0;
                lastBootstrapAttempt = 0;
            }

            const ULONGLONG now = GetTickCount64();
            const ULONGLONG delay = 3000ull + 3000ull * (std::min)(bootstrapMisses, 9u);
            if (!lastBootstrapAttempt || now - lastBootstrapAttempt >= delay)
            {
                lastBootstrapAttempt = now;
                if (BootstrapOffsets(bootstrapEsp, true))
                    bootstrapMisses = 0;
                else
                    ++bootstrapMisses;
            }
        }
    }

    static ULONGLONG lastFlySetupRetry = 0;
    if (Config::g_settings.fly && !g_offsets.entityPosition && !s_flyPositionPrompted &&
        !s_positionSession.active)
    {
        const ULONGLONG now = GetTickCount64();
        if (!lastFlySetupRetry || now - lastFlySetupRetry >= 2000)
        {
            lastFlySetupRetry = now;
            StartFlySetupIfNeeded(true);
        }
    }

    static bool lastFlyState = false;
    if (lastFlyState && !Config::g_settings.fly)
    {
        s_flyPositionPrompted = false;
        s_velocityAutoPrompted = false;
        AutoDetect::CancelVelocityScan(s_velocitySession);
        AutoDetect::CancelPositionScan(s_positionSession);
    }
    lastFlyState = Config::g_settings.fly;

    // If no Tick RVA is configured, apply movement from the render loop instead.
    // GameHook owns this when installed, so never apply both in the same frame.
    if (!GameHook::IsInstalled())
    {
        Features::ApplyTick();
        Features::ApplyTickPost();
    }

    static bool loggedFirstFrame = false;
    if (!loggedFirstFrame)
    {
        loggedFirstFrame = true;
        Log("Overlay rendering started (viewport %.0fx%.0f)",
            g_game.Viewport().x, g_game.Viewport().y);
    }

    // Keyboard window movement works even when mouse input is disabled.
    HandleWindowMovement();

    // Draw to the foreground draw list instead of a fullscreen transparent window.
    // This avoids UWP/CoreWindow window-visibility issues and always lands on top.
    const ImVec2 viewport = g_game.Viewport();
    ImDrawList* drawList = ImGui::GetForegroundDrawList();

    // Gate on our own flag: ImGui::Begin() does not hide a window just because
    // *p_open is false, so F9 / the X button need this check to actually close it.
    if (s_debugConsoleOpen) DrawDebugConsole(&s_debugConsoleOpen);

    if (Config::g_settings.espEnabled) DrawEsp(drawList, viewport);

    if (Config::g_settings.hudEnabled) DrawHud(drawList, viewport);
    DrawNotifications(drawList, viewport);

    if (Config::g_settings.showCoords)
    {
        const Vec3 pos = g_game.LocalPosition();
        char text[96] = {};
        std::snprintf(text, sizeof(text), "X: %.2f  Y: %.2f  Z: %.2f", pos.x, pos.y, pos.z);
        drawList->AddText({ 12.0f, 12.0f }, IM_COL32(255, 255, 255, 255), text);
    }

    if (Config::g_settings.menuOpen)
    {
        // Compact always-visible marker: confirms the overlay and hotkey state even when a
        // window is closed or dragged off-screen.
        const float scale = UiScale();
        const char* brand = "ASSEMBLERS";
        const char* hints = "   |   INSERT MENU   |   F9 LOG";
        const ImVec2 brandSize = ImGui::CalcTextSize(brand);
        const ImVec2 hintSize = ImGui::CalcTextSize(hints);
        const float padX = 12.0f * scale;
        const ImVec2 markerPos(12.0f * scale, 34.0f * scale);
        const ImVec2 markerSize(brandSize.x + hintSize.x + padX * 2.0f,
                                (std::max)(brandSize.y, hintSize.y) + 8.0f * scale);
        const ImVec2 markerMax(markerPos.x + markerSize.x, markerPos.y + markerSize.y);

        drawList->AddRectFilled(markerPos, markerMax, IM_COL32(8, 12, 20, 210), 6.0f * scale);
        drawList->AddRectFilled(markerPos, { markerPos.x + 3.0f * scale, markerMax.y },
                                IM_COL32(82, 201, 255, 235), 6.0f * scale);
        drawList->AddRect(markerPos, markerMax, IM_COL32(92, 160, 220, 130),
                          6.0f * scale, 0, 1.0f);
        drawList->AddText({ markerPos.x + padX, markerPos.y + 4.0f * scale },
                          IM_COL32(120, 210, 255, 255), brand);
        drawList->AddText({ markerPos.x + padX + brandSize.x,
                            markerPos.y + 4.0f * scale },
                          IM_COL32(150, 162, 178, 255), hints);

        DrawMenuWindows();
    }
}
