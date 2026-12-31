// license:GPLv3+

#include "core/stdafx.h"
#include "RenderCommand.h"

#include "parts/Collection.h"
#include "renderer/Renderer.h"
#include "renderer/VRDevice.h"

#include <iomanip>

#if defined(ENABLE_BGFX)
#include "shaders/bgfx_mipmap.h"
#endif

RenderCommand::RenderCommand(RenderDevice* rd)
   : m_rd(rd)
{
}

RenderCommand::~RenderCommand()
{
   delete m_shaderState;
}

void RenderCommand::Clear()
{
   if (GetShaderState())
      GetShaderState()->m_samplers.clear();
   m_mb = nullptr;
   m_dependency = nullptr;
   m_isAfterOpaques = false;
}

bool RenderCommand::IsFullClear(const bool hasDepth) const
{
   if (m_command == RC_CLEAR)
      return hasDepth ? m_clearFlags == (clearType::TARGET | clearType::ZBUFFER) : (m_clearFlags & clearType::TARGET) != 0;
   //else if (m_command == RC_COPY)
   //   return hasDepth ? m_copyColor && m_copyDepth : m_copyColor;
   else
      return false;
}

void RenderCommand::Execute(const int nInstances, const bool log)
{
   if (log)
   {
      PLOGI << ToString(false);
   }

   switch (m_command)
   {
   case RC_CLEAR:
   {
      m_renderState.Apply(m_rd);
      constexpr float z = 1.0f;
      constexpr DWORD stencil = 0;

      #if defined(ENABLE_BGFX)
      const uint32_t r = (m_clearARGB & 0x000000ff);
      const uint32_t g = (m_clearARGB & 0x0000ff00) >> 8;
      const uint32_t b = (m_clearARGB & 0x00ff0000) >> 16;
      const uint32_t a = (m_clearARGB & 0xff000000) >> 24;
      const uint32_t rgba = (r << 24) | (g << 16) | (b << 8) | a;
      // BGFX applies a single clear per view when it is submitted, using the last defined clear state: combine this clear with the previous ones of the active view
      m_rd->m_activeViewClearFlags = (uint16_t)(m_rd->m_activeViewClearFlags | m_clearFlags);
      if (m_clearFlags & clearType::TARGET)
         m_rd->m_activeViewClearColor = rgba;
      bgfx::setViewClear(m_rd->m_activeViewId, m_rd->m_activeViewClearFlags, m_rd->m_activeViewClearColor);
      bgfx::touch(m_rd->m_activeViewId);

      #elif defined(ENABLE_OPENGL)
      // Default OpenGL Values
      static GLfloat clear_z = 1.f;
      static GLint clear_s = 0;
      static D3DCOLOR clear_color = 0;
      if (clear_s != stencil)
      {
         clear_s = stencil;
         glClearStencil(stencil);
      }
      if (clear_z != z)
      {
         clear_z = z;
         glClearDepthf(z);
      }
      if (clear_color != m_clearARGB)
      {
         clear_color = m_clearARGB;
         const float b = (float)(m_clearARGB & 0xff) / 255.0f;
         const float g = (float)((m_clearARGB & 0xff00) >> 8) / 255.0f;
         const float r = (float)((m_clearARGB & 0xff0000) >> 16) / 255.0f;
         const float a = (float)((m_clearARGB & 0xff000000) >> 24) / 255.0f;
         glClearColor(r, g, b, a);
      }
      glClear(m_clearFlags);

      #elif defined(ENABLE_DX9)
      CHECKD3D(m_rd->GetCoreDevice()->Clear(0, nullptr, m_clearFlags, m_clearARGB, z, stencil));

      #endif
      break;
   }

   case RC_COPY:
   {
      // Original VPX code state that on DirectX 9 StretchRect must not be called between BeginScene/EndScene.
      // This does not seem to appear in Microsoft's docs and I could not find any glitch.
      #if defined(ENABLE_DX9)
      //CHECKD3D(m_rd->GetCoreDevice()->EndScene());
      #endif

      m_copyFrom->CopyTo(m_copyTo, m_copyColor, m_copyDepth, (int)m_copySrcRect.x, (int)m_copySrcRect.y, (int)m_copySrcRect.z, (int)m_copySrcRect.w, (int)m_copyDstRect.x,
         (int)m_copyDstRect.y, (int)m_copyDstRect.z, (int)m_copyDstRect.w, m_copySrcLayer, m_copyDstLayer);

      #if defined(ENABLE_DX9)
      //CHECKD3D(m_rd->GetCoreDevice()->BeginScene());
      #endif
      break;
   }

   case RC_COMPUTE_MIPS:
   {
   #if defined(ENABLE_BGFX)
      // Lazily create the generation programs and uniforms (one per variant)
      if (!bgfx::isValid(m_rd->m_rtMipInfoUniform))
      {
         m_rd->m_rtMipInfoUniform = bgfx::createUniform("u_mipInfo", bgfx::UniformType::Vec4);
         m_rd->m_rtMipSamplerUniform = bgfx::createUniform("u_SourceSampler", bgfx::UniformType::Sampler);
      }
      const bool isR32 = m_mipMinReduce; // Min reduction chains are r32f (HiZ depth), box filtered ones rgba16f (color prefilter)
      const bool isArray = m_mipLayers > 1;
      const bgfx::RendererType::Enum renderer = bgfx::getRendererType();
      const int numMips = static_cast<int>(floor(log2((double)std::max(m_mipWidth, m_mipHeight)))) + 1;
      for (int mip = 0; mip < numMips; mip++)
      {
         const bool isCopy = mip == 0;
         // mode: 0 = copy r32f, 1 = min r32f, 2 = copy rgba16f, 3 = box rgba16f
         const int mode = isR32 ? (isCopy ? 0 : 1) : (isCopy ? 2 : 3);
         const int programIndex = mode * 2 + (isArray ? 1 : 0);
         if (!bgfx::isValid(m_rd->m_rtMipPrograms[programIndex]))
         {
            static const bgfx::EmbeddedShader shaders[] = {
               BGFX_EMBEDDED_SHADER(cs_rtmip_copy_r32f), BGFX_EMBEDDED_SHADER(cs_rtmip_copy_r32f_array),
               BGFX_EMBEDDED_SHADER(cs_rtmip_min_r32f), BGFX_EMBEDDED_SHADER(cs_rtmip_min_r32f_array),
               BGFX_EMBEDDED_SHADER(cs_rtmip_copy_rgba16f), BGFX_EMBEDDED_SHADER(cs_rtmip_copy_rgba16f_array),
               BGFX_EMBEDDED_SHADER(cs_rtmip_box_rgba16f), BGFX_EMBEDDED_SHADER(cs_rtmip_box_rgba16f_array),
               BGFX_EMBEDDED_SHADER_END() };
            static const char* const names[] = {
               "cs_rtmip_copy_r32f", "cs_rtmip_copy_r32f_array",
               "cs_rtmip_min_r32f", "cs_rtmip_min_r32f_array",
               "cs_rtmip_copy_rgba16f", "cs_rtmip_copy_rgba16f_array",
               "cs_rtmip_box_rgba16f", "cs_rtmip_box_rgba16f_array" };
            m_rd->m_rtMipPrograms[programIndex] = bgfx::createProgram(bgfx::createEmbeddedShader(shaders, renderer, names[programIndex]), true);
         }
         const int dstW = std::max(1, m_mipWidth >> mip);
         const int dstH = std::max(1, m_mipHeight >> mip);
         const int srcW = isCopy ? m_mipWidth : std::max(1, m_mipWidth >> (mip - 1));
         const int srcH = isCopy ? m_mipHeight : std::max(1, m_mipHeight >> (mip - 1));
         const float mipInfo[4] = { (float)srcW, (float)srcH, (float)dstW, (float)dstH };
         bgfx::setUniform(m_rd->m_rtMipInfoUniform, mipInfo);
         if (isCopy)
            bgfx::setTexture(0, m_rd->m_rtMipSamplerUniform, m_mipSrcTex, BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT | BGFX_SAMPLER_MIP_POINT);
         else
            bgfx::setImage(0, m_mipChainTex, mip - 1, bgfx::Access::Read, isR32 ? bgfx::TextureFormat::R32F : bgfx::TextureFormat::RGBA16F);
         bgfx::setImage(1, m_mipChainTex, mip, bgfx::Access::Write, isR32 ? bgfx::TextureFormat::R32F : bgfx::TextureFormat::RGBA16F);
         bgfx::dispatch(m_rd->m_activeViewId, m_rd->m_rtMipPrograms[programIndex], (dstW + 7) / 8, (dstH + 7) / 8, m_mipLayers);
      }
   #endif
      break;
   }

   case RC_COMPUTE_PPR:
   {
#if defined(ENABLE_BGFX)
      // Lazily create the programs and uniforms (one per variant: clear/scatter1/scatter2/fill x single/array)
      if (!bgfx::isValid(m_rd->m_pprRegionUniform))
      {
         m_rd->m_pprRegionUniform = bgfx::createUniform("u_pprRegion", bgfx::UniformType::Vec4);
         m_rd->m_pprGeomUniform = bgfx::createUniform("u_pprGeom", bgfx::UniformType::Vec4);
         m_rd->m_pprMatViewUniform = bgfx::createUniform("u_matView", bgfx::UniformType::Mat4, 2);
         m_rd->m_pprMatViewInvUniform = bgfx::createUniform("u_matViewInv", bgfx::UniformType::Mat4, 2);
         m_rd->m_pprMatProjUniform = bgfx::createUniform("u_matProj", bgfx::UniformType::Mat4, 2);
         m_rd->m_pprMatProjInvUniform = bgfx::createUniform("u_matProjInv", bgfx::UniformType::Mat4, 2);
         m_rd->m_pprSkipUniform = bgfx::createUniform("u_pprSkip", bgfx::UniformType::Vec4);
         m_rd->m_pprDepthSamplerUniform = bgfx::createUniform("u_DepthSampler", bgfx::UniformType::Sampler);
      }
      const bgfx::RendererType::Enum renderer = bgfx::getRendererType();
      const bool isArray = m_pprEyes > 1;
      static const bgfx::EmbeddedShader shaders[] = { BGFX_EMBEDDED_SHADER(cs_ppr_clear), BGFX_EMBEDDED_SHADER(cs_ppr_clear_array), BGFX_EMBEDDED_SHADER(cs_ppr_scatter1),
         BGFX_EMBEDDED_SHADER(cs_ppr_scatter1_array), BGFX_EMBEDDED_SHADER(cs_ppr_scatter2), BGFX_EMBEDDED_SHADER(cs_ppr_scatter2_array), BGFX_EMBEDDED_SHADER(cs_ppr_fill),
         BGFX_EMBEDDED_SHADER(cs_ppr_fill_array), BGFX_EMBEDDED_SHADER_END() };
      static const char* const names[]
         = { "cs_ppr_clear", "cs_ppr_clear_array", "cs_ppr_scatter1", "cs_ppr_scatter1_array", "cs_ppr_scatter2", "cs_ppr_scatter2_array", "cs_ppr_fill", "cs_ppr_fill_array" };
      for (int i = 0; i < 8; i++)
         if (!bgfx::isValid(m_rd->m_pprPrograms[i]))
            m_rd->m_pprPrograms[i] = bgfx::createProgram(bgfx::createEmbeddedShader(shaders, renderer, names[i]), true);

      // Entry tables at full resolution: the exact gather is performed at full resolution in the
      // resolve pass, and quartering the scatter samples striped the thin reflected content
      const int packW = 2 * m_pprFullWidth;
      const int packH = 2 * m_pprFullHeight * m_pprEyes;
      for (int variant = 0; variant < 4; variant++)
      {
         const int programIndex = variant * 2 + (isArray ? 1 : 0);
         // bgfx discards the bindings and uniform captures after each dispatch (BGFX_DISCARD_ALL default):
         // the uniforms and the depth texture must be set again for every single variant dispatch
         const float region[4] = { (float)m_pprFullWidth, (float)m_pprFullHeight, (float)m_pprFullWidth, (float)m_pprFullHeight };
         bgfx::setUniform(m_rd->m_pprRegionUniform, region);
         const float geom[4] = { m_pprTableWidth, m_pprTableHeight, 2.0f /* reflector surface self exclusion distance */, (float)m_pprEyes };
         bgfx::setUniform(m_rd->m_pprGeomUniform, geom);
         const float skip[4] = { (float)m_pprPlaneSkipMask, 0.0f, 0.0f, 0.0f };
         bgfx::setUniform(m_rd->m_pprSkipUniform, skip);
         bgfx::setUniform(m_rd->m_pprMatViewUniform, &m_pprMat[0], 2);
         bgfx::setUniform(m_rd->m_pprMatViewInvUniform, &m_pprMat[2], 2);
         bgfx::setUniform(m_rd->m_pprMatProjUniform, &m_pprMat[4], 2);
         bgfx::setUniform(m_rd->m_pprMatProjInvUniform, &m_pprMat[6], 2);
         bgfx::setTexture(
            3, m_rd->m_pprDepthSamplerUniform, m_pprDepthTex, BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT | BGFX_SAMPLER_MIP_POINT);
         // Bind the images each variant accesses (matching the variant roles in cs_ppr.sc)
         switch (variant)
         {
         case 0: // clear: write depth competition and payload tables
            bgfx::setImage(0, m_pprDepthCompTex, 0, bgfx::Access::Write, bgfx::TextureFormat::R32U);
            bgfx::setImage(1, m_pprPayloadInTex, 0, bgfx::Access::Write, bgfx::TextureFormat::RG32F);
            break;
         case 1: // scatter1: atomic min depth competition
            bgfx::setImage(0, m_pprDepthCompTex, 0, bgfx::Access::ReadWrite, bgfx::TextureFormat::R32U);
            break;
         case 2: // scatter2: read the competition result, write the payload
            bgfx::setImage(0, m_pprDepthCompTex, 0, bgfx::Access::ReadWrite, bgfx::TextureFormat::R32U);
            bgfx::setImage(1, m_pprPayloadInTex, 0, bgfx::Access::Write, bgfx::TextureFormat::RG32F);
            break;
         default: // fill: dilate the payload
            bgfx::setImage(0, m_pprDepthCompTex, 0, bgfx::Access::ReadWrite, bgfx::TextureFormat::R32U);
            bgfx::setImage(1, m_pprPayloadInTex, 0, bgfx::Access::ReadWrite, bgfx::TextureFormat::RG32F);
            bgfx::setImage(2, m_pprPayloadOutTex, 0, bgfx::Access::Write, bgfx::TextureFormat::RG32F);
            break;
         }
         if (variant == 0 || variant == 3)
            bgfx::dispatch(m_rd->m_activeViewId, m_rd->m_pprPrograms[programIndex], (packW + 7) / 8, (packH + 7) / 8, 1);
         else
            bgfx::dispatch(m_rd->m_activeViewId, m_rd->m_pprPrograms[programIndex], (m_pprFullWidth + 7) / 8, (m_pprFullHeight + 7) / 8, m_pprEyes);
      }
#endif
      break;
   }

   case RC_DRAW_QUAD_PT:
   case RC_DRAW_QUAD_PNT:
   case RC_DRAW_MESH:
   case RC_DRAW_TRANSIENT:
   {
#if defined(ENABLE_BGFX)
      // BGFX drops zero-sized submissions before replaying their uniforms, and failed transient uploads produce no submission at all.
      // Skip them before Shader::Begin so the uniform cache only accounts uniforms attached to actual submissions.
      if ((m_command == RC_DRAW_MESH || m_command == RC_DRAW_TRANSIENT) && m_indicesCount == 0)
         break;
      if (m_command == RC_DRAW_TRANSIENT)
      {
         if (m_uiGeo->upload == UIListGeometry::Upload::None)
         {
            // First draw command of the list this frame: upload the snapshot once for all its commands
            if (bgfx::allocTransientBuffers(&m_uiGeo->tvb, *m_rd->m_pVertexImGuiDeclaration, m_uiGeo->numVertices, &m_uiGeo->tib, m_uiGeo->numIndices, true))
            {
               m_uiGeo->upload = UIListGeometry::Upload::Transient;
               memcpy(m_uiGeo->tvb.data, m_uiGeo->vtx.data(), m_uiGeo->vtx.size());
               memcpy(m_uiGeo->tib.data, m_uiGeo->idx.data(), m_uiGeo->idx.size());
            }
            else
               m_uiGeo->upload = UIListGeometry::Upload::Failed;
         }
         if (m_uiGeo->upload != UIListGeometry::Upload::Transient)
            break;
      }
#endif

      m_renderState.Apply(m_rd);
#if defined(ENABLE_DX9)
      if (m_renderState.GetRenderState(RenderState::CLIPPLANEENABLE) == RenderState::RS_TRUE)
         CHECKD3D(m_rd->GetCoreDevice()->SetClipPlane(0, &m_clipPlane.x));
#endif
      m_shaderState->SetInt(ShaderUniform::layer, RenderTarget::GetCurrentRenderLayer() < 0 ? 0 : RenderTarget::GetCurrentRenderLayer());
      m_shader->m_state->CopyTo(false, m_shaderState);
      m_shader->Begin();
      m_rd->m_curDrawCalls++;
      switch (m_command)
      {
      case RC_DRAW_QUAD_PT:
      {
         m_rd->m_curDrawnTriangles += 2;
         
         #if defined(ENABLE_BGFX)
         bgfx::TransientVertexBuffer tvb; // TODO only allocate one per frame instead of one per render command
         bgfx::allocTransientVertexBuffer(&tvb, 4, *m_rd->m_pVertexTexelDeclaration);
         memcpy(tvb.data, m_vertices, 4 * sizeof(Vertex3D_TexelOnly));
         bgfx::setVertexBuffer(0, &tvb);
         bgfx::setInstanceCount(nInstances);
         bgfx::setState(m_rd->m_bgfxState | BGFX_STATE_PT_TRISTRIP);
         m_rd->ApplyScissor();
         bgfx::submit(m_rd->m_activeViewId, m_shader->GetCore());

         #elif defined(ENABLE_OPENGL)
         void* bufvb;
         m_rd->m_quadPTDynMeshBuffer->m_vb->Lock(bufvb);
         memcpy(bufvb, m_vertices, 4 * sizeof(Vertex3D_TexelOnly));
         m_rd->m_quadPTDynMeshBuffer->m_vb->Unlock();
         m_rd->m_quadPTDynMeshBuffer->bind();
         if (nInstances > 1)
            glDrawArraysInstanced(RenderDevice::PrimitiveTypes::TRIANGLESTRIP, m_rd->m_quadPTDynMeshBuffer->m_vb->GetVertexOffset(), 4, nInstances);
         else
            glDrawArrays(RenderDevice::PrimitiveTypes::TRIANGLESTRIP, m_rd->m_quadPTDynMeshBuffer->m_vb->GetVertexOffset(), 4);

         #elif defined(ENABLE_DX9)
         // having a VB and lock/copying stuff each time is slower on DX9 :/ (is it still true ? looks overly complicated for a very marginal benefit)
         if (m_rd->m_currentVertexDeclaration != m_rd->m_pVertexTexelDeclaration)
         {
            CHECKD3D(m_rd->GetCoreDevice()->SetVertexDeclaration(m_rd->m_pVertexTexelDeclaration));
            m_rd->m_currentVertexDeclaration = m_rd->m_pVertexTexelDeclaration;
            m_rd->m_curStateChanges++;
         }
         CHECKD3D(m_rd->GetCoreDevice()->DrawPrimitiveUP((D3DPRIMITIVETYPE)RenderDevice::TRIANGLESTRIP, 2, m_vertices, sizeof(Vertex3D_TexelOnly)));
         m_rd->m_curVertexBuffer = nullptr; // DrawPrimitiveUP sets the VB to nullptr
         #endif
         break;
      }

      case RC_DRAW_QUAD_PNT:
      {
         m_rd->m_curDrawnTriangles += 2;

         #if defined(ENABLE_BGFX)
         bgfx::TransientVertexBuffer tvb; // TODO only allocate one per frame instead of one per render command
         bgfx::allocTransientVertexBuffer(&tvb, 4, *m_rd->m_pVertexNormalTexelDeclaration);
         memcpy(tvb.data, m_vertices, 4 * sizeof(Vertex3D_NoTex2));
         bgfx::setVertexBuffer(0, &tvb);
         bgfx::setInstanceCount(nInstances);
         bgfx::setState(m_rd->m_bgfxState | BGFX_STATE_PT_TRISTRIP);
         m_rd->ApplyScissor();
         bgfx::submit(m_rd->m_activeViewId, m_shader->GetCore());

         #elif defined(ENABLE_OPENGL)
         void* bufvb;
         m_rd->m_quadPNTDynMeshBuffer->m_vb->Lock(bufvb);
         memcpy(bufvb, m_vertices, 4 * sizeof(Vertex3D_NoTex2));
         m_rd->m_quadPNTDynMeshBuffer->m_vb->Unlock();
         m_rd->m_quadPNTDynMeshBuffer->bind();
         if (nInstances > 1)
            glDrawArraysInstanced(RenderDevice::PrimitiveTypes::TRIANGLESTRIP, m_rd->m_quadPNTDynMeshBuffer->m_vb->GetVertexOffset(), 4, nInstances);
         else
            glDrawArrays(RenderDevice::PrimitiveTypes::TRIANGLESTRIP, m_rd->m_quadPNTDynMeshBuffer->m_vb->GetVertexOffset(), 4);

         #elif defined(ENABLE_DX9)
         // having a VB and lock/copying stuff each time is slower on DX9 :/ (is it still true ? looks overly complicated for a very marginal benefit)
         if (m_rd->m_currentVertexDeclaration != m_rd->m_pVertexNormalTexelDeclaration)
         {
            CHECKD3D(m_rd->GetCoreDevice()->SetVertexDeclaration(m_rd->m_pVertexNormalTexelDeclaration));
            m_rd->m_currentVertexDeclaration = m_rd->m_pVertexNormalTexelDeclaration;
            m_rd->m_curStateChanges++;
         }
         CHECKD3D(m_rd->GetCoreDevice()->DrawPrimitiveUP((D3DPRIMITIVETYPE)RenderDevice::TRIANGLESTRIP, 2, m_vertices, sizeof(Vertex3D_NoTex2)));
         m_rd->m_curVertexBuffer = nullptr; // DrawPrimitiveUP sets the VB to nullptr
         #endif
         break;
      }

      case RC_DRAW_MESH:
      {
         unsigned int np; 
         switch (m_primitiveType)
         {
         case RenderDevice::POINTLIST: np = m_indicesCount; break;
         case RenderDevice::LINELIST: np = m_indicesCount / 2; break;
         case RenderDevice::LINESTRIP: np = std::max(0u, m_indicesCount - 1); break;
         case RenderDevice::TRIANGLELIST: np = m_indicesCount / 3; break;
         case RenderDevice::TRIANGLESTRIP: np = std::max(0u, m_indicesCount - 2); break;
         default: assert(false);
         }
         m_rd->m_curDrawnTriangles += np;

         m_mb->bind();

         if (m_mb->m_ib == nullptr)
         {
            #if defined(ENABLE_BGFX)
            if (m_mb->m_vb->m_isStatic)
               bgfx::setVertexBuffer(0, m_mb->m_vb->GetStaticBuffer(), m_mb->m_vb->GetVertexOffset() + m_startIndex, m_indicesCount);
            else
               bgfx::setVertexBuffer(0, m_mb->m_vb->GetDynamicBuffer(), m_mb->m_vb->GetVertexOffset() + m_startIndex, m_indicesCount);
            bgfx::setInstanceCount(nInstances);
            if (m_primitiveType == RenderDevice::TRIANGLELIST)
               bgfx::setState(m_rd->m_bgfxState);
            else if (m_primitiveType == RenderDevice::TRIANGLESTRIP)
               bgfx::setState(m_rd->m_bgfxState | BGFX_STATE_PT_TRISTRIP);
            else if (m_primitiveType == RenderDevice::POINTLIST)
               bgfx::setState(m_rd->m_bgfxState | BGFX_STATE_PT_POINTS);
            else
               assert(false); // Unsupported primitive type
            m_rd->ApplyScissor();
            bgfx::submit(m_rd->m_activeViewId, m_shader->GetCore());

            #elif defined(ENABLE_OPENGL)
            //assert(0 <= m_mb->m_vb->GetVertexOffset() && m_mb->m_vb->GetVertexOffset() + m_indicesCount <= m_mb->m_vb->GetSharedBuffer()->GetCount());
            if (nInstances > 1)
               glDrawArraysInstanced(m_primitiveType, m_mb->m_vb->GetVertexOffset() + m_startIndex, m_indicesCount, nInstances);
            else
               glDrawArrays(m_primitiveType, m_mb->m_vb->GetVertexOffset() + m_startIndex, m_indicesCount);

            #elif defined(ENABLE_DX9)
            CHECKD3D(m_rd->GetCoreDevice()->DrawPrimitive((D3DPRIMITIVETYPE)m_primitiveType, m_mb->m_vb->GetVertexOffset() + m_startIndex, np));
            #endif
         }
         else
         {
            const int vertexOffset = m_mb->m_isVBOffsetApplied ? 0 : m_mb->m_vb->GetOffset();

            #if defined(ENABLE_BGFX)
            assert(vertexOffset == 0); // BGFX does not support offseted vertices. The buffers must be built accordingly
            if (m_mb->m_vb->m_isStatic)
               bgfx::setVertexBuffer(0, m_mb->m_vb->GetStaticBuffer());
            else
               bgfx::setVertexBuffer(0, m_mb->m_vb->GetDynamicBuffer());
            if (m_mb->m_ib->m_isStatic)
               bgfx::setIndexBuffer(m_mb->m_ib->GetStaticBuffer(), m_mb->m_ib->GetIndexOffset() + m_startIndex, m_indicesCount);
            else
               bgfx::setIndexBuffer(m_mb->m_ib->GetDynamicBuffer(), m_mb->m_ib->GetIndexOffset() + m_startIndex, m_indicesCount);
            bgfx::setInstanceCount(nInstances);
            switch (m_primitiveType)
            {
            case RenderDevice::TRIANGLELIST: bgfx::setState(m_rd->m_bgfxState); break;
            case RenderDevice::TRIANGLESTRIP: bgfx::setState(m_rd->m_bgfxState | BGFX_STATE_PT_TRISTRIP); break;
            case RenderDevice::LINELIST:
            case RenderDevice::LINESTRIP:
            {
               // Antialiased lines, without MSAA: alpha blended, replacing the current blend function and equation
               constexpr uint64_t lineBlend = BGFX_STATE_BLEND_EQUATION_ADD | BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_SRC_ALPHA, BGFX_STATE_BLEND_INV_SRC_ALPHA);
               const uint64_t state = m_rd->m_bgfxState & ~(BGFX_STATE_BLEND_MASK | BGFX_STATE_BLEND_EQUATION_MASK | BGFX_STATE_MSAA);
               bgfx::setState(state | lineBlend | BGFX_STATE_LINEAA | (m_primitiveType == RenderDevice::LINELIST ? BGFX_STATE_PT_LINES : BGFX_STATE_PT_LINESTRIP));
               break;
            }
            case RenderDevice::POINTLIST: bgfx::setState(m_rd->m_bgfxState | BGFX_STATE_PT_POINTS); break;
            default: assert(false); break; // Unsupported primitive type
            }
            m_rd->ApplyScissor();
            bgfx::submit(m_rd->m_activeViewId, m_shader->GetCore());

            #elif defined(ENABLE_OPENGL)
            const int indexOffset = m_mb->m_ib->GetOffset() + m_startIndex * m_mb->m_ib->m_sizePerIndex;
            const GLenum indexType = m_mb->m_ib->m_indexFormat == IndexBuffer::FMT_INDEX16 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;
            #if defined(DEBUG) && 0
            // Track invalid vertex memory reference. Very slow, only for debugging memory access exception in OpenGL
            uint8_t* tmp = new uint8_t[m_indicesCount * m_mb->m_ib->m_sizePerIndex];
            uint16_t* tmp16 = (uint16_t*)tmp;
            uint32_t* tmp32 = (uint32_t*)tmp;
            glGetNamedBufferSubData(m_mb->m_ib->GetBuffer(), indexOffset, m_indicesCount * m_mb->m_ib->m_sizePerIndex, tmp);
            //assert(m_mb->m_vb->GetVertexOffset() + m_mb->m_vb->m_count <= m_mb->m_vb->GetSharedBuffer()->GetCount());
            for (unsigned int i = 0; i < m_indicesCount; i++)
            {
               unsigned int idx = m_mb->m_ib->m_indexFormat == IndexBuffer::FMT_INDEX16 ? tmp16[i] : tmp32[i];
               assert((m_mb->m_vb->GetVertexOffset() <= vertexOffset + idx) && (vertexOffset + idx <= m_mb->m_vb->GetVertexOffset() + m_mb->m_vb->m_count));
            }
            delete[] tmp;
            #endif
            if (vertexOffset == 0)
            {
               if (nInstances > 1)
                  glDrawElementsInstanced(m_primitiveType, m_indicesCount, indexType, (void*)(intptr_t)indexOffset, nInstances);
               else
                  glDrawRangeElements(m_primitiveType, 
                     m_mb->m_vb->GetVertexOffset(), m_mb->m_vb->GetVertexOffset() + m_mb->m_vb->m_count, 
                     m_indicesCount, indexType, (void*)(intptr_t)indexOffset);
            }
            else
            {
               #if defined(__OPENGLES__)
               assert(false); // OpenGL ES does not support offseted vertices. The buffers must be built accordingly
               #else
               if (nInstances > 1)
                  glDrawElementsInstancedBaseVertex(m_primitiveType, m_indicesCount, indexType, (void*)(intptr_t)indexOffset, vertexOffset, nInstances);
               else
                  glDrawRangeElementsBaseVertex(m_primitiveType, 
                     m_mb->m_vb->GetVertexOffset(), m_mb->m_vb->GetVertexOffset() + m_mb->m_vb->m_count, 
                     m_indicesCount, indexType, (void*)(intptr_t)indexOffset, vertexOffset);
               #endif
            }

            #elif defined(ENABLE_DX9)
            CHECKD3D(m_rd->GetCoreDevice()->DrawIndexedPrimitive((D3DPRIMITIVETYPE)m_primitiveType, 
               vertexOffset, 0, m_mb->m_vb->m_count, m_mb->m_ib->GetIndexOffset() + m_startIndex, np));
            #endif
         }
         break;
      }

#if defined(ENABLE_BGFX)
      case RC_DRAW_TRANSIENT:
      {
         assert(m_primitiveType == RenderDevice::TRIANGLELIST); // LiveUI only emits triangle lists
         m_rd->m_curDrawnTriangles += m_indicesCount / 3;
         bgfx::setVertexBuffer(0, &m_uiGeo->tvb);
         bgfx::setIndexBuffer(&m_uiGeo->tib, m_startIndex, m_indicesCount);
         bgfx::setInstanceCount(nInstances);
         bgfx::setState(m_rd->m_bgfxState);
         m_rd->ApplyScissor();
         bgfx::submit(m_rd->m_activeViewId, m_shader->GetCore());
         break;
      }
#endif

      default: break;
      }
      m_shader->End();

      break;
   }
   }
}


