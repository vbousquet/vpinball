// license:GPLv3+

#include "core/stdafx.h"
#include "RendererInspectionModal.h"

#include "ui/live/EditorUI.h"
#include "ui/live/LiveUI.h"
#include "ViewportPane.h"
#include "bake/BakeRuntime.h"

// Title (used as Id) of the modal dialog
#define ID_RENDERER_INSPECTION "Renderer Inspection"

namespace VPX::EditorUI
{

RendererInspectionModal::RendererInspectionModal(EditorUI &editor)
   : m_editor(editor)
   , m_passSelection(IF_FPS)
{
}

void RendererInspectionModal::Close()
{
   if (!m_visible)
      return;
   m_visible = false;
   m_editor.m_player->m_infoMode = IF_FPS;
}

void RendererInspectionModal::Render()
{
   if (!m_visible)
   {
      // The inspected view is driven by the user camera while this dialog is open: release the
      // override when it is not, so the primary view goes back to the table camera
      m_editor.m_renderer->GetPrimaryView()->ClearViewProj();
      return;
   }

   // FIXME m_editor.m_renderer->DisableStaticPrePass(false);
   // Keep the active camera mode so the view can be moved freely while inspecting

   ImGui::SetNextWindowSize(ImVec2(350.f * m_editor.m_liveUI.GetDPI(), 0));
   if (ImGui::Begin(ID_RENDERER_INSPECTION, &m_visible))
   {
      ImGui::TextUnformatted("Display single render pass:");
      ImGui::RadioButton("Disabled", &m_passSelection, IF_FPS);
#if defined(ENABLE_DX9) // No GPU profiler for OpenGL or BGFX for the time being
      ImGui::RadioButton("Profiler", &m_passSelection, IF_PROFILING);
#endif
      ImGui::RadioButton("Static prerender pass", &m_passSelection, IF_STATIC_ONLY);
      ImGui::RadioButton("Dynamic render pass", &m_passSelection, IF_DYNAMIC_ONLY);
      ImGui::RadioButton("Transmitted light pass", &m_passSelection, IF_LIGHT_BUFFER_ONLY);
      if (m_editor.m_player->m_renderer->GetAOMode() != 0 && m_editor.m_player->m_renderer->GetAOMode() != 3)
         ImGui::RadioButton("Ambient Occlusion pass", &m_passSelection, IF_AO_ONLY);
#if defined(ENABLE_BGFX)
      ImGui::RadioButton("Bake UV layer", &m_passSelection, IF_BAKE_UV);
      ImGui::RadioButton("Bake AO layer", &m_passSelection, IF_BAKE_AO);
      ImGui::RadioButton("Bake bent-normal layer", &m_passSelection, IF_BAKE_BENT_NORMAL);
      ImGui::RadioButton("Bake direct-light visibility", &m_passSelection, IF_BAKE_DIRECT_LIGHT);
      ImGui::RadioButton("Bake direct-light assignment", &m_passSelection, IF_BAKE_DIRECT_SLOTS);
#endif
      if (m_editor.m_player->m_renderer->IsUsingDepthPrepass())
      {
         ImGui::RadioButton("Depth prepass depth", &m_passSelection, IF_DEPTH);
         if (m_passSelection == IF_DEPTH)
         {
            // The table content clusters in a narrow band of the hyperbolic depth: remap the display range
            ImGui::Indent();
            ImGui::SliderFloat("Depth range min", &m_editor.m_player->m_infoDepthRangeMin, 0.f, 1.f, "%.4f");
            ImGui::SliderFloat("Depth range max", &m_editor.m_player->m_infoDepthRangeMax, 0.f, 1.f, "%.4f");
            if (m_editor.m_player->m_infoDepthRangeMin > m_editor.m_player->m_infoDepthRangeMax)
               m_editor.m_player->m_infoDepthRangeMin = m_editor.m_player->m_infoDepthRangeMax;
            ImGui::Unindent();
         }
         if (m_editor.m_player->m_renderer->m_renderDevice->m_depthPrepassNormals)
            ImGui::RadioButton("Depth prepass normals", &m_passSelection, IF_NORMAL);
         if (m_editor.m_player->m_renderer->IsMotionVectorPrepass())
            ImGui::RadioButton("Depth prepass motion vectors", &m_passSelection, IF_MOTION_VECTORS);
         ImGui::RadioButton("SSR specular weight", &m_passSelection, IF_SSR_SIDEBAND_WEIGHT);
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ImGui::SetTooltip("Specular sideband of the PBR shading pass: split sum indirect specular weight (colored for metals, occlusion included)");
         ImGui::RadioButton("SSR specular roughness", &m_passSelection, IF_SSR_SIDEBAND_ROUGHNESS);
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ImGui::SetTooltip("Specular sideband of the PBR shading pass: per pixel roughness (specular antialiasing widening included)");
         ImGui::RadioButton("SSR reflection sources", &m_passSelection, IF_SSR_DEBUG);
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ImGui::SetTooltip("Color coding of the reflection pipeline, in the priority order of the chain:\n"
                              "Cyan - Probe: exact planar reflection\n"
                              "Green - PPR: exact planar reflection (pixel projected)\n"
                              "Olive - PPR: exact planar reflection, hole filled\n"
                              "Blue - SSR: marched hit (brightness = hit quality)\n"
                              "Yellow - SSR: march converged, hit rejected (thickness or screen edge)\n"
                              "Orange - SSR: march left the screen\n"
                              "Red - SSR: march iteration overflow (parallel racing)\n"
                              "Magenta - Env: fallback (reflection tilts behind the camera)\n"
                              "White: no reflection strength authored\n"
                              "Black: sky or no depth");
         if (m_passSelection == IF_SSR_DEBUG)
         {
            ImGui::Indent();
            ImGui::TextColored(ImVec4(0.0f, 1.0f, 1.0f, 1.0f), "Probe: exact planar reflection");
            ImGui::TextColored(ImVec4(0.1f, 1.0f, 0.1f, 1.0f), "PPR: exact planar reflection");
            ImGui::TextColored(ImVec4(0.45f, 0.65f, 0.0f, 1.0f), "PPR: exact planar reflection, hole filled");
            ImGui::TextColored(ImVec4(0.2f, 0.4f, 1.0f, 1.0f), "SSR: marched hit");
            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.0f, 1.0f), "SSR: march converged, hit rejected");
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.0f, 1.0f), "SSR: march left the screen");
            ImGui::TextColored(ImVec4(1.0f, 0.1f, 0.0f, 1.0f), "SSR: march iteration overflow");
            ImGui::TextColored(ImVec4(1.0f, 0.1f, 1.0f, 1.0f), "Env: fallback (behind camera)");
            ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f), "No reflection strength authored");
            ImGui::TextColored(ImVec4(0.1f, 0.1f, 0.1f, 1.0f), "Sky or no depth");
            ImGui::Unindent();
         }
      }
      for (size_t i = 0; i < m_editor.m_table->m_vrenderprobe.size(); i++)
      {
         ImGui::RadioButton(m_editor.m_table->m_vrenderprobe[i]->GetName().c_str(), &m_passSelection, 100 + (int)i);
      }
      if (m_passSelection >= 100 + static_cast<int>(m_editor.m_table->m_vrenderprobe.size()))
         m_passSelection = IF_FPS;
      if (m_passSelection < 100)
         m_editor.m_player->m_infoMode = (InfoMode)m_passSelection;
      else
      {
         m_editor.m_player->m_infoMode = IF_RENDER_PROBES;
         m_editor.m_player->m_infoProbeIndex = m_passSelection - 100;
      }

