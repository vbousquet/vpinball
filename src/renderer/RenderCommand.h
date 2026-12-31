// license:GPLv3+

#pragma once

#include "RenderDevice.h"
#include "VertexBuffer.h"
#include "IndexBuffer.h"
#include "RenderState.h"
#include "Shader.h"


// Snapshot of a UI command list's geometry, recorded on the game thread and uploaded on the render thread at
// submit time, once per frame by the list's first draw command, into BGFX's transient buffers. Each draw
// command then draws its index range from that upload
struct UIListGeometry
{
   vector<uint8_t> vtx; // numVertices * sizeof(ImDrawVert)
   vector<uint8_t> idx; // numIndices * sizeof(ImDrawIdx)
   uint32_t numVertices = 0;
   uint32_t numIndices = 0;
   enum class Upload { None, Transient, Failed };
   Upload upload = Upload::None; // Where this frame's snapshot went (reset by LiveUI with each new snapshot)
#if defined(ENABLE_BGFX)
   bgfx::TransientVertexBuffer tvb {}; // Upload::Transient only, valid until the end of the BGFX frame
   bgfx::TransientIndexBuffer tib {};
#endif
};


class RenderCommand final
{
public:
   RenderCommand(RenderDevice* const m_rd);
   ~RenderCommand();

   void Clear();

   bool IsFullClear(const bool hasDepth) const;
   bool IsTransparent() const { return m_isTransparent; }
   // Alpha blended draws are see-through even when they write depth (ball shadow quads, decals): only nearly opaque
   // ones can contribute to a depth prepass, that is with a non additive blending and an authored alpha above 0.5
   bool IsSeeThroughBlend() const;
   bool IsDrawCommand() const { return m_command == RC_DRAW_MESH || m_command == RC_DRAW_TRANSIENT || m_command == RC_DRAW_QUAD_PT || m_command == RC_DRAW_QUAD_PNT; }
   bool IsDrawMeshCommand() const { return m_command == RC_DRAW_MESH; }
   bool IsDrawQuadCommand() const { return m_command == RC_DRAW_QUAD_PT || m_command == RC_DRAW_QUAD_PNT; }
   RenderState GetRenderState() const { return m_renderState; }
   ShaderState* GetShaderState() const { return m_shaderState; }
   void* GetQuadVertices() { return m_vertices; }
   std::shared_ptr<MeshBuffer> GetMeshBuffer() const { return m_mb; }
   float GetDepth() const { return m_depth; }
   void SetTransparent(bool t) { m_isTransparent = t; }
   void SetDepth(float d) { m_depth = d; }
   bool IsAfterOpaques() const { return m_isAfterOpaques; }
   void SetAfterOpaques(bool a) { m_isAfterOpaques = a; }

   void Execute(const int nInstances, const bool log);

   // Build from render device live state
   void SetClear(DWORD clearFlags, DWORD clearARGB);
   void SetCopy(RenderTarget* from, RenderTarget* to, bool color, bool depth,
                const int x1 = -1, const int y1 = -1, const int w1 = -1, const int h1 = -1,
                const int x2 = -1, const int y2 = -1, const int w2 = -1, const int h2 = -1, const int srcLayer = -1, const int dstLayer = -1);
   #if defined(ENABLE_BGFX)
   // Generate the mip chain of 'chainTex' from 'srcTex' (sampled for level 0, allowing depth textures), either
   // min reduced (HiZ depth pyramid, r32f) or box filtered (color prefilter, rgba16f)
   void SetComputeMips(bgfx::TextureHandle srcTex, bgfx::TextureHandle chainTex, const int width, const int height, const int nLayers, const bool minReduce);
   // Run the pixel-projected reflection entry computation: clear the entry tables, scatter the mirrored depth prepass
   // pixels with atomic depth competition (2 passes), then dilate the payload into small holes. The matrices are the
   // per eye view, view inverse, (flipped) projection and projection inverse, 'matData' indexing them [matrix][eye]
   void SetComputePPR(bgfx::TextureHandle depthTex, bgfx::TextureHandle depthCompTex, bgfx::TextureHandle payloadInTex, bgfx::TextureHandle payloadOutTex, const int fullWidth,
      const int fullHeight, const int nEyes, const float tableWidth, const float tableHeight, const Matrix3D* matData, const int planeSkipMask);
#endif
   void SetDrawMesh(Shader* shader, std::shared_ptr<MeshBuffer> mb, const RenderDevice::PrimitiveTypes type, const uint32_t startIndex, const uint32_t indexCount, const bool isTransparent, const float depth);
#if defined(ENABLE_BGFX)
   void SetDrawTransientMesh(Shader* shader, std::shared_ptr<UIListGeometry> geo, const RenderDevice::PrimitiveTypes type, const uint32_t startIndex,
      const uint32_t indexCount, const bool isTransparent, const float depth);
#endif
   void SetDrawTexturedQuad(Shader* shader, const Vertex3D_TexelOnly* vertices, const bool isTransparent = false, const float depth = 0.f);
   void SetDrawTexturedQuad(Shader* shader, const Vertex3D_NoTex2* vertices, const bool isTransparent = false, const float depth = 0.f);