///////////////////////////////////////////////////////////////////////////////
//
//  Default build from live render device state
//
//  Setup a render command from the live state. The aim would be to not use
//  this in the end (instead, prepare render command and lazily update them),
//  but this will help transitioning from the current implementation.

void RenderCommand::SetClear(DWORD clearFlags, DWORD clearARGB)
{
   m_command = Command::RC_CLEAR;
   m_clearFlags = clearFlags;
   m_clearARGB = clearARGB;
   m_rd->CopyRenderStates(true, m_renderState);
   if (clearFlags & clearType::TARGET)
      m_renderState.SetRenderState(RenderState::COLORWRITEENABLE, RenderState::RGBMASK_RGBA);
   if (clearFlags & clearType::ZBUFFER)
      m_renderState.SetRenderState(RenderState::ZWRITEENABLE, RenderState::RS_TRUE);
}

#if defined(ENABLE_BGFX)
void RenderCommand::SetComputeMips(bgfx::TextureHandle srcTex, bgfx::TextureHandle chainTex, const int width, const int height, const int nLayers, const bool minReduce)
{
   m_command = Command::RC_COMPUTE_MIPS;
   m_mipSrcTex = srcTex;
   m_mipChainTex = chainTex;
   m_mipWidth = width;
   m_mipHeight = height;
   m_mipLayers = nLayers;
   m_mipMinReduce = minReduce;
}

