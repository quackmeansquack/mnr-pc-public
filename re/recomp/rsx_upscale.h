/* The window picture's shaders, shared by both backends' presentation (rsx_d3d.c rsx_gpu_present, rsx_vk_present.c):
 * FXAA (MNR_FXAA=1) and the upscale for a scene drawn smaller than the window (MNR_UPSCALE=1). One text for HLSL and
 * GLSL: a body in the common subset, behind a head that names the types and texture reads for each.
 *
 * The upscale is two passes. First the picture is copied at its own size (through FXAA when that is on) with its
 * brightness in alpha. Then each window pixel is rebuilt from the 4x4 source pixels around it: the brightness gradients
 * there give the edge's direction and how clear it is, a filter that is narrow across the edge and long along it makes
 * the brightness, and the sharpening (MNR_UPSCALE_SHARP) pushes that away from the local average. Only brightness is
 * filtered (four gathers of alpha); the colour is the plain bilinear one moved along the local colour-against-brightness
 * line, which costs three reads instead of the 16 of a filter on all channels. The result is kept near the range of the
 * four nearest source pixels, so text and outlines get no halos. */
#pragma once

/* read by both: FXAA(uv, px) and PIC(uv) of the texture t; A(c) = what goes into alpha */
#define UPS_HLSL_HEAD \
    "#define vec2 float2\n#define vec3 float3\n#define vec4 float4\n#define mix lerp\n" \
    "Texture2D t : register(t0); SamplerState s : register(s0); cbuffer C : register(b0) { float4 sc; };\n" \
    "#define TEX(u) t.SampleLevel(s, u, 0)\n#define GATHERA(u) t.GatherAlpha(s, u)\n"
#define UPS_GLSL_HEAD \
    "#version 450\nlayout(set = 0, binding = 0) uniform sampler2D t;\nlayout(location = 0) in vec2 uv;\nlayout(location = 0) out vec4 o;\n" \
    "layout(push_constant) uniform PC { vec4 rect; vec4 uvr; vec4 px; } pc;\n" \
    "#define TEX(u) textureLod(t, u, 0.0)\n#define GATHERA(u) textureGather(t, u, 3)\n"
#define UPS_LUMA "float L(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }\n"
#define UPS_ALPHA_ONE  "#define A(c) 1.0\n"    /* onto the window */
#define UPS_ALPHA_LUMA "#define A(c) L(c)\n"   /* the upscale's first pass */

#define UPS_PIC_BODY UPS_LUMA "vec4 PIC(vec2 uv) { vec3 c = TEX(uv).rgb; return vec4(c, A(c)); }\n"

/* FXAA: edges found by brightness contrast, blended along them. px: the source's texel size */
#define UPS_FXAA_BODY UPS_LUMA \
    "vec3 S(vec2 c) { return TEX(c).rgb; }\n" \
    "vec4 FXAA(vec2 uv, vec2 px) {\n" \
    "  vec3 m = S(uv);\n" \
    "  float lnw = L(S(uv - px)), lne = L(S(uv + vec2(px.x, -px.y))), lsw = L(S(uv + vec2(-px.x, px.y))), lse = L(S(uv + px)), lm = L(m);\n" \
    "  float lmin = min(lm, min(min(lnw, lne), min(lsw, lse))), lmax = max(lm, max(max(lnw, lne), max(lsw, lse)));\n" \
    "  if (lmax - lmin < max(0.0312, lmax * 0.125)) return vec4(m, A(m));\n" \
    "  vec2 dir = vec2(-((lnw + lne) - (lsw + lse)), (lnw + lsw) - (lne + lse));\n" \
    "  float red = max((lnw + lne + lsw + lse) * (0.25 / 8.0), 1.0 / 128.0);\n" \
    "  dir = clamp(dir / (min(abs(dir.x), abs(dir.y)) + red), -8.0, 8.0) * px;\n" \
    "  vec3 a = 0.5 * (S(uv + dir * (1.0 / 3.0 - 0.5)) + S(uv + dir * (2.0 / 3.0 - 0.5)));\n" \
    "  vec3 b = a * 0.5 + 0.25 * (S(uv - dir * 0.5) + S(uv + dir * 0.5));\n" \
    "  float lb = L(b);\n" \
    "  if (lb < lmin || lb > lmax) b = a;\n" \
    "  return vec4(b, A(b));\n" \
    "}\n"