#if defined(ENABLE_BGFX)
      if (m_passSelection == IF_BAKE_UV || m_passSelection == IF_BAKE_AO || m_passSelection == IF_BAKE_BENT_NORMAL || m_passSelection == IF_BAKE_DIRECT_LIGHT
         || m_passSelection == IF_BAKE_DIRECT_SLOTS)
      {
         BakeRuntime *const bakeRuntime = m_editor.m_renderer->GetBakeRuntime();
         const BakeRuntime::Status bake = bakeRuntime->GetStatus();
         const char *state = "Idle";
         switch (bake.state)
         {
         case BakeRuntime::State::Idle: state = "Idle"; break;
         case BakeRuntime::State::Debounce: state = "Waiting for static scene edits"; break;
         case BakeRuntime::State::Preparing: state = "Preparing UV atlas"; break;
         case BakeRuntime::State::Baking: state = "Raytracing occlusion"; break;
         case BakeRuntime::State::Complete: state = "Complete"; break;
         case BakeRuntime::State::Error: state = "Error"; break;
         }
         ImGui::SeparatorText("Bake layer");
         ImGui::Text("State: %s", state);
         ImGui::ProgressBar(bake.progress, ImVec2(-1.f, 0.f));
         if (bake.width != 0 && bake.height != 0)
         {
            ImGui::Text("Atlas: %ux%u (%.1f%% used)", bake.width, bake.height, bake.utilization * 100.f);
            ImGui::Text("Receiver texels: %llu  Rays: %llu", static_cast<unsigned long long>(bake.receiverTexels), static_cast<unsigned long long>(bake.emittedRays));
            ImGui::Text("Direct lights: %u baked, %llu texels, %llu truncated, %llu rays", bake.bakedLightCount, static_cast<unsigned long long>(bake.bakedLightTexels),
               static_cast<unsigned long long>(bake.truncatedLightTexels), static_cast<unsigned long long>(bake.directLightRays));
            ImGui::Text("Times: extract %.1fms, prepare %.1fms, bake %.2fs", bake.extractionSeconds * 1000.0, bake.prepareSeconds * 1000.0, bake.bakeSeconds);
            ImGui::Text("AO min/mean/max: %.3f / %.3f / %.3f", bake.minAO, bake.meanAO, bake.maxAO);
            if (bake.invalidVertexCount != 0)
               ImGui::TextWrapped("Warning: %u vertices belong to degenerate/invalid triangles and were excluded from the bake", bake.invalidVertexCount);
         }
         if (!bake.error.empty())
            ImGui::TextWrapped("Error: %s", bake.error.c_str());
         if (ImGui::Button("Rebuild bake"))
            bakeRuntime->Invalidate(true);

         if (m_passSelection == IF_BAKE_DIRECT_LIGHT)
         {
            if (bake.bakedLightNames->empty())
            {
               ImGui::TextUnformatted("No baked direct light");
               m_editor.m_player->m_infoBakeLightIndex = 0;
            }
            else
            {
               const int lightCount = static_cast<int>(bake.bakedLightNames->size());
               m_editor.m_player->m_infoBakeLightIndex = clamp(m_editor.m_player->m_infoBakeLightIndex, 0, lightCount - 1);
               const int selected = m_editor.m_player->m_infoBakeLightIndex;
               const string currentLabel = std::to_string(selected + 1) + " - " + (*bake.bakedLightNames)[selected];
               if (ImGui::BeginCombo("Inspected light", currentLabel.c_str()))
               {
                  for (int i = 0; i < lightCount; i++)
                  {
                     const string label = std::to_string(i + 1) + " - " + (*bake.bakedLightNames)[i];
                     if (ImGui::Selectable(label.c_str(), i == selected))
                        m_editor.m_player->m_infoBakeLightIndex = i;
                  }
                  ImGui::EndCombo();
               }
               ImGui::TextWrapped("Color shows the same light-aware filtered spectral visibility used for shading; dark blue has no occlusion record (outside the light's influence, "
                                  "fully unoccluded, or outside the bake budget).");
            }
         }

         const auto drawAtlas = [](const ImTextureID &atlas)
         {
            if (!atlas)
               return;
            const float width = max(32.f, ImGui::GetContentRegionAvail().x);
            const float scale = width / static_cast<float>(max(1, atlas->GetWidth()));
            ImGui::Image(atlas, ImVec2(width, static_cast<float>(atlas->GetHeight()) * scale));
         };
         if (m_passSelection == IF_BAKE_UV)
            drawAtlas(bakeRuntime->GetUvSampler());
         else if (m_passSelection == IF_BAKE_AO || m_passSelection == IF_BAKE_BENT_NORMAL)
            drawAtlas(bakeRuntime->GetAOSampler());
         else if (m_passSelection == IF_BAKE_DIRECT_SLOTS)
         {
            ImGui::TextUnformatted("Light assignment atlas (hue: first light, brightness: occupied slots)");
            drawAtlas(bakeRuntime->GetLightAssignmentSampler());
         }
         else if (m_passSelection == IF_BAKE_DIRECT_LIGHT)
         {
            ImGui::TextUnformatted("Light assignment atlas");
            drawAtlas(bakeRuntime->GetLightAssignmentSampler());
            ImGui::TextUnformatted("Raw packed visibility atlas (2x2 RGBA slots per receiver texel)");
            drawAtlas(bakeRuntime->GetLightVisibilitySampler());
         }
      }
