// license:GPLv3+

// Finalize pass of the GPU environment-AO bake: converts the accumulated RGBA32F
// (visibilitySum, bentSum) data into the encoded RGBA8 bake layout (bent normal in RGB,
// visibility in A), matching BakeSurface::EncodeBakeDataRGBA of the CPU reference.
// Denoising and dilation are applied on the CPU after readback, shared with the CPU path.

#include "bgfx_compute.sh"

uniform vec4 u_finalizeParams; // x: atlasWidth, y: atlasHeight, z: totalSampleCount, w: unused

BUFFER_RO(bu_texels, vec4, 0); // 3 entries/texel: (x,y,z,validFlag), (nx,ny,nz,partIndex), (tu,tv,-,-)

IMAGE2D_RO(u_accum, rgba32f, 1);
IMAGE2D_WO(u_output, rgba8, 2);

NUM_THREADS(8, 8, 1)
void main()
{
   ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
   int width = int(u_finalizeParams.x);
   int height = int(u_finalizeParams.y);
   if (pixel.x >= width || pixel.y >= height)
      return;
   uint pixelIndex = uint(pixel.y * width + pixel.x);

   vec4 texel0 = bu_texels[pixelIndex * 3u];
   vec4 encoded = vec4(0.5, 0.5, 0.5, 1.0); // neutral bent normal, fully visible (matches CPU raw init)
   if (texel0.w >= 0.5)
   {
      vec4 texel1 = bu_texels[pixelIndex * 3u + 1u];
      vec4 accum = imageLoad(u_accum, pixel);
      float invCount = 1.0 / max(u_finalizeParams.z, 1.0);
      float visibility = clamp(accum.x * invCount, 0.0, 1.0);
      vec3 bent = accum.yzw * invCount;
      if (dot(bent, bent) < 1e-12)
         bent = texel1.xyz; // no sample contribution: fall back to the geometric normal
      bent = normalize(bent);
      encoded = vec4(bent * 0.5 + 0.5, visibility);
   }
   imageStore(u_output, pixel, encoded);
}