/* The upscale. t: the first pass's picture (brightness in alpha), sz: its size in pixels, sharp: 0..1.
 * Source pixels are named by their offset from the one up-left of the sample point: the gathers return
 *   a: (-1,0) (0,0) (0,-1) (-1,-1)   b: the same + (2,0)   c: + (0,2)   d: + (2,2)      (x y z w) */
#define UPS_UP_BODY \
    "vec4 K(vec4 x, vec4 y, vec4 x2, vec4 y2, vec3 e, out vec4 q) {\n"   /* a gather's four weights; q: the wide window alone (the average) */ \
    "  q = max(1.0 - 0.25 * (x2 + y2), 0.0); q *= q;\n" \
    "  return (1.0 - e.x * x2 - e.y * y2 - e.z * x * y) * q * q;\n"      /* 1 - across^2 - along * alongside^2, multiplied out */ \
    "}\n" \
    "vec4 UP(vec2 uv, vec2 sz, float sharp) {\n" \
    "  vec2 ip = 1.0 / sz, p = uv * sz - 0.5, i = floor(p), f = p - i;\n" \
    "  vec4 a = GATHERA(i * ip), b = GATHERA((i + vec2(2.0, 0.0)) * ip), c = GATHERA((i + vec2(0.0, 2.0)) * ip), d = GATHERA((i + 2.0) * ip);\n" \
    "  vec4 m = TEX(uv);\n" \
    "  vec4 n = vec4(a.y, b.x, c.z, d.w);\n"                       /* the four nearest */ \
    "  vec4 lo4 = min(min(a, b), min(c, d)), hi4 = max(max(a, b), max(c, d));\n" \
    "  float lo = min(min(lo4.x, lo4.y), min(lo4.z, lo4.w)), hi = max(max(hi4.x, hi4.y), max(hi4.z, hi4.w));\n" \
    "  if (hi - lo < 0.012) return vec4(m.rgb, 1.0);\n"             /* flat (sky, road): bilinear is the same */ \
    "  vec4 gx = vec4(b.x - a.x, b.y - a.y, d.w - c.w, d.z - c.z), gy = vec4(c.z - a.z, d.w - b.w, c.y - a.y, d.x - b.x);\n" \
    "  vec4 bw = vec4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);\n" \
    "  float xx = dot(bw, gx * gx), yy = dot(bw, gy * gy), xy = dot(bw, gx * gy);\n" \
    "  vec2 j = vec2(xx - yy, 2.0 * xy);\n"                        /* the gradient's direction at twice its angle */ \
    "  float jl = sqrt(dot(j, j)) + 1e-6, clear = jl / (xx + yy + 1e-3), cs = j.x / jl;\n" \
    "  vec2 g = vec2(sqrt(max(0.5 + 0.5 * cs, 0.0)), sqrt(max(0.5 - 0.5 * cs, 0.0)));\n" \
    "  if (xy < 0.0) g.y = -g.y;\n" \
    "  float al = 1.0 - 0.6 * clear, si = j.y / jl;\n"             /* distance along the edge counts for less */ \
    "  vec3 q3 = vec3(0.5 * (1.0 + al) + 0.5 * cs * (1.0 - al), 0.5 * (1.0 + al) - 0.5 * cs * (1.0 - al), si * (1.0 - al));\n" \
    "  vec4 x = vec4(-1.0, 0.0, 1.0, 2.0) - f.x, y = vec4(-1.0, 0.0, 1.0, 2.0) - f.y, x2 = x * x, y2 = y * y;\n" \
    "  vec4 qa, qb, qc, qd;\n" \
    "  vec4 wa = K(x.xyyx, y.yyxx, x2.xyyx, y2.yyxx, q3, qa), wb = K(x.zwwz, y.yyxx, x2.zwwz, y2.yyxx, q3, qb);\n" \
    "  vec4 wc = K(x.xyyx, y.wwzz, x2.xyyx, y2.wwzz, q3, qc), wd = K(x.zwwz, y.wwzz, x2.zwwz, y2.wwzz, q3, qd);\n" \
    "  vec4 one = vec4(1.0, 1.0, 1.0, 1.0);\n" \
    "  float l = (dot(wa, a) + dot(wb, b) + dot(wc, c) + dot(wd, d)) / dot(wa + wb + wc + wd, one);\n" \
    "  float avg = (dot(qa, a) + dot(qb, b) + dot(qc, c) + dot(qd, d)) / dot(qa + qb + qc + qd, one);\n" \
    "  l += (l - avg) * sharp * 1.2;\n" \
    "  float nlo = min(min(n.x, n.y), min(n.z, n.w)), nhi = max(max(n.x, n.y), max(n.z, n.w));\n" \
    "  float slack = 0.3 * sharp * (nhi - nlo) * (1.0 - (nhi - nlo));\n"  /* a little past the range in soft texture, none at strong edges */ \
    "  l = clamp(l, nlo - slack, nhi + slack);\n" \
    "  vec4 e = TEX(uv + g * ip * 0.75), h = TEX(uv - g * ip * 0.75);\n" \
    "  vec4 mean = (m + e + h) / 3.0;\n"                            /* colour against brightness, fitted over the three */ \
    "  vec4 dm = m - mean, de = e - mean, dh = h - mean;\n" \
    "  vec3 k = (dm.rgb * dm.a + de.rgb * de.a + dh.rgb * dh.a + 2e-4) / (dm.a * dm.a + de.a * de.a + dh.a * dh.a + 2e-4);\n" \
    "  return vec4(m.rgb + (l - m.a) * k, 1.0);\n" \
    "}\n"