   // Clone this command (used to emit the depth prepass draw calls from the recorded scene commands)
   void CopyFrom(const RenderCommand* src);
   void DisableColorWrites();
   void DisableAlphaBlend();

   Shader* GetShader() const { return m_shader; }

   string ToString(bool detailled) const;

   RenderPass* m_dependency = nullptr;

private:
   enum Command
   {
      RC_CLEAR,
      RC_COPY,
      RC_DRAW_MESH,
      RC_DRAW_TRANSIENT,
      RC_DRAW_QUAD_PT,
      RC_DRAW_QUAD_PNT,
      RC_COMPUTE_MIPS, // BGFX only: generate a mip chain texture from a source texture (HiZ SSR depth/color pyramids)
      RC_COMPUTE_PPR, // BGFX only: compute the pixel-projected reflection entry tables (planar reflectors of the playfield)
   };

   RenderDevice* const m_rd;

   Command m_command;
   Shader* m_shader = nullptr;
   ShaderState* m_shaderState = nullptr;
   RenderState m_renderState;
#if defined(ENABLE_DX9)
   vec4 m_clipPlane; // Clip space clip plane, set on the device when the render state enables it (see RenderDevice::GetRecordedClipPlane)
#endif
   bool m_isTransparent;
   bool m_isAfterOpaques = false; // Opaque overlay to draw after the other opaque parts (see RenderPass::SortCommands)

   // For RC_CLEAR
   DWORD m_clearARGB = 0;
   DWORD m_clearFlags = 0;

   // For RC_COPY
   RenderTarget* m_copyFrom = nullptr;
   RenderTarget* m_copyTo = nullptr;
   bool m_copyColor = true;
   bool m_copyDepth = true;
   vec4 m_copySrcRect;
   vec4 m_copyDstRect;
   int m_copySrcLayer;
   int m_copyDstLayer;

   #if defined(ENABLE_BGFX)
   // For RC_COMPUTE_MIPS
   bgfx::TextureHandle m_mipSrcTex = BGFX_INVALID_HANDLE;
   bgfx::TextureHandle m_mipChainTex = BGFX_INVALID_HANDLE;
   int m_mipWidth = 0;
   int m_mipHeight = 0;
   int m_mipLayers = 1;
   bool m_mipMinReduce = false;

   // For RC_COMPUTE_PPR
   bgfx::TextureHandle m_pprDepthTex = BGFX_INVALID_HANDLE; // Depth prepass depth texture (sampled)
   bgfx::TextureHandle m_pprDepthCompTex = BGFX_INVALID_HANDLE; // Depth competition table (atomics)
   bgfx::TextureHandle m_pprPayloadInTex = BGFX_INVALID_HANDLE;
   bgfx::TextureHandle m_pprPayloadOutTex = BGFX_INVALID_HANDLE;
   int m_pprFullWidth = 0;
   int m_pprFullHeight = 0;
   int m_pprEyes = 1;
   float m_pprTableWidth = 0.f;
   float m_pprTableHeight = 0.f;
   int m_pprPlaneSkipMask = 0;
   Matrix3D m_pprMat[8]; // [view, viewInv, proj, projInv] x [eye0, eye1]
#endif

   // For RC_DRAW_QUAD_PT / RC_DRAW_QUAD_PNT
   uint8_t m_vertices[4 * sizeof(Vertex3D_NoTex2)]; 

   // For RC_DRAW_MESH
   std::shared_ptr<MeshBuffer> m_mb;
   RenderDevice::PrimitiveTypes m_primitiveType;
   unsigned int m_indicesCount = 0;
   unsigned int m_startIndex = 0;
   float m_depth = 0.f;

// For RC_DRAW_TRANSIENT (LiveUI uploads)
#if defined(ENABLE_BGFX)
   std::shared_ptr<UIListGeometry> m_uiGeo;
#endif
};