void RenderCommand::SetComputePPR(bgfx::TextureHandle depthTex, bgfx::TextureHandle depthCompTex, bgfx::TextureHandle payloadInTex, bgfx::TextureHandle payloadOutTex, const int fullWidth,
   const int fullHeight, const int nEyes, const float tableWidth, const float tableHeight, const Matrix3D* matData, const int planeSkipMask)
{
   m_command = Command::RC_COMPUTE_PPR;
   m_pprDepthTex = depthTex;
   m_pprDepthCompTex = depthCompTex;
   m_pprPayloadInTex = payloadInTex;
   m_pprPayloadOutTex = payloadOutTex;
   m_pprFullWidth = fullWidth;
   m_pprFullHeight = fullHeight;
   m_pprEyes = nEyes;
   m_pprTableWidth = tableWidth;
   m_pprTableHeight = tableHeight;
   for (int i = 0; i < 8; i++)
      m_pprMat[i] = matData[i];
   m_pprPlaneSkipMask = planeSkipMask;
}
#endif

void RenderCommand::SetCopy(RenderTarget* from, RenderTarget* to, bool color, bool depth, const int x1, const int y1, const int w1, const int h1, const int x2, const int y2, const int w2,
   const int h2, const int srcLayer, const int dstLayer)
{
   m_command = Command::RC_COPY;
   m_copyFrom = from;
   m_copyTo = to;
   m_copyColor = color;
   m_copyDepth = depth;
   m_copySrcRect = vec4((const float)x1, (const float)y1, (const float)w1, (const float)h1);
   m_copyDstRect = vec4((const float)x2, (const float)y2, (const float)w2, (const float)h2);
   m_copySrcLayer = srcLayer;
   m_copyDstLayer = dstLayer;
}