/* the whole programs. HLSL constants (sc): the copy and FXAA the source region's share of its texture (xy) and the
 * texture's texel size (zw), the upscale the first pass's size (xy) and the sharpening (z). GLSL: the region is in the
 * quad's uv, px.xy the texel size / the size, px.z the sharpening. */
#define UPS_HLSL_MAIN(expr) "float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target { return " expr "; }\n"
#define UPS_GLSL_MAIN(expr) "void main() { o = " expr "; }\n"
#define UPS_HLSL_PIC      UPS_HLSL_HEAD UPS_ALPHA_ONE  UPS_PIC_BODY  UPS_HLSL_MAIN("PIC(uv * sc.xy)")
#define UPS_HLSL_FXAA     UPS_HLSL_HEAD UPS_ALPHA_ONE  UPS_FXAA_BODY UPS_HLSL_MAIN("FXAA(uv * sc.xy, sc.zw)")
#define UPS_HLSL_PRE      UPS_HLSL_HEAD UPS_ALPHA_LUMA UPS_PIC_BODY  UPS_HLSL_MAIN("PIC(uv * sc.xy)")
#define UPS_HLSL_PRE_FXAA UPS_HLSL_HEAD UPS_ALPHA_LUMA UPS_FXAA_BODY UPS_HLSL_MAIN("FXAA(uv * sc.xy, sc.zw)")
#define UPS_HLSL_UP       UPS_HLSL_HEAD UPS_UP_BODY UPS_HLSL_MAIN("UP(uv, sc.xy, sc.z)")
#define UPS_GLSL_PIC      UPS_GLSL_HEAD UPS_ALPHA_ONE  UPS_PIC_BODY  UPS_GLSL_MAIN("PIC(uv)")
#define UPS_GLSL_FXAA     UPS_GLSL_HEAD UPS_ALPHA_ONE  UPS_FXAA_BODY UPS_GLSL_MAIN("FXAA(uv, pc.px.xy)")
#define UPS_GLSL_PRE      UPS_GLSL_HEAD UPS_ALPHA_LUMA UPS_PIC_BODY  UPS_GLSL_MAIN("PIC(uv)")
#define UPS_GLSL_PRE_FXAA UPS_GLSL_HEAD UPS_ALPHA_LUMA UPS_FXAA_BODY UPS_GLSL_MAIN("FXAA(uv, pc.px.xy)")
#define UPS_GLSL_UP       UPS_GLSL_HEAD UPS_UP_BODY UPS_GLSL_MAIN("UP(uv, pc.px.xy, pc.px.z)")
