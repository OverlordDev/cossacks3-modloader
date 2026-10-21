#include "pch.h"
#include "GizmoTab.h"
#include "Gizmo.h"
#include "Lights.h"

#include "imgui.h"

namespace
{
    // Флажок с цветом справа и подсказкой.
    bool Layer(const char* label, bool* value, Gizmo::Color* color, const char* hint)
    {
        bool changed = ImGui::Checkbox(label, value);
        if (hint && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", hint);
        if (color)
        {
            ImGui::SameLine(210.0f);
            float rgba[4] = { color->r, color->g, color->b, color->a };
            std::string id = std::string("##color_") + label;
            if (ImGui::ColorEdit4(id.c_str(), rgba, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_AlphaBar))
            {
                color->r = rgba[0];
                color->g = rgba[1];
                color->b = rgba[2];
                color->a = rgba[3];
                changed = true;
            }
        }
        return changed;
    }

    std::string g_viewerError;
    std::string g_testError;
}

void GizmoTab::Draw()
{
    Gizmo::Settings& s = Gizmo::Config();
    Gizmo::Stats st = Gizmo::GetStats();

    // ---------- состояние ----------
    if (!st.error.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "Problem: %s", st.error.c_str());
    else if (!st.hooked)
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "The render hook is not installed - nothing can be drawn.");
    else if (!st.inGame)
        ImGui::TextDisabled("Start a match to see the gizmos.");
    else if (st.calls == 0)
        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f),
                           "Nothing is drawn yet: gizmos live in the HDR pipeline - turn on HDR in the Graphics tab.");
    else if (!st.hasCamera)
        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f),
                           "The hook runs (%lu calls) but the projection there is not a perspective one - see the log.",
                           st.calls);
    else if (st.drawn == 0)
        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f), "Nothing to draw yet - turn a layer on.");
    else
        ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.5f, 1.0f),
                           "Drawing %d segment(s)%s | objects in range %d, outlined %d | refresh %.2f ms",
                           st.segments, st.truncated ? " (truncated)" : "", st.objectsFound, st.objectsShown,
                           st.refreshMs);

    if (st.inGame && st.hasCamera)
        ImGui::TextDisabled("Search centre: %.0f, %.0f (%s)", st.centerX, st.centerZ,
                            st.centerFromView ? "middle of the screen" : "camera target native");
    ImGui::Checkbox("Gizmos on", &s.enabled);
    ImGui::SameLine();
    if (ImGui::Button("Test shapes at camera"))
    {
        g_testError.clear();
        Gizmo::AddTestShapes(&g_testError);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Puts a circle, cross, sphere, box and arrow where the camera looks for 20 seconds.\n"
                          "If you can see them, drawing works; if object layers stay empty, the problem is the data.");
    ImGui::SameLine();
    if (ImGui::Button("Clear shapes"))
        Gizmo::Clear();
    if (!g_testError.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "%s", g_testError.c_str());
    ImGui::TextDisabled("Lines are drawn inside the game frame; the parts hidden behind terrain are shown faintly.");

    // ---------- свет ----------
    ImGui::SeparatorText("Lights");
    Layer("Light radius", &s.lights, &s.cLight,
          "Sphere of the radius where the light fades out, centre cross and a label.\n"
          "Lights are created in the Light tab or with gfx.lights in Lua.");
    if (s.lights)
    {
        ImGui::Indent();
        Layer("Falloff and ground", &s.lightRings, &s.cLightRing,
              "Half-radius sphere (the light is a quarter as strong there), a plumb line to the ground and the\n"
              "circle the light covers on the ground.");
        ImGui::Checkbox("Light labels", &s.lightLabels);
        ImGui::Unindent();
    }
    ImGui::TextDisabled("%d light(s)", static_cast<int>(Lights::List().size()));

    // ---------- объекты ----------
    ImGui::SeparatorText("Objects");
    ImGui::TextDisabled("Everything the game keeps as an object (units, buildings, trees, mines, projectiles) near");
    ImGui::TextDisabled("the point the camera looks at. Particle effects (a tracer's glow) are not objects.");
    if (ImGui::SmallButton("All"))
        s.collision = s.selection = s.bounding = s.boxes = s.origins = true;
    ImGui::SameLine();
    if (ImGui::SmallButton("None"))
        s.collision = s.selection = s.bounding = s.boxes = s.origins = s.names = false;
    Layer("Collision radius", &s.collision, &s.cCollision,
          "Circle on the ground: the radius the game uses to detect collisions of an object.");
    Layer("Selection size", &s.selection, &s.cSelection, "Circle on the ground: the object's selection size.");
    Layer("Bounding sphere", &s.bounding, &s.cBounding,
          "Sphere the game uses to cull the object (drawn around the object's origin).");
    Layer("Custom box (AABB)", &s.boxes, &s.cBox,
          "Box from the object's CustomBoundingAABB, turned together with the object.\n"
          "Not every object has one. If boxes sit turned wrongly, use Box yaw / mirror below.");
    Layer("Origin cross", &s.origins, &s.cOrigin, "A small cross at the object's position.");
    ImGui::Checkbox("Names", &s.names);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("The object's base name next to it (can be crowded).");

    ImGui::SliderFloat("Range", &s.range, 10.0f, 150.0f, "%.0f");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Radius around the point the camera looks at.");
    ImGui::SliderInt("Max objects", &s.maxObjects, 10, 600);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("The nearest ones to that point; each outlined object costs drawing time.");
    ImGui::SliderFloat("Refresh (s)", &s.refresh, 0.03f, 1.0f, "%.2f");

    // ---------- родные оверлеи движка ----------
    ImGui::SeparatorText("Engine overlays");
    Gizmo::EngineViewer v = Gizmo::ViewerStatus();
    if (!v.present)
        ImGui::TextDisabled("The engine's world viewer is not available (start a match).");
    else
    {
        bool collision = v.collision, topology = v.topology;
        bool changed = ImGui::Checkbox("Collision grid", &collision);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("The game's own collision map (half-unit cells that block movement), drawn by the engine.");
        changed |= ImGui::Checkbox("Topology borders", &topology);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Borders between the regions of the engine's pathfinding topology, drawn by the engine.");
        if (changed)
        {
            g_viewerError.clear();
            Gizmo::SetViewer(collision, topology, &g_viewerError);
        }
        if (!v.wired)
            ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f),
                               "The viewer has no map attached in this mode, so it may draw nothing.");
        if (!g_viewerError.empty())
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "%s", g_viewerError.c_str());
    }

    // ---------- вид ----------
    ImGui::SeparatorText("Style");
    ImGui::SliderFloat("Line width", &s.lineWidth, 1.0f, 5.0f, "%.1f");
    ImGui::SliderFloat("Hidden parts", &s.xray, 0.0f, 1.0f, "%.2f");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("How visible the parts behind terrain and buildings are. 0 hides them.");
    ImGui::SliderFloat("Depth bias", &s.bias, 0.0f, 0.0005f, "%.6f");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Pulls the lines toward the camera so lines lying on the ground do not flicker.");
    if (s.boxes)
    {
        ImGui::SliderFloat("Box yaw", &s.boxYaw, -180.0f, 180.0f, "%.0f deg");
        ImGui::Checkbox("Mirror box", &s.boxMirror);
    }
}