void RenderCommand::SetDrawMesh(
   Shader* shader, std::shared_ptr<MeshBuffer> mb, const RenderDevice::PrimitiveTypes type, 
   const uint32_t startIndex, const uint32_t indexCount, const bool isTransparent, const float depth)
{
   assert(mb != nullptr);
   m_command = Command::RC_DRAW_MESH;
   m_mb = mb;
   m_primitiveType = type;
   m_startIndex = startIndex;
   m_indicesCount = indexCount;
   m_rd->CopyRenderStates(true, m_renderState);
#if defined(ENABLE_DX9)
   m_clipPlane = m_rd->GetRecordedClipPlane();
#endif
   m_depth = depth;
   m_isTransparent = isTransparent;
   m_shader = shader;
   if (m_shaderState)
      m_shaderState->SetShader(m_shader);
   else
      m_shaderState = new ShaderState(m_shader, m_rd->UseLowPrecision());
   m_shader->m_state->CopyTo(true, m_shaderState);
}

#if defined(ENABLE_BGFX)
void RenderCommand::SetDrawTransientMesh(Shader* shader, std::shared_ptr<UIListGeometry> geo, const RenderDevice::PrimitiveTypes type,
   const uint32_t startIndex, const uint32_t indexCount, const bool isTransparent, const float depth)
{
   m_command = Command::RC_DRAW_TRANSIENT;
   m_uiGeo = std::move(geo);
   m_primitiveType = type;
   m_startIndex = startIndex;
   m_indicesCount = indexCount;
   m_rd->CopyRenderStates(true, m_renderState);
#if defined(ENABLE_DX9)
   m_clipPlane = m_rd->GetRecordedClipPlane();
#endif
   m_depth = depth;
   m_isTransparent = isTransparent;
   m_shader = shader;
   if (m_shaderState)
      m_shaderState->SetShader(m_shader);
   else
      m_shaderState = new ShaderState(m_shader, m_rd->UseLowPrecision());
   m_shader->m_state->CopyTo(true, m_shaderState);
}
#endif

