// license:GPLv3+

#pragma once

class Material;
class Light;

namespace VPX::EditorUI
{

class EditorUI;

// Whole-table "Convert to PBR" tool: previews and applies the legacy material
// and light migration to the PBR shading model
class ConvertToPBRModal
{
public:
   explicit ConvertToPBRModal(EditorUI &editor);

   void Show()
   {
      m_visible = true;
      Scan();
   }
   void Close();
   bool IsVisible() const { return m_visible; }

   void Render();

private:
   struct MaterialItem
   {
      Material *mat;
      bool convert;
      string note;
      int visualUsers = 0, otherUsers = 0;
      float newRough = 0.f, newMetal = 0.f;
   };
   struct LightItem
   {
      Light *light;
      int fromType; // LightType
      bool convert;
      bool scene = false; // Above glass top
      bool insert = false; // Below glass with falloff shorter than the insert range (never converted)
      string note;
      bool scriptBulbRef;
   };

   void Scan();
   void Apply();

   EditorUI &m_editor;
   bool m_visible = false;
   vector<MaterialItem> m_materials;
   vector<LightItem> m_lights;
   // Options
   bool m_convertUnreferenced = true;
   bool m_convertUnsupported = false;
   bool m_deriveMetallic = false;
   bool m_convertHalo = true;
   bool m_convertClassic = false; // Classic lights lose their rendered surface artwork, opt-in only
   bool m_convertImageMode = false;
   float m_intensityScale = 0.1f;
   float m_insertRange = 50.f;
   string m_result;
};

}
