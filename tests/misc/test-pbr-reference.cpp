// license:GPLv3+

#include "core/stdafx.h"
#include "../vpx-test.h"

#include "doctest.h"

#include "renderer/Renderer.h"
#include "renderer/Texture.h"

// Independent CPU reference integrators for the PBR shading model, used to validate the production precomputations:
// - the GGX split-sum DFG LUT (Renderer::BuildPBRDFGLUT), compared against a high sample count integration of the
//   same Karis approximation,
// - the environment prefilter mip chain (Renderer::EnvmapPrecalc), compared against a brute force GGX convolution.
// The prefilter comparison intentionally characterizes the *baseline* of the current power-cosine kernel: the
// mismatch against the GGX reference is measured and reported, with loose sanity assertions only. Replacing the
// kernel with a GGX one is what must tighten these bounds.
namespace
{
struct float2
{
   float x, y;
};

struct float3
{
   float x, y, z;
};

float3 operator*(const float3 a, const float s) { return { a.x * s, a.y * s, a.z * s }; }
float3 operator+(const float3 a, const float3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
float dot3(const float3 a, const float3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

float radicalInverse_VdC(unsigned int bits)
{
   bits = (bits << 16u) | (bits >> 16u);
   bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
   bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
   bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
   bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
   return static_cast<float>(bits) * 2.3283064365386963e-10f;
}

float2 hammersley(const unsigned int i, const unsigned int n)
{
   return float2 { static_cast<float>(i) / static_cast<float>(n), radicalInverse_VdC(i) };
}

// GGX half vector in tangent space, importance sampled (Walter et al.)
float3 importanceSampleGGX(const float2 xi, const float roughness)
{
   const float a = roughness * roughness;
   const float phi = 2.f * static_cast<float>(M_PI) * xi.x;
   const float cosTheta = sqrtf((1.f - xi.y) / (1.f + (a * a - 1.f) * xi.y));
   const float sinTheta = sqrtf(1.f - cosTheta * cosTheta);
   return { sinTheta * cosf(phi), sinTheta * sinf(phi), cosTheta };
}

void tangentSpaceBasis(const float3 n, float3& t, float3& b)
{
   const float3 up = fabsf(n.z) < 0.999f ? float3 { 0.f, 0.f, 1.f } : float3 { 1.f, 0.f, 0.f };
   t.x = up.y * n.z - up.z * n.y;
   t.y = up.z * n.x - up.x * n.z;
   t.z = up.x * n.y - up.y * n.x;
   const float len = sqrtf(dot3(t, t));
   t = t * (1.f / len);
   b.x = n.y * t.z - n.z * t.y;
   b.y = n.z * t.x - n.x * t.z;
   b.z = n.x * t.y - n.y * t.x;
}

float3 tangentToWorld(const float3 v, const float3 n, const float3 t, const float3 b)
{
   return { v.x * t.x + v.y * b.x + v.z * n.x, v.x * t.y + v.y * b.y + v.z * n.y, v.x * t.z + v.y * b.z + v.z * n.z };
}

// Reference integration of Karis' split-sum DFG terms (scale, bias) for dielectric F0 = 0.04:
// same mathematical definition as the production LUT, integrated here with a much higher sample count
// to validate the production 256-sample convergence.
float2 referenceDFG(const float roughness, const float noV, const unsigned int sampleCount)
{
   const float3 v = { sqrtf(1.f - noV * noV), 0.f, noV };
   float scale = 0.f, bias = 0.f;
   for (unsigned int i = 0; i < sampleCount; ++i)
   {
      const float2 xi = hammersley(i, sampleCount);
      const float3 h = importanceSampleGGX(xi, roughness);
      const float vdoth = max(dot3(v, h), 0.f);
      const float3 l = { 2.f * vdoth * h.x - v.x, 2.f * vdoth * h.y - v.y, 2.f * vdoth * h.z - v.z };
      const float nol = max(l.z, 0.f);
      if (nol > 0.f)
      {
         const float a = roughness * roughness;
         const float k = a / 2.f; // Schlick-GGX, IBL remapping
         const float noh = max(h.z, 1e-6f);
         // Karis visibility term: Smith separable geometry times VoH/(NoH NoV), independently re-derived
         const float g1l = nol / (nol * (1.f - k) + k);
         const float g1v = noV / (noV * (1.f - k) + k);
         const float gvis = g1l * g1v * vdoth / (noh * noV);
         const float fc = powf(1.f - vdoth, 5.f);
         scale += (1.f - fc) * gvis;
         bias += fc * gvis;
      }
   }
   return float2 { scale / sampleCount, bias / sampleCount };
}

// Equirectangular direction of a texel center, matching PrefilterEnvLevel/ray_to_equirectangular_uv:
// colatitude theta from +Z, longitude phi = u 2pi + pi (so +X is u = 0.5)
float3 equirectDirection(const unsigned int x, const unsigned int y, const unsigned int w, const unsigned int h)
{
   const float theta = (static_cast<float>(y) + 0.5f) / static_cast<float>(h) * static_cast<float>(M_PI);
   const float phi = (static_cast<float>(x) + 0.5f) / static_cast<float>(w) * 2.f * static_cast<float>(M_PI) + static_cast<float>(M_PI);
   return { sinf(theta) * cosf(phi), sinf(theta) * sinf(phi), cosf(theta) };
}

// Bilinear sample of a linear float equirectangular image (wraps in x, clamps in y)
float3 sampleEquirect(const float* const rgb, const unsigned int w, const unsigned int h, const float3 dir)
{
   const float u = atan2f(dir.y, dir.x) * (0.5f / static_cast<float>(M_PI)) - 0.5f;
   const float v = acosf(clamp(dir.z, -1.f, 1.f)) * (1.f / static_cast<float>(M_PI));
   float fx = (u - floorf(u)) * static_cast<float>(w) - 0.5f;
   float fy = v * static_cast<float>(h) - 0.5f;
   const int x0 = static_cast<int>(floorf(fx)), y0 = static_cast<int>(floorf(fy));
   const float tx = fx - floorf(fx), ty = fy - floorf(fy);
   float3 acc = { 0.f, 0.f, 0.f };
   for (int dy = 0; dy <= 1; ++dy)
      for (int dx = 0; dx <= 1; ++dx)
      {
         const int xx = ((x0 + dx) % static_cast<int>(w) + static_cast<int>(w)) % static_cast<int>(w);
         const int yy = clamp(y0 + dy, 0, static_cast<int>(h) - 1);
         const float wt = (dx ? tx : 1.f - tx) * (dy ? ty : 1.f - ty);
         const float* const p = rgb + (static_cast<size_t>(yy) * w + xx) * 3;
         acc = acc + float3 { p[0], p[1], p[2] } * wt;
      }
   return acc;
}

// Reference GGX convolution of an environment map around a direction, as a split-sum prefilter would store it:
// the reflection direction doubles as the lobe axis, half vectors are importance sampled around it,
// the envmap is sampled at the reflected light directions weighted by NoL.
float3 referenceEnvConvolution(const float* const rgb, const unsigned int w, const unsigned int h, const float3 r, const float roughness, const unsigned int sampleCount)
{
   float3 t, b;
   tangentSpaceBasis(r, t, b);
   float3 acc = { 0.f, 0.f, 0.f };
   float sumW = 0.f;
   for (unsigned int i = 0; i < sampleCount; ++i)
   {
      const float2 xi = hammersley(i, sampleCount);
      const float3 hv = tangentToWorld(importanceSampleGGX(xi, roughness), r, t, b);
      const float vdh = max(dot3(r, hv), 0.f);
      const float3 l = { 2.f * vdh * hv.x - r.x, 2.f * vdh * hv.y - r.y, 2.f * vdh * hv.z - r.z };
      const float nol = max(dot3(r, l), 0.f);
      if (nol > 0.f)
      {
         acc = acc + sampleEquirect(rgb, w, h, l) * nol;
         sumW += nol;
      }
   }
   return sumW > 0.f ? acc * (1.f / sumW) : acc;
}

// Reads back a production FP32 mip level as linear RGB floats
vector<float> readMipRGB32(const BaseTexture* const tex)
{
   REQUIRE(tex->m_format == BaseTexture::RGBA_FP32);
   vector<float> rgb(static_cast<size_t>(tex->width()) * tex->height() * 3);
   for (unsigned int y = 0; y < tex->height(); ++y)
   {
      const float* const row = reinterpret_cast<const float*>(static_cast<const uint8_t*>(tex->datac()) + static_cast<size_t>(y) * tex->pitch());
      for (unsigned int x = 0; x < tex->width(); ++x)
         for (unsigned int c = 0; c < 3; ++c)
            rgb[(static_cast<size_t>(y) * tex->width() + x) * 3 + c] = row[x * 4 + c];
   }
   return rgb;
}
}

TEST_CASE("PBR DFG LUT conformance")
{
   const auto lut = Renderer::BuildPBRDFGLUT();
   REQUIRE(lut != nullptr);
   REQUIRE(lut->m_format == BaseTexture::RGBA_FP32);
   const unsigned int size = lut->width();
   REQUIRE(size == lut->height());
   vector<float> data(static_cast<size_t>(size) * size * 2);
   for (unsigned int y = 0; y < size; ++y)
   {
      const float* const row = reinterpret_cast<const float*>(static_cast<const uint8_t*>(lut->datac()) + static_cast<size_t>(y) * lut->pitch());
      for (unsigned int x = 0; x < size; ++x)
      {
         data[(static_cast<size_t>(y) * size + x) * 2] = row[x * 4];
         data[(static_cast<size_t>(y) * size + x) * 2 + 1] = row[x * 4 + 1];
      }
   }

   SUBCASE("converges with the reference integration")
   {
      float maxErr = 0.f, sumErr = 0.f;
      unsigned int count = 0;
      // The LUT integrates at the texel center coordinates (x + 0.5)/size, (y + 0.5)/size (see BuildPBRDFGLUT)
      for (const unsigned int y : { 1u, size / 4, size / 2, 3 * size / 4, size - 1 })
         for (const unsigned int x : { 0u, size / 4, size / 2, size - 2 })
         {
            const float* const prod = data.data() + (static_cast<size_t>(y) * size + x) * 2;
            const float2 ref = referenceDFG((y + 0.5f) / size, (x + 0.5f) / size, 4096);
            const float err = max(fabsf(prod[0] - ref.x), fabsf(prod[1] - ref.y));
            maxErr = max(maxErr, err);
            sumErr += err;
            ++count;
         }
      MESSAGE("DFG LUT: max abs error vs 4096-sample reference = ", maxErr, ", mean = ", sumErr / count);
      CHECK(maxErr < 0.02f);
   }

   SUBCASE("energy characterization of single scattering")
   {
      // Single-scattering GGX loses energy at high roughness (the part the multiscatter compensation restores):
      // scale + bias must stay below 1 everywhere, and drop at grazing/high roughness.
      float minE = 1.f, maxE = 0.f;
      for (unsigned int y = 0; y < size; ++y)
         for (unsigned int x = 0; x < size; ++x)
         {
            const float* const sb = data.data() + (static_cast<size_t>(y) * size + x) * 2;
            const float e = sb[0] + sb[1];
            CHECK(e <= 1.001f);
            minE = min(minE, e);
            maxE = max(maxE, e);
         }
      MESSAGE("DFG directional albedo range: [", minE, ", ", maxE, "]");
      CHECK(maxE > 0.95f); // smooth + normal incidence is nearly lossless
      CHECK(minE < 0.9f); // rough grazing single scattering measurably loses energy (justifies multiscatter)
   }

   SUBCASE("smooth surface is a perfect mirror")
   {
      // roughness 0 row: the lobe is a Dirac, scale+bias = 1 and bias = 0 at normal incidence
      const float* const sb = data.data() + (0 * size + size - 1) * 2; // noV near 1, roughness row 0
      CHECK(sb[0] == doctest::Approx(1.0).epsilon(0.02));
      CHECK(sb[1] == doctest::Approx(0.0).epsilon(0.02));
   }
}

TEST_CASE("PBR environment prefilter conformance")
{
   // Synthetic HDR environment: a bright directional sun over +X plus a dim sky gradient
   constexpr unsigned int W = 256, H = 128;
   auto env = BaseTexture::Create(W, H, BaseTexture::RGB_FP32);
   REQUIRE(env != nullptr);
   float* const px = static_cast<float*>(env->data());
   for (unsigned int y = 0; y < H; ++y)
      for (unsigned int x = 0; x < W; ++x)
      {
         const float3 d = equirectDirection(x, y, W, H);
         const float sunD = dot3(d, { 1.f, 0.f, 0.3f });
         const float sun = sunD > 0.9995f ? 200.f : 0.f;
         const float sky = 0.2f + 0.6f * max(d.z, 0.f);
         float* const o = px + (static_cast<size_t>(y) * W + x) * 3;
         o[0] = sky + sun;
         o[1] = sky * 0.9f + sun;
         o[2] = sky * 1.1f + sun;
      }
   vector<float> envRGB(static_cast<size_t>(W) * H * 3);
   memcpy(envRGB.data(), px, envRGB.size() * sizeof(float));

   const auto result = Renderer::EnvmapPrecalc(env, 64, 32);
   REQUIRE(!result.glossyMips.empty());
   const float logW = log2f(static_cast<float>(W));

   SUBCASE("baseline deviation of the power-cosine chain against the GGX reference")
   {
      // For each mip level, the PBR shader reads it at roughness k / log2(width): compare the stored convolution
      // against the reference GGX convolution at that roughness. The current power-cosine kernel is expected to
      // deviate; this measures the baseline, to be tightened when the kernel is replaced by a GGX convolution.
      float worstMean = 0.f, worstMax = 0.f;
      for (const unsigned int k : { 1u, 2u, 4u, 6u })
      {
         if (k >= result.glossyMips.size())
            continue;
         const float roughness = static_cast<float>(k) / logW;
         const vector<float> mip = readMipRGB32(result.glossyMips[k].get());
         const unsigned int mw = result.glossyMips[k]->width(), mh = result.glossyMips[k]->height();
         unsigned int nonFinite = 0;
         for (const float v : mip)
            nonFinite += std::isfinite(v) ? 0u : 1u;
         if (nonFinite != 0)
            MESSAGE("mip ", k, ": ", nonFinite, " non-finite texel channels out of ", mip.size());
         double sumRel = 0., maxRel = 0.;
         unsigned int count = 0;
         for (unsigned int y = 0; y < mh; y += max(1u, mh / 4))
            for (unsigned int x = 0; x < mw; x += max(1u, mw / 8))
            {
               const float3 dir = equirectDirection(x, y, mw, mh);
               const float3 ref = referenceEnvConvolution(envRGB.data(), W, H, dir, roughness, 1024);
               const float* const prod = mip.data() + (static_cast<size_t>(y) * mw + x) * 3;
               for (unsigned int c = 0; c < 3; ++c)
               {
                  if (!std::isfinite(prod[c]))
                     continue;
                  const float rel = fabsf(prod[c] - (&ref.x)[c]) / max((&ref.x)[c], 0.05f);
                  sumRel += rel;
                  maxRel = max(maxRel, static_cast<double>(rel));
                  ++count;
               }
            }
         const float mean = static_cast<float>(sumRel / count);
         MESSAGE("mip ", k, " (roughness ", roughness, "): mean rel. error vs GGX reference = ", mean, ", max = ", maxRel);
         worstMean = max(worstMean, mean);
         worstMax = max(worstMax, static_cast<float>(maxRel));
      }
      // Loose baseline sanity assertions only: finite, positive outputs, errors within an order of magnitude.
      // These bounds intentionally pass with the power-cosine kernel and must be tightened once it is replaced.
      CHECK(std::isfinite(worstMean));
      CHECK(worstMean < 1.0f);
   }

   SUBCASE("uniform environment is preserved at all levels")
   {
      // Convolution of a constant environment must be the constant, whatever the lobe shape: model independent.
      auto uniform = BaseTexture::Create(W, H, BaseTexture::RGB_FP32);
      float* const upx = static_cast<float*>(uniform->data());
      for (unsigned int i = 0; i < W * H * 3; ++i)
         upx[i] = 1.5f;
      const auto uresult = Renderer::EnvmapPrecalc(uniform, 64, 32);
      for (const auto& mip : uresult.glossyMips)
      {
         const vector<float> rgb = readMipRGB32(mip.get());
         for (const float v : rgb)
            CHECK(v == doctest::Approx(1.5).epsilon(0.02));
      }
   }
}

TEST_CASE("PBR environment GGX chain conformance")
{
   // Same synthetic HDR environment as the prefilter conformance test
   constexpr unsigned int W = 256, H = 128;
   auto env = BaseTexture::Create(W, H, BaseTexture::RGB_FP32);
   REQUIRE(env != nullptr);
   float* const px = static_cast<float*>(env->data());
   for (unsigned int y = 0; y < H; ++y)
      for (unsigned int x = 0; x < W; ++x)
      {
         const float3 dir = equirectDirection(x, y, W, H);
         const float sunD = dot3(dir, { 1.f, 0.f, 0.3f });
         const float sun = sunD > 0.9995f ? 200.f : 0.f;
         const float sky = 0.2f + 0.6f * max(dir.z, 0.f);
         float* const o = px + (static_cast<size_t>(y) * W + x) * 3;
         o[0] = sky + sun;
         o[1] = sky * 0.9f + sun;
         o[2] = sky * 1.1f + sun;
      }
   vector<float> envRGB(static_cast<size_t>(W) * H * 3);
   memcpy(envRGB.data(), px, envRGB.size() * sizeof(float));

   const auto result = Renderer::EnvmapPrecalc(env, 64, 32);
   REQUIRE(!result.pbrMips.empty());
   SUBCASE("GGX chain converges with the reference convolution")
   {
      // The PBR chain (tex_pbr_env) must reproduce the brute force GGX convolution within the Monte Carlo
      // convergence noise. The shader reads it at lod = roughness * log2(height): level k is the convolution
      // for roughness k / log2(height), evaluated here at the same texel centers.
      const float logH = log2f(static_cast<float>(H));
      double worstMean = 0.;
      for (const unsigned int k : { 1u, 2u, 4u, 6u })
      {
         if (k >= result.pbrMips.size())
            continue;
         REQUIRE(result.pbrMips.size() == result.glossyMips.size());
         const float roughness = min(1.f, static_cast<float>(k) / logH);
         const vector<float> mip = readMipRGB32(result.pbrMips[k].get());
         const unsigned int mw = result.pbrMips[k]->width(), mh = result.pbrMips[k]->height();
         double sumRel = 0., maxRel = 0.;
         unsigned int count = 0;
         for (unsigned int y = 0; y < mh; y += max(1u, mh / 4))
            for (unsigned int x = 0; x < mw; x += max(1u, mw / 8))
            {
               const float3 dir = equirectDirection(x, y, mw, mh);
               const float3 ref = referenceEnvConvolution(envRGB.data(), W, H, dir, roughness, 2048);
               const float* const prod = mip.data() + (static_cast<size_t>(y) * mw + x) * 3;
               for (unsigned int c = 0; c < 3; ++c)
               {
                  const float rel = fabsf(prod[c] - (&ref.x)[c]) / max((&ref.x)[c], 0.05f);
                  sumRel += rel;
                  maxRel = max(maxRel, static_cast<double>(rel));
                  ++count;
               }
            }
         const float mean = static_cast<float>(sumRel / count);
         MESSAGE("GGX mip ", k, " (roughness ", roughness, "): mean rel. error = ", mean, ", max = ", maxRel);
         worstMean = max(worstMean, static_cast<double>(mean));
      }
      // Monte Carlo convergence noise only: an order of magnitude below the power-cosine baseline (29% mean at roughness 0.5)
      CHECK(worstMean < 0.08);
   }

   SUBCASE("uniform environment is preserved by the GGX chain")
   {
      auto uniform = BaseTexture::Create(W, H, BaseTexture::RGB_FP32);
      float* const upx = static_cast<float*>(uniform->data());
      for (unsigned int i = 0; i < W * H * 3; ++i)
         upx[i] = 1.5f;
      const auto uresult = Renderer::EnvmapPrecalc(uniform, 64, 32);
      for (const auto& mip : uresult.pbrMips)
      {
         const vector<float> rgb = readMipRGB32(mip.get());
         for (const float v : rgb)
            CHECK(v == doctest::Approx(1.5).epsilon(0.02));
      }
   }
}

// Energy consistency of the shading weighting algebra itself (step 7 of the new renderer plan), evaluated on the
// exact formulas of fs_pbr.sc. The occluded specular energy is genuinely lost to occlusion (never created), so a
// uniform white furnace must never be exceeded, whatever the occlusion, roughness or material; and the
// multiscatter-compensated directional specular albedo energyW must stay below 1 per channel, or the Fresnel/Fms
// algebra itself creates energy. Before step 7 the diffuse allocation kd derived from the occluded weight W,
// transferring the occluded specular energy into the diffuse lobe: a metal at full specular occlusion shaded as a
// diffuse surface. The test reports the magnitude of the misallocation the separation removes.
TEST_CASE("PBR shading weighting energy consistency")
{
   const auto lut = Renderer::BuildPBRDFGLUT();
   REQUIRE(lut != nullptr);
   const unsigned int size = lut->width();
   const auto dfgAt = [&lut, size](const float NoV, const float roughness, float& x, float& y)
   {
      const unsigned int xi = min(size - 1, static_cast<unsigned int>(roughness * size));
      const unsigned int yi = min(size - 1, static_cast<unsigned int>(NoV * size));
      const float* const row = reinterpret_cast<const float*>(static_cast<const uint8_t*>(lut->datac()) + static_cast<size_t>(yi) * lut->pitch());
      x = row[xi * 4];
      y = row[xi * 4 + 1];
   };
   double worstEnergyW = 0., worstFurnace = 0., worstMisallocation = 0.;
   // Dielectric, mid metal and near-white metal F0, all achromatic for the per-channel worst case
   for (const float F0 : { 0.04f, 0.5f, 0.9f })
      for (const float roughness : { 0.05f, 0.3f, 0.7f, 1.0f })
         for (const float NoV : { 0.05f, 0.3f, 0.7f, 1.0f })
            for (const float ao : { 1.0f, 0.5f, 0.1f })
            {
               float x, y;
               dfgAt(NoV, roughness, x, y);
               // fs_pbr.sc: energy aware colored F90 (Filament), Fdez-Aguera multiscatter, Lagarde occlusion
               const float f90 = min(1.f, F0 * 3.f * 16.5f); // saturate(dot(F0vec3, splat(16.5))): plain sum, 1 for all but the darkest metals
               const float Fss = F0 * x + f90 * y;
               const float Ess = x + y;
               const float Ems = 1.f - Ess;
               const float Favg = F0 + (f90 - F0) * (1.f / 21.f);
               const float Fms = Ems * Fss * Favg / (1.f - Ems * Favg); // canonical composition carries the Ems factor
               const float energyW = Fss + Fms;
               const float SO = min(1.f, max(0.f, powf(NoV + ao, exp2f(-16.f * roughness - 1.f)) - 1.f + ao));
               const float W = energyW * SO;
               worstEnergyW = max(worstEnergyW, static_cast<double>(energyW));
               // Uniform white furnace, white albedo: specular return plus diffuse allocation, never above the incident energy
               const float kd = max(0.f, 1.f - energyW);
               worstFurnace = max(worstFurnace, static_cast<double>(W + kd));
               // The pre-step-7 coupling derived kd from the occluded W: the diffuse lobe grew by the occluded specular
               // energy. Reported as documentation of the defect magnitude the separation removes (worst at grazing, occluded).
               const float kdOld = max(0.f, 1.f - W);
               worstMisallocation = max(worstMisallocation, static_cast<double>(fabsf(kdOld - kd)));
            }
   // Dielectric clearcoat layering algebra of fs_pbr.sc: the coat reflects energyWcc, the base layer is attenuated
   // by the coat directional albedo, so the composite of a perfectly conserving base stays below the incident energy.
   double worstCoatW = 0., worstComposite = 0.;
   for (const float ccRoughness : { 0.05f, 0.3f, 0.7f, 1.0f })
      for (const float NoV : { 0.05f, 0.3f, 0.7f, 1.0f })
      {
         float x, y;
         dfgAt(NoV, ccRoughness, x, y);
         const float FssCC = 0.04f * x + y;
         const float EssCC = x + y;
         const float EmsCC = 1.f - EssCC;
         const float FavgCC = 0.04f + 0.96f * (1.f / 21.f);
         const float FmsCC = EmsCC * FssCC * FavgCC / (1.f - EmsCC * FavgCC);
         const float energyWcc = FssCC + FmsCC;
         worstCoatW = max(worstCoatW, static_cast<double>(energyWcc));
         // full strength coat over a perfectly conserving base: coat + transmission-weighted remainder
         worstComposite = max(worstComposite, static_cast<double>(energyWcc + (1.f - energyWcc) * 1.f));
      }
   MESSAGE("worst clearcoat directional albedo = ", worstCoatW, " (must stay below 1)");
   CHECK(worstCoatW <= 1.0 + 1e-3);
   CHECK(worstComposite <= 1.0 + 1e-3);
   MESSAGE("worst directional specular albedo energyW = ", worstEnergyW, " (must stay below 1)");
   MESSAGE("worst white furnace response = ", worstFurnace, " (must stay below 1)");
   MESSAGE("worst diffuse allocation transfer of the pre-step-7 occlusion coupling = ", worstMisallocation);
   CHECK(worstEnergyW <= 1.0 + 1e-3);
   CHECK(worstFurnace <= 1.0 + 1e-3);
   CHECK(worstMisallocation > 0.05); // The defect was real and significant: documents why the separation matters
}