void RenderCommand::SetDrawTexturedQuad(Shader* shader, const Vertex3D_TexelOnly* vertices, const bool isTransparent, const float depth)
{
   m_command = Command::RC_DRAW_QUAD_PT;
   memcpy(m_vertices, vertices, 4 * sizeof(Vertex3D_TexelOnly));
   m_rd->CopyRenderStates(true, m_renderState);
#if defined(ENABLE_DX9)
   m_clipPlane = m_rd->GetRecordedClipPlane();
#endif
   m_depth = depth;
   m_isTransparent = isTransparent;
   m_shader = shader;
   if (m_shaderState)
      m_shaderState->SetShader(m_shader);
   else
      m_shaderState = new ShaderState(m_shader, m_rd->UseLowPrecision());
   m_shader->m_state->CopyTo(true, m_shaderState);
}

void RenderCommand::SetDrawTexturedQuad(Shader* shader, const Vertex3D_NoTex2* vertices, const bool isTransparent, const float depth)
{
   m_command = Command::RC_DRAW_QUAD_PNT;
   memcpy(m_vertices, vertices, 4 * sizeof(Vertex3D_NoTex2));
   m_rd->CopyRenderStates(true, m_renderState);
#if defined(ENABLE_DX9)
   m_clipPlane = m_rd->GetRecordedClipPlane();
#endif
   m_depth = depth;
   m_isTransparent = isTransparent;
   m_shader = shader;
   if (m_shaderState)
      m_shaderState->SetShader(m_shader);
   else
      m_shaderState = new ShaderState(m_shader, m_rd->UseLowPrecision());
   m_shader->m_state->CopyTo(true, m_shaderState);
}

