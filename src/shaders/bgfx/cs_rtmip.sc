// license:GPLv3+

// Render target mip chain generation, used by the HiZ SSR pipeline:
// - COPY variant: plain copy of the source texture into level 0 of the chain. The source is sampled
//   (not image loaded) since it may be a depth texture or lack compute read support.
// - MIN variant: 2x2 min reduction cascade (HiZ depth pyramid)
// - default variant: 2x2 box filter cascade (roughness prefiltered color chain)
// The ARRAY variant processes texture arrays (stereo targets), one layer per z dispatch slice.
// u_mipInfo = xy: size of the source level, zw: size of the written level

#include "bgfx_compute.sh"

#if BGFX_SHADER_LANGUAGE_GLSL || BGFX_SHADER_LANGUAGE_ESSL
    // GLSL image loads/stores are always vec4 for float images, whatever the surface format
    #define LOADPIXEL_r32f(img, pos) imageLoad(img, pos).x
    #define STOREPIXEL_r32f(img, pos, val) imageStore(img, pos, vec4(val, 0.0, 0.0, 0.0))
    #define LOADPIXEL_rgba16f(img, pos) imageLoad(img, pos)
    #define STOREPIXEL_rgba16f(img, pos, val) imageStore(img, pos, val)
#else
    #define LOADPIXEL_r32f(img, pos) imageLoad(img, pos)
    #define STOREPIXEL_r32f(img, pos, val) imageStore(img, pos, val)
    #define LOADPIXEL_rgba16f(img, pos) imageLoad(img, pos)
    #define STOREPIXEL_rgba16f(img, pos, val) imageStore(img, pos, val)
#endif

#if defined(FMT_r32f)
    #define PIXEL_TYPE float
    #define LOADPIXEL(img, pos) LOADPIXEL_r32f(img, pos)
    #define STOREPIXEL(img, pos, val) STOREPIXEL_r32f(img, pos, val)
    #define IMAGE_FORMAT r32f
#else
    #define PIXEL_TYPE vec4
    #define LOADPIXEL(img, pos) LOADPIXEL_rgba16f(img, pos)
    #define STOREPIXEL(img, pos, val) STOREPIXEL_rgba16f(img, pos, val)
    #define IMAGE_FORMAT rgba16f
#endif

#ifdef ARRAY
    #if defined(COPY)
        IMAGE2D_ARRAY_WO(u_Destination, IMAGE_FORMAT, 1);
    #else
        IMAGE2D_ARRAY_RO(u_Source, IMAGE_FORMAT, 0);
        IMAGE2D_ARRAY_WO(u_Destination, IMAGE_FORMAT, 1);
    #endif
    #define IMGC(pos2, layer) ivec3(pos2, layer)
#else
    #if defined(COPY)
        IMAGE2D_WO(u_Destination, IMAGE_FORMAT, 1);
    #else
        IMAGE2D_RO(u_Source, IMAGE_FORMAT, 0);
        IMAGE2D_WO(u_Destination, IMAGE_FORMAT, 1);
    #endif
    #define IMGC(pos2, layer) pos2
#endif

#ifdef COPY
    #ifdef ARRAY
        SAMPLER2DARRAY(u_SourceSampler, 0);
    #else
        SAMPLER2D(u_SourceSampler, 0);
    #endif
#endif

uniform vec4 u_mipInfo; // xy = size of the source level, zw = size of the written level

NUM_THREADS(8, 8, 1)
void main() {
    const ivec2 dstCoord = ivec2(gl_GlobalInvocationID.xy);
    const int layer = int(gl_GlobalInvocationID.z);
    const ivec2 dstSize = ivec2(u_mipInfo.zw);
    if (any(greaterThanEqual(dstCoord, dstSize)))
        return;
    const ivec2 srcSize = ivec2(u_mipInfo.xy);

#if defined(COPY)
    #ifdef ARRAY
        const vec4 fetch = texelFetch(u_SourceSampler, ivec3(min(dstCoord, srcSize - 1), layer), 0);
    #else
        const vec4 fetch = texelFetch(u_SourceSampler, min(dstCoord, srcSize - 1), 0);
    #endif
    #if defined(FMT_r32f)
        const PIXEL_TYPE color = fetch.x;
    #else
        const PIXEL_TYPE color = fetch;
    #endif
#else
    const ivec2 srcCoord  = min(dstCoord * 2, srcSize - 1);
    const ivec2 srcCoord1 = min(dstCoord * 2 + ivec2(1, 0), srcSize - 1);
    const ivec2 srcCoord2 = min(dstCoord * 2 + ivec2(0, 1), srcSize - 1);
    const ivec2 srcCoord3 = min(dstCoord * 2 + ivec2(1, 1), srcSize - 1);
    #if defined(MIN)
        PIXEL_TYPE color = LOADPIXEL(u_Source, IMGC(srcCoord, layer));
        color = min(color, LOADPIXEL(u_Source, IMGC(srcCoord1, layer)));
        color = min(color, LOADPIXEL(u_Source, IMGC(srcCoord2, layer)));
        color = min(color, LOADPIXEL(u_Source, IMGC(srcCoord3, layer)));
    #else
        PIXEL_TYPE color = LOADPIXEL(u_Source, IMGC(srcCoord, layer))
                         + LOADPIXEL(u_Source, IMGC(srcCoord1, layer))
                         + LOADPIXEL(u_Source, IMGC(srcCoord2, layer))
                         + LOADPIXEL(u_Source, IMGC(srcCoord3, layer));
        color *= 0.25;
    #endif
#endif

    STOREPIXEL(u_Destination, IMGC(dstCoord, layer), color);
}
