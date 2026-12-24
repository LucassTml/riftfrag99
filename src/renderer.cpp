#include "renderer.h"
#include "textures.h"
#include "map_arena.h"
#include "gl_loader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace rf {

namespace {

// ============================================================================
// Vertex Formats & Mesh Helpers
// ============================================================================

struct WorldVertex {
    float px, py, pz;
    float nx, ny, nz;
    float u, v;
    float r, g, b;
};

struct HudVertex {
    float x, y;
    float u, v;
    float r, g, b, a;
};

struct MeshGPU {
    GLuint vao = 0;
    GLuint vbo = 0;
    GLsizei count = 0;

    void upload(const std::vector<WorldVertex>& verts, GLenum usage = GL_STATIC_DRAW) {
        if (!vao) rfgl::glGenVertexArrays(1, &vao);
        if (!vbo) rfgl::glGenBuffers(1, &vbo);
        rfgl::glBindVertexArray(vao);
        rfgl::glBindBuffer(GL_ARRAY_BUFFER, vbo);
        rfgl::glBufferData(GL_ARRAY_BUFFER,
                           static_cast<GLsizeiptr>(verts.size() * sizeof(WorldVertex)),
                           verts.empty() ? nullptr : verts.data(),
                           usage);
        const GLsizei stride = sizeof(WorldVertex);
        rfgl::glEnableVertexAttribArray(0);
        rfgl::glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(0));
        rfgl::glEnableVertexAttribArray(1);
        rfgl::glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(3 * sizeof(float)));
        rfgl::glEnableVertexAttribArray(2);
        rfgl::glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(6 * sizeof(float)));
        rfgl::glEnableVertexAttribArray(3);
        rfgl::glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(8 * sizeof(float)));
        rfgl::glBindVertexArray(0);
        count = static_cast<GLsizei>(verts.size());
    }

    void destroy() {
        if (vbo) { rfgl::glDeleteBuffers(1, &vbo); vbo = 0; }
        if (vao) { rfgl::glDeleteVertexArrays(1, &vao); vao = 0; }
        count = 0;
    }
};

struct MapBatch {
    TexId tex = TexId::ConcreteDark;
    bool emissive = false;
    GLint first = 0;
    GLsizei count = 0;
};

struct StandingRow {
    int id = 0;
    bool isPlayer = false;
    std::string name;
    Vec3 color = {1.0f, 1.0f, 1.0f};
    int frags = 0;
    int deaths = 0;
};

// ============================================================================
// Shaders (GLSL 330 Core — Smooth PS2 Geometry + Fresnel Rim + PS2 Bloom)
// ============================================================================

const char* WORLD_VS = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
layout(location = 3) in vec3 aColor;

uniform mat4 uMVP;
uniform mat4 uModel;

out vec3 vWorldPos;
out vec3 vNormal;
out vec2 vUV;
out vec3 vColor;

void main() {
    vec4 wp = uModel * vec4(aPos, 1.0);
    vWorldPos = wp.xyz;
    vNormal = normalize(mat3(uModel) * aNormal);
    vUV = aUV;
    vColor = aColor;
    gl_Position = uMVP * vec4(aPos, 1.0);
}
)GLSL";

const char* WORLD_FS = R"GLSL(
#version 330 core
in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vUV;
in vec3 vColor;

uniform sampler2D uTex;
uniform vec3 uTint;
uniform float uEmissive;
uniform float uFlashWhite;
uniform float uAlpha;
uniform vec3 uRimColor;
uniform float uRimStrength;

uniform vec3 uAmbient;
uniform vec3 uSunDir;
uniform vec3 uSunColor;
uniform vec3 uFogColor;
uniform float uFogStart;
uniform float uFogEnd;
uniform vec3 uCamPos;

uniform int uLightCount;
uniform vec3 uLightPos[16];
uniform vec3 uLightColor[16];
uniform float uLightRadius[16];

out vec4 FragColor;

void main() {
    vec4 texel = texture(uTex, vUV);
    vec3 base = texel.rgb * vColor * uTint;

    vec3 N = normalize(vNormal);
    vec3 V = normalize(uCamPos - vWorldPos);

    vec3 hemi = mix(uAmbient * 0.78, uAmbient * 1.32, clamp(N.y * 0.5 + 0.5, 0.0, 1.0));
    float keyNdl = max(dot(N, uSunDir), 0.0);
    float fillNdl = max(dot(N, normalize(vec3(-uSunDir.x, 0.40, -uSunDir.z))), 0.0);
    vec3 lightAccum = hemi + uSunColor * (keyNdl * 0.88 + fillNdl * 0.26);

    for (int i = 0; i < 16; ++i) {
        if (i >= uLightCount) break;
        vec3 toL = uLightPos[i] - vWorldPos;
        float dist = length(toL);
        float rad = max(uLightRadius[i], 0.01);
        if (dist < rad) {
            float att = 1.0 - dist / rad;
            att = att * att;
            vec3 L = toL / max(dist, 0.0001);
            float ndl = clamp(dot(N, L) * 0.78 + 0.30, 0.16, 1.0);
            lightAccum += uLightColor[i] * (att * ndl);
        }
    }

    vec3 lit = base * lightAccum;
    vec3 emCol = base * (1.12 + uEmissive * 0.58);
    vec3 col = mix(lit, emCol, clamp(uEmissive, 0.0, 1.0));

    // Enemy High-Visibility & Energy Dome Fresnel Rim Glow
    if (uRimStrength > 0.001) {
        float fresnel = pow(1.0 - abs(dot(N, V)), 2.2);
        col += uRimColor * (fresnel * uRimStrength);
    }

    col = mix(col, vec3(1.25, 1.22, 1.15), clamp(uFlashWhite, 0.0, 1.0));

    if (uFogEnd > 0.0) {
        float dist = length(vWorldPos - uCamPos);
        float fogF = clamp((dist - uFogStart) / max(uFogEnd - uFogStart, 0.001), 0.0, 1.0);
        float resist = max(clamp(uEmissive * 0.65, 0.0, 0.65), clamp(uRimStrength * 0.32, 0.0, 0.55));
        fogF *= (1.0 - resist);
        col = mix(col, uFogColor, fogF);
    }

    FragColor = vec4(col, texel.a * uAlpha);
}
)GLSL";

const char* POST_VS = R"GLSL(
#version 330 core
out vec2 vUV;
void main() {
    vec2 p = vec2((gl_VertexID == 1) ? 3.0 : -1.0,
                  (gl_VertexID == 2) ? 3.0 : -1.0);
    vUV = p * 0.5 + 0.5;
    gl_Position = vec4(p, 0.0, 1.0);
}
)GLSL";

const char* POST_FS = R"GLSL(
#version 330 core
in vec2 vUV;

uniform sampler2D uSceneTex;
uniform vec2 uLowRes;
uniform float uTime;
uniform float uPs2Bloom;
uniform int uPs2ColorMode;
uniform float uHurtFlash;
uniform float uChronoFactor;
uniform float uBlinkFactor;
uniform float uQuadFactor;
uniform float uSlideFactor;
uniform int uLook;
uniform float uGamma;
uniform float uContrast;
uniform float uSaturation;
uniform int uScanlines;
uniform float uVignette;
uniform float uGrain;
uniform float uSharpen;
uniform float uChroma;
uniform float uOutline;
uniform float uPixels;

out vec4 FragColor;

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float bayer4x4(ivec2 p) {
    int idx = (p.y & 3) * 4 + (p.x & 3);
    const float m[16] = float[16](
         0.0,  8.0,  2.0, 10.0,
        12.0,  4.0, 14.0,  6.0,
         3.0, 11.0,  1.0,  9.0,
        15.0,  7.0, 13.0,  5.0
    );
    return (m[idx] / 16.0) - 0.5;
}

vec3 extractBloomSample(vec2 uv) {
    vec3 c = texture(uSceneTex, clamp(uv, vec2(0.001), vec2(0.999))).rgb;
    float peak = max(c.r, max(c.g, c.b));
    float lum  = dot(c, vec3(0.299, 0.587, 0.114));
    float br   = max(peak, lum);
    float w    = smoothstep(0.64, 1.18, br);
    return c * w;
}

void main() {
    vec2 uv = vUV;
    if (uPixels > 0.5) {
        // Retro pixels: chunky 3x3 blocks of the low-res frame
        vec2 blocks = max(uLowRes / 3.0, vec2(1.0));
        uv = (floor(uv * blocks) + 0.5) / blocks;
    }
    vec2 centered = uv - 0.5;
    float edgeDist = length(centered * vec2(1.15, 1.0));
    float edgeMask = smoothstep(0.26, 0.78, edgeDist);

    // Subtle radial pull during Phase Dash, Enemy Chrono Dome slow, or Power-Slide
    float warpAmt = uBlinkFactor * 0.045 + uChronoFactor * 0.020 + uSlideFactor * 0.016;
    vec2 sampleUV = clamp(uv - centered * warpAmt * edgeMask, vec2(0.001), vec2(0.999));

    // Chromatic edge split during Chrono / Dash / Hurt / Slide
    float ca = (uChronoFactor * 0.0060 + uBlinkFactor * 0.0050 + uHurtFlash * 0.0040 + uSlideFactor * 0.0018 + uChroma * 0.0032) * edgeMask;
    vec2 caDir = centered * ca;
    vec3 col;
    if (ca > 0.00015) {
        col.r = texture(uSceneTex, clamp(sampleUV + caDir, 0.001, 0.999)).r;
        col.g = texture(uSceneTex, sampleUV).g;
        col.b = texture(uSceneTex, clamp(sampleUV - caDir, 0.001, 0.999)).b;
    } else {
        col = texture(uSceneTex, sampleUV).rgb;
    }

    // Crisp multi-tap PS2-style glow / bloom pass over bright emissive highlights
    if (uPs2Bloom > 0.5) {
        vec2 px = 1.0 / max(uLowRes, vec2(1.0));
        vec3 bloom = extractBloomSample(sampleUV) * 0.16;

        vec2 r1 = px * 1.85;
        bloom += extractBloomSample(sampleUV + vec2( r1.x,  r1.y)) * 0.10;
        bloom += extractBloomSample(sampleUV + vec2(-r1.x,  r1.y)) * 0.10;
        bloom += extractBloomSample(sampleUV + vec2( r1.x, -r1.y)) * 0.10;
        bloom += extractBloomSample(sampleUV + vec2(-r1.x, -r1.y)) * 0.10;

        vec2 r2 = px * 4.2;
        vec2 r2d = r2 * 0.7071;
        bloom += extractBloomSample(sampleUV + vec2( r2.x,  0.0 )) * 0.042;
        bloom += extractBloomSample(sampleUV + vec2(-r2.x,  0.0 )) * 0.042;
        bloom += extractBloomSample(sampleUV + vec2( 0.0 ,  r2.y)) * 0.042;
        bloom += extractBloomSample(sampleUV + vec2( 0.0 , -r2.y)) * 0.042;
        bloom += extractBloomSample(sampleUV + vec2( r2d.x,  r2d.y)) * 0.038;
        bloom += extractBloomSample(sampleUV + vec2(-r2d.x,  r2d.y)) * 0.038;
        bloom += extractBloomSample(sampleUV + vec2( r2d.x, -r2d.y)) * 0.038;
        bloom += extractBloomSample(sampleUV + vec2(-r2d.x, -r2d.y)) * 0.038;

        vec2 r3 = px * 7.8;
        bloom += extractBloomSample(sampleUV + vec2( r3.x,  0.0 )) * 0.030;
        bloom += extractBloomSample(sampleUV + vec2(-r3.x,  0.0 )) * 0.030;
        bloom += extractBloomSample(sampleUV + vec2( 0.0 ,  r3.y)) * 0.030;
        bloom += extractBloomSample(sampleUV + vec2( 0.0 , -r3.y)) * 0.030;

        col += bloom * 0.56;
    }

    if (uSharpen > 0.5 || uOutline > 0.5) {
        vec2 px = 1.0 / max(uLowRes, vec2(1.0));
        vec3 n = texture(uSceneTex, clamp(sampleUV + vec2(0.0, px.y), 0.001, 0.999)).rgb;
        vec3 s = texture(uSceneTex, clamp(sampleUV - vec2(0.0, px.y), 0.001, 0.999)).rgb;
        vec3 e = texture(uSceneTex, clamp(sampleUV + vec2(px.x, 0.0), 0.001, 0.999)).rgb;
        vec3 w = texture(uSceneTex, clamp(sampleUV - vec2(px.x, 0.0), 0.001, 0.999)).rgb;
        vec3 c0 = texture(uSceneTex, sampleUV).rgb;
        if (uSharpen > 0.5) {
            col += (c0 * 4.0 - n - s - e - w) * 0.35;
        }
        if (uOutline > 0.5) {
            // Toon outlines: darken where brightness jumps between neighbours
            vec3 lw = vec3(0.299, 0.587, 0.114);
            float gx = dot(e, lw) - dot(w, lw);
            float gy = dot(n, lw) - dot(s, lw);
            float edge = smoothstep(0.10, 0.28, length(vec2(gx, gy)));
            col = mix(col, col * 0.18, edge * 0.85);
        }
    }

    col = col / (1.0 + max(col - vec3(0.88), vec3(0.0)) * 0.42);

    // Subtle violet Chrono Dome screen tint when inside enemy Chrono Field
    if (uChronoFactor > 0.001) {
        float lum = dot(col, vec3(0.299, 0.587, 0.114));
        vec3 chronoTint = mix(col, vec3(lum * 0.78, lum * 0.70, lum * 1.24), 0.28 * uChronoFactor);
        float pulse = 0.76 + 0.24 * sin(uTime * 9.0 + edgeDist * 14.0);
        col = chronoTint + vec3(0.36, 0.10, 0.68) * (edgeMask * uChronoFactor * 0.62 * pulse);
    }

    if (uBlinkFactor > 0.001) {
        col += vec3(0.08, 0.68, 0.92) * (edgeMask * uBlinkFactor * 0.75);
    }

    if (uSlideFactor > 0.001) {
        float streak = 0.65 + 0.35 * sin(atan(centered.y, centered.x) * 28.0 + uTime * 22.0);
        col += vec3(0.10, 0.72, 0.95) * (edgeMask * uSlideFactor * 0.28 * streak);
    }

    if (uQuadFactor > 0.001) {
        float shimmer = 0.7 + 0.3 * sin(uTime * 12.0 + uv.x * 16.0 + uv.y * 12.0);
        float border = smoothstep(0.42, 0.76, edgeDist);
        col += vec3(0.85, 0.62, 0.08) * (border * uQuadFactor * 0.45 * shimmer);
    }

    if (uHurtFlash > 0.001) {
        float hurtEdge = mix(0.22, 0.85, edgeMask);
        col = mix(col, vec3(0.95, 0.08, 0.06), clamp(uHurtFlash * hurtEdge * 0.72, 0.0, 0.75));
    }

    col = clamp(col, 0.0, 1.0);

    // PS2 Color Modes (F3): 0 = PS2 CLEAN, 1 = PS2 VIVID, 2 = PS2 CRT 480P
    if (uPs2ColorMode == 0) {
        float vig = 1.0 - smoothstep(0.54, 1.05, edgeDist) * 0.16;
        col *= vig;
    } else if (uPs2ColorMode == 1) {
        float lum = dot(col, vec3(0.299, 0.587, 0.114));
        col = mix(vec3(lum), col, 1.30);
        col = clamp((col - 0.5) * 1.12 + 0.52, 0.0, 1.0);
        float vig = 1.0 - smoothstep(0.52, 1.04, edgeDist) * 0.18;
        col *= vig;
    } else {
        ivec2 px = ivec2(floor(uv * uLowRes));
        float b = bayer4x4(px);
        col = floor(col * 48.0 + b * 0.85 + 0.5) / 48.0;
        float scan = sin(uv.y * 480.0 * 3.14159265 * 2.0);
        col *= 1.0 - 0.075 * (0.5 - 0.5 * scan);
        float vig = 1.0 - smoothstep(0.46, 0.98, edgeDist) * 0.28;
        col *= vig;
    }

    // ---- Effects tab: color look, brightness / contrast / saturation, scanlines, vignette, grain ----
    float lumA = dot(col, vec3(0.299, 0.587, 0.114));
    if (uLook == 1) {        // CINEMATIC: teal shadows, warm highlights
        col = mix(col, col * vec3(0.86, 1.02, 1.10), 1.0 - smoothstep(0.15, 0.6, lumA));
        col = mix(col, col * vec3(1.10, 1.00, 0.86), smoothstep(0.45, 0.95, lumA));
        col = clamp((col - 0.5) * 1.10 + 0.5, 0.0, 1.0);
    } else if (uLook == 2) { // NOIR
        col = vec3(clamp((lumA - 0.5) * 1.35 + 0.5, 0.0, 1.0));
    } else if (uLook == 3) { // SEPIA
        col = vec3(dot(col, vec3(0.393, 0.769, 0.189)), dot(col, vec3(0.349, 0.686, 0.168)), dot(col, vec3(0.272, 0.534, 0.131)));
    } else if (uLook == 4) { // NEON NIGHTS
        col = mix(vec3(lumA), col, 1.55);
        col *= vec3(1.04, 0.86, 1.18);
        col += vec3(0.10, 0.00, 0.14) * (1.0 - lumA);
    } else if (uLook == 5) { // RETRO GREEN (handheld)
        float q = floor(lumA * 4.0 + 0.5) / 4.0;
        col = mix(vec3(0.06, 0.14, 0.06), vec3(0.66, 0.86, 0.30), q);
    } else if (uLook == 6) { // SUNSET
        col *= vec3(1.16, 0.94, 0.76);
        col += vec3(0.06, 0.02, 0.0);
    } else if (uLook == 7) { // COLD STEEL
        col = mix(vec3(lumA), col, 0.55) * vec3(0.86, 0.96, 1.14);
    }
    float l2 = dot(col, vec3(0.299, 0.587, 0.114));
    col = mix(vec3(l2), col, uSaturation);
    col = (col - 0.5) * uContrast + 0.5;
    col = pow(clamp(col, 0.0, 1.0), vec3(1.0 / uGamma));
    if (uScanlines > 0) {
        float sl = 0.5 + 0.5 * sin(vUV.y * uLowRes.y * 3.14159265 * 2.0);
        col *= 1.0 - (uScanlines == 1 ? 0.10 : 0.24) * sl;
    }
    if (uVignette > 0.5) {
        col *= 1.0 - smoothstep(0.35, 0.95, edgeDist) * 0.45;
    }
    if (uGrain > 0.5) {
        float gr = hash12(floor(vUV * uLowRes * 1.5) + floor(uTime * 24.0) * 17.0) - 0.5;
        col += gr * 0.07;
    }

    FragColor = vec4(clamp(col, 0.0, 1.0), 1.0);
}
)GLSL";

const char* HUD_VS = R"GLSL(
#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec4 aColor;

uniform mat4 uOrtho;

out vec2 vUV;
out vec4 vColor;

void main() {
    vUV = aUV;
    vColor = aColor;
    gl_Position = uOrtho * vec4(aPos, 0.0, 1.0);
}
)GLSL";

const char* HUD_FS = R"GLSL(
#version 330 core
in vec2 vUV;
in vec4 vColor;

uniform sampler2D uTex;

out vec4 FragColor;

void main() {
    vec4 t = texture(uTex, vUV);
    FragColor = t * vColor;
}
)GLSL";

// ============================================================================
// Shader Compilation Utilities
// ============================================================================

GLuint compileShader(GLenum type, const char* src, const char* label) {
    GLuint sh = rfgl::glCreateShader(type);
    rfgl::glShaderSource(sh, 1, &src, nullptr);
    rfgl::glCompileShader(sh);
    GLint ok = 0;
    rfgl::glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        GLsizei len = 0;
        rfgl::glGetShaderInfoLog(sh, sizeof(log) - 1, &len, log);
        log[len] = '\0';
        std::fprintf(stderr, "[Renderer] Shader compile error (%s): %s\n", label, log);
        rfgl::glDeleteShader(sh);
        return 0;
    }
    return sh;
}

GLuint linkProgram(const char* vsSrc, const char* fsSrc, const char* label) {
    GLuint vs = compileShader(GL_VERTEX_SHADER, vsSrc, label);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, fsSrc, label);
    if (!vs || !fs) {
        if (vs) rfgl::glDeleteShader(vs);
        if (fs) rfgl::glDeleteShader(fs);
        return 0;
    }
    GLuint prog = rfgl::glCreateProgram();
    rfgl::glAttachShader(prog, vs);
    rfgl::glAttachShader(prog, fs);
    rfgl::glLinkProgram(prog);
    rfgl::glDeleteShader(vs);
    rfgl::glDeleteShader(fs);

    GLint ok = 0;
    rfgl::glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        GLsizei len = 0;
        rfgl::glGetProgramInfoLog(prog, sizeof(log) - 1, &len, log);
        log[len] = '\0';
        std::fprintf(stderr, "[Renderer] Program link error (%s): %s\n", label, log);
        rfgl::glDeleteProgram(prog);
        return 0;
    }
    return prog;
}

// ============================================================================
// Geometry Builders
// ============================================================================

void pushQuad(std::vector<WorldVertex>& out,
              const Vec3& p0, const Vec3& p1, const Vec3& p2, const Vec3& p3,
              const Vec3& n,
              const Vec2& uv0, const Vec2& uv1, const Vec2& uv2, const Vec2& uv3,
              const Vec3& col) {
    WorldVertex v0{p0.x, p0.y, p0.z, n.x, n.y, n.z, uv0.x, uv0.y, col.x, col.y, col.z};
    WorldVertex v1{p1.x, p1.y, p1.z, n.x, n.y, n.z, uv1.x, uv1.y, col.x, col.y, col.z};
    WorldVertex v2{p2.x, p2.y, p2.z, n.x, n.y, n.z, uv2.x, uv2.y, col.x, col.y, col.z};
    WorldVertex v3{p3.x, p3.y, p3.z, n.x, n.y, n.z, uv3.x, uv3.y, col.x, col.y, col.z};
    out.push_back(v0); out.push_back(v1); out.push_back(v2);
    out.push_back(v0); out.push_back(v2); out.push_back(v3);
}

void pushTri(std::vector<WorldVertex>& out,
             const Vec3& p0, const Vec3& p1, const Vec3& p2,
             const Vec2& uv0, const Vec2& uv1, const Vec2& uv2,
             const Vec3& col) {
    Vec3 n = normalize(cross(p1 - p0, p2 - p0));
    out.push_back({p0.x, p0.y, p0.z, n.x, n.y, n.z, uv0.x, uv0.y, col.x, col.y, col.z});
    out.push_back({p1.x, p1.y, p1.z, n.x, n.y, n.z, uv1.x, uv1.y, col.x, col.y, col.z});
    out.push_back({p2.x, p2.y, p2.z, n.x, n.y, n.z, uv2.x, uv2.y, col.x, col.y, col.z});
}

void buildUnitCube(std::vector<WorldVertex>& out) {
    const float h = 0.5f;
    const Vec3 w{1.0f, 1.0f, 1.0f};
    const Vec2 u00{0.0f, 0.0f}, u10{1.0f, 0.0f}, u11{1.0f, 1.0f}, u01{0.0f, 1.0f};
    pushQuad(out, {-h, h, -h}, {-h, h, h}, {h, h, h}, {h, h, -h}, {0, 1, 0}, u00, u01, u11, u10, w);
    pushQuad(out, {-h, -h, h}, {-h, -h, -h}, {h, -h, -h}, {h, -h, h}, {0, -1, 0}, u00, u01, u11, u10, w * 0.85f);
    pushQuad(out, {-h, -h, h}, {h, -h, h}, {h, h, h}, {-h, h, h}, {0, 0, 1}, u01, u11, u10, u00, w * 0.94f);
    pushQuad(out, {h, -h, -h}, {-h, -h, -h}, {-h, h, -h}, {h, h, -h}, {0, 0, -1}, u01, u11, u10, u00, w * 0.94f);
    pushQuad(out, {h, -h, h}, {h, -h, -h}, {h, h, -h}, {h, h, h}, {1, 0, 0}, u01, u11, u10, u00, w * 0.90f);
    pushQuad(out, {-h, -h, -h}, {-h, -h, h}, {-h, h, h}, {-h, h, -h}, {-1, 0, 0}, u01, u11, u10, u00, w * 0.90f);
}

void buildOctahedron(std::vector<WorldVertex>& out) {
    const Vec3 top{0.0f, 0.5f, 0.0f};
    const Vec3 bot{0.0f, -0.5f, 0.0f};
    const Vec3 ring[4] = {
        {0.5f, 0.0f, 0.0f},
        {0.0f, 0.0f, -0.5f},
        {-0.5f, 0.0f, 0.0f},
        {0.0f, 0.0f, 0.5f}
    };
    const Vec2 uvT{0.5f, 0.0f}, uvL{0.0f, 1.0f}, uvR{1.0f, 1.0f};
    for (int i = 0; i < 4; ++i) {
        const Vec3& a = ring[i];
        const Vec3& b = ring[(i + 1) & 3];
        pushTri(out, top, a, b, uvT, uvL, uvR, {1.0f, 1.0f, 1.0f});
        pushTri(out, bot, b, a, uvT, uvL, uvR, {0.82f, 0.82f, 0.82f});
    }
}

void buildHexPrism(std::vector<WorldVertex>& out) {
    constexpr int N = 6;
    const float r = 0.5f;
    const float hy = 0.5f;
    Vec3 topRing[N], botRing[N];
    for (int i = 0; i < N; ++i) {
        float a = (static_cast<float>(i) / N) * TWO_PI;
        float x = std::cos(a) * r;
        float z = std::sin(a) * r;
        topRing[i] = {x, hy, z};
        botRing[i] = {x, -hy, z};
    }
    const Vec3 cTop{0.0f, hy, 0.0f}, cBot{0.0f, -hy, 0.0f};
    for (int i = 0; i < N; ++i) {
        int j = (i + 1) % N;
        pushTri(out, cTop, topRing[j], topRing[i], {0.5f, 0.5f}, {1.0f, 0.0f}, {0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
        pushTri(out, cBot, botRing[i], botRing[j], {0.5f, 0.5f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {0.82f, 0.82f, 0.82f});
        Vec3 n = normalize(cross(botRing[j] - botRing[i], topRing[i] - botRing[i]));
        float u0 = static_cast<float>(i) / N;
        float u1 = static_cast<float>(i + 1) / N;
        pushQuad(out, botRing[i], botRing[j], topRing[j], topRing[i], n,
                 {u0, 1.0f}, {u1, 1.0f}, {u1, 0.0f}, {u0, 0.0f}, {0.92f, 0.92f, 0.92f});
    }
}

void buildRingMesh(std::vector<WorldVertex>& out, float innerR, float outerR, int segs) {
    for (int i = 0; i < segs; ++i) {
        float a0 = (static_cast<float>(i) / segs) * TWO_PI;
        float a1 = (static_cast<float>(i + 1) / segs) * TWO_PI;
        float c0 = std::cos(a0), s0 = std::sin(a0);
        float c1 = std::cos(a1), s1 = std::sin(a1);
        Vec3 i0{c0 * innerR, 0.0f, s0 * innerR};
        Vec3 o0{c0 * outerR, 0.0f, s0 * outerR};
        Vec3 o1{c1 * outerR, 0.0f, s1 * outerR};
        Vec3 i1{c1 * innerR, 0.0f, s1 * innerR};
        float u0 = static_cast<float>(i) / segs;
        float u1 = static_cast<float>(i + 1) / segs;
        pushQuad(out, i0, o0, o1, i1, {0, 1, 0}, {u0, 0}, {u0, 1}, {u1, 1}, {u1, 0}, {1, 1, 1});
        pushQuad(out, i1, o1, o0, i0, {0, -1, 0}, {u1, 0}, {u1, 1}, {u0, 1}, {u0, 0}, {1, 1, 1});
    }
}

// Smooth low-poly PS2 sphere (radius 1.0) for Aegis Shield bubbles & Chrono Domes
void buildSphereMesh(std::vector<WorldVertex>& out, int slices, int stacks) {
    for (int st = 0; st < stacks; ++st) {
        float v0 = static_cast<float>(st) / static_cast<float>(stacks);
        float v1 = static_cast<float>(st + 1) / static_cast<float>(stacks);
        float phi0 = (v0 - 0.5f) * PI;
        float phi1 = (v1 - 0.5f) * PI;
        float y0 = std::sin(phi0), r0 = std::cos(phi0);
        float y1 = std::sin(phi1), r1 = std::cos(phi1);

        for (int sl = 0; sl < slices; ++sl) {
            float u0 = static_cast<float>(sl) / static_cast<float>(slices);
            float u1 = static_cast<float>(sl + 1) / static_cast<float>(slices);
            float th0 = u0 * TWO_PI;
            float th1 = u1 * TWO_PI;

            Vec3 p00{std::cos(th0) * r0, y0, std::sin(th0) * r0};
            Vec3 p10{std::cos(th1) * r0, y0, std::sin(th1) * r0};
            Vec3 p11{std::cos(th1) * r1, y1, std::sin(th1) * r1};
            Vec3 p01{std::cos(th0) * r1, y1, std::sin(th0) * r1};

            // Subtle faceted hex-energy shading variation across rings
            float bandShade = ((st + sl) % 2 == 0) ? 1.0f : 0.86f;
            Vec3 col{bandShade, bandShade, bandShade};

            auto pushV = [&](const Vec3& p, float u, float v) {
                Vec3 n = normalize(p);
                out.push_back({p.x, p.y, p.z, n.x, n.y, n.z, u, v, col.x, col.y, col.z});
            };
            pushV(p00, u0, v0); pushV(p10, u1, v0); pushV(p11, u1, v1);
            pushV(p00, u0, v0); pushV(p11, u1, v1); pushV(p01, u0, v1);
        }
    }
}

// Per-map atmospheric PS2 Skybox using map.skyHorizonColor & map.skyZenithColor!
void buildMapSkyboxMesh(std::vector<WorldVertex>& out,
                        MapId mapId,
                        bool openSky,
                        const Vec3& skyHorizonColor,
                        const Vec3& skyZenithColor) {
    const float R = 110.0f;
    const Vec3 topCol = skyZenithColor;
    const Vec3 horCol = skyHorizonColor;
    const Vec3 botCol = skyHorizonColor * 0.42f + skyZenithColor * 0.18f;

    auto pushSkyFace = [&](const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d,
                           const Vec3& ca, const Vec3& cb, const Vec3& cc, const Vec3& cd) {
        Vec3 n = normalize(cross(b - a, c - a));
        out.push_back({a.x, a.y, a.z, n.x, n.y, n.z, 0, 0, ca.x, ca.y, ca.z});
        out.push_back({b.x, b.y, b.z, n.x, n.y, n.z, 1, 0, cb.x, cb.y, cb.z});
        out.push_back({c.x, c.y, c.z, n.x, n.y, n.z, 1, 1, cc.x, cc.y, cc.z});
        out.push_back({a.x, a.y, a.z, n.x, n.y, n.z, 0, 0, ca.x, ca.y, ca.z});
        out.push_back({c.x, c.y, c.z, n.x, n.y, n.z, 1, 1, cc.x, cc.y, cc.z});
        out.push_back({d.x, d.y, d.z, n.x, n.y, n.z, 0, 1, cd.x, cd.y, cd.z});
    };

    pushSkyFace({-R,  R, -R}, { R,  R, -R}, { R,  R,  R}, {-R,  R,  R}, topCol, topCol, topCol, topCol);
    pushSkyFace({-R, -R,  R}, { R, -R,  R}, { R, -R, -R}, {-R, -R, -R}, botCol, botCol, botCol, botCol);
    pushSkyFace({-R, -R, -R}, { R, -R, -R}, { R,  R, -R}, {-R,  R, -R}, horCol, horCol, topCol, topCol);
    pushSkyFace({ R, -R,  R}, {-R, -R,  R}, {-R,  R,  R}, { R,  R,  R}, horCol, horCol, topCol, topCol);
    pushSkyFace({ R, -R, -R}, { R, -R,  R}, { R,  R,  R}, { R,  R, -R}, horCol, horCol, topCol, topCol);
    pushSkyFace({-R, -R,  R}, {-R, -R, -R}, {-R,  R, -R}, {-R,  R,  R}, horCol, horCol, topCol, topCol);

    // Horizon atmospheric glow band wrapping all 4 cardinal walls
    const float bandY0 = -16.0f, bandY1 = 18.0f;
    const Vec3 glowH = horCol * 1.28f;
    const Vec3 fadeTop = lerp(horCol, topCol, 0.45f);
    pushSkyFace({-R + 1, bandY0, -R + 1}, { R - 1, bandY0, -R + 1}, { R - 1, bandY1, -R + 1}, {-R + 1, bandY1, -R + 1}, glowH, glowH, fadeTop, fadeTop);
    pushSkyFace({ R - 1, bandY0,  R - 1}, {-R + 1, bandY0,  R - 1}, {-R + 1, bandY1,  R - 1}, { R - 1, bandY1,  R - 1}, glowH, glowH, fadeTop, fadeTop);
    pushSkyFace({ R - 1, bandY0, -R + 1}, { R - 1, bandY0,  R - 1}, { R - 1, bandY1,  R - 1}, { R - 1, bandY1, -R + 1}, glowH, glowH, fadeTop, fadeTop);
    pushSkyFace({-R + 1, bandY0,  R - 1}, {-R + 1, bandY0, -R + 1}, {-R + 1, bandY1, -R + 1}, {-R + 1, bandY1,  R - 1}, glowH, glowH, fadeTop, fadeTop);

    // Distant map-themed silhouettes / monoliths / cranes / obelisks
    const int pillarCount = openSky ? 24 : 18;
    for (int i = 0; i < pillarCount; ++i) {
        float ang = (static_cast<float>(i) / static_cast<float>(pillarCount)) * TWO_PI + 0.13f;
        float dist = openSky ? (64.0f + ((i % 4) * 7.5f)) : (66.0f + ((i % 3) * 8.0f));
        float w = (mapId == MapId::NeonDockyard ? 3.2f : (openSky ? 2.5f : 2.9f)) + (i % 4) * 1.05f;
        float h = (openSky ? 36.0f : 26.0f) + (i % 5) * 9.5f;
        float yBase = openSky ? (-28.0f + (i % 3) * 8.0f) : -12.0f;
        Vec3 dir{std::cos(ang), 0.0f, std::sin(ang)};
        Vec3 side{-dir.z, 0.0f, dir.x};
        Vec3 center = dir * dist;

        Vec3 p0 = center - side * w + Vec3{0, yBase, 0};
        Vec3 p1 = center + side * w + Vec3{0, yBase, 0};
        Vec3 p2 = center + side * w + Vec3{0, yBase + h, 0};
        Vec3 p3 = center - side * w + Vec3{0, yBase + h, 0};

        Vec3 mCol = lerp(skyZenithColor * 0.45f, skyHorizonColor * 0.32f, (i % 2 == 0) ? 0.35f : 0.75f);
        pushQuad(out, p1, p0, p3, p2, -dir, {0, 0}, {1, 0}, {1, 1}, {0, 1}, mCol);

        // Signature beacon strips per map!
        Vec3 bCol;
        if (mapId == MapId::ObsidianTemple) {
            bCol = (i % 3 == 0) ? Vec3{1.00f, 0.56f, 0.12f}
                 : (i % 3 == 1) ? Vec3{0.96f, 0.22f, 0.10f}
                                : Vec3{1.00f, 0.80f, 0.26f};
        } else if (mapId == MapId::CrucibleDuel) {
            bCol = (i % 2 == 0) ? Vec3{1.00f, 0.32f, 0.08f} : Vec3{1.00f, 0.68f, 0.16f};
        } else if (mapId == MapId::SolarCanyon) {
            // Sunlit desert terracotta mesa ridges (warm sandstone highlight, no neon strips)
            bCol = (i % 2 == 0) ? Vec3{0.86f, 0.54f, 0.30f} : Vec3{0.76f, 0.44f, 0.24f};
        } else if (mapId == MapId::NeonDockyard) {
            bCol = (i % 3 == 0) ? Vec3{0.12f, 0.96f, 0.88f}
                 : (i % 3 == 1) ? Vec3{1.00f, 0.52f, 0.14f}
                                : Vec3{0.96f, 0.22f, 0.86f};
        } else if (mapId == MapId::Skyline) {
            bCol = (i % 3 == 0) ? Vec3{0.20f, 0.92f, 1.00f}
                 : (i % 3 == 1) ? Vec3{0.92f, 0.28f, 0.88f}
                                : Vec3{1.00f, 0.74f, 0.22f};
        } else if (mapId == MapId::CryoLab) {
            bCol = (i % 2 == 0) ? Vec3{0.22f, 0.92f, 1.00f} : Vec3{0.58f, 0.42f, 1.00f};
        } else if (mapId == MapId::TwinBastions) {
            // Facing-Worlds inspired twin space-fortress RED vs BLUE horizon beacons!
            bCol = (dir.z < 0.0f) ? Vec3{1.00f, 0.24f, 0.26f} : Vec3{0.20f, 0.68f, 1.00f};
        } else if (mapId == MapId::ReactorRiftCTF) {
            bCol = (dir.z < 0.0f) ? Vec3{1.00f, 0.30f, 0.22f} : Vec3{0.18f, 0.85f, 1.00f};
        } else {
            bCol = (i % 3 == 0) ? Vec3{1.00f, 0.38f, 0.12f}
                 : (i % 3 == 1) ? Vec3{0.18f, 0.78f, 0.98f}
                                : Vec3{0.96f, 0.65f, 0.18f};
        }

        if (mapId == MapId::SolarCanyon) {
            // Flat-topped sunlit mesa cap along distant desert canyon horizon
            Vec3 cap0 = center - side * (w * 1.15f) + Vec3{0, yBase + h * 0.82f, 0} - dir * 0.20f;
            Vec3 cap1 = center + side * (w * 1.15f) + Vec3{0, yBase + h * 0.82f, 0} - dir * 0.20f;
            Vec3 cap2 = center + side * (w * 0.95f) + Vec3{0, yBase + h * 1.02f, 0} - dir * 0.20f;
            Vec3 cap3 = center - side * (w * 0.95f) + Vec3{0, yBase + h * 1.02f, 0} - dir * 0.20f;
            pushQuad(out, cap1, cap0, cap3, cap2, -dir, {0, 0}, {1, 0}, {1, 1}, {0, 1}, bCol);
        } else {
            float bw = (mapId == MapId::NeonDockyard || mapId == MapId::CrucibleDuel) ? 0.46f : 0.30f;
            Vec3 q0 = center - side * bw + Vec3{0, yBase + h * 0.28f, 0} - dir * 0.24f;
            Vec3 q1 = center + side * bw + Vec3{0, yBase + h * 0.28f, 0} - dir * 0.24f;
            Vec3 q2 = center + side * bw + Vec3{0, yBase + h * 0.95f, 0} - dir * 0.24f;
            Vec3 q3 = center - side * bw + Vec3{0, yBase + h * 0.95f, 0} - dir * 0.24f;
            pushQuad(out, q1, q0, q3, q2, -dir, {0, 0}, {1, 0}, {1, 1}, {0, 1}, bCol);
        }

        // Neon Dockyard: distant horizontal gantry crane arms!
        if (mapId == MapId::NeonDockyard && (i % 3 == 0)) {
            Vec3 armC = center + Vec3{0, yBase + h * 0.88f, 0};
            Vec3 a0 = armC - side * (w * 3.2f) + Vec3{0, -0.7f, 0};
            Vec3 a1 = armC + side * (w * 3.2f) + Vec3{0, -0.7f, 0};
            Vec3 a2 = armC + side * (w * 3.2f) + Vec3{0,  0.7f, 0};
            Vec3 a3 = armC - side * (w * 3.2f) + Vec3{0,  0.7f, 0};
            pushQuad(out, a1, a0, a3, a2, -dir, {0, 0}, {1, 0}, {1, 1}, {0, 1}, mCol * 1.15f);
            // Blinking harbor crane warning lights
            Vec3 tip = armC + side * (w * 3.0f) - dir * 0.3f;
            pushQuad(out, tip + Vec3{-0.5f,-0.5f,0}, tip + Vec3{0.5f,-0.5f,0}, tip + Vec3{0.5f,0.5f,0}, tip + Vec3{-0.5f,0.5f,0},
                     -dir, {0,0},{1,0},{1,1},{0,1}, {1.0f, 0.35f, 0.14f});
        }
    }

    // Skyline Citadel & Twin Bastions CTF: dramatic tilted neon cosmic orbital ring overhead!
    if (mapId == MapId::Skyline || mapId == MapId::TwinBastions) {
        constexpr int SEGS = 36;
        const float ringR0 = 68.0f;
        const float ringR1 = 73.0f;
        Mat4 tilt = Mat4::translate({0.0f, 24.0f, 0.0f}) * Mat4::rotateZ(0.36f) * Mat4::rotateX(0.24f);
        auto xform = [&](const Vec3& p) -> Vec3 {
            return {
                tilt.m[0]*p.x + tilt.m[4]*p.y + tilt.m[8]*p.z  + tilt.m[12],
                tilt.m[1]*p.x + tilt.m[5]*p.y + tilt.m[9]*p.z  + tilt.m[13],
                tilt.m[2]*p.x + tilt.m[6]*p.y + tilt.m[10]*p.z + tilt.m[14]
            };
        };
        for (int i = 0; i < SEGS; ++i) {
            float a0 = (static_cast<float>(i) / SEGS) * TWO_PI;
            float a1 = (static_cast<float>(i + 1) / SEGS) * TWO_PI;
            Vec3 p0 = xform({std::cos(a0) * ringR0, 0.0f, std::sin(a0) * ringR0});
            Vec3 p1 = xform({std::cos(a0) * ringR1, 0.0f, std::sin(a0) * ringR1});
            Vec3 p2 = xform({std::cos(a1) * ringR1, 0.0f, std::sin(a1) * ringR1});
            Vec3 p3 = xform({std::cos(a1) * ringR0, 0.0f, std::sin(a1) * ringR0});
            Vec3 rc = (mapId == MapId::TwinBastions)
                    ? ((std::sin(a0) < 0.0f) ? Vec3{1.0f, 0.25f, 0.30f} : Vec3{0.20f, 0.72f, 1.0f})
                    : ((i % 2 == 0) ? Vec3{0.25f, 0.88f, 1.0f} : Vec3{0.78f, 0.32f, 1.0f});
            pushQuad(out, p0, p1, p2, p3, {0, -1, 0}, {0, 0}, {1, 0}, {1, 1}, {0, 1}, rc * 0.80f);
        }
    }

    // Obsidian Temple: blazing crimson-gold blood eclipse disc high in the amber sky!
    if (mapId == MapId::ObsidianTemple) {
        Vec3 sunCenter = normalize({-0.55f, 0.44f, -0.71f}) * 92.0f;
        Vec3 toOrig = normalize(-sunCenter);
        Vec3 rgt = normalize(cross(toOrig, {0.0f, 1.0f, 0.0f}));
        Vec3 up  = normalize(cross(rgt, toOrig));
        constexpr int SEGS = 24;
        for (int i = 0; i < SEGS; ++i) {
            float a0 = (static_cast<float>(i) / SEGS) * TWO_PI;
            float a1 = (static_cast<float>(i + 1) / SEGS) * TWO_PI;
            // Outer amber corona ring
            Vec3 i0 = sunCenter + (rgt * std::cos(a0) + up * std::sin(a0)) * 7.5f;
            Vec3 o0 = sunCenter + (rgt * std::cos(a0) + up * std::sin(a0)) * 12.8f;
            Vec3 o1 = sunCenter + (rgt * std::cos(a1) + up * std::sin(a1)) * 12.8f;
            Vec3 i1 = sunCenter + (rgt * std::cos(a1) + up * std::sin(a1)) * 7.5f;
            pushQuad(out, i0, o0, o1, i1, toOrig, {0,0},{1,0},{1,1},{0,1}, {1.0f, 0.52f, 0.12f});
            // Dark blood-eclipse core disc
            Vec3 c0 = sunCenter + (rgt * std::cos(a0) + up * std::sin(a0)) * 7.4f;
            Vec3 c1 = sunCenter + (rgt * std::cos(a1) + up * std::sin(a1)) * 7.4f;
            pushTri(out, sunCenter, c0, c1, {0.5f,0.5f},{1,0},{0,1}, {0.22f, 0.04f, 0.03f});
        }
    }

    // Crucible Duel: blazing molten colosseum halo ring overhead!
    if (mapId == MapId::CrucibleDuel) {
        constexpr int SEGS = 32;
        const float ringR0 = 56.0f, ringR1 = 62.0f;
        for (int i = 0; i < SEGS; ++i) {
            float a0 = (static_cast<float>(i) / SEGS) * TWO_PI;
            float a1 = (static_cast<float>(i + 1) / SEGS) * TWO_PI;
            Vec3 p0{std::cos(a0) * ringR0, 28.0f, std::sin(a0) * ringR0};
            Vec3 p1{std::cos(a0) * ringR1, 28.0f, std::sin(a0) * ringR1};
            Vec3 p2{std::cos(a1) * ringR1, 28.0f, std::sin(a1) * ringR1};
            Vec3 p3{std::cos(a1) * ringR0, 28.0f, std::sin(a1) * ringR0};
            Vec3 rc = (i % 2 == 0) ? Vec3{1.00f, 0.34f, 0.08f} : Vec3{1.00f, 0.62f, 0.14f};
            pushQuad(out, p0, p1, p2, p3, {0, -1, 0}, {0, 0}, {1, 0}, {1, 1}, {0, 1}, rc * 0.92f);
        }
    }

    // Solar Canyon: bright golden desert Sun Disc & warm solar corona high in the sunlit sky!
    if (mapId == MapId::SolarCanyon) {
        Vec3 sunCenter = normalize({0.58f, 0.54f, -0.42f}) * 94.0f;
        Vec3 toOrig = normalize(-sunCenter);
        Vec3 rgt = normalize(cross(toOrig, {0.0f, 1.0f, 0.0f}));
        Vec3 up  = normalize(cross(rgt, toOrig));
        constexpr int SEGS = 28;
        for (int i = 0; i < SEGS; ++i) {
            float a0 = (static_cast<float>(i) / SEGS) * TWO_PI;
            float a1 = (static_cast<float>(i + 1) / SEGS) * TWO_PI;
            // Soft outer warm halo
            Vec3 m0 = sunCenter + (rgt * std::cos(a0) + up * std::sin(a0)) * 9.0f;
            Vec3 o0 = sunCenter + (rgt * std::cos(a0) + up * std::sin(a0)) * 18.5f;
            Vec3 o1 = sunCenter + (rgt * std::cos(a1) + up * std::sin(a1)) * 18.5f;
            Vec3 m1 = sunCenter + (rgt * std::cos(a1) + up * std::sin(a1)) * 9.0f;
            pushQuad(out, m0, o0, o1, m1, toOrig, {0,0},{1,0},{1,1},{0,1}, {1.00f, 0.88f, 0.56f});
            // Blazing bright sun core disc
            Vec3 c0 = sunCenter + (rgt * std::cos(a0) + up * std::sin(a0)) * 9.1f;
            Vec3 c1 = sunCenter + (rgt * std::cos(a1) + up * std::sin(a1)) * 9.1f;
            pushTri(out, sunCenter, c0, c1, {0.5f,0.5f},{1,0},{0,1}, {1.25f, 1.18f, 0.92f});
        }
    }

    // Crisp starfield / ember particles across the sky dome (Solar Canyon has warm desert dust/clouds instead!)
    uint32_t s = 0x51A7F099u ^ (static_cast<uint32_t>(mapId) * 0x9E3779B9u);
    auto rnd = [&]() -> float {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        return static_cast<float>(s & 0xFFFFu) / 65536.0f;
    };
    const int starCount = (mapId == MapId::GlacierOutpost) ? 0 // broad daylight
                        : (mapId == MapId::SolarCanyon) ? 38 : (openSky ? 240 : 140);
    for (int i = 0; i < starCount; ++i) {
        float theta = rnd() * TWO_PI;
        float phi = (mapId == MapId::SolarCanyon) ? (0.14f + rnd() * 0.55f)
                  : openSky ? (-0.75f + rnd() * 2.18f)
                            : (0.16f + rnd() * 1.28f);
        Vec3 d{std::cos(theta) * std::cos(phi), std::sin(phi), std::sin(theta) * std::cos(phi)};
        Vec3 pos = d * 90.0f;
        Vec3 right = normalize(cross(d, {0.0f, 1.0f, 0.0f}));
        if (lengthSq(right) < 0.01f) right = {1.0f, 0.0f, 0.0f};
        Vec3 up = normalize(cross(right, d));
        float sz = (mapId == MapId::SolarCanyon) ? (2.2f + rnd() * 3.8f)
                 : ((openSky ? 0.26f : 0.22f) + rnd() * 0.42f);
        float br = (openSky ? 0.72f : 0.58f) + rnd() * 0.44f;

        Vec3 col;
        if (mapId == MapId::SolarCanyon) {
            // Soft sunlit high desert cirrus wisps!
            float w = sz * 2.8f;
            float h = sz * 0.55f;
            Vec3 cloudCol = lerp({0.98f, 0.90f, 0.76f}, {1.0f, 0.96f, 0.88f}, rnd());
            pushQuad(out,
                     pos - right * w - up * h,
                     pos + right * w - up * h,
                     pos + right * w + up * h,
                     pos - right * w + up * h,
                     -d, {0, 0}, {1, 0}, {1, 1}, {0, 1}, cloudCol);
            continue;
        } else if (mapId == MapId::CrucibleDuel || mapId == MapId::TitanForge) {
            col = (i % 2 == 0) ? Vec3{1.0f, 0.42f, 0.12f} * br : Vec3{1.0f, 0.72f, 0.25f} * br;
        } else if (mapId == MapId::ObsidianTemple) {
            col = (i % 3 == 0) ? Vec3{1.0f, 0.68f, 0.28f} * br : Vec3{1.0f, 0.88f, 0.72f} * br;
        } else if (mapId == MapId::NeonDockyard) {
            col = (i % 4 == 0) ? Vec3{0.35f, 1.0f, 0.94f} * br : Vec3{0.88f, 0.94f, 1.0f} * br;
        } else {
            col = (i % 5 == 0) ? Vec3{0.58f, 0.92f, 1.0f} * br
                : (i % 7 == 0) ? Vec3{1.0f, 0.72f, 0.90f} * br
                : (i % 9 == 0) ? Vec3{1.0f, 0.85f, 0.55f} * br
                               : Vec3{0.92f, 0.94f, 1.0f} * br;
        }
        pushQuad(out,
                 pos - right * sz - up * sz,
                 pos + right * sz - up * sz,
                 pos + right * sz + up * sz,
                 pos - right * sz + up * sz,
                 -d, {0, 0}, {1, 0}, {1, 1}, {0, 1}, col);
    }
}

Mat4 basisFromNormal(const Vec3& pos, const Vec3& normal, float scale) {
    Vec3 up = normalize(normal);
    Vec3 ref = (std::fabs(up.y) < 0.92f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    Vec3 right = normalize(cross(ref, up));
    Vec3 fwd = cross(up, right);
    Mat4 m = Mat4::identity();
    m.m[0] = right.x * scale; m.m[1] = right.y * scale; m.m[2]  = right.z * scale;
    m.m[4] = up.x * scale;    m.m[5] = up.y * scale;    m.m[6]  = up.z * scale;
    m.m[8] = fwd.x * scale;   m.m[9] = fwd.y * scale;   m.m[10] = fwd.z * scale;
    m.m[12] = pos.x;          m.m[13] = pos.y;          m.m[14] = pos.z;
    return m;
}

Mat4 orientAlongDir(const Vec3& pos, const Vec3& dir) {
    Vec3 f = normalize(dir);
    Vec3 ref = (std::fabs(f.y) < 0.92f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    Vec3 r = normalize(cross(f, ref));
    Vec3 u = cross(r, f);
    Mat4 m = Mat4::identity();
    m.m[0] = r.x;  m.m[1] = r.y;  m.m[2]  = r.z;
    m.m[4] = u.x;  m.m[5] = u.y;  m.m[6]  = u.z;
    m.m[8] = -f.x; m.m[9] = -f.y; m.m[10] = -f.z;
    m.m[12] = pos.x; m.m[13] = pos.y; m.m[14] = pos.z;
    return m;
}

bool projectToScreen(const Vec3& wp, const Mat4& vp, float W, float H, Vec2& outScreen, float& outDist) {
    float cx = vp.m[0] * wp.x + vp.m[4] * wp.y + vp.m[8]  * wp.z + vp.m[12];
    float cy = vp.m[1] * wp.x + vp.m[5] * wp.y + vp.m[9]  * wp.z + vp.m[13];
    float cw = vp.m[3] * wp.x + vp.m[7] * wp.y + vp.m[11] * wp.z + vp.m[15];
    if (cw <= 0.15f) return false;
    float ndcX = cx / cw;
    float ndcY = cy / cw;
    if (ndcX < -1.06f || ndcX > 1.06f || ndcY < -1.06f || ndcY > 1.06f) return false;
    outScreen.x = (ndcX * 0.5f + 0.5f) * W;
    outScreen.y = (0.5f - ndcY * 0.5f) * H;
    outDist = cw;
    return true;
}

// Strongest anisotropic filtering to use, 1 if the driver has none (keeps floors sharp at a flat angle)
float maxAnisotropy() {
    static const float value = [] {
        while (glGetError() != GL_NO_ERROR) {}
        GLfloat most = 1.0f;
        glGetFloatv(0x84FF /* GL_MAX_TEXTURE_MAX_ANISOTROPY */, &most);
        return glGetError() == GL_NO_ERROR ? clampf(most, 1.0f, 8.0f) : 1.0f;
    }();
    return value;
}

// Filtering of the bound world texture. Far away the smaller mipmaps are used, otherwise large floors shimmer.
void setWorldTextureFilter(bool bilinear) {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, bilinear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, bilinear ? GL_LINEAR : GL_NEAREST);
    if (maxAnisotropy() > 1.0f) {
        glTexParameterf(GL_TEXTURE_2D, 0x84FE /* GL_TEXTURE_MAX_ANISOTROPY */, bilinear ? maxAnisotropy() : 1.0f);
    }
}

GLuint uploadRGBATexture(const TextureImage& img, bool clampEdge, bool bilinear) {
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img.width, img.height, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
    GLint filt = bilinear ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filt);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filt);
    GLint wrap = clampEdge ? GL_CLAMP_TO_EDGE : GL_REPEAT;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
    if (!clampEdge) { // tiling world textures
        rfgl::glGenerateMipmap(GL_TEXTURE_2D);
        setWorldTextureFilter(bilinear);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

inline float lerpf(float a, float b, float t) {
    return a + (b - a) * t;
}

std::string formatTimeMMSS(float sec) {
    int total = std::max(0, static_cast<int>(sec));
    int m = total / 60;
    int s = total % 60;
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", m, s);
    return std::string(buf);
}

const char* mutatorName(MutatorType m) {
    switch (m) {
        case MutatorType::LowGravity:     return "RIFT SURGE // LOW GRAVITY";
        case MutatorType::QuadCore:       return "RIFT SURGE // QUAD CORE ACTIVE";
        case MutatorType::OverclockHaste: return "RIFT SURGE // OVERCLOCK HASTE";
        default: return "";
    }
}

Vec3 mutatorColor(MutatorType m) {
    switch (m) {
        case MutatorType::LowGravity:     return {0.25f, 0.88f, 1.0f};
        case MutatorType::QuadCore:       return {1.0f, 0.82f, 0.15f};
        case MutatorType::OverclockHaste: return {1.0f, 0.42f, 0.18f};
        default: return {1.0f, 1.0f, 1.0f};
    }
}

// Match clock for the HUD: counts down when the host set a time limit
std::string hudClock(const GameState& gs) {
    if (gs.timeLimitMin > 0 && gs.battleMode != BattleMode::ArenaTour) {
        float left = std::max(0.0f, gs.timeLimitMin * 60.0f - gs.matchTime);
        return formatTimeMMSS(left) + " LEFT";
    }
    return formatTimeMMSS(gs.matchTime);
}

const char* mapShortName(MapId id) {
    switch (id) {
        case MapId::Foundry:        return "FOUNDRY";
        case MapId::Skyline:        return "SKYLINE";
        case MapId::CryoLab:        return "CRYO LAB";
        case MapId::ObsidianTemple: return "TEMPLE";
        case MapId::NeonDockyard:   return "DOCKYARD";
        case MapId::TwinBastions:   return "BASTIONS CTF";
        case MapId::ReactorRiftCTF: return "REACTOR CTF";
        case MapId::CrucibleDuel:   return "CRUCIBLE 1v1";
        case MapId::SolarCanyon:    return "SOLAR CANYON";
        case MapId::TitanForge:     return "TITAN FORGE";
        case MapId::GlacierOutpost: return "GLACIER";
        default:                    return "ARENA";
    }
}

struct WeaponSkinStyle {
    Vec3 bodyMul = {1.0f, 1.0f, 1.0f};
    Vec3 trimCol = {1.0f, 1.0f, 1.0f};
    bool overrideTrim = false;
    Vec3 rimCol = {0.0f, 0.0f, 0.0f};
    float rimStrength = 0.0f;
    float emissiveBoost = 0.0f;
};

WeaponSkinStyle getWeaponSkinStyle(int skinIdx, float t) {
    WeaponSkinStyle st;
    int s = std::clamp(skinIdx, 0, WEAPON_SKIN_COUNT - 1);
    if (s == 1) {
        // Carbon Stealth: matte charcoal body + glowing crimson vents
        st.bodyMul = {0.26f, 0.27f, 0.31f};
        st.trimCol = {1.00f, 0.14f, 0.18f};
        st.overrideTrim = true;
        st.rimCol = {1.00f, 0.20f, 0.24f};
        st.rimStrength = 0.80f;
        st.emissiveBoost = 0.04f;
    } else if (s == 2) {
        // Cyber Neon: dark chrome + pulsing cyan/magenta trim
        float wave = 0.5f + 0.5f * std::sin(t * 6.5f);
        st.bodyMul = {0.36f, 0.42f, 0.58f};
        st.trimCol = lerp({0.14f, 0.96f, 1.00f}, {1.00f, 0.18f, 0.90f}, wave);
        st.overrideTrim = true;
        st.rimCol = st.trimCol;
        st.rimStrength = 1.40f;
        st.emissiveBoost = 0.12f;
    } else if (s == 3) {
        // Solid Gold: gleaming reflective gold alloy
        st.bodyMul = {1.34f, 1.06f, 0.34f};
        st.trimCol = {1.00f, 0.95f, 0.58f};
        st.overrideTrim = true;
        st.rimCol = {1.00f, 0.86f, 0.28f};
        st.rimStrength = 1.25f;
        st.emissiveBoost = 0.18f;
    } else if (s == 4) {
        // Void Prism: animated iridescent rainbow-violet energy sheen
        Vec3 prism{
            0.58f + 0.42f * std::sin(t * 3.8f),
            0.48f + 0.52f * std::sin(t * 3.8f + 2.094f),
            0.68f + 0.32f * std::sin(t * 3.8f + 4.188f)
        };
        st.bodyMul = lerp({0.34f, 0.20f, 0.54f}, prism, 0.58f);
        st.trimCol = lerp(prism, {1.0f, 1.0f, 1.0f}, 0.25f);
        st.overrideTrim = true;
        st.rimCol = prism;
        st.rimStrength = 1.75f;
        st.emissiveBoost = 0.24f;
    }
    return st;
}

Vec3 teamColorFor(int team) {
    if (team == 1) return {1.00f, 0.22f, 0.26f}; // RED
    if (team == 2) return {0.20f, 0.68f, 1.00f}; // BLUE
    return {0.85f, 0.90f, 0.96f};
}

std::string localCallsign(const GameState& gs) {
    if (!gs.player.name.empty()) return gs.player.name;
    if (!gs.playerProfile.callsign.empty()) return gs.playerProfile.callsign;
    return "PLAYER";
}

std::vector<StandingRow> buildSortedStandings(const GameState& gs) {
    std::vector<StandingRow> rows;
    rows.reserve(1 + gs.bots.size());
    Vec3 plCol = gs.player.custom.armorColor();
    rows.push_back({gs.player.id, true, localCallsign(gs), plCol, gs.player.frags, gs.player.deaths});
    for (const auto& b : gs.bots) {
        Vec3 bc = b.isRemoteHuman ? b.custom.armorColor() : b.accentColor;
        rows.push_back({b.id, false, b.name.empty() ? "BOT" : b.name, bc, b.frags, b.deaths});
    }
    std::sort(rows.begin(), rows.end(), [](const StandingRow& a, const StandingRow& b) {
        if (a.frags != b.frags) return a.frags > b.frags;
        if (a.deaths != b.deaths) return a.deaths < b.deaths;
        if (a.isPlayer != b.isPlayer) return a.isPlayer;
        return a.id < b.id;
    });
    return rows;
}

} // namespace

// ============================================================================
// Renderer::Impl
// ============================================================================

struct Renderer::Impl {
    // Shader programs
    GLuint worldProg = 0;
    GLuint postProg = 0;
    GLuint hudProg = 0;

    // World uniform locations
    GLint uMVP = -1, uModel = -1;
    GLint uTex = -1, uTint = -1, uEmissive = -1, uFlashWhite = -1, uAlpha = -1;
    GLint uRimColor = -1, uRimStrength = -1;
    GLint uAmbient = -1, uSunDir = -1, uSunColor = -1;
    GLint uFogColor = -1, uFogStart = -1, uFogEnd = -1, uCamPos = -1;
    GLint uLightCount = -1, uLightPos = -1, uLightColor = -1, uLightRadius = -1;

    // Post uniform locations
    GLint pSceneTex = -1, pLowRes = -1, pTime = -1;
    GLint pPs2Bloom = -1, pPs2ColorMode = -1;
    GLint pHurtFlash = -1, pChronoFactor = -1, pBlinkFactor = -1, pQuadFactor = -1, pSlideFactor = -1;
    GLint pLook = -1, pGamma = -1, pContrast = -1, pSaturation = -1, pScanlines = -1, pVignette = -1, pGrain = -1,
          pSharpen = -1, pChroma = -1, pOutline = -1, pPixels = -1;

    // HUD uniform locations
    GLint hOrtho = -1, hTex = -1;

    // PS2 Render FBO (854x480 / 960x540 / 1280x720)
    GLuint fbo = 0;
    GLuint fboColorTex = 0;
    GLuint fboDepthRbo = 0;
    int fboW = 960;
    int fboH = 540;
    int activeResPreset = -1;
    int activeBilinear = -1;

    // Fullscreen empty VAO
    GLuint emptyVao = 0;

    // Textures
    std::array<GLuint, static_cast<int>(TexId::COUNT)> textures{};
    GLuint fontTex = 0;
    GLuint whiteTex = 0;

    // Static map geometry & per-map skybox
    MeshGPU mapMesh;
    std::vector<MapBatch> mapBatches;
    MeshGPU mapSkyMesh;
    MapId builtSkyMapId = MapId::COUNT;
    Vec3 builtSkyHor = {0, 0, 0};
    Vec3 builtSkyZen = {0, 0, 0};

    // Reusable 3D primitives
    MeshGPU cubeMesh;
    MeshGPU octaMesh;
    MeshGPU hexMesh;
    MeshGPU ringMesh;
    MeshGPU sphereMesh;
    MeshGPU dynMesh;

    // Dynamic 2D HUD batcher & Mouse-Clickable UI Registry
    GLuint hudVao = 0;
    GLuint hudVbo = 0;
    GLuint hudBoundTex = 0;
    std::vector<HudVertex> hudVerts;
    // UI scale that respects BOTH window height and width (narrow/tall windows used to overlap text)
    static float uiScale(int W, int H) {
        return clampf(std::min(static_cast<float>(H) / 720.0f, static_cast<float>(W) / 1060.0f), 0.55f, 1.85f);
    }
    std::vector<UIButton> uiButtons;
    bool reducedFlashFx = true;   // Options > Game > Muzzle/Screen flash
    bool hideWeaponPickups = false; // Gun Game / Instagib hand out weapons themselves
    std::array<bool, static_cast<int>(PickupType::COUNT)> pickupHidden{}; // mode / host options
    int hudLastHealth = -1;     // regen indicator: health creeping up 1-3 points at a time
    float hudRegenGlow = 0.0f;
    float hudLastClock = 0.0f;
    float mouseX = -1.0f;
    float mouseY = -1.0f;

    // Cached current frame view-projection for helper draws & 3D->2D HUD projection
    Mat4 curVP = Mat4::identity();
    Mat4 lastWorldVP = Mat4::identity();
    Vec3 lastCamPos = {0.0f, 1.5f, 0.0f};
    float animClock = 0.0f;

    void setMousePos(float mx, float my) {
        mouseX = mx;
        mouseY = my;
    }

    int hitTestButton(float mx, float my) const {
        for (int i = static_cast<int>(uiButtons.size()) - 1; i >= 0; --i) {
            const auto& b = uiButtons[i];
            if (b.action != UIA_NONE &&
                mx >= b.x && mx <= b.x + b.w &&
                my >= b.y && my <= b.y + b.h) {
                return b.action;
            }
        }
        return UIA_NONE;
    }

    bool init(int windowW, int windowH) {
        worldProg = linkProgram(WORLD_VS, WORLD_FS, "World3D_PS2_V3");
        postProg  = linkProgram(POST_VS,  POST_FS,  "PostPS2_V3");
        hudProg   = linkProgram(HUD_VS,   HUD_FS,   "Hud2D_V3");
        if (!worldProg || !postProg || !hudProg) {
            return false;
        }

        // World uniforms
        uMVP         = rfgl::glGetUniformLocation(worldProg, "uMVP");
        uModel       = rfgl::glGetUniformLocation(worldProg, "uModel");
        uTex         = rfgl::glGetUniformLocation(worldProg, "uTex");
        uTint        = rfgl::glGetUniformLocation(worldProg, "uTint");
        uEmissive    = rfgl::glGetUniformLocation(worldProg, "uEmissive");
        uFlashWhite  = rfgl::glGetUniformLocation(worldProg, "uFlashWhite");
        uAlpha       = rfgl::glGetUniformLocation(worldProg, "uAlpha");
        uRimColor    = rfgl::glGetUniformLocation(worldProg, "uRimColor");
        uRimStrength = rfgl::glGetUniformLocation(worldProg, "uRimStrength");
        uAmbient     = rfgl::glGetUniformLocation(worldProg, "uAmbient");
        uSunDir      = rfgl::glGetUniformLocation(worldProg, "uSunDir");
        uSunColor    = rfgl::glGetUniformLocation(worldProg, "uSunColor");
        uFogColor    = rfgl::glGetUniformLocation(worldProg, "uFogColor");
        uFogStart    = rfgl::glGetUniformLocation(worldProg, "uFogStart");
        uFogEnd      = rfgl::glGetUniformLocation(worldProg, "uFogEnd");
        uCamPos      = rfgl::glGetUniformLocation(worldProg, "uCamPos");
        uLightCount  = rfgl::glGetUniformLocation(worldProg, "uLightCount");
        uLightPos    = rfgl::glGetUniformLocation(worldProg, "uLightPos");
        uLightColor  = rfgl::glGetUniformLocation(worldProg, "uLightColor");
        uLightRadius = rfgl::glGetUniformLocation(worldProg, "uLightRadius");

        // Post uniforms
        pSceneTex     = rfgl::glGetUniformLocation(postProg, "uSceneTex");
        pLowRes       = rfgl::glGetUniformLocation(postProg, "uLowRes");
        pTime         = rfgl::glGetUniformLocation(postProg, "uTime");
        pPs2Bloom     = rfgl::glGetUniformLocation(postProg, "uPs2Bloom");
        pPs2ColorMode = rfgl::glGetUniformLocation(postProg, "uPs2ColorMode");
        pHurtFlash    = rfgl::glGetUniformLocation(postProg, "uHurtFlash");
        pChronoFactor = rfgl::glGetUniformLocation(postProg, "uChronoFactor");
        pBlinkFactor  = rfgl::glGetUniformLocation(postProg, "uBlinkFactor");
        pQuadFactor   = rfgl::glGetUniformLocation(postProg, "uQuadFactor");
        pSlideFactor  = rfgl::glGetUniformLocation(postProg, "uSlideFactor");
        pLook       = rfgl::glGetUniformLocation(postProg, "uLook");
        pGamma      = rfgl::glGetUniformLocation(postProg, "uGamma");
        pContrast   = rfgl::glGetUniformLocation(postProg, "uContrast");
        pSaturation = rfgl::glGetUniformLocation(postProg, "uSaturation");
        pScanlines  = rfgl::glGetUniformLocation(postProg, "uScanlines");
        pVignette   = rfgl::glGetUniformLocation(postProg, "uVignette");
        pGrain      = rfgl::glGetUniformLocation(postProg, "uGrain");
        pSharpen    = rfgl::glGetUniformLocation(postProg, "uSharpen");
        pChroma     = rfgl::glGetUniformLocation(postProg, "uChroma");
        pOutline    = rfgl::glGetUniformLocation(postProg, "uOutline");
        pPixels     = rfgl::glGetUniformLocation(postProg, "uPixels");

        // HUD uniforms
        hOrtho = rfgl::glGetUniformLocation(hudProg, "uOrtho");
        hTex   = rfgl::glGetUniformLocation(hudProg, "uTex");

        rfgl::glGenVertexArrays(1, &emptyVao);

        // Generate all 16 procedural world textures (smooth PS2 bilinear filtering by default)
        for (int i = 0; i < static_cast<int>(TexId::COUNT); ++i) {
            TextureImage img = generateProceduralTexture(static_cast<TexId>(i));
            textures[i] = uploadRGBATexture(img, false, true);
        }
        activeBilinear = 1;

        // Font atlas (crisp GL_NEAREST for razor-sharp UI text)
        TextureImage fontImg = generateBitmapFontAtlas();
        fontTex = uploadRGBATexture(fontImg, true, false);

        // 1x1 white texture
        TextureImage whiteImg;
        whiteImg.width = 1;
        whiteImg.height = 1;
        whiteImg.rgba = {255, 255, 255, 255};
        whiteTex = uploadRGBATexture(whiteImg, false, false);

        // Build reusable 3D primitives
        std::vector<WorldVertex> tmp;
        buildUnitCube(tmp); cubeMesh.upload(tmp);
        tmp.clear(); buildOctahedron(tmp); octaMesh.upload(tmp);
        tmp.clear(); buildHexPrism(tmp); hexMesh.upload(tmp);
        tmp.clear(); buildRingMesh(tmp, 0.72f, 1.0f, 22); ringMesh.upload(tmp);
        tmp.clear(); buildSphereMesh(tmp, 18, 12); sphereMesh.upload(tmp);
        tmp.clear(); buildMapSkyboxMesh(tmp, MapId::Foundry, false, {0.12f, 0.08f, 0.16f}, {0.03f, 0.03f, 0.08f});
        mapSkyMesh.upload(tmp);
        tmp.clear(); dynMesh.upload(tmp, GL_DYNAMIC_DRAW);

        // Setup HUD VAO/VBO
        rfgl::glGenVertexArrays(1, &hudVao);
        rfgl::glGenBuffers(1, &hudVbo);
        rfgl::glBindVertexArray(hudVao);
        rfgl::glBindBuffer(GL_ARRAY_BUFFER, hudVbo);
        rfgl::glBufferData(GL_ARRAY_BUFFER, 0, nullptr, GL_DYNAMIC_DRAW);
        rfgl::glEnableVertexAttribArray(0);
        rfgl::glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(HudVertex), reinterpret_cast<const void*>(0));
        rfgl::glEnableVertexAttribArray(1);
        rfgl::glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(HudVertex), reinterpret_cast<const void*>(2 * sizeof(float)));
        rfgl::glEnableVertexAttribArray(2);
        rfgl::glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(HudVertex), reinterpret_cast<const void*>(4 * sizeof(float)));
        rfgl::glBindVertexArray(0);

        ensureFBO(2, windowW, windowH); // Default: 1280x720 HD
        return true;
    }

    void syncTextureFiltering(bool bilinear) {
        int want = bilinear ? 1 : 0;
        if (want == activeBilinear) return;
        activeBilinear = want;
        for (GLuint t : textures) {
            if (!t) continue;
            glBindTexture(GL_TEXTURE_2D, t);
            setWorldTextureFilter(bilinear);
        }
        glBindTexture(GL_TEXTURE_2D, 0);
    }

    void destroyFBO() {
        if (fboDepthRbo) { rfgl::glDeleteRenderbuffers(1, &fboDepthRbo); fboDepthRbo = 0; }
        if (fboColorTex) { glDeleteTextures(1, &fboColorTex); fboColorTex = 0; }
        if (fbo)         { rfgl::glDeleteFramebuffers(1, &fbo); fbo = 0; }
    }

    void ensureFBO(int preset, int windowW, int windowH) {
        int clamped = std::clamp(preset, 0, 3);
        int wantW = 1280, wantH = 720;
        if (clamped == 0)      { wantW = 854;  wantH = 480; }
        else if (clamped == 1) { wantW = 960;  wantH = 540; }
        else if (clamped == 2) { wantW = 1280; wantH = 720; }
        else                   { wantW = std::max(320, windowW); wantH = std::max(240, windowH); }

        if (clamped == activeResPreset && fbo != 0 && fboW == wantW && fboH == wantH) return;

        activeResPreset = clamped;
        fboW = wantW;
        fboH = wantH;

        destroyFBO();

        rfgl::glGenFramebuffers(1, &fbo);
        rfgl::glBindFramebuffer(GL_FRAMEBUFFER, fbo);

        glGenTextures(1, &fboColorTex);
        glBindTexture(GL_TEXTURE_2D, fboColorTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, fboW, fboH, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        rfgl::glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fboColorTex, 0);

        rfgl::glGenRenderbuffers(1, &fboDepthRbo);
        rfgl::glBindRenderbuffer(GL_RENDERBUFFER, fboDepthRbo);
        rfgl::glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, fboW, fboH);
        rfgl::glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, fboDepthRbo);

        if (rfgl::glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            glBindTexture(GL_TEXTURE_2D, fboColorTex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, fboW, fboH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            if (rfgl::glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                std::fprintf(stderr, "[Renderer] FBO incomplete (%dx%d)\n", fboW, fboH);
            }
        }
        rfgl::glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    void ensureMapSkybox(const ArenaMap& map) {
        bool changed = (builtSkyMapId != map.id)
                    || (lengthSq(builtSkyHor - map.skyHorizonColor) > 1e-4f)
                    || (lengthSq(builtSkyZen - map.skyZenithColor) > 1e-4f);
        if (!changed) return;
        builtSkyMapId = map.id;
        builtSkyHor = map.skyHorizonColor;
        builtSkyZen = map.skyZenithColor;
        std::vector<WorldVertex> verts;
        buildMapSkyboxMesh(verts, map.id, map.openSky, map.skyHorizonColor, map.skyZenithColor);
        mapSkyMesh.upload(verts, GL_STATIC_DRAW);
    }

    void shutdown() {
        destroyFBO();
        mapMesh.destroy();
        mapSkyMesh.destroy();
        cubeMesh.destroy();
        octaMesh.destroy();
        hexMesh.destroy();
        ringMesh.destroy();
        sphereMesh.destroy();
        dynMesh.destroy();

        if (hudVbo)   { rfgl::glDeleteBuffers(1, &hudVbo); hudVbo = 0; }
        if (hudVao)   { rfgl::glDeleteVertexArrays(1, &hudVao); hudVao = 0; }
        if (emptyVao) { rfgl::glDeleteVertexArrays(1, &emptyVao); emptyVao = 0; }

        for (GLuint& t : textures) {
            if (t) { glDeleteTextures(1, &t); t = 0; }
        }
        if (fontTex)  { glDeleteTextures(1, &fontTex); fontTex = 0; }
        if (whiteTex) { glDeleteTextures(1, &whiteTex); whiteTex = 0; }

        if (worldProg) { rfgl::glDeleteProgram(worldProg); worldProg = 0; }
        if (postProg)  { rfgl::glDeleteProgram(postProg); postProg = 0; }
        if (hudProg)   { rfgl::glDeleteProgram(hudProg); hudProg = 0; }
    }

    // ------------------------------------------------------------------------
    // Map Static Geometry Builder
    // ------------------------------------------------------------------------

    void uploadMap(const ArenaMap& map) {
        ensureMapSkybox(map);

        constexpr int TEX_COUNT = static_cast<int>(TexId::COUNT);
        std::vector<std::vector<WorldVertex>> buckets(TEX_COUNT * 2);

        for (const BoxBrush& b : brushesForDrawing(map)) {
            float x0 = b.min.x, y0 = b.min.y, z0 = b.min.z;
            float x1 = b.max.x, y1 = b.max.y, z1 = b.max.z;
            if (x1 <= x0 || y1 <= y0 || z1 <= z0) continue;

            bool em = b.emissive || b.isHazardLava;
            float us = b.uvScale;
            int emOff = em ? 1 : 0;

            auto bucketFor = [&](TexId id) -> std::vector<WorldVertex>& {
                int idx = std::clamp(static_cast<int>(id), 0, TEX_COUNT - 1);
                return buckets[idx * 2 + emOff];
            };

            Vec3 cTop = b.tint * 1.0f;
            Vec3 cSideX = b.tint * 0.90f;
            Vec3 cSideZ = b.tint * 0.95f;
            Vec3 cBot = b.tint * 0.80f;

            pushQuad(bucketFor(b.texTop),
                     {x0, y1, z0}, {x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0},
                     {0, 1, 0},
                     {x0 * us, z0 * us}, {x0 * us, z1 * us}, {x1 * us, z1 * us}, {x1 * us, z0 * us},
                     cTop);
            pushQuad(bucketFor(b.texBottom),
                     {x0, y0, z1}, {x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1},
                     {0, -1, 0},
                     {x0 * us, z1 * us}, {x0 * us, z0 * us}, {x1 * us, z0 * us}, {x1 * us, z1 * us},
                     cBot);
            pushQuad(bucketFor(b.texSide),
                     {x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1},
                     {0, 0, 1},
                     {x0 * us, -y0 * us}, {x1 * us, -y0 * us}, {x1 * us, -y1 * us}, {x0 * us, -y1 * us},
                     cSideZ);
            pushQuad(bucketFor(b.texSide),
                     {x1, y0, z0}, {x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0},
                     {0, 0, -1},
                     {-x1 * us, -y0 * us}, {-x0 * us, -y0 * us}, {-x0 * us, -y1 * us}, {-x1 * us, -y1 * us},
                     cSideZ);
            pushQuad(bucketFor(b.texSide),
                     {x1, y0, z1}, {x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1},
                     {1, 0, 0},
                     {-z1 * us, -y0 * us}, {-z0 * us, -y0 * us}, {-z0 * us, -y1 * us}, {-z1 * us, -y1 * us},
                     cSideX);
            pushQuad(bucketFor(b.texSide),
                     {x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0},
                     {-1, 0, 0},
                     {z0 * us, -y0 * us}, {z1 * us, -y0 * us}, {z1 * us, -y1 * us}, {z0 * us, -y1 * us},
                     cSideX);
        }

        std::vector<WorldVertex> allVerts;
        mapBatches.clear();
        for (int t = 0; t < TEX_COUNT; ++t) {
            for (int e = 0; e < 2; ++e) {
                const auto& b = buckets[t * 2 + e];
                if (b.empty()) continue;
                MapBatch batch;
                batch.tex = static_cast<TexId>(t);
                batch.emissive = (e == 1);
                batch.first = static_cast<GLint>(allVerts.size());
                batch.count = static_cast<GLsizei>(b.size());
                allVerts.insert(allVerts.end(), b.begin(), b.end());
                mapBatches.push_back(batch);
            }
        }
        mapMesh.upload(allVerts, GL_STATIC_DRAW);
    }

    // ------------------------------------------------------------------------
    // 3D Draw Helpers
    // ------------------------------------------------------------------------

    // Active viewmodel skin sheen override (applied cleanly across all 12 first-person weapons!)
    Vec3 vmSkinRimCol = {0.0f, 0.0f, 0.0f};
    float vmSkinRimStr = 0.0f;
    float vmSkinEmBoost = 0.0f;

    void drawMesh(const MeshGPU& mesh, const Mat4& model, GLuint tex,
                  const Vec3& tint = {1, 1, 1}, float emissive = 0.0f,
                  float flashWhite = 0.0f, float alpha = 1.0f,
                  const Vec3& rimColor = {0, 0, 0}, float rimStrength = 0.0f) {
        if (mesh.count <= 0) return;
        const bool applySkinSheen = (vmSkinRimStr > 0.001f && rimStrength <= 0.001f && emissive < 0.65f);
        const float finalEm = applySkinSheen ? (emissive + vmSkinEmBoost) : emissive;
        const Vec3 finalRimC = applySkinSheen ? vmSkinRimCol : rimColor;
        const float finalRimS = applySkinSheen ? vmSkinRimStr : rimStrength;
        Mat4 mvp = curVP * model;
        rfgl::glUniformMatrix4fv(uMVP, 1, GL_FALSE, mvp.m);
        rfgl::glUniformMatrix4fv(uModel, 1, GL_FALSE, model.m);
        rfgl::glUniform3f(uTint, tint.x, tint.y, tint.z);
        rfgl::glUniform1f(uEmissive, finalEm);
        rfgl::glUniform1f(uFlashWhite, flashWhite);
        rfgl::glUniform1f(uAlpha, alpha);
        rfgl::glUniform3f(uRimColor, finalRimC.x, finalRimC.y, finalRimC.z);
        rfgl::glUniform1f(uRimStrength, finalRimS);
        glBindTexture(GL_TEXTURE_2D, tex);
        rfgl::glBindVertexArray(mesh.vao);
        glDrawArrays(GL_TRIANGLES, 0, mesh.count);
    }

    GLuint texOf(TexId id) const {
        int i = std::clamp(static_cast<int>(id), 0, static_cast<int>(TexId::COUNT) - 1);
        return textures[i];
    }

    // ------------------------------------------------------------------------
    // Dynamic Lighting Gather (Up to 16 Simultaneous Lights Across 7 Maps!)
    // + Dynamic Overdrive Arena Lighting synced to musicIntensity!
    // ------------------------------------------------------------------------

    void uploadLights(const GameState& gs, const RenderSettings& settings, float t) {
        if (!settings.dynamicLights) {
            rfgl::glUniform1i(uLightCount, 0);
            return;
        }
        std::array<float, 16 * 3> lPos{};
        std::array<float, 16 * 3> lCol{};
        std::array<float, 16> lRad{};
        int count = 0;

        // Overdrive music-beat pulse when combat intensity rises (> 0.45)
        float od = clampf((gs.musicIntensity - 0.45f) / 0.55f, 0.0f, 1.0f);
        float odBeat = 0.5f + 0.5f * std::sin(t * 14.5f);
        float odMul = 1.0f + od * 0.28f * odBeat;
        Vec3 odWarmth{1.0f + od * 0.14f * odBeat, 1.0f + od * 0.04f * odBeat, 1.0f + od * 0.08f * (1.0f - odBeat)};

        auto addLight = [&](const Vec3& p, const Vec3& c, float r) {
            if (count >= 16) return;
            Vec3 boosted = c * odWarmth * odMul;
            lPos[count * 3 + 0] = p.x;
            lPos[count * 3 + 1] = p.y;
            lPos[count * 3 + 2] = p.z;
            lCol[count * 3 + 0] = boosted.x;
            lCol[count * 3 + 1] = boosted.y;
            lCol[count * 3 + 2] = boosted.z;
            lRad[count] = r;
            ++count;
        };

        // 1. Player & Bot muzzle flashes + active Lightning beams
        if (gs.player.alive && (gs.player.muzzleFlashTimer > 0.0f || gs.player.lightningActive)) {
            const auto& ws = WEAPON_TABLE[static_cast<int>(gs.player.weapon)];
            Vec3 p = gs.player.eyePos() + forwardDir(gs.player.yaw, gs.player.pitch) * 1.1f;
            addLight(p, ws.accentColor * (reducedFlashFx ? 0.55f : 1.6f), 10.5f);
        }
        for (const auto& bot : gs.bots) {
            if (!bot.alive) continue;
            if (bot.muzzleFlashTimer > 0.0f || bot.lightningActive) {
                const auto& ws = WEAPON_TABLE[static_cast<int>(bot.weapon)];
                Vec3 p = bot.eyePos() + forwardDir(bot.yaw, bot.pitch) * 1.0f;
                addLight(p, ws.accentColor * (reducedFlashFx ? 0.6f : 1.55f), 9.5f);
            }
        }

        // 2. Temporary event lights
        for (const auto& dl : gs.tempLights) {
            addLight(dl.pos, dl.color * dl.intensity, dl.radius);
        }

        // 3. Active Chrono Domes
        for (const auto& cd : gs.chronoDomes) {
            float pulse = 0.85f + 0.25f * std::sin(t * 7.5f);
            addLight(cd.pos + Vec3{0.0f, 2.2f, 0.0f}, cd.color * (1.25f * pulse), cd.radius * 1.15f);
        }

        // 4. Flying projectiles
        for (const auto& pr : gs.projectiles) {
            if (pr.type == WeaponType::Nova) {
                float pulse = 1.0f + 0.25f * std::sin(t * 18.0f);
                addLight(pr.pos, Vec3{1.55f, 0.24f, 0.95f} * pulse, 15.0f);
            } else if (pr.type == WeaponType::Rocket) {
                Vec3 col = pr.boostedQuad ? Vec3{1.4f, 1.0f, 0.25f}
                         : pr.reflected   ? Vec3{0.25f, 1.1f, 1.4f}
                                          : Vec3{1.35f, 0.55f, 0.14f};
                addLight(pr.pos, col, 10.5f);
            } else if (pr.type == WeaponType::Grenade) {
                float blink = (std::sin(t * 24.0f) > 0.0f) ? 1.25f : 0.72f;
                addLight(pr.pos, Vec3{0.42f, 1.25f, 0.28f} * blink, 8.0f);
            } else if (pr.type == WeaponType::Flak) {
                addLight(pr.pos, {1.25f, 0.65f, 0.16f}, 6.2f);
            } else {
                Vec3 col = pr.boostedQuad ? Vec3{1.1f, 0.95f, 0.25f} : Vec3{0.18f, 1.05f, 1.25f};
                addLight(pr.pos, col, 7.2f);
            }
        }

        // 5. Active rail/ion beams & lightning arcs
        for (const auto& rb : gs.railBeams) {
            float k = clampf(rb.life / std::max(rb.maxLife, 0.01f), 0.0f, 1.0f);
            addLight((rb.start + rb.end) * 0.5f, rb.color * (1.25f * k), 12.0f);
        }
        for (const auto& la : gs.lightningArcs) {
            float k = clampf(la.life / std::max(la.maxLife, 0.01f), 0.0f, 1.0f);
            addLight((la.start + la.end) * 0.5f, la.color * (1.35f * k), 10.5f);
        }

        // 6. Quad & Shield fighter auras
        if (gs.player.alive && gs.player.quadTimer > 0.0f) {
            addLight(gs.player.centerPos(), {1.25f, 0.92f, 0.18f}, 9.5f);
        }
        for (const auto& bot : gs.bots) {
            if (!bot.alive) continue;
            if (bot.quadTimer > 0.0f) {
                addLight(bot.centerPos(), {1.35f, 0.98f, 0.20f}, 10.0f);
            } else if (bot.shieldTimer > 0.0f) {
                addLight(bot.centerPos(), {0.22f, 0.92f, 1.15f}, 7.5f);
            }
        }

        // 7. Active Quad & Singularity Nova pickup beacons
        for (const auto& pk : gs.map.pickups) {
            if (!pk.active) continue;
            if (pickupHidden[static_cast<int>(pk.type)]) continue;
            if (pk.type == PickupType::QuadDamage) {
                float pulse = 0.85f + 0.25f * std::sin(t * 6.0f);
                addLight(pk.pos + Vec3{0, 0.8f, 0}, Vec3{1.3f, 0.95f, 0.18f} * pulse, 12.0f);
            } else if (pk.type == PickupType::WeaponNova && !hideWeaponPickups) {
                float pulse = 0.85f + 0.22f * std::sin(t * 5.2f);
                addLight(pk.pos + Vec3{0, 0.8f, 0}, Vec3{1.15f, 0.22f, 0.72f} * pulse, 10.5f);
            }
        }

        // 7B. CTF Flag Glowing Beacons
        if (isCtfMode(gs.battleMode)) {
            for (int f = 0; f < 2; ++f) {
                const auto& fl = gs.flags[f];
                Vec3 fc = (f == 0) ? Vec3{1.45f, 0.24f, 0.28f} : Vec3{0.22f, 0.78f, 1.50f};
                Vec3 fp = fl.pos + Vec3{0.0f, 1.8f, 0.0f};
                if (fl.carrierId >= 0) {
                    if (const Fighter* carrier = gs.getFighterById(fl.carrierId)) {
                        fp = carrier->pos + Vec3{0.0f, 2.2f, 0.0f};
                    }
                }
                addLight(fp, fc * (0.95f + 0.18f * std::sin(t * 7.0f + f * 2.0f)), 14.5f);
            }
        }

        // 8. Map-Specific Architectural Fixture Lights (ALL 7 MAPS!)
        if (gs.map.id == MapId::Foundry) {
            float magmaPulse = 0.92f + 0.14f * std::sin(t * 3.7f);
            addLight({0.0f, 0.8f, 0.0f}, Vec3{1.32f, 0.40f, 0.10f} * magmaPulse, 24.0f);
            addLight({0.0f, 8.0f, -18.0f}, {1.15f, 0.54f, 0.20f}, 24.0f);
            addLight({0.0f, 8.0f,  18.0f}, {0.22f, 0.84f, 1.18f}, 24.0f);
            addLight({-18.0f, 7.0f, 0.0f}, {0.95f, 0.45f, 0.25f}, 20.0f);
            addLight({ 18.0f, 7.0f, 0.0f}, {0.35f, 0.74f, 1.08f}, 20.0f);
        } else if (gs.map.id == MapId::Skyline) {
            addLight({0.0f, 11.0f, 0.0f}, {0.42f, 0.84f, 1.38f}, 30.0f);
            addLight({-18.0f, 7.5f, -14.0f}, {0.92f, 0.35f, 1.20f}, 24.0f);
            addLight({ 18.0f, 7.5f,  14.0f}, {0.22f, 0.94f, 1.15f}, 24.0f);
            addLight({ 18.0f, 7.5f, -14.0f}, {1.08f, 0.70f, 0.24f}, 22.0f);
            addLight({-18.0f, 7.5f,  14.0f}, {0.25f, 0.90f, 0.88f}, 22.0f);
        } else if (gs.map.id == MapId::CryoLab) {
            float corePulse = 0.90f + 0.15f * std::sin(t * 4.2f);
            addLight({0.0f, 6.5f, 0.0f}, Vec3{0.22f, 0.95f, 1.38f} * corePulse, 26.0f);
            addLight({0.0f, 7.5f, -18.0f}, {0.28f, 0.88f, 1.25f}, 24.0f);
            addLight({0.0f, 7.5f,  18.0f}, {0.55f, 0.78f, 1.20f}, 24.0f);
            addLight({-18.0f, 6.5f, 0.0f}, {0.32f, 0.95f, 0.88f}, 21.0f);
            addLight({ 18.0f, 6.5f, 0.0f}, {0.88f, 0.48f, 1.15f}, 21.0f);
        } else if (gs.map.id == MapId::ObsidianTemple) {
            float flame = 0.90f + 0.14f * std::sin(t * 5.3f);
            addLight({0.0f, 9.5f, 0.0f}, Vec3{1.35f, 0.68f, 0.18f} * flame, 28.0f);
            addLight({-18.0f, 6.5f, -16.0f}, {1.25f, 0.32f, 0.14f}, 24.0f);
            addLight({ 18.0f, 6.5f,  16.0f}, {1.25f, 0.32f, 0.14f}, 24.0f);
            addLight({ 18.0f, 6.5f, -16.0f}, {1.15f, 0.72f, 0.22f}, 22.0f);
            addLight({-18.0f, 6.5f,  16.0f}, {0.85f, 0.32f, 0.95f}, 22.0f);
        } else if (gs.map.id == MapId::TwinBastions) {
            // Twin Bastions CTF: Bold RED Fortress North vs BLUE Fortress South + Gold Mid Bridge!
            addLight({0.0f, 11.0f, -26.0f}, {1.38f, 0.28f, 0.28f}, 34.0f);
            addLight({0.0f, 11.0f,  26.0f}, {0.22f, 0.74f, 1.42f}, 34.0f);
            addLight({0.0f, 9.0f,   0.0f},  {1.15f, 0.88f, 0.34f}, 28.0f);
            addLight({-16.0f, 7.0f, 0.0f},  {0.78f, 0.42f, 1.15f}, 22.0f);
            addLight({ 16.0f, 7.0f, 0.0f},  {0.24f, 0.92f, 1.08f}, 22.0f);
        } else if (gs.map.id == MapId::ReactorRiftCTF) {
            // Reactor Rift CTF: High-speed mirrored RED vs BLUE reactor complex!
            float coreP = 0.90f + 0.16f * std::sin(t * 5.0f);
            addLight({0.0f, 8.5f,  0.0f},   Vec3{0.28f, 0.96f, 1.32f} * coreP, 30.0f);
            addLight({0.0f, 8.5f, -26.0f},  {1.36f, 0.30f, 0.24f}, 32.0f);
            addLight({0.0f, 8.5f,  26.0f},  {0.22f, 0.72f, 1.38f}, 32.0f);
            addLight({-18.0f, 6.5f, 0.0f},  {1.05f, 0.52f, 0.20f}, 22.0f);
            addLight({ 18.0f, 6.5f, 0.0f},  {0.26f, 0.92f, 0.96f}, 22.0f);
        } else if (gs.map.id == MapId::CrucibleDuel) {
            // The Crucible 1v1: Intense dark molten colosseum glow!
            float forge = 0.90f + 0.16f * std::sin(t * 4.8f);
            addLight({0.0f, 3.0f, 0.0f}, Vec3{1.48f, 0.42f, 0.10f} * forge, 26.0f);
            addLight({-12.0f, 6.5f, -12.0f}, {1.35f, 0.28f, 0.08f}, 22.0f);
            addLight({ 12.0f, 6.5f,  12.0f}, {1.35f, 0.28f, 0.08f}, 22.0f);
            addLight({ 12.0f, 6.5f, -12.0f}, {1.25f, 0.64f, 0.16f}, 20.0f);
            addLight({-12.0f, 6.5f,  12.0f}, {1.25f, 0.64f, 0.16f}, 20.0f);
        } else if (gs.map.id == MapId::SolarCanyon) {
            // Solar Canyon: Warm golden desert sunlight & sandstone canyon bounce!
            addLight({0.0f, 16.0f, 0.0f}, {1.28f, 1.05f, 0.72f}, 42.0f);
            addLight({-22.0f, 9.0f, -16.0f}, {1.15f, 0.78f, 0.44f}, 28.0f);
            addLight({ 22.0f, 9.0f,  16.0f}, {1.15f, 0.78f, 0.44f}, 28.0f);
            addLight({ 20.0f, 8.5f, -18.0f}, {0.42f, 0.86f, 1.12f}, 24.0f);
            addLight({-20.0f, 8.5f,  18.0f}, {1.05f, 0.64f, 0.34f}, 24.0f);
        } else {
            // Neon Dockyard
            float neonPulse = 0.92f + 0.10f * std::sin(t * 4.0f);
            addLight({0.0f, 10.0f, 0.0f}, Vec3{0.18f, 0.96f, 0.92f} * neonPulse, 28.0f);
            addLight({-18.0f, 8.0f, -16.0f}, {1.10f, 0.48f, 0.16f}, 24.0f);
            addLight({ 18.0f, 8.0f,  16.0f}, {0.96f, 0.24f, 0.86f}, 24.0f);
            addLight({ 18.0f, 8.0f, -16.0f}, {0.20f, 0.90f, 1.18f}, 22.0f);
            addLight({-18.0f, 8.0f,  16.0f}, {0.32f, 1.00f, 0.58f}, 22.0f);
        }

        // 9. Jump pads & teleporters
        for (const auto& tp : gs.map.teleporters) {
            addLight(tp.entryPos + Vec3{0, 1.0f, 0}, tp.color * 0.95f, 9.0f);
        }
        for (const auto& jp : gs.map.jumpPads) {
            addLight(jp.pos + Vec3{0, 0.7f, 0}, {0.18f, 0.95f, 0.78f}, 7.5f);
        }

        rfgl::glUniform1i(uLightCount, count);
        if (count > 0) {
            rfgl::glUniform3fv(uLightPos, count, lPos.data());
            rfgl::glUniform3fv(uLightColor, count, lCol.data());
            rfgl::glUniform1fv(uLightRadius, count, lRad.data());
        }
    }

    // ------------------------------------------------------------------------
    // 3D Pickable / 3rd-Person / Armory Showcase Weapon Models (ALL 12 WEAPONS + 5 SKINS!)
    // ------------------------------------------------------------------------

    void renderPickupWeaponModel(WeaponType wt, const Mat4& base, float t, int skinIdx = 0) {
        GLuint metalTex  = texOf(TexId::WeaponMetal);
        GLuint hazardTex = texOf(TexId::HazardStripe);
        GLuint orangeTex = texOf(TexId::TrimOrange);
        GLuint cyanTex   = texOf(TexId::TrimCyan);
        const WeaponSkinStyle sk = getWeaponSkinStyle(skinIdx, t);
        const Vec3 baseAccent = WEAPON_TABLE[std::clamp(static_cast<int>(wt), 0, WEAPON_COUNT - 1)].accentColor;
        const Vec3 accent = sk.overrideTrim ? sk.trimCol : baseAccent;
        const Vec3 rimC = (sk.rimStrength > 0.01f) ? sk.rimCol : accent;
        const float rimS = (sk.rimStrength > 0.01f) ? sk.rimStrength : 0.80f;
        const float emB = sk.emissiveBoost;
        auto bodyCol = [&](const Vec3& c) -> Vec3 { return c * sk.bodyMul; };
        float pulse = 0.84f + 0.16f * std::sin(t * 9.0f);

        switch (wt) {
            case WeaponType::Shotgun: {
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.01f, 0.14f}) * Mat4::scale({0.21f, 0.20f, 0.44f}),
                         metalTex, bodyCol({0.62f, 0.64f, 0.70f}), 0.14f + emB, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({-0.06f, 0.05f, -0.26f}) * Mat4::scale({0.085f, 0.085f, 0.66f}),
                         metalTex, bodyCol({0.48f, 0.52f, 0.58f}), 0.12f + emB, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({ 0.06f, 0.05f, -0.26f}) * Mat4::scale({0.085f, 0.085f, 0.66f}),
                         metalTex, bodyCol({0.48f, 0.52f, 0.58f}), 0.12f + emB, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.055f, -0.18f}) * Mat4::scale({0.20f, 0.11f, 0.34f}),
                         orangeTex, accent * pulse, 0.55f, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.10f, -0.10f}) * Mat4::scale({0.06f, 0.035f, 0.36f}),
                         whiteTex, accent * pulse, 0.95f);
                break;
            }
            case WeaponType::PulseRifle: {
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.0f, 0.10f}) * Mat4::scale({0.20f, 0.22f, 0.56f}),
                         metalTex, bodyCol({0.46f, 0.50f, 0.58f}), 0.12f + emB, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.06f, -0.30f}) * Mat4::scale({0.11f, 0.07f, 0.52f}),
                         metalTex, bodyCol({0.74f, 0.76f, 0.84f}), 0.12f + emB, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.05f, -0.26f}) * Mat4::scale({0.10f, 0.06f, 0.44f}),
                         metalTex, bodyCol({0.62f, 0.65f, 0.72f}), 0.10f + emB, 0.0f, 1.0f, rimC, rimS * 0.8f);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.01f, -0.06f}) * Mat4::scale({0.23f, 0.06f, 0.38f}),
                         whiteTex, accent * pulse, 1.0f);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.15f, 0.04f}) * Mat4::scale({0.14f, 0.09f, 0.16f}),
                         whiteTex, accent * pulse, 0.90f);
                break;
            }
            case WeaponType::Rocket: {
                drawMesh(hexMesh, base * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.34f, 0.96f, 0.34f}),
                         metalTex, bodyCol({0.60f, 0.62f, 0.66f}), 0.14f + emB, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.0f, -0.38f}) * Mat4::scale({0.34f, 0.34f, 0.20f}),
                         hazardTex, sk.overrideTrim ? accent : Vec3{1.0f, 0.90f, 0.32f}, 0.28f + emB, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.19f, 0.0f}) * Mat4::scale({0.14f, 0.05f, 0.48f}),
                         whiteTex, accent * pulse, 1.0f);
                break;
            }
            case WeaponType::Railgun: {
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.02f, 0.22f}) * Mat4::scale({0.20f, 0.20f, 0.42f}),
                         metalTex, bodyCol({0.62f, 0.64f, 0.76f}), 0.12f + emB, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({-0.08f, 0.03f, -0.22f}) * Mat4::scale({0.06f, 0.10f, 0.96f}),
                         metalTex, bodyCol({0.82f, 0.84f, 0.94f}), 0.12f + emB, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({ 0.08f, 0.03f, -0.22f}) * Mat4::scale({0.06f, 0.10f, 0.96f}),
                         metalTex, bodyCol({0.82f, 0.84f, 0.94f}), 0.12f + emB, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.03f, -0.22f}) * Mat4::scale({0.055f, 0.055f, 0.88f}),
                         whiteTex, accent * (1.25f * pulse), 1.0f);
                for (int i = 0; i < 3; ++i) {
                    drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.03f, -0.02f - i * 0.24f}) * Mat4::scale({0.22f, 0.13f, 0.045f}),
                             whiteTex, accent * pulse, 0.95f);
                }
                break;
            }
            case WeaponType::Plasma: {
                drawMesh(cubeMesh, base * Mat4::scale({0.24f, 0.22f, 0.68f}),
                         metalTex, bodyCol({0.58f, 0.72f, 0.84f}), 0.12f + emB, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.13f, -0.04f}) * Mat4::scale({0.12f, 0.10f, 0.42f}),
                         cyanTex, accent * (1.2f * pulse), 1.0f);
                drawMesh(cubeMesh, base * Mat4::translate({-0.14f, 0.0f, -0.06f}) * Mat4::scale({0.06f, 0.10f, 0.34f}),
                         whiteTex, accent * pulse, 1.0f);
                drawMesh(cubeMesh, base * Mat4::translate({ 0.14f, 0.0f, -0.06f}) * Mat4::scale({0.06f, 0.10f, 0.34f}),
                         whiteTex, accent * pulse, 1.0f);
                drawMesh(octaMesh, base * Mat4::translate({0.0f, 0.02f, -0.46f}) * Mat4::rotateZ(t * 8.0f) * Mat4::scale({0.20f, 0.20f, 0.20f}),
                         whiteTex, lerp(accent, {1.0f, 1.0f, 1.0f}, 0.35f), 1.0f);
                break;
            }
            case WeaponType::Lightning: {
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.02f, 0.16f}) * Mat4::scale({0.24f, 0.20f, 0.44f}),
                         metalTex, bodyCol({0.72f, 0.78f, 0.88f}), 0.15f + emB, 0.0f, 1.0f, rimC, rimS);
                for (int side = -1; side <= 1; side += 2) {
                    drawMesh(hexMesh, base * Mat4::translate({side * 0.11f, 0.04f, -0.22f}) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.10f, 0.66f, 0.10f}),
                             metalTex, bodyCol({0.86f, 0.90f, 0.98f}), 0.12f + emB, 0.0f, 1.0f, rimC, rimS);
                    for (int r = 0; r < 3; ++r) {
                        drawMesh(hexMesh, base * Mat4::translate({side * 0.11f, 0.04f, -0.02f - r * 0.18f}) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.145f, 0.04f, 0.145f}),
                                 orangeTex, sk.overrideTrim ? accent : Vec3{0.95f, 0.58f, 0.24f}, 0.35f);
                    }
                }
                drawMesh(octaMesh, base * Mat4::translate({0.0f, 0.04f, -0.34f}) * Mat4::rotateY(t * 12.0f) * Mat4::scale({0.22f * pulse, 0.22f * pulse, 0.34f}),
                         whiteTex, accent, 1.0f);
                break;
            }
            case WeaponType::Flak: {
                drawMesh(hexMesh, base * Mat4::translate({0.0f, 0.02f, 0.02f}) * Mat4::rotateZ(t * 2.5f) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.36f, 0.56f, 0.36f}),
                         orangeTex, bodyCol({1.0f, 0.68f, 0.18f}), 0.25f + emB, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.02f, -0.36f}) * Mat4::scale({0.38f, 0.28f, 0.28f}),
                         hazardTex, bodyCol({1.0f, 0.88f, 0.28f}), 0.28f + emB, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.02f, -0.46f}) * Mat4::scale({0.26f, 0.16f, 0.10f}),
                         whiteTex, accent * (1.25f * pulse), 1.0f);
                break;
            }
            case WeaponType::Grenade: {
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.02f, 0.24f}) * Mat4::scale({0.22f, 0.22f, 0.34f}),
                         metalTex, bodyCol({0.42f, 0.52f, 0.40f}), 0.12f + emB, 0.0f, 1.0f, rimC, rimS);
                Mat4 drumM = base * Mat4::translate({0.0f, 0.0f, -0.02f}) * Mat4::rotateZ(t * 1.8f);
                drawMesh(hexMesh, drumM * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.42f, 0.36f, 0.42f}),
                         hazardTex, bodyCol({0.58f, 0.92f, 0.34f}), 0.22f + emB, 0.0f, 1.0f, rimC, rimS);
                for (int c = 0; c < 6; ++c) {
                    float a = (static_cast<float>(c) / 6.0f) * TWO_PI;
                    drawMesh(cubeMesh, drumM * Mat4::translate({std::cos(a) * 0.14f, std::sin(a) * 0.14f, -0.19f}) * Mat4::scale({0.065f, 0.065f, 0.05f}),
                             whiteTex, accent * pulse, 1.0f);
                }
                drawMesh(hexMesh, base * Mat4::translate({0.0f, 0.06f, -0.34f}) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.22f, 0.42f, 0.22f}),
                         metalTex, bodyCol({0.50f, 0.58f, 0.48f}), 0.15f + emB, 0.0f, 1.0f, rimC, rimS);
                break;
            }
            case WeaponType::IonLance: {
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.02f, 0.22f}) * Mat4::scale({0.20f, 0.19f, 0.44f}),
                         metalTex, bodyCol({0.96f, 0.94f, 0.88f}), 0.16f + emB, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.02f, -0.26f}) * Mat4::scale({0.10f, 0.10f, 0.96f}),
                         metalTex, bodyCol({1.00f, 0.88f, 0.54f}), 0.20f + emB, 0.0f, 1.0f, rimC, rimS);
                for (int r = 0; r < 4; ++r) {
                    float rz = -0.02f - r * 0.20f;
                    drawMesh(ringMesh, base * Mat4::translate({0.0f, 0.02f, rz}) * Mat4::rotateX(PI * 0.5f) * Mat4::rotateY(t * 5.0f + r) * Mat4::scale({0.16f, 1.0f, 0.16f}),
                             whiteTex, accent * (1.2f * pulse), 1.0f);
                }
                drawMesh(octaMesh, base * Mat4::translate({0.0f, 0.02f, -0.74f}) * Mat4::rotateZ(t * 9.0f) * Mat4::scale({0.18f * pulse, 0.18f * pulse, 0.24f}),
                         whiteTex, lerp(accent, {1.0f, 1.0f, 1.0f}, 0.35f), 1.0f);
                break;
            }
            case WeaponType::Nova: {
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.0f, 0.20f}) * Mat4::scale({0.34f, 0.30f, 0.46f}),
                         metalTex, bodyCol({0.42f, 0.38f, 0.52f}), 0.15f + emB, 0.0f, 1.0f, rimC, rimS);
                for (int side = -1; side <= 1; side += 2) {
                    drawMesh(cubeMesh, base * Mat4::translate({side * 0.19f, 0.0f, -0.22f}) * Mat4::scale({0.09f, 0.22f, 0.70f}),
                             metalTex, bodyCol({0.58f, 0.50f, 0.72f}), 0.18f + emB, 0.0f, 1.0f, rimC, rimS);
                    drawMesh(cubeMesh, base * Mat4::translate({side * 0.14f, 0.0f, -0.24f}) * Mat4::scale({0.03f, 0.08f, 0.62f}),
                             whiteTex, accent * (1.2f * pulse), 1.0f);
                }
                Mat4 orbM = base * Mat4::translate({0.0f, 0.02f, -0.28f}) * Mat4::rotateY(t * 7.5f) * Mat4::rotateX(t * 5.0f);
                drawMesh(octaMesh, orbM * Mat4::scale({0.18f, 0.18f, 0.18f}), whiteTex, {0.06f, 0.01f, 0.10f}, 0.1f);
                drawMesh(ringMesh, orbM * Mat4::scale({0.28f * pulse, 1.0f, 0.28f * pulse}), whiteTex, accent, 1.0f);
                drawMesh(ringMesh, orbM * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.24f, 1.0f, 0.24f}), whiteTex, {1.0f, 0.84f, 0.22f}, 1.0f);
                break;
            }
            case WeaponType::DesertEagle: {
                // Iconic PS2 .50 AE Desert Eagle (Brushed-chrome angular slide + triangular heavy barrel shroud + tritium sights!)
                Vec3 chrome = bodyCol({0.88f, 0.90f, 0.94f});
                Vec3 steel  = bodyCol({0.64f, 0.68f, 0.74f});
                Vec3 dark   = bodyCol({0.16f, 0.17f, 0.20f});
                // Lower frame + heavy dust cover
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.01f, -0.02f}) * Mat4::scale({0.11f, 0.075f, 0.54f}),
                         metalTex, steel, 0.14f + emB, 0.0f, 1.0f, rimC, rimS);
                // Triangular heavy front barrel shroud (layered taper + top rail ribs)
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.045f, -0.26f}) * Mat4::scale({0.125f, 0.095f, 0.34f}),
                         metalTex, chrome, 0.18f + emB, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.098f, -0.25f}) * Mat4::scale({0.072f, 0.036f, 0.32f}),
                         metalTex, chrome * 1.05f, 0.18f + emB, 0.0f, 1.0f, rimC, rimS);
                // Top barrel Picatinny rail ribs
                for (int r = 0; r < 5; ++r) {
                    drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.122f, -0.13f - r * 0.062f}) * Mat4::scale({0.056f, 0.014f, 0.028f}),
                             texOf(TexId::MetalGrate), sk.overrideTrim ? accent : Vec3{0.42f, 0.45f, 0.50f}, sk.overrideTrim ? 0.65f : 0.10f);
                }
                // Dark muzzle bore
                drawMesh(hexMesh, base * Mat4::translate({0.0f, 0.052f, -0.43f}) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.068f, 0.03f, 0.068f}),
                         metalTex, {0.08f, 0.09f, 0.11f}, 0.0f);
                // Angular reciprocating rear slide + ejection port + rear serrations
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.062f, 0.09f}) * Mat4::scale({0.132f, 0.105f, 0.32f}),
                         metalTex, chrome, 0.18f + emB, 0.0f, 1.0f, rimC, rimS);
                drawMesh(cubeMesh, base * Mat4::translate({0.045f, 0.085f, 0.02f}) * Mat4::scale({0.05f, 0.055f, 0.11f}),
                         metalTex, {0.10f, 0.11f, 0.14f}, 0.0f);
                // Glowing green tritium front & rear iron sights!
                Vec3 sightCol = sk.overrideTrim ? accent : Vec3{0.22f, 1.00f, 0.42f};
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.132f, -0.39f}) * Mat4::scale({0.018f, 0.026f, 0.024f}),
                         whiteTex, sightCol * pulse, 1.0f);
                drawMesh(cubeMesh, base * Mat4::translate({-0.034f, 0.126f, 0.22f}) * Mat4::scale({0.018f, 0.022f, 0.022f}),
                         whiteTex, sightCol * pulse, 1.0f);
                drawMesh(cubeMesh, base * Mat4::translate({ 0.034f, 0.126f, 0.22f}) * Mat4::scale({0.018f, 0.022f, 0.022f}),
                         whiteTex, sightCol * pulse, 1.0f);
                // Trigger guard + angled ergonomic grip + checkered side panels
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.075f, -0.02f}) * Mat4::scale({0.04f, 0.07f, 0.14f}),
                         metalTex, steel, 0.10f + emB);
                Mat4 gripM = base * Mat4::translate({0.0f, -0.17f, 0.15f}) * Mat4::rotateX(-0.28f);
                drawMesh(cubeMesh, gripM * Mat4::scale({0.105f, 0.28f, 0.15f}), metalTex, steel * 0.85f, 0.10f + emB, 0.0f, 1.0f, rimC, rimS * 0.7f);
                drawMesh(cubeMesh, gripM * Mat4::scale({0.120f, 0.23f, 0.115f}), texOf(TexId::MetalGrate), dark, 0.05f);
                if (sk.overrideTrim) {
                    drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.045f, -0.08f}) * Mat4::scale({0.138f, 0.018f, 0.44f}),
                             whiteTex, accent * pulse, 0.95f);
                }
                break;
            }
            case WeaponType::Sword: {
                // Cyber Rift Katana: diamond-wrapped dark tsuka handle, glowing gold octagonal tsuba, curved chrome blade + plasma edge!
                Vec3 bladeCol = bodyCol({0.84f, 0.92f, 0.98f});
                Vec3 edgeCol  = sk.overrideTrim ? accent : Vec3{0.28f, 0.98f, 1.00f};
                Vec3 guardCol = sk.overrideTrim ? lerp(accent, {1.0f, 0.84f, 0.24f}, 0.5f) : Vec3{1.00f, 0.80f, 0.22f};
                // Wrapped tsuka handle + diamond ito wrap bands + pommel
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.01f, 0.22f}) * Mat4::scale({0.052f, 0.068f, 0.36f}),
                         metalTex, bodyCol({0.14f, 0.12f, 0.16f}), 0.05f);
                for (int w = 0; w < 5; ++w) {
                    drawMesh(octaMesh, base * Mat4::translate({0.0f, -0.01f, 0.09f + w * 0.062f}) * Mat4::scale({0.064f, 0.078f, 0.042f}),
                             whiteTex, edgeCol * 0.85f, 0.72f);
                }
                drawMesh(hexMesh, base * Mat4::translate({0.0f, -0.01f, 0.41f}) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.076f, 0.045f, 0.076f}),
                         metalTex, guardCol, 0.45f);
                // Glowing Gold Octagonal Tsuba Handguard + Habaki Collar
                drawMesh(hexMesh, base * Mat4::translate({0.0f, 0.0f, 0.02f}) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.21f, 0.036f, 0.21f}),
                         metalTex, guardCol, 0.55f, 0.0f, 1.0f, edgeCol, 1.1f);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.0f, -0.035f}) * Mat4::scale({0.046f, 0.078f, 0.075f}),
                         metalTex, guardCol * 0.9f, 0.35f);
                // Segmented slightly curved tapered chrome blade + plasma cutting edge + etched fuller strip!
                for (int seg = 0; seg < 4; ++seg) {
                    float f0 = static_cast<float>(seg) / 4.0f;
                    float segLen = 0.27f;
                    float zc = -0.19f - seg * 0.255f;
                    float yc = f0 * f0 * 0.055f;
                    float pitchCurve = f0 * 0.095f;
                    float wH = lerpf(0.076f, 0.046f, f0);
                    Mat4 sm = base * Mat4::translate({0.0f, yc, zc}) * Mat4::rotateX(pitchCurve);
                    // Chrome spine
                    drawMesh(cubeMesh, sm * Mat4::scale({0.020f, wH, segLen}),
                             metalTex, bladeCol, 0.26f + emB, 0.0f, 1.0f, rimC, rimS);
                    // Intense neon plasma cutting edge
                    drawMesh(cubeMesh, sm * Mat4::translate({0.0f, wH * 0.52f, 0.0f}) * Mat4::scale({0.012f, 0.018f, segLen * 1.02f}),
                             whiteTex, edgeCol * (1.35f * pulse), 1.0f);
                    // Etched glowing fuller strip along both sides
                    drawMesh(cubeMesh, sm * Mat4::translate({0.0f, -wH * 0.08f, 0.0f}) * Mat4::scale({0.026f, 0.014f, segLen * 0.92f}),
                             whiteTex, edgeCol * pulse, 1.0f);
                }
                // Tapered kissaki blade tip
                drawMesh(octaMesh, base * Mat4::translate({0.0f, 0.068f, -1.16f}) * Mat4::rotateX(0.14f) * Mat4::scale({0.022f, 0.052f, 0.18f}),
                         whiteTex, edgeCol * (1.25f * pulse), 1.0f);
                break;
            }
            default: break;
        }
    }

    // ------------------------------------------------------------------------
    // Animated World Fixtures (Jump Pads, Teleporters, Pickups, Active Cores!)
    // ------------------------------------------------------------------------

    void renderFixturesAndPickups(const ArenaMap& map, float t) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDepthMask(GL_FALSE);

        // Jump Pads
        for (size_t i = 0; i < map.jumpPads.size(); ++i) {
            const auto& jp = map.jumpPads[i];
            for (int k = 0; k < 2; ++k) {
                float phase = std::fmod(t * 1.4f + k * 0.5f + static_cast<float>(i) * 0.23f, 1.0f);
                float yOff = 0.08f + phase * 1.15f;
                float rad = jp.radius * (0.95f - phase * 0.22f);
                float alpha = (1.0f - phase) * 0.72f;
                Mat4 m = Mat4::translate(jp.pos + Vec3{0, yOff, 0})
                       * Mat4::rotateY(t * 2.2f)
                       * Mat4::scale({rad, 1.0f, rad});
                drawMesh(ringMesh, m, whiteTex, {0.18f, 1.0f, 0.78f}, 1.0f, 0.0f, alpha);
            }
        }

        // Teleporters
        for (size_t i = 0; i < map.teleporters.size(); ++i) {
            const auto& tp = map.teleporters[i];
            Vec3 center = tp.entryPos + Vec3{0.0f, 1.25f, 0.0f};
            Mat4 spin1 = Mat4::translate(center)
                       * Mat4::rotateY(t * 1.5f + static_cast<float>(i))
                       * Mat4::rotateX(PI * 0.5f)
                       * Mat4::scale({tp.radius * 0.92f, 1.0f, tp.radius * 0.92f});
            drawMesh(ringMesh, spin1, texOf(TexId::PortalVortex), tp.color, 1.0f, 0.0f, 0.85f);

            Mat4 spin2 = Mat4::translate(center)
                       * Mat4::rotateY(-t * 2.3f)
                       * Mat4::rotateZ(PI * 0.5f)
                       * Mat4::scale({tp.radius * 0.68f, 1.0f, tp.radius * 0.68f});
            drawMesh(ringMesh, spin2, whiteTex, tp.color * 1.2f, 1.0f, 0.0f, 0.62f);
        }

        // Weapon & Active Ability Pickup Holographic Ground Pads
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        for (size_t i = 0; i < map.pickups.size(); ++i) {
            const auto& pk = map.pickups[i];
            bool isWep = isWeaponPickup(pk.type);
            bool isAct = isActivePickup(pk.type);
            if (!isWep && !isAct) continue;
            if (isWep && hideWeaponPickups) continue;
            if (pickupHidden[static_cast<int>(pk.type)]) continue;

            Vec3 pCol = isWep
                      ? WEAPON_TABLE[static_cast<int>(weaponFromPickup(pk.type))].accentColor
                      : activeAbilityColor(activeFromPickup(pk.type));
            float baseAlpha = pk.active ? 0.88f : 0.22f;
            float pulse = 0.92f + 0.12f * std::sin(t * 4.8f + static_cast<float>(i));

            Mat4 padOuter = Mat4::translate(pk.pos + Vec3{0.0f, 0.05f, 0.0f})
                          * Mat4::rotateY(t * 1.4f + static_cast<float>(i))
                          * Mat4::scale({(isAct ? 1.08f : 0.95f) * pulse, 1.0f, (isAct ? 1.08f : 0.95f) * pulse});
            drawMesh(ringMesh, padOuter, whiteTex, pCol, 1.0f, 0.0f, baseAlpha);

            Mat4 padInner = Mat4::translate(pk.pos + Vec3{0.0f, 0.08f, 0.0f})
                          * Mat4::rotateY(-t * 2.6f)
                          * Mat4::scale({0.62f, 1.0f, 0.62f});
            drawMesh(ringMesh, padInner, whiteTex, pCol * 1.3f, 1.0f, 0.0f, baseAlpha * 0.85f);

            if (pk.active) {
                float rise = std::fmod(t * 0.95f + static_cast<float>(i) * 0.37f, 1.0f);
                Mat4 holo = Mat4::translate(pk.pos + Vec3{0.0f, 0.10f + rise * 1.25f, 0.0f})
                          * Mat4::rotateY(t * 2.0f)
                          * Mat4::scale({0.82f * (1.0f - rise * 0.30f), 1.0f, 0.82f * (1.0f - rise * 0.30f)});
                drawMesh(ringMesh, holo, whiteTex, pCol, 1.0f, 0.0f, (1.0f - rise) * 0.54f);
            }
        }

        glDepthMask(GL_TRUE);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDisable(GL_BLEND);

        // Opaque Floating Rotating Pickups (Items, 10 Weapons, AND Active Ability Cores!)
        for (size_t i = 0; i < map.pickups.size(); ++i) {
            const auto& pk = map.pickups[i];

            // Distinct solid hexagonal pedestal base beneath Active Ability Pickups (always visible)
            if (isActivePickup(pk.type)) {
                Vec3 aCol = activeAbilityColor(activeFromPickup(pk.type));
                drawMesh(hexMesh, Mat4::translate(pk.pos + Vec3{0.0f, 0.08f, 0.0f}) * Mat4::scale({1.22f, 0.16f, 1.22f}),
                         texOf(TexId::WeaponMetal), {0.32f, 0.35f, 0.44f}, 0.05f, 0.0f, 1.0f, aCol, 0.65f);
            }

            if (!pk.active) continue;
            if (pickupHidden[static_cast<int>(pk.type)]) continue;

            float phase = static_cast<float>(i) * 1.13f;
            float bob = 0.68f + std::sin(t * 3.1f + phase) * 0.16f;
            Vec3 pos = pk.pos + Vec3{0.0f, bob, 0.0f};
            float spin = t * 2.2f + phase;

            if (isWeaponPickup(pk.type)) {
                WeaponType wt = weaponFromPickup(pk.type);
                Mat4 wBase = Mat4::translate(pos + Vec3{0.0f, 0.22f, 0.0f})
                           * Mat4::rotateY(spin * 0.85f)
                           * Mat4::rotateZ(0.14f)
                           * Mat4::scale({1.22f, 1.22f, 1.22f});
                renderPickupWeaponModel(wt, wBase, t);
                continue;
            }

            if (isActivePickup(pk.type)) {
                ActiveAbilityType act = activeFromPickup(pk.type);
                Vec3 aCol = activeAbilityColor(act);
                float pulse = 1.0f + 0.12f * std::sin(t * 6.5f + phase);
                Mat4 base = Mat4::translate(pos + Vec3{0.0f, 0.26f, 0.0f});

                if (act == ActiveAbilityType::Repulsor) {
                    // Amber Repulsor core: glowing octahedron flanked by twin angled kinetic deflector shields
                    drawMesh(octaMesh, base * Mat4::rotateY(spin * 1.6f) * Mat4::scale({0.62f * pulse, 0.62f * pulse, 0.62f * pulse}),
                             whiteTex, aCol * 1.2f, 1.0f);
                    for (int side = -1; side <= 1; side += 2) {
                        drawMesh(cubeMesh, base * Mat4::rotateY(spin) * Mat4::translate({side * 0.42f, 0.0f, 0.0f}) * Mat4::scale({0.10f, 0.56f, 0.48f}),
                                 texOf(TexId::TrimOrange), aCol, 0.78f);
                    }
                    drawMesh(ringMesh, base * Mat4::rotateY(-spin * 1.5f) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.68f, 1.0f, 0.68f}),
                             whiteTex, {1.0f, 0.90f, 0.45f}, 1.0f);
                } else if (act == ActiveAbilityType::GravSlam) {
                    // Crimson-orange Grav-Slam core: heavy kinetic shock diamond + dual downward chevrons
                    drawMesh(octaMesh, base * Mat4::rotateY(spin * 1.8f) * Mat4::scale({0.78f * pulse, 1.05f * pulse, 0.78f * pulse}),
                             whiteTex, aCol * 1.15f, 1.0f);
                    drawMesh(hexMesh, base * Mat4::rotateY(-spin) * Mat4::scale({0.88f, 0.16f, 0.88f}),
                             texOf(TexId::HazardStripe), {1.0f, 0.62f, 0.22f}, 0.55f);
                    drawMesh(ringMesh, base * Mat4::translate({0.0f, -0.30f, 0.0f}) * Mat4::rotateY(spin * 2.0f) * Mat4::scale({0.74f * pulse, 1.0f, 0.74f * pulse}),
                             whiteTex, {1.0f, 0.45f, 0.20f}, 1.0f);
                } else if (act == ActiveAbilityType::ChronoField) {
                    // Violet-cyan Chrono Dome core: glowing hourglass crystal + tilted orbiting time rings!
                    drawMesh(octaMesh, base * Mat4::translate({0, 0.24f, 0}) * Mat4::rotateY(spin * 1.5f) * Mat4::scale({0.56f, 0.56f, 0.56f}),
                             whiteTex, aCol * 1.25f, 1.0f);
                    drawMesh(octaMesh, base * Mat4::translate({0, -0.24f, 0}) * Mat4::rotateY(-spin * 1.5f) * Mat4::scale({0.56f, 0.56f, 0.56f}),
                             whiteTex, {0.35f, 0.92f, 1.0f}, 1.0f);
                    drawMesh(ringMesh, base * Mat4::rotateY(spin * 1.8f) * Mat4::rotateX(0.65f) * Mat4::scale({0.86f * pulse, 1.0f, 0.86f * pulse}),
                             whiteTex, aCol, 1.0f);
                    drawMesh(ringMesh, base * Mat4::rotateY(-spin * 2.2f) * Mat4::rotateZ(0.85f) * Mat4::scale({0.72f, 1.0f, 0.72f}),
                             whiteTex, {0.42f, 0.95f, 1.0f}, 1.0f);
                } else if (act == ActiveAbilityType::Grapple) {
                    // Glowing Teal Grapple Winch: cylindrical reel drum + 3-pronged claw hook + energy core!
                    Mat4 gM = base * Mat4::rotateY(spin * 1.3f) * Mat4::rotateZ(0.28f);
                    drawMesh(hexMesh, gM * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.48f, 0.42f, 0.48f}),
                             texOf(TexId::WeaponMetal), {0.32f, 0.44f, 0.46f}, 0.18f, 0.0f, 1.0f, aCol, 1.15f);
                    drawMesh(hexMesh, gM * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.56f, 0.14f, 0.56f}),
                             whiteTex, aCol * (1.15f * pulse), 1.0f);
                    // 3 splayed claw hook prongs at the front!
                    for (int p = 0; p < 3; ++p) {
                        float pa = (static_cast<float>(p) / 3.0f) * TWO_PI;
                        Mat4 prong = gM * Mat4::translate({0.0f, 0.0f, -0.30f}) * Mat4::rotateZ(pa)
                                   * Mat4::translate({0.0f, 0.18f, -0.08f}) * Mat4::rotateX(-0.55f);
                        drawMesh(octaMesh, prong * Mat4::scale({0.10f, 0.36f, 0.10f}),
                                 whiteTex, lerp(aCol, {1.0f, 1.0f, 1.0f}, 0.35f), 1.0f);
                    }
                    drawMesh(ringMesh, base * Mat4::rotateY(-spin * 2.0f) * Mat4::scale({0.78f * pulse, 1.0f, 0.78f * pulse}),
                             whiteTex, aCol, 1.0f);
                } else if (act == ActiveAbilityType::DoubleJump) {
                    // Glowing Gold Twin Jet-Boots / Thruster Pods!
                    Mat4 jM = base * Mat4::rotateY(spin * 1.4f);
                    for (int side = -1; side <= 1; side += 2) {
                        Mat4 pod = jM * Mat4::translate({side * 0.24f, 0.04f, 0.0f}) * Mat4::rotateZ(side * -0.18f);
                        drawMesh(hexMesh, pod * Mat4::scale({0.26f, 0.52f, 0.26f}),
                                 texOf(TexId::WeaponMetal), {0.72f, 0.60f, 0.26f}, 0.24f, 0.0f, 1.0f, aCol, 1.15f);
                        drawMesh(hexMesh, pod * Mat4::translate({0.0f, 0.10f, 0.0f}) * Mat4::scale({0.30f, 0.12f, 0.30f}),
                                 whiteTex, aCol * pulse, 1.0f);
                        // Downward glowing jet thruster exhaust flame!
                        float flH = 0.34f + 0.14f * std::sin(t * 24.0f + side);
                        drawMesh(octaMesh, pod * Mat4::translate({0.0f, -0.36f, 0.0f}) * Mat4::scale({0.18f, flH, 0.18f}),
                                 whiteTex, {1.0f, 0.94f, 0.45f}, 1.0f);
                    }
                    drawMesh(cubeMesh, jM * Mat4::translate({0.0f, 0.16f, 0.0f}) * Mat4::scale({0.46f, 0.10f, 0.14f}),
                             texOf(TexId::TrimOrange), aCol, 0.75f);
                    drawMesh(ringMesh, base * Mat4::translate({0.0f, -0.34f, 0.0f}) * Mat4::rotateY(spin * 2.2f) * Mat4::scale({0.76f * pulse, 1.0f, 0.76f * pulse}),
                             whiteTex, aCol, 1.0f);
                } else {
                    // Electric Cyan Aegis Shield core: hexagonal crest + glowing translucent mini barrier bubble!
                    drawMesh(hexMesh, base * Mat4::rotateY(spin * 1.2f) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.76f * pulse, 0.16f, 0.76f * pulse}),
                             texOf(TexId::TrimCyan), aCol * 1.15f, 0.85f);
                    drawMesh(octaMesh, base * Mat4::rotateY(-spin * 2.0f) * Mat4::scale({0.42f, 0.52f, 0.42f}),
                             whiteTex, {0.88f, 1.0f, 1.0f}, 1.0f);
                    glEnable(GL_BLEND);
                    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
                    glDepthMask(GL_FALSE);
                    drawMesh(sphereMesh, base * Mat4::rotateY(spin) * Mat4::scale({0.54f * pulse, 0.54f * pulse, 0.54f * pulse}),
                             whiteTex, aCol, 0.85f, 0.0f, 0.34f, {0.65f, 1.0f, 1.0f}, 1.5f);
                    glDepthMask(GL_TRUE);
                    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                    glDisable(GL_BLEND);
                }
                continue;
            }

            switch (pk.type) {
                case PickupType::HealthSmall: {
                    Mat4 base = Mat4::translate(pos) * Mat4::rotateY(spin);
                    drawMesh(cubeMesh, base * Mat4::scale({0.46f, 0.46f, 0.46f}),
                             texOf(TexId::CrateHealth), {1.0f, 1.0f, 1.0f}, 0.18f);
                    drawMesh(cubeMesh, base * Mat4::scale({0.52f, 0.12f, 0.12f}),
                             whiteTex, {0.22f, 1.0f, 0.42f}, 1.0f);
                    drawMesh(cubeMesh, base * Mat4::scale({0.12f, 0.52f, 0.12f}),
                             whiteTex, {0.22f, 1.0f, 0.42f}, 1.0f);
                    break;
                }
                case PickupType::MegaHealth: {
                    float pulse = 1.0f + 0.10f * std::sin(t * 5.2f);
                    Mat4 base = Mat4::translate(pos + Vec3{0, 0.22f, 0});
                    drawMesh(octaMesh,
                             base * Mat4::rotateY(spin * 1.3f) * Mat4::scale({0.78f * pulse, 1.18f * pulse, 0.78f * pulse}),
                             whiteTex, {0.15f, 1.0f, 0.68f}, 0.95f);
                    drawMesh(ringMesh,
                             base * Mat4::rotateY(-spin * 1.6f) * Mat4::rotateX(0.45f) * Mat4::scale({0.78f, 1.0f, 0.78f}),
                             whiteTex, {0.35f, 1.0f, 0.88f}, 1.0f);
                    break;
                }
                case PickupType::ArmorShard: {
                    Mat4 base = Mat4::translate(pos) * Mat4::rotateY(spin * 1.2f) * Mat4::rotateZ(0.32f);
                    drawMesh(hexMesh, base * Mat4::scale({0.52f, 0.16f, 0.52f}),
                             texOf(TexId::TrimCyan), {0.35f, 0.88f, 1.0f}, 0.45f);
                    drawMesh(cubeMesh, base * Mat4::scale({0.22f, 0.22f, 0.22f}),
                             whiteTex, {0.65f, 0.96f, 1.0f}, 0.95f);
                    break;
                }
                case PickupType::MegaArmor: {
                    float pulse = 1.0f + 0.08f * std::sin(t * 4.5f);
                    Mat4 base = Mat4::translate(pos + Vec3{0, 0.18f, 0}) * Mat4::rotateY(spin) * Mat4::rotateX(0.35f);
                    drawMesh(hexMesh, base * Mat4::scale({0.86f * pulse, 0.24f, 0.86f * pulse}),
                             texOf(TexId::TrimOrange), {1.0f, 0.76f, 0.18f}, 0.55f);
                    drawMesh(hexMesh, base * Mat4::scale({0.52f, 0.34f, 0.52f}),
                             whiteTex, {0.25f, 0.92f, 1.0f}, 0.95f);
                    break;
                }
                case PickupType::AmmoPack: {
                    Mat4 base = Mat4::translate(pos) * Mat4::rotateY(spin * 0.9f);
                    drawMesh(cubeMesh, base * Mat4::scale({0.58f, 0.38f, 0.44f}),
                             texOf(TexId::CrateAmmo), {1.0f, 0.95f, 0.85f}, 0.12f);
                    drawMesh(cubeMesh, base * Mat4::translate({0, 0.21f, 0}) * Mat4::scale({0.54f, 0.06f, 0.14f}),
                             texOf(TexId::HazardStripe), {1.0f, 0.85f, 0.25f}, 0.35f);
                    break;
                }
                case PickupType::QuadDamage: {
                    float pulse = 1.0f + 0.14f * std::sin(t * 7.0f);
                    Mat4 base = Mat4::translate(pos + Vec3{0, 0.32f, 0});
                    drawMesh(octaMesh,
                             base * Mat4::rotateY(spin * 2.0f) * Mat4::scale({0.95f * pulse, 1.45f * pulse, 0.95f * pulse}),
                             whiteTex, {1.0f, 0.82f, 0.12f}, 1.0f);
                    drawMesh(octaMesh,
                             base * Mat4::rotateY(-spin * 2.5f) * Mat4::rotateZ(PI * 0.5f) * Mat4::scale({0.62f, 1.15f, 0.62f}),
                             whiteTex, {1.0f, 0.95f, 0.55f}, 1.0f);
                    drawMesh(ringMesh,
                             base * Mat4::rotateY(spin * 1.7f) * Mat4::rotateX(0.65f) * Mat4::scale({1.05f, 1.0f, 1.05f}),
                             whiteTex, {1.0f, 0.72f, 0.10f}, 1.0f);
                    break;
                }
                default: break;
            }
        }
    }

    // ------------------------------------------------------------------------
    // CTF Glowing 3D Energy Flags (Home Pedestals, Waving Banners, Carrier Sky-Beacons!)
    // ------------------------------------------------------------------------

    void renderCTFFlags(const GameState& gs, float t) {
        if (!isCtfMode(gs.battleMode)) return;

        for (int idx = 0; idx < 2; ++idx) {
            const FlagState& fl = gs.flags[idx];
            const Vec3 fCol = (idx == 0) ? Vec3{1.00f, 0.16f, 0.22f} : Vec3{0.16f, 0.68f, 1.00f};
            const Vec3 fBright = lerp(fCol, {1.0f, 1.0f, 1.0f}, 0.35f);
            float pulse = 0.84f + 0.16f * std::sin(t * 7.5f + idx * 2.2f);

            // 1. Home Flag Base Pedestal (always visible!)
            drawMesh(hexMesh, Mat4::translate(fl.homePos + Vec3{0.0f, 0.10f, 0.0f}) * Mat4::scale({1.65f, 0.20f, 1.65f}),
                     texOf(TexId::WeaponMetal), {0.26f, 0.28f, 0.34f}, 0.08f, 0.0f, 1.0f, fCol, 1.15f);
            drawMesh(hexMesh, Mat4::translate(fl.homePos + Vec3{0.0f, 0.21f, 0.0f}) * Mat4::scale({1.15f, 0.08f, 1.15f}),
                     whiteTex, fCol * (fl.atHome ? 1.1f : 0.45f), fl.atHome ? 0.90f : 0.40f);

            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE);
            glDepthMask(GL_FALSE);
            float ringAlpha = fl.atHome ? 0.85f : (0.35f + 0.35f * std::sin(t * 12.0f));
            drawMesh(ringMesh, Mat4::translate(fl.homePos + Vec3{0.0f, 0.12f, 0.0f}) * Mat4::rotateY(t * 1.6f) * Mat4::scale({1.35f, 1.0f, 1.35f}),
                     whiteTex, fCol, 1.0f, 0.0f, ringAlpha);
            glDepthMask(GL_TRUE);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDisable(GL_BLEND);

            // 2. Render Flag Pole + Waving Banner + Crystal (Home, Dropped, OR Carried!)
            bool carried = (fl.carrierId >= 0);
            const Fighter* carrier = carried ? gs.getFighterById(fl.carrierId) : nullptr;
            if (carried && carrier && carrier->id == gs.player.id && gs.screen == GameScreen::Playing) {
                // Local player is carrying this flag in 1st person: don't occlude camera!
                continue;
            }

            Mat4 poleRoot;
            Vec3 beaconPos = fl.pos;
            float bannerScale = 1.0f;
            if (carried && carrier && carrier->alive) {
                Vec3 backDir{-std::sin(carrier->yaw), 0.0f, std::cos(carrier->yaw)};
                Vec3 mountPos = carrier->pos + Vec3{0.0f, 0.72f, 0.0f} + backDir * 0.38f;
                poleRoot = Mat4::translate(mountPos) * Mat4::rotateY(-carrier->yaw) * Mat4::rotateX(-0.22f);
                beaconPos = carrier->pos + Vec3{0.0f, 0.5f, 0.0f};
                bannerScale = 0.86f;
            } else {
                float hover = fl.atHome ? 0.24f : (0.35f + 0.14f * std::sin(t * 5.2f));
                poleRoot = Mat4::translate(fl.pos + Vec3{0.0f, hover, 0.0f}) * Mat4::rotateY(t * (fl.atHome ? 0.55f : 1.85f));
                beaconPos = fl.pos;
            }

            // Pole shaft + glowing finial diamond
            drawMesh(hexMesh, poleRoot * Mat4::translate({0.0f, 1.35f * bannerScale, 0.0f}) * Mat4::scale({0.085f, 2.70f * bannerScale, 0.085f}),
                     texOf(TexId::WeaponMetal), {0.86f, 0.90f, 0.96f}, 0.25f, 0.0f, 1.0f, fCol, 1.2f);
            drawMesh(octaMesh, poleRoot * Mat4::translate({0.0f, 2.82f * bannerScale, 0.0f}) * Mat4::rotateY(t * 4.5f) * Mat4::scale({0.34f * pulse, 0.56f * pulse, 0.34f * pulse}),
                     whiteTex, fBright, 1.0f);

            // Animated Multi-Segment Waving PS2 Energy Banner!
            constexpr int SEGS = 4;
            for (int seg = 0; seg < SEGS; ++seg) {
                float u = static_cast<float>(seg) / static_cast<float>(SEGS);
                float segW = 0.30f * bannerScale;
                float segH = (0.86f - u * 0.14f) * bannerScale;
                float waveZ = std::sin(t * 9.5f - seg * 0.95f + idx * 1.7f) * (0.04f + u * 0.14f);
                float xOff = (0.18f + seg * 0.27f) * bannerScale;
                float yOff = (2.18f - u * 0.05f) * bannerScale;
                Vec3 segCol = (seg % 2 == 0) ? (fCol * (1.05f * pulse)) : (fBright * pulse);
                drawMesh(cubeMesh, poleRoot * Mat4::translate({xOff, yOff, waveZ}) * Mat4::rotateY(waveZ * 1.2f) * Mat4::scale({segW, segH, 0.045f}),
                         whiteTex, segCol, 1.0f, 0.0f, 1.0f, fBright, 1.0f);
            }

            // 3. Tall Vertical Glowing Sky-Beacon Beam when Carried (or shorter pulse when Dropped!)
            if (carried || !fl.atHome) {
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE);
                glDepthMask(GL_FALSE);
                glDisable(GL_CULL_FACE);

                float beamH = carried ? 34.0f : 12.0f;
                float beamW = carried ? (0.28f + 0.08f * std::sin(t * 14.0f)) : 0.22f;
                float beamA = carried ? 0.52f : (0.36f + 0.22f * std::sin(t * 11.0f));
                // Inner crisp core beam
                drawMesh(cubeMesh, Mat4::translate(beaconPos + Vec3{0.0f, beamH * 0.5f, 0.0f}) * Mat4::rotateY(t * 2.5f) * Mat4::scale({beamW * 0.45f, beamH, beamW * 0.45f}),
                         whiteTex, fBright, 1.0f, 0.0f, beamA * 1.25f);
                // Outer glowing halo beam
                drawMesh(cubeMesh, Mat4::translate(beaconPos + Vec3{0.0f, beamH * 0.5f, 0.0f}) * Mat4::rotateY(-t * 1.8f) * Mat4::scale({beamW * 1.45f, beamH, beamW * 1.45f}),
                         whiteTex, fCol, 1.0f, 0.0f, beamA * 0.55f);

                // Pulsing tracking rings around carrier or dropped flag!
                for (int r = 0; r < 2; ++r) {
                    float ph = std::fmod(t * 1.5f + r * 0.5f, 1.0f);
                    float rr = (carried ? 1.15f : 0.95f) + ph * 0.65f;
                    drawMesh(ringMesh, Mat4::translate(beaconPos + Vec3{0.0f, 0.15f + ph * 2.6f, 0.0f}) * Mat4::rotateY(t * 3.0f) * Mat4::scale({rr, 1.0f, rr}),
                             whiteTex, fCol, 1.0f, 0.0f, (1.0f - ph) * 0.72f);
                }

                glEnable(GL_CULL_FACE);
                glDepthMask(GL_TRUE);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                glDisable(GL_BLEND);
            }
        }
    }

    // ------------------------------------------------------------------------
    // Articulated 3D Customizable Cyber-Fighter Model
    // (6 Chassis Styles x 6 Visor Styles x 4 Auras x 10 Weapons x Aegis Shield!)
    // Used in-game (bots & human friends), Customize screen, AND Intro Cinematic!
    // ------------------------------------------------------------------------

    void renderFighterModel(const Fighter& f, const RenderSettings& settings, float t,
                            bool isShowcase = false, const Mat4* overrideRoot = nullptr, int victoryPose = -1) {
        if (!isShowcase && (!f.alive || f.isSpectator)) return;

        const int chassis = std::clamp(f.custom.chassisStyle, 0, CHASSIS_COUNT - 1);
        const int visor   = std::clamp(f.custom.visorStyle,   0, VISOR_COUNT - 1);
        const int aura    = std::clamp(f.custom.auraStyle,    0, AURA_COUNT - 1);

        float flash = isShowcase ? 0.0f : clampf(f.hitFlashTimer * 6.5f, 0.0f, 1.0f);
        float speedNorm = (isShowcase || f.isSliding) ? 0.0f : clampf(lengthXZ(f.vel) / 9.0f, 0.0f, 1.15f);
        float stride = isShowcase ? 0.0f : (std::sin(f.animWalkPhase) * 0.62f * speedNorm);
        float bobY = isShowcase ? (std::sin(t * 2.4f + static_cast<float>(f.id)) * 0.02f)
                                : (std::fabs(std::cos(f.animWalkPhase)) * 0.055f * speedNorm);
        float slideSquash = (!isShowcase && f.isSliding) ? 0.72f : 1.0f;

        // Victory Pose root vertical offsets!
        float poseHoverY = 0.0f;
        if (victoryPose == 3) {
            // LEVITATE: serene floating hover above pedestal!
            poseHoverY = 0.44f + std::sin(t * 3.0f) * 0.10f;
        } else if (victoryPose == 4) {
            // OVERLORD THRONE: seated on hovering cyber-throne!
            poseHoverY = 0.16f + std::sin(t * 1.8f) * 0.03f;
        } else if (victoryPose == 2) {
            // ARMS RAISED: celebratory triumphant bounce!
            poseHoverY = std::fabs(std::sin(t * 3.6f)) * 0.06f;
        }

        Vec3 armorCol = (!f.isBot || isShowcase) ? f.custom.armorColor() : f.accentColor;
        if (!isShowcase && (f.team == 1 || f.team == 2)) {
            armorCol = lerp(armorCol, teamColorFor(f.team), 0.72f);
        }
        Vec3 visorCol = (!f.isBot || isShowcase)
                      ? f.custom.visorColor()
                      : ((f.custom.visorColorIdx != 3 || f.custom.armorColorIdx != 1)
                            ? f.custom.visorColor()
                            : lerp(f.accentColor, {1.0f, 0.96f, 0.85f}, 0.30f));

        float rimStr = isShowcase ? 0.95f : (settings.enemyHighVis ? 1.55f : 0.48f);
        Vec3 rimCol = (f.quadTimer > 0.0f) ? Vec3{1.0f, 0.86f, 0.18f} : armorCol;

        // Glowing ground ring beneath fighter feet during live matches
        if (!isShowcase) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE);
            glDepthMask(GL_FALSE);
            float ringAlpha = settings.enemyHighVis ? 0.78f : 0.30f;
            float ringRad = settings.enemyHighVis ? 0.88f : 0.68f;
            Mat4 gRing = Mat4::translate(f.pos + Vec3{0.0f, 0.05f, 0.0f})
                       * Mat4::rotateY(t * 2.4f + static_cast<float>(f.id))
                       * Mat4::scale({ringRad, 1.0f, ringRad});
            drawMesh(ringMesh, gRing, whiteTex, rimCol, 1.0f, flash, ringAlpha);
            glDepthMask(GL_TRUE);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDisable(GL_BLEND);
        }

        Mat4 baseRoot = overrideRoot
                      ? (*overrideRoot)
                      : (Mat4::translate(f.pos) * Mat4::rotateY(-f.yaw));
        Mat4 root = baseRoot
                  * Mat4::translate({0.0f, bobY + poseHoverY, 0.0f})
                  * Mat4::scale({1.0f, slideSquash, 1.0f});
        if (victoryPose == 4) {
            // Slight regal lean back on the Overlord Throne
            root = root * Mat4::rotateX(-0.08f);
        }

        GLuint armorTex = texOf(TexId::CyberArmorBot);
        GLuint metalTex = texOf(TexId::WeaponMetal);
        Vec3 armorTint = (f.quadTimer > 0.0f)
                       ? Vec3{1.18f, 0.96f, 0.45f}
                       : lerp(Vec3{0.78f, 0.82f, 0.88f}, armorCol, isShowcase ? 0.62f : (settings.enemyHighVis ? 0.45f : 0.30f));
        Vec3 darkTint = lerp(Vec3{0.28f, 0.30f, 0.36f}, armorCol, 0.14f);
        Vec3 emArmor  = armorCol * (isShowcase ? 1.15f : (settings.enemyHighVis ? 1.25f : 1.0f));
        Vec3 emVisor  = visorCol * 1.25f;

        // ---- Victory Pose 4: OVERLORD THRONE Geometry ----
        if (victoryPose == 4) {
            Mat4 th = baseRoot * Mat4::translate({0.0f, 0.06f, 0.14f});
            Vec3 throneDark = {0.14f, 0.12f, 0.18f};
            Vec3 throneGold = lerp({1.00f, 0.78f, 0.20f}, emArmor, 0.32f);
            // Seat base + glowing hover crystal beneath
            drawMesh(cubeMesh, th * Mat4::translate({0.0f, 0.66f, -0.04f}) * Mat4::scale({0.98f, 0.18f, 0.82f}),
                     metalTex, throneDark, 0.08f, 0.0f, 1.0f, throneGold, 1.1f);
            drawMesh(octaMesh, th * Mat4::translate({0.0f, 0.34f, -0.04f}) * Mat4::rotateY(t * 2.2f) * Mat4::scale({0.46f, 0.56f, 0.46f}),
                     whiteTex, emArmor, 1.0f);
            // High spiked angular throne backrest
            drawMesh(cubeMesh, th * Mat4::translate({0.0f, 1.48f, 0.30f}) * Mat4::scale({0.96f, 1.54f, 0.16f}),
                     armorTex, throneDark, 0.10f, 0.0f, 1.0f, throneGold, 1.2f);
            drawMesh(cubeMesh, th * Mat4::translate({0.0f, 1.56f, 0.21f}) * Mat4::scale({0.14f, 1.28f, 0.04f}),
                     whiteTex, throneGold, 1.0f);
            for (int side = -1; side <= 1; side += 2) {
                // Armrests
                drawMesh(cubeMesh, th * Mat4::translate({side * 0.52f, 0.94f, -0.04f}) * Mat4::scale({0.14f, 0.44f, 0.76f}),
                         metalTex, throneDark, 0.08f, 0.0f, 1.0f, throneGold, 1.0f);
                drawMesh(cubeMesh, th * Mat4::translate({side * 0.52f, 1.17f, -0.04f}) * Mat4::scale({0.16f, 0.04f, 0.78f}),
                         whiteTex, throneGold, 0.95f);
                // Crown spikes atop throne backrest
                drawMesh(octaMesh, th * Mat4::translate({side * 0.38f, 2.38f, 0.30f}) * Mat4::rotateZ(side * -0.20f) * Mat4::scale({0.16f, 0.52f, 0.16f}),
                         whiteTex, throneGold, 1.0f);
            }
            drawMesh(octaMesh, th * Mat4::translate({0.0f, 2.52f, 0.30f}) * Mat4::scale({0.20f, 0.64f, 0.18f}),
                     whiteTex, emVisor, 1.0f);
        }

        // ---- Victory Pose 3: LEVITATE Glowing Energy Rings Beneath Feet ----
        if (victoryPose == 3) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE);
            glDepthMask(GL_FALSE);
            for (int r = 0; r < 2; ++r) {
                float ph = std::fmod(t * 1.1f + r * 0.5f, 1.0f);
                float rr = 0.68f + ph * 0.35f;
                drawMesh(ringMesh, baseRoot * Mat4::translate({0.0f, 0.12f + ph * 0.42f, 0.0f}) * Mat4::rotateY(t * 3.0f) * Mat4::scale({rr, 1.0f, rr}),
                         whiteTex, (r == 0) ? emVisor : emArmor, 1.0f, 0.0f, (1.0f - ph) * 0.85f);
            }
            glDepthMask(GL_TRUE);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDisable(GL_BLEND);
        }

        Vec3 coreColor = (f.quadTimer > 0.0f)        ? Vec3{1.0f, 0.88f, 0.16f}
                       : (f.blinkActiveTimer > 0.0f) ? Vec3{0.18f, 0.98f, 1.0f}
                                                     : emVisor;

        // Chassis proportion multipliers (0:Gladiator, 1:Recon, 2:Titan, 3:Samurai, 4:Phantom, 5:Overlord)
        float legW     = (chassis == 1 || chassis == 4) ? 0.86f : (chassis == 2 || chassis == 5) ? 1.20f : 1.0f;
        float torsoW   = (chassis == 1) ? 0.84f : (chassis == 2) ? 1.24f : (chassis == 3) ? 1.04f : (chassis == 4) ? 0.88f : (chassis == 5) ? 1.18f : 1.0f;
        float torsoD   = (chassis == 1 || chassis == 4) ? 0.86f : (chassis == 2 || chassis == 5) ? 1.22f : 1.0f;
        float shOffX   = (chassis == 1 || chassis == 4) ? 0.40f : (chassis == 2 || chassis == 5) ? 0.54f : (chassis == 3) ? 0.48f : 0.44f;

        // ---- 1. Articulated Armored Legs ----
        for (int side = -1; side <= 1; side += 2) {
            float legAng = (side < 0) ? stride : -stride;
            float legSplay = 0.0f;
            if (victoryPose == 0) {
                legSplay = side * -0.10f; // Wide heroic power stance
            } else if (victoryPose == 3) {
                legAng = (side < 0) ? 0.34f : -0.18f; // Floating mystic legs
                legSplay = side * -0.06f;
            } else if (victoryPose == 4) {
                legAng = 1.18f; // Seated forward on throne!
                legSplay = side * -0.12f;
            }
            float hipX = side * ((chassis == 2 || chassis == 5) ? 0.23f : 0.20f);
            Mat4 hip = root * Mat4::translate({hipX, 0.84f, 0.0f}) * Mat4::rotateZ(legSplay) * Mat4::rotateX(legAng);
            drawMesh(cubeMesh, hip * Mat4::translate({0.0f, -0.22f, 0.0f}) * Mat4::scale({0.23f * legW, 0.44f, 0.24f * legW}),
                     armorTex, armorTint, 0.0f, flash, 1.0f, rimCol, rimStr);
            // Glowing knee guard
            drawMesh(cubeMesh, hip * Mat4::translate({0.0f, -0.43f, -0.11f * legW}) * Mat4::scale({0.21f * legW, 0.14f, 0.12f}),
                     whiteTex, emArmor, 0.95f, flash);
            // Shin + Boot (bent downward cleanly when seated on Overlord Throne!)
            Mat4 shinM = (victoryPose == 4)
                       ? (hip * Mat4::translate({0.0f, -0.42f, 0.0f}) * Mat4::rotateX(-1.12f) * Mat4::translate({0.0f, 0.42f, 0.0f}))
                       : hip;
            drawMesh(cubeMesh, shinM * Mat4::translate({0.0f, -0.62f, 0.02f}) * Mat4::scale({0.21f * legW, 0.38f, 0.23f * legW}),
                     armorTex, darkTint, 0.0f, flash, 1.0f, rimCol, rimStr);
            drawMesh(cubeMesh, shinM * Mat4::translate({0.0f, -0.78f, -0.05f}) * Mat4::scale({0.24f * legW, 0.14f, 0.35f * legW}),
                     metalTex, darkTint, 0.0f, flash, 1.0f, rimCol, rimStr);
            if (chassis == 3 || chassis == 5) {
                // Samurai tasset skirts / Overlord armored war-plates!
                drawMesh(cubeMesh, hip * Mat4::translate({side * 0.12f, -0.10f, 0.0f}) * Mat4::rotateZ(side * -0.20f) * Mat4::scale({0.06f, 0.28f, 0.30f}),
                         armorTex, armorTint * 1.12f, 0.05f, flash, 1.0f, rimCol, rimStr);
            }
        }

        // ---- 2. Pelvis / Waist ----
        drawMesh(cubeMesh, root * Mat4::translate({0.0f, 0.86f, 0.0f}) * Mat4::scale({0.54f * torsoW, 0.18f, 0.34f * torsoD}),
                 metalTex, darkTint, 0.0f, flash, 1.0f, rimCol, rimStr);

        // ---- 3. Chassis-Specific Torso & Chestplate ----
        drawMesh(cubeMesh, root * Mat4::translate({0.0f, 1.19f, 0.0f}) * Mat4::scale({0.64f * torsoW, 0.56f, 0.40f * torsoD}),
                 armorTex, armorTint, 0.0f, flash, 1.0f, rimCol, rimStr);

        if (chassis == 0) {
            // GLADIATOR: Balanced sculpted upper chestplate + glowing central reactor core
            drawMesh(cubeMesh, root * Mat4::translate({0.0f, 1.32f, -0.06f}) * Mat4::scale({0.72f, 0.26f, 0.38f}),
                     armorTex, armorTint * 1.08f, 0.0f, flash, 1.0f, rimCol, rimStr);
            drawMesh(cubeMesh, root * Mat4::translate({0.0f, 1.22f, -0.22f}) * Mat4::scale({0.25f, 0.22f, 0.07f}),
                     whiteTex, coreColor, 1.0f, flash);
        } else if (chassis == 1) {
            // RECON: Sleek V-tapered tactical vest + angled aero chest chevrons
            drawMesh(cubeMesh, root * Mat4::translate({0.0f, 1.30f, -0.06f}) * Mat4::scale({0.58f, 0.24f, 0.32f}),
                     metalTex, armorTint * 1.10f, 0.05f, flash, 1.0f, rimCol, rimStr);
            drawMesh(octaMesh, root * Mat4::translate({0.0f, 1.24f, -0.21f}) * Mat4::scale({0.22f, 0.26f, 0.10f}),
                     whiteTex, coreColor, 1.0f, flash);
            // Sleek dorsal aero wing fins on back!
            for (int side = -1; side <= 1; side += 2) {
                drawMesh(cubeMesh, root * Mat4::translate({side * 0.24f, 1.38f, 0.28f}) * Mat4::rotateZ(side * -0.42f) * Mat4::rotateX(0.25f) * Mat4::scale({0.06f, 0.44f, 0.18f}),
                         armorTex, armorTint, 0.08f, flash, 1.0f, rimCol, rimStr);
                drawMesh(cubeMesh, root * Mat4::translate({side * 0.27f, 1.44f, 0.31f}) * Mat4::rotateZ(side * -0.42f) * Mat4::rotateX(0.25f) * Mat4::scale({0.025f, 0.36f, 0.04f}),
                         whiteTex, emVisor, 1.0f, flash);
            }
        } else if (chassis == 2) {
            // TITAN: Massive heavy armored chestplate slab + armored collar + dual glowing vents
            drawMesh(cubeMesh, root * Mat4::translate({0.0f, 1.30f, -0.10f}) * Mat4::scale({0.88f, 0.38f, 0.48f}),
                     armorTex, armorTint * 1.12f, 0.0f, flash, 1.0f, rimCol, rimStr);
            drawMesh(cubeMesh, root * Mat4::translate({0.0f, 1.50f, 0.04f}) * Mat4::scale({0.64f, 0.14f, 0.46f}),
                     metalTex, darkTint * 1.1f, 0.0f, flash, 1.0f, rimCol, rimStr);
            for (int side = -1; side <= 1; side += 2) {
                drawMesh(cubeMesh, root * Mat4::translate({side * 0.22f, 1.26f, -0.35f}) * Mat4::scale({0.18f, 0.16f, 0.05f}),
                         whiteTex, coreColor, 1.0f, flash);
            }
        } else if (chassis == 3) {
            // SAMURAI: Layered angular cyber-do chestplate + glowing horizontal obi-core strips
            for (int r = 0; r < 3; ++r) {
                float ry = 1.08f + r * 0.15f;
                float rw = 0.62f + r * 0.06f;
                drawMesh(cubeMesh, root * Mat4::translate({0.0f, ry, -0.16f - r * 0.02f}) * Mat4::scale({rw, 0.12f, 0.14f}),
                         armorTex, armorTint * (1.0f + r * 0.06f), 0.04f, flash, 1.0f, rimCol, rimStr);
            }
            drawMesh(cubeMesh, root * Mat4::translate({0.0f, 1.24f, -0.25f}) * Mat4::scale({0.16f, 0.28f, 0.06f}),
                     whiteTex, coreColor, 1.0f, flash);
            for (int side = -1; side <= 1; side += 2) {
                drawMesh(cubeMesh, root * Mat4::translate({side * 0.16f, 1.52f, 0.28f}) * Mat4::rotateZ(side * -0.52f) * Mat4::scale({0.05f, 0.64f, 0.09f}),
                         metalTex, {0.82f, 0.86f, 0.94f}, 0.15f, flash);
                drawMesh(cubeMesh, root * Mat4::translate({side * 0.16f, 1.56f, 0.29f}) * Mat4::rotateZ(side * -0.52f) * Mat4::scale({0.02f, 0.56f, 0.03f}),
                         whiteTex, emVisor, 1.0f, flash);
            }
        } else if (chassis == 4) {
            // PHANTOM (Lv3 Unlock): Sleek angular stealth carapace + glowing diamond void-core + TWIN WING-FINS!
            drawMesh(cubeMesh, root * Mat4::translate({0.0f, 1.30f, -0.08f}) * Mat4::scale({0.62f, 0.30f, 0.32f}),
                     armorTex, darkTint * 1.15f, 0.06f, flash, 1.0f, rimCol, rimStr);
            drawMesh(octaMesh, root * Mat4::translate({0.0f, 1.26f, -0.24f}) * Mat4::scale({0.26f, 0.34f, 0.10f}),
                     whiteTex, coreColor, 1.0f, flash);
            // Swept high-tech twin phantom wing-fins projecting from back!
            for (int side = -1; side <= 1; side += 2) {
                Mat4 wing = root * Mat4::translate({side * 0.32f, 1.44f, 0.26f})
                          * Mat4::rotateZ(side * -0.68f) * Mat4::rotateX(0.32f);
                drawMesh(cubeMesh, wing * Mat4::scale({0.055f, 0.78f, 0.20f}),
                         metalTex, darkTint * 1.1f, 0.10f, flash, 1.0f, rimCol, rimStr);
                drawMesh(cubeMesh, wing * Mat4::translate({side * 0.03f, 0.04f, -0.02f}) * Mat4::scale({0.025f, 0.72f, 0.06f}),
                         whiteTex, emArmor, 1.0f, flash);
                drawMesh(cubeMesh, wing * Mat4::translate({side * 0.01f, -0.18f, 0.10f}) * Mat4::rotateZ(side * -0.25f) * Mat4::scale({0.04f, 0.44f, 0.12f}),
                         whiteTex, emVisor, 0.95f, flash);
            }
        } else {
            // OVERLORD (Lv6 Unlock): Heavy warlord chestplate + GLOWING TRIPLE-CORE ARRAY + flared mantle!
            drawMesh(cubeMesh, root * Mat4::translate({0.0f, 1.30f, -0.10f}) * Mat4::scale({0.84f, 0.38f, 0.46f}),
                     armorTex, armorTint * 1.12f, 0.06f, flash, 1.0f, rimCol, rimStr);
            // Glowing Triple-Core Chest Reactor Array!
            drawMesh(octaMesh, root * Mat4::translate({0.0f, 1.28f, -0.34f}) * Mat4::scale({0.22f, 0.26f, 0.10f}),
                     whiteTex, coreColor * 1.2f, 1.0f, flash);
            for (int side = -1; side <= 1; side += 2) {
                drawMesh(octaMesh, root * Mat4::translate({side * 0.23f, 1.26f, -0.33f}) * Mat4::scale({0.14f, 0.18f, 0.08f}),
                         whiteTex, emArmor, 1.0f, flash);
            }
            // Flared armored warlord back mantle / spine crest
            drawMesh(cubeMesh, root * Mat4::translate({0.0f, 1.12f, 0.32f}) * Mat4::rotateX(0.18f) * Mat4::scale({0.56f, 0.72f, 0.06f}),
                     armorTex, darkTint * 1.1f, 0.05f, flash, 1.0f, rimCol, rimStr);
            drawMesh(cubeMesh, root * Mat4::translate({0.0f, 1.14f, 0.35f}) * Mat4::rotateX(0.18f) * Mat4::scale({0.10f, 0.62f, 0.03f}),
                     whiteTex, emVisor, 1.0f, flash);
        }

        // Back beacon strip (visibility from behind)
        drawMesh(cubeMesh, root * Mat4::translate({0.0f, 1.26f, 0.34f * torsoD}) * Mat4::scale({0.22f, 0.26f, 0.05f}),
                 whiteTex, coreColor, 0.95f, flash);

        // ---- 4. Chassis-Specific Shoulder Pauldrons ----
        for (int side = -1; side <= 1; side += 2) {
            if (chassis == 0) {
                Mat4 sh = root * Mat4::translate({side * shOffX, 1.38f, 0.0f}) * Mat4::rotateZ(side * -0.18f);
                drawMesh(cubeMesh, sh * Mat4::scale({0.26f, 0.24f, 0.34f}), armorTex, armorTint, 0.0f, flash, 1.0f, rimCol, rimStr);
                drawMesh(cubeMesh, sh * Mat4::translate({0.0f, 0.13f, 0.0f}) * Mat4::scale({0.26f, 0.07f, 0.34f}),
                         whiteTex, emArmor, 1.0f, flash);
                drawMesh(cubeMesh, sh * Mat4::translate({side * 0.135f, 0.0f, 0.0f}) * Mat4::scale({0.04f, 0.16f, 0.28f}),
                         whiteTex, emVisor, 0.95f, flash);
            } else if (chassis == 1) {
                Mat4 sh = root * Mat4::translate({side * shOffX, 1.38f, 0.0f}) * Mat4::rotateZ(side * -0.34f);
                drawMesh(cubeMesh, sh * Mat4::scale({0.18f, 0.16f, 0.32f}), metalTex, armorTint, 0.05f, flash, 1.0f, rimCol, rimStr);
                drawMesh(cubeMesh, sh * Mat4::translate({side * 0.04f, 0.10f, 0.04f}) * Mat4::scale({0.22f, 0.045f, 0.36f}),
                         whiteTex, emArmor, 0.95f, flash);
            } else if (chassis == 2) {
                Mat4 sh = root * Mat4::translate({side * shOffX, 1.44f, 0.0f}) * Mat4::rotateZ(side * -0.08f);
                drawMesh(cubeMesh, sh * Mat4::scale({0.38f, 0.36f, 0.48f}), armorTex, armorTint * 1.06f, 0.0f, flash, 1.0f, rimCol, rimStr);
                drawMesh(cubeMesh, sh * Mat4::translate({0.0f, 0.19f, 0.0f}) * Mat4::scale({0.34f, 0.07f, 0.42f}),
                         texOf(TexId::HazardStripe), emArmor, 0.72f, flash);
                drawMesh(cubeMesh, sh * Mat4::translate({side * 0.20f, 0.0f, 0.0f}) * Mat4::scale({0.05f, 0.24f, 0.36f}),
                         whiteTex, emVisor, 1.0f, flash);
            } else if (chassis == 3) {
                Mat4 sh = root * Mat4::translate({side * shOffX, 1.42f, 0.0f}) * Mat4::rotateZ(side * -0.24f);
                for (int layer = 0; layer < 3; ++layer) {
                    float ly = 0.06f - layer * 0.11f;
                    float lx = side * (layer * 0.03f);
                    drawMesh(cubeMesh, sh * Mat4::translate({lx, ly, 0.0f}) * Mat4::scale({0.26f + layer * 0.03f, 0.09f, 0.38f}),
                             armorTex, armorTint * (1.12f - layer * 0.08f), 0.04f, flash, 1.0f, rimCol, rimStr);
                    drawMesh(cubeMesh, sh * Mat4::translate({lx + side * 0.14f, ly, 0.0f}) * Mat4::scale({0.03f, 0.04f, 0.36f}),
                             whiteTex, emArmor, 1.0f, flash);
                }
            } else if (chassis == 4) {
                // PHANTOM: Razor-sharp swept assassin shoulder blades!
                Mat4 sh = root * Mat4::translate({side * shOffX, 1.40f, 0.0f}) * Mat4::rotateZ(side * -0.46f);
                drawMesh(cubeMesh, sh * Mat4::scale({0.24f, 0.12f, 0.36f}), metalTex, darkTint * 1.2f, 0.08f, flash, 1.0f, rimCol, rimStr);
                drawMesh(cubeMesh, sh * Mat4::translate({side * 0.08f, 0.08f, 0.02f}) * Mat4::scale({0.28f, 0.04f, 0.40f}),
                         whiteTex, emVisor, 1.0f, flash);
            } else {
                // OVERLORD: Spiked shoulder crown pauldrons with twin upward spikes!
                Mat4 sh = root * Mat4::translate({side * shOffX, 1.44f, 0.0f}) * Mat4::rotateZ(side * -0.14f);
                drawMesh(cubeMesh, sh * Mat4::scale({0.36f, 0.32f, 0.44f}), armorTex, armorTint * 1.08f, 0.05f, flash, 1.0f, rimCol, rimStr);
                // Twin menacing spiked crown blades rising from each shoulder!
                drawMesh(octaMesh, sh * Mat4::translate({side * 0.04f, 0.28f, -0.06f}) * Mat4::rotateZ(side * -0.22f) * Mat4::scale({0.14f, 0.44f, 0.14f}),
                         whiteTex, emArmor, 1.0f, flash);
                drawMesh(octaMesh, sh * Mat4::translate({side * 0.14f, 0.22f,  0.10f}) * Mat4::rotateZ(side * -0.40f) * Mat4::scale({0.11f, 0.34f, 0.11f}),
                         whiteTex, emVisor, 1.0f, flash);
            }
        }

        // ---- 5. Back Thruster Pack ----
        drawMesh(cubeMesh, root * Mat4::translate({0.0f, 1.24f, 0.24f * torsoD}) * Mat4::scale({0.42f, 0.42f, 0.18f}),
                 metalTex, darkTint, 0.0f, flash, 1.0f, rimCol, rimStr);
        bool thrustActive = (!isShowcase && (f.blinkActiveTimer > 0.0f || !f.onGround));
        float flareLen = (!isShowcase && f.blinkActiveTimer > 0.0f) ? 0.55f : (thrustActive ? 0.26f : 0.10f);
        Vec3 flareCol = (!isShowcase && f.blinkActiveTimer > 0.0f) ? Vec3{0.15f, 0.95f, 1.0f} : visorCol;
        for (int side = -1; side <= 1; side += 2) {
            drawMesh(cubeMesh,
                     root * Mat4::translate({side * 0.13f, 1.05f - flareLen * 0.4f, 0.29f * torsoD})
                          * Mat4::scale({0.10f, flareLen, 0.10f}),
                     whiteTex, flareCol, 1.0f, flash);
        }

        // ---- 6. Helmeted Head (6 Chassis Crowns + 6 Distinct Visors!) ----
        float headPitch = isShowcase ? 0.0f : clampf(f.pitch * 0.65f, -0.6f, 0.6f);
        Mat4 head = root * Mat4::translate({0.0f, 1.63f, 0.0f}) * Mat4::rotateX(headPitch);
        float headW = (chassis == 1 || chassis == 4) ? 0.33f : (chassis == 2 || chassis == 5) ? 0.40f : 0.36f;
        drawMesh(cubeMesh, head * Mat4::scale({headW, 0.36f, 0.38f}),
                 armorTex, armorTint, 0.0f, flash, 1.0f, rimCol, rimStr);

        // Chassis-specific Helmet Silhouette Feature!
        if (chassis == 0) {
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, 0.22f, 0.02f}) * Mat4::scale({0.09f, 0.14f, 0.38f}),
                     whiteTex, emArmor, 0.90f, flash);
        } else if (chassis == 1) {
            for (int side = -1; side <= 1; side += 2) {
                drawMesh(cubeMesh, head * Mat4::translate({side * 0.15f, 0.22f, 0.12f}) * Mat4::rotateX(-0.55f) * Mat4::rotateZ(side * -0.18f) * Mat4::scale({0.04f, 0.28f, 0.07f}),
                         metalTex, {0.82f, 0.88f, 0.96f}, 0.18f, flash);
                drawMesh(cubeMesh, head * Mat4::translate({side * 0.17f, 0.32f, 0.20f}) * Mat4::scale({0.035f, 0.045f, 0.045f}),
                         whiteTex, emVisor, 1.0f, flash);
            }
        } else if (chassis == 2) {
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, 0.20f, -0.02f}) * Mat4::scale({0.42f, 0.10f, 0.42f}),
                     metalTex, darkTint * 1.15f, 0.05f, flash, 1.0f, rimCol, rimStr);
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, 0.26f, 0.02f}) * Mat4::scale({0.20f, 0.04f, 0.30f}),
                     whiteTex, emArmor, 0.92f, flash);
        } else if (chassis == 3) {
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, -0.12f, 0.08f}) * Mat4::scale({0.48f, 0.12f, 0.38f}),
                     armorTex, armorTint * 0.92f, 0.04f, flash, 1.0f, rimCol, rimStr);
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, 0.20f, 0.0f}) * Mat4::scale({0.42f, 0.08f, 0.42f}),
                     armorTex, armorTint * 1.08f, 0.04f, flash, 1.0f, rimCol, rimStr);
            for (int side = -1; side <= 1; side += 2) {
                drawMesh(cubeMesh, head * Mat4::translate({side * 0.16f, 0.27f, -0.17f}) * Mat4::rotateZ(side * -0.62f) * Mat4::scale({0.30f, 0.055f, 0.05f}),
                         whiteTex, emVisor, 1.0f, flash);
            }
            drawMesh(octaMesh, head * Mat4::translate({0.0f, 0.21f, -0.19f}) * Mat4::scale({0.11f, 0.11f, 0.08f}),
                     whiteTex, emArmor, 1.0f, flash);
        } else if (chassis == 4) {
            // PHANTOM: Angular stealth hooded cowl shrouding the helm!
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, 0.19f, -0.04f}) * Mat4::rotateX(0.18f) * Mat4::scale({0.44f, 0.12f, 0.50f}),
                     armorTex, darkTint * 1.1f, 0.06f, flash, 1.0f, rimCol, rimStr);
            for (int side = -1; side <= 1; side += 2) {
                drawMesh(cubeMesh, head * Mat4::translate({side * 0.20f, 0.02f, -0.02f}) * Mat4::rotateZ(side * -0.10f) * Mat4::scale({0.07f, 0.38f, 0.46f}),
                         armorTex, darkTint, 0.06f, flash, 1.0f, rimCol, rimStr);
            }
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, 0.25f, -0.26f}) * Mat4::scale({0.42f, 0.03f, 0.04f}),
                     whiteTex, emArmor, 1.0f, flash);
        } else {
            // OVERLORD: Regal 3-spike horned warlord crown helm!
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, 0.20f, 0.0f}) * Mat4::scale({0.44f, 0.09f, 0.44f}),
                     metalTex, darkTint * 1.15f, 0.08f, flash, 1.0f, rimCol, rimStr);
            drawMesh(octaMesh, head * Mat4::translate({0.0f, 0.34f, -0.10f}) * Mat4::scale({0.11f, 0.32f, 0.10f}),
                     whiteTex, emVisor, 1.0f, flash);
            for (int side = -1; side <= 1; side += 2) {
                drawMesh(octaMesh, head * Mat4::translate({side * 0.18f, 0.30f, -0.08f}) * Mat4::rotateZ(side * -0.35f) * Mat4::scale({0.10f, 0.28f, 0.10f}),
                         whiteTex, emArmor, 1.0f, flash);
            }
        }

        // 6 Distinct Glowing Visor Styles!
        if (visor == 0) {
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, 0.02f, -0.185f}) * Mat4::scale({headW * 0.96f, 0.11f, 0.07f}),
                     whiteTex, emVisor, 1.0f, flash);
        } else if (visor == 1) {
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, 0.02f, -0.182f}) * Mat4::scale({headW * 0.88f, 0.13f, 0.05f}),
                     metalTex, {0.10f, 0.12f, 0.16f}, 0.0f, flash);
            for (int side = -1; side <= 1; side += 2) {
                drawMesh(cubeMesh, head * Mat4::translate({side * 0.095f, 0.03f, -0.205f}) * Mat4::scale({0.11f, 0.085f, 0.045f}),
                         whiteTex, emVisor, 1.0f, flash);
            }
        } else if (visor == 2) {
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, -0.02f, -0.185f}) * Mat4::scale({headW * 0.86f, 0.24f, 0.05f}),
                     metalTex, {0.08f, 0.09f, 0.12f}, 0.0f, flash);
            for (int side = -1; side <= 1; side += 2) {
                drawMesh(cubeMesh, head * Mat4::translate({side * 0.085f, 0.05f, -0.208f}) * Mat4::rotateZ(side * 0.22f) * Mat4::scale({0.10f, 0.055f, 0.04f}),
                         whiteTex, emVisor, 1.0f, flash);
            }
            for (int g = -1; g <= 1; ++g) {
                drawMesh(cubeMesh, head * Mat4::translate({g * 0.07f, -0.065f, -0.208f}) * Mat4::scale({0.032f, 0.11f, 0.04f}),
                         whiteTex, emVisor * 0.92f, 1.0f, flash);
            }
        } else if (visor == 3) {
            for (int side = -1; side <= 1; side += 2) {
                drawMesh(cubeMesh, head * Mat4::translate({side * 0.085f, 0.01f, -0.195f}) * Mat4::rotateZ(side * 0.26f) * Mat4::scale({0.16f, 0.065f, 0.055f}),
                         whiteTex, emVisor, 1.0f, flash);
            }
            drawMesh(octaMesh, head * Mat4::translate({0.0f, 0.115f, -0.205f}) * Mat4::scale({0.10f, 0.12f, 0.07f}),
                     whiteTex, lerp(emVisor, {1.0f, 1.0f, 1.0f}, 0.40f), 1.0f, flash);
        } else if (visor == 4) {
            // HALO ARC (Lv2 Unlock): Sleek glowing visor slit + FLOATING GLOWING HALO RING above helmet!
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, 0.02f, -0.195f}) * Mat4::scale({headW * 0.92f, 0.065f, 0.05f}),
                     whiteTex, emVisor, 1.0f, flash);
            float haloBob = std::sin(t * 4.5f) * 0.025f;
            Mat4 haloM = head * Mat4::translate({0.0f, 0.36f + haloBob, 0.02f})
                       * Mat4::rotateX(-0.18f) * Mat4::rotateY(t * 2.2f)
                       * Mat4::scale({0.34f, 1.0f, 0.34f});
            drawMesh(ringMesh, haloM, whiteTex, lerp(emVisor, {1.0f, 1.0f, 1.0f}, 0.25f), 1.0f, flash);
        } else if (visor == 5) {
            // INFERNO (Lv5 Unlock): Blazing twin demon horns + fierce narrow ember slit visor!
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, 0.01f, -0.185f}) * Mat4::scale({headW * 0.90f, 0.16f, 0.05f}),
                     metalTex, {0.10f, 0.05f, 0.06f}, 0.0f, flash);
            for (int side = -1; side <= 1; side += 2) {
                // Fierce narrow angled ember slit
                drawMesh(cubeMesh, head * Mat4::translate({side * 0.08f, 0.02f, -0.210f}) * Mat4::rotateZ(side * 0.30f) * Mat4::scale({0.13f, 0.042f, 0.04f}),
                         whiteTex, emVisor * 1.25f, 1.0f, flash);
                // Blazing curved forward-upward twin horns!
                Mat4 horn = head * Mat4::translate({side * 0.17f, 0.20f, -0.15f})
                          * Mat4::rotateX(0.45f) * Mat4::rotateZ(side * -0.45f);
                drawMesh(octaMesh, horn * Mat4::scale({0.09f, 0.34f, 0.09f}),
                         whiteTex, lerp(emVisor, {1.0f, 0.35f, 0.10f}, 0.45f), 1.0f, flash);
            }
        } else if (visor == 6) {
            // VIPER SLIT (Lv6): razor-thin glowing slit with fangs
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, 0.0f, -0.185f}) * Mat4::scale({headW * 0.92f, 0.18f, 0.05f}),
                     metalTex, {0.06f, 0.10f, 0.06f}, 0.0f, flash);
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, 0.03f, -0.210f}) * Mat4::scale({headW * 0.80f, 0.028f, 0.04f}),
                     whiteTex, emVisor * 1.2f, 1.0f, flash);
            for (int side = -1; side <= 1; side += 2) {
                drawMesh(octaMesh, head * Mat4::translate({side * 0.05f, -0.06f, -0.21f}) * Mat4::scale({0.025f, 0.06f, 0.025f}),
                         whiteTex, emVisor, 1.0f, flash);
            }
        } else if (visor == 7) {
            // STAR CROWN (Lv9): visor band + five floating star spikes
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, 0.02f, -0.19f}) * Mat4::scale({headW * 0.94f, 0.08f, 0.05f}),
                     whiteTex, emVisor, 1.0f, flash);
            for (int k = 0; k < 5; ++k) {
                float a = (static_cast<float>(k) - 2.0f) * 0.32f;
                float bob = std::sin(t * 3.0f + k) * 0.02f;
                drawMesh(octaMesh, head * Mat4::translate({std::sin(a) * 0.20f, 0.30f + std::cos(a) * 0.05f + bob, -0.02f})
                                        * Mat4::rotateY(t * 3.0f) * Mat4::scale({0.05f, 0.11f, 0.05f}),
                         whiteTex, lerp(emVisor, {1.0f, 0.95f, 0.6f}, 0.4f), 1.0f, flash);
            }
        } else {
            // GHOST MASK (Lv12): pale full-face mask with hollow glowing eyes
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, -0.01f, -0.19f}) * Mat4::scale({headW * 0.96f, 0.30f, 0.05f}),
                     whiteTex, {0.85f, 0.88f, 0.92f}, 0.25f, flash);
            for (int side = -1; side <= 1; side += 2) {
                drawMesh(cubeMesh, head * Mat4::translate({side * 0.075f, 0.03f, -0.215f}) * Mat4::scale({0.07f, 0.09f, 0.03f}),
                         whiteTex, emVisor * 1.3f, 1.0f, flash);
            }
            drawMesh(cubeMesh, head * Mat4::translate({0.0f, -0.09f, -0.215f}) * Mat4::scale({0.10f, 0.02f, 0.03f}),
                     whiteTex, emVisor, 1.0f, flash);
        }

        // ---- 7. Left Arm (Pose-Aware!) ----
        Mat4 lArm;
        if (victoryPose == 2) {
            // ARMS RAISED: left arm thrust high in victory!
            lArm = root * Mat4::translate({-shOffX, 1.34f, 0.0f}) * Mat4::rotateZ(2.68f + std::sin(t * 4.0f) * 0.08f);
        } else if (victoryPose == 3) {
            // LEVITATE: outstretched mystic pose!
            lArm = root * Mat4::translate({-shOffX, 1.30f, 0.0f}) * Mat4::rotateZ(1.05f) * Mat4::rotateX(0.25f);
        } else if (victoryPose == 4) {
            // OVERLORD THRONE: resting on armrest
            lArm = root * Mat4::translate({-shOffX, 1.28f, 0.0f}) * Mat4::rotateZ(0.22f) * Mat4::rotateX(0.65f);
        } else if (victoryPose == 1) {
            // KATANA SALUTE: disciplined martial hand on hip
            lArm = root * Mat4::translate({-shOffX, 1.28f, 0.0f}) * Mat4::rotateZ(0.32f) * Mat4::rotateX(0.30f);
        } else {
            lArm = root * Mat4::translate({-shOffX, 1.28f, 0.0f}) * Mat4::rotateX(isShowcase ? 0.12f : (-stride * 0.65f));
        }
        drawMesh(cubeMesh, lArm * Mat4::translate({0.0f, -0.24f, -0.04f}) * Mat4::scale({0.18f * legW, 0.46f, 0.18f * legW}),
                 armorTex, darkTint, 0.0f, flash, 1.0f, rimCol, rimStr);

        // ---- 8. Right Arm + Active 3D Weapon (ALL 12 WEAPONS + 5 SKINS + VICTORY POSES!) ----
        float armPitch = isShowcase ? 0.08f : clampf(f.pitch, -0.9f, 0.9f);
        Mat4 rArm;
        WeaponType heldWep = f.weapon;
        bool showWeapon = true;
        if (victoryPose == 0) {
            // HEROIC STANCE: proud angled weapon salute
            rArm = root * Mat4::translate({shOffX, 1.28f, -0.05f}) * Mat4::rotateX(0.36f) * Mat4::rotateY(0.22f);
        } else if (victoryPose == 1) {
            // KATANA SALUTE: raises gleaming Cyber Rift Katana vertically in front!
            rArm = root * Mat4::translate({shOffX * 0.72f, 1.32f, -0.14f}) * Mat4::rotateY(0.62f) * Mat4::rotateX(0.45f);
            heldWep = WeaponType::Sword;
        } else if (victoryPose == 2) {
            // ARMS RAISED: right arm raised high!
            rArm = root * Mat4::translate({shOffX, 1.34f, 0.0f}) * Mat4::rotateZ(-2.68f - std::sin(t * 4.0f) * 0.08f);
            showWeapon = false;
        } else if (victoryPose == 3) {
            // LEVITATE: outstretched glowing energy palms!
            rArm = root * Mat4::translate({shOffX, 1.30f, 0.0f}) * Mat4::rotateZ(-1.05f) * Mat4::rotateX(0.25f);
            showWeapon = false;
        } else if (victoryPose == 4) {
            // OVERLORD THRONE: regal hand resting on armrest holding Desert Eagle / Katana
            rArm = root * Mat4::translate({shOffX, 1.28f, 0.0f}) * Mat4::rotateZ(-0.22f) * Mat4::rotateX(0.65f);
            showWeapon = false;
        } else {
            rArm = root * Mat4::translate({shOffX, 1.28f, -0.05f}) * Mat4::rotateX(armPitch);
        }

        if (victoryPose == 2 || victoryPose == 3 || victoryPose == 4) {
            drawMesh(cubeMesh, rArm * Mat4::translate({0.0f, -0.24f, -0.04f}) * Mat4::scale({0.18f * legW, 0.46f, 0.18f * legW}),
                     armorTex, darkTint, 0.0f, flash, 1.0f, rimCol, rimStr);
        } else {
            drawMesh(cubeMesh, rArm * Mat4::translate({0.0f, -0.14f, -0.16f}) * Mat4::scale({0.18f * legW, 0.20f, 0.40f}),
                     armorTex, darkTint, 0.0f, flash, 1.0f, rimCol, rimStr);
        }

        if (showWeapon) {
            int wIdx = std::clamp(static_cast<int>(heldWep), 0, WEAPON_COUNT - 1);
            int skinIdx = std::clamp(f.custom.weaponSkins[wIdx], 0, WEAPON_SKIN_COUNT - 1);
            Mat4 gun = (victoryPose == 1)
                     ? (rArm * Mat4::translate({-0.12f, 0.06f, -0.34f}) * Mat4::rotateX(1.38f) * Mat4::rotateZ(0.20f))
                     : (rArm * Mat4::translate({0.02f, -0.10f, -0.44f}));
            const auto& ws = WEAPON_TABLE[wIdx];
            renderPickupWeaponModel(heldWep, gun * Mat4::scale({0.82f, 0.82f, 0.88f}), t, skinIdx);

            // Muzzle flash
            if (!isShowcase && f.muzzleFlashTimer > 0.0f && !isMeleeWeapon(heldWep)) {
                float k = reducedFlashFx ? 0.6f : 1.0f;
                Mat4 mf = gun * Mat4::translate({0.0f, 0.0f, -0.58f}) * Mat4::rotateZ(t * 28.0f);
                drawMesh(cubeMesh, mf * Mat4::scale({0.36f * k, 0.12f * k, 0.16f * k}), whiteTex, ws.accentColor * k, 1.0f);
                drawMesh(cubeMesh, mf * Mat4::scale({0.12f * k, 0.36f * k, 0.16f * k}), whiteTex, Vec3{1.0f, 0.98f, 0.85f} * k, 1.0f);
            }
        }

        // ---- 9. Cosmetic Unlockable Auras (0:None, 1:Spark Trail Lv3, 2:Cyber Rings Lv5, 3:Rift Flame Lv8!) ----
        if (aura > 0) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE);
            glDepthMask(GL_FALSE);
            if (aura == 1) {
                // SPARK TRAIL: 6 rising glowing spark diamonds spiraling around fighter!
                for (int k = 0; k < 6; ++k) {
                    float ph = std::fmod(t * 0.95f + static_cast<float>(k) / 6.0f, 1.0f);
                    float ang = t * 3.2f + static_cast<float>(k) * (TWO_PI / 6.0f);
                    float rad = 0.56f + 0.14f * std::sin(ph * PI);
                    Vec3 lp{std::cos(ang) * rad, 0.25f + ph * 1.55f, std::sin(ang) * rad};
                    float sz = (0.09f + 0.05f * std::sin(ph * PI)) * (1.0f - ph * 0.45f);
                    drawMesh(octaMesh, root * Mat4::translate(lp) * Mat4::rotateY(t * 6.0f) * Mat4::scale({sz, sz * 1.7f, sz}),
                             whiteTex, (k % 2 == 0) ? emVisor : emArmor, 1.0f, flash, (1.0f - ph * 0.6f) * 0.90f);
                }
            } else if (aura == 2) {
                // CYBER RINGS: Dual counter-rotating tilted neon rings orbiting fighter!
                drawMesh(ringMesh, root * Mat4::translate({0.0f, 1.10f, 0.0f}) * Mat4::rotateY(t * 2.4f) * Mat4::rotateX(0.45f) * Mat4::scale({0.84f, 1.0f, 0.84f}),
                         whiteTex, emArmor, 1.0f, flash, 0.82f);
                drawMesh(ringMesh, root * Mat4::translate({0.0f, 1.15f, 0.0f}) * Mat4::rotateY(-t * 2.9f) * Mat4::rotateZ(0.55f) * Mat4::scale({0.76f, 1.0f, 0.76f}),
                         whiteTex, emVisor, 1.0f, flash, 0.78f);
            } else if (aura == 3) {
                // RIFT FLAME: 4 blazing floating rift-flame orbs orbiting shoulders & crown!
                for (int k = 0; k < 4; ++k) {
                    float ang = t * 2.6f + static_cast<float>(k) * (PI * 0.5f);
                    float yBob = 1.48f + std::sin(t * 5.2f + k * 1.6f) * 0.16f;
                    Vec3 lp{std::cos(ang) * 0.68f, yBob, std::sin(ang) * 0.68f};
                    float p = 0.88f + 0.20f * std::sin(t * 14.0f + k);
                    drawMesh(octaMesh, root * Mat4::translate(lp) * Mat4::rotateY(t * 8.0f) * Mat4::scale({0.14f * p, 0.22f * p, 0.14f * p}),
                             whiteTex, emVisor, 1.0f, flash, 0.90f);
                    drawMesh(octaMesh, root * Mat4::translate(lp) * Mat4::rotateX(t * 9.0f) * Mat4::scale({0.08f, 0.12f, 0.08f}),
                             whiteTex, {1.0f, 0.98f, 0.88f}, 1.0f, flash, 0.95f);
                }
            } else if (aura == 4) {
                // HALO CROWN (Lv10): three stacked golden halos above the head
                for (int k = 0; k < 3; ++k) {
                    float y = 2.05f + k * 0.10f + std::sin(t * 3.0f + k) * 0.03f;
                    float r = 0.42f - k * 0.10f;
                    drawMesh(ringMesh, root * Mat4::translate({0.0f, y, 0.0f}) * Mat4::rotateY(t * (1.5f + k)) * Mat4::scale({r, 1.0f, r}),
                             whiteTex, lerp(Vec3{1.0f, 0.85f, 0.30f}, emVisor, 0.3f), 1.0f, flash, 0.9f);
                }
            } else if (aura == 5) {
                // VOID ORBIT (Lv12): dark core spheres orbiting on tilted paths with bright rims
                for (int k = 0; k < 3; ++k) {
                    float ang = t * (1.8f + 0.4f * k) + k * 2.1f;
                    Vec3 lp{std::cos(ang) * 0.75f, 1.0f + std::sin(ang * 1.3f) * 0.45f, std::sin(ang) * 0.75f};
                    drawMesh(octaMesh, root * Mat4::translate(lp) * Mat4::scale({0.13f, 0.13f, 0.13f}),
                             whiteTex, {0.25f, 0.05f, 0.45f}, 1.0f, flash, 0.85f);
                    drawMesh(ringMesh, root * Mat4::translate(lp) * Mat4::rotateX(t * 4.0f) * Mat4::scale({0.18f, 1.0f, 0.18f}),
                             whiteTex, emArmor, 1.0f, flash, 0.9f);
                }
            } else {
                // STORM CLOUD (Lv15): crackling ring of lightning sparks around the body
                for (int k = 0; k < 10; ++k) {
                    float ang = t * 4.0f + k * (TWO_PI / 10.0f);
                    float flick = std::fmod(t * 11.0f + k * 0.37f, 1.0f);
                    Vec3 lp{std::cos(ang) * 0.62f, 0.4f + flick * 1.5f, std::sin(ang) * 0.62f};
                    drawMesh(cubeMesh, root * Mat4::translate(lp) * Mat4::rotateZ(ang * 3.0f) * Mat4::scale({0.03f, 0.18f, 0.03f}),
                             whiteTex, lerp(emVisor, {0.8f, 0.9f, 1.0f}, 0.5f), 1.0f, flash, 1.0f - flick * 0.6f);
                }
            }
            glDepthMask(GL_TRUE);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDisable(GL_BLEND);
        }

        // Quad Damage spinning halo
        if (!isShowcase && f.quadTimer > 0.0f) {
            glEnable(GL_BLEND);
            glDepthMask(GL_FALSE);
            Mat4 auraM = Mat4::translate(f.centerPos()) * Mat4::rotateY(t * 3.5f) * Mat4::scale({0.98f, 1.0f, 0.98f});
            drawMesh(ringMesh, auraM, whiteTex, {1.0f, 0.82f, 0.15f}, 1.0f, 0.0f, 0.78f);
            glDepthMask(GL_TRUE);
            glDisable(GL_BLEND);
        }

        // Glowing Aegis Shield Translucent Cyan Hexagonal Bubble!
        if (!isShowcase && (f.shieldTimer > 0.0f || f.shieldHP > 0)) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE);
            glDepthMask(GL_FALSE);
            glDisable(GL_CULL_FACE);

            float pulse = (f.shieldTimer < 1.0f)
                        ? (0.55f + 0.45f * std::sin(t * 26.0f))
                        : (0.86f + 0.14f * std::sin(t * 8.0f));
            Vec3 shCenter = f.centerPos();
            Mat4 shM = Mat4::translate(shCenter)
                     * Mat4::rotateY(t * 1.4f)
                     * Mat4::scale({0.84f, 1.12f * slideSquash, 0.84f});
            drawMesh(sphereMesh, shM, texOf(TexId::TrimCyan), {0.18f, 0.90f, 1.0f}, 0.85f, flash,
                     0.26f * pulse, {0.42f, 0.98f, 1.0f}, 2.1f);
            drawMesh(ringMesh, Mat4::translate(shCenter) * Mat4::rotateY(-t * 3.2f) * Mat4::scale({0.92f, 1.0f, 0.92f}),
                     whiteTex, {0.32f, 0.98f, 1.0f}, 1.0f, flash, 0.75f * pulse);

            glEnable(GL_CULL_FACE);
            glDepthMask(GL_TRUE);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDisable(GL_BLEND);
        }

        // Spawn protection: shimmering white-gold bubble (cannot be hurt yet)
        if (!isShowcase && f.spawnProtect > 0.0f && f.alive) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE);
            glDepthMask(GL_FALSE);
            glDisable(GL_CULL_FACE);
            float shimmer = 0.55f + 0.45f * std::sin(t * 18.0f);
            Vec3 c = f.centerPos();
            drawMesh(sphereMesh, Mat4::translate(c) * Mat4::rotateY(t * 2.0f) * Mat4::scale({0.86f, 1.14f, 0.86f}),
                     whiteTex, {1.0f, 0.92f, 0.62f}, 0.9f, flash, 0.20f * shimmer, {1.0f, 0.95f, 0.75f}, 2.0f);
            glEnable(GL_CULL_FACE);
            glDepthMask(GL_TRUE);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDisable(GL_BLEND);
        }
    }

    // ------------------------------------------------------------------------
    // Crackling Electric Lightning Bolt Helper (Multi-Segment Jittered Arc!)
    // ------------------------------------------------------------------------

    void renderLightningBolt(const Vec3& start, const Vec3& end, const Vec3& color,
                             float alpha, float t, float seed) {
        Vec3 delta = end - start;
        float totalLen = length(delta);
        if (totalLen < 0.08f) return;

        Vec3 dir = delta / totalLen;
        Vec3 ref = (std::fabs(dir.y) < 0.92f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
        Vec3 right = normalize(cross(dir, ref));
        Vec3 up = cross(right, dir);

        constexpr int SEGS = 7;
        Vec3 pts[SEGS + 1];
        pts[0] = start;
        pts[SEGS] = end;
        float jitterBase = clampf(totalLen * 0.045f, 0.08f, 0.30f);
        float timeStep = std::floor(t * 36.0f) * 1.73f;

        for (int i = 1; i < SEGS; ++i) {
            float u = static_cast<float>(i) / static_cast<float>(SEGS);
            float env = std::sin(u * PI);
            float ph1 = seed * 11.3f + static_cast<float>(i) * 4.71f + timeStep;
            float ph2 = seed * 7.9f  + static_cast<float>(i) * 6.37f - timeStep * 1.29f;
            float ox = std::sin(ph1) * jitterBase * env;
            float oy = std::cos(ph2) * jitterBase * env;
            pts[i] = lerp(start, end, u) + right * ox + up * oy;
        }

        for (int i = 0; i < SEGS; ++i) {
            Vec3 seg = pts[i + 1] - pts[i];
            float segLen = length(seg);
            if (segLen < 0.01f) continue;
            Mat4 orient = orientAlongDir((pts[i] + pts[i + 1]) * 0.5f, seg);
            drawMesh(cubeMesh, orient * Mat4::scale({0.032f, 0.032f, segLen * 1.04f}),
                     whiteTex, {0.95f, 0.98f, 1.0f}, 1.0f, 0.0f, alpha * 0.95f);
            drawMesh(cubeMesh, orient * Mat4::scale({0.095f, 0.095f, segLen * 1.04f}),
                     whiteTex, color, 1.0f, 0.0f, alpha * 0.52f);
        }

        Mat4 endFlare = Mat4::translate(end) * Mat4::rotateY(t * 24.0f + seed) * Mat4::rotateX(t * 19.0f);
        drawMesh(octaMesh, endFlare * Mat4::scale({0.28f, 0.28f, 0.28f}), whiteTex, color, 1.0f, 0.0f, alpha * 0.78f);
    }

    // ------------------------------------------------------------------------
    // Projectiles (Rocket, Plasma, Flak, Grenade, Nova), ChronoDomes, Beams
    // ------------------------------------------------------------------------

    void renderCombatVFX(const GameState& gs, const RenderSettings& settings, float t) {
        // 1. Projectiles
        for (size_t idx = 0; idx < gs.projectiles.size(); ++idx) {
            const auto& p = gs.projectiles[idx];
            Mat4 orient = orientAlongDir(p.pos, p.vel);
            if (p.type == WeaponType::Rocket) {
                Vec3 bodyCol = p.boostedQuad ? Vec3{1.0f, 0.85f, 0.20f} : Vec3{0.42f, 0.44f, 0.48f};
                Vec3 tipCol  = p.reflected   ? Vec3{0.20f, 0.95f, 1.0f} : Vec3{1.0f, 0.35f, 0.10f};
                drawMesh(cubeMesh, orient * Mat4::scale({0.16f, 0.16f, 0.52f}), texOf(TexId::WeaponMetal), bodyCol, 0.15f);
                drawMesh(cubeMesh, orient * Mat4::translate({0, 0, -0.30f}) * Mat4::scale({0.13f, 0.13f, 0.16f}),
                         whiteTex, tipCol, 0.95f);
                float flicker = 0.85f + 0.3f * std::sin(t * 45.0f + p.pos.x);
                drawMesh(octaMesh, orient * Mat4::translate({0, 0, 0.36f}) * Mat4::scale({0.20f * flicker, 0.20f * flicker, 0.40f * flicker}),
                         whiteTex, p.reflected ? Vec3{0.3f, 0.95f, 1.0f} : Vec3{1.0f, 0.65f, 0.15f}, 1.0f);
            } else if (p.type == WeaponType::Grenade) {
                // Glowing spinning green/orange tactical canister with blinking red fuse tip!
                float spinA = t * 10.5f + static_cast<float>(idx) * 1.9f;
                Mat4 canM = Mat4::translate(p.pos) * Mat4::rotateY(spinA) * Mat4::rotateX(spinA * 1.35f);
                Vec3 shellCol = p.boostedQuad ? Vec3{1.0f, 0.86f, 0.18f}
                              : p.reflected   ? Vec3{0.25f, 0.95f, 1.0f}
                                              : Vec3{0.36f, 0.88f, 0.26f};
                drawMesh(hexMesh, canM * Mat4::scale({0.28f, 0.42f, 0.28f}),
                         texOf(TexId::HazardStripe), shellCol, 0.38f, 0.0f, 1.0f, {0.42f, 1.0f, 0.28f}, 1.0f);
                // Glowing green/orange center energy band
                drawMesh(hexMesh, canM * Mat4::scale({0.31f, 0.14f, 0.31f}),
                         whiteTex, {0.55f, 1.0f, 0.25f}, 1.0f);
                // Blinking red fuse tip (accelerates as fuse nears detonation!)
                float blinkRate = (p.life < 0.85f) ? 38.0f : 16.0f;
                bool redOn = (std::sin(t * blinkRate + static_cast<float>(idx)) > 0.0f);
                drawMesh(octaMesh, canM * Mat4::translate({0.0f, 0.24f, 0.0f}) * Mat4::scale({0.15f, 0.15f, 0.15f}),
                         whiteTex, redOn ? Vec3{1.0f, 0.14f, 0.10f} : Vec3{1.0f, 0.56f, 0.12f}, 1.0f);
            } else if (p.type == WeaponType::Flak) {
                float spinA = t * 26.0f + static_cast<float>(idx) * 2.1f;
                Mat4 wedge = Mat4::translate(p.pos) * Mat4::rotateY(spinA) * Mat4::rotateX(spinA * 1.3f);
                Vec3 outerCol = p.boostedQuad ? Vec3{1.0f, 0.92f, 0.25f} : Vec3{1.0f, 0.48f, 0.10f};
                drawMesh(octaMesh, wedge * Mat4::scale({0.28f, 0.12f, 0.38f}), whiteTex, outerCol, 1.0f);
                drawMesh(cubeMesh, wedge * Mat4::scale({0.13f, 0.08f, 0.20f}), whiteTex, {1.0f, 0.96f, 0.78f}, 1.0f);
            } else if (p.type == WeaponType::Nova) {
                float pulse = 1.0f + 0.16f * std::sin(t * 16.0f + static_cast<float>(idx));
                Mat4 base = Mat4::translate(p.pos);
                drawMesh(octaMesh, base * Mat4::rotateY(t * 6.0f) * Mat4::rotateX(t * 4.5f) * Mat4::scale({0.58f, 0.58f, 0.58f}),
                         whiteTex, {0.06f, 0.01f, 0.12f}, 0.10f);
                drawMesh(octaMesh, base * Mat4::rotateY(-t * 9.0f) * Mat4::rotateZ(t * 7.0f) * Mat4::scale({0.90f * pulse, 0.90f * pulse, 0.90f * pulse}),
                         whiteTex, p.boostedQuad ? Vec3{1.0f, 0.84f, 0.18f} : Vec3{1.0f, 0.18f, 0.62f}, 1.0f);
                drawMesh(ringMesh, base * Mat4::rotateY(t * 8.5f) * Mat4::rotateX(0.65f) * Mat4::scale({1.15f * pulse, 1.0f, 1.15f * pulse}),
                         whiteTex, {1.0f, 0.35f, 0.85f}, 1.0f);
                drawMesh(ringMesh, base * Mat4::rotateY(-t * 10.5f) * Mat4::rotateZ(1.15f) * Mat4::scale({0.95f * pulse, 1.0f, 0.95f * pulse}),
                         whiteTex, {1.0f, 0.86f, 0.25f}, 1.0f);
            } else {
                // Cryo-Plasma bolt
                Mat4 spin = Mat4::translate(p.pos) * Mat4::rotateY(t * 14.0f) * Mat4::rotateX(t * 11.0f);
                Vec3 col = p.boostedQuad ? Vec3{1.0f, 0.88f, 0.25f}
                         : p.reflected   ? Vec3{1.0f, 0.45f, 0.95f}
                                         : Vec3{0.18f, 0.95f, 1.0f};
                drawMesh(octaMesh, spin * Mat4::scale({0.34f, 0.34f, 0.34f}), whiteTex, col, 1.0f);
                drawMesh(octaMesh, spin * Mat4::scale({0.16f, 0.16f, 0.16f}), whiteTex, {0.95f, 1.0f, 1.0f}, 1.0f);
            }
        }

        // 2. Tumbling Gibs
        for (const auto& g : gs.gibs) {
            Mat4 m = Mat4::translate(g.pos)
                   * Mat4::rotateY(g.rot.y)
                   * Mat4::rotateX(g.rot.x)
                   * Mat4::rotateZ(g.rot.z)
                   * Mat4::scale(g.scale);
            drawMesh(cubeMesh, m, texOf(TexId::CyberArmorBot), g.color, 0.18f);
        }

        // 3. Batched Particles (honoring settings.particleDensity: 0=33%, 1=66%, 2=100%)
        if (!gs.particles.empty()) {
            const int dens = std::clamp(settings.particleDensity, 0, 2);
            std::vector<WorldVertex> pVerts;
            pVerts.reserve(gs.particles.size() * 36);
            for (size_t pi = 0; pi < gs.particles.size(); ++pi) {
                if (dens == 0 && (pi % 3u) != 0u) continue;
                if (dens == 1 && (pi % 3u) == 2u) continue;
                const auto& pt = gs.particles[pi];
                float frac = clampf(pt.life / std::max(pt.maxLife, 0.001f), 0.0f, 1.0f);
                float h = pt.size * (0.35f + 0.65f * frac) * 0.5f;
                const Vec3& p = pt.pos;
                const Vec3& c = pt.color;
                const Vec2 u{0.5f, 0.5f};
                pushQuad(pVerts, {p.x-h,p.y+h,p.z-h}, {p.x-h,p.y+h,p.z+h}, {p.x+h,p.y+h,p.z+h}, {p.x+h,p.y+h,p.z-h}, {0,1,0}, u,u,u,u, c);
                pushQuad(pVerts, {p.x-h,p.y-h,p.z+h}, {p.x-h,p.y-h,p.z-h}, {p.x+h,p.y-h,p.z-h}, {p.x+h,p.y-h,p.z+h}, {0,-1,0}, u,u,u,u, c);
                pushQuad(pVerts, {p.x-h,p.y-h,p.z+h}, {p.x+h,p.y-h,p.z+h}, {p.x+h,p.y+h,p.z+h}, {p.x-h,p.y+h,p.z+h}, {0,0,1}, u,u,u,u, c);
                pushQuad(pVerts, {p.x+h,p.y-h,p.z-h}, {p.x-h,p.y-h,p.z-h}, {p.x-h,p.y+h,p.z-h}, {p.x+h,p.y+h,p.z-h}, {0,0,-1}, u,u,u,u, c);
                pushQuad(pVerts, {p.x+h,p.y-h,p.z+h}, {p.x+h,p.y-h,p.z-h}, {p.x+h,p.y+h,p.z-h}, {p.x+h,p.y+h,p.z+h}, {1,0,0}, u,u,u,u, c);
                pushQuad(pVerts, {p.x-h,p.y-h,p.z-h}, {p.x-h,p.y-h,p.z+h}, {p.x-h,p.y+h,p.z+h}, {p.x-h,p.y+h,p.z-h}, {-1,0,0}, u,u,u,u, c);
            }
            if (!pVerts.empty()) {
                dynMesh.upload(pVerts, GL_DYNAMIC_DRAW);
                drawMesh(dynMesh, Mat4::identity(), whiteTex, {1, 1, 1}, 0.95f);
            }
        }

        // 4. Translucent Energy Beams, Lightning Arcs, Shockwave Rings & 3D Localized ChronoDomes!
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        glDepthMask(GL_FALSE);

        // Railgun & Ion Lance beams
        for (const auto& rb : gs.railBeams) {
            float frac = clampf(rb.life / std::max(rb.maxLife, 0.001f), 0.0f, 1.0f);
            Vec3 delta = rb.end - rb.start;
            float len = length(delta);
            if (len < 0.05f) continue;

            Mat4 orient = orientAlongDir((rb.start + rb.end) * 0.5f, delta);
            float coreW = 0.032f + 0.048f * frac;
            drawMesh(cubeMesh, orient * Mat4::scale({coreW, coreW, len}),
                     whiteTex, {1.0f, 0.96f, 1.0f}, 1.0f, 0.0f, frac * 0.95f);
            drawMesh(cubeMesh, orient * Mat4::scale({coreW * 2.0f, coreW * 2.0f, len}),
                     whiteTex, rb.color, 1.0f, 0.0f, frac * 0.48f);

            int ringCount = std::clamp(static_cast<int>(len / 2.0f), 3, 12);
            for (int i = 0; i < ringCount; ++i) {
                float u = 0.12f + 0.84f * (static_cast<float>(i) + 0.5f) / ringCount;
                Vec3 rp = lerp(rb.start, rb.end, u);
                float rScale = 0.16f + (1.0f - frac) * 0.24f;
                Mat4 rm = basisFromNormal(rp, delta, rScale) * Mat4::rotateY(t * 7.0f + u * 8.0f);
                drawMesh(ringMesh, rm, whiteTex, rb.color, 1.0f, 0.0f, frac * 0.78f);
            }
        }

        // Explicit Lightning Arcs
        for (size_t i = 0; i < gs.lightningArcs.size(); ++i) {
            const auto& la = gs.lightningArcs[i];
            float frac = clampf(la.life / std::max(la.maxLife, 0.001f), 0.0f, 1.0f);
            renderLightningBolt(la.start, la.end, la.color, frac, t, static_cast<float>(i + 1) * 1.37f);
        }

        // Active Continuous Arc-Lightning Beams
        if (gs.player.alive && !gs.player.isSpectator && gs.player.lightningActive && gs.screen == GameScreen::Playing) {
            Vec3 fwd = forwardDir(gs.player.yaw, gs.player.pitch);
            Vec3 rgt = rightDir(gs.player.yaw);
            Vec3 up  = normalize(cross(rgt, fwd));
            Vec3 muzzle = gs.player.eyePos() + rgt * 0.24f - up * 0.17f + fwd * 0.62f;
            Vec3 col = (gs.player.quadTimer > 0.0f) ? Vec3{1.0f, 0.88f, 0.22f} : Vec3{0.38f, 0.82f, 1.0f};
            renderLightningBolt(muzzle, gs.player.lightningEnd, col, 1.0f, t, 3.1f);
            renderLightningBolt(muzzle, gs.player.lightningEnd, {0.65f, 0.92f, 1.0f}, 0.65f, t + 0.07f, 7.9f);
        }
        for (const auto& bot : gs.bots) {
            if (!bot.alive || bot.isSpectator || !bot.lightningActive) continue;
            Vec3 fwd = forwardDir(bot.yaw, bot.pitch);
            Vec3 rgt = rightDir(bot.yaw);
            Vec3 muzzle = bot.eyePos() + rgt * 0.38f - Vec3{0.0f, 0.18f, 0.0f} + fwd * 0.65f;
            Vec3 col = (bot.quadTimer > 0.0f) ? Vec3{1.0f, 0.88f, 0.22f} : Vec3{0.38f, 0.82f, 1.0f};
            renderLightningBolt(muzzle, bot.lightningEnd, col, 1.0f, t, static_cast<float>(bot.id) * 5.3f);
        }

        // 3D Grapple Energy Rope (Glowing Cyan Segmented Beam from Off-Hand to grapplePoint!)
        auto drawGrappleRope = [&](const Vec3& start, const Vec3& end) {
            Vec3 delta = end - start;
            float len = length(delta);
            if (len < 0.15f) return;
            Vec3 dir = delta / len;
            Vec3 ref = (std::fabs(dir.y) < 0.92f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
            Vec3 rgt = normalize(cross(dir, ref));
            Vec3 up  = cross(rgt, dir);
            constexpr int SEGS = 8;
            Vec3 prev = start;
            for (int i = 1; i <= SEGS; ++i) {
                float u = static_cast<float>(i) / static_cast<float>(SEGS);
                float wave = std::sin(u * PI) * std::sin(t * 26.0f - u * 10.0f) * 0.055f;
                Vec3 cur = lerp(start, end, u) + up * wave;
                Vec3 seg = cur - prev;
                float sLen = length(seg);
                if (sLen > 0.01f) {
                    Mat4 om = orientAlongDir((prev + cur) * 0.5f, seg);
                    drawMesh(cubeMesh, om * Mat4::scale({0.026f, 0.026f, sLen * 1.03f}),
                             whiteTex, {0.88f, 1.00f, 0.98f}, 1.0f, 0.0f, 0.96f);
                    drawMesh(cubeMesh, om * Mat4::scale({0.072f, 0.072f, sLen * 1.03f}),
                             whiteTex, {0.20f, 1.00f, 0.82f}, 1.0f, 0.0f, 0.54f);
                }
                prev = cur;
            }
            // Pulsing energy travel rings zipping from anchor back to fighter
            int rCnt = std::clamp(static_cast<int>(len / 3.2f), 2, 7);
            for (int r = 0; r < rCnt; ++r) {
                float u = std::fmod(1.0f - std::fmod(t * 2.4f + static_cast<float>(r) / rCnt, 1.0f), 1.0f);
                Vec3 rp = lerp(start, end, u);
                Mat4 rm = basisFromNormal(rp, delta, 0.16f) * Mat4::rotateY(t * 8.0f);
                drawMesh(ringMesh, rm, whiteTex, {0.25f, 1.0f, 0.80f}, 1.0f, 0.0f, 0.82f);
            }
            // Glowing grapple anchor diamond & ring at grapplePoint
            Mat4 anch = Mat4::translate(end) * Mat4::rotateY(t * 10.0f) * Mat4::rotateX(t * 7.0f);
            drawMesh(octaMesh, anch * Mat4::scale({0.28f, 0.28f, 0.28f}), whiteTex, {0.35f, 1.0f, 0.85f}, 1.0f, 0.0f, 0.95f);
            drawMesh(ringMesh, basisFromNormal(end, delta, 0.36f) * Mat4::rotateY(t * 6.0f),
                     whiteTex, {0.20f, 1.0f, 0.78f}, 1.0f, 0.0f, 0.88f);
        };
        if (gs.player.alive && !gs.player.isSpectator && gs.player.grappleActive && gs.screen == GameScreen::Playing) {
            Vec3 fwd = forwardDir(gs.player.yaw, gs.player.pitch);
            Vec3 rgt = rightDir(gs.player.yaw);
            Vec3 up  = normalize(cross(rgt, fwd));
            Vec3 offHand = gs.player.eyePos() - rgt * 0.26f - up * 0.20f + fwd * 0.44f;
            drawGrappleRope(offHand, gs.player.grapplePoint);
        }
        for (const auto& bot : gs.bots) {
            if (!bot.alive || bot.isSpectator || !bot.grappleActive) continue;
            Vec3 fwd = forwardDir(bot.yaw, bot.pitch);
            Vec3 rgt = rightDir(bot.yaw);
            Vec3 offHand = bot.eyePos() - rgt * 0.36f - Vec3{0.0f, 0.20f, 0.0f} + fwd * 0.36f;
            drawGrappleRope(offHand, bot.grapplePoint);
        }

        // Shockwave rings
        for (const auto& sw : gs.shockwaves) {
            float frac = clampf(sw.life / std::max(sw.maxLife, 0.001f), 0.0f, 1.0f);
            Mat4 rm = basisFromNormal(sw.pos, sw.normal, std::max(sw.radius, 0.1f));
            drawMesh(ringMesh, rm, whiteTex, sw.color, 1.0f, 0.0f, frac * 0.88f);
        }

        // Additive outer aura glow around flying Nova orbs
        for (const auto& p : gs.projectiles) {
            if (p.type != WeaponType::Nova) continue;
            float pulse = 1.15f + 0.20f * std::sin(t * 20.0f);
            Mat4 m = Mat4::translate(p.pos) * Mat4::rotateY(t * 5.0f) * Mat4::scale({1.25f * pulse, 1.25f * pulse, 1.25f * pulse});
            drawMesh(octaMesh, m, whiteTex, {1.0f, 0.22f, 0.72f}, 1.0f, 0.0f, 0.35f);
        }

        // 3D Localized Chrono Domes (pulsing translucent violet-cyan energy dome sphere + ground rings!)
        if (!gs.chronoDomes.empty()) {
            glDisable(GL_CULL_FACE);
            for (size_t i = 0; i < gs.chronoDomes.size(); ++i) {
                const auto& cd = gs.chronoDomes[i];
                float lifeFrac = clampf(cd.life / std::max(cd.maxLife, 0.01f), 0.0f, 1.0f);
                float popIn = clampf((cd.maxLife - cd.life) * 5.5f, 0.15f, 1.0f);
                float fadeOut = clampf(cd.life * 2.2f, 0.0f, 1.0f);
                float rad = cd.radius * popIn;
                float pulse = 0.86f + 0.14f * std::sin(t * 7.5f + static_cast<float>(i));
                Vec3 domeCol = lerp(cd.color, {0.22f, 0.90f, 1.0f}, 0.25f + 0.20f * std::sin(t * 4.5f));

                // Translucent energy dome sphere (rendered double-sided so visible inside & out!)
                Mat4 domeM = Mat4::translate(cd.pos)
                           * Mat4::rotateY(t * 0.45f)
                           * Mat4::scale({rad, rad * 0.82f, rad});
                drawMesh(sphereMesh, domeM, texOf(TexId::PortalVortex), domeCol, 0.88f, 0.0f,
                         0.16f * fadeOut * pulse, {0.35f, 0.96f, 1.0f}, 1.65f * fadeOut);

                // Crisp glowing ground perimeter ring
                Mat4 gRing = Mat4::translate(cd.pos + Vec3{0.0f, 0.10f, 0.0f})
                           * Mat4::rotateY(t * 1.1f)
                           * Mat4::scale({rad, 1.0f, rad});
                drawMesh(ringMesh, gRing, whiteTex, {0.42f, 0.96f, 1.0f}, 1.0f, 0.0f, 0.88f * fadeOut);

                // Spinning tilted meridian energy arc
                Mat4 mRing = Mat4::translate(cd.pos + Vec3{0.0f, rad * 0.18f, 0.0f})
                           * Mat4::rotateY(-t * 1.3f)
                           * Mat4::rotateX(0.45f)
                           * Mat4::scale({rad * 0.96f, 1.0f, rad * 0.96f});
                drawMesh(ringMesh, mRing, whiteTex, cd.color, 1.0f, 0.0f, 0.56f * fadeOut);

                // Center floating chrono core crystal
                Mat4 coreM = Mat4::translate(cd.pos + Vec3{0.0f, 1.45f + std::sin(t * 4.0f) * 0.18f, 0.0f})
                           * Mat4::rotateY(t * 3.8f) * Mat4::rotateX(t * 2.4f)
                           * Mat4::scale({0.65f * lifeFrac + 0.35f, 1.05f, 0.65f * lifeFrac + 0.35f});
                drawMesh(octaMesh, coreM, whiteTex, {0.72f, 0.96f, 1.0f}, 1.0f, 0.0f, 0.85f * fadeOut);
            }
            glEnable(GL_CULL_FACE);
        }

        glDepthMask(GL_TRUE);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDisable(GL_BLEND);
    }

    // ------------------------------------------------------------------------
    // First-Person 3D Weapon Viewmodel (ALL 12 DISTINCT PS2 WEAPONS + 5 SKINS!)
    // ------------------------------------------------------------------------

    void renderViewmodel(const Fighter& player, const RenderSettings& settings, float aspect, float t) {
        if (!player.alive || player.isSpectator) return;

        glClear(GL_DEPTH_BUFFER_BIT);

        Mat4 vmProj = Mat4::perspective(70.0f * DEG2RAD, aspect, 0.04f, 12.0f);
        curVP = vmProj;

        rfgl::glUniform1f(uFogEnd, -1.0f);
        rfgl::glUniform3f(uCamPos, 0.0f, 0.0f, 0.0f);
        rfgl::glUniform3f(uAmbient, 0.36f, 0.36f, 0.42f);
        Vec3 vmSun = normalize({0.48f, 0.72f, 0.50f});
        rfgl::glUniform3f(uSunDir, vmSun.x, vmSun.y, vmSun.z);
        rfgl::glUniform3f(uSunColor, 0.94f, 0.90f, 0.86f);

        float vmLPos[6] = {};
        float vmLCol[6] = {};
        float vmLRad[2] = {};
        int vmLCount = 0;
        if (settings.dynamicLights) {
            if (player.muzzleFlashTimer > 0.0f || player.lightningActive) {
                const auto& ws = WEAPON_TABLE[static_cast<int>(player.weapon)];
                vmLPos[0] = 0.25f; vmLPos[1] = -0.15f; vmLPos[2] = -1.05f;
                float vmK = reducedFlashFx ? 0.8f : 2.2f;
                vmLCol[0] = ws.accentColor.x * vmK;
                vmLCol[1] = ws.accentColor.y * vmK;
                vmLCol[2] = ws.accentColor.z * vmK;
                vmLRad[0] = 2.6f;
                ++vmLCount;
            }
            if (player.quadTimer > 0.0f || player.shieldTimer > 0.0f) {
                Vec3 aura = (player.quadTimer > 0.0f) ? Vec3{1.2f, 0.88f, 0.18f} : Vec3{0.20f, 0.92f, 1.15f};
                vmLPos[vmLCount * 3 + 0] = -0.25f;
                vmLPos[vmLCount * 3 + 1] = 0.20f;
                vmLPos[vmLCount * 3 + 2] = -0.45f;
                vmLCol[vmLCount * 3 + 0] = aura.x;
                vmLCol[vmLCount * 3 + 1] = aura.y;
                vmLCol[vmLCount * 3 + 2] = aura.z;
                vmLRad[vmLCount] = 2.4f;
                ++vmLCount;
            }
        }
        rfgl::glUniform1i(uLightCount, vmLCount);
        if (vmLCount > 0) {
            rfgl::glUniform3fv(uLightPos, vmLCount, vmLPos);
            rfgl::glUniform3fv(uLightColor, vmLCount, vmLCol);
            rfgl::glUniform1fv(uLightRadius, vmLCount, vmLRad);
        }

        float moveRatio = (settings.viewmodelBob && player.onGround && !player.isSliding)
                        ? clampf(lengthXZ(player.vel) / BASE_RUN_SPEED, 0.0f, 1.2f) : 0.0f;
        float zoomT = clampf(player.zoomFactor, 0.0f, 1.0f);
        float bobScale = 1.0f - zoomT * 0.65f;
        float bobX = std::cos(player.bobPhase * 0.5f) * 0.020f * moveRatio * bobScale;
        float bobY = -std::fabs(std::sin(player.bobPhase * 0.5f)) * 0.024f * moveRatio * bobScale;
        float switchDip = player.weaponSwitchAnim * 0.34f;
        float landDipY  = player.landDip * 0.065f;
        float recoilZ = player.weaponRecoil * 0.14f;
        float recoilPitch = player.weaponRecoil * 0.24f;
        float slideFactor = clampf((FIGHTER_EYE_H - player.eyeHeightCurrent) / (FIGHTER_EYE_H - FIGHTER_SLIDE_EYE_H), 0.0f, 1.0f);
        float slideCant = slideFactor * 0.22f * (1.0f - zoomT * 0.5f);

        Mat4 base = Mat4::translate({lerpf(0.25f, 0.12f, zoomT) + bobX - slideFactor * 0.03f,
                                     lerpf(-0.19f, -0.15f, zoomT) + bobY - switchDip - landDipY - slideFactor * 0.025f,
                                     lerpf(-0.46f, -0.39f, zoomT) + recoilZ})
                  * Mat4::rotateZ(-(player.strafeRoll + player.wallKickRoll * 0.55f + player.wallRideRoll * 0.85f) * 1.9f + slideCant)
                  * Mat4::rotateX(recoilPitch - player.weaponSwitchAnim * 0.55f - player.landDip * 0.14f);

        // Smooth First-Person Weapon Inspect Flourish ([H] player.inspectAnim: 1 -> 0)!
        if (player.inspectAnim > 0.001f) {
            float ins = clampf(player.inspectAnim, 0.0f, 1.0f);
            float env = clampf(std::min(ins * 4.5f, (1.0f - ins) * 4.5f), 0.0f, 1.0f);
            float prog = 1.0f - ins;
            float showcaseYaw = std::sin(prog * TWO_PI) * 0.88f + env * 0.42f;
            float showcaseRoll = -0.38f * env + std::sin(prog * TWO_PI) * 0.22f;
            float showcasePitch = 0.20f * env;
            base = base
                 * Mat4::translate({-0.14f * env, 0.065f * env, -0.05f * env})
                 * Mat4::rotateY(showcaseYaw)
                 * Mat4::rotateZ(showcaseRoll)
                 * Mat4::rotateX(showcasePitch);
        }

        // Quick melee bash: thrust the weapon forward and twist it (the Katana swings instead, below)
        float meleeT = clampf(player.meleeAnim, 0.0f, 1.0f);
        float meleeArc = std::sin(meleeT * PI);
        if (meleeT > 0.0f && player.weapon != WeaponType::Sword) {
            base = base * Mat4::translate({-0.10f * meleeArc, 0.02f * meleeArc, -0.22f * meleeArc})
                        * Mat4::rotateY(0.55f * meleeArc) * Mat4::rotateZ(0.35f * meleeArc);
        }

        GLuint metalTex  = texOf(TexId::WeaponMetal);
        GLuint hazardTex = texOf(TexId::HazardStripe);
        GLuint orangeTex = texOf(TexId::TrimOrange);
        GLuint cyanTex   = texOf(TexId::TrimCyan);

        int wIdx = std::clamp(static_cast<int>(player.weapon), 0, WEAPON_COUNT - 1);
        int skinIdx = std::clamp(player.custom.weaponSkins[wIdx], 0, WEAPON_SKIN_COUNT - 1);
        const WeaponSkinStyle sk = getWeaponSkinStyle(skinIdx, t);

        Vec3 quadMul = ((player.quadTimer > 0.0f) ? Vec3{1.25f, 1.08f, 0.55f} : Vec3{1.0f, 1.0f, 1.0f}) * sk.bodyMul;
        auto trimTint = [&](const Vec3& defCol) -> Vec3 { return sk.overrideTrim ? sk.trimCol : defCol; };
        auto drawSkinned = [&](const MeshGPU& m, const Mat4& mdl, GLuint tx, const Vec3& col, float em = 0.0f) {
            drawMesh(m, mdl, tx, col, em + sk.emissiveBoost, 0.0f, 1.0f, sk.rimCol, sk.rimStrength);
        };
        Vec3 muzzleOffset{0.0f, 0.04f, -0.55f};

        // Apply shimmering Fresnel rim & emissive sheen across ALL 12 first-person weapons for unlocked skins!
        vmSkinRimCol  = sk.rimCol;
        vmSkinRimStr  = sk.rimStrength;
        vmSkinEmBoost = sk.emissiveBoost;

        // Subtle weapon skin accent trim indicator strip on every gun when using a special skin!
        if (skinIdx > 0 && player.weapon != WeaponType::DesertEagle && player.weapon != WeaponType::Sword) {
            float skPulse = 0.85f + 0.15f * std::sin(t * 9.0f);
            drawMesh(cubeMesh, base * Mat4::translate({-0.075f, 0.04f, -0.10f}) * Mat4::scale({0.012f, 0.018f, 0.24f}),
                     whiteTex, sk.trimCol * skPulse, 1.0f);
            drawMesh(cubeMesh, base * Mat4::translate({ 0.075f, 0.04f, -0.10f}) * Mat4::scale({0.012f, 0.018f, 0.24f}),
                     whiteTex, sk.trimCol * skPulse, 1.0f);
        }

        switch (player.weapon) {
            case WeaponType::Shotgun: {
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.02f, 0.04f}) * Mat4::scale({0.14f, 0.13f, 0.36f}),
                         metalTex, Vec3{0.62f, 0.64f, 0.70f} * quadMul);
                drawMesh(cubeMesh, base * Mat4::translate({-0.038f, 0.04f, -0.28f}) * Mat4::scale({0.056f, 0.056f, 0.58f}),
                         metalTex, Vec3{0.48f, 0.50f, 0.56f} * quadMul);
                drawMesh(cubeMesh, base * Mat4::translate({ 0.038f, 0.04f, -0.28f}) * Mat4::scale({0.056f, 0.056f, 0.58f}),
                         metalTex, Vec3{0.48f, 0.50f, 0.56f} * quadMul);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.075f, -0.24f}) * Mat4::scale({0.04f, 0.025f, 0.44f}),
                         texOf(TexId::MetalGrate), Vec3{0.80f, 0.75f, 0.70f} * quadMul);
                float pumpSlide = player.weaponRecoil * 0.08f;
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.03f, -0.24f + pumpSlide}) * Mat4::scale({0.13f, 0.085f, 0.24f}),
                         orangeTex, Vec3{1.0f, 0.55f, 0.18f} * quadMul, 0.12f);
                drawMesh(cubeMesh, base * Mat4::translate({-0.074f, 0.01f, 0.02f}) * Mat4::scale({0.012f, 0.035f, 0.14f}),
                         whiteTex, {1.0f, 0.65f, 0.18f}, 1.0f);
                muzzleOffset = {0.0f, 0.04f, -0.60f};
                break;
            }
            case WeaponType::PulseRifle: {
                // VULCAN PULSE: Sleek tactical dual-rail PS2 sci-fi SMG with glowing gold ammo bar & vented barrel!
                float ammoFrac = clampf(static_cast<float>(player.ammo[static_cast<int>(WeaponType::PulseRifle)]) / 80.0f, 0.08f, 1.0f);
                float pulse = 0.85f + 0.15f * std::sin(t * 14.0f);
                // Compact angled gunmetal receiver
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.015f, 0.06f}) * Mat4::scale({0.145f, 0.145f, 0.36f}),
                         metalTex, Vec3{0.48f, 0.52f, 0.60f} * quadMul);
                // Dual upper/lower tactical rail shroud
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.055f, -0.24f}) * Mat4::scale({0.082f, 0.046f, 0.46f}),
                         metalTex, Vec3{0.72f, 0.76f, 0.84f} * quadMul);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.042f, -0.20f}) * Mat4::scale({0.075f, 0.048f, 0.36f}),
                         metalTex, Vec3{0.58f, 0.62f, 0.70f} * quadMul);
                // Vented barrel core + glowing cooling slots
                drawMesh(hexMesh, base * Mat4::translate({0.0f, 0.012f, -0.32f}) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.064f, 0.48f, 0.064f}),
                         texOf(TexId::MetalGrate), Vec3{0.78f, 0.80f, 0.86f} * quadMul);
                for (int v = 0; v < 4; ++v) {
                    float vz = -0.14f - v * 0.085f;
                    drawMesh(cubeMesh, base * Mat4::translate({-0.045f, 0.015f, vz}) * Mat4::scale({0.018f, 0.026f, 0.045f}),
                             whiteTex, Vec3{1.0f, 0.82f, 0.25f} * pulse, 0.95f);
                }
                // Glowing gold ammo bar on left side & top rail (scales with ammo!)
                float barLen = 0.24f * ammoFrac;
                drawMesh(cubeMesh, base * Mat4::translate({-0.078f, 0.025f, 0.08f - barLen * 0.5f}) * Mat4::scale({0.014f, 0.032f, barLen}),
                         whiteTex, Vec3{1.0f, 0.88f, 0.28f} * pulse, 1.0f);
                // Futuristic holographic reflex sight frame
                drawMesh(cubeMesh, base * Mat4::translate({-0.046f, 0.105f, 0.02f}) * Mat4::scale({0.016f, 0.065f, 0.10f}),
                         metalTex, {0.35f, 0.38f, 0.45f});
                drawMesh(cubeMesh, base * Mat4::translate({ 0.046f, 0.105f, 0.02f}) * Mat4::scale({0.016f, 0.065f, 0.10f}),
                         metalTex, {0.35f, 0.38f, 0.45f});
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.135f, 0.02f}) * Mat4::scale({0.105f, 0.014f, 0.10f}),
                         metalTex, {0.42f, 0.46f, 0.55f});
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.102f, 0.01f}) * Mat4::scale({0.016f, 0.016f, 0.010f}),
                         whiteTex, {1.0f, 0.92f, 0.35f}, 1.0f);
                muzzleOffset = {0.0f, 0.015f, -0.58f};
                break;
            }
            case WeaponType::Rocket: {
                drawMesh(hexMesh, base * Mat4::translate({0.02f, 0.02f, -0.14f}) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.23f, 0.78f, 0.23f}),
                         metalTex, Vec3{0.58f, 0.60f, 0.62f} * quadMul);
                drawMesh(cubeMesh, base * Mat4::translate({0.02f, 0.02f, -0.44f}) * Mat4::scale({0.22f, 0.22f, 0.16f}),
                         hazardTex, Vec3{1.0f, 0.92f, 0.35f} * quadMul, 0.15f);
                drawMesh(cubeMesh, base * Mat4::translate({-0.11f, 0.09f, -0.08f}) * Mat4::scale({0.08f, 0.09f, 0.24f}),
                         metalTex, Vec3{0.40f, 0.42f, 0.45f} * quadMul);
                drawMesh(cubeMesh, base * Mat4::translate({-0.11f, 0.09f, 0.05f}) * Mat4::scale({0.05f, 0.05f, 0.02f}),
                         whiteTex, {1.0f, 0.18f, 0.12f}, 1.0f);
                float glow = 0.75f + 0.25f * std::sin(t * 8.0f);
                for (int i = 0; i < 3; ++i) {
                    drawMesh(cubeMesh, base * Mat4::translate({0.02f, 0.12f, -0.04f - i * 0.11f}) * Mat4::scale({0.10f, 0.025f, 0.06f}),
                             whiteTex, Vec3{1.0f, 0.42f, 0.10f} * glow, 1.0f);
                }
                muzzleOffset = {0.02f, 0.02f, -0.58f};
                break;
            }
            case WeaponType::Railgun: {
                float charge = clampf(1.0f - player.fireCooldown / WEAPON_TABLE[static_cast<int>(WeaponType::Railgun)].fireInterval, 0.2f, 1.0f);
                float pulse = 0.8f + 0.2f * std::sin(t * 14.0f);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.02f, 0.08f}) * Mat4::scale({0.16f, 0.15f, 0.32f}),
                         metalTex, Vec3{0.55f, 0.56f, 0.66f} * quadMul);
                drawMesh(cubeMesh, base * Mat4::translate({-0.058f, 0.02f, -0.34f}) * Mat4::scale({0.042f, 0.075f, 0.76f}),
                         metalTex, Vec3{0.78f, 0.80f, 0.90f} * quadMul);
                drawMesh(cubeMesh, base * Mat4::translate({ 0.058f, 0.02f, -0.34f}) * Mat4::scale({0.042f, 0.075f, 0.76f}),
                         metalTex, Vec3{0.78f, 0.80f, 0.90f} * quadMul);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.02f, -0.32f}) * Mat4::scale({0.032f, 0.032f, 0.68f}),
                         whiteTex, Vec3{0.76f, 0.28f, 1.0f} * (charge * pulse), 1.0f);
                for (int i = 0; i < 4; ++i) {
                    float z = -0.12f - i * 0.14f;
                    drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.02f, z}) * Mat4::scale({0.145f, 0.095f, 0.026f}),
                             whiteTex, Vec3{0.65f, 0.22f, 1.0f} * charge, 0.95f);
                }
                muzzleOffset = {0.0f, 0.02f, -0.74f};
                break;
            }
            case WeaponType::Plasma: {
                float pulse = 0.82f + 0.18f * std::sin(t * 16.0f);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.02f, -0.04f}) * Mat4::scale({0.17f, 0.14f, 0.44f}),
                         metalTex, Vec3{0.56f, 0.66f, 0.74f} * quadMul);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.07f, -0.08f}) * Mat4::scale({0.075f, 0.065f, 0.28f}),
                         cyanTex, Vec3{0.18f, 0.96f, 1.0f} * pulse, 1.0f);
                drawMesh(cubeMesh, base * Mat4::translate({-0.095f, 0.00f, -0.10f}) * Mat4::scale({0.045f, 0.065f, 0.22f}),
                         whiteTex, Vec3{0.15f, 0.90f, 1.0f} * pulse, 1.0f);
                drawMesh(cubeMesh, base * Mat4::translate({ 0.095f, 0.00f, -0.10f}) * Mat4::scale({0.045f, 0.065f, 0.22f}),
                         whiteTex, Vec3{0.15f, 0.90f, 1.0f} * pulse, 1.0f);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.065f, -0.36f}) * Mat4::scale({0.036f, 0.036f, 0.26f}),
                         metalTex, Vec3{0.75f, 0.85f, 0.92f} * quadMul);
                drawMesh(cubeMesh, base * Mat4::translate({-0.06f, -0.035f, -0.36f}) * Mat4::scale({0.036f, 0.036f, 0.26f}),
                         metalTex, Vec3{0.75f, 0.85f, 0.92f} * quadMul);
                drawMesh(cubeMesh, base * Mat4::translate({ 0.06f, -0.035f, -0.36f}) * Mat4::scale({0.036f, 0.036f, 0.26f}),
                         metalTex, Vec3{0.75f, 0.85f, 0.92f} * quadMul);
                drawMesh(octaMesh, base * Mat4::translate({0.0f, 0.01f, -0.38f}) * Mat4::rotateZ(t * 10.0f) * Mat4::scale({0.08f, 0.08f, 0.08f}),
                         whiteTex, {0.45f, 0.98f, 1.0f}, 1.0f);
                muzzleOffset = {0.0f, 0.01f, -0.52f};
                break;
            }
            case WeaponType::Lightning: {
                float jitter = player.lightningActive ? 1.35f : 0.90f;
                float pulse = 0.80f + 0.20f * std::sin(t * 24.0f);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.02f, 0.06f}) * Mat4::scale({0.17f, 0.14f, 0.34f}),
                         metalTex, Vec3{0.68f, 0.74f, 0.86f} * quadMul);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.075f, 0.02f}) * Mat4::scale({0.05f, 0.045f, 0.24f}),
                         whiteTex, Vec3{0.35f, 0.82f, 1.0f} * pulse, 1.0f);
                for (int side = -1; side <= 1; side += 2) {
                    float sx = side * 0.068f;
                    drawMesh(hexMesh, base * Mat4::translate({sx, 0.02f, -0.28f}) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.062f, 0.56f, 0.062f}),
                             metalTex, Vec3{0.82f, 0.88f, 0.96f} * quadMul);
                    for (int c = 0; c < 4; ++c) {
                        float cz = -0.10f - c * 0.11f;
                        drawMesh(hexMesh, base * Mat4::translate({sx, 0.02f, cz}) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.088f, 0.028f, 0.088f}),
                                 orangeTex, Vec3{0.96f, 0.56f, 0.22f} * quadMul, 0.25f);
                    }
                    drawMesh(cubeMesh, base * Mat4::translate({sx * 0.82f, 0.02f, -0.58f}) * Mat4::scale({0.028f, 0.028f, 0.11f}),
                             metalTex, {0.92f, 0.96f, 1.0f}, 0.2f);
                }
                float arcOffY = std::sin(t * 48.0f) * 0.012f * jitter;
                drawMesh(octaMesh, base * Mat4::translate({0.0f, 0.02f + arcOffY, -0.46f}) * Mat4::rotateZ(t * 18.0f) * Mat4::scale({0.095f * jitter, 0.095f * jitter, 0.22f}),
                         whiteTex, {0.35f, 0.85f, 1.0f}, 1.0f);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.02f - arcOffY, -0.52f}) * Mat4::rotateZ(std::sin(t * 38.0f) * 0.6f) * Mat4::scale({0.11f, 0.018f * jitter, 0.018f * jitter}),
                         whiteTex, {0.92f, 0.98f, 1.0f}, 1.0f);
                muzzleOffset = {0.0f, 0.02f, -0.62f};
                break;
            }
            case WeaponType::Flak: {
                float heat = 0.78f + 0.22f * std::sin(t * 10.0f);
                float drumSpin = player.weaponRecoil * 1.4f;
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.02f, 0.05f}) * Mat4::scale({0.20f, 0.17f, 0.34f}),
                         orangeTex, Vec3{1.0f, 0.64f, 0.16f} * quadMul, 0.08f);
                drawMesh(hexMesh, base * Mat4::translate({0.0f, 0.02f, -0.14f}) * Mat4::rotateZ(drumSpin) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.24f, 0.32f, 0.24f}),
                         metalTex, Vec3{0.58f, 0.56f, 0.52f} * quadMul);
                for (int i = 0; i < 3; ++i) {
                    float sz = -0.04f - i * 0.09f;
                    drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.135f, sz}) * Mat4::scale({0.12f, 0.024f, 0.045f}),
                             whiteTex, Vec3{1.0f, 0.50f, 0.10f} * heat, 1.0f);
                    drawMesh(cubeMesh, base * Mat4::translate({-0.125f, 0.02f, sz}) * Mat4::scale({0.022f, 0.075f, 0.042f}),
                             whiteTex, Vec3{1.0f, 0.42f, 0.08f} * heat, 1.0f);
                }
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.02f, -0.40f}) * Mat4::scale({0.28f, 0.19f, 0.22f}),
                         hazardTex, Vec3{1.0f, 0.90f, 0.28f} * quadMul, 0.15f);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.02f, -0.49f}) * Mat4::scale({0.20f, 0.11f, 0.05f}),
                         whiteTex, Vec3{1.0f, 0.62f, 0.16f} * (1.15f * heat), 1.0f);
                muzzleOffset = {0.0f, 0.02f, -0.56f};
                break;
            }
            case WeaponType::Grenade: {
                // LOBBER GRENADE: Chunky revolving 6-chamber green-hazard drum grenade launcher!
                float drumRot = player.weaponRecoil * 1.15f + static_cast<float>(player.shotsFired % 6) * (TWO_PI / 6.0f);
                float glow = 0.82f + 0.18f * std::sin(t * 10.0f);
                // Heavy olive-steel rear housing
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.02f, 0.12f}) * Mat4::scale({0.17f, 0.16f, 0.28f}),
                         metalTex, Vec3{0.44f, 0.52f, 0.42f} * quadMul);
                // Top folding rangefinder sight + lime indicator LED
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.11f, 0.05f}) * Mat4::scale({0.08f, 0.06f, 0.14f}),
                         metalTex, {0.32f, 0.36f, 0.34f});
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.125f, 0.125f}) * Mat4::scale({0.045f, 0.022f, 0.012f}),
                         whiteTex, Vec3{0.42f, 1.0f, 0.28f} * glow, 1.0f);
                // Oversized revolving 6-chamber green-hazard drum!
                Mat4 drumM = base * Mat4::translate({0.0f, -0.01f, -0.10f}) * Mat4::rotateZ(drumRot);
                drawMesh(hexMesh, drumM * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.28f, 0.26f, 0.28f}),
                         hazardTex, Vec3{0.58f, 0.94f, 0.34f} * quadMul, 0.14f);
                for (int c = 0; c < 6; ++c) {
                    float a = (static_cast<float>(c) / 6.0f) * TWO_PI;
                    drawMesh(cubeMesh, drumM * Mat4::translate({std::cos(a) * 0.095f, std::sin(a) * 0.095f, -0.135f}) * Mat4::scale({0.046f, 0.046f, 0.025f}),
                             whiteTex, Vec3{0.42f, 1.0f, 0.28f} * glow, 1.0f);
                }
                // Wide flared grenade launcher tube + hazard collar
                drawMesh(hexMesh, base * Mat4::translate({0.0f, 0.045f, -0.34f}) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.14f, 0.34f, 0.14f}),
                         metalTex, Vec3{0.48f, 0.54f, 0.46f} * quadMul);
                drawMesh(hexMesh, base * Mat4::translate({0.0f, 0.045f, -0.46f}) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.165f, 0.08f, 0.165f}),
                         hazardTex, Vec3{0.62f, 1.0f, 0.32f} * quadMul, 0.22f);
                muzzleOffset = {0.0f, 0.045f, -0.54f};
                break;
            }
            case WeaponType::IonLance: {
                // THERMAL LANCE: Elongated sleek white-gold solar rifle with glowing incandescent amber focusing rings!
                float charge = clampf(1.0f - player.fireCooldown / WEAPON_TABLE[static_cast<int>(WeaponType::IonLance)].fireInterval, 0.35f, 1.0f);
                float pulse = 0.84f + 0.16f * std::sin(t * 16.0f);
                // Sleek pearl-white & brushed-gold aerodynamic receiver
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.015f, 0.08f}) * Mat4::scale({0.14f, 0.135f, 0.36f}),
                         metalTex, Vec3{0.96f, 0.94f, 0.88f} * quadMul, 0.08f);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.065f, 0.04f}) * Mat4::scale({0.075f, 0.040f, 0.26f}),
                         metalTex, Vec3{1.0f, 0.84f, 0.36f} * quadMul, 0.15f);
                // Long twin solar conduit barrel
                drawMesh(cubeMesh, base * Mat4::translate({-0.036f, 0.02f, -0.34f}) * Mat4::scale({0.026f, 0.042f, 0.74f}),
                         metalTex, Vec3{0.96f, 0.95f, 0.92f} * quadMul, 0.10f);
                drawMesh(cubeMesh, base * Mat4::translate({ 0.036f, 0.02f, -0.34f}) * Mat4::scale({0.026f, 0.042f, 0.74f}),
                         metalTex, Vec3{0.96f, 0.95f, 0.92f} * quadMul, 0.10f);
                // Incandescent central solar beam channel
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.02f, -0.34f}) * Mat4::scale({0.024f, 0.024f, 0.70f}),
                         whiteTex, Vec3{1.0f, 0.78f, 0.18f} * (charge * pulse), 1.0f);
                // 4 Glowing incandescent amber-gold focusing rings along the lance!
                for (int r = 0; r < 4; ++r) {
                    float rz = -0.10f - r * 0.155f;
                    float rs = 0.088f - r * 0.008f;
                    drawMesh(ringMesh, base * Mat4::translate({0.0f, 0.02f, rz}) * Mat4::rotateX(PI * 0.5f) * Mat4::rotateY(t * 4.5f + r * 0.9f) * Mat4::scale({rs, 1.0f, rs}),
                             whiteTex, Vec3{1.0f, 0.80f, 0.22f} * (charge * pulse), 1.0f);
                }
                // Spinning solar emitter diamond at muzzle tip
                drawMesh(octaMesh, base * Mat4::translate({0.0f, 0.02f, -0.71f}) * Mat4::rotateZ(t * 11.0f) * Mat4::scale({0.075f * charge, 0.075f * charge, 0.12f}),
                         whiteTex, {1.0f, 0.94f, 0.52f}, 1.0f);
                muzzleOffset = {0.0f, 0.02f, -0.76f};
                break;
            }
            case WeaponType::Nova: {
                float charge = clampf(1.0f - player.fireCooldown / WEAPON_TABLE[static_cast<int>(WeaponType::Nova)].fireInterval, 0.35f, 1.0f);
                float pulse = 0.88f + 0.18f * std::sin(t * 14.0f);
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, -0.02f, 0.08f}) * Mat4::scale({0.26f, 0.22f, 0.36f}),
                         metalTex, Vec3{0.44f, 0.40f, 0.54f} * quadMul);
                for (int side = -1; side <= 1; side += 2) {
                    drawMesh(cubeMesh, base * Mat4::translate({side * 0.135f, 0.01f, -0.26f}) * Mat4::scale({0.068f, 0.145f, 0.58f}),
                             metalTex, Vec3{0.58f, 0.52f, 0.72f} * quadMul);
                    drawMesh(cubeMesh, base * Mat4::translate({side * 0.098f, 0.01f, -0.28f}) * Mat4::scale({0.020f, 0.052f, 0.50f}),
                             whiteTex, Vec3{1.0f, 0.20f, 0.64f} * (charge * pulse), 1.0f);
                    drawMesh(cubeMesh, base * Mat4::translate({side * 0.115f, 0.01f, -0.58f}) * Mat4::scale({0.045f, 0.10f, 0.10f}),
                             whiteTex, Vec3{1.0f, 0.82f, 0.24f} * charge, 0.85f);
                }
                drawMesh(cubeMesh, base * Mat4::translate({0.0f, 0.105f, -0.10f}) * Mat4::scale({0.22f, 0.036f, 0.24f}),
                         metalTex, Vec3{0.52f, 0.44f, 0.68f} * quadMul);
                Mat4 orb = base * Mat4::translate({0.0f, 0.015f, -0.34f}) * Mat4::rotateY(t * 7.5f) * Mat4::rotateX(t * 5.2f);
                drawMesh(octaMesh, orb * Mat4::scale({0.11f * charge, 0.11f * charge, 0.11f * charge}),
                         whiteTex, {0.05f, 0.01f, 0.09f}, 0.10f);
                drawMesh(octaMesh, orb * Mat4::rotateZ(t * 9.0f) * Mat4::scale({0.155f * charge * pulse, 0.155f * charge * pulse, 0.155f * charge * pulse}),
                         whiteTex, {1.0f, 0.18f, 0.62f}, 1.0f, 0.0f, 1.0f);
                drawMesh(ringMesh, orb * Mat4::scale({0.185f * charge * pulse, 1.0f, 0.185f * charge * pulse}),
                         whiteTex, {1.0f, 0.84f, 0.22f}, 1.0f);
                muzzleOffset = {0.0f, 0.015f, -0.60f};
                break;
            }
            case WeaponType::DesertEagle: {
                // Iconic Sleek PS2 .50 AE Desert Eagle!
                // Polygonal angular brushed-chrome reciprocating slide (physically blows back via slideBlowback!),
                // triangular heavy barrel shroud with top rail ribs, visible ejection port, angled ergonomic
                // checkered grip, and glowing green tritium front & rear iron sights!
                Mat4 pistol = base * Mat4::translate({-0.04f, 0.015f, -0.09f});
                float blowZ = clampf(player.slideBlowback, 0.0f, 1.5f) * 0.08f;
                float pulse = 0.88f + 0.12f * std::sin(t * 10.0f);
                Vec3 chrome = Vec3{0.88f, 0.90f, 0.95f} * quadMul;
                Vec3 steel  = Vec3{0.62f, 0.66f, 0.72f} * quadMul;
                Vec3 gripDk = Vec3{0.15f, 0.16f, 0.19f} * quadMul;
                Vec3 sightC = trimTint({0.20f, 1.00f, 0.42f});

                // 1. Lower Receiver Frame + Heavy Dust Cover + Beavertail
                drawSkinned(cubeMesh, pistol * Mat4::translate({0.0f, -0.012f, -0.02f}) * Mat4::scale({0.072f, 0.046f, 0.34f}),
                            metalTex, steel, 0.06f);
                drawSkinned(cubeMesh, pistol * Mat4::translate({0.0f, 0.008f, 0.155f}) * Mat4::scale({0.066f, 0.024f, 0.055f}),
                            metalTex, steel, 0.06f);

                // 2. Fixed Heavy Triangular Barrel Shroud (wide base tapering into angled flat-top barrel rib!)
                drawSkinned(cubeMesh, pistol * Mat4::translate({0.0f, 0.026f, -0.175f}) * Mat4::scale({0.078f, 0.056f, 0.215f}),
                            metalTex, chrome, 0.10f);
                drawSkinned(cubeMesh, pistol * Mat4::translate({0.0f, 0.056f, -0.172f}) * Mat4::scale({0.054f, 0.026f, 0.210f}),
                            metalTex, chrome * 1.05f, 0.10f);
                drawSkinned(cubeMesh, pistol * Mat4::translate({0.0f, 0.072f, -0.170f}) * Mat4::scale({0.038f, 0.014f, 0.205f}),
                            metalTex, chrome * 1.08f, 0.10f);
                // Top Picatinny Barrel Rail Ribs!
                for (int r = 0; r < 5; ++r) {
                    drawMesh(cubeMesh, pistol * Mat4::translate({0.0f, 0.083f, -0.092f - r * 0.038f}) * Mat4::scale({0.036f, 0.009f, 0.018f}),
                             texOf(TexId::MetalGrate), sk.overrideTrim ? sk.trimCol : Vec3{0.42f, 0.45f, 0.50f}, sk.overrideTrim ? 0.72f : 0.08f);
                }
                // Exposed stainless barrel chamber (visible inside ejection port when slide blows back!)
                drawSkinned(hexMesh, pistol * Mat4::translate({0.0f, 0.038f, -0.04f}) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.052f, 0.14f, 0.052f}),
                            metalTex, Vec3{0.76f, 0.78f, 0.84f} * quadMul, 0.08f);
                // Heavy recessed .50 AE bore at muzzle
                drawMesh(hexMesh, pistol * Mat4::translate({0.0f, 0.032f, -0.285f}) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.046f, 0.018f, 0.046f}),
                         metalTex, {0.06f, 0.07f, 0.09f}, 0.0f);

                // 3. Reciprocating Angular Brushed-Chrome Slide (physically moves back by slideBlowback * 0.08f!)
                Mat4 slideM = pistol * Mat4::translate({0.0f, 0.0f, blowZ});
                drawSkinned(cubeMesh, slideM * Mat4::translate({0.0f, 0.034f, 0.042f}) * Mat4::scale({0.084f, 0.064f, 0.215f}),
                            metalTex, chrome, 0.12f);
                // Chamfered top slide ridge
                drawSkinned(cubeMesh, slideM * Mat4::translate({0.0f, 0.071f, 0.048f}) * Mat4::scale({0.058f, 0.016f, 0.205f}),
                            metalTex, chrome * 1.06f, 0.12f);
                // Visible dark recessed ejection port cutout on top-right of slide
                drawMesh(cubeMesh, slideM * Mat4::translate({0.028f, 0.052f, -0.012f}) * Mat4::scale({0.034f, 0.036f, 0.074f}),
                         metalTex, {0.08f, 0.09f, 0.12f}, 0.0f);
                // Rear slide cocking serrations on both sides
                for (int sr = 0; sr < 4; ++sr) {
                    float sz = 0.085f + sr * 0.014f;
                    drawMesh(cubeMesh, slideM * Mat4::translate({-0.043f, 0.034f, sz}) * Mat4::scale({0.005f, 0.046f, 0.006f}),
                             metalTex, sk.overrideTrim ? sk.trimCol : Vec3{0.25f, 0.27f, 0.32f}, sk.overrideTrim ? 0.85f : 0.0f);
                    drawMesh(cubeMesh, slideM * Mat4::translate({ 0.043f, 0.034f, sz}) * Mat4::scale({0.005f, 0.046f, 0.006f}),
                             metalTex, sk.overrideTrim ? sk.trimCol : Vec3{0.25f, 0.27f, 0.32f}, sk.overrideTrim ? 0.85f : 0.0f);
                }
                // Cocked rear hammer
                drawMesh(cubeMesh, pistol * Mat4::translate({0.0f, 0.022f, 0.160f}) * Mat4::rotateX(-0.45f - blowZ * 3.5f) * Mat4::scale({0.018f, 0.034f, 0.022f}),
                         metalTex, steel, 0.05f);

                // 4. Glowing Green Tritium Front & Dual Rear Iron Sights!
                drawMesh(cubeMesh, pistol * Mat4::translate({0.0f, 0.088f, -0.258f}) * Mat4::scale({0.012f, 0.020f, 0.018f}),
                         metalTex, {0.18f, 0.20f, 0.24f}, 0.0f);
                drawMesh(cubeMesh, pistol * Mat4::translate({0.0f, 0.093f, -0.250f}) * Mat4::scale({0.009f, 0.009f, 0.008f}),
                         whiteTex, sightC * (1.25f * pulse), 1.0f);
                for (int side = -1; side <= 1; side += 2) {
                    drawMesh(cubeMesh, slideM * Mat4::translate({side * 0.020f, 0.084f, 0.138f}) * Mat4::scale({0.014f, 0.018f, 0.016f}),
                             metalTex, {0.18f, 0.20f, 0.24f}, 0.0f);
                    drawMesh(cubeMesh, slideM * Mat4::translate({side * 0.020f, 0.086f, 0.147f}) * Mat4::scale({0.008f, 0.008f, 0.006f}),
                             whiteTex, sightC * (1.25f * pulse), 1.0f);
                }

                // 5. Trigger Guard + Trigger + Angled Ergonomic Grip with Dark Checkered Side Panels!
                drawSkinned(cubeMesh, pistol * Mat4::translate({0.0f, -0.056f, -0.02f}) * Mat4::scale({0.028f, 0.012f, 0.095f}),
                            metalTex, steel, 0.05f);
                drawSkinned(cubeMesh, pistol * Mat4::translate({0.0f, -0.036f, -0.064f}) * Mat4::scale({0.028f, 0.044f, 0.012f}),
                            metalTex, steel, 0.05f);
                drawMesh(cubeMesh, pistol * Mat4::translate({0.0f, -0.036f, -0.008f}) * Mat4::rotateX(0.35f) * Mat4::scale({0.012f, 0.032f, 0.012f}),
                         metalTex, {0.30f, 0.32f, 0.36f}, 0.05f);

                Mat4 gripM = pistol * Mat4::translate({0.0f, -0.108f, 0.088f}) * Mat4::rotateX(-0.30f);
                drawSkinned(cubeMesh, gripM * Mat4::scale({0.064f, 0.185f, 0.094f}), metalTex, steel * 0.85f, 0.06f);
                drawMesh(cubeMesh, gripM * Mat4::scale({0.074f, 0.152f, 0.072f}), texOf(TexId::MetalGrate), gripDk, 0.03f);
                // Base magazine plate
                drawMesh(cubeMesh, gripM * Mat4::translate({0.0f, -0.096f, 0.0f}) * Mat4::scale({0.068f, 0.018f, 0.100f}),
                         metalTex, sk.overrideTrim ? sk.trimCol : Vec3{0.22f, 0.24f, 0.28f}, sk.overrideTrim ? 0.55f : 0.05f);
                if (sk.overrideTrim) {
                    drawMesh(cubeMesh, slideM * Mat4::translate({0.0f, 0.022f, 0.030f}) * Mat4::scale({0.088f, 0.010f, 0.195f}),
                             whiteTex, sk.trimCol * pulse, 1.0f);
                }

                muzzleOffset = {-0.04f, 0.048f, -0.42f};
                break;
            }
            case WeaponType::Sword: {
                // Cyber Rift Katana: alternating diagonal Slash 1 / Slash 2 wide sweeping arcs + glowing cyan slash-ribbon trail!
                float swing = meleeT;
                float sweep = (swing > 0.0f) ? (1.0f - swing) : 0.0f; // 0 -> 1 over the swing
                float easeSweep = sweep * sweep * (3.0f - 2.0f * sweep);
                int comboDir = (player.swordCombo % 2 == 0) ? 1 : -1;

                Mat4 hilt;
                if (swing > 0.0f) {
                    if (comboDir > 0) {
                        // SLASH 1: Wide diagonal top-right -> bottom-left sweeping cut!
                        float ox = lerpf(0.24f, -0.52f, easeSweep);
                        float oy = lerpf(0.22f, -0.24f, easeSweep) + std::sin(sweep * PI) * 0.06f;
                        float oz = -0.14f - std::sin(sweep * PI) * 0.18f;
                        float angY = lerpf(-0.45f, 1.45f, easeSweep);
                        float angX = lerpf(-0.25f, -0.95f, easeSweep);
                        float angZ = lerpf(-0.85f, 0.72f, easeSweep);
                        hilt = base * Mat4::translate({ox, oy, oz}) * Mat4::rotateZ(angZ) * Mat4::rotateY(angY) * Mat4::rotateX(angX);
                    } else {
                        // SLASH 2: Reverse diagonal top-left -> bottom-right cross-slash!
                        float ox = lerpf(-0.56f, 0.28f, easeSweep);
                        float oy = lerpf(0.18f, -0.20f, easeSweep) + std::sin(sweep * PI) * 0.06f;
                        float oz = -0.14f - std::sin(sweep * PI) * 0.18f;
                        float angY = lerpf(1.42f, -0.52f, easeSweep);
                        float angX = lerpf(-0.32f, -0.92f, easeSweep);
                        float angZ = lerpf(0.88f, -0.68f, easeSweep);
                        hilt = base * Mat4::translate({ox, oy, oz}) * Mat4::rotateZ(angZ) * Mat4::rotateY(angY) * Mat4::rotateX(angX);
                    }
                } else {
                    // Ready stance: poised diagonal samurai guard with breathing hum
                    float breath = std::sin(t * 2.8f) * 0.015f;
                    hilt = base * Mat4::translate({0.04f, -0.03f + breath, 0.04f})
                         * Mat4::rotateZ(0.22f) * Mat4::rotateY(0.32f) * Mat4::rotateX(-0.52f);
                }

                float glow = 0.88f + 0.12f * std::sin(t * 11.0f);
                Vec3 bladeCol = Vec3{0.84f, 0.92f, 0.98f} * quadMul;
                Vec3 edgeCol  = trimTint({0.25f, 0.98f, 1.00f});
                Vec3 guardCol = sk.overrideTrim ? lerp(sk.trimCol, {1.0f, 0.82f, 0.22f}, 0.5f) : Vec3{1.00f, 0.80f, 0.22f};

                // 1. Angled Diamond-Wrapped Dark Tsuka Handle + Glowing Kashira Pommel
                drawSkinned(cubeMesh, hilt * Mat4::translate({0.0f, 0.0f, 0.14f}) * Mat4::scale({0.038f, 0.050f, 0.26f}),
                            metalTex, Vec3{0.14f, 0.12f, 0.16f} * quadMul, 0.05f);
                for (int w = 0; w < 5; ++w) {
                    drawMesh(octaMesh, hilt * Mat4::translate({0.0f, 0.0f, 0.045f + w * 0.046f}) * Mat4::scale({0.048f, 0.058f, 0.030f}),
                             whiteTex, edgeCol * 0.88f, 0.78f);
                }
                drawMesh(hexMesh, hilt * Mat4::translate({0.0f, 0.0f, 0.275f}) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.058f, 0.034f, 0.058f}),
                         metalTex, guardCol, 0.45f);

                // 2. Glowing Gold Octagonal Tsuba Handguard + Habaki Collar
                drawMesh(hexMesh, hilt * Mat4::translate({0.0f, 0.0f, 0.005f}) * Mat4::rotateX(PI * 0.5f) * Mat4::scale({0.165f, 0.026f, 0.165f}),
                         metalTex, guardCol, 0.55f, 0.0f, 1.0f, edgeCol, 1.15f);
                drawMesh(cubeMesh, hilt * Mat4::translate({0.0f, 0.0f, -0.034f}) * Mat4::scale({0.034f, 0.058f, 0.054f}),
                         metalTex, guardCol * 0.92f, 0.38f);

                // 3. Tapered Curved Chrome Blade + Intense Neon Plasma Cutting Edge + Etched Glowing Fuller!
                for (int seg = 0; seg < 4; ++seg) {
                    float f0 = static_cast<float>(seg) / 4.0f;
                    float segLen = 0.235f;
                    float zc = -0.155f - seg * 0.222f;
                    float yc = f0 * f0 * 0.052f;
                    float pitchCurve = f0 * 0.095f;
                    float wH = lerpf(0.060f, 0.036f, f0);
                    Mat4 sm = hilt * Mat4::translate({0.0f, yc, zc}) * Mat4::rotateX(pitchCurve);
                    drawSkinned(cubeMesh, sm * Mat4::scale({0.015f, wH, segLen}),
                                metalTex, bladeCol, 0.25f);
                    // Intense neon plasma cutting edge
                    drawMesh(cubeMesh, sm * Mat4::translate({0.0f, wH * 0.52f, 0.0f}) * Mat4::scale({0.009f, 0.015f, segLen * 1.02f}),
                             whiteTex, edgeCol * (1.35f * glow), 1.0f);
                    // Etched glowing fuller strip along blade cheeks
                    drawMesh(cubeMesh, sm * Mat4::translate({0.0f, -wH * 0.06f, 0.0f}) * Mat4::scale({0.020f, 0.011f, segLen * 0.92f}),
                             whiteTex, edgeCol * glow, 1.0f);
                }
                // Tapered kissaki tip
                drawMesh(octaMesh, hilt * Mat4::translate({0.0f, 0.062f, -0.99f}) * Mat4::rotateX(0.14f) * Mat4::scale({0.018f, 0.040f, 0.145f}),
                         whiteTex, edgeCol * (1.30f * glow), 1.0f);

                // 4. Glowing Cyan Slash-Ribbon Trail During Active Swings!
                if (swing > 0.03f && swing < 0.96f) {
                    glEnable(GL_BLEND);
                    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
                    glDepthMask(GL_FALSE);
                    glDisable(GL_CULL_FACE);
                    float trailAlpha = std::sin(sweep * PI) * 0.78f;
                    float slashTilt = (comboDir > 0) ? -0.46f : 0.46f;
                    for (int tr = 0; tr < 7; ++tr) {
                        float lag = static_cast<float>(tr) * 0.065f;
                        float u = clampf(sweep - lag, 0.0f, 1.0f);
                        float fade = (1.0f - static_cast<float>(tr) / 7.0f) * trailAlpha;
                        if (fade <= 0.02f) continue;
                        float arcAng = (comboDir > 0) ? lerpf(-0.95f, 1.05f, u) : lerpf(1.05f, -0.95f, u);
                        Mat4 arcM = Mat4::translate({0.0f, -0.04f, -0.52f})
                                  * Mat4::rotateZ(slashTilt)
                                  * Mat4::rotateY(arcAng)
                                  * Mat4::translate({0.0f, 0.0f, -0.42f});
                        drawMesh(cubeMesh, arcM * Mat4::scale({0.14f, 0.016f, 0.28f}),
                                 whiteTex, edgeCol * 1.25f, 1.0f, 0.0f, fade);
                        drawMesh(cubeMesh, arcM * Mat4::scale({0.08f, 0.008f, 0.24f}),
                                 whiteTex, {0.92f, 1.0f, 1.0f}, 1.0f, 0.0f, fade * 0.85f);
                    }
                    glEnable(GL_CULL_FACE);
                    glDepthMask(GL_TRUE);
                    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                    glDisable(GL_BLEND);
                }
                break;
            }
            default: break;
        }

        vmSkinRimStr = 0.0f;
        vmSkinEmBoost = 0.0f;

        if (player.muzzleFlashTimer > 0.0f && !isMeleeWeapon(player.weapon)) {
            const auto& ws = WEAPON_TABLE[static_cast<int>(player.weapon)];
            bool rapid = (player.weapon == WeaponType::PulseRifle || player.weapon == WeaponType::Lightning ||
                          player.weapon == WeaponType::Plasma);
            bool deagle = (player.weapon == WeaponType::DesertEagle);
            // Big crisp golden muzzle flash for the .50 AE Desert Eagle!
            float k = reducedFlashFx ? (rapid ? 0.45f : (deagle ? 0.92f : 0.60f))
                                     : (rapid ? 0.75f : (deagle ? 1.25f : 1.0f));
            float sz = (0.14f + 0.10f * clampf(player.muzzleFlashTimer * 14.0f, 0.0f, 1.0f)) * k;
            Vec3 col = deagle ? Vec3{1.00f, 0.86f, 0.28f} : (ws.accentColor * (reducedFlashFx ? 0.65f : 1.0f));
            Mat4 mf = base * Mat4::translate(muzzleOffset) * Mat4::rotateZ(t * 37.0f);
            drawMesh(cubeMesh, mf * Mat4::scale({sz * 2.3f, sz * 0.45f, sz * 0.5f}), whiteTex, col, 1.0f);
            drawMesh(cubeMesh, mf * Mat4::scale({sz * 0.45f, sz * 2.3f, sz * 0.5f}), whiteTex, col, 1.0f);
            if (deagle) {
                // Crisp angled golden star rays for the .50 AE muzzle blast!
                Mat4 mf2 = base * Mat4::translate(muzzleOffset) * Mat4::rotateZ(t * 37.0f + PI * 0.25f);
                drawMesh(cubeMesh, mf2 * Mat4::scale({sz * 1.85f, sz * 0.34f, sz * 0.4f}), whiteTex, {1.0f, 0.94f, 0.55f}, 1.0f);
                drawMesh(cubeMesh, mf2 * Mat4::scale({sz * 0.34f, sz * 1.85f, sz * 0.4f}), whiteTex, {1.0f, 0.94f, 0.55f}, 1.0f);
                drawMesh(octaMesh, mf * Mat4::scale({sz * 0.85f, sz * 0.85f, sz * 0.85f}), whiteTex, {1.0f, 0.98f, 0.88f}, 1.0f);
            } else if (!reducedFlashFx && !rapid) {
                drawMesh(octaMesh, mf * Mat4::scale({sz * 1.1f, sz * 1.1f, sz * 1.1f}), whiteTex, {1.0f, 0.98f, 0.90f}, 1.0f);
            }
        }
    }

    // ------------------------------------------------------------------------
    // 3D Studio Pedestal Helper (Used by Customize Screen & Intro Cinematic!)
    // ------------------------------------------------------------------------

    void renderShowcasePedestal(const Vec3& pos, const Vec3& accent, float scale, float t) {
        // Dark metallic 2-tier hexagonal platform
        drawMesh(hexMesh, Mat4::translate(pos + Vec3{0.0f, -0.11f, 0.0f}) * Mat4::scale({1.75f * scale, 0.22f, 1.75f * scale}),
                 texOf(TexId::WeaponMetal), {0.26f, 0.29f, 0.36f}, 0.08f, 0.0f, 1.0f, accent, 0.95f);
        drawMesh(hexMesh, Mat4::translate(pos + Vec3{0.0f, -0.02f, 0.0f}) * Mat4::scale({1.38f * scale, 0.08f, 1.38f * scale}),
                 texOf(TexId::FloorTile), {0.42f, 0.46f, 0.54f}, 0.12f, 0.0f, 1.0f, accent, 1.15f);

        // Glowing holographic scanner rings around the pedestal!
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        glDepthMask(GL_FALSE);

        drawMesh(ringMesh, Mat4::translate(pos + Vec3{0.0f, 0.02f, 0.0f}) * Mat4::rotateY(t * 1.2f) * Mat4::scale({1.02f * scale, 1.0f, 1.02f * scale}),
                 whiteTex, accent, 1.0f, 0.0f, 0.92f);
        drawMesh(ringMesh, Mat4::translate(pos + Vec3{0.0f, 0.03f, 0.0f}) * Mat4::rotateY(-t * 1.9f) * Mat4::scale({0.78f * scale, 1.0f, 0.78f * scale}),
                 whiteTex, lerp(accent, {1.0f, 1.0f, 1.0f}, 0.45f), 1.0f, 0.0f, 0.72f);

        float scan = std::fmod(t * 0.55f, 1.0f);
        drawMesh(ringMesh, Mat4::translate(pos + Vec3{0.0f, 0.05f + scan * 1.85f, 0.0f}) * Mat4::rotateY(t * 1.6f) * Mat4::scale({0.88f * scale, 1.0f, 0.88f * scale}),
                 whiteTex, accent, 1.0f, 0.0f, (1.0f - scan) * 0.45f);

        glDepthMask(GL_TRUE);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDisable(GL_BLEND);
    }

    // ------------------------------------------------------------------------
    // 3D Character Customization Showcase Pass (Left Half of Viewport!)
    // ------------------------------------------------------------------------

    void renderCustomizeShowcase3D(const GameState& gs, const RenderSettings& settings, float aspect, float t) {
        glClear(GL_DEPTH_BUFFER_BIT);

        // Position camera shifted +X so the fighter at origin projects cleanly on the LEFT half!
        Vec3 camPos{1.15f, 1.32f, 3.85f};
        Vec3 camTarget{1.12f, 1.00f, 0.0f};
        Mat4 view = Mat4::lookAt(camPos, camTarget, {0.0f, 1.0f, 0.0f});
        Mat4 proj = Mat4::perspective(46.0f * DEG2RAD, aspect, 0.1f, 30.0f);
        curVP = proj * view;

        rfgl::glUniform1f(uFogEnd, -1.0f);
        rfgl::glUniform3f(uCamPos, camPos.x, camPos.y, camPos.z);
        rfgl::glUniform3f(uAmbient, 0.36f, 0.38f, 0.46f);
        Vec3 keySun = normalize({0.55f, 0.72f, 0.65f});
        rfgl::glUniform3f(uSunDir, keySun.x, keySun.y, keySun.z);
        rfgl::glUniform3f(uSunColor, 1.05f, 1.00f, 0.96f);

        Vec3 armorCol = gs.playerProfile.armorColor();
        Vec3 visorCol = gs.playerProfile.visorColor();
        float lPos[9] = {
            -1.8f, 2.2f,  2.2f,
             1.8f, 1.8f, -1.8f,
             0.0f, 0.3f,  1.2f
        };
        float lCol[9] = {
            1.20f, 1.15f, 1.05f,
            armorCol.x * 1.45f, armorCol.y * 1.45f, armorCol.z * 1.45f,
            visorCol.x * 1.10f, visorCol.y * 1.10f, visorCol.z * 1.10f
        };
        float lRad[3] = {8.5f, 7.5f, 5.5f};
        rfgl::glUniform1i(uLightCount, 3);
        rfgl::glUniform3fv(uLightPos, 3, lPos);
        rfgl::glUniform3fv(uLightColor, 3, lCol);
        rfgl::glUniform1fv(uLightRadius, 3, lRad);

        // Glowing hexagonal turntable pedestal
        if (gs.customizeTab == 1) {
            // TAB 1: GUN SKINS — Floating rotating 3D weapon preview with selected skin!
            int wIdx = std::clamp(gs.customizeWeaponIdx, 0, WEAPON_COUNT - 1);
            int skinIdx = std::clamp(gs.playerProfile.weaponSkins[wIdx], 0, WEAPON_SKIN_COUNT - 1);
            WeaponType wt = static_cast<WeaponType>(wIdx);
            WeaponSkinStyle sk = getWeaponSkinStyle(skinIdx, t);
            Vec3 pedCol = sk.overrideTrim ? sk.trimCol : WEAPON_TABLE[wIdx].accentColor;

            renderShowcasePedestal({0.0f, 0.0f, 0.0f}, pedCol, 1.05f, t);

            float hoverY = 1.08f + std::sin(t * 2.4f) * 0.07f;
            float wScale = (wt == WeaponType::DesertEagle) ? 2.55f
                         : (wt == WeaponType::Sword)       ? 1.65f
                                                           : 1.95f;
            Mat4 wM = Mat4::translate({0.0f, hoverY, 0.0f})
                    * Mat4::rotateY(t * 0.85f + 0.6f)
                    * Mat4::rotateX(std::sin(t * 1.1f) * 0.16f)
                    * Mat4::rotateZ(0.14f)
                    * Mat4::scale({wScale, wScale, wScale});
            if (wt == WeaponType::Sword) {
                wM = wM * Mat4::translate({0.0f, 0.0f, 0.42f});
            }
            renderPickupWeaponModel(wt, wM, t, skinIdx);
            return;
        }

        renderShowcasePedestal({0.0f, 0.0f, 0.0f}, armorCol, 1.05f, t);

        // Preview fighter using live playerProfile selections!
        // On Tab 2 (FX & BADGES), live-preview the selected Victory Pose!
        Fighter preview = gs.player;
        preview.id = 0;
        preview.isBot = false;
        preview.isSpectator = false;
        preview.alive = true;
        preview.custom = gs.playerProfile;
        preview.accentColor = armorCol;
        preview.weapon = WeaponType::PulseRifle;

        float spinYaw = PI + std::sin(t * 0.55f) * 0.52f + t * 0.42f;
        Mat4 root = Mat4::translate({0.0f, 0.02f, 0.0f}) * Mat4::rotateY(spinYaw);
        int posePreview = (gs.customizeTab == 2) ? std::clamp(gs.playerProfile.victoryPose, 0, VICTORY_POSE_COUNT - 1) : -1;
        renderFighterModel(preview, settings, t, true, &root, posePreview);
    }

    // ------------------------------------------------------------------------
    // Match Over 3D Champion Victory Pose Spotlight Pass (Left Side Podium!)
    // ------------------------------------------------------------------------

    void renderMatchOverShowcase3D(const GameState& gs, const RenderSettings& settings, float aspect, float t) {
        glClear(GL_DEPTH_BUFFER_BIT);

        // Position camera shifted +X so the winning champion stands dramatically on the LEFT third!
        Vec3 camPos{1.58f, 1.38f, 4.35f};
        Vec3 camTarget{1.48f, 1.08f, 0.0f};
        Mat4 view = Mat4::lookAt(camPos, camTarget, {0.0f, 1.0f, 0.0f});
        Mat4 proj = Mat4::perspective(45.0f * DEG2RAD, aspect, 0.1f, 35.0f);
        curVP = proj * view;

        rfgl::glUniform1f(uFogEnd, -1.0f);
        rfgl::glUniform3f(uCamPos, camPos.x, camPos.y, camPos.z);
        rfgl::glUniform3f(uAmbient, 0.34f, 0.36f, 0.44f);
        Vec3 keySun = normalize({0.42f, 0.80f, 0.55f});
        rfgl::glUniform3f(uSunDir, keySun.x, keySun.y, keySun.z);
        rfgl::glUniform3f(uSunColor, 1.12f, 1.04f, 0.92f);

        const CharacterConfig& wc = gs.winnerConfig;
        Vec3 armorCol = wc.armorColor();
        Vec3 visorCol = wc.visorColor();
        Vec3 goldSpot = gs.playerWon ? Vec3{1.35f, 1.10f, 0.38f} : Vec3{1.25f, 0.42f, 0.36f};

        float lPos[9] = {
            -1.4f, 3.2f,  2.4f,
             1.6f, 2.0f, -1.8f,
             0.0f, 0.4f,  1.6f
        };
        float lCol[9] = {
            goldSpot.x, goldSpot.y, goldSpot.z,
            armorCol.x * 1.55f, armorCol.y * 1.55f, armorCol.z * 1.55f,
            visorCol.x * 1.15f, visorCol.y * 1.15f, visorCol.z * 1.15f
        };
        float lRad[3] = {10.5f, 8.5f, 6.5f};
        rfgl::glUniform1i(uLightCount, 3);
        rfgl::glUniform3fv(uLightPos, 3, lPos);
        rfgl::glUniform3fv(uLightColor, 3, lCol);
        rfgl::glUniform1fv(uLightRadius, 3, lRad);

        // Glowing Champion Podium + Vertical Spotlight Beam!
        renderShowcasePedestal({0.0f, 0.0f, 0.0f}, goldSpot * 0.85f, 1.16f, t);

        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        glDepthMask(GL_FALSE);
        glDisable(GL_CULL_FACE);
        drawMesh(hexMesh, Mat4::translate({0.0f, 2.2f, 0.0f}) * Mat4::rotateY(t * 0.4f) * Mat4::scale({1.55f, 4.4f, 1.55f}),
                 whiteTex, goldSpot * 0.7f, 1.0f, 0.0f, 0.075f);
        glEnable(GL_CULL_FACE);
        glDepthMask(GL_TRUE);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDisable(GL_BLEND);

        Fighter champ;
        champ.id = gs.winnerFighterId;
        champ.isBot = false;
        champ.isSpectator = false;
        champ.alive = true;
        champ.custom = wc;
        champ.accentColor = armorCol;
        champ.weapon = (wc.victoryPose == 1) ? WeaponType::Sword : WeaponType::DesertEagle;

        float yaw = PI + 0.25f + std::sin(t * 0.65f) * 0.34f;
        Mat4 root = Mat4::translate({0.0f, 0.02f, 0.0f}) * Mat4::rotateY(yaw);
        int pose = std::clamp(wc.victoryPose, 0, VICTORY_POSE_COUNT - 1);
        renderFighterModel(champ, settings, t, true, &root, pose);
    }

    // ------------------------------------------------------------------------
    // Pre-Match Intro Cinematic 3D Face-Off Lineup Pass!
    // ------------------------------------------------------------------------

    void renderIntroFaceOff3D(const GameState& gs, const RenderSettings& settings, float aspect, float t) {
        glClear(GL_DEPTH_BUFFER_BIT);

        float dur = std::max(gs.introDuration, 0.1f);
        float progress = clampf(1.0f - gs.introTimer / dur, 0.0f, 1.0f);

        // Smooth 3-beat cinematic camera: YOU -> OPPONENTS -> WIDE FACE-OFF SHOT!
        Vec3 camPos, camTarget;
        if (progress < 0.36f) {
            // Beat 1: Hero low-angle dolly orbiting YOUR fighter on the left pedestal
            float u = progress / 0.36f;
            float e = u * u * (3.0f - 2.0f * u);
            camPos    = lerp({-3.65f, 1.05f, 2.85f}, {-1.85f, 1.42f, 2.55f}, e);
            camTarget = lerp({-2.30f, 1.15f, 0.00f}, {-2.20f, 1.25f, 0.00f}, e);
        } else if (progress < 0.72f) {
            // Beat 2: Dramatic whip-pan across to OPPONENTS lineup on right pedestals
            float u = (progress - 0.36f) / 0.36f;
            float e = u * u * (3.0f - 2.0f * u);
            camPos    = lerp({1.35f, 1.48f, 3.10f}, {3.75f, 1.38f, 3.45f}, e);
            camTarget = lerp({2.20f, 1.15f, -0.35f}, {2.45f, 1.15f, -0.45f}, e);
        } else {
            // Beat 3: Dramatic wide face-off pull-back framing BOTH sides!
            float u = (progress - 0.72f) / 0.28f;
            float e = u * u * (3.0f - 2.0f * u);
            camPos    = lerp({0.25f, 1.65f, 5.25f}, {0.0f, 1.85f, 6.45f}, e);
            camTarget = {0.0f, 1.08f, -0.35f};
        }

        Mat4 view = Mat4::lookAt(camPos, camTarget, {0.0f, 1.0f, 0.0f});
        Mat4 proj = Mat4::perspective(48.0f * DEG2RAD, aspect, 0.1f, 40.0f);
        curVP = proj * view;

        rfgl::glUniform1f(uFogEnd, -1.0f);
        rfgl::glUniform3f(uCamPos, camPos.x, camPos.y, camPos.z);
        rfgl::glUniform3f(uAmbient, 0.35f, 0.36f, 0.44f);
        Vec3 keySun = normalize({0.32f, 0.78f, 0.65f});
        rfgl::glUniform3f(uSunDir, keySun.x, keySun.y, keySun.z);
        rfgl::glUniform3f(uSunColor, 1.05f, 0.98f, 0.92f);

        Vec3 plCol = gs.player.custom.armorColor();
        Vec3 oppCol = gs.bots.empty() ? Vec3{1.0f, 0.32f, 0.24f} : gs.bots[0].accentColor;
        float lPos[9] = {
            -2.4f, 2.5f, 2.2f,
             2.4f, 2.5f, 2.2f,
             0.0f, 1.4f, 1.0f
        };
        float lCol[9] = {
            plCol.x * 1.45f, plCol.y * 1.45f, plCol.z * 1.45f,
            oppCol.x * 1.45f, oppCol.y * 1.45f, oppCol.z * 1.45f,
            1.15f, 0.92f, 0.42f
        };
        float lRad[3] = {9.0f, 9.5f, 8.0f};
        rfgl::glUniform1i(uLightCount, 3);
        rfgl::glUniform3fv(uLightPos, 3, lPos);
        rfgl::glUniform3fv(uLightColor, 3, lCol);
        rfgl::glUniform1fv(uLightRadius, 3, lRad);

        // LEFT SIDE: Player's Customized 3D Fighter on glowing hero pedestal!
        Vec3 playerPos{-2.25f, 0.0f, 0.0f};
        renderShowcasePedestal(playerPos, plCol, 1.0f, t);
        Fighter plShow = gs.player;
        plShow.isBot = false;
        plShow.alive = true;
        Mat4 plRoot = Mat4::translate(playerPos + Vec3{0.0f, 0.02f, 0.0f}) * Mat4::rotateY(PI + 0.58f);
        renderFighterModel(plShow, settings, t, true, &plRoot);

        // RIGHT SIDE: Opponent Fighter(s) in heroic V-formation!
        const size_t nOpp = std::min<size_t>(gs.bots.size(), 5);
        for (size_t i = 0; i < nOpp; ++i) {
            const auto& opp = gs.bots[i];
            Vec3 pos;
            if (nOpp == 1) {
                pos = {2.25f, 0.0f, 0.0f};
            } else {
                // Staggered V-squad lineup (lead opponent front-center, wingmen angled behind)
                static const Vec3 slots[5] = {
                    {2.05f, 0.0f,  0.25f},
                    {3.10f, 0.0f, -0.75f},
                    {1.45f, 0.0f, -1.25f},
                    {3.85f, 0.0f, -1.75f},
                    {2.45f, 0.0f, -2.15f}
                };
                pos = slots[i];
            }
            Vec3 oc = opp.isRemoteHuman ? opp.custom.armorColor() : opp.accentColor;
            renderShowcasePedestal(pos, oc, (i == 0) ? 1.0f : 0.85f, t + static_cast<float>(i) * 0.7f);
            Mat4 oRoot = Mat4::translate(pos + Vec3{0.0f, 0.02f, 0.0f}) * Mat4::rotateY(PI - 0.58f);
            renderFighterModel(opp, settings, t, true, &oRoot);
        }

        // Crackling golden energy face-off divider line between the two sides
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        glDepthMask(GL_FALSE);
        float beamPulse = 0.72f + 0.28f * std::sin(t * 14.0f);
        drawMesh(cubeMesh, Mat4::translate({0.0f, 0.04f, -0.25f}) * Mat4::scale({0.06f, 0.04f, 4.2f}),
                 whiteTex, {1.0f, 0.84f, 0.22f}, 1.0f, 0.0f, 0.82f * beamPulse);
        glDepthMask(GL_TRUE);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDisable(GL_BLEND);
    }

    // ------------------------------------------------------------------------
    // 2D HUD Batcher (Razor-Sharp Pixel UI at Full Window Resolution)
    // ------------------------------------------------------------------------

    void hudBegin(int windowW, int windowH) {
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

        rfgl::glUseProgram(hudProg);
        Mat4 ortho = Mat4::ortho(0.0f, static_cast<float>(windowW), static_cast<float>(windowH), 0.0f);
        rfgl::glUniformMatrix4fv(hOrtho, 1, GL_FALSE, ortho.m);
        rfgl::glActiveTexture(GL_TEXTURE0);
        rfgl::glUniform1i(hTex, 0);

        hudVerts.clear();
        hudBoundTex = whiteTex;
    }

    void hudFlush() {
        if (hudVerts.empty()) return;
        glBindTexture(GL_TEXTURE_2D, hudBoundTex);
        rfgl::glBindVertexArray(hudVao);
        rfgl::glBindBuffer(GL_ARRAY_BUFFER, hudVbo);
        rfgl::glBufferData(GL_ARRAY_BUFFER,
                           static_cast<GLsizeiptr>(hudVerts.size() * sizeof(HudVertex)),
                           hudVerts.data(),
                           GL_DYNAMIC_DRAW);
        glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(hudVerts.size()));
        hudVerts.clear();
    }

    void hudSelectTex(GLuint tex) {
        if (hudBoundTex != tex) {
            hudFlush();
            hudBoundTex = tex;
        }
    }

    void drawRect(float x, float y, float w, float h, float r, float g, float b, float a = 1.0f) {
        hudSelectTex(whiteTex);
        float x1 = x + w, y1 = y + h;
        hudVerts.push_back({x,  y,  0, 0, r, g, b, a});
        hudVerts.push_back({x1, y,  1, 0, r, g, b, a});
        hudVerts.push_back({x1, y1, 1, 1, r, g, b, a});
        hudVerts.push_back({x,  y,  0, 0, r, g, b, a});
        hudVerts.push_back({x1, y1, 1, 1, r, g, b, a});
        hudVerts.push_back({x,  y1, 0, 1, r, g, b, a});
    }

    void drawRectOutline(float x, float y, float w, float h, float t, float r, float g, float b, float a = 1.0f) {
        drawRect(x, y, w, t, r, g, b, a);
        drawRect(x, y + h - t, w, t, r, g, b, a);
        drawRect(x, y + t, t, h - 2.0f * t, r, g, b, a);
        drawRect(x + w - t, y + t, t, h - 2.0f * t, r, g, b, a);
    }

    void drawLine(float x0, float y0, float x1, float y1, float thickness, float r, float g, float b, float a = 1.0f) {
        hudSelectTex(whiteTex);
        float dx = x1 - x0, dy = y1 - y0;
        float len = std::sqrt(dx * dx + dy * dy);
        if (len < 0.001f) return;
        float nx = (-dy / len) * (thickness * 0.5f);
        float ny = ( dx / len) * (thickness * 0.5f);
        hudVerts.push_back({x0 - nx, y0 - ny, 0, 0, r, g, b, a});
        hudVerts.push_back({x1 - nx, y1 - ny, 1, 0, r, g, b, a});
        hudVerts.push_back({x1 + nx, y1 + ny, 1, 1, r, g, b, a});
        hudVerts.push_back({x0 - nx, y0 - ny, 0, 0, r, g, b, a});
        hudVerts.push_back({x1 + nx, y1 + ny, 1, 1, r, g, b, a});
        hudVerts.push_back({x0 + nx, y0 + ny, 0, 1, r, g, b, a});
    }

    void drawTextRaw(float x, float y, float scale, const std::string& text,
                     float r, float g, float b, float a) {
        hudSelectTex(fontTex);
        const float adv = 8.0f * scale;
        float cx = x;
        for (unsigned char ch : text) {
            if (ch == '\n') {
                cx = x;
                y += adv * 1.25f;
                continue;
            }
            if (ch >= 32 && ch < 128) {
                int col = ch & 15;
                int row = ch >> 4;
                float u0 = (col * 8.0f) / 128.0f;
                float u1 = ((col + 1) * 8.0f) / 128.0f;
                float v0 = (row * 8.0f) / 64.0f;
                float v1 = ((row + 1) * 8.0f) / 64.0f;
                float x0 = cx, y0 = y, x1 = cx + adv, y1 = y + adv;
                hudVerts.push_back({x0, y0, u0, v0, r, g, b, a});
                hudVerts.push_back({x1, y0, u1, v0, r, g, b, a});
                hudVerts.push_back({x1, y1, u1, v1, r, g, b, a});
                hudVerts.push_back({x0, y0, u0, v0, r, g, b, a});
                hudVerts.push_back({x1, y1, u1, v1, r, g, b, a});
                hudVerts.push_back({x0, y1, u0, v1, r, g, b, a});
            }
            cx += adv;
        }
    }

    void drawText(float x, float y, float scale, const std::string& text,
                  float r, float g, float b, float a = 1.0f, bool shadow = true) {
        if (shadow) {
            float off = std::max(1.0f, scale * 0.65f);
            drawTextRaw(x + off, y + off, scale, text, 0.0f, 0.0f, 0.0f, a * 0.84f);
        }
        drawTextRaw(x, y, scale, text, r, g, b, a);
    }

    void drawTextCentered(float cx, float y, float scale, const std::string& text,
                          float r, float g, float b, float a = 1.0f) {
        float w = static_cast<float>(text.size()) * 8.0f * scale;
        drawText(cx - w * 0.5f, y, scale, text, r, g, b, a, true);
    }

    void drawTextRight(float rx, float y, float scale, const std::string& text,
                       float r, float g, float b, float a = 1.0f) {
        float w = static_cast<float>(text.size()) * 8.0f * scale;
        drawText(rx - w, y, scale, text, r, g, b, a, true);
    }

    // Registers a pixel-exact clickable UI hitbox and returns true if hovered.
    bool registerButtonHit(float x, float y, float w, float h, int action) {
        if (action != UIA_NONE) {
            uiButtons.push_back({x, y, w, h, action});
        }
        return (mouseX >= x && mouseX <= x + w && mouseY >= y && mouseY <= y + h);
    }

    // Crisp PS2 Mouse-Clickable UI Button with glowing hover highlight + brighter border!
    bool drawButton(float x, float y, float w, float h, int action, const std::string& label,
                    float textScale, Vec3 bgCol, Vec3 borderCol, Vec3 textCol, bool selected = false) {
        bool hovered = registerButtonHit(x, y, w, h, action);

        Vec3 fill = bgCol;
        Vec3 bord = borderCol;
        Vec3 txt  = textCol;
        float bgAlpha = 0.90f;
        float bordAlpha = selected ? 0.98f : 0.78f;
        float thick = selected ? 2.2f : 1.5f;

        if (hovered) {
            fill = lerp(bgCol, borderCol, 0.30f);
            bord = lerp(borderCol, {1.0f, 1.0f, 1.0f}, 0.45f);
            txt  = lerp(textCol, {1.0f, 1.0f, 1.0f}, 0.35f);
            bgAlpha = 0.96f;
            bordAlpha = 1.0f;
            thick = 2.4f;
            // Outer crisp PS2 hover glow halo
            drawRect(x - 2.5f, y - 2.5f, w + 5.0f, h + 5.0f,
                     borderCol.x, borderCol.y, borderCol.z, 0.24f);
        }

        drawRect(x, y, w, h, fill.x, fill.y, fill.z, bgAlpha);
        if (selected || hovered) {
            drawRect(x + 2.0f, y + 2.0f, w - 4.0f, 2.5f, bord.x, bord.y, bord.z, hovered ? 0.92f : 0.60f);
        }
        drawRectOutline(x, y, w, h, thick, bord.x, bord.y, bord.z, bordAlpha);

        if (!label.empty()) {
            float textH = 8.0f * textScale;
            drawTextCentered(x + w * 0.5f, y + (h - textH) * 0.5f, textScale, label, txt.x, txt.y, txt.z, 1.0f);
        }
        return hovered;
    }

    // ------------------------------------------------------------------------
    // Custom Crosshair Renderer (6 Styles + Size / Thickness / Gap / Color / Dot!)
    // ------------------------------------------------------------------------

    void renderCustomCrosshair(const CrosshairConfig& xh, float cx, float cy, float s, float recoilSpread = 0.0f) {
        const int style = std::clamp(xh.style, 0, CROSSHAIR_STYLE_COUNT - 1);
        const Vec3 cc = xh.color();
        const float arm = static_cast<float>(std::clamp(xh.size, 4, 20)) * s;
        const float th  = std::max(1.0f, static_cast<float>(std::clamp(xh.thickness, 1, 4)) * s);
        const float gap = std::max(0.0f, static_cast<float>(std::clamp(xh.gap, 0, 10)) * s + recoilSpread * s);

        auto drawBar = [&](float x, float y, float w, float h) {
            drawRect(x - 1.0f, y - 1.0f, w + 2.0f, h + 2.0f, 0.0f, 0.0f, 0.0f, 0.72f);
            drawRect(x, y, w, h, cc.x, cc.y, cc.z, 0.96f);
        };

        if (style == 0) {
            // CROSS (4 arms with gap)
            drawBar(cx - gap - arm, cy - th * 0.5f, arm, th);
            drawBar(cx + gap,       cy - th * 0.5f, arm, th);
            drawBar(cx - th * 0.5f, cy - gap - arm, th, arm);
            drawBar(cx - th * 0.5f, cy + gap,       th, arm);
        } else if (style == 1) {
            // PLUS (solid intersecting +)
            float full = (arm + gap * 0.45f) * 2.0f;
            drawBar(cx - full * 0.5f, cy - th * 0.5f, full, th);
            drawBar(cx - th * 0.5f,   cy - full * 0.5f, th, full);
        } else if (style == 2) {
            // CIRCLE (clean 16-segment ring)
            float rad = std::max(4.0f * s, arm + gap * 0.7f);
            constexpr int SEGS = 16;
            for (int i = 0; i < SEGS; ++i) {
                float a0 = (static_cast<float>(i) / SEGS) * TWO_PI;
                float a1 = (static_cast<float>(i + 1) / SEGS) * TWO_PI;
                float x0 = cx + std::cos(a0) * rad, y0 = cy + std::sin(a0) * rad;
                float x1 = cx + std::cos(a1) * rad, y1 = cy + std::sin(a1) * rad;
                drawLine(x0, y0, x1, y1, th + 2.0f, 0.0f, 0.0f, 0.0f, 0.68f);
                drawLine(x0, y0, x1, y1, th, cc.x, cc.y, cc.z, 0.96f);
            }
        } else if (style == 3) {
            // CHEVRON (^ precision apex)
            float tipY = cy + gap * 0.35f;
            float legX = arm * 0.95f;
            float legY = arm * 0.85f;
            drawLine(cx - legX, tipY + legY, cx, tipY, th + 2.0f, 0.0f, 0.0f, 0.0f, 0.72f);
            drawLine(cx + legX, tipY + legY, cx, tipY, th + 2.0f, 0.0f, 0.0f, 0.0f, 0.72f);
            drawLine(cx - legX, tipY + legY, cx, tipY, th, cc.x, cc.y, cc.z, 0.96f);
            drawLine(cx + legX, tipY + legY, cx, tipY, th, cc.x, cc.y, cc.z, 0.96f);
        } else if (style == 4) {
            // T-SHAPE (left, right, bottom arms — open top sightline)
            drawBar(cx - gap - arm, cy - th * 0.5f, arm, th);
            drawBar(cx + gap,       cy - th * 0.5f, arm, th);
            drawBar(cx - th * 0.5f, cy + gap,       th, arm);
        }
        // Style 5 is DOT ONLY (or center dot on any style)
        if (xh.centerDot || style == 5) {
            float dotSz = (style == 5) ? std::max(3.0f * s, th * 1.9f) : std::max(2.0f * s, th * 1.15f);
            drawRect(cx - dotSz * 0.5f - 1.0f, cy - dotSz * 0.5f - 1.0f, dotSz + 2.0f, dotSz + 2.0f, 0.0f, 0.0f, 0.0f, 0.75f);
            drawRect(cx - dotSz * 0.5f, cy - dotSz * 0.5f, dotSz, dotSz,
                     (style == 5) ? cc.x : 1.0f, (style == 5) ? cc.y : 1.0f, (style == 5) ? cc.z : 1.0f, 0.98f);
        }
    }

    // ------------------------------------------------------------------------
    // TAB Live Scoreboard Overlay Modal (FFA / TDM / CTF / Gun Game / LMS!)
    // ------------------------------------------------------------------------

    void renderScoreboardOverlay(const GameState& gs, int W, int H) {
        const float s = uiScale(W, H);
        const float wf = static_cast<float>(W);
        const float hf = static_cast<float>(H);
        const float cx = wf * 0.5f;

        struct SbEntry {
            int id = 0;
            bool isLocal = false;
            bool isBot = false;
            bool isSpec = false;
            bool alive = true;
            int team = 0;
            int badgeId = 0;
            int level = 1;
            int scoreVal = 0;
            int frags = 0;
            int deaths = 0;
            int livesLeft = 0;
            int gunTier = 0;
            int pingMs = 0;
            std::string name;
            Vec3 col = {1, 1, 1};
        };

        std::vector<SbEntry> all;
        all.reserve(1 + gs.bots.size());
        auto pushFighter = [&](const Fighter& f, bool isLocal) {
            SbEntry e;
            e.id = f.id;
            e.isLocal = isLocal;
            e.isBot = f.isBot;
            e.isSpec = f.isSpectator;
            e.alive = f.alive;
            e.team = f.team;
            e.badgeId = std::clamp(f.custom.badgeId, 0, BADGE_COUNT - 1);
            e.level = isLocal ? std::max(1, gs.profileStats.level)
                              : (f.isBot ? (1 + static_cast<int>(gs.difficulty) * 2 + (f.id % 3)) : 1);
            e.frags = f.frags;
            e.deaths = f.deaths;
            e.livesLeft = f.livesLeft;
            e.gunTier = f.gunGameTier;
            e.scoreVal = (gs.battleMode == BattleMode::GunGame) ? f.gunGameTier
                       : (gs.battleMode == BattleMode::LastManStanding) ? f.livesLeft
                                                                        : f.frags;
            e.pingMs = isLocal ? gs.currentPingMs : (f.isBot ? 0 : f.pingMs);
            e.name = isLocal ? localCallsign(gs) : (f.name.empty() ? "BOT" : f.name);
            e.col = isTeamMode(gs.battleMode) && (f.team == 1 || f.team == 2)
                  ? teamColorFor(f.team)
                  : ((isLocal || f.isRemoteHuman) ? f.custom.armorColor() : f.accentColor);
            all.push_back(std::move(e));
        };
        pushFighter(gs.player, true);
        for (const auto& b : gs.bots) pushFighter(b, false);

        auto sortEntries = [&](std::vector<SbEntry>& list) {
            std::sort(list.begin(), list.end(), [&](const SbEntry& a, const SbEntry& b) {
                if (a.isSpec != b.isSpec) return !a.isSpec;
                if (a.scoreVal != b.scoreVal) return a.scoreVal > b.scoreVal;
                if (a.frags != b.frags) return a.frags > b.frags;
                if (a.deaths != b.deaths) return a.deaths < b.deaths;
                return a.id < b.id;
            });
        };

        const bool teamMode = isTeamMode(gs.battleMode);
        float modalW = std::min(wf - 44.0f * s, 920.0f * s);
        int estRows = static_cast<int>(all.size()) + (teamMode ? 4 : 2);
        float modalH = clampf((116.0f + estRows * 28.0f) * s, 260.0f * s, hf - 64.0f * s);
        float mx = cx - modalW * 0.5f;
        float my = (hf - modalH) * 0.5f;

        drawRect(mx - 4.0f * s, my - 4.0f * s, modalW + 8.0f * s, modalH + 8.0f * s, 0.02f, 0.08f, 0.14f, 0.42f);
        drawRect(mx, my, modalW, modalH, 0.03f, 0.04f, 0.09f, 0.92f);
        drawRectOutline(mx, my, modalW, modalH, 2.2f * s, 0.28f, 0.90f, 1.0f, 0.92f);

        // Header: Server/Arena Name, Mode, Map Name, Match Timer
        std::string srvTitle = (gs.netRole != NetRole::Offline)
                             ? (gs.lobbyServerName.empty() ? gs.serverNameInput : gs.lobbyServerName)
                             : std::string("RIFTFRAG '99 ARENA");
        drawText(mx + 16.0f * s, my + 12.0f * s, 1.72f * s, srvTitle, 1.0f, 0.90f, 0.32f);
        drawTextRight(mx + modalW - 16.0f * s, my + 14.0f * s, 1.48f * s,
                      formatTimeMMSS(gs.matchTime), 0.35f, 0.96f, 1.0f);

        std::string subLine = std::string(battleModeName(gs.battleMode)) + "   //   "
                            + (gs.map.name.empty() ? mapDisplayName(gs.map.id) : gs.map.name.c_str());
        if (gs.mutatorMode != MutatorMode::Off) {
            subLine += std::string("   //   ") + mutatorModeName(gs.mutatorMode);
        }
        drawText(mx + 16.0f * s, my + 38.0f * s, 1.04f * s, subLine, 0.72f, 0.88f, 0.98f);
        drawRect(mx + 12.0f * s, my + 56.0f * s, modalW - 24.0f * s, 2.0f * s, 0.25f, 0.82f, 1.0f, 0.72f);

        // Column X positions
        float xRank   = mx + 18.0f * s;
        float xBadge  = mx + 80.0f * s;
        float xName   = mx + 148.0f * s;
        float xLv     = mx + modalW * 0.48f;
        float xScore  = mx + modalW * 0.56f;
        float xDeaths = mx + modalW * 0.66f;
        float xKD     = mx + modalW * 0.74f;
        float xPing   = mx + modalW * 0.83f;
        float xStatus = mx + modalW - 18.0f * s;

        const char* scoreHdr = (gs.battleMode == BattleMode::GunGame) ? "TIER"
                             : (gs.battleMode == BattleMode::LastManStanding) ? "LIVES"
                                                                              : "FRAGS";

        auto drawColumnHeader = [&](float y) {
            drawRect(mx + 12.0f * s, y, modalW - 24.0f * s, 20.0f * s, 0.08f, 0.11f, 0.18f, 0.95f);
            drawText(xRank,   y + 5.0f * s, 0.95f * s, teamMode ? "TEAM" : "RK", 0.64f, 0.82f, 0.96f);
            drawText(xBadge,  y + 5.0f * s, 0.95f * s, "BADGE",  0.64f, 0.82f, 0.96f);
            drawText(xName,   y + 5.0f * s, 0.95f * s, "CALLSIGN", 0.64f, 0.82f, 0.96f);
            drawText(xLv,     y + 5.0f * s, 0.95f * s, "LV",     0.64f, 0.82f, 0.96f);
            drawText(xScore,  y + 5.0f * s, 0.95f * s, scoreHdr, 0.64f, 0.82f, 0.96f);
            drawText(xDeaths, y + 5.0f * s, 0.95f * s, "DEATHS", 0.64f, 0.82f, 0.96f);
            drawText(xKD,     y + 5.0f * s, 0.95f * s, "K/D",    0.64f, 0.82f, 0.96f);
            drawText(xPing,   y + 5.0f * s, 0.95f * s, "PING",   0.64f, 0.82f, 0.96f);
            drawTextRight(xStatus, y + 5.0f * s, 0.95f * s, "STATUS", 0.64f, 0.82f, 0.96f);
        };

        auto drawRow = [&](const SbEntry& e, int rankNum, float y) {
            float rowH = 24.0f * s;
            drawRect(mx + 12.0f * s, y, modalW - 24.0f * s, rowH,
                     e.col.x * (e.isLocal ? 0.22f : 0.10f),
                     e.col.y * (e.isLocal ? 0.22f : 0.10f),
                     e.col.z * (e.isLocal ? 0.22f : 0.10f), 0.90f);
            if (e.isLocal) {
                drawRectOutline(mx + 12.0f * s, y, modalW - 24.0f * s, rowH, 1.6f * s, e.col.x, e.col.y, e.col.z, 0.98f);
            }
            std::string rkStr = e.isSpec ? "SPEC"
                              : teamMode ? (e.team == 1 ? "RED" : (e.team == 2 ? "BLUE" : "--"))
                                         : ("#" + std::to_string(rankNum));
            drawText(xRank, y + 7.0f * s, 1.00f * s, rkStr, e.col.x, e.col.y, e.col.z);

            if (e.badgeId > 0 && e.badgeId < BADGE_COUNT) {
                const Vec3& bc = BADGE_COLORS[e.badgeId];
                drawText(xBadge, y + 7.0f * s, 0.98f * s, BADGE_TAGS[e.badgeId], bc.x, bc.y, bc.z);
            } else {
                drawText(xBadge, y + 7.0f * s, 0.95f * s, "---", 0.42f, 0.46f, 0.54f);
            }

            std::string dispName = e.name.substr(0, 16) + (e.isLocal ? " *" : "");
            drawText(xName, y + 7.0f * s, 1.04f * s, dispName,
                     e.isLocal ? 1.0f : e.col.x, e.isLocal ? 1.0f : e.col.y, e.isLocal ? 0.92f : e.col.z);

            drawText(xLv, y + 7.0f * s, 0.98f * s, std::to_string(e.level), 1.0f, 0.88f, 0.34f);

            char scBuf[24];
            if (gs.battleMode == BattleMode::GunGame) {
                std::snprintf(scBuf, sizeof(scBuf), "%d/%d", std::min(e.gunTier + 1, WEAPON_COUNT), WEAPON_COUNT);
            } else {
                std::snprintf(scBuf, sizeof(scBuf), "%d", e.scoreVal);
            }
            drawText(xScore, y + 7.0f * s, 1.06f * s, scBuf, 1.0f, 0.98f, 0.90f);
            drawText(xDeaths, y + 7.0f * s, 1.00f * s, std::to_string(e.deaths), 0.84f, 0.86f, 0.92f);

            float kd = (e.deaths > 0) ? (static_cast<float>(e.frags) / static_cast<float>(e.deaths)) : static_cast<float>(e.frags);
            char kdBuf[16];
            std::snprintf(kdBuf, sizeof(kdBuf), "%.2f", kd);
            drawText(xKD, y + 7.0f * s, 0.98f * s, kdBuf, 0.42f, 0.94f, 1.0f);

            std::string pingStr = e.isBot ? "BOT" : (std::to_string(e.pingMs) + "ms");
            Vec3 pCol = e.isBot ? Vec3{0.58f, 0.64f, 0.74f}
                      : (e.pingMs < 60) ? Vec3{0.32f, 1.0f, 0.55f}
                      : (e.pingMs < 130) ? Vec3{1.0f, 0.84f, 0.22f}
                                         : Vec3{1.0f, 0.30f, 0.24f};
            drawText(xPing, y + 7.0f * s, 0.98f * s, pingStr, pCol.x, pCol.y, pCol.z);

            std::string stStr;
            Vec3 stCol{0.34f, 1.0f, 0.58f};
            if (e.isSpec) { stStr = "SPEC"; stCol = {0.60f, 0.85f, 1.0f}; }
            else if (gs.battleMode == BattleMode::LastManStanding && e.livesLeft <= 0) { stStr = "OUT"; stCol = {1.0f, 0.28f, 0.26f}; }
            else if (!e.alive) { stStr = "DEAD"; stCol = {1.0f, 0.48f, 0.24f}; }
            else { stStr = "ALIVE"; stCol = {0.34f, 1.0f, 0.58f}; }
            if (e.isBot && !e.isSpec) stStr += " [BOT]";
            drawTextRight(xStatus, y + 7.0f * s, 0.95f * s, stStr, stCol.x, stCol.y, stCol.z);
        };

        float curY = my + 64.0f * s;
        float maxY = my + modalH - 22.0f * s;

        if (teamMode) {
            std::vector<SbEntry> redTeam, blueTeam, specs;
            for (const auto& e : all) {
                if (e.isSpec) specs.push_back(e);
                else if (e.team == 2) blueTeam.push_back(e);
                else redTeam.push_back(e);
            }
            sortEntries(redTeam);
            sortEntries(blueTeam);

            // RED TEAM Section
            drawRect(mx + 12.0f * s, curY, modalW - 24.0f * s, 22.0f * s, 0.32f, 0.06f, 0.08f, 0.92f);
            char rHdr[64];
            std::snprintf(rHdr, sizeof(rHdr), "RED TEAM   //   SCORE: %d", gs.teamScore[0]);
            drawText(mx + 20.0f * s, curY + 5.0f * s, 1.15f * s, rHdr, 1.0f, 0.38f, 0.40f);
            curY += 24.0f * s;
            drawColumnHeader(curY);
            curY += 22.0f * s;
            for (size_t i = 0; i < redTeam.size() && curY + 24.0f * s <= maxY; ++i) {
                drawRow(redTeam[i], static_cast<int>(i + 1), curY);
                curY += 26.0f * s;
            }
            curY += 8.0f * s;

            // BLUE TEAM Section
            if (curY + 48.0f * s <= maxY) {
                drawRect(mx + 12.0f * s, curY, modalW - 24.0f * s, 22.0f * s, 0.05f, 0.14f, 0.32f, 0.92f);
                char bHdr[64];
                std::snprintf(bHdr, sizeof(bHdr), "BLUE TEAM   //   SCORE: %d", gs.teamScore[1]);
                drawText(mx + 20.0f * s, curY + 5.0f * s, 1.15f * s, bHdr, 0.32f, 0.80f, 1.0f);
                curY += 24.0f * s;
                drawColumnHeader(curY);
                curY += 22.0f * s;
                for (size_t i = 0; i < blueTeam.size() && curY + 24.0f * s <= maxY; ++i) {
                    drawRow(blueTeam[i], static_cast<int>(i + 1), curY);
                    curY += 26.0f * s;
                }
            }
            for (size_t i = 0; i < specs.size() && curY + 24.0f * s <= maxY; ++i) {
                drawRow(specs[i], 0, curY);
                curY += 26.0f * s;
            }
        } else {
            sortEntries(all);
            drawColumnHeader(curY);
            curY += 22.0f * s;
            for (size_t i = 0; i < all.size() && curY + 24.0f * s <= maxY; ++i) {
                drawRow(all[i], static_cast<int>(i + 1), curY);
                curY += 26.0f * s;
            }
        }

        drawTextCentered(cx, my + modalH - 16.0f * s, 0.90f * s,
                         "HOLD [TAB] TO VIEW LIVE SCOREBOARD   |   [F7] TOGGLE SPECTATOR", 0.62f, 0.78f, 0.90f);
    }

    // ------------------------------------------------------------------------
    // Floating Overhead Target Markers + CTF Carrier Badges + Taunt Speech Tags!
    // ------------------------------------------------------------------------

    void renderEnemyOverheadMarkers(const GameState& gs, const RenderSettings& settings,
                                    float wf, float hf, float s) {
        for (const auto& bot : gs.bots) {
            if (!bot.alive || bot.isSpectator) continue;

            float dist = length(bot.centerPos() - lastCamPos);
            bool los = hasLineOfSight(gs.map, lastCamPos, bot.centerPos());

            bool carryingFlag = isCtfMode(gs.battleMode) &&
                                (gs.flags[0].carrierId == bot.id || gs.flags[1].carrierId == bot.id);
            bool hasTaunt = (bot.tauntBubbleTimer > 0.0f && !bot.tauntText.empty());

            if (!carryingFlag && !los && dist > 24.0f) continue;

            Vec3 markerWorld = bot.pos + Vec3{0.0f, bot.isSliding ? 1.65f : 2.28f, 0.0f};
            Vec2 sp;
            float depth = 0.0f;
            if (!projectToScreen(markerWorld, lastWorldVP, wf, hf, sp, depth)) continue;

            float ms = s * clampf(1.12f - depth * 0.010f, 0.72f, 1.05f);
            float alpha = (los || carryingFlag) ? 0.96f : clampf(1.0f - dist / 26.0f, 0.35f, 0.68f);

            bool isAlly = !gs.player.isSpectator && !gs.areEnemies(gs.player, bot);
            Vec3 ac = (isTeamMode(gs.battleMode) && (bot.team == 1 || bot.team == 2))
                    ? teamColorFor(bot.team)
                    : (isAlly ? Vec3{0.25f, 1.0f, 0.72f}
                              : (bot.isRemoteHuman ? bot.custom.armorColor() : bot.accentColor));
            Vec3 labelCol = lerp(ac, {1.0f, 1.0f, 1.0f}, 0.28f);

            float topOfMarkerY = sp.y;

            if (settings.enemyHighVis || carryingFlag) {
                float chevW = 7.0f * ms;
                float chevH = 6.5f * ms;
                float tipY  = sp.y;
                drawLine(sp.x - chevW, tipY - chevH, sp.x, tipY, 3.6f * ms, 0.0f, 0.0f, 0.0f, alpha * 0.85f);
                drawLine(sp.x + chevW, tipY - chevH, sp.x, tipY, 3.6f * ms, 0.0f, 0.0f, 0.0f, alpha * 0.85f);
                drawLine(sp.x - chevW, tipY - chevH, sp.x, tipY, 2.2f * ms, ac.x, ac.y, ac.z, alpha);
                drawLine(sp.x + chevW, tipY - chevH, sp.x, tipY, 2.2f * ms, ac.x, ac.y, ac.z, alpha);

                float barW = 70.0f * ms;
                float hpH  = 6.0f * ms;
                float apH  = (bot.armor > 0) ? (3.2f * ms) : 0.0f;
                float shH  = (bot.shieldHP > 0) ? (3.2f * ms) : 0.0f;
                float totalBarH = hpH + (apH > 0.0f ? apH + 1.5f * ms : 0.0f) + (shH > 0.0f ? shH + 1.5f * ms : 0.0f);
                float bx = sp.x - barW * 0.5f;
                float by = tipY - chevH - totalBarH - 4.0f * ms;

                drawRect(bx - 2.0f * ms, by - 2.0f * ms, barW + 4.0f * ms, totalBarH + 4.0f * ms,
                         0.03f, 0.03f, 0.06f, alpha * 0.84f);
                drawRectOutline(bx - 2.0f * ms, by - 2.0f * ms, barW + 4.0f * ms, totalBarH + 4.0f * ms,
                                1.0f * ms, ac.x, ac.y, ac.z, alpha * 0.82f);

                float curY = by;
                if (shH > 0.0f) {
                    float shFrac = clampf(static_cast<float>(bot.shieldHP) / 40.0f, 0.0f, 1.0f);
                    drawRect(bx, curY, barW * shFrac, shH, 0.25f, 0.96f, 1.0f, alpha);
                    curY += shH + 1.5f * ms;
                }
                float hpFrac = clampf(static_cast<float>(bot.health) / 100.0f, 0.0f, 1.0f);
                Vec3 hpCol = (bot.health <= 30) ? Vec3{1.0f, 0.20f, 0.18f}
                           : (bot.health <= 60) ? Vec3{1.0f, 0.82f, 0.18f}
                           : (bot.health > 100) ? Vec3{0.25f, 1.0f, 0.85f}
                                                : Vec3{0.28f, 1.0f, 0.45f};
                drawRect(bx, curY, barW * hpFrac, hpH, hpCol.x, hpCol.y, hpCol.z, alpha);
                curY += hpH;

                if (apH > 0.0f) {
                    float apFrac = clampf(static_cast<float>(bot.armor) / 100.0f, 0.0f, 1.0f);
                    drawRect(bx, curY + 1.5f * ms, barW * apFrac, apH, 0.22f, 0.88f, 1.0f, alpha);
                }

                std::string bName = bot.name.empty() ? std::string("BOT") : bot.name;
                if (isAlly) bName = "[ALLY] " + bName;
                drawTextCentered(sp.x, by - 13.5f * ms, 1.15f * ms, bName,
                                 labelCol.x, labelCol.y, labelCol.z, alpha);
                topOfMarkerY = by - 18.0f * ms;

                if (carryingFlag) {
                    Vec3 flagCol = (gs.flags[0].carrierId == bot.id) ? Vec3{1.0f, 0.22f, 0.26f} : Vec3{0.20f, 0.72f, 1.0f};
                    float fw = 114.0f * ms;
                    float fh = 17.0f * ms;
                    float fy = topOfMarkerY - fh - 3.0f * ms;
                    drawRect(sp.x - fw * 0.5f, fy, fw, fh, flagCol.x * 0.24f, flagCol.y * 0.24f, flagCol.z * 0.24f, 0.92f);
                    drawRectOutline(sp.x - fw * 0.5f, fy, fw, fh, 1.5f * ms, flagCol.x, flagCol.y, flagCol.z, 1.0f);
                    drawTextCentered(sp.x, fy + 4.0f * ms, 1.02f * ms, "* FLAG CARRIER *", 1.0f, 0.96f, 0.42f, 1.0f);
                    topOfMarkerY = fy - 4.0f * ms;
                }
            }

            // Floating Taunt Speech Tag above fighter!
            if (hasTaunt && (los || dist < 26.0f)) {
                float ta = clampf(bot.tauntBubbleTimer * 1.8f, 0.0f, 1.0f);
                std::string quote = "\"" + bot.tauntText.substr(0, 34) + "\"";
                float tScale = 1.05f * ms;
                float bw = std::max(70.0f * ms, static_cast<float>(quote.size()) * 8.0f * tScale + 18.0f * ms);
                float bh = 22.0f * ms;
                float bx = sp.x - bw * 0.5f;
                float by = topOfMarkerY - bh - 6.0f * ms;

                drawRect(bx, by, bw, bh, 0.04f, 0.04f, 0.09f, ta * 0.90f);
                drawRectOutline(bx, by, bw, bh, 1.5f * ms, ac.x, ac.y, ac.z, ta * 0.95f);
                // Little speech stem pointing down toward fighter
                drawLine(sp.x - 4.0f * ms, by + bh, sp.x, by + bh + 6.0f * ms, 1.8f * ms, ac.x, ac.y, ac.z, ta * 0.92f);
                drawLine(sp.x + 4.0f * ms, by + bh, sp.x, by + bh + 6.0f * ms, 1.8f * ms, ac.x, ac.y, ac.z, ta * 0.92f);
                drawTextCentered(sp.x, by + (bh - 8.0f * tScale) * 0.5f, tScale, quote, 1.0f, 0.98f, 0.82f, ta);
            }
        }
    }

    // ------------------------------------------------------------------------
    // Satisfying Animated Kill Popup + Medal Banner (Below Crosshair!)
    // ------------------------------------------------------------------------

    void renderKillPopup(const GameState& gs, float cx, float cy, float s, float t) {
        const auto& kp = gs.killPopup;
        if (kp.timer <= 0.0f || gs.screen != GameScreen::Playing) return;

        float elapsed = std::max(0.0f, kp.maxTimer - kp.timer);
        // Punchy overshoot pop-in (0.0 -> 0.16s) + smooth fade-out over final 0.45s
        float popScale = 1.0f;
        if (elapsed < 0.10f) {
            float u = elapsed / 0.10f;
            popScale = 0.62f + 0.52f * u; // 0.62 -> 1.14
        } else if (elapsed < 0.20f) {
            float u = (elapsed - 0.10f) / 0.10f;
            popScale = 1.14f - 0.14f * u; // 1.14 -> 1.00
        }
        float alpha = clampf(kp.timer / 0.45f, 0.0f, 1.0f);
        float ps = s * popScale;

        const bool hasMedal = !kp.medalLabel.empty();
        Vec3 mc = kp.medalColor;
        float glowPulse = 0.80f + 0.20f * std::sin(t * 18.0f);

        std::string victim = kp.victimName.empty() ? "OPPONENT" : kp.victimName;
        std::string wep    = kp.weaponShort.empty() ? "GUN" : kp.weaponShort;
        std::string killLine = "ELIMINATED " + victim + " [" + wep + "]  +" + std::to_string(std::max(0, kp.xpBonus)) + " XP";

        float textW = static_cast<float>(killLine.size()) * 8.0f * (1.26f * ps);
        float medalW = hasMedal ? (static_cast<float>(kp.medalLabel.size() + 6) * 8.0f * (1.65f * ps)) : 0.0f;
        float cardW = std::max({310.0f * ps, textW + 34.0f * ps, medalW + 34.0f * ps});
        float cardH = hasMedal ? (68.0f * ps) : (42.0f * ps);
        float bx = cx - cardW * 0.5f;
        float by = cy + 68.0f * s - (1.0f - alpha) * 10.0f * s;

        // Glowing backdrop + bold medal accent frame
        drawRect(bx - 3.0f * ps, by - 3.0f * ps, cardW + 6.0f * ps, cardH + 6.0f * ps,
                 mc.x * 0.35f, mc.y * 0.35f, mc.z * 0.35f, alpha * 0.38f * glowPulse);
        drawRect(bx, by, cardW, cardH, 0.04f, 0.04f, 0.09f, alpha * 0.90f);
        drawRectOutline(bx, by, cardW, cardH, 2.2f * ps, mc.x, mc.y, mc.z, alpha * 0.96f);

        // Top glowing energy trim bar
        drawRect(bx + 2.0f * ps, by + 2.0f * ps, cardW - 4.0f * ps, 3.0f * ps,
                 mc.x, mc.y, mc.z, alpha * glowPulse);

        if (hasMedal) {
            std::string badge = "* " + kp.medalLabel + " *";
            drawTextCentered(cx, by + 12.0f * ps, 1.65f * ps, badge, mc.x, mc.y, mc.z, alpha);
            drawTextCentered(cx, by + 40.0f * ps, 1.24f * ps, killLine, 1.0f, 0.96f, 0.86f, alpha);
        } else {
            drawTextCentered(cx, by + 15.0f * ps, 1.28f * ps, killLine, 1.0f, 0.94f, 0.40f, alpha);
        }

        if (kp.killNumber > 0) {
            char fBuf[24];
            std::snprintf(fBuf, sizeof(fBuf), "#%d", kp.killNumber);
            drawTextRight(bx + cardW - 8.0f * ps, by + 7.0f * ps, 1.05f * ps, fBuf,
                          1.0f, 0.88f, 0.32f, alpha * 0.85f);
        }
    }

    // ------------------------------------------------------------------------
    // In-Game HUD (Kill Popup, 2-Slot Abilities, 10-Weapon Grid, Shield, Online)
    // ------------------------------------------------------------------------

    void renderInGameHUD(const GameState& gs, const RenderSettings& settings,
                         int W, int H, float fps, float t) {
        const float s = uiScale(W, H);
        const float wf = static_cast<float>(W);
        const float hf = static_cast<float>(H);
        const Fighter& pl = gs.player;

        // ---- 0. Subtle Corner Speed Lines When Power-Sliding (respects settings.motionLines!) ----
        if (settings.motionLines && !pl.isSpectator && pl.alive && pl.isSliding && gs.screen == GameScreen::Playing) {
            float cx = wf * 0.5f;
            float cy = hf * 0.5f;
            float diag = std::sqrt(cx * cx + cy * cy);
            for (int i = 0; i < 16; ++i) {
                float ang = (static_cast<float>(i) / 16.0f) * TWO_PI + 0.18f;
                float phase = std::fmod(t * 7.5f + static_cast<float>(i) * 0.37f, 1.0f);
                float r0 = diag * (0.64f + phase * 0.16f);
                float r1 = diag * (0.86f + phase * 0.18f);
                float a = (1.0f - phase) * 0.34f;
                drawLine(cx + std::cos(ang) * r0, cy + std::sin(ang) * r0,
                         cx + std::cos(ang) * r1, cy + std::sin(ang) * r1,
                         2.2f * s, 0.35f, 0.92f, 1.0f, a);
            }
        }

        // ---- 0B. Overhead Target Markers ----
        renderEnemyOverheadMarkers(gs, settings, wf, hf, s);

        // ---- 1. TOP CENTER: Scoreboard (CTF / 1v1 / FFA) + Mutator / Quad / Chrono Badges ----
        {
            const char* mapLabel = gs.map.name.empty() ? mapDisplayName(gs.map.id) : gs.map.name.c_str();
            float by = 10.0f * s;
            float curY = by;

            if (isCtfMode(gs.battleMode)) {
                float boxW = 540.0f * s;
                float boxH = 74.0f * s;
                float bx = (wf - boxW) * 0.5f;
                drawRect(bx, by, boxW, boxH, 0.04f, 0.04f, 0.09f, 0.86f);
                // Split Red / Blue top edge glow
                drawRect(bx, by, boxW * 0.5f, 3.0f * s, 1.0f, 0.22f, 0.26f, 0.95f);
                drawRect(bx + boxW * 0.5f, by, boxW * 0.5f, 3.0f * s, 0.20f, 0.68f, 1.0f, 0.95f);
                drawRectOutline(bx, by, boxW, boxH, 2.0f * s, 0.40f, 0.80f, 1.0f, 0.86f);

                // RED [x]  -  [y] BLUE
                char redScore[32], blueScore[32];
                std::snprintf(redScore, sizeof(redScore), "RED  [%d]", gs.teamScore[0]);
                std::snprintf(blueScore, sizeof(blueScore), "[%d]  BLUE", gs.teamScore[1]);
                drawTextRight(wf * 0.5f - 18.0f * s, by + 10.0f * s, 2.05f * s, redScore, 1.0f, 0.34f, 0.36f);
                drawTextCentered(wf * 0.5f, by + 11.0f * s, 1.90f * s, "-", 0.85f, 0.90f, 0.98f);
                drawText(wf * 0.5f + 18.0f * s, by + 10.0f * s, 2.05f * s, blueScore, 0.28f, 0.78f, 1.0f);

                const char* ctfTag = (gs.battleMode == BattleMode::InstagibCTF) ? "INSTAGIB CTF" : "CTF";
                char metaBuf[128];
                std::snprintf(metaBuf, sizeof(metaBuf), "[%s] FIRST TO %d CAPS  //  %s  //  %s",
                              ctfTag, gs.ctfCaptureLimit, hudClock(gs).c_str(), mapLabel);
                drawTextCentered(wf * 0.5f, by + 35.0f * s, 1.00f * s, metaBuf, 0.78f, 0.88f, 0.98f);

                // Flag Status Pills: RED FLAG: HOME/TAKEN/DROPPED  |  BLUE FLAG: HOME/TAKEN/DROPPED
                auto flagStatusStr = [](const FlagState& fl) -> const char* {
                    if (fl.carrierId >= 0) return "TAKEN!";
                    if (fl.atHome) return "HOME";
                    return "DROPPED";
                };
                auto flagStatusCol = [](const FlagState& fl, const Vec3& baseCol) -> Vec3 {
                    if (fl.carrierId >= 0) return {1.0f, 0.88f, 0.22f};
                    if (fl.atHome) return baseCol;
                    return {1.0f, 0.58f, 0.16f};
                };
                std::string rStat = std::string("RED FLAG: ") + flagStatusStr(gs.flags[0]);
                std::string bStat = std::string("BLUE FLAG: ") + flagStatusStr(gs.flags[1]);
                Vec3 rCol = flagStatusCol(gs.flags[0], {1.0f, 0.42f, 0.44f});
                Vec3 bCol = flagStatusCol(gs.flags[1], {0.36f, 0.82f, 1.0f});
                drawText(bx + 18.0f * s, by + 54.0f * s, 1.06f * s, rStat, rCol.x, rCol.y, rCol.z);
                drawTextRight(bx + boxW - 18.0f * s, by + 54.0f * s, 1.06f * s, bStat, bCol.x, bCol.y, bCol.z);

                curY = by + boxH + 7.0f * s;

                // Alert banner if local player is carrying enemy flag!
                if (!pl.isSpectator && pl.alive && (gs.flags[0].carrierId == pl.id || gs.flags[1].carrierId == pl.id)) {
                    float fPulse = 0.72f + 0.28f * std::sin(t * 14.0f);
                    float aw = 430.0f * s;
                    float ah = 24.0f * s;
                    drawRect((wf - aw) * 0.5f, curY, aw, ah, 0.28f, 0.20f, 0.03f, 0.90f);
                    drawRectOutline((wf - aw) * 0.5f, curY, aw, ah, 2.0f * s, 1.0f, 0.88f, 0.22f, fPulse);
                    drawTextCentered(wf * 0.5f, curY + 6.0f * s, 1.24f * s,
                                     "* YOU HAVE THE FLAG! RETURN TO YOUR BASE! *", 1.0f, 0.94f, 0.34f, 1.0f);
                    curY += ah + 5.0f * s;
                }
            } else if (gs.battleMode == BattleMode::TeamDeathmatch) {
                // TEAM DEATHMATCH: Bold RED [x] - [y] BLUE Scoreboard!
                float boxW = 500.0f * s;
                float boxH = 62.0f * s;
                float bx = (wf - boxW) * 0.5f;
                drawRect(bx, by, boxW, boxH, 0.04f, 0.04f, 0.09f, 0.86f);
                drawRect(bx, by, boxW * 0.5f, 3.0f * s, 1.0f, 0.22f, 0.26f, 0.95f);
                drawRect(bx + boxW * 0.5f, by, boxW * 0.5f, 3.0f * s, 0.20f, 0.68f, 1.0f, 0.95f);
                drawRectOutline(bx, by, boxW, boxH, 2.0f * s, 0.40f, 0.80f, 1.0f, 0.86f);

                char redScore[32], blueScore[32];
                std::snprintf(redScore, sizeof(redScore), "RED  [%d]", gs.teamScore[0]);
                std::snprintf(blueScore, sizeof(blueScore), "[%d]  BLUE", gs.teamScore[1]);
                drawTextRight(wf * 0.5f - 18.0f * s, by + 11.0f * s, 2.15f * s, redScore, 1.0f, 0.34f, 0.36f);
                drawTextCentered(wf * 0.5f, by + 12.0f * s, 1.95f * s, "-", 0.85f, 0.90f, 0.98f);
                drawText(wf * 0.5f + 18.0f * s, by + 11.0f * s, 2.15f * s, blueScore, 0.28f, 0.78f, 1.0f);

                char metaBuf[128];
                std::snprintf(metaBuf, sizeof(metaBuf), "TDM  //  FIRST TO %d  //  %s  //  %s",
                              gs.fragLimit, hudClock(gs).c_str(), mapLabel);
                drawTextCentered(wf * 0.5f, by + 40.0f * s, 1.04f * s, metaBuf, 0.78f, 0.88f, 0.98f);
                curY = by + boxH + 7.0f * s;
            } else if (gs.battleMode == BattleMode::GunGame) {
                // GUN GAME: Tier Progress Bar (1..12) + Current Weapon Tier!
                int tier = std::clamp(pl.gunGameTier, 0, WEAPON_COUNT - 1);
                WeaponType tierWep = GUN_GAME_ORDER[tier];
                const auto& tws = WEAPON_TABLE[static_cast<int>(tierWep)];
                float boxW = 540.0f * s;
                float boxH = 72.0f * s;
                float bx = (wf - boxW) * 0.5f;
                drawRect(bx, by, boxW, boxH, 0.04f, 0.04f, 0.09f, 0.86f);
                drawRectOutline(bx, by, boxW, boxH, 2.0f * s, tws.accentColor.x, tws.accentColor.y, tws.accentColor.z, 0.92f);

                char tierBuf[96];
                std::snprintf(tierBuf, sizeof(tierBuf), "GUN GAME TIER %d/%d: %s", tier + 1, WEAPON_COUNT, tws.name);
                drawTextCentered(wf * 0.5f, by + 9.0f * s, 1.48f * s, tierBuf,
                                 tws.accentColor.x, tws.accentColor.y, tws.accentColor.z);

                // 12-pip Gun Game progression strip
                float pipGap = 4.0f * s;
                float pipW = (boxW - 36.0f * s - pipGap * (WEAPON_COUNT - 1)) / static_cast<float>(WEAPON_COUNT);
                float pipY = by + 32.0f * s;
                for (int p = 0; p < WEAPON_COUNT; ++p) {
                    float px = bx + 18.0f * s + p * (pipW + pipGap);
                    const Vec3& wc = WEAPON_TABLE[static_cast<int>(GUN_GAME_ORDER[p])].accentColor;
                    bool done = (p < tier);
                    bool cur  = (p == tier);
                    drawRect(px, pipY, pipW, 11.0f * s,
                             done ? wc.x : (cur ? wc.x * 0.65f : 0.10f),
                             done ? wc.y : (cur ? wc.y * 0.65f : 0.12f),
                             done ? wc.z : (cur ? wc.z * 0.65f : 0.18f), done || cur ? 0.96f : 0.72f);
                    if (cur) drawRectOutline(px - 1.0f, pipY - 1.0f, pipW + 2.0f, 13.0f * s, 1.4f * s, 1.0f, 1.0f, 1.0f, 0.98f);
                }

                // Leader & Match Meta
                int bestTier = tier;
                std::string leader = localCallsign(gs);
                for (const auto& b : gs.bots) {
                    if (!b.isSpectator && b.gunGameTier > bestTier) { bestTier = b.gunGameTier; leader = b.name; }
                }
                char metaBuf[128];
                std::snprintf(metaBuf, sizeof(metaBuf), "LEADER: %s (T%d)  //  %s  //  %s",
                              leader.substr(0, 12).c_str(), bestTier + 1, hudClock(gs).c_str(), mapLabel);
                drawTextCentered(wf * 0.5f, by + 51.0f * s, 1.02f * s, metaBuf, 0.78f, 0.88f, 0.98f);
                curY = by + boxH + 7.0f * s;
            } else if (gs.battleMode == BattleMode::LastManStanding) {
                // LAST MAN STANDING: Lives Pips + Survivors Counter!
                int survivors = (!pl.isSpectator && pl.livesLeft > 0) ? 1 : 0;
                for (const auto& b : gs.bots) {
                    if (!b.isSpectator && b.livesLeft > 0) ++survivors;
                }
                float boxW = 480.0f * s;
                float boxH = 66.0f * s;
                float bx = (wf - boxW) * 0.5f;
                Vec3 lmsCol = (pl.livesLeft <= 0) ? Vec3{1.0f, 0.24f, 0.24f}
                            : (pl.livesLeft == 1) ? Vec3{1.0f, 0.68f, 0.18f}
                                                  : Vec3{0.32f, 1.0f, 0.62f};
                drawRect(bx, by, boxW, boxH, 0.04f, 0.04f, 0.09f, 0.86f);
                drawRectOutline(bx, by, boxW, boxH, 2.0f * s, lmsCol.x, lmsCol.y, lmsCol.z, 0.92f);

                char lmsTop[96];
                std::snprintf(lmsTop, sizeof(lmsTop), "LIVES: %d   //   SURVIVORS: %d", std::max(0, pl.livesLeft), survivors);
                drawTextCentered(wf * 0.5f, by + 10.0f * s, 1.72f * s, lmsTop, lmsCol.x, lmsCol.y, lmsCol.z);

                // Life pips centered under text
                float pipW = 28.0f * s, pipGap = 8.0f * s;
                float totalPipW = LMS_START_LIVES * pipW + (LMS_START_LIVES - 1) * pipGap;
                float px0 = wf * 0.5f - totalPipW * 0.5f;
                for (int lp = 0; lp < LMS_START_LIVES; ++lp) {
                    bool lit = (lp < pl.livesLeft);
                    drawRect(px0 + lp * (pipW + pipGap), by + 33.0f * s, pipW, 8.0f * s,
                             lit ? lmsCol.x : 0.16f, lit ? lmsCol.y : 0.16f, lit ? lmsCol.z : 0.22f, lit ? 0.98f : 0.65f);
                }

                char metaBuf[128];
                std::snprintf(metaBuf, sizeof(metaBuf), "LAST MAN STANDING  //  %s  //  %s",
                              hudClock(gs).c_str(), mapLabel);
                drawTextCentered(wf * 0.5f, by + 48.0f * s, 1.00f * s, metaBuf, 0.78f, 0.88f, 0.98f);
                curY = by + boxH + 7.0f * s;
            } else if (gs.bots.size() <= 1) {
                std::string pName = localCallsign(gs).substr(0, 10);
                const std::string oppName = gs.bots.empty() ? "SOLO" : gs.bots[0].name.substr(0, 10);
                int oppFrags = gs.bots.empty() ? 0 : gs.bots[0].frags;
                float boxW = 450.0f * s;
                float boxH = 60.0f * s;
                float bx = (wf - boxW) * 0.5f;
                drawRect(bx, by, boxW, boxH, 0.04f, 0.04f, 0.08f, 0.80f);
                drawRectOutline(bx, by, boxW, boxH, 2.0f * s, 0.25f, 0.80f, 1.0f, 0.88f);

                char scoreBuf[128];
                std::snprintf(scoreBuf, sizeof(scoreBuf), "%s %2d  -  %-2d %s",
                              pName.c_str(), pl.frags, oppFrags, oppName.c_str());
                drawTextCentered(wf * 0.5f, by + 10.0f * s, 1.85f * s, scoreBuf, 1.0f, 0.96f, 0.88f);

                char metaBuf[128];
                std::snprintf(metaBuf, sizeof(metaBuf), "%s  //  LIMIT: %d  //  %s",
                              hudClock(gs).c_str(), gs.fragLimit, mapLabel);
                drawTextCentered(wf * 0.5f, by + 37.0f * s, 1.08f * s, metaBuf, 0.65f, 0.84f, 0.96f);
                curY = by + boxH + 8.0f * s;
            } else {
                auto rows = buildSortedStandings(gs);
                int showN = std::min(4, static_cast<int>(rows.size()));
                float pillW = 148.0f * s;
                float gap = 6.0f * s;
                float boxW = std::max(460.0f * s, showN * pillW + (showN - 1) * gap + 20.0f * s);
                float boxH = 64.0f * s;
                float bx = (wf - boxW) * 0.5f;

                drawRect(bx, by, boxW, boxH, 0.04f, 0.04f, 0.08f, 0.82f);
                drawRectOutline(bx, by, boxW, boxH, 2.0f * s, 0.25f, 0.80f, 1.0f, 0.88f);

                float px = bx + 10.0f * s;
                float py = by + 7.0f * s;
                float ph = 30.0f * s;
                for (int i = 0; i < showN; ++i) {
                    const auto& r = rows[i];
                    float x = px + i * (pillW + gap);
                    drawRect(x, py, pillW, ph,
                             r.color.x * (r.isPlayer ? 0.24f : 0.16f),
                             r.color.y * (r.isPlayer ? 0.24f : 0.16f),
                             r.color.z * (r.isPlayer ? 0.24f : 0.16f),
                             0.92f);
                    drawRectOutline(x, py, pillW, ph, (r.isPlayer ? 2.0f : 1.2f) * s,
                                    r.color.x, r.color.y, r.color.z, r.isPlayer ? 1.0f : 0.78f);

                    std::string shortN = r.name.substr(0, 9);
                    char tag[32];
                    std::snprintf(tag, sizeof(tag), "#%d %s", i + 1, shortN.c_str());
                    drawText(x + 5.0f * s, py + 9.0f * s, 1.05f * s, tag,
                             r.isPlayer ? 1.0f : r.color.x,
                             r.isPlayer ? 1.0f : r.color.y,
                             r.isPlayer ? 1.0f : r.color.z);
                    drawTextRight(x + pillW - 5.0f * s, py + 8.0f * s, 1.30f * s,
                                  std::to_string(r.frags), 1.0f, 0.96f, 0.86f);
                }

                char tourBadge[32];
                std::snprintf(tourBadge, sizeof(tourBadge), "TOUR %d/%d", gs.tourRound + 1, TOUR_ROUNDS);
                const char* modeBadge = (gs.battleMode == BattleMode::ArenaTour) ? tourBadge
                                      : (gs.netRole != NetRole::Offline)
                                      ? ((gs.battleMode == BattleMode::FreeForAll) ? "ONLINE FFA" : "ONLINE CO-OP")
                                      : ((gs.battleMode == BattleMode::FreeForAll) ? "FFA" : "1vBOTS");
                char metaBuf[128];
                std::snprintf(metaBuf, sizeof(metaBuf), "[%s]  %s  //  LIMIT: %d  //  %s",
                              modeBadge, hudClock(gs).c_str(), gs.fragLimit, mapLabel);
                drawTextCentered(wf * 0.5f, by + 44.0f * s, 1.08f * s, metaBuf, 0.70f, 0.86f, 0.98f);
                curY = by + boxH + 8.0f * s;
            }

            // Active Mutator / Rift Surge Banner
            if (gs.activeMutator != MutatorType::None) {
                Vec3 mc = mutatorColor(gs.activeMutator);
                float pulse = 0.72f + 0.28f * std::sin(t * 9.0f);
                float sw = 460.0f * s;
                float sh = 26.0f * s;
                drawRect((wf - sw) * 0.5f, curY, sw, sh, mc.x * 0.18f, mc.y * 0.18f, mc.z * 0.18f, 0.86f);
                drawRectOutline((wf - sw) * 0.5f, curY, sw, sh, 2.0f * s, mc.x, mc.y, mc.z, pulse);
                char mBuf[96];
                std::snprintf(mBuf, sizeof(mBuf), "%s (%.0fs)", mutatorName(gs.activeMutator), std::max(0.0f, gs.mutatorTimer));
                drawTextCentered(wf * 0.5f, curY + 6.0f * s, 1.35f * s, mBuf, mc.x, mc.y, mc.z, 1.0f);
                curY += sh + 5.0f * s;
            } else if (gs.mutatorMode != MutatorMode::Off && gs.mutatorMode != MutatorMode::RiftSurge) {
                std::string mTag = std::string("MUTATOR // ") + mutatorModeName(gs.mutatorMode);
                drawTextCentered(wf * 0.5f, curY + 2.0f * s, 1.12f * s, mTag, 0.92f, 0.76f, 1.0f, 0.92f);
                curY += 18.0f * s;
            } else if (gs.mutatorMode == MutatorMode::RiftSurge && gs.surgeCooldown > 0.0f && gs.surgeCooldown < 12.0f) {
                char sBuf[64];
                std::snprintf(sBuf, sizeof(sBuf), "RIFT SURGE IN %.0fs", gs.surgeCooldown);
                drawTextCentered(wf * 0.5f, curY + 2.0f * s, 1.15f * s, sBuf, 0.82f, 0.72f, 0.98f, 0.85f);
                curY += 18.0f * s;
            }

            if (pl.quadTimer > 0.0f) {
                float pulse = 0.7f + 0.3f * std::sin(t * 11.0f);
                char qBuf[48];
                std::snprintf(qBuf, sizeof(qBuf), "QUAD DAMAGE  %.1fs", pl.quadTimer);
                drawTextCentered(wf * 0.5f, curY + 2.0f * s, 1.65f * s, qBuf, 1.0f, 0.86f, 0.18f, pulse);
                curY += 22.0f * s;
            }

            if (gs.playerInsideEnemyChrono && pl.alive) {
                float pulse = 0.72f + 0.28f * std::sin(t * 14.0f);
                drawTextCentered(wf * 0.5f, curY + 2.0f * s, 1.40f * s,
                                 "!! CHRONO DOME SLOWED !!", 0.78f, 0.38f, 1.0f, pulse);
            }
        }

        // ---- 2. CENTER: Crosshair + Hitmarker + Directional Damage + Kill Popup + Banner ----
        {
            float cx = wf * 0.5f;
            float cy = hf * 0.5f;
            const auto& ws = WEAPON_TABLE[std::clamp(static_cast<int>(pl.weapon), 0, static_cast<int>(WeaponType::COUNT) - 1)];
            Vec3 cc = ws.accentColor;

            if (!pl.isSpectator && pl.alive && gs.screen == GameScreen::Playing) {
                float zoomT = clampf(pl.zoomFactor, 0.0f, 1.0f);
                // Crisp PS2 Optical Zoom Bracket Reticle when RMB Zoom is engaged!
                if (zoomT > 0.25f) {
                    float za = clampf((zoomT - 0.25f) / 0.75f, 0.0f, 1.0f);
                    bool sniperGun = (pl.weapon == WeaponType::Railgun || pl.weapon == WeaponType::IonLance);
                    float bw = (sniperGun ? 155.0f : 120.0f) * s * (1.25f - 0.25f * za);
                    float bh = (sniperGun ? 105.0f : 82.0f) * s * (1.25f - 0.25f * za);
                    float corner = 20.0f * s;
                    float bth = 2.0f * s;
                    Vec3 zc = lerp(cc, {0.35f, 0.96f, 1.0f}, 0.45f);

                    // Top-Left corner bracket
                    drawRect(cx - bw, cy - bh, corner, bth, zc.x, zc.y, zc.z, za * 0.82f);
                    drawRect(cx - bw, cy - bh, bth, corner, zc.x, zc.y, zc.z, za * 0.82f);
                    // Top-Right corner bracket
                    drawRect(cx + bw - corner, cy - bh, corner, bth, zc.x, zc.y, zc.z, za * 0.82f);
                    drawRect(cx + bw - bth,    cy - bh, bth, corner, zc.x, zc.y, zc.z, za * 0.82f);
                    // Bottom-Left corner bracket
                    drawRect(cx - bw, cy + bh - bth,    corner, bth, zc.x, zc.y, zc.z, za * 0.82f);
                    drawRect(cx - bw, cy + bh - corner, bth, corner, zc.x, zc.y, zc.z, za * 0.82f);
                    // Bottom-Right corner bracket
                    drawRect(cx + bw - corner, cy + bh - bth,    corner, bth, zc.x, zc.y, zc.z, za * 0.82f);
                    drawRect(cx + bw - bth,    cy + bh - corner, bth, corner, zc.x, zc.y, zc.z, za * 0.82f);

                    // Fine optical rangefinder ticks
                    drawRect(cx - bw - 14.0f * s, cy - 1.0f * s, 26.0f * s, 2.0f * s, zc.x, zc.y, zc.z, za * 0.58f);
                    drawRect(cx + bw - 12.0f * s, cy - 1.0f * s, 26.0f * s, 2.0f * s, zc.x, zc.y, zc.z, za * 0.58f);
                    drawRect(cx - 1.0f * s, cy - bh - 12.0f * s, 2.0f * s, 22.0f * s, zc.x, zc.y, zc.z, za * 0.58f);
                    drawRect(cx - 1.0f * s, cy + bh - 10.0f * s, 2.0f * s, 22.0f * s, zc.x, zc.y, zc.z, za * 0.58f);

                    drawTextRight(cx + bw - 6.0f * s, cy + bh + 6.0f * s, 0.95f * s,
                                  sniperGun ? "OPTICS 2.5x" : "OPTICS 1.8x", zc.x, zc.y, zc.z, za * 0.85f);
                }

                // Custom Editable Crosshair (Options > Crosshair!)
                float spread = pl.weaponRecoil * 12.0f - zoomT * 1.6f;
                renderCustomCrosshair(settings.crosshair, cx, cy, s, spread);

                if (gs.hitmarkerTimer > 0.0f) {
                    float a = clampf(gs.hitmarkerTimer * 4.5f, 0.0f, 1.0f);
                    Vec3 hc = gs.hitmarkerKill ? Vec3{1.0f, 0.85f, 0.12f} : Vec3{1.0f, 0.22f, 0.18f};
                    float i0 = 6.0f * s, i1 = (gs.hitmarkerKill ? 18.0f : 14.0f) * s;
                    float hth = (gs.hitmarkerKill ? 3.2f : 2.4f) * s;
                    drawLine(cx - i1, cy - i1, cx - i0, cy - i0, hth, hc.x, hc.y, hc.z, a);
                    drawLine(cx + i0, cy - i0, cx + i1, cy - i1, hth, hc.x, hc.y, hc.z, a);
                    drawLine(cx - i1, cy + i1, cx - i0, cy + i0, hth, hc.x, hc.y, hc.z, a);
                    drawLine(cx + i0, cy + i0, cx + i1, cy + i1, hth, hc.x, hc.y, hc.z, a);
                }

                if (gs.headshotMarkerTimer > 0.0f) {
                    float a = clampf(gs.headshotMarkerTimer * 3.0f, 0.0f, 1.0f);
                    float r = 22.0f * s;
                    drawLine(cx - r, cy - r, cx + r, cy + r, 2.6f * s, 1.0f, 0.18f, 0.15f, a);
                    drawLine(cx + r, cy - r, cx - r, cy + r, 2.6f * s, 1.0f, 0.18f, 0.15f, a);
                    drawTextCentered(cx, cy + 30.0f * s, 1.35f * s, "HEADSHOT", 1.0f, 0.30f, 0.24f, a);
                }

                if (pl.alive && pl.health > 0 && pl.health <= 30) {
                    // Low health: a soft red pulse around the screen edges (stronger the lower you are)
                    float severity = 1.0f - static_cast<float>(pl.health) / 30.0f;
                    float beat = 0.5f + 0.5f * std::sin(t * (5.0f + 4.0f * severity));
                    float base = (0.10f + 0.16f * severity) * (0.65f + 0.35f * beat);
                    const float wfE = static_cast<float>(W), hfE = static_cast<float>(H);
                    for (int k = 0; k < 6; ++k) {
                        float th = (14.0f + 14.0f * k) * s;
                        float a = base * (1.0f - k / 6.0f) * 0.55f;
                        drawRect(0.0f, 0.0f, wfE, th, 0.85f, 0.04f, 0.04f, a);
                        drawRect(0.0f, hfE - th, wfE, th, 0.85f, 0.04f, 0.04f, a);
                        drawRect(0.0f, 0.0f, th, hfE, 0.85f, 0.04f, 0.04f, a);
                        drawRect(wfE - th, 0.0f, th, hfE, 0.85f, 0.04f, 0.04f, a);
                    }
                }

                if (pl.hurtFlashTimer > 0.0f) {
                    Vec3 fwd = forwardFlat(pl.yaw);
                    Vec3 rgt = rightDir(pl.yaw);
                    Vec3 dirXZ = normalize({pl.lastHurtDir.x, 0.0f, pl.lastHurtDir.z});
                    float fDot = dot(fwd, dirXZ);
                    float rDot = dot(rgt, dirXZ);
                    float ang = std::atan2(rDot, fDot);
                    float arcR = 54.0f * s;
                    float a = clampf(pl.hurtFlashTimer * 2.5f, 0.0f, 0.95f);
                    for (int k = -2; k < 2; ++k) {
                        float a0 = ang + k * 0.18f;
                        float a1 = ang + (k + 1) * 0.18f;
                        drawLine(cx + std::sin(a0) * arcR, cy - std::cos(a0) * arcR,
                                 cx + std::sin(a1) * arcR, cy - std::cos(a1) * arcR,
                                 5.0f * s, 1.0f, 0.12f, 0.12f, a);
                    }
                }
            }

            // Satisfying Animated Kill Popup Card!
            renderKillPopup(gs, cx, cy, s, t);

            if (gs.centerBannerTimer > 0.0f && !gs.centerBanner.empty()) {
                float a = clampf(gs.centerBannerTimer * 2.2f, 0.0f, 1.0f);
                drawTextCentered(cx, cy - 118.0f * s, 2.4f * s, gs.centerBanner,
                                 gs.centerBannerColor.x, gs.centerBannerColor.y, gs.centerBannerColor.z, a);
            }

            if (pl.tauntBubbleTimer > 0.0f && !pl.tauntText.empty() && pl.alive) {
                float ta = clampf(pl.tauntBubbleTimer * 1.8f, 0.0f, 1.0f);
                std::string tLine = localCallsign(gs) + ": \"" + pl.tauntText + "\"";
                float tw = std::max(180.0f * s, static_cast<float>(tLine.size()) * 8.0f * (1.10f * s) + 24.0f * s);
                float ty = hf - 112.0f * s;
                Vec3 pc = pl.custom.armorColor();
                drawRect(cx - tw * 0.5f, ty, tw, 24.0f * s, 0.04f, 0.04f, 0.09f, ta * 0.88f);
                drawRectOutline(cx - tw * 0.5f, ty, tw, 24.0f * s, 1.5f * s, pc.x, pc.y, pc.z, ta * 0.95f);
                drawTextCentered(cx, ty + 7.0f * s, 1.10f * s, tLine, 1.0f, 0.96f, 0.72f, ta);
            }

            if (!pl.isSpectator && !pl.alive) {
                char rBuf[64];
                if (gs.battleMode == BattleMode::LastManStanding && pl.livesLeft <= 0) {
                    std::snprintf(rBuf, sizeof(rBuf), "ELIMINATED! SPECTATING SURVIVORS");
                } else {
                    std::snprintf(rBuf, sizeof(rBuf), "FRAGGED! RESPAWN IN %.1fs", std::max(0.0f, pl.respawnTimer));
                }
                drawTextCentered(cx, cy + 45.0f * s, 2.1f * s, rBuf, 1.0f, 0.28f, 0.24f, 1.0f);
            }
        }

        // ---- 3-5. BOTTOM HUD: SPECTATOR BAR vs COMBAT PANELS ----
        if (pl.isSpectator) {
            const Fighter* target = (gs.spectateTargetId >= 0) ? gs.getFighterById(gs.spectateTargetId) : nullptr;
            if (target && target->isSpectator) target = nullptr;

            float barW = std::min(wf - 36.0f * s, 820.0f * s);
            float barH = target ? (74.0f * s) : (52.0f * s);
            float bx = (wf - barW) * 0.5f;
            float by = hf - barH - 18.0f * s;

            drawRect(bx, by, barW, barH, 0.03f, 0.05f, 0.10f, 0.90f);
            drawRect(bx, by, barW, 3.0f * s, 0.28f, 0.92f, 1.0f, 0.95f);
            drawRectOutline(bx, by, barW, barH, 2.0f * s, 0.28f, 0.92f, 1.0f, 0.90f);

            std::string specName = target ? (target->name.empty() ? "FIGHTER" : target->name) : "FREE-FLY CAMERA";
            char topLine[160];
            std::snprintf(topLine, sizeof(topLine), "SPECTATING: %s", specName.c_str());
            drawTextCentered(wf * 0.5f, by + 10.0f * s, 1.52f * s, topLine, 0.35f, 0.96f, 1.0f);

            if (target) {
                int tw = std::clamp(static_cast<int>(target->weapon), 0, WEAPON_COUNT - 1);
                char statLine[160];
                std::snprintf(statLine, sizeof(statLine), "HP: %d   |   AP: %d   |   WEAPON: %s   |   FRAGS: %d",
                              target->health, target->armor, WEAPON_TABLE[tw].name, target->frags);
                drawTextCentered(wf * 0.5f, by + 32.0f * s, 1.08f * s, statLine, 1.0f, 0.94f, 0.72f);
            }

            drawTextCentered(wf * 0.5f, by + barH - 19.0f * s, 1.00f * s,
                             "LMB: NEXT PLAYER   |   RMB: FREE-FLY / FOLLOW   |   WASD: FLY   |   F7: EXIT",
                             0.74f, 0.88f, 0.98f);
        } else {
        // ---- 3. BOTTOM LEFT: HEALTH, ARMOR, AEGIS SHIELD BAR, UPS & SLIDE ----
        {
            const bool hasShield = (pl.shieldHP > 0 || pl.shieldTimer > 0.0f);
            float bx = 18.0f * s;
            float bw = 258.0f * s;
            float bh = hasShield ? (138.0f * s) : (114.0f * s);
            float by = hf - bh - 16.0f * s;

            drawRect(bx, by, bw, bh, 0.04f, 0.04f, 0.08f, 0.84f);
            Vec3 borderCol = hasShield    ? Vec3{0.22f, 0.96f, 1.0f}
                           : pl.isSliding ? Vec3{0.25f, 0.96f, 1.0f}
                                          : Vec3{0.22f, 0.82f, 0.55f};
            drawRectOutline(bx, by, bw, bh, 2.0f * s, borderCol.x, borderCol.y, borderCol.z,
                            (hasShield || pl.isSliding) ? 0.96f : 0.78f);

            float yOff = by + 8.0f * s;

            // Aegis Overshield Bar (cyan glow when active!)
            if (hasShield) {
                float pulse = 0.80f + 0.20f * std::sin(t * 14.0f);
                drawText(bx + 12.0f * s, yOff + 1.0f * s, 1.15f * s, "AEGIS SHIELD", 0.35f, 0.96f, 1.0f, pulse);
                char shBuf[32];
                std::snprintf(shBuf, sizeof(shBuf), "+%d  %.1fs", pl.shieldHP, std::max(0.0f, pl.shieldTimer));
                drawTextRight(bx + bw - 12.0f * s, yOff + 1.0f * s, 1.15f * s, shBuf, 0.75f, 1.0f, 1.0f);
                float shFrac = clampf(static_cast<float>(pl.shieldHP) / 40.0f, 0.0f, 1.0f);
                drawRect(bx + 12.0f * s, yOff + 14.0f * s, bw - 24.0f * s, 7.0f * s, 0.06f, 0.16f, 0.22f, 0.95f);
                drawRect(bx + 12.0f * s, yOff + 14.0f * s, (bw - 24.0f * s) * shFrac, 7.0f * s,
                         0.20f, 0.94f, 1.0f, 0.96f * pulse);
                yOff += 25.0f * s;
            }

            // Health
            Vec3 hpCol = (pl.health <= 30) ? Vec3{1.0f, 0.22f, 0.20f}
                       : (pl.health > 100) ? Vec3{0.22f, 1.0f, 0.85f}
                                           : Vec3{0.32f, 1.0f, 0.45f};
            drawText(bx + 12.0f * s, yOff + 3.0f * s, 1.3f * s, "HP", 0.72f, 0.82f, 0.78f);
            drawText(bx + 46.0f * s, yOff - 1.0f * s, 2.55f * s, std::to_string(pl.health), hpCol.x, hpCol.y, hpCol.z);
            float hpFrac = clampf(static_cast<float>(pl.health) / 100.0f, 0.0f, 1.0f);
            drawRect(bx + 12.0f * s, yOff + 26.0f * s, bw - 24.0f * s, 8.0f * s, 0.12f, 0.14f, 0.16f, 0.9f);
            drawRect(bx + 12.0f * s, yOff + 26.0f * s, (bw - 24.0f * s) * hpFrac, 8.0f * s, hpCol.x, hpCol.y, hpCol.z, 0.95f);
            {
                // Regen indicator: works for joiners too, since it only watches the health number
                float hdt = clampf(t - hudLastClock, 0.0f, 0.1f);
                hudLastClock = t;
                int d = (hudLastHealth >= 0) ? pl.health - hudLastHealth : 0;
                if (pl.alive && d >= 1 && d <= 3 && pl.health <= REGEN_CAP) hudRegenGlow = 0.45f;
                hudRegenGlow = std::max(0.0f, hudRegenGlow - hdt);
                hudLastHealth = pl.alive ? pl.health : -1;
                if (hudRegenGlow > 0.0f) {
                    float pulse = 0.5f + 0.5f * std::sin(t * 9.0f);
                    float barW = (bw - 24.0f * s) * hpFrac;
                    float sweep = std::fmod(t * 1.6f, 1.0f) * barW;
                    drawRect(bx + 12.0f * s, yOff + 24.0f * s, barW, 12.0f * s, 0.45f, 1.0f, 0.60f, 0.22f + 0.18f * pulse);
                    drawRect(bx + 12.0f * s + std::max(0.0f, sweep - 14.0f * s), yOff + 26.0f * s,
                             std::min(14.0f * s, sweep), 8.0f * s, 0.9f, 1.0f, 0.9f, 0.55f);
                    drawTextRight(bx + bw - 12.0f * s, yOff + 4.0f * s, 1.1f * s, "+ REGEN", 0.55f, 1.0f, 0.65f, 0.65f + 0.35f * pulse);
                }
            }
            if (pl.health > 100) {
                float overF = clampf(static_cast<float>(pl.health - 100) / 100.0f, 0.0f, 1.0f);
                drawRect(bx + 12.0f * s, yOff + 26.0f * s, (bw - 24.0f * s) * overF, 8.0f * s, 0.85f, 1.0f, 0.95f, 0.95f);
            }
            yOff += 41.0f * s;

            // Armor
            Vec3 apCol = (pl.armor >= 100) ? Vec3{1.0f, 0.82f, 0.22f} : Vec3{0.20f, 0.85f, 1.0f};
            drawText(bx + 12.0f * s, yOff + 3.0f * s, 1.3f * s, "AP", 0.72f, 0.82f, 0.90f);
            drawText(bx + 46.0f * s, yOff - 1.0f * s, 2.35f * s, std::to_string(pl.armor), apCol.x, apCol.y, apCol.z);
            float apFrac = clampf(static_cast<float>(pl.armor) / 100.0f, 0.0f, 1.0f);
            drawRect(bx + 12.0f * s, yOff + 23.0f * s, bw - 24.0f * s, 7.0f * s, 0.12f, 0.14f, 0.16f, 0.9f);
            drawRect(bx + 12.0f * s, yOff + 23.0f * s, (bw - 24.0f * s) * apFrac, 7.0f * s, apCol.x, apCol.y, apCol.z, 0.95f);
            yOff += 38.0f * s;

            // UPS Speedometer + SLIDE badge
            int ups = static_cast<int>(lengthXZ(pl.vel) * 30.2f + 0.5f);
            Vec3 spCol = pl.isSliding ? Vec3{0.25f, 0.98f, 1.0f}
                       : (ups > 450)  ? Vec3{1.0f, 0.85f, 0.16f}
                       : (ups > 340)  ? Vec3{0.35f, 0.95f, 1.0f}
                                      : Vec3{0.78f, 0.82f, 0.88f};
            char upsBuf[32];
            std::snprintf(upsBuf, sizeof(upsBuf), "SPD:%4d UPS", ups);
            drawText(bx + 12.0f * s, yOff + 2.0f * s, 1.32f * s, upsBuf, spCol.x, spCol.y, spCol.z);

            if (pl.isSliding) {
                float pulse = 0.78f + 0.22f * std::sin(t * 20.0f);
                float sx = bx + bw - 74.0f * s;
                float sy = yOff - 3.0f * s;
                drawRect(sx, sy, 64.0f * s, 21.0f * s, 0.10f, 0.55f, 0.75f, 0.85f * pulse);
                drawRectOutline(sx, sy, 64.0f * s, 21.0f * s, 1.5f * s, 0.35f, 0.98f, 1.0f, 1.0f);
                drawTextCentered(sx + 32.0f * s, sy + 5.0f * s, 1.25f * s, "SLIDE", 0.95f, 1.0f, 1.0f);
            }
        }

        // ---- 4. BOTTOM CENTER: Rebalanced 2-Slot Ability Bar! ----
        // Slot 1: [SHIFT] PHASE DASH (permanent)
        // Slot 2: [E] <ACTIVE PICKUP> (limited-use pickup + charge pips!)
        {
            float slot1W = 152.0f * s;
            float slot2W = 192.0f * s;
            float slotH  = 64.0f * s;
            float gap    = 10.0f * s;
            float totalW = slot1W + slot2W + gap;
            float sx = (wf - totalW) * 0.5f - 28.0f * s;
            float sy = hf - slotH - 16.0f * s;

            // SLOT 1: Permanent [SHIFT] PHASE DASH
            {
                Vec3 col{0.18f, 0.92f, 1.0f};
                bool ready = (pl.blinkCooldown <= 0.01f);
                bool active = (pl.blinkActiveTimer > 0.01f);
                float fill = ready ? 1.0f : clampf(1.0f - pl.blinkCooldown / CD_DASH, 0.0f, 1.0f);

                drawRect(sx, sy, slot1W, slotH, 0.04f, 0.04f, 0.08f, 0.84f);
                drawRect(sx + 4.0f * s, sy + slotH - 10.0f * s, (slot1W - 8.0f * s) * fill, 6.0f * s,
                         col.x, col.y, col.z, ready ? 0.96f : 0.45f);
                drawRectOutline(sx, sy, slot1W, slotH, (active ? 3.0f : 2.0f) * s,
                                col.x, col.y, col.z, active ? 1.0f : (ready ? 0.92f : 0.34f));

                drawText(sx + 8.0f * s, sy + 7.0f * s, 1.08f * s, "[SHIFT]", 0.86f, 0.90f, 0.98f);
                drawText(sx + 8.0f * s, sy + 22.0f * s, 1.24f * s, "PHASE DASH", col.x, col.y, col.z);

                if (active) {
                    drawTextRight(sx + slot1W - 8.0f * s, sy + 39.0f * s, 1.12f * s, "ACTIVE", 1.0f, 0.98f, 0.65f);
                } else if (ready) {
                    drawTextRight(sx + slot1W - 8.0f * s, sy + 39.0f * s, 1.12f * s, "READY", 0.35f, 1.0f, 0.55f);
                } else {
                    char cdBuf[16];
                    std::snprintf(cdBuf, sizeof(cdBuf), "%.1fs", pl.blinkCooldown);
                    drawTextRight(sx + slot1W - 8.0f * s, sy + 39.0f * s, 1.12f * s, cdBuf, 0.68f, 0.72f, 0.80f);
                }
            }

            // SLOT 2: Limited-Use Pickable [E] ACTIVE PICKUP
            {
                float x2 = sx + slot1W + gap;
                bool hasPickup = (pl.heldActive != ActiveAbilityType::None && pl.activeCharges > 0);
                Vec3 col = hasPickup ? activeAbilityColor(pl.heldActive) : Vec3{0.44f, 0.48f, 0.56f};
                bool onCd = (pl.activeUseCooldown > 0.01f);
                float fill = !hasPickup ? 0.0f
                           : onCd ? clampf(1.0f - pl.activeUseCooldown / CD_ACTIVE_USE, 0.0f, 1.0f)
                                  : 1.0f;

                drawRect(x2, sy, slot2W, slotH, 0.04f, 0.04f, 0.08f, hasPickup ? 0.86f : 0.72f);
                if (hasPickup) {
                    drawRect(x2 + 4.0f * s, sy + slotH - 10.0f * s, (slot2W - 8.0f * s) * fill, 6.0f * s,
                             col.x, col.y, col.z, onCd ? 0.50f : 0.96f);
                }
                drawRectOutline(x2, sy, slot2W, slotH, 2.0f * s, col.x, col.y, col.z, hasPickup ? 0.95f : 0.36f);

                drawText(x2 + 8.0f * s, sy + 7.0f * s, 1.08f * s, "[E]", 0.86f, 0.90f, 0.98f);

                if (hasPickup) {
                    drawText(x2 + 8.0f * s, sy + 22.0f * s, 1.24f * s, activeAbilityName(pl.heldActive),
                             col.x, col.y, col.z);

                    // Visual Charge Pips (x2 / x1) in top-right!
                    int maxCh = std::max(1, activeMaxCharges(pl.heldActive));
                    float pipSz = 10.0f * s;
                    float pipGap = 4.0f * s;
                    float pipStartX = x2 + slot2W - 34.0f * s - static_cast<float>(maxCh) * (pipSz + pipGap);
                    for (int p = 0; p < maxCh; ++p) {
                        bool lit = (p < pl.activeCharges);
                        float px = pipStartX + p * (pipSz + pipGap);
                        drawRect(px, sy + 6.0f * s, pipSz, pipSz,
                                 lit ? col.x : 0.14f, lit ? col.y : 0.16f, lit ? col.z : 0.22f, lit ? 0.98f : 0.70f);
                        drawRectOutline(px, sy + 6.0f * s, pipSz, pipSz, 1.2f * s, col.x, col.y, col.z, 0.90f);
                    }
                    char chBuf[12];
                    std::snprintf(chBuf, sizeof(chBuf), "x%d", pl.activeCharges);
                    drawTextRight(x2 + slot2W - 8.0f * s, sy + 7.0f * s, 1.15f * s, chBuf, 1.0f, 0.96f, 0.65f);

                    if (onCd) {
                        char cdBuf[16];
                        std::snprintf(cdBuf, sizeof(cdBuf), "%.1fs", pl.activeUseCooldown);
                        drawTextRight(x2 + slot2W - 8.0f * s, sy + 39.0f * s, 1.12f * s, cdBuf, 0.72f, 0.75f, 0.82f);
                    } else {
                        drawTextRight(x2 + slot2W - 8.0f * s, sy + 39.0f * s, 1.12f * s, "READY", 0.35f, 1.0f, 0.55f);
                    }
                } else {
                    drawText(x2 + 8.0f * s, sy + 24.0f * s, 1.12f * s, "FIND ACTIVE PICKUP",
                             0.56f, 0.60f, 0.68f, 0.85f);
                    drawTextRight(x2 + slot2W - 8.0f * s, sy + 40.0f * s, 0.98f * s, "EMPTY",
                                  0.46f, 0.50f, 0.58f, 0.75f);
                }
            }
        }

        // ---- 5. BOTTOM RIGHT: Active Weapon + Ammo + Compact 2x5 (10-Weapon) Strip ----
        {
            float bw = 368.0f * s;
            float bh = 136.0f * s;
            float bx = wf - bw - 16.0f * s;
            float by = hf - bh - 16.0f * s;

            int wIdx = std::clamp(static_cast<int>(pl.weapon), 0, static_cast<int>(WeaponType::COUNT) - 1);
            const auto& ws = WEAPON_TABLE[wIdx];
            int curAmmo = pl.ammo[wIdx];

            drawRect(bx, by, bw, bh, 0.04f, 0.04f, 0.08f, 0.84f);
            drawRectOutline(bx, by, bw, bh, 2.0f * s, ws.accentColor.x, ws.accentColor.y, ws.accentColor.z, 0.90f);

            drawText(bx + 12.0f * s, by + 9.0f * s, 1.48f * s, ws.name,
                     ws.accentColor.x, ws.accentColor.y, ws.accentColor.z);
            drawText(bx + 12.0f * s, by + 33.0f * s, 1.12f * s, "AMMO", 0.68f, 0.72f, 0.80f);

            bool melee = isMeleeWeapon(static_cast<WeaponType>(wIdx));
            bool lowAmmo = !melee && (curAmmo <= 2);
            Vec3 amCol = lowAmmo ? Vec3{1.0f, 0.22f, 0.18f} : Vec3{1.0f, 0.98f, 0.92f};
            drawTextRight(bx + bw - 14.0f * s, by + 16.0f * s, melee ? 2.0f * s : 3.0f * s,
                          melee ? std::string("MELEE") : std::to_string(curAmmo), amCol.x, amCol.y, amCol.z);

            // Compact 2-Row x 6-Column Grid for ALL 12 Weapons (1..9, 0, Desert Eagle, Katana)
            constexpr int COLS = 6;
            constexpr int ROWS = 2;
            float gridX = bx + 8.0f * s;
            float gridY = by + 58.0f * s;
            float cellW = (bw - 16.0f * s) / static_cast<float>(COLS);
            float cellH = 34.0f * s;

            for (int r = 0; r < ROWS; ++r) {
                for (int c = 0; c < COLS; ++c) {
                    int i = r * COLS + c;
                    if (i >= static_cast<int>(WeaponType::COUNT)) break;
                    float cx = gridX + c * cellW;
                    float cy = gridY + r * (cellH + 3.0f * s);
                    bool owned = pl.hasWeapon[i];
                    bool sel = (i == wIdx);
                    const auto& w = WEAPON_TABLE[i];

                    if (sel) {
                        drawRect(cx + 1.5f * s, cy, cellW - 3.0f * s, cellH,
                                 w.accentColor.x * 0.30f, w.accentColor.y * 0.30f, w.accentColor.z * 0.30f, 0.95f);
                        drawRectOutline(cx + 1.5f * s, cy, cellW - 3.0f * s, cellH, 1.8f * s,
                                        w.accentColor.x, w.accentColor.y, w.accentColor.z, 1.0f);
                    } else if (owned) {
                        drawRect(cx + 1.5f * s, cy, cellW - 3.0f * s, cellH, 0.08f, 0.09f, 0.14f, 0.90f);
                        drawRectOutline(cx + 1.5f * s, cy, cellW - 3.0f * s, cellH, 1.0f * s,
                                        w.accentColor.x * 0.55f, w.accentColor.y * 0.55f, w.accentColor.z * 0.55f, 0.65f);
                    } else {
                        drawRect(cx + 1.5f * s, cy, cellW - 3.0f * s, cellH, 0.04f, 0.04f, 0.06f, 0.72f);
                    }

                    std::string keyLbl;
                    if (i < 10) keyLbl = std::to_string((i == 9) ? 0 : (i + 1));
                    else {
                        const std::string& bn = gs.bindNames[i == static_cast<int>(WeaponType::DesertEagle) ? BIND_DEAGLE : BIND_SWORD];
                        keyLbl = bn.empty() ? (i == 10 ? "Z" : "X") : bn.substr(0, 1);
                    }
                    char wBuf[24];
                    std::snprintf(wBuf, sizeof(wBuf), "%s:%s", keyLbl.c_str(), w.shortName);
                    float labelA = sel ? 1.0f : (owned ? 0.92f : 0.36f);
                    drawText(cx + 5.0f * s, cy + 4.5f * s, 0.95f * s, wBuf,
                             sel ? 1.0f : (owned ? 0.86f : 0.52f),
                             sel ? 1.0f : (owned ? 0.90f : 0.55f),
                             sel ? 1.0f : (owned ? 0.96f : 0.62f), labelA);

                    if (owned && isMeleeWeapon(static_cast<WeaponType>(i))) {
                        drawText(cx + 5.0f * s, cy + 18.0f * s, 0.95f * s, "BLADE",
                                 w.accentColor.x, w.accentColor.y, w.accentColor.z, sel ? 1.0f : 0.85f);
                    } else if (owned) {
                        drawText(cx + 5.0f * s, cy + 18.0f * s, 1.02f * s, std::to_string(pl.ammo[i]),
                                 w.accentColor.x, w.accentColor.y, w.accentColor.z, sel ? 1.0f : 0.85f);
                    } else {
                        drawText(cx + 5.0f * s, cy + 18.0f * s, 0.95f * s, "---",
                                 0.42f, 0.44f, 0.50f, 0.48f);
                    }
                }
            }
        }
        } // end non-spectator bottom HUD

        // ---- 6. TOP RIGHT: 2D Arena Radar Minimap (Bots, Weapons & Active Pickups!) ----
        if (settings.showMinimap) {
            float mapSz = 152.0f * s;
            float mx = wf - mapSz - 16.0f * s;
            float my = 12.0f * s;

            drawRect(mx, my, mapSz, mapSz, 0.03f, 0.04f, 0.07f, 0.82f);
            drawRectOutline(mx, my, mapSz, mapSz, 2.0f * s, 0.22f, 0.82f, 0.95f, 0.78f);

            float spanX = std::max(1.0f, gs.map.mapMax.x - gs.map.mapMin.x);
            float spanZ = std::max(1.0f, gs.map.mapMax.z - gs.map.mapMin.z);
            float pad = 8.0f * s;
            float inner = mapSz - 2.0f * pad;

            auto toMap = [&](const Vec3& p) -> Vec2 {
                float u = clampf((p.x - gs.map.mapMin.x) / spanX, 0.0f, 1.0f);
                float v = clampf((p.z - gs.map.mapMin.z) / spanZ, 0.0f, 1.0f);
                return {mx + pad + u * inner, my + pad + v * inner};
            };

            for (const auto& b : gs.map.brushes) {
                if ((b.max.x - b.min.x) > spanX * 0.85f && (b.max.z - b.min.z) > spanZ * 0.85f) continue;
                Vec2 p0 = toMap(b.min);
                Vec2 p1 = toMap(b.max);
                float rw = std::max(2.0f, p1.x - p0.x);
                float rh = std::max(2.0f, p1.y - p0.y);
                if (b.isHazardLava) {
                    drawRect(p0.x, p0.y, rw, rh, 0.95f, 0.30f, 0.08f, 0.58f);
                } else if (b.max.y > 4.5f) {
                    drawRect(p0.x, p0.y, rw, rh, 0.34f, 0.38f, 0.48f, 0.44f);
                } else {
                    drawRect(p0.x, p0.y, rw, rh, 0.22f, 0.26f, 0.34f, 0.36f);
                }
            }

            // Chrono Domes on Radar
            for (const auto& cd : gs.chronoDomes) {
                Vec2 cp = toMap(cd.pos);
                float rPx = (cd.radius / spanX) * inner;
                drawRect(cp.x - rPx, cp.y - rPx, rPx * 2.0f, rPx * 2.0f, 0.65f, 0.25f, 1.0f, 0.22f);
                drawRectOutline(cp.x - rPx, cp.y - rPx, rPx * 2.0f, rPx * 2.0f, 1.2f * s, 0.72f, 0.35f, 1.0f, 0.78f);
            }

            // Key Pickups (Mega, Quad, Weapons, AND Active Pickups!)
            for (const auto& pk : gs.map.pickups) {
                if (pickupHidden[static_cast<int>(pk.type)]) continue;
                if (!pk.active) continue;
                Vec2 mp = toMap(pk.pos);
                if (pk.type == PickupType::MegaHealth) {
                    drawRect(mp.x - 3.0f * s, mp.y - 3.0f * s, 6.0f * s, 6.0f * s, 0.18f, 1.0f, 0.58f, 0.95f);
                } else if (pk.type == PickupType::MegaArmor) {
                    drawRect(mp.x - 3.0f * s, mp.y - 3.0f * s, 6.0f * s, 6.0f * s, 0.25f, 0.85f, 1.0f, 0.95f);
                } else if (pk.type == PickupType::QuadDamage) {
                    float ps = (3.6f + 1.0f * std::sin(t * 8.0f)) * s;
                    drawRect(mp.x - ps, mp.y - ps, ps * 2.0f, ps * 2.0f, 1.0f, 0.85f, 0.12f, 1.0f);
                } else if (isActivePickup(pk.type)) {
                    Vec3 ac = activeAbilityColor(activeFromPickup(pk.type));
                    drawRect(mp.x - 2.8f * s, mp.y - 2.8f * s, 5.6f * s, 5.6f * s, ac.x, ac.y, ac.z, 0.98f);
                    drawRectOutline(mp.x - 3.4f * s, mp.y - 3.4f * s, 6.8f * s, 6.8f * s, 1.0f * s, 1.0f, 1.0f, 1.0f, 0.75f);
                } else if (isWeaponPickup(pk.type) && !hideWeaponPickups) {
                    Vec3 wc = WEAPON_TABLE[static_cast<int>(weaponFromPickup(pk.type))].accentColor;
                    drawRect(mp.x - 2.2f * s, mp.y - 2.2f * s, 4.4f * s, 4.4f * s, wc.x, wc.y, wc.z, 0.90f);
                }
            }

            // CTF Flags & Base Pedestals on Radar!
            if (isCtfMode(gs.battleMode)) {
                for (int fi = 0; fi < 2; ++fi) {
                    const auto& fl = gs.flags[fi];
                    Vec3 fc = (fi == 0) ? Vec3{1.0f, 0.20f, 0.24f} : Vec3{0.20f, 0.70f, 1.0f};
                    // Home base marker ring
                    Vec2 hp = toMap(fl.homePos);
                    drawRectOutline(hp.x - 5.5f * s, hp.y - 5.5f * s, 11.0f * s, 11.0f * s, 1.5f * s, fc.x, fc.y, fc.z, 0.85f);
                    // Live flag location (carrier or pos)
                    Vec3 livePos = fl.pos;
                    if (fl.carrierId >= 0) {
                        if (const Fighter* c = gs.getFighterById(fl.carrierId)) livePos = c->pos;
                    }
                    Vec2 fp = toMap(livePos);
                    float fSz = (4.2f + 1.2f * std::sin(t * 10.0f + fi * 2.0f)) * s;
                    drawRect(fp.x - fSz, fp.y - fSz, fSz * 2.0f, fSz * 2.0f, fc.x, fc.y, fc.z, 1.0f);
                    drawRectOutline(fp.x - fSz, fp.y - fSz, fSz * 2.0f, fSz * 2.0f, 1.2f * s, 1.0f, 0.96f, 0.45f, 0.98f);
                }
            }

            // All Living Bots & Remote Humans
            for (const auto& bt : gs.bots) {
                if (!bt.alive || bt.isSpectator) continue;
                Vec2 bp = toMap(bt.pos);
                Vec3 bc = (isTeamMode(gs.battleMode) && (bt.team == 1 || bt.team == 2))
                        ? teamColorFor(bt.team)
                        : (bt.isRemoteHuman ? bt.custom.armorColor() : bt.accentColor);
                drawRect(bp.x - 4.0f * s, bp.y - 4.0f * s, 8.0f * s, 8.0f * s, bc.x, bc.y, bc.z, 1.0f);
                drawRectOutline(bp.x - 4.5f * s, bp.y - 4.5f * s, 9.0f * s, 9.0f * s, 1.0f * s, 0.0f, 0.0f, 0.0f, 0.85f);
                if (bt.pos.y > pl.pos.y + 1.5f) {
                    drawText(bp.x + 5.0f * s, bp.y - 6.0f * s, 1.05f * s, "^", bc.x, bc.y, bc.z);
                } else if (bt.pos.y < pl.pos.y - 1.5f) {
                    drawText(bp.x + 5.0f * s, bp.y - 4.0f * s, 1.05f * s, "v", bc.x, bc.y, bc.z);
                }
            }

            // Player Arrow
            if (!pl.isSpectator && pl.alive) {
                Vec2 pp = toMap(pl.pos);
                float fx = std::sin(pl.yaw);
                float fy = -std::cos(pl.yaw);
                drawLine(pp.x, pp.y, pp.x + fx * 10.5f * s, pp.y + fy * 10.5f * s, 2.5f * s, 0.25f, 1.0f, 0.85f, 1.0f);
                drawRect(pp.x - 3.5f * s, pp.y - 3.5f * s, 7.0f * s, 7.0f * s, 0.20f, 1.0f, 0.55f, 1.0f);
            }

            drawText(mx + 6.0f * s, my + mapSz - 13.0f * s, 0.92f * s, "RADAR", 0.55f, 0.80f, 0.92f, 0.88f);
        }

        // ---- 7. TOP LEFT: Perf HUD (FPS/PING) + Net Graph Telemetry + Online + Feed ----
        {
            float lx = 16.0f * s;
            float curY = 12.0f * s;
            int pingMs = std::max(0, gs.currentPingMs);

            if (settings.showPerfHud) {
                float safeFps = std::max(fps, 1.0f);
                float frameMs = 1000.0f / safeFps;

                Vec3 fpsCol = (fps >= 90.0f) ? Vec3{0.35f, 1.0f, 0.62f}
                            : (fps >= 55.0f) ? Vec3{0.75f, 0.94f, 1.0f}
                                             : Vec3{1.0f, 0.45f, 0.24f};
                Vec3 pingCol = (pingMs < 60)  ? Vec3{0.32f, 1.0f, 0.55f}
                             : (pingMs < 130) ? Vec3{1.0f, 0.84f, 0.22f}
                                              : Vec3{1.0f, 0.28f, 0.24f};
                int barsLit = (pingMs < 40) ? 4 : (pingMs < 80) ? 3 : (pingMs < 140) ? 2 : 1;

                float hudBoxW = 286.0f * s;
                float hudBoxH = 40.0f * s;
                drawRect(lx, curY, hudBoxW, hudBoxH, 0.04f, 0.04f, 0.08f, 0.80f);
                drawRectOutline(lx, curY, hudBoxW, hudBoxH, 1.4f * s, 0.24f, 0.78f, 0.96f, 0.72f);

                char fpsBuf[64];
                std::snprintf(fpsBuf, sizeof(fpsBuf), "FPS:%3d (%.1fms)  %dx%d",
                              static_cast<int>(fps + 0.5f), frameMs, fboW, fboH);
                drawText(lx + 7.0f * s, curY + 5.0f * s, 1.06f * s, fpsBuf, fpsCol.x, fpsCol.y, fpsCol.z);

                char pingBuf[48];
                std::snprintf(pingBuf, sizeof(pingBuf), "PING: %dms%s",
                              pingMs, (gs.netRole == NetRole::Offline ? " [LOCAL]" : ""));
                drawText(lx + 7.0f * s, curY + 22.0f * s, 1.04f * s, pingBuf, pingCol.x, pingCol.y, pingCol.z);

                // 4 Color-Coded Signal Bars on right side of telemetry box!
                float barBaseX = lx + hudBoxW - 34.0f * s;
                float barBaseY = curY + 34.0f * s;
                for (int b = 0; b < 4; ++b) {
                    float bh = (4.5f + b * 3.0f) * s;
                    bool lit = (b < barsLit);
                    drawRect(barBaseX + b * 6.5f * s, barBaseY - bh, 4.5f * s, bh,
                             lit ? pingCol.x : 0.22f, lit ? pingCol.y : 0.24f, lit ? pingCol.z : 0.30f, lit ? 0.98f : 0.55f);
                }
                curY += hudBoxH + 5.0f * s;
            }

            // Sleek Corner Net Graph Telemetry Strip when settings.showNetGraph is ON!
            if (settings.showNetGraph) {
                char ngBuf[96];
                std::snprintf(ngBuf, sizeof(ngBuf), "TICK: 120Hz | PING: %dms | PRED ERR: %.2fm",
                              pingMs, gs.clientPredErr);
                float ngW = std::max(286.0f * s, static_cast<float>(std::strlen(ngBuf)) * 7.8f * s + 16.0f * s);
                Vec3 ngCol = (gs.clientPredErr < 0.15f && pingMs < 80) ? Vec3{0.32f, 1.0f, 0.72f}
                           : (gs.clientPredErr < 0.45f)                ? Vec3{1.0f, 0.86f, 0.25f}
                                                                       : Vec3{1.0f, 0.32f, 0.28f};
                drawRect(lx, curY, ngW, 20.0f * s, 0.03f, 0.05f, 0.09f, 0.84f);
                drawRectOutline(lx, curY, ngW, 20.0f * s, 1.2f * s, ngCol.x, ngCol.y, ngCol.z, 0.80f);
                drawText(lx + 6.0f * s, curY + 5.5f * s, 0.96f * s, ngBuf, ngCol.x, ngCol.y, ngCol.z);
                curY += 24.0f * s;
            }

            // Online Host / Client Badge when connected!
            if (gs.netRole != NetRole::Offline) {
                int humans = 1;
                for (const auto& b : gs.bots) if (b.isRemoteHuman) ++humans;
                char netBuf[96];
                Vec3 nCol;
                if (gs.netRole == NetRole::Host) {
                    std::snprintf(netBuf, sizeof(netBuf), "HOST UDP:%u  |  %d HUMAN%s",
                                  static_cast<unsigned>(gs.netPort), humans, (humans == 1 ? "" : "S"));
                    nCol = {1.0f, 0.84f, 0.22f};
                } else {
                    std::snprintf(netBuf, sizeof(netBuf), "ONLINE CLIENT  |  %d PLAYERS",
                                  1 + static_cast<int>(gs.bots.size()));
                    nCol = {0.28f, 1.0f, 0.72f};
                }
                float nw = std::max(224.0f * s, static_cast<float>(std::strlen(netBuf)) * 8.6f * s + 16.0f * s);
                drawRect(lx, curY, nw, 20.0f * s, nCol.x * 0.14f, nCol.y * 0.14f, nCol.z * 0.14f, 0.86f);
                drawRectOutline(lx, curY, nw, 20.0f * s, 1.5f * s, nCol.x, nCol.y, nCol.z, 0.92f);
                drawText(lx + 6.0f * s, curY + 5.0f * s, 1.05f * s, netBuf, nCol.x, nCol.y, nCol.z);
                curY += 24.0f * s;
            }

            // Fighter / Bot Status Badge
            std::string botTag;
            Vec3 tagCol = {1.0f, 0.42f, 0.40f};
            if (gs.bots.empty()) {
                botTag = "SOLO WARMUP  //  0 OPPONENTS";
                tagCol = {0.42f, 0.92f, 1.0f};
            } else if (gs.bots.size() == 1 && !gs.botBrains.empty() && gs.bots[0].isBot) {
                botTag = gs.bots[0].name + ": " + gs.botBrains[0].currentStateLabel;
                tagCol = gs.bots[0].accentColor;
            } else {
                int aliveFoes = 0;
                for (const auto& b : gs.bots) if (b.alive) ++aliveFoes;
                char bBuf[64];
                const char* mTag = (gs.battleMode == BattleMode::CaptureTheFlag)  ? "CTF"
                                 : (gs.battleMode == BattleMode::InstagibCTF)     ? "INSTA-CTF"
                                 : (gs.battleMode == BattleMode::TeamDeathmatch)  ? "TDM"
                                 : (gs.battleMode == BattleMode::GunGame)         ? "GUN GAME"
                                 : (gs.battleMode == BattleMode::LastManStanding) ? "LMS"
                                 : (gs.battleMode == BattleMode::HeadshotsOnly)   ? "HEADSHOTS"
                                 : (gs.battleMode == BattleMode::FreeForAll)      ? "FFA"
                                 : (gs.battleMode == BattleMode::ArenaTour)       ? "TOUR"
                                                                                  : "1vBOTS";
                std::snprintf(bBuf, sizeof(bBuf), "%s  //  %d/%zu FOES ACTIVE",
                              mTag, aliveFoes, gs.bots.size());
                botTag = bBuf;
                tagCol = {0.95f, 0.65f, 0.25f};
            }
            float tagW = std::max(185.0f * s, static_cast<float>(botTag.size()) * 8.8f * s + 14.0f * s);
            drawRect(lx, curY, tagW, 20.0f * s, 0.10f, 0.04f, 0.07f, 0.78f);
            drawRectOutline(lx, curY, tagW, 20.0f * s, 1.5f * s, tagCol.x, tagCol.y, tagCol.z, 0.78f);
            drawText(lx + 6.0f * s, curY + 5.0f * s, 1.05f * s, botTag, tagCol.x, tagCol.y, tagCol.z);

            // Kill / Event Feed
            float fy = curY + 28.0f * s;
            for (const auto& ev : gs.feed) {
                float a = clampf(ev.timer, 0.0f, 1.0f);
                drawText(lx + 2.0f * s, fy, 1.12f * s, ev.text, ev.color.x, ev.color.y, ev.color.z, a);
                fy += 16.0f * s;
            }
        }

        // ---- 8. CHAT (left, above the health panel) ----
        renderChatBox(gs, 18.0f * s, hf - 170.0f * s, std::min(560.0f * s, wf * 0.46f), s, t);

        // ---- 9. TAB LIVE SCOREBOARD MODAL ----
        if (gs.scoreboardOpen && gs.screen == GameScreen::Playing) {
            renderScoreboardOverlay(gs, W, H);
        }
    }

    void renderChatBox(const GameState& gs, float x, float bottomY, float w, float s, float t) {
        float lineH = 16.0f * s;
        float y = bottomY;
        if (gs.chatOpen) {
            float boxH = 22.0f * s;
            y -= boxH;
            drawRect(x, y, w, boxH, 0.03f, 0.04f, 0.08f, 0.92f);
            drawRectOutline(x, y, w, boxH, 1.6f * s, 0.35f, 0.95f, 1.0f, 0.95f);
            std::string line = "SAY: " + gs.chatInput;
            if (std::fmod(t * 2.2f, 1.0f) < 0.55f) line += "_";
            drawText(x + 6.0f * s, y + 6.0f * s, 1.05f * s, line, 0.95f, 1.0f, 1.0f);
            drawTextRight(x + w - 6.0f * s, y + 6.0f * s, 0.85f * s, "ENTER SEND  ESC CANCEL", 0.55f, 0.65f, 0.75f);
            y -= 4.0f * s;
        }
        for (int i = static_cast<int>(gs.chat.size()) - 1; i >= 0; --i) {
            const ChatLine& cl = gs.chat[i];
            float a = gs.chatOpen ? 1.0f : clampf(cl.timer, 0.0f, 1.0f);
            if (a <= 0.01f) continue;
            y -= lineH;
            std::string text = cl.name + ": " + cl.text;
            size_t maxChars = static_cast<size_t>(std::max(20.0f, w / (8.0f * s)));
            if (text.size() > maxChars) text = text.substr(0, maxChars - 2) + "..";
            drawRect(x, y - 1.0f * s, w, lineH, 0.02f, 0.02f, 0.05f, 0.55f * a);
            drawText(x + 4.0f * s, y + 2.0f * s, 1.0f * s, cl.name + ":", cl.color.x, cl.color.y, cl.color.z, a);
            float nameW = static_cast<float>(cl.name.size() + 2) * 8.0f * s;
            std::string body = text.size() > cl.name.size() + 2 ? text.substr(cl.name.size() + 2) : "";
            drawText(x + 4.0f * s + nameW, y + 2.0f * s, 1.0f * s, body, 0.95f, 0.96f, 0.98f, a);
        }
    }

    // ------------------------------------------------------------------------
    // Pre-Match Intro Cinematic Overlay (11% Widescreen Bars + Stylized VS!)
    // ------------------------------------------------------------------------

    void renderIntroCinematicOverlay(const GameState& gs, int W, int H, float t) {
        const float s = uiScale(W, H);
        const float wf = static_cast<float>(W);
        const float hf = static_cast<float>(H);
        const float cx = wf * 0.5f;

        const float barH = hf * 0.11f;
        const float dur = std::max(gs.introDuration, 0.1f);
        const float progress = clampf(1.0f - gs.introTimer / dur, 0.0f, 1.0f);
        const float slideIn = clampf(progress * 4.2f, 0.0f, 1.0f);
        const float ease = 1.0f - (1.0f - slideIn) * (1.0f - slideIn);

        // Top & Bottom 11% Dramatic Widescreen Letterbox Bars!
        drawRect(0.0f, 0.0f, wf, barH, 0.01f, 0.01f, 0.02f, 0.98f);
        drawRect(0.0f, hf - barH, wf, barH, 0.01f, 0.01f, 0.02f, 0.98f);
        drawRect(0.0f, barH - 2.0f * s, wf, 2.0f * s, 1.0f, 0.80f, 0.22f, 0.85f);
        drawRect(0.0f, hf - barH, wf, 2.0f * s, 0.22f, 0.88f, 1.0f, 0.85f);

        // Top Bar: Map Name + Match Mode + Mutator
        const char* mapLabel = gs.map.name.empty() ? mapDisplayName(gs.map.id) : gs.map.name.c_str();
        const char* modeLabel = (gs.bots.size() == 1 && gs.battleMode == BattleMode::FreeForAll && gs.netRole == NetRole::Offline)
                              ? "1V1 DUEL"
                              : battleModeName(gs.battleMode);
        std::string topHeader = std::string(mapLabel) + "   //   " + modeLabel;
        if (gs.mutatorMode != MutatorMode::Off) {
            topHeader += std::string("   //   ") + mutatorModeName(gs.mutatorMode);
        }
        drawTextCentered(cx, barH * 0.24f, 1.75f * s, topHeader, 1.0f, 0.94f, 0.42f);
        char limBuf[96];
        if (isCtfMode(gs.battleMode)) {
            std::snprintf(limBuf, sizeof(limBuf), "FIRST TO %d FLAG CAPTURES  //  PREPARE FOR ARENA DROP", gs.ctfCaptureLimit);
        } else if (gs.battleMode == BattleMode::GunGame) {
            std::snprintf(limBuf, sizeof(limBuf), "CLIMB ALL 12 WEAPONS TO RIFT KATANA  //  PREPARE FOR ARENA DROP");
        } else if (gs.battleMode == BattleMode::LastManStanding) {
            std::snprintf(limBuf, sizeof(limBuf), "%d LIVES EACH - LAST SURVIVOR WINS  //  PREPARE FOR ARENA DROP", LMS_START_LIVES);
        } else {
            std::snprintf(limBuf, sizeof(limBuf), "FIRST TO %d FRAGS  //  PREPARE FOR ARENA DROP", gs.fragLimit);
        }
        drawTextCentered(cx, barH * 0.60f, 1.05f * s, limBuf, 0.72f, 0.88f, 0.98f);

        // Stylized PS2 VS Matchup Cards (Left = YOU, Center = VS, Right = OPPONENTS)
        float cardsY = hf - barH - 134.0f * s;
        float cardW  = 350.0f * s;
        float cardH  = 114.0f * s;
        float leftX  = lerpf(-cardW - 30.0f * s, cx - cardW - 76.0f * s, ease);
        float rightX = lerpf(wf + 30.0f * s,     cx + 76.0f * s,         ease);

        // Left Card: Player
        {
            Vec3 pc = gs.player.custom.armorColor();
            Vec3 vc = gs.player.custom.visorColor();
            int chIdx = std::clamp(gs.player.custom.chassisStyle, 0, CHASSIS_COUNT - 1);
            int vsIdx = std::clamp(gs.player.custom.visorStyle,   0, VISOR_COUNT - 1);

            drawRect(leftX, cardsY, cardW, cardH, 0.03f, 0.04f, 0.08f, 0.88f);
            drawRect(leftX, cardsY, 8.0f * s, cardH, pc.x, pc.y, pc.z, 0.98f);
            drawRectOutline(leftX, cardsY, cardW, cardH, 2.2f * s, pc.x, pc.y, pc.z, 0.95f);

            drawText(leftX + 18.0f * s, cardsY + 12.0f * s, 1.05f * s, "CHALLENGER", 0.72f, 0.86f, 0.96f);
            drawText(leftX + 18.0f * s, cardsY + 32.0f * s, 2.30f * s, localCallsign(gs).substr(0, 14),
                     pc.x, pc.y, pc.z);
            std::string sub = std::string(CHASSIS_NAMES[chIdx]) + "  //  " + VISOR_NAMES[vsIdx];
            drawText(leftX + 18.0f * s, cardsY + 68.0f * s, 1.18f * s, sub, vc.x, vc.y, vc.z);
            drawText(leftX + 18.0f * s, cardsY + 89.0f * s, 1.00f * s, "READY FOR DEPLOYMENT", 0.65f, 0.95f, 0.78f);
        }

        // Center Glowing Golden VS Emblem!
        {
            float vsPulse = 0.85f + 0.15f * std::sin(t * 10.0f);
            float vsY = cardsY + cardH * 0.5f;
            float emSz = 56.0f * s;
            drawRect(cx - emSz, vsY - emSz * 0.62f, emSz * 2.0f, emSz * 1.24f, 0.16f, 0.10f, 0.02f, 0.92f);
            drawRectOutline(cx - emSz, vsY - emSz * 0.62f, emSz * 2.0f, emSz * 1.24f, 2.8f * s,
                            1.0f, 0.82f, 0.18f, vsPulse);
            drawTextCentered(cx + 3.0f * s, vsY - 20.0f * s + 3.0f * s, 4.4f * s, "VS", 0.95f, 0.25f, 0.08f, 0.95f);
            drawTextCentered(cx, vsY - 20.0f * s, 4.4f * s, "VS", 1.0f, 0.92f, 0.32f, 1.0f);
        }

        // Right Card: Opponents List!
        {
            Vec3 oc = gs.bots.empty() ? Vec3{0.35f, 0.92f, 1.0f} : gs.bots[0].accentColor;
            drawRect(rightX, cardsY, cardW, cardH, 0.03f, 0.04f, 0.08f, 0.88f);
            drawRect(rightX + cardW - 8.0f * s, cardsY, 8.0f * s, cardH, oc.x, oc.y, oc.z, 0.98f);
            drawRectOutline(rightX, cardsY, cardW, cardH, 2.2f * s, oc.x, oc.y, oc.z, 0.95f);

            if (gs.bots.empty()) {
                drawText(rightX + 16.0f * s, cardsY + 14.0f * s, 1.05f * s, "ARENA WARMUP", 0.72f, 0.86f, 0.96f);
                drawText(rightX + 16.0f * s, cardsY + 42.0f * s, 1.90f * s, "SOLO PRACTICE", 0.35f, 0.95f, 1.0f);
                drawText(rightX + 16.0f * s, cardsY + 74.0f * s, 1.05f * s, "EXPLORE MAP & WEAPONS", 0.78f, 0.86f, 0.94f);
            } else if (gs.bots.size() == 1) {
                const auto& opp = gs.bots[0];
                Vec3 c = opp.isRemoteHuman ? opp.custom.armorColor() : opp.accentColor;
                const char* role = opp.isRemoteHuman ? "ONLINE RIVAL" : archetypeName(opp.archetype);
                drawText(rightX + 16.0f * s, cardsY + 12.0f * s, 1.05f * s, "OPPONENT", 0.82f, 0.72f, 0.78f);
                drawText(rightX + 16.0f * s, cardsY + 32.0f * s, 2.30f * s, opp.name.substr(0, 14), c.x, c.y, c.z);
                drawText(rightX + 16.0f * s, cardsY + 68.0f * s, 1.22f * s, std::string("[") + role + "]", 1.0f, 0.92f, 0.76f);
                int oppCh = std::clamp(opp.custom.chassisStyle, 0, CHASSIS_COUNT - 1);
                drawText(rightX + 16.0f * s, cardsY + 89.0f * s, 1.00f * s,
                         std::string("CHASSIS: ") + CHASSIS_NAMES[oppCh], 0.76f, 0.82f, 0.90f);
            } else {
                drawText(rightX + 14.0f * s, cardsY + 8.0f * s, 1.02f * s,
                         "OPPONENTS (" + std::to_string(gs.bots.size()) + ")", 0.85f, 0.78f, 0.86f);
                float ry = cardsY + 25.0f * s;
                int showN = std::min<int>(5, static_cast<int>(gs.bots.size()));
                for (int i = 0; i < showN; ++i) {
                    const auto& opp = gs.bots[i];
                    Vec3 c = opp.isRemoteHuman ? opp.custom.armorColor() : opp.accentColor;
                    const char* role = opp.isRemoteHuman ? "HUMAN" : archetypeName(opp.archetype);
                    std::string line = opp.name.substr(0, 11) + " [" + role + "]";
                    drawRect(rightX + 14.0f * s, ry + 2.0f * s, 6.0f * s, 10.0f * s, c.x, c.y, c.z, 1.0f);
                    drawText(rightX + 25.0f * s, ry + 1.0f * s, 1.04f * s, line, c.x, c.y, c.z);
                    ry += 16.8f * s;
                }
            }
        }

        // Punchy Animated 3 - 2 - 1 - FIGHT! Countdown!
        {
            std::string cdText;
            Vec3 cdCol = {1.0f, 0.92f, 0.30f};
            float beatFrac = 0.0f;
            float baseScale = 5.4f;

            if (gs.introTimer <= 0.42f) {
                cdText = "FIGHT!";
                cdCol = {1.0f, 0.84f, 0.16f};
                beatFrac = clampf((0.42f - gs.introTimer) / 0.42f, 0.0f, 1.0f);
                baseScale = 6.2f;
            } else if (gs.introTimer <= 1.42f) {
                cdText = "1";
                cdCol = {1.0f, 0.38f, 0.22f};
                beatFrac = clampf((1.42f - gs.introTimer), 0.0f, 1.0f);
            } else if (gs.introTimer <= 2.42f) {
                cdText = "2";
                cdCol = {1.0f, 0.76f, 0.20f};
                beatFrac = clampf((2.42f - gs.introTimer), 0.0f, 1.0f);
            } else if (gs.introTimer <= 3.42f) {
                cdText = "3";
                cdCol = {0.25f, 0.94f, 1.0f};
                beatFrac = clampf((3.42f - gs.introTimer), 0.0f, 1.0f);
            }

            if (!cdText.empty()) {
                float punch = 1.0f + (1.0f - clampf(beatFrac * 3.5f, 0.0f, 1.0f)) * 0.42f;
                float sc = baseScale * s * punch;
                float cy = barH + 34.0f * s;
                drawTextCentered(cx + 4.0f * s, cy + 4.0f * s, sc, cdText, 0.0f, 0.0f, 0.0f, 0.90f);
                drawTextCentered(cx, cy, sc, cdText, cdCol.x, cdCol.y, cdCol.z, 1.0f);
            }
        }

        // Bottom Letterbox Clickable Skip Button!
        float skipW = 290.0f * s;
        float skipH = 36.0f * s;
        drawButton(cx - skipW * 0.5f, hf - barH * 0.5f - skipH * 0.5f, skipW, skipH,
                   UIA_SKIP_INTRO, "[SPACE / CLICK] SKIP INTRO", 1.18f * s,
                   {0.08f, 0.11f, 0.18f}, {0.26f, 0.90f, 1.0f}, {0.90f, 0.96f, 1.0f}, false);
    }

    // ------------------------------------------------------------------------
    // 3D Character Customization Screen Overlay (6 Chassis, 6 Visors, 12 Colors, 4 Auras!)
    // ------------------------------------------------------------------------

    void renderCustomizeOverlay(const GameState& gs, int W, int H, float t) {
        const float s = uiScale(W, H);
        const float wf = static_cast<float>(W);
        const float hf = static_cast<float>(H);
        const int lv = std::max(1, gs.profileStats.level);

        // Top Bar
        drawRect(0.0f, 0.0f, wf, 62.0f * s, 0.02f, 0.02f, 0.06f, 0.82f);
        drawRect(0.0f, 60.0f * s, wf, 2.0f * s, 0.22f, 0.88f, 1.0f, 0.85f);

        drawText(26.0f * s, 14.0f * s, 2.3f * s, "FIGHTER ARMORY", 1.0f, 0.92f, 0.34f);
        drawText(26.0f * s, 41.0f * s, 1.02f * s, "FIGHTER  //  12x5 GUN SKINS  //  KILL FX  //  VICTORY POSES  //  BADGES", 0.68f, 0.90f, 1.0f);

        // Top-right Level/Unlock badge
        char lvBuf[64];
        std::snprintf(lvBuf, sizeof(lvBuf), "LV %d  //  %s", lv, rankTitleForLevel(lv));
        drawTextRight(wf - 26.0f * s, 22.0f * s, 1.38f * s, lvBuf, 1.0f, 0.86f, 0.28f);

        const auto& prof = gs.playerProfile;
        Vec3 armorCol = prof.armorColor();
        Vec3 visorCol = prof.visorColor();
        int chIdx = std::clamp(prof.chassisStyle, 0, CHASSIS_COUNT - 1);
        int vsIdx = std::clamp(prof.visorStyle,   0, VISOR_COUNT - 1);
        int acIdx = std::clamp(prof.armorColorIdx, 0, PALETTE_COUNT - 1);
        int vcIdx = std::clamp(prof.visorColorIdx, 0, PALETTE_COUNT - 1);
        int auIdx = std::clamp(prof.auraStyle,    0, AURA_COUNT - 1);
        int kfIdx = std::clamp(prof.killEffect,   0, KILL_FX_COUNT - 1);
        int vpIdx = std::clamp(prof.victoryPose,  0, VICTORY_POSE_COUNT - 1);
        int bdIdx = std::clamp(prof.badgeId,      0, BADGE_COUNT - 1);
        int tab   = std::clamp(gs.customizeTab, 0, 2);

        // Left-side pedestal nameplate beneath the rotating 3D fighter OR 3D weapon!
        {
            float plateW = 360.0f * s;
            float plateH = 68.0f * s;
            float px = wf * 0.25f - plateW * 0.5f;
            float py = hf - plateH - 22.0f * s;
            if (tab == 1) {
                int wIdx = std::clamp(gs.customizeWeaponIdx, 0, WEAPON_COUNT - 1);
                int skIdx = std::clamp(prof.weaponSkins[wIdx], 0, WEAPON_SKIN_COUNT - 1);
                const auto& ws = WEAPON_TABLE[wIdx];
                drawRect(px, py, plateW, plateH, 0.03f, 0.04f, 0.08f, 0.88f);
                drawRectOutline(px, py, plateW, plateH, 2.0f * s, ws.accentColor.x, ws.accentColor.y, ws.accentColor.z, 0.95f);
                drawTextCentered(px + plateW * 0.5f, py + 9.0f * s, 1.62f * s, ws.name,
                                 ws.accentColor.x, ws.accentColor.y, ws.accentColor.z);
                std::string skLine = std::string("SKIN: ") + WEAPON_SKIN_NAMES[skIdx]
                                   + "  //  KILLS: " + std::to_string(gs.profileStats.weaponKills[wIdx]);
                drawTextCentered(px + plateW * 0.5f, py + 34.0f * s, 0.98f * s, skLine, 1.0f, 0.92f, 0.45f);
                drawTextCentered(px + plateW * 0.5f, py + 50.0f * s, 0.86f * s,
                                 "EARN WEAPON KILLS IN MATCHES TO UNLOCK SKINS", 0.65f, 0.76f, 0.88f);
            } else {
                drawRect(px, py, plateW, plateH, 0.03f, 0.04f, 0.08f, 0.88f);
                drawRectOutline(px, py, plateW, plateH, 2.0f * s, armorCol.x, armorCol.y, armorCol.z, 0.95f);
                std::string tag = (bdIdx > 0) ? (std::string(BADGE_TAGS[bdIdx]) + " ") : "";
                std::string nameShow = tag + (prof.callsign.empty() ? "PLAYER" : prof.callsign);
                drawTextCentered(px + plateW * 0.5f, py + 9.0f * s, 1.68f * s, nameShow, armorCol.x, armorCol.y, armorCol.z);
                std::string spec = (tab == 2)
                                 ? (std::string("POSE: ") + VICTORY_POSE_NAMES[vpIdx] + " // " + KILL_FX_NAMES[kfIdx])
                                 : (std::string(CHASSIS_NAMES[chIdx]) + " // " + VISOR_NAMES[vsIdx] + " // " + AURA_NAMES[auIdx]);
                drawTextCentered(px + plateW * 0.5f, py + 34.0f * s, 0.94f * s, spec, visorCol.x, visorCol.y, visorCol.z);
                drawTextCentered(px + plateW * 0.5f, py + 50.0f * s, 0.86f * s,
                                 "CLICK ITEMS ON RIGHT OR LEVEL UP TO UNLOCK", 0.65f, 0.76f, 0.88f);
            }
        }

        // Right-half Crisp PS2 Customization Panel
        float panelW = std::min(wf * 0.52f, 620.0f * s);
        float panelH = hf - 86.0f * s;
        float panelX = wf - panelW - 22.0f * s;
        float panelY = 72.0f * s;

        drawRect(panelX, panelY, panelW, panelH, 0.04f, 0.04f, 0.09f, 0.92f);
        drawRectOutline(panelX, panelY, panelW, panelH, 2.2f * s, 0.24f, 0.88f, 1.0f, 0.90f);

        float ix = panelX + 16.0f * s;
        float iw = panelW - 32.0f * s;
        float curY = panelY + 10.0f * s;

        // ---- 3 CLICKABLE ARMORY TABS: [FIGHTER]  [GUN SKINS]  [FX & BADGES] ----
        {
            static const char* CTABS[3] = {"[FIGHTER]", "[GUN SKINS]", "[FX & BADGES]"};
            float tGap = 6.0f * s;
            float tw = (iw - tGap * 2.0f) / 3.0f;
            float th = 28.0f * s;
            for (int ti = 0; ti < 3; ++ti) {
                bool sel = (tab == ti);
                drawButton(ix + ti * (tw + tGap), curY, tw, th, UIA_CUST_TAB_BASE + ti, CTABS[ti], 1.12f * s,
                           sel ? Vec3{0.10f, 0.26f, 0.36f} : Vec3{0.07f, 0.08f, 0.14f},
                           sel ? Vec3{0.32f, 0.96f, 1.00f} : Vec3{0.30f, 0.40f, 0.56f},
                           sel ? Vec3{1.00f, 1.00f, 1.00f} : Vec3{0.72f, 0.80f, 0.90f}, sel);
            }
            curY += th + 10.0f * s;
        }

        if (tab == 0) {
            // 1. CLICKABLE CALLSIGN [T]
            drawText(ix, curY, 1.02f * s, "[T] CALLSIGN (CLICK TO EDIT)", 0.74f, 0.88f, 0.98f);
            if (gs.editingText) {
                drawTextRight(ix + iw, curY, 0.96f * s, "TYPING... [ENTER] DONE", 1.0f, 0.88f, 0.24f);
            }
            curY += 13.0f * s;
            {
                bool edit = gs.editingText;
                std::string display = prof.callsign;
                if (edit && std::fmod(t * 2.2f, 1.0f) < 0.55f) display += "_";
                drawButton(ix, curY, iw, 26.0f * s, UIA_CUST_EDIT_NAME, display, 1.38f * s,
                           edit ? Vec3{0.16f, 0.13f, 0.04f} : Vec3{0.07f, 0.08f, 0.14f},
                           edit ? Vec3{1.0f, 0.86f, 0.24f}  : armorCol,
                           {1.0f, 0.98f, 0.92f}, edit);
            }
            curY += 32.0f * s;

            // 2. 6 CHASSIS STYLES (2x3 Clickable Grid with Level Unlocks!)
            drawText(ix, curY, 1.02f * s, "[1] CHASSIS STYLE (6)", 0.74f, 0.88f, 0.98f);
            curY += 13.0f * s;
            {
                float gap = 5.0f * s;
                float pw = (iw - gap * 2.0f) / 3.0f;
                float ph = 23.0f * s;
                for (int i = 0; i < CHASSIS_COUNT; ++i) {
                    int r = i / 3, c = i % 3;
                    float x = ix + c * (pw + gap);
                    float y = curY + r * (ph + 3.0f * s);
                    bool locked = (lv < CHASSIS_UNLOCK_LV[i]);
                    bool sel = (chIdx == i);
                    std::string lbl = CHASSIS_NAMES[i];
                    if (locked) lbl += " [LV" + std::to_string(CHASSIS_UNLOCK_LV[i]) + "]";
                    drawButton(x, y, pw, ph, UIA_CUST_CHASSIS_BASE + i, lbl, 0.92f * s,
                               locked ? Vec3{0.06f, 0.05f, 0.08f} : (sel ? armorCol * 0.28f : Vec3{0.08f, 0.09f, 0.15f}),
                               locked ? Vec3{0.42f, 0.30f, 0.36f} : (sel ? armorCol : Vec3{0.34f, 0.44f, 0.56f}),
                               locked ? Vec3{0.58f, 0.46f, 0.52f} : (sel ? Vec3{1.0f, 1.0f, 1.0f} : Vec3{0.76f, 0.82f, 0.90f}),
                               sel);
                }
            }
            curY += 55.0f * s;

            // 3. 9 VISOR OPTICS (3x3 Clickable Grid with Level Unlocks!)
            drawText(ix, curY, 1.02f * s, "[2] VISOR OPTICS (9)", 0.74f, 0.88f, 0.98f);
            curY += 13.0f * s;
            {
                float gap = 5.0f * s;
                float pw = (iw - gap * 2.0f) / 3.0f;
                float ph = 20.5f * s;
                for (int i = 0; i < VISOR_COUNT; ++i) {
                    int r = i / 3, c = i % 3;
                    float x = ix + c * (pw + gap);
                    float y = curY + r * (ph + 3.0f * s);
                    bool locked = (lv < VISOR_UNLOCK_LV[i]);
                    bool sel = (vsIdx == i);
                    std::string lbl = VISOR_NAMES[i];
                    if (locked) lbl += " [LV" + std::to_string(VISOR_UNLOCK_LV[i]) + "]";
                    drawButton(x, y, pw, ph, UIA_CUST_VISOR_BASE + i, lbl, 0.86f * s,
                               locked ? Vec3{0.06f, 0.05f, 0.08f} : (sel ? visorCol * 0.28f : Vec3{0.08f, 0.09f, 0.15f}),
                               locked ? Vec3{0.42f, 0.30f, 0.36f} : (sel ? visorCol : Vec3{0.34f, 0.44f, 0.56f}),
                               locked ? Vec3{0.58f, 0.46f, 0.52f} : (sel ? Vec3{1.0f, 1.0f, 1.0f} : Vec3{0.76f, 0.82f, 0.90f}),
                               sel);
                }
            }
            curY += 74.0f * s;

            // 4. 18 ARMOR COLORS (Clickable Swatches with Unlock Badges!)
            drawText(ix, curY, 1.02f * s, "[3] ARMOR COLOR (18)", 0.74f, 0.88f, 0.98f);
            drawTextRight(ix + iw, curY, 0.98f * s, ARMOR_PALETTE_NAMES[acIdx], armorCol.x, armorCol.y, armorCol.z);
            curY += 14.0f * s;
            {
                float gap = 4.0f * s;
                float sw = (iw - gap * (PALETTE_COUNT - 1)) / static_cast<float>(PALETTE_COUNT);
                float sh = 22.0f * s;
                for (int i = 0; i < PALETTE_COUNT; ++i) {
                    const Vec3& c = ARMOR_PALETTE[i];
                    bool locked = (lv < PALETTE_UNLOCK_LV[i]);
                    bool sel = (acIdx == i);
                    float x = ix + i * (sw + gap);
                    bool hov = registerButtonHit(x, curY, sw, sh, UIA_CUST_ARMOR_BASE + i);
                    drawRect(x, curY, sw, sh, c.x, c.y, c.z, locked ? 0.26f : (sel || hov ? 1.0f : 0.76f));
                    if (sel || hov) {
                        drawRectOutline(x - 1.5f * s, curY - 1.5f * s, sw + 3.0f * s, sh + 3.0f * s,
                                        2.2f * s, 1.0f, 1.0f, 1.0f, 1.0f);
                    } else {
                        drawRectOutline(x, curY, sw, sh, 1.0f * s, 0.0f, 0.0f, 0.0f, 0.70f);
                    }
                    if (locked) {
                        std::string lk = "L" + std::to_string(PALETTE_UNLOCK_LV[i]);
                        drawTextCentered(x + sw * 0.5f, curY + 8.0f * s, 0.80f * s, lk, 1.0f, 0.82f, 0.40f);
                    }
                }
            }
            curY += 28.0f * s;

            // 5. 18 VISOR & TRAIL COLORS (Clickable Swatches with Unlock Badges!)
            drawText(ix, curY, 1.02f * s, "[4] VISOR & TRAIL COLOR (18)", 0.74f, 0.88f, 0.98f);
            drawTextRight(ix + iw, curY, 0.98f * s, ARMOR_PALETTE_NAMES[vcIdx], visorCol.x, visorCol.y, visorCol.z);
            curY += 14.0f * s;
            {
                float gap = 4.0f * s;
                float sw = (iw - gap * (PALETTE_COUNT - 1)) / static_cast<float>(PALETTE_COUNT);
                float sh = 22.0f * s;
                for (int i = 0; i < PALETTE_COUNT; ++i) {
                    const Vec3& c = ARMOR_PALETTE[i];
                    bool locked = (lv < PALETTE_UNLOCK_LV[i]);
                    bool sel = (vcIdx == i);
                    float x = ix + i * (sw + gap);
                    bool hov = registerButtonHit(x, curY, sw, sh, UIA_CUST_VCOL_BASE + i);
                    drawRect(x, curY, sw, sh, c.x, c.y, c.z, locked ? 0.26f : (sel || hov ? 1.0f : 0.76f));
                    if (sel || hov) {
                        drawRectOutline(x - 1.5f * s, curY - 1.5f * s, sw + 3.0f * s, sh + 3.0f * s,
                                        2.2f * s, 1.0f, 1.0f, 1.0f, 1.0f);
                    } else {
                        drawRectOutline(x, curY, sw, sh, 1.0f * s, 0.0f, 0.0f, 0.0f, 0.70f);
                    }
                    if (locked) {
                        std::string lk = "L" + std::to_string(PALETTE_UNLOCK_LV[i]);
                        drawTextCentered(x + sw * 0.5f, curY + 8.0f * s, 0.80f * s, lk, 1.0f, 0.82f, 0.40f);
                    }
                }
            }
            curY += 28.0f * s;

            // 6. 7 COSMETIC AURAS (Clickable 2x4 Grid with Level Unlocks!)
            drawText(ix, curY, 1.02f * s, "[5] COSMETIC AURA (7)", 0.74f, 0.88f, 0.98f);
            curY += 13.0f * s;
            {
                float gap = 5.0f * s;
                float pw = (iw - gap * 3.0f) / 4.0f;
                float ph = 21.0f * s;
                for (int i = 0; i < AURA_COUNT; ++i) {
                    float x = ix + (i % 4) * (pw + gap);
                    float rowY = curY + (i / 4) * (ph + 3.0f * s);
                    bool locked = (lv < AURA_UNLOCK_LV[i]);
                    bool sel = (auIdx == i);
                    std::string lbl = AURA_NAMES[i];
                    if (locked) lbl += " [L" + std::to_string(AURA_UNLOCK_LV[i]) + "]";
                    drawButton(x, rowY, pw, ph, UIA_CUST_AURA_BASE + i, lbl, 0.78f * s,
                               locked ? Vec3{0.06f, 0.05f, 0.08f} : (sel ? Vec3{0.18f, 0.12f, 0.30f} : Vec3{0.08f, 0.09f, 0.15f}),
                               locked ? Vec3{0.42f, 0.30f, 0.36f} : (sel ? Vec3{0.85f, 0.42f, 1.0f} : Vec3{0.34f, 0.44f, 0.56f}),
                               locked ? Vec3{0.58f, 0.46f, 0.52f} : (sel ? Vec3{1.0f, 0.95f, 1.0f} : Vec3{0.76f, 0.82f, 0.90f}),
                               sel);
                }
            }
        } else if (tab == 1) {
            // ---- TAB 1: GUN SKINS (12 Weapons x 5 Unlockable 3D Skins!) ----
            int wIdx = std::clamp(gs.customizeWeaponIdx, 0, WEAPON_COUNT - 1);
            int curSkin = std::clamp(prof.weaponSkins[wIdx], 0, WEAPON_SKIN_COUNT - 1);
            int wKills = gs.profileStats.weaponKills[wIdx];
            const auto& ws = WEAPON_TABLE[wIdx];

            drawText(ix, curY, 1.08f * s, "SELECT WEAPON (LIVE 3D PREVIEW ON LEFT)", 0.74f, 0.88f, 0.98f);
            curY += 16.0f * s;

            float arrW = 46.0f * s;
            float navH = 38.0f * s;
            drawButton(ix, curY, arrW, navH, UIA_CUST_WEP_PREV, "<", 1.75f * s,
                       {0.08f, 0.12f, 0.22f}, ws.accentColor, {1.0f, 1.0f, 1.0f});
            drawButton(ix + iw - arrW, curY, arrW, navH, UIA_CUST_WEP_NEXT, ">", 1.75f * s,
                       {0.08f, 0.12f, 0.22f}, ws.accentColor, {1.0f, 1.0f, 1.0f});

            float midX = ix + arrW + 8.0f * s;
            float midW = iw - (arrW + 8.0f * s) * 2.0f;
            drawRect(midX, curY, midW, navH, ws.accentColor.x * 0.14f, ws.accentColor.y * 0.14f, ws.accentColor.z * 0.14f, 0.92f);
            drawRectOutline(midX, curY, midW, navH, 1.8f * s, ws.accentColor.x, ws.accentColor.y, ws.accentColor.z, 0.92f);
            char wHdr[96];
            std::snprintf(wHdr, sizeof(wHdr), "(%d/%d)  %s  [%s]", wIdx + 1, WEAPON_COUNT, ws.name, ws.shortName);
            drawTextCentered(midX + midW * 0.5f, curY + 7.0f * s, 1.24f * s, wHdr,
                             ws.accentColor.x, ws.accentColor.y, ws.accentColor.z);
            char wkBuf[64];
            std::snprintf(wkBuf, sizeof(wkBuf), "CAREER KILLS WITH THIS WEAPON: %d", wKills);
            drawTextCentered(midX + midW * 0.5f, curY + 23.0f * s, 0.92f * s, wkBuf, 0.92f, 0.96f, 1.0f);
            curY += navH + 16.0f * s;

            drawText(ix, curY, 1.08f * s, "UNLOCKABLE 3D WEAPON SKINS (5)", 0.74f, 0.88f, 0.98f);
            curY += 18.0f * s;

            static const Vec3 SKIN_SWATCH[WEAPON_SKIN_COUNT] = {
                {0.68f, 0.74f, 0.82f}, // Standard
                {0.92f, 0.18f, 0.22f}, // Carbon Stealth
                {0.18f, 0.96f, 1.00f}, // Cyber Neon
                {1.00f, 0.86f, 0.26f}, // Solid Gold
                {0.84f, 0.36f, 1.00f}  // Void Prism
            };

            float rowH = 52.0f * s;
            for (int si = 0; si < WEAPON_SKIN_COUNT; ++si) {
                bool unlocked = gs.profileStats.isWeaponSkinUnlocked(wIdx, si);
                bool equipped = (curSkin == si);
                int req = WEAPON_SKIN_KILLS[si];
                const Vec3& sc = SKIN_SWATCH[si];

                bool hov = registerButtonHit(ix, curY, iw, rowH, UIA_CUST_SKIN_BASE + si);
                Vec3 bg = equipped ? (sc * 0.22f) : (unlocked ? Vec3{0.07f, 0.09f, 0.15f} : Vec3{0.05f, 0.05f, 0.08f});
                if (hov) bg = lerp(bg, sc, 0.18f);
                drawRect(ix, curY, iw, rowH, bg.x, bg.y, bg.z, 0.94f);
                drawRect(ix, curY, 10.0f * s, rowH, sc.x, sc.y, sc.z, unlocked ? 0.98f : 0.35f);
                drawRectOutline(ix, curY, iw, rowH, (equipped || hov ? 2.2f : 1.3f) * s,
                                equipped ? sc.x : (unlocked ? sc.x * 0.7f : 0.34f),
                                equipped ? sc.y : (unlocked ? sc.y * 0.7f : 0.32f),
                                equipped ? sc.z : (unlocked ? sc.z * 0.7f : 0.40f),
                                (equipped || hov) ? 1.0f : 0.72f);

                drawText(ix + 20.0f * s, curY + 9.0f * s, 1.32f * s, WEAPON_SKIN_NAMES[si],
                         unlocked ? sc.x : 0.56f, unlocked ? sc.y : 0.54f, unlocked ? sc.z : 0.62f);

                if (equipped) {
                    drawTextRight(ix + iw - 14.0f * s, curY + 12.0f * s, 1.20f * s, "* EQUIPPED *", 0.35f, 1.0f, 0.62f);
                } else if (unlocked) {
                    drawTextRight(ix + iw - 14.0f * s, curY + 12.0f * s, 1.12f * s, "CLICK TO EQUIP", 0.85f, 0.94f, 1.0f);
                } else {
                    char prg[48];
                    std::snprintf(prg, sizeof(prg), "%d/%d KILLS", std::min(wKills, req), req);
                    drawTextRight(ix + iw - 14.0f * s, curY + 12.0f * s, 1.14f * s, prg, 1.0f, 0.76f, 0.34f);
                }

                // Mini progress bar at bottom of skin row
                float bx = ix + 20.0f * s;
                float bw = iw - 36.0f * s;
                float by = curY + 34.0f * s;
                float frac = (req <= 0) ? 1.0f : clampf(static_cast<float>(wKills) / static_cast<float>(req), 0.0f, 1.0f);
                drawRect(bx, by, bw, 8.0f * s, 0.03f, 0.04f, 0.08f, 0.96f);
                drawRect(bx, by, bw * frac, 8.0f * s, sc.x, sc.y, sc.z, unlocked ? 0.95f : 0.55f);

                curY += rowH + 8.0f * s;
            }
        } else {
            // ---- TAB 2: FX & BADGES (Kill Effects + Victory Poses + Profile/Scoreboard Badges!) ----
            // 1. KILL EFFECTS (5)
            drawText(ix, curY, 1.04f * s, "KILL EFFECTS (5) - 3D FRAG EXPLOSION VFX", 0.74f, 0.88f, 0.98f);
            curY += 15.0f * s;
            {
                float gap = 5.0f * s;
                float pw = (iw - gap * 2.0f) / 3.0f;
                float ph = 28.0f * s;
                for (int i = 0; i < KILL_FX_COUNT; ++i) {
                    int r = i / 3, c = i % 3;
                    float x = ix + c * (pw + gap);
                    float y = curY + r * (ph + 4.0f * s);
                    bool locked = (lv < KILL_FX_UNLOCK_LV[i]);
                    bool sel = (kfIdx == i);
                    std::string lbl = KILL_FX_NAMES[i];
                    if (locked) lbl += " [LV" + std::to_string(KILL_FX_UNLOCK_LV[i]) + "]";
                    drawButton(x, y, pw, ph, UIA_CUST_KILLFX_BASE + i, lbl, 0.84f * s,
                               locked ? Vec3{0.06f, 0.05f, 0.08f} : (sel ? Vec3{0.26f, 0.12f, 0.08f} : Vec3{0.08f, 0.09f, 0.15f}),
                               locked ? Vec3{0.42f, 0.30f, 0.36f} : (sel ? Vec3{1.0f, 0.62f, 0.22f} : Vec3{0.34f, 0.44f, 0.56f}),
                               locked ? Vec3{0.58f, 0.46f, 0.52f} : (sel ? Vec3{1.0f, 0.96f, 0.84f} : Vec3{0.76f, 0.82f, 0.90f}),
                               sel);
                }
            }
            curY += 72.0f * s;

            // 2. VICTORY POSES (5) — Live previewed on the rotating 3D fighter on the left!
            drawText(ix, curY, 1.04f * s, "VICTORY POSES (5) - LIVE 3D PREVIEW ON LEFT!", 1.0f, 0.88f, 0.32f);
            curY += 15.0f * s;
            {
                float gap = 5.0f * s;
                float pw = (iw - gap * 2.0f) / 3.0f;
                float ph = 28.0f * s;
                for (int i = 0; i < VICTORY_POSE_COUNT; ++i) {
                    int r = i / 3, c = i % 3;
                    float x = ix + c * (pw + gap);
                    float y = curY + r * (ph + 4.0f * s);
                    bool locked = (lv < VICTORY_POSE_UNLOCK_LV[i]);
                    bool sel = (vpIdx == i);
                    std::string lbl = VICTORY_POSE_NAMES[i];
                    if (locked) lbl += " [LV" + std::to_string(VICTORY_POSE_UNLOCK_LV[i]) + "]";
                    drawButton(x, y, pw, ph, UIA_CUST_POSE_BASE + i, lbl, 0.84f * s,
                               locked ? Vec3{0.06f, 0.05f, 0.08f} : (sel ? Vec3{0.24f, 0.20f, 0.06f} : Vec3{0.08f, 0.09f, 0.15f}),
                               locked ? Vec3{0.42f, 0.30f, 0.36f} : (sel ? Vec3{1.0f, 0.88f, 0.24f} : Vec3{0.34f, 0.44f, 0.56f}),
                               locked ? Vec3{0.58f, 0.46f, 0.52f} : (sel ? Vec3{1.0f, 0.98f, 0.86f} : Vec3{0.76f, 0.82f, 0.90f}),
                               sel);
                }
            }
            curY += 72.0f * s;

            // 3. PROFILE & SCOREBOARD BADGES (8)
            drawText(ix, curY, 1.04f * s, "PROFILE & SCOREBOARD BADGES (8)", 0.74f, 0.88f, 0.98f);
            curY += 15.0f * s;
            {
                float gap = 5.0f * s;
                float pw = (iw - gap) * 0.5f;
                float ph = 30.0f * s;
                for (int i = 0; i < BADGE_COUNT; ++i) {
                    int r = i / 2, c = i % 2;
                    float x = ix + c * (pw + gap);
                    float y = curY + r * (ph + 4.0f * s);
                    bool unlocked = gs.profileStats.isBadgeUnlocked(i);
                    bool sel = (bdIdx == i);
                    const Vec3& bc = BADGE_COLORS[i];
                    std::string lbl = (i > 0 ? (std::string(BADGE_TAGS[i]) + " ") : "") + BADGE_NAMES[i];
                    if (!unlocked) lbl = "[LOCKED] " + lbl;
                    drawButton(x, y, pw, ph, UIA_CUST_BADGE_BASE + i, lbl, 0.80f * s,
                               !unlocked ? Vec3{0.05f, 0.05f, 0.08f} : (sel ? bc * 0.26f : Vec3{0.08f, 0.09f, 0.15f}),
                               !unlocked ? Vec3{0.34f, 0.30f, 0.38f} : (sel ? bc : bc * 0.55f),
                               !unlocked ? Vec3{0.52f, 0.48f, 0.56f} : (sel ? Vec3{1.0f, 1.0f, 1.0f} : bc),
                               sel);
                }
            }
        }

        // Bottom Clickable Return CTA inside panel
        float ctaH = 40.0f * s;
        float ctaY = panelY + panelH - ctaH - 12.0f * s;
        drawButton(ix, ctaY, iw, ctaH, UIA_BACK_TITLE, "[ENTER / ESC] SAVE & RETURN TO TITLE", 1.38f * s,
                   {0.08f, 0.24f, 0.18f}, {0.28f, 1.0f, 0.65f}, {0.45f, 1.0f, 0.78f}, false);
    }

    // ------------------------------------------------------------------------
    // NEW V4 Player Profile Screen (XP/Level Bar + Career Cards + 2D Match Graph + Mastery!)
    // ------------------------------------------------------------------------

    void renderProfileOverlay(const GameState& gs, int W, int H, float t) {
        const float s = uiScale(W, H);
        const float wf = static_cast<float>(W);
        const float hf = static_cast<float>(H);
        const float cx = wf * 0.5f;

        drawRect(0.0f, 0.0f, wf, hf, 0.02f, 0.02f, 0.06f, 0.82f);

        const auto& st = gs.profileStats;
        const int lv = std::max(1, st.level);
        const int xpNeed = std::max(1, xpNeededForLevel(lv));
        const float xpFrac = clampf(static_cast<float>(st.xp) / static_cast<float>(xpNeed), 0.0f, 1.0f);
        const Vec3 pc = gs.playerProfile.armorColor();

        float panelW = std::min(wf - 44.0f * s, 960.0f * s);
        float px = cx - panelW * 0.5f;
        float curY = 16.0f * s;

        // ---- HEADER: Callsign + LV <N> // <RANK TITLE> + Wide Glowing XP Progress Bar ----
        {
            float hdrH = 92.0f * s;
            drawRect(px, curY, panelW, hdrH, 0.04f, 0.05f, 0.10f, 0.94f);
            drawRectOutline(px, curY, panelW, hdrH, 2.2f * s, pc.x, pc.y, pc.z, 0.92f);

            std::string callsign = gs.playerProfile.callsign.empty() ? "PLAYER" : gs.playerProfile.callsign;
            float nameX = px + 20.0f * s;
            int eqBadge = std::clamp(gs.playerProfile.badgeId, 0, BADGE_COUNT - 1);
            if (eqBadge > 0) {
                const Vec3& bc = BADGE_COLORS[eqBadge];
                std::string bTag = BADGE_TAGS[eqBadge];
                float bw = static_cast<float>(bTag.size()) * 8.0f * (1.55f * s) + 14.0f * s;
                drawRect(nameX, curY + 12.0f * s, bw, 28.0f * s, bc.x * 0.22f, bc.y * 0.22f, bc.z * 0.22f, 0.95f);
                drawRectOutline(nameX, curY + 12.0f * s, bw, 28.0f * s, 1.8f * s, bc.x, bc.y, bc.z, 0.98f);
                drawTextCentered(nameX + bw * 0.5f, curY + 18.0f * s, 1.55f * s, bTag, bc.x, bc.y, bc.z);
                nameX += bw + 12.0f * s;
            }
            drawText(nameX, curY + 12.0f * s, 2.45f * s, callsign, pc.x, pc.y, pc.z);

            char rankBuf[96];
            std::snprintf(rankBuf, sizeof(rankBuf), "LV %d  //  %s", lv, rankTitleForLevel(lv));
            drawTextRight(px + panelW - 20.0f * s, curY + 16.0f * s, 1.95f * s, rankBuf, 1.0f, 0.88f, 0.28f);

            // Wide Glowing XP Progress Bar!
            float barX = px + 20.0f * s;
            float barY = curY + 54.0f * s;
            float barW = panelW - 40.0f * s;
            float barH = 22.0f * s;
            float pulse = 0.84f + 0.16f * std::sin(t * 5.0f);

            drawRect(barX, barY, barW, barH, 0.08f, 0.10f, 0.16f, 0.96f);
            if (xpFrac > 0.001f) {
                drawRect(barX + 2.0f * s, barY + 2.0f * s, (barW - 4.0f * s) * xpFrac, barH - 4.0f * s,
                         0.20f * pulse, 0.86f * pulse, 1.0f * pulse, 0.95f);
                drawRect(barX + 2.0f * s, barY + 2.0f * s, (barW - 4.0f * s) * xpFrac, 4.0f * s,
                         0.85f, 1.0f, 1.0f, 0.65f);
            }
            drawRectOutline(barX, barY, barW, barH, 1.6f * s, 0.30f, 0.92f, 1.0f, 0.90f);

            char xpBuf[96];
            std::snprintf(xpBuf, sizeof(xpBuf), "XP: %d / %d   (%d%% TO LV %d)",
                          st.xp, xpNeed, static_cast<int>(xpFrac * 100.0f + 0.5f), lv + 1);
            drawTextCentered(cx, barY + 6.0f * s, 1.15f * s, xpBuf, 1.0f, 0.98f, 0.92f);

            curY += hdrH + 12.0f * s;
        }

        // ---- 6 CAREER STATS CARDS ----
        {
            float cardH = 66.0f * s;
            float gap = 10.0f * s;
            float cardW = (panelW - gap * 5.0f) / 6.0f;

            float kd = (st.totalDeaths > 0)
                     ? (static_cast<float>(st.totalKills) / static_cast<float>(st.totalDeaths))
                     : static_cast<float>(st.totalKills);
            char kdBuf[24], wmBuf[32];
            std::snprintf(kdBuf, sizeof(kdBuf), "%.2f", kd);
            std::snprintf(wmBuf, sizeof(wmBuf), "%d / %d", st.totalWins, st.totalMatches);

            struct StatCard { const char* title; std::string val; Vec3 col; };
            StatCard cards[6] = {
                {"TOTAL KILLS",   std::to_string(st.totalKills),        {0.32f, 1.00f, 0.58f}},
                {"K/D RATIO",     kdBuf,                                {0.26f, 0.92f, 1.00f}},
                {"WINS / MATCH",  wmBuf,                                {1.00f, 0.86f, 0.24f}},
                {"FLAG CAPTURES", std::to_string(st.totalFlagCaptures), {1.00f, 0.42f, 0.34f}},
                {"BEST STREAK",   std::to_string(st.bestKillStreak),    {0.86f, 0.44f, 1.00f}},
                {"MEDALS",        std::to_string(st.totalMedals),       {1.00f, 0.72f, 0.20f}}
            };

            for (int i = 0; i < 6; ++i) {
                float x = px + i * (cardW + gap);
                const Vec3& c = cards[i].col;
                drawRect(x, curY, cardW, cardH, 0.04f, 0.05f, 0.10f, 0.92f);
                drawRect(x, curY, cardW, 3.0f * s, c.x, c.y, c.z, 0.95f);
                drawRectOutline(x, curY, cardW, cardH, 1.5f * s, c.x * 0.8f, c.y * 0.8f, c.z * 0.8f, 0.75f);
                drawTextCentered(x + cardW * 0.5f, curY + 12.0f * s, 0.94f * s, cards[i].title, 0.70f, 0.80f, 0.92f);
                drawTextCentered(x + cardW * 0.5f, curY + 32.0f * s, 2.00f * s, cards[i].val, c.x, c.y, c.z);
            }
            curY += cardH + 10.0f * s;
        }

        // ---- UNLOCKED BADGES SHOWCASE STRIP ----
        {
            float stripH = 44.0f * s;
            drawRect(px, curY, panelW, stripH, 0.04f, 0.05f, 0.10f, 0.92f);
            drawRectOutline(px, curY, panelW, stripH, 1.5f * s, 0.95f, 0.78f, 0.28f, 0.75f);
            drawText(px + 12.0f * s, curY + 16.0f * s, 1.02f * s, "BADGES:", 1.0f, 0.88f, 0.30f);

            int eqBadge = std::clamp(gs.playerProfile.badgeId, 0, BADGE_COUNT - 1);
            float bx0 = px + 84.0f * s;
            float gap = 6.0f * s;
            int cnt = BADGE_COUNT - 1; // Badges 1..7
            float bw = (panelW - 96.0f * s - gap * (cnt - 1)) / static_cast<float>(cnt);
            for (int bi = 1; bi < BADGE_COUNT; ++bi) {
                bool unl = st.isBadgeUnlocked(bi);
                bool eq  = (eqBadge == bi);
                const Vec3& bc = BADGE_COLORS[bi];
                float bx = bx0 + static_cast<float>(bi - 1) * (bw + gap);
                float by = curY + 6.0f * s;
                float bh = stripH - 12.0f * s;
                drawRect(bx, by, bw, bh,
                         unl ? bc.x * (eq ? 0.30f : 0.16f) : 0.05f,
                         unl ? bc.y * (eq ? 0.30f : 0.16f) : 0.05f,
                         unl ? bc.z * (eq ? 0.30f : 0.16f) : 0.08f, 0.94f);
                drawRectOutline(bx, by, bw, bh, (eq ? 2.0f : 1.2f) * s,
                                unl ? bc.x : 0.32f, unl ? bc.y : 0.34f, unl ? bc.z : 0.40f,
                                eq ? 1.0f : (unl ? 0.88f : 0.50f));
                drawTextCentered(bx + bw * 0.5f, by + 4.0f * s, 1.02f * s, BADGE_TAGS[bi],
                                 unl ? bc.x : 0.44f, unl ? bc.y : 0.46f, unl ? bc.z : 0.54f);
                drawTextCentered(bx + bw * 0.5f, by + 18.0f * s, 0.78f * s,
                                 eq ? "EQUIPPED" : (unl ? "UNLOCKED" : "LOCKED"),
                                 eq ? 1.0f : (unl ? 0.78f : 0.44f),
                                 eq ? 0.95f : (unl ? 0.92f : 0.46f),
                                 eq ? 0.45f : (unl ? 0.86f : 0.54f));
            }
            curY += stripH + 10.0f * s;
        }

        // ---- LOWER SPLIT: 2D MATCH PERFORMANCE GRAPH (Left 58%) + WEAPON MASTERY (Right 40%) ----
        float footerSpace = 66.0f * s;
        float splitH = std::max(240.0f * s, hf - curY - footerSpace);
        float graphW = panelW * 0.58f;
        float wepW   = panelW - graphW - 12.0f * s;

        // LEFT: REAL 2D VISUAL MATCH HISTORY GRAPH!
        {
            drawRect(px, curY, graphW, splitH, 0.04f, 0.05f, 0.10f, 0.94f);
            drawRectOutline(px, curY, graphW, splitH, 1.8f * s, 0.24f, 0.86f, 1.0f, 0.82f);

            drawText(px + 14.0f * s, curY + 11.0f * s, 1.32f * s, "MATCH PERFORMANCE GRAPH (LAST 12)", 0.30f, 0.94f, 1.0f);

            // Legend (top-right of graph box)
            float legX = px + graphW - 196.0f * s;
            float legY = curY + 12.0f * s;
            drawRect(legX, legY + 2.0f * s, 10.0f * s, 10.0f * s, 0.24f, 0.94f, 1.0f, 1.0f);
            drawText(legX + 14.0f * s, legY + 2.0f * s, 0.90f * s, "FRAGS", 0.75f, 0.96f, 1.0f);
            drawRect(legX + 68.0f * s, legY + 2.0f * s, 10.0f * s, 10.0f * s, 0.96f, 0.24f, 0.30f, 1.0f);
            drawText(legX + 82.0f * s, legY + 2.0f * s, 0.90f * s, "DEATHS", 1.0f, 0.65f, 0.68f);
            drawText(legX + 144.0f * s, legY + 2.0f * s, 0.90f * s, "*WIN", 1.0f, 0.88f, 0.22f);

            float gx = px + 44.0f * s;
            float gy = curY + 38.0f * s;
            float gw = graphW - 60.0f * s;
            float gh = splitH - 68.0f * s;

            // Plot area background
            drawRect(gx, gy, gw, gh, 0.02f, 0.03f, 0.07f, 0.95f);

            if (st.history.empty()) {
                drawRectOutline(gx, gy, gw, gh, 1.2f * s, 0.22f, 0.40f, 0.56f, 0.65f);
                float p = 0.68f + 0.32f * std::sin(t * 3.8f);
                drawTextCentered(gx + gw * 0.5f, gy + gh * 0.45f, 1.35f * s,
                                 "PLAY A MATCH TO POPULATE GRAPH", 0.58f, 0.86f, 0.98f, p);
                drawTextCentered(gx + gw * 0.5f, gy + gh * 0.58f, 0.98f * s,
                                 "FRAGS, DEATHS & WIN STREAKS ARE TRACKED AUTOMATICALLY", 0.55f, 0.64f, 0.76f);
            } else {
                const int n = std::min<int>(12, static_cast<int>(st.history.size()));
                const int startIdx = static_cast<int>(st.history.size()) - n;
                int maxVal = 5;
                for (int i = 0; i < n; ++i) {
                    const auto& h = st.history[startIdx + i];
                    maxVal = std::max({maxVal, h.frags, h.deaths});
                }
                // Round Y-axis ceiling to nice multiple of 5
                maxVal = ((maxVal + 4) / 5) * 5;

                // Horizontal gridlines & Y-axis ticks
                constexpr int GRID_STEPS = 4;
                for (int g = 0; g <= GRID_STEPS; ++g) {
                    float frac = static_cast<float>(g) / static_cast<float>(GRID_STEPS);
                    float y = gy + gh * (1.0f - frac);
                    drawRect(gx, y, gw, 1.0f * s, 0.24f, 0.42f, 0.58f, (g == 0) ? 0.85f : 0.30f);
                    int tickVal = static_cast<int>(frac * maxVal + 0.5f);
                    drawTextRight(gx - 6.0f * s, y - 4.0f * s, 0.90f * s, std::to_string(tickVal), 0.62f, 0.76f, 0.88f);
                }
                // Y-axis line
                drawRect(gx, gy, 1.5f * s, gh, 0.35f, 0.68f, 0.88f, 0.85f);

                float slotW = gw / static_cast<float>(std::max(n, 1));
                float barW  = std::min(18.0f * s, slotW * 0.34f);

                std::vector<Vec2> trendPts;
                trendPts.reserve(static_cast<size_t>(n));

                for (int i = 0; i < n; ++i) {
                    const auto& h = st.history[startIdx + i];
                    float slotCx = gx + (static_cast<float>(i) + 0.5f) * slotW;

                    float fH = (static_cast<float>(h.frags)  / static_cast<float>(maxVal)) * (gh - 8.0f * s);
                    float dH = (static_cast<float>(h.deaths) / static_cast<float>(maxVal)) * (gh - 8.0f * s);

                    // Frags bar (Gold if won, Cyan otherwise)
                    Vec3 fCol = h.won ? Vec3{1.0f, 0.86f, 0.22f} : Vec3{0.20f, 0.92f, 1.0f};
                    float fx = slotCx - barW - 1.5f * s;
                    drawRect(fx, gy + gh - fH, barW, fH, fCol.x, fCol.y, fCol.z, 0.92f);
                    drawRectOutline(fx, gy + gh - fH, barW, fH, 1.0f * s, 1.0f, 1.0f, 1.0f, 0.35f);

                    // Deaths bar (Crimson)
                    float dx = slotCx + 1.5f * s;
                    drawRect(dx, gy + gh - dH, barW, dH, 0.94f, 0.22f, 0.28f, 0.88f);

                    // Trend point at top of Frags bar
                    trendPts.push_back({fx + barW * 0.5f, gy + gh - fH});

                    // Win Star Marker above won match!
                    if (h.won) {
                        float topBar = gy + gh - std::max(fH, dH);
                        drawTextCentered(slotCx, std::max(gy + 2.0f * s, topBar - 14.0f * s), 1.15f * s, "*",
                                         1.0f, 0.90f, 0.22f);
                    }

                    // Match number on X-axis
                    std::string mIdx = "M" + std::to_string(startIdx + i + 1);
                    drawTextCentered(slotCx, gy + gh + 6.0f * s, 0.85f * s, mIdx, 0.65f, 0.76f, 0.88f);
                }

                // Glowing Cyan Trend Line connecting Frags across matches!
                for (size_t i = 1; i < trendPts.size(); ++i) {
                    drawLine(trendPts[i - 1].x, trendPts[i - 1].y, trendPts[i].x, trendPts[i].y,
                             2.2f * s, 0.35f, 1.0f, 0.95f, 0.85f);
                }
                for (const auto& pt : trendPts) {
                    drawRect(pt.x - 3.0f * s, pt.y - 3.0f * s, 6.0f * s, 6.0f * s, 1.0f, 1.0f, 1.0f, 0.95f);
                }
            }
        }

        // RIGHT: WEAPON MASTERY BREAKDOWN (Horizontal Progress Bars Sorted by Kills!)
        {
            float wx = px + graphW + 12.0f * s;
            drawRect(wx, curY, wepW, splitH, 0.04f, 0.05f, 0.10f, 0.94f);
            drawRectOutline(wx, curY, wepW, splitH, 1.8f * s, 1.0f, 0.76f, 0.22f, 0.82f);

            drawText(wx + 14.0f * s, curY + 11.0f * s, 1.32f * s, "WEAPON MASTERY", 1.0f, 0.86f, 0.26f);

            std::array<int, WEAPON_COUNT> order = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
            std::sort(order.begin(), order.end(), [&](int a, int b) {
                if (st.weaponKills[a] != st.weaponKills[b]) return st.weaponKills[a] > st.weaponKills[b];
                return a < b;
            });
            int topKills = std::max(1, st.weaponKills[order[0]]);

            float rowY = curY + 38.0f * s;
            int maxShow = std::min(8, static_cast<int>((splitH - 48.0f * s) / (28.0f * s)));
            float barAreaW = wepW - 28.0f * s;

            for (int r = 0; r < maxShow; ++r) {
                int wi = order[r];
                int kills = st.weaponKills[wi];
                const auto& ws = WEAPON_TABLE[wi];
                float frac = (kills > 0) ? clampf(static_cast<float>(kills) / static_cast<float>(topKills), 0.05f, 1.0f) : 0.0f;

                drawText(wx + 14.0f * s, rowY, 0.98f * s, ws.name, ws.accentColor.x, ws.accentColor.y, ws.accentColor.z);
                drawTextRight(wx + wepW - 14.0f * s, rowY, 0.98f * s, std::to_string(kills) + " KILLS", 0.92f, 0.95f, 1.0f);

                float by = rowY + 13.0f * s;
                drawRect(wx + 14.0f * s, by, barAreaW, 8.0f * s, 0.08f, 0.10f, 0.16f, 0.95f);
                if (frac > 0.0f) {
                    drawRect(wx + 14.0f * s, by, barAreaW * frac, 8.0f * s,
                             ws.accentColor.x, ws.accentColor.y, ws.accentColor.z, 0.92f);
                }
                rowY += 28.0f * s;
            }
        }

        // Bottom Clickable Back Button
        float btnW = 280.0f * s;
        float btnH = 40.0f * s;
        drawButton(cx - btnW * 0.5f, hf - btnH - 16.0f * s, btnW, btnH, UIA_BACK_TITLE,
                   "[ESC] BACK TO TITLE", 1.38f * s,
                   {0.08f, 0.14f, 0.22f}, {0.26f, 0.90f, 1.0f}, {0.82f, 0.96f, 1.0f}, false);
    }

    // ------------------------------------------------------------------------
    // NEW V4 Clickable Options Menu (FOV, Sensitivity, Max-FPS VSync, PS2 GFX, Audio & Updates!)
    // ------------------------------------------------------------------------

    void renderOptionsOverlay(const GameState& gs, const RenderSettings& settings, int W, int H, float /*t*/) {
        const float s = uiScale(W, H);
        const float wf = static_cast<float>(W);
        const float hf = static_cast<float>(H);
        const float cx = wf * 0.5f;

        drawRect(0.0f, 0.0f, wf, hf, 0.02f, 0.02f, 0.06f, 0.82f);

        float panelW = std::min(wf - 44.0f * s, 960.0f * s);
        float panelH = std::min(hf - 44.0f * s, 600.0f * s);
        float px = cx - panelW * 0.5f;
        float py = (hf - panelH) * 0.5f;

        drawRect(px, py, panelW, panelH, 0.04f, 0.05f, 0.10f, 0.95f);
        drawRectOutline(px, py, panelW, panelH, 2.4f * s, 0.24f, 0.88f, 1.0f, 0.92f);

        drawTextCentered(cx, py + 16.0f * s, 2.45f * s, "OPTIONS // PS2 ENGINE & CONTROLS", 1.0f, 0.90f, 0.30f);
        drawRect(px + 24.0f * s, py + 48.0f * s, panelW - 48.0f * s, 2.0f * s, 0.24f, 0.86f, 1.0f, 0.75f);

        float colGap = 24.0f * s;
        float colW = (panelW - 48.0f * s - colGap) * 0.5f;
        float leftX = px + 24.0f * s;
        float rightX = leftX + colW + colGap;
        float startY = py + 66.0f * s;
        float rowStep = 56.0f * s;

        // Helper for +/- Slider Row
        auto drawSliderRow = [&](float rx, float ry, const char* label, const std::string& valStr,
                                 float frac, int decAct, int incAct, Vec3 accent) {
            drawRect(rx, ry, colW, 48.0f * s, 0.06f, 0.07f, 0.13f, 0.88f);
            drawRectOutline(rx, ry, colW, 48.0f * s, 1.2f * s, 0.24f, 0.36f, 0.52f, 0.65f);
            drawText(rx + 10.0f * s, ry + 7.0f * s, 1.06f * s, label, 0.78f, 0.88f, 0.98f);
            drawTextRight(rx + colW - 86.0f * s, ry + 7.0f * s, 1.16f * s, valStr, accent.x, accent.y, accent.z);

            // Visual progress bar
            float bx = rx + 10.0f * s;
            float by = ry + 28.0f * s;
            float bw = colW - 98.0f * s;
            float bh = 10.0f * s;
            drawRect(bx, by, bw, bh, 0.03f, 0.04f, 0.08f, 0.96f);
            drawRect(bx, by, bw * clampf(frac, 0.0f, 1.0f), bh, accent.x, accent.y, accent.z, 0.94f);
            drawRectOutline(bx, by, bw, bh, 1.0f * s, accent.x, accent.y, accent.z, 0.75f);

            // [-] & [+] buttons
            drawButton(rx + colW - 76.0f * s, ry + 9.0f * s, 32.0f * s, 30.0f * s, decAct, "-", 1.45f * s,
                       {0.10f, 0.12f, 0.20f}, accent, {1.0f, 1.0f, 1.0f});
            drawButton(rx + colW - 39.0f * s, ry + 9.0f * s, 32.0f * s, 30.0f * s, incAct, "+", 1.45f * s,
                       {0.10f, 0.12f, 0.20f}, accent, {1.0f, 1.0f, 1.0f});
        };

        // Helper for Toggle / Cycle Row
        auto drawToggleRow = [&](float rx, float ry, const char* label, const std::string& valStr,
                                 int act, bool activeOn, Vec3 onCol) {
            drawRect(rx, ry, colW, 48.0f * s, 0.06f, 0.07f, 0.13f, 0.88f);
            drawRectOutline(rx, ry, colW, 48.0f * s, 1.2f * s, 0.24f, 0.36f, 0.52f, 0.65f);
            drawText(rx + 10.0f * s, ry + 18.0f * s, 1.08f * s, label, 0.80f, 0.88f, 0.98f);

            float btnW = 166.0f * s;
            Vec3 bg = activeOn ? (onCol * 0.24f) : Vec3{0.10f, 0.10f, 0.15f};
            Vec3 bd = activeOn ? onCol : Vec3{0.46f, 0.50f, 0.60f};
            Vec3 tx = activeOn ? lerp(onCol, {1.0f, 1.0f, 1.0f}, 0.28f) : Vec3{0.72f, 0.76f, 0.84f};
            drawButton(rx + colW - btnW - 8.0f * s, ry + 8.0f * s, btnW, 32.0f * s, act, valStr, 1.05f * s,
                       bg, bd, tx, activeOn);
        };

        // Helper for Compact Toggle / Cycle Row (allows up to 7 crisp rows per column on Video tab!)
        auto drawCompactToggleRow = [&](float rx, float ry, float rowH, const char* label, const std::string& valStr,
                                        int act, bool activeOn, Vec3 onCol) {
            drawRect(rx, ry, colW, rowH, 0.06f, 0.07f, 0.13f, 0.88f);
            drawRectOutline(rx, ry, colW, rowH, 1.2f * s, 0.24f, 0.36f, 0.52f, 0.65f);
            drawText(rx + 10.0f * s, ry + (rowH - 8.5f * s) * 0.5f, 1.00f * s, label, 0.80f, 0.88f, 0.98f);

            float btnW = 160.0f * s;
            Vec3 bg = activeOn ? (onCol * 0.24f) : Vec3{0.10f, 0.10f, 0.15f};
            Vec3 bd = activeOn ? onCol : Vec3{0.46f, 0.50f, 0.60f};
            Vec3 tx = activeOn ? lerp(onCol, {1.0f, 1.0f, 1.0f}, 0.28f) : Vec3{0.72f, 0.76f, 0.84f};
            drawButton(rx + colW - btnW - 6.0f * s, ry + 5.0f * s, btnW, rowH - 10.0f * s, act, valStr, 0.98f * s,
                       bg, bd, tx, activeOn);
        };

        // ---- 5 CLICKABLE TABS: GAME / VIDEO / AUDIO / CONTROLS / CROSSHAIR ----
        {
            static const char* TABS[6] = {"GAME", "VIDEO", "AUDIO", "CONTROLS", "CROSSHAIR", "EFFECTS"};
            float tabW = (panelW - 48.0f * s - 5.0f * 8.0f * s) / 6.0f;
            for (int i = 0; i < 6; ++i) {
                bool sel = (gs.optionsTab == i);
                drawButton(leftX + i * (tabW + 8.0f * s), py + 56.0f * s, tabW, 30.0f * s, UIA_OPT_TAB_BASE + i, TABS[i], 1.15f * s,
                           sel ? Vec3{0.10f, 0.26f, 0.36f} : Vec3{0.07f, 0.08f, 0.14f},
                           sel ? Vec3{0.35f, 0.95f, 1.0f} : Vec3{0.30f, 0.40f, 0.55f},
                           sel ? Vec3{1.0f, 1.0f, 1.0f} : Vec3{0.70f, 0.78f, 0.88f}, sel);
            }
        }
        startY = py + 98.0f * s;

        if (gs.optionsTab == 0) {
            char fovBuf[24];
            std::snprintf(fovBuf, sizeof(fovBuf), "%d DEG", static_cast<int>(settings.baseFovDeg + 0.5f));
            drawSliderRow(leftX, startY + rowStep * 0, "FIELD OF VIEW (FOV)", fovBuf, (settings.baseFovDeg - 75.0f) / 45.0f,
                          UIA_OPT_FOV_DEC, UIA_OPT_FOV_INC, {0.26f, 0.94f, 1.0f});
            char sensBuf[24];
            std::snprintf(sensBuf, sizeof(sensBuf), "%.2f", settings.mouseSens * 1000.0f);
            drawSliderRow(leftX, startY + rowStep * 1, "MOUSE SENSITIVITY", sensBuf, (settings.mouseSens - 0.0001f) / (0.0100f - 0.0001f),
                          UIA_OPT_SENS_DEC, UIA_OPT_SENS_INC, {1.0f, 0.82f, 0.24f});
            char zBuf[24];
            std::snprintf(zBuf, sizeof(zBuf), "%.2fx", settings.zoomSensMult);
            drawSliderRow(leftX, startY + rowStep * 2, "ZOOMED SENSITIVITY (RMB)", zBuf, (settings.zoomSensMult - 0.1f) / 1.9f,
                          UIA_OPT_ZOOMSENS_DEC, UIA_OPT_ZOOMSENS_INC, {0.84f, 0.55f, 1.0f});
            std::string nameLbl = gs.playerProfile.callsign;
            if (gs.editingText && std::fmod(static_cast<float>(SDL_GetTicks()) * 0.0022f, 1.0f) < 0.55f) nameLbl += "_";
            drawToggleRow(leftX, startY + rowStep * 3, "PLAYER NAME (CLICK TO EDIT)", nameLbl, UIA_CUST_EDIT_NAME, true, {0.35f, 1.0f, 0.72f});

            drawToggleRow(rightX, startY + rowStep * 0, "SWITCH ON WEAPON PICKUP",
                          settings.autoSwitchOnPickup ? "ON" : "OFF", UIA_OPT_AUTOSWITCH, settings.autoSwitchOnPickup, {0.30f, 1.0f, 0.58f});
            drawToggleRow(rightX, startY + rowStep * 1, "MUZZLE / SCREEN FLASH",
                          settings.reducedFlash ? "REDUCED" : "FULL", UIA_OPT_FLASH, settings.reducedFlash, {1.0f, 0.72f, 0.20f});
            drawToggleRow(rightX, startY + rowStep * 2, "ENEMY HIGH-VIS",
                          settings.enemyHighVis ? "ON" : "OFF", UIA_OPT_HIGHVIS, settings.enemyHighVis, {0.32f, 1.0f, 0.62f});
            drawToggleRow(rightX, startY + rowStep * 3, "RADAR MINIMAP",
                          settings.showMinimap ? "ON" : "OFF", UIA_OPT_MINIMAP, settings.showMinimap, {0.28f, 0.94f, 1.0f});
        } else if (gs.optionsTab == 1) {
            // TAB 1: EXPANDED VIDEO OPTIONS (13 Crisp Clickable Rows!)
            float vrH = 44.0f * s;
            float vrS = 49.0f * s;
            const char* resStr = (settings.resPreset == 0) ? "480P (854x480)"
                               : (settings.resPreset == 1) ? "540P (960x540)"
                               : (settings.resPreset == 2) ? "720P HD"
                                                           : "NATIVE";
            const char* colStr = (settings.ps2ColorMode == 0) ? "CLEAN" : (settings.ps2ColorMode == 1) ? "VIVID" : "CRT 480P";
            const char* partStr = (settings.particleDensity == 0) ? "LOW (33%)" : (settings.particleDensity == 1) ? "MED (66%)" : "HIGH (100%)";
            const char* fogStr  = (settings.fogMode == 0) ? "OFF" : (settings.fogMode == 1) ? "NORMAL" : "ATMOSPHERIC";

            // Left Column (7 rows)
            drawCompactToggleRow(leftX, startY + vrS * 0, vrH, "RESOLUTION", resStr, UIA_OPT_RES, true, {0.28f, 0.92f, 1.0f});
            drawCompactToggleRow(leftX, startY + vrS * 1, vrH, "FPS LIMIT",
                                 settings.vsyncEnabled ? "VSYNC" : (gs.fpsDriverLimited ? "DRIVER CAP" : "UNLIMITED"), UIA_OPT_VSYNC, !settings.vsyncEnabled, {0.30f, 1.0f, 0.58f});
            drawCompactToggleRow(leftX, startY + vrS * 2, vrH, "PS2 BLOOM / GLOW",
                                 settings.ps2Bloom ? "ON" : "OFF", UIA_OPT_BLOOM, settings.ps2Bloom, {1.0f, 0.72f, 0.20f});
            drawCompactToggleRow(leftX, startY + vrS * 3, vrH, "PS2 COLOR MODE", colStr, UIA_OPT_COLOR, true, {0.84f, 0.44f, 1.0f});
            drawCompactToggleRow(leftX, startY + vrS * 4, vrH, "TEXTURE FILTER",
                                 settings.bilinearFilter ? "PS2 BILINEAR" : "CRISP", UIA_OPT_FILTER, settings.bilinearFilter, {0.28f, 0.92f, 1.0f});
            drawCompactToggleRow(leftX, startY + vrS * 5, vrH, "FULLSCREEN",
                                 settings.fullscreen ? "ON" : "OFF", UIA_OPT_FULLSCREEN, settings.fullscreen, {0.35f, 1.0f, 0.72f});
            drawCompactToggleRow(leftX, startY + vrS * 6, vrH, "FOG MODE", fogStr, UIA_OPT_FOGMODE, settings.fogMode > 0, {0.55f, 0.82f, 1.0f});

            // Right Column (6 rows)
            drawCompactToggleRow(rightX, startY + vrS * 0, vrH, "PARTICLES", partStr, UIA_OPT_PARTICLES, true, {1.0f, 0.76f, 0.24f});
            drawCompactToggleRow(rightX, startY + vrS * 1, vrH, "DYNAMIC LIGHTS",
                                 settings.dynamicLights ? "ON" : "OFF", UIA_OPT_DYNLIGHTS, settings.dynamicLights, {1.0f, 0.84f, 0.28f});
            drawCompactToggleRow(rightX, startY + vrS * 2, vrH, "VIEWMODEL BOB",
                                 settings.viewmodelBob ? "ON" : "OFF", UIA_OPT_VIEWBOB, settings.viewmodelBob, {0.35f, 0.95f, 1.0f});
            drawCompactToggleRow(rightX, startY + vrS * 3, vrH, "MOTION LINES",
                                 settings.motionLines ? "ON" : "OFF", UIA_OPT_MOTIONLINES, settings.motionLines, {0.35f, 0.95f, 1.0f});
            drawCompactToggleRow(rightX, startY + vrS * 4, vrH, "PERF HUD (FPS/PING)",
                                 settings.showPerfHud ? "ON" : "OFF", UIA_OPT_PERFHUD, settings.showPerfHud, {0.32f, 1.0f, 0.58f});
            drawCompactToggleRow(rightX, startY + vrS * 5, vrH, "NET GRAPH",
                                 settings.showNetGraph ? "ON" : "OFF", UIA_OPT_NETGRAPH, settings.showNetGraph, {0.32f, 1.0f, 0.72f});
        } else if (gs.optionsTab == 5) {
            // TAB 5: EFFECTS (post-processing looks, all cheap)
            float vrH = 44.0f * s;
            float vrS = 49.0f * s;
            int preset = graphicsPresetOf(settings);
            static const char* PRESETS[4] = {"LOW", "MEDIUM", "HIGH", "ULTRA"};
            static const char* BRIGHT[7] = {"80%", "90%", "100%", "110%", "120%", "130%", "140%"};
            static const char* CONTR[5] = {"70%", "85%", "100%", "115%", "130%"};
            static const char* SATUR[5] = {"GREY", "50%", "100%", "150%", "200%"};
            static const char* SCAN[3] = {"OFF", "LIGHT", "HEAVY"};
            drawCompactToggleRow(leftX, startY + vrS * 0, vrH, "GRAPHICS PRESET",
                                 preset < 0 ? "CUSTOM" : PRESETS[preset], UIA_FX_PRESET, true, {1.0f, 0.84f, 0.24f});
            drawCompactToggleRow(leftX, startY + vrS * 1, vrH, "COLOR LOOK", colorLookName(settings.colorLook), UIA_FX_LOOK,
                                 settings.colorLook != 0, {0.84f, 0.44f, 1.0f});
            drawCompactToggleRow(leftX, startY + vrS * 2, vrH, "BRIGHTNESS", BRIGHT[std::clamp(settings.brightness, 0, 6)],
                                 UIA_FX_BRIGHTNESS, settings.brightness != 2, {1.0f, 0.92f, 0.45f});
            drawCompactToggleRow(leftX, startY + vrS * 3, vrH, "CONTRAST", CONTR[std::clamp(settings.contrast, 0, 4)],
                                 UIA_FX_CONTRAST, settings.contrast != 2, {0.55f, 0.82f, 1.0f});
            drawCompactToggleRow(leftX, startY + vrS * 4, vrH, "SATURATION", SATUR[std::clamp(settings.saturation, 0, 4)],
                                 UIA_FX_SATURATION, settings.saturation != 2, {1.0f, 0.50f, 0.70f});
            drawCompactToggleRow(leftX, startY + vrS * 5, vrH, "SCANLINES", SCAN[std::clamp(settings.scanlines, 0, 2)],
                                 UIA_FX_SCANLINES, settings.scanlines > 0, {0.35f, 1.0f, 0.62f});
            drawCompactToggleRow(leftX, startY + vrS * 6, vrH, "RESET EFFECTS", "DEFAULT", UIA_FX_RESET, false, {0.6f, 0.7f, 0.8f});
            drawCompactToggleRow(rightX, startY + vrS * 0, vrH, "VIGNETTE", settings.vignetteFx ? "ON" : "OFF",
                                 UIA_FX_VIGNETTE, settings.vignetteFx, {0.62f, 0.70f, 1.0f});
            drawCompactToggleRow(rightX, startY + vrS * 1, vrH, "FILM GRAIN", settings.filmGrain ? "ON" : "OFF",
                                 UIA_FX_GRAIN, settings.filmGrain, {0.85f, 0.80f, 0.70f});
            drawCompactToggleRow(rightX, startY + vrS * 2, vrH, "SHARPEN", settings.sharpen ? "ON" : "OFF",
                                 UIA_FX_SHARPEN, settings.sharpen, {0.35f, 0.95f, 1.0f});
            drawCompactToggleRow(rightX, startY + vrS * 3, vrH, "COLOR FRINGE", settings.chromaFx ? "ON" : "OFF",
                                 UIA_FX_CHROMA, settings.chromaFx, {1.0f, 0.40f, 0.60f});
            drawCompactToggleRow(rightX, startY + vrS * 4, vrH, "TOON OUTLINES", settings.toonOutline ? "ON" : "OFF",
                                 UIA_FX_OUTLINE, settings.toonOutline, {1.0f, 0.70f, 0.25f});
            drawCompactToggleRow(rightX, startY + vrS * 5, vrH, "RETRO PIXELS", settings.retroPixels ? "ON" : "OFF",
                                 UIA_FX_PIXELS, settings.retroPixels, {0.45f, 1.0f, 0.45f});
        } else if (gs.optionsTab == 2) {
            char vBuf[24];
            std::snprintf(vBuf, sizeof(vBuf), "%d%%", static_cast<int>(settings.sfxVolume * 100.0f + 0.5f));
            drawSliderRow(leftX, startY + rowStep * 0, "SOUND EFFECTS VOLUME", vBuf, settings.sfxVolume,
                          UIA_OPT_SFX_DEC, UIA_OPT_SFX_INC, {0.30f, 1.0f, 0.62f});
            std::snprintf(vBuf, sizeof(vBuf), "%d%%", static_cast<int>(settings.musicVolume * 100.0f + 0.5f));
            drawSliderRow(leftX, startY + rowStep * 1, "MUSIC VOLUME", vBuf, settings.musicVolume,
                          UIA_OPT_MUSVOL_DEC, UIA_OPT_MUSVOL_INC, {1.0f, 0.62f, 0.22f});
            std::string trackLbl = (settings.musicTrack == 0) ? std::string("AUTO (PER MAP)") : gs.musicTrackName;
            drawToggleRow(leftX, startY + rowStep * 2, "MUSIC TRACK", trackLbl, UIA_OPT_TRACK, true, {1.0f, 0.82f, 0.30f});
            drawToggleRow(rightX, startY + rowStep * 0, "SYNTH MUSIC",
                          settings.musicEnabled ? "ON" : "OFF", UIA_OPT_MUSIC, settings.musicEnabled, {1.0f, 0.62f, 0.22f});
            drawToggleRow(rightX, startY + rowStep * 1, "ANNOUNCER VOICES",
                          settings.announcerEnabled ? "ON" : "OFF", UIA_OPT_ANNOUNCER, settings.announcerEnabled, {1.0f, 0.84f, 0.24f});
            drawText(rightX + 10.0f * s, startY + rowStep * 2 + 16.0f * s, 1.05f * s,
                     "NOW PLAYING: " + gs.musicTrackName, 0.70f, 0.86f, 1.0f);
        } else if (gs.optionsTab == 3) {
            float rowH = 34.0f * s;
            int perCol = (BIND_COUNT + 1) / 2;
            for (int b = 0; b < BIND_COUNT; ++b) {
                float rx = (b < perCol) ? leftX : rightX;
                float ry = startY + static_cast<float>(b % perCol) * (rowH + 4.0f * s);
                bool waiting = (gs.rebindingAction == b);
                drawRect(rx, ry, colW, rowH, 0.06f, 0.07f, 0.13f, 0.88f);
                drawText(rx + 10.0f * s, ry + 11.0f * s, 1.02f * s, bindActionName(b), 0.80f, 0.88f, 0.98f);
                float btnW = 190.0f * s;
                std::string lbl = waiting ? std::string("PRESS KEY / BUTTON") : gs.bindNames[b];
                Vec3 c = waiting ? Vec3{1.0f, 0.85f, 0.25f} : Vec3{0.35f, 0.85f, 1.0f};
                drawButton(rx + colW - btnW - 6.0f * s, ry + 3.0f * s, btnW, rowH - 6.0f * s, UIA_OPT_BIND_BASE + b, lbl, 0.98f * s,
                           c * 0.18f, c, {1.0f, 1.0f, 1.0f}, waiting);
            }
            float ny = startY + static_cast<float>(perCol) * (rowH + 4.0f * s) + 4.0f * s;
            drawText(leftX, ny + 8.0f * s, 0.95f * s,
                     "FIXED: MOUSE 1 FIRE  /  1-0 WEAPONS  /  WHEEL CYCLE  /  H INSPECT  /  TAB SCOREBOARD",
                     0.62f, 0.72f, 0.84f);
            drawButton(rightX + colW - 190.0f * s, ny, 190.0f * s, 28.0f * s, UIA_OPT_RESET_BINDS, "RESET DEFAULTS", 1.0f * s,
                       {0.20f, 0.08f, 0.10f}, {1.0f, 0.45f, 0.40f}, {1.0f, 0.90f, 0.88f}, false);
        } else {
            // ---- TAB 4: CROSSHAIR EDITOR WITH LIVE PREVIEW BOX! ----
            const CrosshairConfig& xh = settings.crosshair;
            const int stIdx = std::clamp(xh.style, 0, CROSSHAIR_STYLE_COUNT - 1);
            const int clIdx = std::clamp(xh.colorIdx, 0, CROSSHAIR_COLOR_COUNT - 1);
            const Vec3 xCol = xh.color();
            float xrS = 54.0f * s;

            drawToggleRow(leftX, startY + xrS * 0, "STYLE", CROSSHAIR_STYLE_NAMES[stIdx], UIA_OPT_XH_STYLE, true, xCol);
            drawSliderRow(leftX, startY + xrS * 1, "SIZE", std::to_string(xh.size),
                          static_cast<float>(xh.size - 4) / 16.0f, UIA_OPT_XH_SIZE_DEC, UIA_OPT_XH_SIZE_INC, xCol);
            drawSliderRow(leftX, startY + xrS * 2, "THICKNESS", std::to_string(xh.thickness),
                          static_cast<float>(xh.thickness - 1) / 3.0f, UIA_OPT_XH_THICK_DEC, UIA_OPT_XH_THICK_INC, xCol);
            drawSliderRow(leftX, startY + xrS * 3, "GAP", std::to_string(xh.gap),
                          static_cast<float>(xh.gap) / 10.0f, UIA_OPT_XH_GAP_DEC, UIA_OPT_XH_GAP_INC, xCol);
            drawToggleRow(leftX, startY + xrS * 4, "COLOR", CROSSHAIR_COLOR_NAMES[clIdx], UIA_OPT_XH_COLOR, true, xCol);
            drawToggleRow(leftX, startY + xrS * 5, "CENTER DOT", xh.centerDot ? "ON" : "OFF", UIA_OPT_XH_DOT, xh.centerDot, {0.32f, 1.0f, 0.62f});

            // Right Column: LIVE CROSSHAIR PREVIEW BOX!
            float pvH = xrS * 5 + 48.0f * s;
            drawRect(rightX, startY, colW, pvH, 0.03f, 0.05f, 0.09f, 0.96f);
            drawRectOutline(rightX, startY, colW, pvH, 2.0f * s, xCol.x, xCol.y, xCol.z, 0.88f);
            drawTextCentered(rightX + colW * 0.5f, startY + 12.0f * s, 1.24f * s, "LIVE CROSSHAIR PREVIEW", xCol.x, xCol.y, xCol.z);

            // Stylized arena horizon + cyber target dummy backdrop inside preview box
            float bx = rightX + 20.0f * s;
            float by = startY + 38.0f * s;
            float bw = colW - 40.0f * s;
            float bh = pvH - 86.0f * s;
            float pcx = bx + bw * 0.5f;
            float pcy = by + bh * 0.5f;
            // Sky & ground split so user sees contrast on dark AND light surfaces!
            drawRect(bx, by, bw, bh * 0.5f, 0.14f, 0.22f, 0.34f, 0.90f);
            drawRect(bx, by + bh * 0.5f, bw, bh * 0.5f, 0.09f, 0.09f, 0.12f, 0.94f);
            // Subtle gridlines
            for (int g = 1; g < 6; ++g) {
                drawRect(bx + (bw * g) / 6.0f, by, 1.0f, bh, 0.45f, 0.65f, 0.85f, 0.14f);
            }
            // Target silhouette centered behind crosshair
            drawRect(pcx - 16.0f * s, pcy - 22.0f * s, 32.0f * s, 32.0f * s, 0.24f, 0.12f, 0.16f, 0.80f);
            drawRect(pcx - 28.0f * s, pcy + 12.0f * s, 56.0f * s, 56.0f * s, 0.20f, 0.10f, 0.14f, 0.80f);
            drawRectOutline(bx, by, bw, bh, 1.4f * s, 0.30f, 0.50f, 0.70f, 0.80f);

            // Render actual live custom crosshair at 1.45x scale for razor-sharp preview!
            renderCustomCrosshair(xh, pcx, pcy, s * 1.45f, 0.0f);

            char xSpec[96];
            std::snprintf(xSpec, sizeof(xSpec), "%s  |  SZ:%d  TH:%d  GAP:%d  |  DOT:%s",
                          CROSSHAIR_STYLE_NAMES[stIdx], xh.size, xh.thickness, xh.gap, xh.centerDot ? "ON" : "OFF");
            drawTextCentered(rightX + colW * 0.5f, startY + pvH - 28.0f * s, 0.98f * s, xSpec, 0.82f, 0.92f, 1.0f);
        }

        // ---- BOTTOM ROW: CHECK FOR GIT UPDATES + Live Status + BACK Button! ----
        float botY = py + panelH - 114.0f * s;
        drawRect(px + 24.0f * s, botY - 8.0f * s, panelW - 48.0f * s, 1.5f * s, 0.24f, 0.65f, 0.85f, 0.50f);

        float updW = 290.0f * s;
        float updH = 38.0f * s;
        drawButton(leftX, botY + 2.0f * s, updW, updH, UIA_CHECK_UPDATE, "CHECK FOR GIT UPDATES", 1.18f * s,
                   {0.10f, 0.16f, 0.26f}, {0.32f, 0.92f, 1.0f}, {0.82f, 0.98f, 1.0f}, false);

        std::string updMsg = gs.updateStatusMsg.empty()
                           ? "CLICK TO CHECK GITHUB REPO FOR LATEST RIFTFRAG '99 UPDATES"
                           : gs.updateStatusMsg;
        drawText(leftX + updW + 16.0f * s, botY + 15.0f * s, 1.02f * s, updMsg, 0.78f, 0.94f, 0.82f);

        bool returnToMatch = (gs.optionsReturnScreen == GameScreen::Paused ||
                              gs.optionsReturnScreen == GameScreen::Playing);
        int backAction = returnToMatch ? UIA_RESUME : UIA_BACK_TITLE;
        std::string backLabel = returnToMatch ? "[ESC] BACK TO MATCH" : "[ESC] BACK TO TITLE";
        float backW = 300.0f * s;
        float backH = 42.0f * s;
        drawButton(cx - backW * 0.5f, py + panelH - backH - 16.0f * s, backW, backH, backAction,
                   backLabel, 1.38f * s,
                   {0.08f, 0.24f, 0.18f}, {0.30f, 1.0f, 0.65f}, {0.50f, 1.0f, 0.80f}, false);
    }

    // ------------------------------------------------------------------------
    // Online Multiplayer Server Browser Screen Overlay (1-Click Playit.gg + Copy/Paste!)
    // ------------------------------------------------------------------------

    // "How to connect" guide, drawn instead of the server browser or lobby so their buttons are not clickable.
    void renderNetHelp(const GameState& gs, int W, int H) {
        struct Page { const char* tab; const char* title; const char* lines[14]; };
        static const Page pages[NET_HELP_PAGES] = {
            {"CODE", "JOIN WITH A CODE  (INTERNET, NOTHING TO INSTALL)", {
                "HOST:",
                " 1. SERVERS > HOST NOW.",
                " 2. IN THE LOBBY PRESS [C] TO COPY YOUR CODE. SEND IT TO FRIENDS.",
                "FRIEND:",
                " 3. COPY THE CODE, THEN SERVERS > PASTE & JOIN.",
                " 4. A REPLY CODE IS COPIED. SEND IT TO THE HOST AND WAIT.",
                "HOST:",
                " 5. COPY THE REPLY AND PRESS [F]. ONE REPLY PER FRIEND.",
                "    DURING A MATCH: COPY IT AND TYPE /FRIEND IN CHAT.",
                "",
                "IF IT FAILS, TRY NEW CODES ONCE, THEN USE ANOTHER METHOD.",
                "THE CODE HOLDS YOUR IP ADDRESS: SEND IT ONLY TO FRIENDS."}},
            {"IPV6", "IPV6  (USED BY THE CODE AUTOMATICALLY)", {
                "IPV6 GIVES EVERY DEVICE ITS OWN ADDRESS, SO IT CAN WORK",
                "EVEN WHEN YOUR PROVIDER SHARES ONE IPV4 ADDRESS (CGNAT).",
                "",
                "YOU AND YOUR FRIEND BOTH NEED IT. CHECK AT TEST-IPV6.COM",
                "THERE IS NOTHING TO TURN ON: FOLLOW THE CODE TAB.",
                "",
                "ADVANCED, WITHOUT A CODE:",
                " JOIN  [HOST-IPV6-ADDRESS]:27960  IN THE IP BOX.",
                " THE HOST'S ROUTER AND FIREWALL MUST ALLOW UDP 27960 IN."}},
            {"WI-FI", "SAME WI-FI OR CABLE  (LAN)", {
                "1. EVERYONE CONNECTS TO THE SAME ROUTER.",
                "2. HOST: SERVERS > HOST NOW.",
                "3. FRIENDS: OPEN SERVERS AND CLICK THE GAME IN THE LIST.",
                "",
                "NOT LISTED? TYPE THE ADDRESS SHOWN IN THE HOST'S LOBBY",
                "INTO THE IP BOX AND PRESS [J]."}},
            {"RADMIN", "RADMIN VPN  (WINDOWS ONLY)", {
                "1. EVERYONE INSTALLS RADMIN VPN.",
                "2. ONE PERSON CREATES A NETWORK, THE OTHERS JOIN IT.",
                "3. HOST: SERVERS > HOST NOW.",
                "4. FRIENDS: TYPE THE HOST'S RADMIN IP (STARTS WITH 26.)",
                "   FOLLOWED BY :27960 AND PRESS [J].",
                "",
                "HAMACHI WORKS THE SAME WAY WITH ITS OWN ADDRESS."}},
            {"TAILSCALE", "TAILSCALE  (WINDOWS AND LINUX)", {
                "1. EVERYONE INSTALLS TAILSCALE AND SIGNS IN.",
                "2. THE HOST SHARES THEIR COMPUTER WITH EACH FRIEND",
                "   (TAILSCALE ADMIN PAGE > MACHINES > SHARE).",
                "3. HOST: SERVERS > HOST NOW.",
                "4. FRIENDS: TYPE THE HOST'S TAILSCALE IP (STARTS WITH 100.)",
                "   FOLLOWED BY :27960 AND PRESS [J].",
                "",
                "THE GAME DOES NOT APPEAR IN THE LIST: TYPE THE ADDRESS."}},
            {"PLAYIT", "PLAYIT.GG RELAY  (FRIENDS INSTALL NOTHING, CAN ADD LAG)", {
                "ONLY THE HOST SETS IT UP:",
                "1. GET THE PROGRAM FROM PLAYIT.GG AND RUN IT.",
                "2. OPEN THE LINK IT SHOWS AND ADD THE COMPUTER TO YOUR ACCOUNT.",
                "3. ADD A UDP TUNNEL TO 127.0.0.1 PORT 27960.",
                "4. HOST NOW, THEN SEND FRIENDS THE TUNNEL'S ADDRESS.",
                "5. FRIENDS COPY IT AND CLICK PASTE & JOIN.",
                "",
                "THE 1-CLICK PLAYIT BUTTON RUNS THE PROGRAM FOR YOU",
                "AFTER SETUP_PLAYIT IN THE GAME FOLDER."}},
        };
        const float s = uiScale(W, H);
        const float wf = static_cast<float>(W);
        const float hf = static_cast<float>(H);
        const float cx = wf * 0.5f;
        const int cur = std::clamp(gs.netHelpPage, 0, NET_HELP_PAGES - 1);

        drawTextCentered(cx, 14.0f * s, 2.8f * s, "HOW TO CONNECT", 0.30f, 0.94f, 1.0f);
        const float panelW = std::min(wf - 50.0f * s, 920.0f * s);
        const float px = cx - panelW * 0.5f;
        const float tabW = (panelW - 8.0f * s * (NET_HELP_PAGES - 1)) / NET_HELP_PAGES;
        for (int i = 0; i < NET_HELP_PAGES; ++i) {
            drawButton(px + i * (tabW + 8.0f * s), 56.0f * s, tabW, 34.0f * s, UIA_HELP_TAB_BASE + i, pages[i].tab, 1.12f * s,
                       i == cur ? Vec3{0.26f, 0.18f, 0.04f} : Vec3{0.08f, 0.14f, 0.22f},
                       i == cur ? Vec3{1.0f, 0.84f, 0.22f} : Vec3{0.28f, 0.88f, 1.0f},
                       i == cur ? Vec3{1.0f, 0.94f, 0.38f} : Vec3{0.84f, 0.96f, 1.0f}, i == cur);
        }

        const float boxY = 100.0f * s;
        const float boxH = 420.0f * s;
        drawRect(px, boxY, panelW, boxH, 0.04f, 0.05f, 0.10f, 0.95f);
        drawRectOutline(px, boxY, panelW, boxH, 1.8f * s, 0.28f, 0.92f, 1.0f, 0.85f);
        drawText(px + 18.0f * s, boxY + 16.0f * s, 1.30f * s, pages[cur].title, 1.0f, 0.86f, 0.24f);
        float y = boxY + 52.0f * s;
        for (const char* line : pages[cur].lines) {
            if (line) drawText(px + 18.0f * s, y, 1.10f * s, line, 0.86f, 0.94f, 1.0f);
            y += 24.0f * s;
        }
        drawText(px + 18.0f * s, boxY + boxH - 46.0f * s, 0.95f * s,
                 "EVERYONE NEEDS THE SAME GAME VERSION.", 0.45f, 1.0f, 0.72f);
        drawText(px + 18.0f * s, boxY + boxH - 26.0f * s, 0.95f * s,
                 "BLOCKED? WIN: allow_firewall_windows.bat  LINUX: ./open_firewall_linux.sh", 1.0f, 0.78f, 0.45f);

        const float backW = 320.0f * s;
        const float backH = 36.0f * s;
        drawButton(cx - backW * 0.5f, hf - backH - 10.0f * s, backW, backH, UIA_HELP_CLOSE,
                   "[ESC] CLOSE HELP", 1.26f * s,
                   {0.08f, 0.14f, 0.22f}, {0.26f, 0.90f, 1.0f}, {0.82f, 0.96f, 1.0f}, false);
    }

    void renderServersOverlay(const GameState& gs, int W, int H, float t) {
        const float s = uiScale(W, H);
        const float wf = static_cast<float>(W);
        const float hf = static_cast<float>(H);
        const float cx = wf * 0.5f;

        drawRect(0.0f, 0.0f, wf, hf, 0.02f, 0.02f, 0.06f, 0.80f);
        if (gs.netHelpPage >= 0) { renderNetHelp(gs, W, H); return; }

        // Top Header
        drawButton(wf - 150.0f * s, hf - 44.0f * s, 138.0f * s, 30.0f * s, UIA_HELP_OPEN, "[F1] HELP", 1.15f * s,
                   {0.26f, 0.18f, 0.04f}, {1.0f, 0.84f, 0.22f}, {1.0f, 0.94f, 0.38f}, false);
        drawTextCentered(cx, 14.0f * s, 2.8f * s, "ONLINE ARENA // SERVER BROWSER", 0.30f, 0.94f, 1.0f);
        drawRect(cx - 320.0f * s, 44.0f * s, 640.0f * s, 2.0f * s, 0.24f, 0.86f, 1.0f, 0.85f);

        float panelW = std::min(wf - 50.0f * s, 920.0f * s);
        float px = cx - panelW * 0.5f;
        float curY = 54.0f * s;

        // ---- PANEL 1: HOST SERVER + 1-CLICK PLAYIT.GG TUNNEL + COPY INVITE ----
        {
            float h = 152.0f * s;
            drawRect(px, curY, panelW, h, 0.04f, 0.05f, 0.10f, 0.93f);
            drawRectOutline(px, curY, panelW, h, 2.0f * s, 1.0f, 0.84f, 0.24f, 0.86f);

            drawText(px + 16.0f * s, curY + 10.0f * s, 1.38f * s, "HOST ARENA SERVER", 1.0f, 0.86f, 0.24f);
            char portBuf[64];
            std::snprintf(portBuf, sizeof(portBuf), "UDP PORT: %u  |  MAP: %s  |  %s",
                          static_cast<unsigned>(gs.netPort), mapShortName(gs.selectedMap), battleModeName(gs.battleMode));
            drawTextRight(px + panelW - 16.0f * s, curY + 12.0f * s, 1.02f * s, portBuf, 0.68f, 0.92f, 1.0f);

            // Row 1: Clickable Server Name Input + [HOST NOW]
            float row1Y = curY + 34.0f * s;
            float nameW = panelW - 220.0f * s;
            std::string sName = "[N] NAME: " + gs.serverNameInput;
            if (gs.editingText && std::fmod(t * 2.2f, 1.0f) < 0.55f) sName += "_";
            drawButton(px + 16.0f * s, row1Y, nameW, 30.0f * s, UIA_SRV_EDIT_NAME, sName, 1.12f * s,
                       {0.07f, 0.09f, 0.15f}, {0.35f, 0.78f, 0.95f}, {1.0f, 0.98f, 0.92f}, false);

            float hostX = px + 26.0f * s + nameW;
            float hostW = panelW - nameW - 42.0f * s;
            drawButton(hostX, row1Y, hostW, 30.0f * s, UIA_SRV_HOST, "[H] HOST NOW", 1.20f * s,
                       {0.26f, 0.18f, 0.04f}, {1.0f, 0.84f, 0.22f}, {1.0f, 0.94f, 0.38f}, false);

            // Row 2: [1-CLICK PLAYIT.GG TUNNEL] + [COPY INVITE LINK]
            float row2Y = curY + 72.0f * s;
            float playitW = (panelW - 42.0f * s) * 0.58f;
            float copyW   = (panelW - 42.0f * s) - playitW - 10.0f * s;

            bool pActive = gs.playitRunning;
            std::string playitLabel = pActive ? "PLAYIT.GG TUNNEL: ACTIVE (CLICK STOP)" : "1-CLICK PLAYIT.GG TUNNEL (INTERNET)";
            drawButton(px + 16.0f * s, row2Y, playitW, 34.0f * s, UIA_SRV_PLAYIT_TOGGLE, playitLabel, 1.12f * s,
                       pActive ? Vec3{0.06f, 0.28f, 0.16f} : Vec3{0.08f, 0.14f, 0.22f},
                       pActive ? Vec3{0.24f, 1.00f, 0.58f} : Vec3{0.28f, 0.88f, 1.00f},
                       pActive ? Vec3{0.48f, 1.00f, 0.72f} : Vec3{0.84f, 0.96f, 1.00f}, pActive);

            drawButton(px + 26.0f * s + playitW, row2Y, copyW, 34.0f * s, UIA_SRV_COPY_INVITE,
                       "COPY INVITE LINK", 1.15f * s,
                       {0.10f, 0.18f, 0.24f}, {0.32f, 0.96f, 1.0f}, {0.72f, 1.0f, 1.0f}, false);

            // Live Playit.gg Invite Address Strip
            float row3Y = curY + 114.0f * s;
            drawRect(px + 16.0f * s, row3Y, panelW - 32.0f * s, 26.0f * s,
                     pActive ? 0.04f : 0.05f, pActive ? 0.16f : 0.06f, pActive ? 0.10f : 0.11f, 0.95f);
            drawRectOutline(px + 16.0f * s, row3Y, panelW - 32.0f * s, 26.0f * s, 1.2f * s,
                            pActive ? 0.28f : 0.28f, pActive ? 1.0f : 0.42f, pActive ? 0.62f : 0.56f, 0.85f);
            std::string invTxt = !gs.playitInviteAddr.empty()
                               ? ("PUBLIC INVITE LINK: " + gs.playitInviteAddr + "   (SHARE WITH FRIENDS!)")
                               : (pActive ? "PLAYIT.GG TUNNEL STARTING... WAITING FOR PUBLIC ADDRESS"
                                          : "NO PORT FORWARDING NEEDED! CLICK 1-CLICK PLAYIT.GG TUNNEL TO INVITE INTERNET FRIENDS");
            drawText(px + 24.0f * s, row3Y + 8.0f * s, 1.00f * s, invTxt,
                     pActive ? 0.45f : 0.68f, pActive ? 1.0f : 0.84f, pActive ? 0.72f : 0.94f);

            curY += h + 10.0f * s;
        }

        // ---- PANEL 2: DIRECT CONNECT (CLICK EDIT IP + [JOIN IP] + [PASTE & JOIN]!) ----
        {
            float h = 80.0f * s;
            drawRect(px, curY, panelW, h, 0.04f, 0.05f, 0.10f, 0.93f);
            drawRectOutline(px, curY, panelW, h, 1.8f * s, 0.28f, 0.92f, 1.0f, 0.85f);

            drawText(px + 16.0f * s, curY + 10.0f * s, 1.32f * s, "JOIN FRIEND (CODE / IP / PLAYIT.GG / LAN)", 0.30f, 0.95f, 1.0f);
            {
                float pwW = 250.0f * s;
                std::string pw = "PASSWORD: " + (gs.joinPassword.empty() ? std::string("NONE")
                                                                         : std::string(gs.joinPassword.size(), '*'));
                drawButton(px + panelW - pwW - 16.0f * s, curY + 6.0f * s, pwW, 24.0f * s, UIA_SRV_EDIT_PASSWORD, pw, 1.0f * s,
                           {0.07f, 0.09f, 0.15f}, {0.60f, 0.50f, 0.98f}, {0.92f, 0.90f, 1.0f}, false);
            }

            float boxY = curY + 34.0f * s;
            float ipW = panelW - 384.0f * s;
            std::string ipStr = "[I] IP:PORT: " + gs.connectIpInput;
            if (gs.editingText && std::fmod(t * 2.2f, 1.0f) < 0.55f) ipStr += "_";
            drawButton(px + 16.0f * s, boxY, ipW, 32.0f * s, UIA_SRV_EDIT_IP, ipStr, 1.12f * s,
                       {0.07f, 0.09f, 0.15f}, {0.32f, 0.84f, 0.98f}, {0.96f, 1.0f, 1.0f}, false);

            float joinX = px + 24.0f * s + ipW;
            float joinW = 152.0f * s;
            drawButton(joinX, boxY, joinW, 32.0f * s, UIA_SRV_JOIN_IP, "[J] JOIN IP", 1.15f * s,
                       {0.06f, 0.24f, 0.30f}, {0.28f, 0.96f, 1.0f}, {0.55f, 1.0f, 1.0f}, false);

            float pasteX = joinX + joinW + 8.0f * s;
            float pasteW = panelW - (pasteX - px) - 16.0f * s;
            drawButton(pasteX, boxY, pasteW, 32.0f * s, UIA_SRV_PASTE_JOIN, "PASTE & JOIN", 1.15f * s,
                       {0.08f, 0.26f, 0.18f}, {0.32f, 1.0f, 0.64f}, {0.58f, 1.0f, 0.78f}, false);

            curY += h + 10.0f * s;
        }

        // ---- PANEL 3: CLICKABLE DISCOVERED LAN / SAVED SERVERS LIST ----
        {
            float footerH = 88.0f * s;
            float h = std::max(148.0f * s, hf - curY - footerH);
            drawRect(px, curY, panelW, h, 0.04f, 0.05f, 0.10f, 0.93f);
            drawRectOutline(px, curY, panelW, h, 1.8f * s, 0.32f, 1.0f, 0.68f, 0.80f);

            drawText(px + 16.0f * s, curY + 10.0f * s, 1.32f * s, "DISCOVERED LAN / SAVED SERVERS (CLICK ROW TO JOIN)", 0.35f, 1.0f, 0.68f);

            float hdrY = curY + 34.0f * s;
            drawRect(px + 12.0f * s, hdrY, panelW - 24.0f * s, 20.0f * s, 0.08f, 0.10f, 0.16f, 0.95f);
            drawText(px + 20.0f * s,  hdrY + 5.0f * s, 1.00f * s, "SERVER NAME", 0.65f, 0.82f, 0.95f);
            drawText(px + 286.0f * s, hdrY + 5.0f * s, 1.00f * s, "ADDRESS",     0.65f, 0.82f, 0.95f);
            drawText(px + 492.0f * s, hdrY + 5.0f * s, 1.00f * s, "MAP",         0.65f, 0.82f, 0.95f);
            drawText(px + 710.0f * s, hdrY + 5.0f * s, 1.00f * s, "PLAYERS",     0.65f, 0.82f, 0.95f);
            drawTextRight(px + panelW - 22.0f * s, hdrY + 5.0f * s, 1.00f * s, "PING", 0.65f, 0.82f, 0.95f);

            float rowY = hdrY + 24.0f * s;
            if (gs.discoveredServers.empty()) {
                float pulse = 0.65f + 0.35f * std::sin(t * 4.5f);
                drawTextCentered(cx, rowY + 28.0f * s, 1.22f * s,
                                 "SCANNING LAN FOR RIFTFRAG SERVERS...", 0.55f, 0.88f, 0.98f, pulse);
                drawTextCentered(cx, rowY + 54.0f * s, 1.02f * s,
                                 "CLICK [HOST NOW], OR COPY A FRIEND'S CODE AND CLICK [PASTE & JOIN]!", 0.68f, 0.76f, 0.88f);
            } else {
                int maxRows = std::min(8, std::max(1, static_cast<int>((h - 68.0f * s) / (27.0f * s))));
                int count = std::min<int>(static_cast<int>(gs.discoveredServers.size()), maxRows);
                for (int i = 0; i < count; ++i) {
                    const auto& sv = gs.discoveredServers[i];
                    bool sel = (i == gs.selectedServerIdx);
                    float rx = px + 12.0f * s;
                    float rw = panelW - 24.0f * s;
                    float rh = 24.0f * s;
                    bool hov = registerButtonHit(rx, rowY, rw, rh, UIA_SRV_ROW_BASE + i);
                    drawRect(rx, rowY, rw, rh,
                             (sel || hov) ? 0.12f : 0.06f,
                             (sel || hov) ? 0.28f : 0.07f,
                             (sel || hov) ? 0.24f : 0.12f, 0.94f);
                    if (sel || hov) {
                        drawRectOutline(rx, rowY, rw, rh, 1.6f * s, 0.32f, 1.0f, 0.68f, 0.98f);
                    }
                    std::string tag = (sv.isLan ? "[LAN] " : "[NET] ") + std::string(sv.locked ? "[LOCKED] " : "") +
                                      sv.name.substr(0, sv.locked ? 13 : 22);
                    drawText(px + 20.0f * s, rowY + 7.0f * s, 1.04f * s, tag,
                             (sel || hov) ? 1.0f : 0.86f, (sel || hov) ? 1.0f : 0.90f, (sel || hov) ? 0.88f : 0.96f);

                    char addrBuf[64];
                    std::snprintf(addrBuf, sizeof(addrBuf), "%s:%u", sv.ip.c_str(), static_cast<unsigned>(sv.port));
                    std::string addrStr(addrBuf);
                    if (addrStr.size() > 22) addrStr = addrStr.substr(0, 21) + "~";
                    drawText(px + 286.0f * s, rowY + 7.0f * s, 1.02f * s, addrStr, 0.72f, 0.86f, 0.96f);
                    drawText(px + 492.0f * s, rowY + 7.0f * s, 1.02f * s, mapShortName(sv.mapId), 0.96f, 0.86f, 0.45f);

                    char plBuf[24];
                    std::snprintf(plBuf, sizeof(plBuf), "%d / %d", sv.playerCount, sv.maxPlayers);
                    drawText(px + 710.0f * s, rowY + 7.0f * s, 1.04f * s, plBuf, 0.38f, 1.0f, 0.68f);

                    char pingBuf[24];
                    std::snprintf(pingBuf, sizeof(pingBuf), "%dms", sv.pingMs);
                    Vec3 pCol = (sv.pingMs < 60)  ? Vec3{0.32f, 1.0f, 0.55f}
                              : (sv.pingMs < 130) ? Vec3{1.0f, 0.85f, 0.25f}
                                                  : Vec3{1.0f, 0.35f, 0.25f};
                    drawTextRight(px + panelW - 22.0f * s, rowY + 7.0f * s, 1.04f * s, pingBuf, pCol.x, pCol.y, pCol.z);
                    rowY += 27.0f * s;
                }
            }
        }

        // Live Net Status Bar + Clickable Back Button!
        float stY = hf - 78.0f * s;
        drawRect(px, stY, panelW, 24.0f * s, 0.04f, 0.06f, 0.11f, 0.92f);
        drawRectOutline(px, stY, panelW, 24.0f * s, 1.2f * s, 0.24f, 0.84f, 1.0f, 0.75f);
        std::string statusTxt = gs.netStatusMsg.empty()
                              ? "STATUS: READY  //  HOST OR JOIN ANY LAN / PLAYIT.GG ARENA"
                              : ("STATUS: " + gs.netStatusMsg);
        drawText(px + 12.0f * s, stY + 7.0f * s, 1.02f * s, statusTxt, 0.78f, 0.96f, 1.0f);

        float backW = 240.0f * s;
        float backH = 36.0f * s;
        drawButton(cx - backW * 0.5f, hf - backH - 10.0f * s, backW, backH, UIA_BACK_TITLE,
                   "[ESC] BACK TO TITLE", 1.26f * s,
                   {0.08f, 0.14f, 0.22f}, {0.26f, 0.90f, 1.0f}, {0.82f, 0.96f, 1.0f}, false);
    }

    // ------------------------------------------------------------------------
    // Multiplayer Lobby: host picks map / mode / bots and waits for players; clients see it live
    // ------------------------------------------------------------------------

    void renderLobbyOverlay(const GameState& gs, int W, int H, float t) {
        const float s = uiScale(W, H);
        const float wf = static_cast<float>(W);
        const float hf = static_cast<float>(H);
        const float cx = wf * 0.5f;
        const bool isHost = (gs.netRole == NetRole::Host);

        drawRect(0.0f, 0.0f, wf, hf, 0.02f, 0.02f, 0.06f, 0.84f);
        if (gs.netHelpPage >= 0) { renderNetHelp(gs, W, H); return; }
        drawButton(wf - 150.0f * s, 10.0f * s, 138.0f * s, 30.0f * s, UIA_HELP_OPEN, "[F1] HELP", 1.15f * s,
                   {0.26f, 0.18f, 0.04f}, {1.0f, 0.84f, 0.22f}, {1.0f, 0.94f, 0.38f}, false);

        std::string title = isHost ? "HOST LOBBY" : "GAME LOBBY";
        drawTextCentered(cx, 12.0f * s, 2.8f * s, title, 0.30f, 0.94f, 1.0f);
        std::string sname = gs.lobbyServerName.empty() ? gs.serverNameInput : gs.lobbyServerName;
        drawTextCentered(cx, 44.0f * s, 1.35f * s, sname, 1.0f, 0.88f, 0.30f);
        drawRect(cx - 320.0f * s, 66.0f * s, 640.0f * s, 2.0f * s, 0.24f, 0.86f, 1.0f, 0.85f);

        const float panelW = std::min(wf - 40.0f * s, 960.0f * s);
        const float px = cx - panelW * 0.5f;
        const float topY = 78.0f * s;
        const float gap = 12.0f * s;
        const float leftW = panelW * 0.56f;
        const float rightW = panelW - leftW - gap;
        const float rx0 = px + leftW + gap;

        // ---- LEFT: MATCH SETTINGS ----
        float setH = 270.0f * s;
        drawRect(px, topY, leftW, setH, 0.04f, 0.05f, 0.10f, 0.93f);
        drawRectOutline(px, topY, leftW, setH, 2.0f * s, 1.0f, 0.84f, 0.24f, 0.86f);
        drawText(px + 14.0f * s, topY + 10.0f * s, 1.30f * s,
                 gs.lobbyOptsPage == 1 ? "MORE OPTIONS" : (isHost ? "MATCH SETTINGS" : "MATCH SETTINGS (HOST CHOOSES)"),
                 1.0f, 0.86f, 0.24f);
        {
            float pbW = 150.0f * s;
            drawButton(px + leftW - pbW - 10.0f * s, topY + 6.0f * s, pbW, 24.0f * s, UIA_LOBBY_OPTS_PAGE,
                       gs.lobbyOptsPage == 1 ? "< BASIC" : "MORE OPTIONS >", 1.02f * s,
                       {0.20f, 0.14f, 0.04f}, {1.0f, 0.84f, 0.22f}, {1.0f, 0.94f, 0.50f}, false);
        }

        const float lblX = px + 16.0f * s;
        const float ctlX = px + 132.0f * s;
        const float ctlW = leftW - 148.0f * s;
        const float rowH = 30.0f * s;
        float y = topY + 40.0f * s;
        const Vec3 bg{0.07f, 0.10f, 0.17f}, bd{0.35f, 0.80f, 0.98f}, tx{0.96f, 0.99f, 1.0f};

        auto valueBox = [&](float yy, const std::string& txt, int action, Vec3 b, Vec3 c) {
            if (isHost && action != 0) {
                drawButton(ctlX, yy, ctlW, rowH, action, txt, 1.12f * s, b * 0.30f, c, tx, false);
            } else {
                drawRect(ctlX, yy, ctlW, rowH, b.x * 0.2f, b.y * 0.2f, b.z * 0.2f, 0.9f);
                drawRectOutline(ctlX, yy, ctlW, rowH, 1.2f * s, c.x, c.y, c.z, 0.55f);
                drawTextCentered(ctlX + ctlW * 0.5f, yy + 9.0f * s, 1.10f * s, txt, tx.x, tx.y, tx.z);
            }
        };

        if (gs.lobbyOptsPage == 1) {
            const float rowStep = rowH + 6.0f * s;
            auto optRow = [&](const char* label, const std::string& value, int action) {
                drawText(lblX, y + 9.0f * s, 1.12f * s, label, 0.74f, 0.84f, 0.96f);
                valueBox(y, value, action, bg, bd);
                y += rowStep;
            };
            optRow("WEAPONS", weaponSetName(gs.weaponSet), UIA_LOBBY_WEAPONS);
            optRow("TIME", gs.timeLimitMin == 0 ? std::string("NO TIME LIMIT")
                                                : (std::to_string(gs.timeLimitMin) + " MINUTES"), UIA_LOBBY_TIME);
            optRow("REGEN", gs.optRegen ? "HEALTH REGEN ON" : "HEALTH REGEN OFF", UIA_LOBBY_REGEN);
            optRow("POWER-UPS", gs.optPowerups ? "QUAD + MEGA ON" : "NO POWER-UPS", UIA_LOBBY_POWERUPS);
            optRow("PLAYERS", "MAX " + std::to_string(gs.maxPlayers) + " PLAYERS", UIA_LOBBY_MAXP);
            if (isHost) {
                std::string pw = gs.matchPassword.empty() ? std::string("NONE (CLICK TO SET)")
                                                          : std::string(gs.matchPassword.size(), '*');
                if (gs.editingText && std::fmod(t * 2.2f, 1.0f) < 0.55f) pw += "_";
                optRow("PASSWORD", pw, UIA_LOBBY_PASSWORD);
            } else {
                optRow("PASSWORD", gs.hostHasPassword ? "YES" : "NONE", 0);
            }
        } else {
        // MAP  [<] name [>]
        drawText(lblX, y + 9.0f * s, 1.12f * s, "MAP", 0.74f, 0.84f, 0.96f);
        if (gs.battleMode == BattleMode::ArenaTour) {
            std::string tl = "ALL 5 MAPS (NOW " + std::string(mapDisplayName(gs.selectedMap)) + ")";
            valueBox(y, gs.tourRound > 0 ? tl : std::string("ARENA TOUR: ALL 5 MAIN MAPS"), 0, bg, bd);
        } else if (isHost) {
            float arrowW = 34.0f * s;
            drawButton(ctlX, y, arrowW, rowH, UIA_LOBBY_MAP_PREV, "<", 1.3f * s, bg, bd, tx, false);
            drawButton(ctlX + ctlW - arrowW, y, arrowW, rowH, UIA_LOBBY_MAP_NEXT, ">", 1.3f * s, bg, bd, tx, false);
            drawRect(ctlX + arrowW + 4.0f * s, y, ctlW - 2.0f * arrowW - 8.0f * s, rowH, 0.05f, 0.07f, 0.12f, 0.9f);
            drawTextCentered(ctlX + ctlW * 0.5f, y + 9.0f * s, 1.12f * s, mapDisplayName(gs.selectedMap), 1.0f, 0.92f, 0.45f);
        } else {
            valueBox(y, mapDisplayName(gs.selectedMap), 0, bg, bd);
        }
        y += rowH + 8.0f * s;

        drawText(lblX, y + 9.0f * s, 1.12f * s, "MODE", 0.74f, 0.84f, 0.96f);
        valueBox(y, std::string(battleModeName(gs.battleMode)) + "", UIA_LOBBY_MODE, bg, bd);
        y += rowH + 8.0f * s;

        drawText(lblX, y + 9.0f * s, 1.12f * s, "BOTS", 0.74f, 0.84f, 0.96f);
        if (isHost) {
            float arrowW = 34.0f * s;
            drawButton(ctlX, y, arrowW, rowH, UIA_LOBBY_BOTS_DEC, "-", 1.3f * s, bg, bd, tx, false);
            drawButton(ctlX + ctlW - arrowW, y, arrowW, rowH, UIA_LOBBY_BOTS_INC, "+", 1.3f * s, bg, bd, tx, false);
            drawRect(ctlX + arrowW + 4.0f * s, y, ctlW - 2.0f * arrowW - 8.0f * s, rowH, 0.05f, 0.07f, 0.12f, 0.9f);
            std::string bt = gs.botCount == 0 ? "NO BOTS" : (std::to_string(gs.botCount) + (gs.botCount == 1 ? " BOT" : " BOTS"));
            drawTextCentered(ctlX + ctlW * 0.5f, y + 9.0f * s, 1.12f * s, bt, 0.62f, 1.0f, 0.78f);
        } else {
            int nb = 0;
            for (const auto& b : gs.bots) if (b.isBot) ++nb;
            valueBox(y, nb == 0 ? "NO BOTS" : (std::to_string(nb) + (nb == 1 ? " BOT" : " BOTS")), 0, bg, bd);
        }
        y += rowH + 8.0f * s;

        if (isHost) {
            static const char* diffN[7] = {"PRACTICE", "ROOKIE", "RECRUIT", "REGULAR", "DUELIST", "VETERAN", "NIGHTMARE"};
            drawText(lblX, y + 9.0f * s, 1.12f * s, "SKILL", 0.74f, 0.84f, 0.96f);
            valueBox(y, std::string(diffN[std::clamp(static_cast<int>(gs.difficulty), 0, 6)]) + "", UIA_LOBBY_DIFF, bg, bd);
            y += rowH + 8.0f * s;
        }

        drawText(lblX, y + 9.0f * s, 1.12f * s, "SCORE", 0.74f, 0.84f, 0.96f);
        {
            std::string lim = isCtfMode(gs.battleMode)
                            ? ("FIRST TO " + std::to_string(gs.ctfCaptureLimit) + " CAPTURES")
                            : (gs.battleMode == BattleMode::ArenaTour)
                            ? (std::to_string(TOUR_FRAG_LIMIT) + " FRAGS PER MAP, POINTS ADD UP")
                            : (gs.battleMode == BattleMode::GunGame)
                            ? "CLIMB ALL 12 WEAPONS TO KATANA"
                            : (gs.battleMode == BattleMode::LastManStanding)
                            ? (std::to_string(LMS_START_LIVES) + " LIVES - LAST SURVIVOR WINS")
                            : (gs.battleMode == BattleMode::HeadshotsOnly)
                            ? ("FIRST TO " + std::to_string(gs.fragLimit) + " HEADSHOTS")
                            : ("FIRST TO " + std::to_string(gs.fragLimit) + " FRAGS");
            valueBox(y, lim + "", UIA_LOBBY_LIMIT, bg, bd);
        }
        y += rowH + 8.0f * s;

        drawText(lblX, y + 9.0f * s, 1.12f * s, "MUTATOR", 0.74f, 0.84f, 0.96f);
        valueBox(y, std::string(mutatorModeName(gs.mutatorMode)) + "", UIA_LOBBY_MUTATOR,
                 {0.8f, 0.4f, 1.0f}, {0.82f, 0.45f, 1.0f});
        } // basic page

        // ---- RIGHT: PLAYER LIST ----
        {
            float h = setH;
            drawRect(rx0, topY, rightW, h, 0.04f, 0.05f, 0.10f, 0.93f);
            drawRectOutline(rx0, topY, rightW, h, 2.0f * s, 0.32f, 1.0f, 0.68f, 0.80f);

            struct Row { std::string name; std::string tag; Vec3 col; };
            std::vector<Row> rows;
            auto teamCol = [&](int team, Vec3 fallback) {
                if (!isTeamMode(gs.battleMode)) return fallback;
                return team == 1 ? Vec3{1.0f, 0.45f, 0.40f} : team == 2 ? Vec3{0.45f, 0.65f, 1.0f} : fallback;
            };
            std::string myName = gs.player.name.empty() ? "PLAYER" : gs.player.name;
            std::string myTag = gs.player.isSpectator ? (isHost ? "HOST [SPEC]" : "YOU [SPEC]")
                              : (isHost ? "HOST (YOU)" : "YOU");
            rows.push_back({myName, myTag, gs.player.isSpectator ? Vec3{0.58f, 0.86f, 1.0f} : teamCol(gs.player.team, {0.45f, 1.0f, 0.70f})});
            int humans = 1;
            for (const auto& b : gs.bots) {
                if (b.id == gs.player.id) continue;
                if (b.isBot) continue;
                ++humans;
                std::string tag = (b.id == 0 && !isHost) ? "HOST" : "PLAYER";
                rows.push_back({b.name, tag, teamCol(b.team, {0.45f, 0.90f, 1.0f})});
            }
            int bots = 0;
            for (const auto& b : gs.bots) {
                if (!b.isBot) continue;
                ++bots;
                rows.push_back({b.name, "BOT", teamCol(b.team, {0.62f, 0.66f, 0.74f})});
            }
            char hdr[64];
            std::snprintf(hdr, sizeof(hdr), "PLAYERS: %d + %d BOTS", humans, bots);
            drawText(rx0 + 14.0f * s, topY + 10.0f * s, 1.20f * s, hdr, 0.35f, 1.0f, 0.68f);

            float ry = topY + 38.0f * s;
            int maxRows = std::max(1, static_cast<int>((h - 48.0f * s) / (26.0f * s)));
            for (int i = 0; i < static_cast<int>(rows.size()) && i < maxRows; ++i) {
                drawRect(rx0 + 10.0f * s, ry, rightW - 20.0f * s, 23.0f * s, 0.07f, 0.09f, 0.15f, 0.92f);
                drawRect(rx0 + 10.0f * s, ry, 4.0f * s, 23.0f * s, rows[i].col.x, rows[i].col.y, rows[i].col.z, 0.95f);
                drawText(rx0 + 22.0f * s, ry + 7.0f * s, 1.05f * s, rows[i].name.substr(0, 16), rows[i].col.x, rows[i].col.y, rows[i].col.z);
                drawTextRight(rx0 + rightW - 18.0f * s, ry + 7.0f * s, 0.98f * s, rows[i].tag, 0.72f, 0.82f, 0.92f);
                ry += 26.0f * s;
            }
            if (isHost && humans == 1) {
                float pulse = 0.55f + 0.45f * std::sin(t * 3.5f);
                drawTextCentered(rx0 + rightW * 0.5f, topY + h - 22.0f * s, 1.0f * s,
                                 "WAITING FOR PLAYERS TO JOIN...", 0.55f, 0.88f, 0.98f, pulse);
            }
        }

        // ---- JOIN INFO (host) / CONNECTION INFO (client) ----
        float infoY = topY + setH + gap;
        float infoH = 128.0f * s;
        drawRect(px, infoY, panelW, infoH, 0.04f, 0.05f, 0.10f, 0.93f);
        drawRectOutline(px, infoY, panelW, infoH, 1.8f * s, 0.28f, 0.92f, 1.0f, 0.85f);
        if (isHost) {
            drawText(px + 14.0f * s, infoY + 9.0f * s, 1.25f * s, "INVITE: [C] COPY CODE, SEND IT, [F] PASTE THEIR REPLY", 0.30f, 0.95f, 1.0f);
            std::string addr = gs.lobbyAddrText.empty() ? "(no network found - connect to Wi-Fi/LAN)" : gs.lobbyAddrText;
            drawText(px + 14.0f * s, infoY + 32.0f * s, 1.55f * s, addr, 1.0f, 0.92f, 0.35f);
            drawText(px + 14.0f * s, infoY + 62.0f * s, 0.88f * s,
                     "SAME WI-FI: THE GAME APPEARS IN FRIENDS' SERVER LIST.", 0.72f, 0.84f, 0.95f);
            drawText(px + 14.0f * s, infoY + 78.0f * s, 0.88f * s,
                     "BLOCKED? WIN: allow_firewall_windows.bat  LINUX: ./open_firewall_linux.sh", 1.0f, 0.78f, 0.45f);
            bool pActive = gs.playitRunning;
            std::string pl = !gs.playitInviteAddr.empty() ? ("INTERNET INVITE: " + gs.playitInviteAddr)
                           : (pActive ? "PLAYIT: STARTING..." : "INTERNET: RADMIN/HAMACHI/TAILSCALE IP OR PLAYIT");
            drawText(px + 14.0f * s, infoY + 96.0f * s, 0.88f * s, pl, 0.45f, 1.0f, 0.72f);
            float bw = 170.0f * s;
            drawButton(px + panelW - bw - 12.0f * s, infoY + 8.0f * s, bw, 28.0f * s, UIA_SRV_COPY_INVITE, "[C] COPY CODE", 0.95f * s,
                       {0.10f, 0.18f, 0.24f}, {0.32f, 0.96f, 1.0f}, {0.72f, 1.0f, 1.0f}, false);
            drawButton(px + panelW - bw - 12.0f * s, infoY + 42.0f * s, bw, 28.0f * s, UIA_SRV_PLAYIT_TOGGLE,
                       pActive ? "[P] PLAYIT: STOP" : "[P] PLAYIT TUNNEL", 0.95f * s,
                       pActive ? Vec3{0.06f, 0.28f, 0.16f} : Vec3{0.08f, 0.14f, 0.22f},
                       pActive ? Vec3{0.24f, 1.0f, 0.58f} : Vec3{0.28f, 0.88f, 1.0f}, {0.9f, 1.0f, 1.0f}, pActive);
            drawButton(px + panelW - bw - 12.0f * s, infoY + 76.0f * s, bw, 28.0f * s, UIA_SRV_FRIEND_CODE, "[F] PASTE REPLY", 0.95f * s,
                       {0.08f, 0.26f, 0.18f}, {0.32f, 1.0f, 0.64f}, {0.58f, 1.0f, 0.78f}, false);
        } else {
            drawText(px + 14.0f * s, infoY + 9.0f * s, 1.25f * s, "CONNECTED", 0.30f, 0.95f, 0.60f);
            drawText(px + 14.0f * s, infoY + 40.0f * s, 1.3f * s, "THE HOST CONTROLS THE MAP, MODE AND BOTS.", 0.85f, 0.92f, 1.0f);
            char pg[64];
            std::snprintf(pg, sizeof(pg), "PING: %d MS", gs.currentPingMs);
            drawText(px + 14.0f * s, infoY + 70.0f * s, 1.15f * s, pg, 0.55f, 1.0f, 0.75f);
        }

        // ---- FOOTER (LEAVE + SPECTATE TOGGLE + START MATCH) ----
        float btnH = 44.0f * s;
        float btnY = hf - btnH - 12.0f * s;
        float leaveW = 200.0f * s;
        float specW  = 210.0f * s;
        drawButton(px, btnY, leaveW, btnH, UIA_LOBBY_LEAVE, "[ESC] LEAVE LOBBY", 1.15f * s,
                   {0.20f, 0.08f, 0.10f}, {1.0f, 0.38f, 0.38f}, {1.0f, 0.88f, 0.88f}, false);
        drawButton(px + leaveW + 10.0f * s, btnY, specW, btnH, UIA_LOBBY_SPECTATE,
                   gs.player.isSpectator ? "SPECTATE: ON" : "SPECTATE: OFF", 1.15f * s,
                   gs.player.isSpectator ? Vec3{0.08f, 0.24f, 0.34f} : Vec3{0.08f, 0.10f, 0.16f},
                   gs.player.isSpectator ? Vec3{0.32f, 0.94f, 1.00f} : Vec3{0.42f, 0.56f, 0.72f},
                   gs.player.isSpectator ? Vec3{0.68f, 1.00f, 1.00f} : Vec3{0.78f, 0.86f, 0.94f},
                   gs.player.isSpectator);
        float rightStart = px + leaveW + specW + 20.0f * s;
        float rightAvail = px + panelW - rightStart;
        if (isHost) {
            drawButton(rightStart, btnY, rightAvail, btnH, UIA_LOBBY_START, "[ENTER] START MATCH", 1.55f * s,
                       {0.05f, 0.30f, 0.14f}, {0.32f, 1.0f, 0.55f}, {0.85f, 1.0f, 0.90f}, true);
        } else {
            float pulse = 0.6f + 0.4f * std::sin(t * 3.0f);
            drawTextCentered(rightStart + rightAvail * 0.5f, btnY + 14.0f * s, 1.32f * s,
                             "WAITING FOR HOST TO START...", 0.55f, 0.90f, 1.0f, pulse);
        }
        if (!gs.netStatusMsg.empty()) {
            drawTextCentered(cx, btnY - 16.0f * s, 0.95f * s, "STATUS: " + gs.netStatusMsg, 0.62f, 0.86f, 0.96f);
        }
        // Lobby chat (press T)
        float chatBottom = btnY - 24.0f * s;
        float chatTop = infoY + infoH + 8.0f * s;
        if (chatBottom - chatTop > 40.0f * s) {
            renderChatBox(gs, px, chatBottom, panelW, s, t);
            if (!gs.chatOpen && gs.chat.empty()) {
                drawText(px + 4.0f * s, chatBottom - 16.0f * s, 0.95f * s, "PRESS T TO CHAT", 0.55f, 0.65f, 0.78f);
            }
        }
    }

    // ------------------------------------------------------------------------
    // Title Screen, Pause Menu & Match Over Overlay (V4 Clickable PS2 Edition!)
    // ------------------------------------------------------------------------

    void renderTitleOverlay(const GameState& gs, int W, int H, float t) {
        const float s = uiScale(W, H);
        const float wf = static_cast<float>(W);
        const float hf = static_cast<float>(H);
        const float cx = wf * 0.5f;

        drawRect(0, 0, wf, hf * 0.19f, 0.02f, 0.02f, 0.06f, 0.68f);
        drawRect(0, hf * 0.36f, wf, hf * 0.64f, 0.02f, 0.02f, 0.06f, 0.76f);

        // Top-Right Clickable Player Level / Rank Badge!
        {
            const int lv = std::max(1, gs.profileStats.level);
            const int xpNeed = std::max(1, xpNeededForLevel(lv));
            const float xpF = clampf(static_cast<float>(gs.profileStats.xp) / static_cast<float>(xpNeed), 0.0f, 1.0f);
            float bw = 228.0f * s;
            float bh = 54.0f * s;
            float bx = wf - bw - 16.0f * s;
            float by = 12.0f * s;
            Vec3 pc = gs.playerProfile.armorColor();
            bool hov = registerButtonHit(bx, by, bw, bh, UIA_OPEN_PROFILE);
            drawRect(bx, by, bw, bh, hov ? 0.10f : 0.04f, hov ? 0.14f : 0.05f, hov ? 0.22f : 0.10f, 0.92f);
            drawRectOutline(bx, by, bw, bh, (hov ? 2.2f : 1.6f) * s, pc.x, pc.y, pc.z, hov ? 1.0f : 0.85f);

            std::string callsign = gs.playerProfile.callsign.empty() ? "PLAYER" : gs.playerProfile.callsign.substr(0, 12);
            int eqB = std::clamp(gs.playerProfile.badgeId, 0, BADGE_COUNT - 1);
            if (eqB > 0) callsign = std::string(BADGE_TAGS[eqB]) + " " + callsign.substr(0, 9);
            char lvTag[48];
            std::snprintf(lvTag, sizeof(lvTag), "LV %d", lv);
            drawText(bx + 10.0f * s, by + 8.0f * s, 1.22f * s, callsign, pc.x, pc.y, pc.z);
            drawTextRight(bx + bw - 10.0f * s, by + 8.0f * s, 1.22f * s, lvTag, 1.0f, 0.88f, 0.26f);
            drawText(bx + 10.0f * s, by + 24.0f * s, 0.92f * s, rankTitleForLevel(lv), 0.78f, 0.88f, 0.98f);

            drawRect(bx + 10.0f * s, by + 39.0f * s, bw - 20.0f * s, 7.0f * s, 0.08f, 0.10f, 0.16f, 0.95f);
            drawRect(bx + 10.0f * s, by + 39.0f * s, (bw - 20.0f * s) * xpF, 7.0f * s, 0.24f, 0.92f, 1.0f, 0.95f);
        }

        // Stylized PS2 Arena Logo Banner
        float titleY = 16.0f * s;
        drawTextCentered(cx + 4.0f * s, titleY + 4.0f * s, 5.2f * s, "RIFTFRAG '99", 0.95f, 0.24f, 0.12f, 0.95f);
        drawTextCentered(cx, titleY, 5.2f * s, "RIFTFRAG '99", 1.0f, 0.92f, 0.35f, 1.0f);

        drawRect(cx - 320.0f * s, titleY + 47.0f * s, 640.0f * s, 3.0f * s, 0.20f, 0.90f, 1.0f, 0.92f);
        drawTextCentered(cx, titleY + 56.0f * s, 1.28f * s,
                         "PS2 ARENA FPS  //  9 MAPS  //  12 WEAPONS  //  8 MODES  //  ONLINE",
                         0.72f, 0.94f, 1.0f);

        // Generously Spaced V4 Clickable Setup Selection Card
        float cardW = std::min(wf - 36.0f * s, 880.0f * s);
        float cardH = 290.0f * s;
        float cardX = cx - cardW * 0.5f;
        float cardY = hf - cardH - 104.0f * s;
        drawRect(cardX, cardY, cardW, cardH, 0.04f, 0.04f, 0.09f, 0.92f);
        drawRectOutline(cardX, cardY, cardW, cardH, 2.2f * s, 0.24f, 0.85f, 1.0f, 0.88f);

        float rx = cardX + 20.0f * s;
        float rowY = cardY + 14.0f * s;

        // ROW 1: CLICKABLE MAP SELECTOR (< / MAP / >) across ALL 7 ARENAS!
        {
            drawText(rx, rowY + 8.0f * s, 1.22f * s, "ARENA [M]:", 0.74f, 0.84f, 0.96f);
            float navX = cardX + 150.0f * s;
            float navW = cardW - 170.0f * s;
            float arrW = 46.0f * s;
            float h = 30.0f * s;

            drawButton(navX, rowY, arrW, h, UIA_MAP_PREV, "<", 1.65f * s,
                       {0.08f, 0.13f, 0.22f}, {0.28f, 0.92f, 1.0f}, {0.92f, 0.98f, 1.0f});

            float midX = navX + arrW + 8.0f * s;
            float midW = navW - (arrW + 8.0f * s) * 2.0f;
            bool isCtf = (gs.selectedMap == MapId::TwinBastions || gs.selectedMap == MapId::ReactorRiftCTF);
            Vec3 mCol = isCtf ? Vec3{1.0f, 0.45f, 0.30f} : Vec3{0.26f, 0.94f, 1.0f};
            char mapTitle[96];
            if (gs.battleMode == BattleMode::ArenaTour) {
                std::snprintf(mapTitle, sizeof(mapTitle), "ARENA TOUR: ALL %d MAIN MAPS IN A ROW", TOUR_ROUNDS);
            } else {
                std::snprintf(mapTitle, sizeof(mapTitle), "(%d/%d)  %s",
                              static_cast<int>(gs.selectedMap) + 1, static_cast<int>(MapId::COUNT),
                              mapDisplayName(gs.selectedMap));
            }
            drawButton(midX, rowY, midW, h, UIA_MAP_NEXT, mapTitle, 1.30f * s,
                       mCol * 0.16f, mCol, {1.0f, 0.98f, 0.86f}, true);

            drawButton(navX + navW - arrW, rowY, arrW, h, UIA_MAP_NEXT, ">", 1.65f * s,
                       {0.08f, 0.13f, 0.22f}, {0.28f, 0.92f, 1.0f}, {0.92f, 0.98f, 1.0f});
        }

        // ROW 2: CLICKABLE BOTS [B] & MODE [G] (FFA / 1 VS BOTS / CAPTURE THE FLAG!)
        rowY += 40.0f * s;
        {
            drawText(rx, rowY + 8.0f * s, 1.20f * s, "BOTS [B]:", 0.74f, 0.84f, 0.96f);
            std::string botLbl = (gs.botCount == 0) ? "0 BOTS (SOLO)"
                               : (gs.botCount == 1) ? "1 BOT (1V1 DUEL)"
                                                    : (std::to_string(gs.botCount) + " BOTS");
            drawButton(cardX + 150.0f * s, rowY, 210.0f * s, 30.0f * s, UIA_BOTS_CYCLE, botLbl, 1.18f * s,
                       {0.22f, 0.08f, 0.14f}, {1.0f, 0.38f, 0.52f}, {1.0f, 0.90f, 0.94f}, true);

            drawText(cardX + 392.0f * s, rowY + 8.0f * s, 1.20f * s, "MODE [G]:", 0.74f, 0.84f, 0.96f);
            Vec3 modeCol = (gs.battleMode == BattleMode::CaptureTheFlag) ? Vec3{1.0f, 0.36f, 0.28f}
                         : (gs.battleMode == BattleMode::VsTeamBots)     ? Vec3{1.0f, 0.66f, 0.20f}
                                                                         : Vec3{0.28f, 1.0f, 0.68f};
            drawButton(cardX + 506.0f * s, rowY, cardW - 526.0f * s, 30.0f * s, UIA_MODE_CYCLE,
                       battleModeName(gs.battleMode), 1.22f * s,
                       modeCol * 0.20f, modeCol, lerp(modeCol, {1.0f, 1.0f, 1.0f}, 0.28f), true);
        }

        // ROW 3: CLICKABLE MUTATOR [U] + CLEAR 1-LINE MUTATOR EXPLANATION RIGHT BELOW!
        rowY += 40.0f * s;
        {
            drawText(rx, rowY + 8.0f * s, 1.20f * s, "MUTATOR [U]:", 0.74f, 0.84f, 0.96f);
            int mi = std::clamp(static_cast<int>(gs.mutatorMode), 0, static_cast<int>(MutatorMode::COUNT) - 1);
            Vec3 mc = (mi == 0) ? Vec3{0.45f, 0.84f, 0.98f}
                    : (mi == 1) ? Vec3{0.82f, 0.38f, 1.00f}
                    : (mi == 2) ? Vec3{0.25f, 0.94f, 1.00f}
                    : (mi == 3) ? Vec3{1.00f, 0.28f, 0.82f}
                    : (mi == 4) ? Vec3{1.00f, 0.80f, 0.18f}
                                : Vec3{1.00f, 0.26f, 0.30f};
            std::string mutLbl = std::string(mutatorModeName(gs.mutatorMode)) + "   [CLICK TO CYCLE]";
            drawButton(cardX + 150.0f * s, rowY, cardW - 170.0f * s, 28.0f * s, UIA_MUTATOR_CYCLE,
                       mutLbl, 1.15f * s, mc * 0.20f, mc, {1.0f, 0.98f, 0.92f}, true);

            // Clear 1-Line Mutator Explanation right below!
            rowY += 34.0f * s;
            drawRect(cardX + 150.0f * s, rowY, cardW - 170.0f * s, 22.0f * s, mc.x * 0.10f, mc.y * 0.10f, mc.z * 0.10f, 0.86f);
            drawTextCentered(cardX + 150.0f * s + (cardW - 170.0f * s) * 0.5f, rowY + 6.0f * s, 1.00f * s,
                             mutatorModeDesc(gs.mutatorMode), lerp(mc, {1.0f, 1.0f, 1.0f}, 0.38f).x,
                             lerp(mc, {1.0f, 1.0f, 1.0f}, 0.38f).y, lerp(mc, {1.0f, 1.0f, 1.0f}, 0.38f).z);
        }

        // ROW 4: CLICKABLE DIFFICULTY [1-3] & FRAG/CAP LIMIT [4-6]!
        rowY += 34.0f * s;
        {
            drawText(rx, rowY + 7.0f * s, 1.16f * s, "SKILL [1/3]:", 0.74f, 0.84f, 0.96f);
            {
                int di = static_cast<int>(gs.difficulty);
                float t01 = static_cast<float>(di) / 6.0f;
                Vec3 dc = lerp(Vec3{0.35f, 1.0f, 0.55f}, Vec3{1.0f, 0.30f, 0.25f}, t01);
                float ax = cardX + 150.0f * s;
                float aw = 30.0f * s;
                float lw = 3.0f * 104.0f * s + 12.0f * s - 2.0f * (aw + 6.0f * s);
                drawButton(ax, rowY, aw, 28.0f * s, UIA_DIFF_0, "<", 1.2f * s, {0.08f, 0.09f, 0.15f}, dc, {1.0f, 1.0f, 1.0f});
                char dl[48];
                std::snprintf(dl, sizeof(dl), "%s  (%d/7)", difficultyName(gs.difficulty), di + 1);
                drawButton(ax + aw + 6.0f * s, rowY, lw, 28.0f * s, UIA_DIFF_1, dl, 1.02f * s, dc * 0.22f, dc, {1.0f, 0.98f, 0.92f}, true);
                drawButton(ax + aw + 6.0f * s + lw + 6.0f * s, rowY, aw, 28.0f * s, UIA_DIFF_2, ">", 1.2f * s, {0.08f, 0.09f, 0.15f}, dc, {1.0f, 1.0f, 1.0f});
            }

            const bool isCtf = isCtfMode(gs.battleMode);
            if (gs.battleMode == BattleMode::ArenaTour) {
                char tb[64];
                std::snprintf(tb, sizeof(tb), "%d FRAGS PER MAP, POINTS ADD UP", TOUR_FRAG_LIMIT);
                drawText(cardX + 492.0f * s, rowY + 7.0f * s, 1.05f * s, tb, 0.55f, 0.95f, 1.0f);
            } else if (gs.battleMode == BattleMode::GunGame) {
                drawText(cardX + 492.0f * s, rowY + 7.0f * s, 1.05f * s, "CLIMB ALL 12 WEAPONS TO WIN", 1.0f, 0.88f, 0.34f);
            } else if (gs.battleMode == BattleMode::LastManStanding) {
                char tb[64];
                std::snprintf(tb, sizeof(tb), "%d LIVES - LAST SURVIVOR WINS", LMS_START_LIVES);
                drawText(cardX + 492.0f * s, rowY + 7.0f * s, 1.05f * s, tb, 0.35f, 1.0f, 0.65f);
            } else {
            drawText(cardX + 492.0f * s, rowY + 7.0f * s, 1.16f * s, isCtf ? "CAPS [4-6]:" : "FRAGS [4-6]:", 0.74f, 0.84f, 0.96f);
            const int limits[3] = {5, 10, 15};
            const int capLimits[3] = {3, 5, 7};
            const char* fragLbls[3] = {"4: 5", "5:10", "6:15"};
            const char* capLbls[3]  = {"4: 3", "5: 5", "6: 7"};
            const int limActs[3] = {UIA_LIMIT_5, UIA_LIMIT_10, UIA_LIMIT_15};
            for (int i = 0; i < 3; ++i) {
                bool sel = isCtf ? (gs.ctfCaptureLimit == capLimits[i]) : (gs.fragLimit == limits[i]);
                float pw = 76.0f * s;
                float gap = 6.0f * s;
                float dx = cardX + 618.0f * s + i * (pw + gap);
                drawButton(dx, rowY, pw, 28.0f * s, limActs[i], isCtf ? capLbls[i] : fragLbls[i], 1.06f * s,
                           sel ? Vec3{0.08f, 0.24f, 0.34f} : Vec3{0.08f, 0.09f, 0.15f},
                           sel ? Vec3{0.26f, 0.95f, 1.0f}  : Vec3{0.34f, 0.42f, 0.54f},
                           sel ? Vec3{0.55f, 1.0f, 1.0f}   : Vec3{0.68f, 0.74f, 0.84f}, sel);
            }
            }
        }

        // Divider + Controls & Update Status Strip inside card
        float divY = rowY + 38.0f * s;
        drawRect(cardX + 18.0f * s, divY, cardW - 36.0f * s, 1.5f * s, 0.22f, 0.72f, 0.92f, 0.45f);

        drawTextCentered(cx, divY + 10.0f * s, 1.04f * s,
                         "WASD Move  |  SPACE Bhop/Wall-Kick  |  RMB Zoom  |  CTRL Slide  |  SHIFT Dash  |  E Active  |  V Taunt",
                         0.88f, 0.92f, 0.98f);

        if (!gs.updateStatusMsg.empty()) {
            drawTextCentered(cx, divY + 30.0f * s, 1.06f * s, gs.updateStatusMsg, 0.42f, 1.0f, 0.72f);
        } else {
            Vec3 pc = gs.playerProfile.armorColor();
            int chIdx = std::clamp(gs.playerProfile.chassisStyle, 0, CHASSIS_COUNT - 1);
            int auIdx = std::clamp(gs.playerProfile.auraStyle,    0, AURA_COUNT - 1);
            std::string profLine = "ACTIVE FIGHTER: " + (gs.playerProfile.callsign.empty() ? std::string("PLAYER") : gs.playerProfile.callsign)
                                 + "  [" + CHASSIS_NAMES[chIdx] + " // " + AURA_NAMES[auIdx] + "]";
            drawTextCentered(cx, divY + 30.0f * s, 1.06f * s, profLine, pc.x, pc.y, pc.z);
        }

        // ---- CLEAN CLICKABLE BOTTOM ACTION BAR: PLAY · ARMORY · PROFILE · SERVERS · OPTIONS · UPDATE · QUIT ----
        float btnY = cardY + cardH + 14.0f * s;
        float btnH = 48.0f * s;
        float gap = 8.0f * s;
        float barW = std::min(wf - 28.0f * s, 960.0f * s);
        float bx = cx - barW * 0.5f;

        // Weighted button widths summing to barW - 6*gap
        float availW = barW - gap * 6.0f;
        float wPlay = availW * 0.22f;
        float wMid  = availW * 0.135f; // Armory, Profile, Servers, Options
        float wUpd  = availW * 0.13f;
        float wQuit = availW - wPlay - wMid * 4.0f - wUpd;

        Vec3 pc = gs.playerProfile.armorColor();
        float pulse = 0.85f + 0.15f * std::sin(t * 5.5f);

        drawButton(bx, btnY, wPlay, btnH, UIA_PLAY_MATCH, "PLAY", 1.85f * s,
                   {0.26f, 0.16f, 0.03f}, Vec3{1.0f, 0.86f, 0.22f} * pulse, {1.0f, 0.96f, 0.42f}, true);
        bx += wPlay + gap;

        drawButton(bx, btnY, wMid, btnH, UIA_OPEN_CUSTOMIZE, "ARMORY", 1.24f * s,
                   pc * 0.15f, pc, lerp(pc, {1.0f, 1.0f, 1.0f}, 0.25f));
        bx += wMid + gap;

        drawButton(bx, btnY, wMid, btnH, UIA_OPEN_PROFILE, "PROFILE", 1.24f * s,
                   {0.10f, 0.10f, 0.24f}, {0.72f, 0.50f, 1.0f}, {0.88f, 0.80f, 1.0f});
        bx += wMid + gap;

        drawButton(bx, btnY, wMid, btnH, UIA_OPEN_SERVERS, "SERVERS", 1.24f * s,
                   {0.05f, 0.20f, 0.16f}, {0.28f, 1.0f, 0.70f}, {0.52f, 1.0f, 0.84f});
        bx += wMid + gap;

        drawButton(bx, btnY, wMid, btnH, UIA_OPEN_OPTIONS, "OPTIONS", 1.24f * s,
                   {0.06f, 0.16f, 0.24f}, {0.26f, 0.90f, 1.0f}, {0.68f, 0.96f, 1.0f});
        bx += wMid + gap;

        drawButton(bx, btnY, wUpd, btnH, UIA_CHECK_UPDATE, "UPDATE", 1.18f * s,
                   {0.08f, 0.14f, 0.18f}, {0.42f, 0.92f, 0.78f}, {0.72f, 0.98f, 0.90f});
        bx += wUpd + gap;

        drawButton(bx, btnY, wQuit, btnH, UIA_QUIT_GAME, "QUIT", 1.24f * s,
                   {0.22f, 0.06f, 0.08f}, {1.0f, 0.30f, 0.32f}, {1.0f, 0.72f, 0.74f});

        drawTextCentered(cx, hf - 22.0f * s, 0.98f * s,
                         "MOUSE CLICK ANY BUTTON OR USE HOTKEYS: [ENTER] PLAY  |  [C] ARMORY  |  [P] PROFILE  |  [S] SERVERS  |  [O] OPTIONS",
                         0.64f, 0.74f, 0.86f);
    }

    void renderPauseOverlay(const GameState& gs, const RenderSettings& settings, int W, int H) {
        const float s = uiScale(W, H);
        const float wf = static_cast<float>(W);
        const float hf = static_cast<float>(H);
        const float cx = wf * 0.5f;
        const float cy = hf * 0.5f;

        drawRect(0, 0, wf, hf, 0.02f, 0.02f, 0.05f, 0.74f);

        float bw = 480.0f * s;
        float bh = 424.0f * s;
        float bx = cx - bw * 0.5f;
        float by = cy - bh * 0.5f;
        drawRect(bx, by, bw, bh, 0.05f, 0.05f, 0.10f, 0.95f);
        drawRectOutline(bx, by, bw, bh, 2.5f * s, 0.22f, 0.85f, 1.0f, 0.92f);

        drawTextCentered(cx, by + 20.0f * s, 2.75f * s, gs.netRole == NetRole::Offline ? "MATCH PAUSED" : "GAME MENU", 1.0f, 0.88f, 0.25f);
        drawRect(bx + 24.0f * s, by + 54.0f * s, bw - 48.0f * s, 2.0f * s, 0.22f, 0.85f, 1.0f, 0.65f);

        float btnX = bx + 44.0f * s;
        float btnW = bw - 88.0f * s;
        float btnH = 46.0f * s;
        float btnY = by + 72.0f * s;
        float step = 58.0f * s;

        drawButton(btnX, btnY + step * 0, btnW, btnH, UIA_RESUME, "[ESC]  RESUME MATCH", 1.48f * s,
                   {0.07f, 0.24f, 0.15f}, {0.30f, 1.0f, 0.58f}, {0.55f, 1.0f, 0.75f}, true);
        drawButton(btnX, btnY + step * 1, btnW, btnH, UIA_OPEN_OPTIONS, "[O]  OPTIONS (FOV / FPS / CROSSHAIR)", 1.24f * s,
                   {0.06f, 0.18f, 0.26f}, {0.26f, 0.92f, 1.0f}, {0.72f, 0.98f, 1.0f});
        drawButton(btnX, btnY + step * 2, btnW, btnH, UIA_TOGGLE_SPECTATE,
                   gs.player.isSpectator ? "[F7]  SPECTATE MODE: ON (EXIT)" : "[F7]  SPECTATE MODE: OFF", 1.28f * s,
                   gs.player.isSpectator ? Vec3{0.08f, 0.22f, 0.34f} : Vec3{0.10f, 0.12f, 0.20f},
                   gs.player.isSpectator ? Vec3{0.32f, 0.95f, 1.0f}  : Vec3{0.46f, 0.68f, 0.88f},
                   gs.player.isSpectator ? Vec3{0.68f, 1.0f, 1.0f}   : Vec3{0.82f, 0.90f, 0.98f},
                   gs.player.isSpectator);
        const bool joined = (gs.netRole == NetRole::Client);
        if (joined) {
            drawTextCentered(cx, btnY + step * 3 + 17.0f * s, 1.10f * s, "MATCH IS STILL RUNNING (ONLY THE HOST CAN RESTART)",
                             0.64f, 0.72f, 0.82f);
        } else {
            drawButton(btnX, btnY + step * 3, btnW, btnH, UIA_RESTART_MATCH, "[R]  RESTART MATCH", 1.44f * s,
                       {0.24f, 0.18f, 0.05f}, {1.0f, 0.84f, 0.24f}, {1.0f, 0.94f, 0.45f});
        }
        drawButton(btnX, btnY + step * 4, btnW, btnH, UIA_BACK_TITLE, joined ? "[Q]  LEAVE SERVER" : "[Q]  QUIT TO TITLE", 1.44f * s,
                   {0.24f, 0.06f, 0.08f}, {1.0f, 0.32f, 0.32f}, {1.0f, 0.68f, 0.70f});

        // Quick live settings footer
        char cfgBuf[96];
        std::snprintf(cfgBuf, sizeof(cfgBuf), "FOV: %d  |  FPS: %s  |  BLOOM: %s",
                      static_cast<int>(settings.baseFovDeg + 0.5f),
                      settings.vsyncEnabled ? "VSYNC" : (gs.fpsDriverLimited ? "CAPPED BY DRIVER" : "UNLIMITED"),
                      settings.ps2Bloom ? "ON" : "OFF");
        drawTextCentered(cx, by + bh - 26.0f * s, 1.00f * s, cfgBuf, 0.64f, 0.80f, 0.94f);
    }

    void renderMatchOverOverlay(const GameState& gs, int W, int H, float t) {
        const float s = uiScale(W, H);
        const float wf = static_cast<float>(W);
        const float hf = static_cast<float>(H);
        const float cy = hf * 0.5f;

        // Soft backdrop behind results card only (leaves LEFT 3D Champion Victory Pose Spotlight bright!)
        drawRect(0, 0, wf, 54.0f * s, 0.02f, 0.02f, 0.05f, 0.55f);
        drawRect(wf * 0.32f, 0, wf * 0.68f, hf, 0.02f, 0.02f, 0.05f, 0.48f);

        Vec3 accent = gs.playerWon ? Vec3{1.0f, 0.84f, 0.18f} : Vec3{1.0f, 0.22f, 0.20f};
        if (gs.battleMode == BattleMode::ArenaTour && !gs.tourFinished) accent = {0.35f, 0.90f, 1.0f};

        // ---- LEFT PODIUM CHAMPION NAMEPLATE (beneath the live 3D Victory Pose fighter!) ----
        {
            const CharacterConfig& wc = gs.winnerConfig;
            Vec3 wCol = wc.armorColor();
            int poseIdx = std::clamp(wc.victoryPose, 0, VICTORY_POSE_COUNT - 1);
            int badgeIdx = std::clamp(wc.badgeId, 0, BADGE_COUNT - 1);
            float plateW = std::min(wf * 0.30f, 320.0f * s);
            float plateH = 74.0f * s;
            float px = wf * 0.175f - plateW * 0.5f;
            float py = hf - plateH - 26.0f * s;
            drawRect(px, py, plateW, plateH, 0.03f, 0.04f, 0.09f, 0.90f);
            drawRect(px, py, plateW, 3.0f * s, accent.x, accent.y, accent.z, 0.98f);
            drawRectOutline(px, py, plateW, plateH, 2.0f * s, accent.x, accent.y, accent.z, 0.92f);

            drawTextCentered(px + plateW * 0.5f, py + 9.0f * s, 1.02f * s, "* MATCH CHAMPION *", accent.x, accent.y, accent.z);
            std::string champName = gs.winnerName.empty() ? localCallsign(gs) : gs.winnerName;
            if (badgeIdx > 0) champName = std::string(BADGE_TAGS[badgeIdx]) + " " + champName;
            drawTextCentered(px + plateW * 0.5f, py + 26.0f * s, 1.62f * s, champName.substr(0, 18), wCol.x, wCol.y, wCol.z);
            drawTextCentered(px + plateW * 0.5f, py + 52.0f * s, 0.92f * s,
                             std::string("POSE: ") + VICTORY_POSE_NAMES[poseIdx], 0.80f, 0.90f, 0.98f);
        }

        // ---- RIGHT TWO-THIRDS: CRISP RESULTS CARD ----
        float bw = std::min(wf * 0.64f, 750.0f * s);
        float bh = std::min(hf - 40.0f * s, 500.0f * s);
        float bx = wf - bw - 22.0f * s;
        float by = cy - bh * 0.5f;
        float cx = bx + bw * 0.5f;

        drawRect(bx, by, bw, bh, 0.04f, 0.04f, 0.09f, 0.93f);
        drawRectOutline(bx, by, bw, bh, 3.0f * s, accent.x, accent.y, accent.z, 0.95f);

        const bool tour = (gs.battleMode == BattleMode::ArenaTour);
        std::string headline = gs.playerWon ? "VICTORY" : "DEFEATED";
        if (tour && !gs.tourFinished) {
            headline = "ROUND " + std::to_string(gs.tourRound + 1) + "/" + std::to_string(TOUR_ROUNDS) + " OVER";
        } else if (tour) {
            headline = gs.playerWon ? "TOUR CHAMPION!" : "TOUR OVER";
        }
        drawTextCentered(cx, by + 16.0f * s, 3.8f * s, headline, accent.x, accent.y, accent.z);

        std::string winStr;
        if (isTeamMode(gs.battleMode)) {
            char tBuf[128];
            std::snprintf(tBuf, sizeof(tBuf), "FINAL SCORE: RED %d  -  %d BLUE   //   %s",
                          gs.teamScore[0], gs.teamScore[1],
                          gs.map.name.empty() ? mapDisplayName(gs.map.id) : gs.map.name.c_str());
            winStr = tBuf;
        } else {
            winStr = "CHAMPION: " + (gs.winnerName.empty() ? localCallsign(gs) : gs.winnerName)
                   + "   //   " + (gs.map.name.empty() ? std::string(mapDisplayName(gs.map.id)) : gs.map.name);
        }
        drawTextCentered(cx, by + 62.0f * s, 1.32f * s, winStr, 0.95f, 0.96f, 1.0f);

        // XP Earned & Level Up Celebration Strip!
        const Fighter& pl = gs.player;
        if (gs.leveledUpThisMatch) {
            float lp = 0.78f + 0.22f * std::sin(t * 10.0f);
            char lvUpBuf[96];
            std::snprintf(lvUpBuf, sizeof(lvUpBuf), "* LEVEL UP! NOW LV %d (%s)  |  +%d XP EARNED! *",
                          gs.profileStats.level, rankTitleForLevel(gs.profileStats.level), pl.xpEarnedMatch);
            drawTextCentered(cx, by + 86.0f * s, 1.18f * s, lvUpBuf, 0.35f, 1.0f, 0.65f, lp);
        } else {
            char xpLine[96];
            std::snprintf(xpLine, sizeof(xpLine), "+%d XP EARNED   //   LV %d (%s)",
                          pl.xpEarnedMatch, gs.profileStats.level, rankTitleForLevel(gs.profileStats.level));
            drawTextCentered(cx, by + 86.0f * s, 1.12f * s, xpLine, 0.35f, 0.92f, 1.0f);
        }

        drawRect(bx + 24.0f * s, by + 110.0f * s, bw - 48.0f * s, 2.0f * s, accent.x, accent.y, accent.z, 0.72f);

        float leftX = bx + 24.0f * s;
        float leftW = bw * 0.48f - 28.0f * s;
        float rightX = bx + bw * 0.52f;
        float rightW = bw * 0.48f - 24.0f * s;
        float colTop = by + 124.0f * s;

        drawRect(bx + bw * 0.50f - 1.0f * s, colTop, 1.5f * s, bh - 208.0f * s, 0.25f, 0.55f, 0.75f, 0.45f);

        auto rows = buildSortedStandings(gs);
        float ry = colTop + 42.0f * s;
        if (tour) {
            drawText(leftX, colTop, 1.28f * s, gs.tourFinished ? "FINAL TOUR POINTS" : "TOUR POINTS SO FAR", 0.35f, 0.94f, 1.0f);
            drawText(leftX, colTop + 22.0f * s, 1.00f * s, "RK  FIGHTER", 0.58f, 0.68f, 0.78f);
            drawTextRight(leftX + leftW - 6.0f * s, colTop + 22.0f * s, 1.00f * s, "ROUND / TOTAL", 0.58f, 0.68f, 0.78f);
            for (size_t i = 0; i < std::min<size_t>(gs.tourPoints.size(), 7); ++i) {
                const auto& tp = gs.tourPoints[i];
                int roundPts = 0;
                for (const auto& rr : gs.tourRoundResult) if (rr.first == tp.first) roundPts = rr.second;
                bool me = (tp.first == gs.player.name);
                Vec3 c = me ? Vec3{0.35f, 1.0f, 0.65f} : (i == 0 ? Vec3{1.0f, 0.84f, 0.22f} : Vec3{0.80f, 0.86f, 0.95f});
                drawRect(leftX, ry - 3.0f * s, leftW, 28.0f * s, c.x * 0.16f, c.y * 0.16f, c.z * 0.16f, 0.88f);
                drawRectOutline(leftX, ry - 3.0f * s, leftW, 28.0f * s, (me ? 1.8f : 1.0f) * s, c.x, c.y, c.z, 0.8f);
                char rk[48];
                std::snprintf(rk, sizeof(rk), "#%zu  %s", i + 1, tp.first.substr(0, 12).c_str());
                drawText(leftX + 8.0f * s, ry + 5.0f * s, 1.20f * s, rk, c.x, c.y, c.z);
                char pts[32];
                std::snprintf(pts, sizeof(pts), "+%d  /  %d", roundPts, tp.second);
                drawTextRight(leftX + leftW - 8.0f * s, ry + 5.0f * s, 1.20f * s, pts, 1.0f, 0.96f, 0.88f);
                ry += 33.0f * s;
            }
            drawText(leftX, ry + 2.0f * s, 0.86f * s, "POINTS = FRAGS + 1ST +5 / 2ND +3 / 3RD +1", 0.58f, 0.68f, 0.78f);
            rows.clear();
        } else {
            drawText(leftX, colTop, 1.28f * s, "FINAL STANDINGS", 0.35f, 0.94f, 1.0f);
            drawText(leftX, colTop + 22.0f * s, 1.00f * s, "RK  FIGHTER", 0.58f, 0.68f, 0.78f);
            drawTextRight(leftX + leftW - 6.0f * s, colTop + 22.0f * s, 1.00f * s, "FRAGS / DEATHS", 0.58f, 0.68f, 0.78f);
        }
        for (size_t i = 0; i < std::min<size_t>(rows.size(), 6); ++i) {
            const auto& r = rows[i];
            drawRect(leftX, ry - 3.0f * s, leftW, 28.0f * s,
                     r.color.x * (r.isPlayer ? 0.24f : 0.14f),
                     r.color.y * (r.isPlayer ? 0.24f : 0.14f),
                     r.color.z * (r.isPlayer ? 0.24f : 0.14f),
                     0.88f);
            drawRectOutline(leftX, ry - 3.0f * s, leftW, 28.0f * s, (r.isPlayer ? 1.8f : 1.0f) * s,
                            r.color.x, r.color.y, r.color.z, r.isPlayer ? 0.95f : 0.65f);

            char rankBuf[48];
            std::snprintf(rankBuf, sizeof(rankBuf), "#%zu  %s", i + 1, r.name.substr(0, 12).c_str());
            drawText(leftX + 8.0f * s, ry + 5.0f * s, 1.22f * s, rankBuf,
                     r.color.x, r.color.y, r.color.z);

            char kdBuf[32];
            std::snprintf(kdBuf, sizeof(kdBuf), "%2d  /  %-2d", r.frags, r.deaths);
            drawTextRight(leftX + leftW - 8.0f * s, ry + 5.0f * s, 1.22f * s, kdBuf, 1.0f, 0.96f, 0.88f);
            ry += 33.0f * s;
        }

        drawText(rightX, colTop, 1.28f * s, "YOUR COMBAT STATS", 1.0f, 0.84f, 0.26f);

        int accPct = (pl.shotsFired > 0)
                   ? static_cast<int>(100.0f * static_cast<float>(pl.shotsHit) / static_cast<float>(pl.shotsFired) + 0.5f)
                   : 0;

        auto drawStatRow = [&](float sy, const char* label, const std::string& val, const Vec3& vc) {
            drawText(rightX, sy, 1.14f * s, label, 0.72f, 0.80f, 0.90f);
            drawTextRight(rightX + rightW, sy, 1.18f * s, val, vc.x, vc.y, vc.z);
        };

        float sy = colTop + 30.0f * s;
        float step = 28.0f * s;
        drawStatRow(sy + step * 0, "FRAGS / DEATHS", std::to_string(pl.frags) + " / " + std::to_string(pl.deaths), {1.0f, 0.95f, 0.85f});
        drawStatRow(sy + step * 1, "ACCURACY",       std::to_string(accPct) + "%", {0.35f, 0.95f, 1.0f});
        drawStatRow(sy + step * 2, "MEDALS EARNED",  std::to_string(pl.medalsEarned), {1.0f, 0.84f, 0.22f});
        drawStatRow(sy + step * 3, "DIRECT ROCKETS", std::to_string(pl.directRockets), {1.0f, 0.50f, 0.20f});
        drawStatRow(sy + step * 4, "AIRSHOTS",       std::to_string(pl.airshots), {1.0f, 0.85f, 0.18f});
        drawStatRow(sy + step * 5, "HEADSHOT KILLS", std::to_string(pl.headshots), {1.0f, 0.35f, 0.28f});
        drawStatRow(sy + step * 6, "DAMAGE DEALT",   std::to_string(pl.damageDealt), {0.35f, 1.0f, 0.55f});
        drawStatRow(sy + step * 7, isCtfMode(gs.battleMode) ? "FLAG CAPTURES" : "PEAK SPEED",
                    isCtfMode(gs.battleMode)
                        ? std::to_string(pl.flagCaptures)
                        : (std::to_string(static_cast<int>(pl.peakSpeedUPS + 0.5f)) + " UPS"),
                    {1.0f, 0.84f, 0.22f});

        // Clickable [REMATCH] & [BACK TO TITLE] Buttons!
        float btnW = std::min(230.0f * s, (bw - 64.0f * s) * 0.5f);
        float btnH = 44.0f * s;
        float btnY = by + bh - btnH - 16.0f * s;
        if (gs.voteActive && gs.voteNum > 0) {
            // ---- MAP VOTE: [1] PLAY AGAIN  [2] map  [3] map ----
            float areaX = bx + 16.0f * s;
            float escW = 170.0f * s;
            float areaW = bw - 32.0f * s - escW - 10.0f * s;
            float boxW = (areaW - 8.0f * s * static_cast<float>(gs.voteNum - 1)) / static_cast<float>(gs.voteNum);
            char hdrBuf[96];
            bool canStart = gs.netRole != NetRole::Client;
            if (gs.netRole == NetRole::Offline) {
                std::snprintf(hdrBuf, sizeof(hdrBuf), "PICK THE NEXT MAP  (R / ENTER: PLAY AGAIN)");
            } else {
                std::snprintf(hdrBuf, sizeof(hdrBuf), "VOTE FOR THE NEXT MAP  //  %ds%s", static_cast<int>(std::ceil(gs.voteTimer)),
                              canStart ? "   (ENTER TWICE: START NOW)" : "");
            }
            drawText(areaX, btnY - 20.0f * s, 1.05f * s, hdrBuf, 1.0f, 0.86f, 0.30f);
            for (int vi = 0; vi < gs.voteNum; ++vi) {
                float vx = areaX + static_cast<float>(vi) * (boxW + 8.0f * s);
                bool mine = gs.myVote == vi;
                bool hov = registerButtonHit(vx, btnY, boxW, btnH, UIA_VOTE_BASE + vi);
                Vec3 c = vi == 0 ? Vec3{1.0f, 0.84f, 0.22f} : Vec3{0.30f, 0.90f, 1.0f};
                float k = mine ? 0.34f : (hov ? 0.22f : 0.12f);
                drawRect(vx, btnY, boxW, btnH, c.x * k, c.y * k, c.z * k, 0.94f);
                drawRectOutline(vx, btnY, boxW, btnH, (mine ? 2.4f : 1.2f) * s, c.x, c.y, c.z, mine ? 1.0f : 0.7f);
                std::string top = "[" + std::to_string(vi + 1) + "] " +
                                  (vi == 0 ? std::string("PLAY AGAIN") : std::string(mapShortName(static_cast<MapId>(gs.voteMaps[vi]))));
                drawTextCentered(vx + boxW * 0.5f, btnY + 7.0f * s, 1.05f * s, top, 1.0f, 0.97f, 0.90f);
                std::string sub = (vi == 0 ? std::string(mapShortName(static_cast<MapId>(gs.voteMaps[0]))) + "  " : std::string()) +
                                  std::to_string(gs.voteCounts[vi]) + (gs.voteCounts[vi] == 1 ? " VOTE" : " VOTES");
                drawTextCentered(vx + boxW * 0.5f, btnY + 25.0f * s, 0.95f * s, sub, c.x, c.y, c.z);
            }
            drawButton(bx + bw - 16.0f * s - escW, btnY, escW, btnH, UIA_BACK_TITLE, "[ESC] LEAVE", 1.20f * s,
                       {0.08f, 0.14f, 0.22f}, {0.26f, 0.90f, 1.0f}, {0.82f, 0.96f, 1.0f}, false);
            return;
        }
        if (gs.netRole == NetRole::Client) {
            float pulse = 0.6f + 0.4f * std::sin(t * 3.0f);
            drawTextCentered(cx - btnW * 0.5f - 12.0f * s, btnY + 14.0f * s, 1.15f * s,
                             tour && !gs.tourFinished ? "WAITING FOR HOST: NEXT MAP" : "WAITING FOR HOST...",
                             0.55f, 0.90f, 1.0f, pulse);
        } else {
            std::string lbl = "[R / ENTER] REMATCH";
            if (tour && !gs.tourFinished) lbl = std::string("[R] NEXT: ") + mapDisplayName(static_cast<MapId>(std::min(gs.tourRound + 1, TOUR_ROUNDS - 1)));
            else if (tour) lbl = "[R] NEW TOUR";
            drawButton(cx - btnW - 12.0f * s, btnY, btnW, btnH, UIA_RESTART_MATCH, lbl, (lbl.size() > 20 ? 0.94f : 1.30f) * s,
                       {0.26f, 0.18f, 0.04f}, {1.0f, 0.86f, 0.22f}, {1.0f, 0.94f, 0.40f}, true);
        }
        drawButton(cx + 12.0f * s, btnY, btnW, btnH, UIA_BACK_TITLE, "[ESC] BACK TO TITLE", 1.30f * s,
                   {0.08f, 0.14f, 0.22f}, {0.26f, 0.90f, 1.0f}, {0.82f, 0.96f, 1.0f}, false);
    }

    // ------------------------------------------------------------------------
    // Master Frame Pipeline (PS2 3D FBO -> Post-Process -> Crisp V4 HUD/UI)
    // ------------------------------------------------------------------------

    void renderFrame(const GameState& gs, const RenderSettings& settings,
                     int windowW, int windowH, float fps) {
        if (windowW <= 0 || windowH <= 0) return;

        // Reset clickable UI hitboxes at the start of every frame!
        uiButtons.clear();
        reducedFlashFx = settings.reducedFlash;
        hideWeaponPickups = gs.battleMode == BattleMode::GunGame || gs.battleMode == BattleMode::InstagibCTF ||
                            gs.battleMode == BattleMode::HeadshotsOnly || gs.mutatorMode == MutatorMode::InstagibRail;
        for (int pi = 0; pi < static_cast<int>(PickupType::COUNT); ++pi) {
            pickupHidden[pi] = !pickupAllowed(gs, static_cast<PickupType>(pi));
        }

        animClock += 1.0f / std::max(fps, 30.0f);
        const bool isMenuOrbit = (gs.screen == GameScreen::Title ||
                                  gs.screen == GameScreen::Customize ||
                                  gs.screen == GameScreen::Profile ||
                                  gs.screen == GameScreen::Servers ||
                                  gs.screen == GameScreen::Lobby ||
                                  (gs.screen == GameScreen::Options && gs.optionsReturnScreen == GameScreen::Title));
        float t = isMenuOrbit
                ? (gs.titleOrbitAngle * 1.6f + animClock * 0.25f)
                : (gs.matchTime + animClock * 0.45f);

        ensureFBO(settings.resPreset, windowW, windowH);
        syncTextureFiltering(settings.bilinearFilter);
        ensureMapSkybox(gs.map);

        // ====================================================================
        // PASS 1: Render Smooth PS2 3D Scene into PS2 FBO
        // ====================================================================
        rfgl::glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, fboW, fboH);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LESS);
        glDepthMask(GL_TRUE);
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glFrontFace(GL_CCW);
        glDisable(GL_BLEND);

        const Vec3& fog = gs.map.fogColor;
        glClearColor(fog.x, fog.y, fog.z, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        float aspect = static_cast<float>(fboW) / static_cast<float>(fboH);

        Vec3 camPos;
        Vec3 camTarget;
        Vec3 camUp{0.0f, 1.0f, 0.0f};
        float fovDeg = settings.baseFovDeg;
        float slideFactor = 0.0f;

        if (isMenuOrbit || gs.screen == GameScreen::MatchOver) {
            float a = (gs.screen == GameScreen::MatchOver) ? (gs.titleOrbitAngle + t * 0.14f) : gs.titleOrbitAngle;
            float orbitR = gs.map.openSky ? 26.0f : 20.5f;
            float orbitH = gs.map.openSky ? 11.5f : 9.4f;
            camPos = {std::sin(a) * orbitR, orbitH + std::sin(a * 1.6f) * 1.8f, std::cos(a) * orbitR};
            camTarget = {0.0f, gs.map.openSky ? 3.2f : 2.2f, 0.0f};
            fovDeg = 76.0f;
        } else if (gs.screen == GameScreen::IntroCinematic) {
            float dur = std::max(gs.introDuration, 0.1f);
            float p = clampf(1.0f - gs.introTimer / dur, 0.0f, 1.0f);
            float a = gs.titleOrbitAngle + p * 1.85f;
            float orbitR = lerpf(26.0f, 17.0f, p);
            float orbitH = lerpf(12.5f, 8.2f, p);
            camPos = {std::sin(a) * orbitR, orbitH, std::cos(a) * orbitR};
            camTarget = {0.0f, 2.5f, 0.0f};
            fovDeg = 72.0f;
        } else {
            const Fighter& pl = gs.player;
            if (pl.isSpectator) {
                // SPECTATOR CAMERA: Smooth 3rd-Person Orbit/Follow OR Free-Fly!
                const Fighter* target = (gs.spectateTargetId >= 0) ? gs.getFighterById(gs.spectateTargetId) : nullptr;
                if (target && target->alive && !target->isSpectator) {
                    Vec3 focus = target->pos + Vec3{0.0f, 1.48f, 0.0f};
                    Vec3 fwd = forwardDir(target->yaw, clampf(target->pitch * 0.55f, -0.65f, 0.65f));
                    Vec3 desired = focus - fwd * 4.4f + Vec3{0.0f, 1.05f, 0.0f};
                    Vec3 toCam = desired - focus;
                    float dist = length(toCam);
                    if (dist > 0.1f) {
                        RayHit rh = raycastMap(gs.map, focus, toCam / dist, dist);
                        if (rh.hit && rh.dist < dist) {
                            desired = focus + (toCam / dist) * std::max(0.65f, rh.dist - 0.35f);
                        }
                    }
                    camPos = desired;
                    camTarget = focus + fwd * 3.5f;
                    fovDeg = clampf(settings.baseFovDeg, 75.0f, 110.0f);
                } else {
                    camPos = gs.specPos;
                    camTarget = camPos + forwardDir(gs.specYaw, clampf(gs.specPitch, -1.52f, 1.52f));
                    fovDeg = clampf(settings.baseFovDeg, 75.0f, 115.0f);
                }
            } else if (pl.alive) {
                slideFactor = clampf((FIGHTER_EYE_H - pl.eyeHeightCurrent) / (FIGHTER_EYE_H - FIGHTER_SLIDE_EYE_H), 0.0f, 1.0f);
                float moveR = (settings.viewmodelBob && pl.onGround && !pl.isSliding)
                            ? clampf(lengthXZ(pl.vel) / BASE_RUN_SPEED, 0.0f, 1.2f) : 0.0f;

                float airShake = clampf(pl.airTurnShake, 0.0f, 1.5f);
                float airPitchJitter = std::sin(pl.airTurnPhase * 1.15f) * 0.008f * airShake;
                float airRollJitter  = std::cos(pl.airTurnPhase * 0.92f) * 0.008f * airShake;

                Vec3 rgt = rightDir(pl.yaw);
                Vec3 fwd = forwardDir(pl.yaw, clampf(pl.pitch + airPitchJitter, -1.52f, 1.52f));
                Vec3 upBasis = normalize(cross(rgt, fwd));

                float zoomT = clampf(pl.zoomFactor, 0.0f, 1.0f);
                float bobScale = 1.0f - zoomT * 0.65f;
                float bobV = std::sin(pl.bobPhase) * 0.052f * moveR * bobScale;
                float bobH = std::cos(pl.bobPhase * 0.5f) * 0.024f * moveR * bobScale;
                float landY = -pl.landDip * 0.14f;
                Vec3 airJitterOff = rgt * (std::sin(pl.airTurnPhase) * 0.018f * airShake)
                                  + upBasis * (std::cos(pl.airTurnPhase * 1.37f) * 0.015f * airShake);
                Vec3 shakeOff{
                    std::sin(t * 67.0f) * gs.screenShake * 0.14f,
                    std::cos(t * 83.0f) * gs.screenShake * 0.14f,
                    0.0f
                };

                camPos = pl.eyePos() + Vec3{0.0f, bobV + landY, 0.0f} + rgt * bobH + airJitterOff + shakeOff;
                camTarget = camPos + fwd;

                // Fluid Strafe Roll + Wall-Kick Roll + Wall-Ride Bank + Air-Turn Roll!
                float roll = pl.strafeRoll + pl.wallKickRoll + pl.wallRideRoll + airRollJitter;
                camUp = normalize(Vec3{0.0f, 1.0f, 0.0f} * std::cos(roll) + rgt * std::sin(roll));

                // Smooth RMB Precision Zoom FOV (56 deg default, 40 deg for Railgun / IonLance!)
                float zoomTargetFov = (pl.weapon == WeaponType::Railgun || pl.weapon == WeaponType::IonLance) ? 40.0f : 56.0f;
                float baseFov = lerpf(settings.baseFovDeg, zoomTargetFov, zoomT);
                float dynScale = 1.0f - zoomT * 0.70f;
                float spdBoost = clampf((lengthXZ(pl.vel) - BASE_RUN_SPEED) * 0.72f, 0.0f, 9.0f) * dynScale;
                float slideFov = slideFactor * 6.0f * dynScale;
                float blinkFov = clampf(pl.blinkActiveTimer * 4.5f, 0.0f, 1.0f) * 14.0f * dynScale;
                float chronoFov = gs.playerInsideEnemyChrono ? -4.5f : 0.0f;
                fovDeg = clampf(baseFov + spdBoost + slideFov + blinkFov + chronoFov, 36.0f, 124.0f);
            } else {
                camPos = pl.pos + Vec3{0.0f, 0.55f, 0.0f};
                camTarget = {0.0f, 2.0f, 0.0f};
                float bestD = 1e9f;
                for (const auto& b : gs.bots) {
                    if (!b.alive || b.isSpectator) continue;
                    float d = length(b.centerPos() - camPos);
                    if (d < bestD) { bestD = d; camTarget = b.centerPos(); }
                }
                camUp = normalize(Vec3{0.35f, 0.93f, 0.0f});
                fovDeg = 88.0f;
            }
        }

        Mat4 view = Mat4::lookAt(camPos, camTarget, camUp);
        Mat4 proj = Mat4::perspective(fovDeg * DEG2RAD, aspect, 0.12f, 260.0f);
        curVP = proj * view;
        lastWorldVP = curVP;
        lastCamPos = camPos;

        rfgl::glUseProgram(worldProg);
        rfgl::glActiveTexture(GL_TEXTURE0);
        rfgl::glUniform1i(uTex, 0);

        // Dynamic Overdrive Arena Lighting when musicIntensity > 0.45!
        float od = clampf((gs.musicIntensity - 0.45f) / 0.55f, 0.0f, 1.0f);
        float odBeat = 0.5f + 0.5f * std::sin(t * 14.5f);
        Vec3 ambCol = gs.map.ambientColor * (1.0f + od * 0.18f * odBeat)
                    + Vec3{0.06f, 0.02f, 0.05f} * (od * odBeat);

        Vec3 sunDir = (gs.map.id == MapId::SolarCanyon)
                    ? normalize({0.58f, 0.76f, -0.32f})
                    : normalize({0.42f, 0.84f, 0.34f});
        rfgl::glUniform3f(uAmbient, ambCol.x, ambCol.y, ambCol.z);
        rfgl::glUniform3f(uSunDir, sunDir.x, sunDir.y, sunDir.z);
        Vec3 sunCol = (gs.map.id == MapId::SolarCanyon)    ? Vec3{1.18f, 1.06f, 0.82f}
                    : (gs.map.id == MapId::CrucibleDuel)   ? Vec3{1.08f, 0.70f, 0.42f}
                    : (gs.map.id == MapId::ObsidianTemple) ? Vec3{1.00f, 0.82f, 0.62f}
                    : (gs.map.id == MapId::NeonDockyard)   ? Vec3{0.82f, 0.96f, 1.00f}
                    : (gs.map.id == MapId::TwinBastions)   ? Vec3{0.94f, 0.88f, 1.00f}
                    : (gs.map.id == MapId::ReactorRiftCTF) ? Vec3{0.88f, 0.94f, 1.00f}
                    : (gs.map.openSky)                     ? Vec3{0.95f, 0.92f, 1.00f}
                                                           : Vec3{0.88f, 0.85f, 0.82f};
        sunCol = sunCol * (1.0f + od * 0.14f * odBeat) + Vec3{0.08f, 0.02f, 0.02f} * (od * odBeat);
        rfgl::glUniform3f(uSunColor, sunCol.x, sunCol.y, sunCol.z);
        rfgl::glUniform3f(uCamPos, camPos.x, camPos.y, camPos.z);

        // 1A. Per-Map Skybox (ALL 9 ARENAS!)
        glDepthMask(GL_FALSE);
        glDisable(GL_CULL_FACE);
        rfgl::glUniform1f(uFogEnd, -1.0f);
        rfgl::glUniform1i(uLightCount, 0);
        drawMesh(mapSkyMesh, Mat4::translate(camPos), whiteTex, {1, 1, 1}, 1.0f);
        glDepthMask(GL_TRUE);
        glEnable(GL_CULL_FACE);

        // 1B. Arena World Lighting & Fog Setup (respects settings.fogMode: 0=OFF, 1=NORMAL, 2=ATMOSPHERIC!)
        rfgl::glUniform3f(uFogColor, fog.x, fog.y, fog.z);
        if (settings.fogMode == 0) {
            rfgl::glUniform1f(uFogStart, 0.0f);
            rfgl::glUniform1f(uFogEnd, -1.0f);
        } else if (settings.fogMode == 2) {
            rfgl::glUniform1f(uFogStart, gs.map.fogStart * 0.62f);
            rfgl::glUniform1f(uFogEnd, gs.map.fogEnd * 0.76f);
        } else {
            rfgl::glUniform1f(uFogStart, gs.map.fogStart);
            rfgl::glUniform1f(uFogEnd, gs.map.fogEnd);
        }
        uploadLights(gs, settings, t);

        // 1C. Static Arena Brushes
        if (mapMesh.count > 0) {
            Mat4 id = Mat4::identity();
            rfgl::glUniformMatrix4fv(uMVP, 1, GL_FALSE, curVP.m);
            rfgl::glUniformMatrix4fv(uModel, 1, GL_FALSE, id.m);
            rfgl::glUniform3f(uTint, 1.0f, 1.0f, 1.0f);
            rfgl::glUniform1f(uFlashWhite, 0.0f);
            rfgl::glUniform1f(uAlpha, 1.0f);
            rfgl::glUniform3f(uRimColor, 0.0f, 0.0f, 0.0f);
            rfgl::glUniform1f(uRimStrength, 0.0f);
            rfgl::glBindVertexArray(mapMesh.vao);
            for (const auto& batch : mapBatches) {
                rfgl::glUniform1f(uEmissive, batch.emissive ? 1.0f : 0.0f);
                glBindTexture(GL_TEXTURE_2D, texOf(batch.tex));
                glDrawArrays(GL_TRIANGLES, batch.first, batch.count);
            }
        }

        // 1D. Jump Pads, Teleporters, Animated Pickups, Active Cores, 3D Weapons & CTF Flags!
        renderFixturesAndPickups(gs.map, t);
        renderCTFFlags(gs, t);

        // 1E. All Living Bots & Remote Human Friends (with 6 chassis / 6 visors / 4 auras / shield!)
        for (const auto& bot : gs.bots) {
            renderFighterModel(bot, settings, t, false, nullptr);
        }

        // 1F. Projectiles, ChronoDomes, Rail/Ion/Lightning Beams, Grapple Ropes, Shockwaves, Particles, Gibs
        renderCombatVFX(gs, settings, t);

        // 1G. Foreground 3D Showcase / Victory Pose / Viewmodel Pass
        const bool inMatch = (gs.screen == GameScreen::Playing ||
                              gs.screen == GameScreen::Paused ||
                              (gs.screen == GameScreen::Options && gs.optionsReturnScreen != GameScreen::Title));
        if (gs.screen == GameScreen::Customize) {
            renderCustomizeShowcase3D(gs, settings, aspect, t);
        } else if (gs.screen == GameScreen::IntroCinematic) {
            renderIntroFaceOff3D(gs, settings, aspect, t);
        } else if (gs.screen == GameScreen::MatchOver) {
            renderMatchOverShowcase3D(gs, settings, aspect, t);
        } else if (inMatch && !gs.player.isSpectator) {
            renderViewmodel(gs.player, settings, aspect, t);
        }

        // ====================================================================
        // PASS 2: PS2 Post-Process Upscale (PS2 Bloom + Clean/Vivid/CRT + FX)
        // ====================================================================
        rfgl::glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, windowW, windowH);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_BLEND);

        rfgl::glUseProgram(postProg);
        rfgl::glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, fboColorTex);
        rfgl::glUniform1i(pSceneTex, 0);
        rfgl::glUniform2f(pLowRes, static_cast<float>(fboW), static_cast<float>(fboH));
        rfgl::glUniform1f(pTime, t);
        rfgl::glUniform1f(pPs2Bloom, settings.ps2Bloom ? 1.0f : 0.0f);
        rfgl::glUniform1i(pPs2ColorMode, std::clamp(settings.ps2ColorMode, 0, 2));

        const bool liveCombat = (inMatch && !gs.player.isSpectator);
        float hurtF   = liveCombat ? clampf(gs.player.hurtFlashTimer * 2.2f, 0.0f, 1.0f) : 0.0f;
        float chronoF = (liveCombat && gs.playerInsideEnemyChrono) ? 0.65f : 0.0f;
        float blinkF  = (liveCombat && settings.motionLines) ? clampf(gs.player.blinkActiveTimer * 5.0f, 0.0f, 1.0f) : 0.0f;
        float quadF   = (liveCombat && gs.player.quadTimer > 0.0f) ? 1.0f : 0.0f;
        float slideF  = (gs.screen == GameScreen::Playing && !gs.player.isSpectator && gs.player.alive && settings.motionLines) ? slideFactor : 0.0f;

        rfgl::glUniform1f(pHurtFlash, hurtF);
        rfgl::glUniform1f(pChronoFactor, chronoF);
        rfgl::glUniform1f(pBlinkFactor, blinkF);
        rfgl::glUniform1f(pQuadFactor, quadF);
        rfgl::glUniform1f(pSlideFactor, slideF);
        rfgl::glUniform1i(pLook, std::clamp(settings.colorLook, 0, 7));
        rfgl::glUniform1f(pGamma, 0.8f + 0.1f * static_cast<float>(std::clamp(settings.brightness, 0, 6)));
        rfgl::glUniform1f(pContrast, 0.7f + 0.15f * static_cast<float>(std::clamp(settings.contrast, 0, 4)));
        rfgl::glUniform1f(pSaturation, 0.5f * static_cast<float>(std::clamp(settings.saturation, 0, 4)) - 0.0f);
        rfgl::glUniform1i(pScanlines, std::clamp(settings.scanlines, 0, 2));
        rfgl::glUniform1f(pVignette, settings.vignetteFx ? 1.0f : 0.0f);
        rfgl::glUniform1f(pGrain, settings.filmGrain ? 1.0f : 0.0f);
        rfgl::glUniform1f(pSharpen, settings.sharpen ? 1.0f : 0.0f);
        rfgl::glUniform1f(pChroma, settings.chromaFx ? 1.0f : 0.0f);
        rfgl::glUniform1f(pOutline, settings.toonOutline ? 1.0f : 0.0f);
        rfgl::glUniform1f(pPixels, settings.retroPixels ? 1.0f : 0.0f);

        rfgl::glBindVertexArray(emptyVao);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        // ====================================================================
        // PASS 3: Crisp Full-Resolution Pixel HUD, Kill Popup & V6 Clickable Menus
        // ====================================================================
        hudBegin(windowW, windowH);
        switch (gs.screen) {
            case GameScreen::Title:
                renderTitleOverlay(gs, windowW, windowH, t);
                break;
            case GameScreen::Customize:
                renderCustomizeOverlay(gs, windowW, windowH, t);
                break;
            case GameScreen::Profile:
                renderProfileOverlay(gs, windowW, windowH, t);
                break;
            case GameScreen::Options:
                if (gs.optionsReturnScreen != GameScreen::Title) {
                    renderInGameHUD(gs, settings, windowW, windowH, fps, t);
                }
                renderOptionsOverlay(gs, settings, windowW, windowH, t);
                break;
            case GameScreen::Servers:
                renderServersOverlay(gs, windowW, windowH, t);
                break;
            case GameScreen::Lobby:
                renderLobbyOverlay(gs, windowW, windowH, t);
                break;
            case GameScreen::IntroCinematic:
                renderIntroCinematicOverlay(gs, windowW, windowH, t);
                break;
            case GameScreen::Playing:
                renderInGameHUD(gs, settings, windowW, windowH, fps, t);
                break;
            case GameScreen::Paused:
                renderInGameHUD(gs, settings, windowW, windowH, fps, t);
                renderPauseOverlay(gs, settings, windowW, windowH);
                break;
            case GameScreen::MatchOver:
                renderMatchOverOverlay(gs, windowW, windowH, t);
                break;
        }
        hudFlush();
    }
};

// ============================================================================
// Renderer Public Interface
// ============================================================================

Renderer::~Renderer() {
    shutdown();
}

bool Renderer::init(int windowW, int windowH) {
    if (!rfgl::loadGL()) {
        std::fprintf(stderr, "[Renderer] Failed to load required OpenGL 3.3 functions via SDL_GL_GetProcAddress.\n");
        return false;
    }
    shutdown();
    impl_ = new Impl();
    if (!impl_->init(windowW, windowH)) {
        shutdown();
        return false;
    }
    return true;
}

void Renderer::shutdown() {
    if (impl_) {
        impl_->shutdown();
        delete impl_;
        impl_ = nullptr;
    }
}

void Renderer::uploadMap(const ArenaMap& map) {
    if (impl_) {
        impl_->uploadMap(map);
    }
}

void Renderer::setMousePos(float mx, float my) {
    if (impl_) {
        impl_->setMousePos(mx, my);
    }
}

int Renderer::hitTestButton(float mx, float my) const {
    if (impl_) {
        return impl_->hitTestButton(mx, my);
    }
    return UIA_NONE;
}

void Renderer::renderFrame(const GameState& gs, const RenderSettings& settings,
                           int windowW, int windowH, float fps) {
    if (impl_) {
        impl_->renderFrame(gs, settings, windowW, windowH, fps);
    }
}

bool Renderer::saveScreenshotPPM(const std::string& path, int windowW, int windowH) {
    if (windowW <= 0 || windowH <= 0) return false;

    std::vector<uint8_t> pixels(static_cast<size_t>(windowW) * static_cast<size_t>(windowH) * 3u);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, windowW, windowH, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());

    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) return false;

    ofs << "P6\n" << windowW << " " << windowH << "\n255\n";
    const size_t rowBytes = static_cast<size_t>(windowW) * 3u;
    for (int y = windowH - 1; y >= 0; --y) {
        ofs.write(reinterpret_cast<const char*>(pixels.data() + static_cast<size_t>(y) * rowBytes),
                  static_cast<std::streamsize>(rowBytes));
    }
    return ofs.good();
}

} // namespace rf