void RenderCommand::CopyFrom(const RenderCommand* src)
{
   m_command = src->m_command;
   m_shader = src->m_shader;
   if (src->m_shaderState)
   {
      if (m_shaderState)
         m_shaderState->SetShader(m_shader);
      else
         m_shaderState = new ShaderState(m_shader, m_rd->UseLowPrecision());
      src->m_shaderState->CopyTo(true, m_shaderState);
   }
   m_renderState = src->m_renderState;
   m_isTransparent = src->m_isTransparent;
   m_clearARGB = src->m_clearARGB;
   m_clearFlags = src->m_clearFlags;
   m_copyFrom = src->m_copyFrom;
   m_copyTo = src->m_copyTo;
   m_copyColor = src->m_copyColor;
   m_copyDepth = src->m_copyDepth;
   m_copySrcRect = src->m_copySrcRect;
   m_copyDstRect = src->m_copyDstRect;
   m_copySrcLayer = src->m_copySrcLayer;
   m_copyDstLayer = src->m_copyDstLayer;
   memcpy(m_vertices, src->m_vertices, sizeof(m_vertices));
   m_mb = src->m_mb;
   m_primitiveType = src->m_primitiveType;
   m_indicesCount = src->m_indicesCount;
   m_startIndex = src->m_startIndex;
   m_depth = src->m_depth;
   m_dependency = nullptr;
}