#endif
      ImGui::NewLine();

      // Latency timing table
      if (ImGui::BeginTable("Latencies", 4, ImGuiTableFlags_Borders))
      {
         const uint32_t period = m_editor.m_player->m_renderProfiler->GetPrev(FrameProfiler::PROFILE_FRAME);
         ImGui::TableSetupColumn("##Cat", ImGuiTableColumnFlags_WidthFixed);
         ImGui::TableSetupColumn("Min", ImGuiTableColumnFlags_WidthFixed);
         ImGui::TableSetupColumn("Max", ImGuiTableColumnFlags_WidthFixed);
         ImGui::TableSetupColumn("Avg", ImGuiTableColumnFlags_WidthFixed);
         ImGui::TableHeadersRow();
#define PROF_ROW(name, section)                                                                                                                                                              \
   ImGui::TableNextColumn();                                                                                                                                                                 \
   ImGui::TextUnformatted(name);                                                                                                                                                             \
   ImGui::TableNextColumn();                                                                                                                                                                 \
   ImGui::Text("%4.1fms", m_editor.m_player->m_logicProfiler.GetSlidingMin(section) * 1e-3);                                                                                                 \
   ImGui::TableNextColumn();                                                                                                                                                                 \
   ImGui::Text("%4.1fms", m_editor.m_player->m_logicProfiler.GetSlidingMax(section) * 1e-3);                                                                                                 \
   ImGui::TableNextColumn();                                                                                                                                                                 \
   ImGui::Text("%4.1fms", m_editor.m_player->m_logicProfiler.GetSlidingAvg(section) * 1e-3);
         PROF_ROW("Input to Script lag", FrameProfiler::PROFILE_INPUT_POLL_PERIOD)
         PROF_ROW("Input to Present lag", FrameProfiler::PROFILE_INPUT_TO_PRESENT)
#undef PROF_ROW
         ImGui::EndTable();
         ImGui::NewLine();
      }

      /* ImGui::TextUnformatted("Press F11 to reset min/max/average timings");
      if (ImGui::IsKeyPressed(LiveUI::GetImGuiKeyFromSDLScancode(m_editor.m_player->m_actionToSDLScanCodeMapping[eFrameCount])))
         m_editor.m_player->InitFPS();*/

      // Other detailed information
      ImGui::TextUnformatted(m_editor.m_player->GetPerfInfo().c_str());
   }
   ImGui::End();

   // The inspected view is driven by the editor camera of the target viewport (the user camera):
   // the usual viewport moves apply over the window, except while over this dialog
   ViewportPane *const vp = m_editor.GetTargetViewport();
   if (vp != nullptr && vp->m_cameraValid)
   {
      const ImGuiIO &io = ImGui::GetIO();
      if (!ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow))
      {
         if (ImGui::IsMouseDown(ImGuiMouseButton_Middle) && !io.KeyShift)
            vp->OrbitCamera(io.MouseDelta.x, io.MouseDelta.y);
         else if (ImGui::IsMouseDown(ImGuiMouseButton_Middle) && io.KeyShift)
         {
            // Pan so that the point under the cursor follows it (same math as the viewports)
            Matrix3D viewInverse(vp->m_camView);
            viewInverse.Invert();
            const vec3 up = viewInverse.GetOrthoNormalUp(), dir = viewInverse.GetOrthoNormalDir(), pos = viewInverse.GetOrthoNormalPos(), right = viewInverse.GetOrthoNormalRight();
            const vec3 camTarget = pos - dir * vp->m_camDistance;
            const float halfH = vp->m_perspectiveCam ? vp->m_camDistance * tanf(0.5f * ANGTORAD(m_editor.m_navFovY)) : vp->m_camDistance;
            const ImVec2 drag = io.MouseDelta;
            const vec3 offset = right * (-drag.x * 2.f * halfH / io.DisplaySize.y) + up * (drag.y * 2.f * halfH / io.DisplaySize.y);
            vp->m_camView = Matrix3D::MatrixLookAtRH(pos + offset, camTarget + offset, up);
         }
         if (io.MouseWheel != 0.f)
         {
            // Zoom about the orbit pivot (same math as the viewports)
            Matrix3D viewInverse(vp->m_camView);
            viewInverse.Invert();
            const vec3 up = viewInverse.GetOrthoNormalUp(), dir = viewInverse.GetOrthoNormalDir(), pos = viewInverse.GetOrthoNormalPos();
            vec3 pivot = pos - dir * vp->m_camDistance;
            vp->GetNavPivot(pivot);
            const float zoomFactor = powf(1.1f, (m_editor.m_navInvertZoom ? 1.f : -1.f) * io.MouseWheel);
            vp->m_camDistance *= zoomFactor;
            const vec3 newEye = pivot + (pos - pivot) * zoomFactor;
            vp->m_camView = Matrix3D::MatrixLookAtRH(newEye, newEye - dir * vp->m_camDistance, up);
         }
      }
      // The inspected render is driven by this camera (SetViewProj survives the per frame layout reset)
      const Matrix3D RH2LH = Matrix3D::MatrixScale(1.f, 1.f, -1.f);
      const Matrix3D YAxis = Matrix3D::MatrixScale(1.f, -1.f, 1.f);
      const float aspect = io.DisplaySize.x / io.DisplaySize.y;
      Matrix3D proj;
      if (vp->m_perspectiveCam)
         proj = Matrix3D::MatrixPerspectiveFovRH(m_editor.m_navFovY, aspect, clamp(vp->m_camDistance * 0.05f, 5.f, 250.f), 50000.f);
      else
      {
         const float halfW = vp->m_camDistance * aspect, halfH = vp->m_camDistance;
         const float zExtent = max(50000.f, vp->m_camDistance * 4.f); // Same clip volume as the pane's ortho projection
         proj = Matrix3D::MatrixOrthoOffCenterRH(-halfW, halfW, -halfH, halfH, zExtent, -zExtent);
      }
      m_editor.m_renderer->GetPrimaryView()->SetViewProj(RH2LH * vp->m_camView * YAxis, YAxis * proj);
   }

   // Restore default rendering when the modal is closed (leaving the render pass override active would stick into gameplay)
   if (!m_visible)
   {
      m_passSelection = IF_FPS;
      m_editor.m_player->m_infoMode = IF_FPS;
      m_editor.m_renderer->GetPrimaryView()->ClearViewProj();
   }
}

}