bool RenderCommand::IsSeeThroughBlend() const
{
   if (m_renderState.GetRenderState(RenderState::ALPHABLENDENABLE) != RenderState::RS_TRUE)
      return false;
   // Additive blending (ball shadow quads, flares, ...) never carries meaningful depth
   if (m_renderState.GetRenderState(RenderState::DESTBLEND) == RenderState::ONE)
      return true;
   // The blend weight is the fragment alpha: tex.a * cBase_Alpha.a * staticColor_Alpha.a for the basic shader,
   // cBase_Alpha.a for the ball impostor (texture alpha is per pixel and can not be evaluated here)
   const float alpha = (m_shaderState->HasUniform(ShaderUniform::cBase_Alpha) ? m_shaderState->GetVector(ShaderUniform::cBase_Alpha).w : 1.f)
      * (m_shaderState->HasUniform(ShaderUniform::staticColor_Alpha) ? m_shaderState->GetVector(ShaderUniform::staticColor_Alpha).w : 1.f);
   return alpha <= 0.5f;
}

void RenderCommand::DisableColorWrites()
{
   m_renderState.SetRenderState(RenderState::COLORWRITEENABLE, RenderState::RGBMASK_NONE);
}

void RenderCommand::DisableAlphaBlend()
{
   m_renderState.SetRenderState(RenderState::ALPHABLENDENABLE, RenderState::RS_FALSE);
}

string RenderCommand::ToString(bool detailled) const
{
   std::stringstream ss;
   switch (m_command)
   {
   case RC_CLEAR: ss << "> Clear"; break;

   case RC_COPY: ss << "> Copy " << m_copyFrom->m_name << " => " << m_copyTo->m_name; break;

   case RC_DRAW_QUAD_PT:
   case RC_DRAW_QUAD_PNT:
   case RC_DRAW_MESH:
   case RC_DRAW_TRANSIENT:
      if (m_command == RC_DRAW_QUAD_PT)
         ss << "> Draw Quad PT  ";
      else if (m_command == RC_DRAW_QUAD_PNT)
         ss << "> Draw Quad PNT ";
      else if (m_command == RC_DRAW_MESH)
         ss << "> Draw Mesh     ";
      else if (m_command == RC_DRAW_TRANSIENT)
         ss << "> Draw Transient";
      ss << (m_isTransparent ? "T "s : "O "s);
      ss << std::setw(40) << Shader::GetTechniqueName(m_shaderState->GetTechnique()) << std::setw(0) << ' ' << m_renderState.GetLog();
      ss << " Depth: " << std::fixed << std::setw(8) << std::setprecision(2) << m_depth;
      if (m_command == RC_DRAW_MESH)
      {
         ss << " MB:" << std::setw(4) << std::hex << m_mb->GetSortKey() << std::dec;
         ss << " IndCount: " << std::setw(8) << m_indicesCount << ' ' << m_mb->m_name;
      }
      if (detailled)
      {
         ss << '\n' << m_shaderState->ToString();
      }
      break;
   }
   return ss.str();
}
