// SPDX-License-Identifier: MIT
#include "actors.h"
#include "core/binding.h"
#include "draw/parts.h"
#include "game/names.h"
#include "mods/packs.h"

#include <QCoreApplication>
#include <QDirIterator>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutexLocker>
#include <QOpenGLContext>
#include <QSurfaceFormat>
#include <qopengl.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>

#ifndef GL_VERTEX_ARRAY_BINDING
#define GL_VERTEX_ARRAY_BINDING 0x85B5
#endif
#ifndef GL_ELEMENT_ARRAY_BUFFER_BINDING
#define GL_ELEMENT_ARRAY_BUFFER_BINDING 0x8895
#endif
#ifndef GL_TEXTURE_BUFFER
#define GL_TEXTURE_BUFFER 0x8C2A
#endif
#ifndef GL_TEXTURE_BUFFER_BINDING
#define GL_TEXTURE_BUFFER_BINDING 0x8C2A
#endif
#ifndef GL_TEXTURE_BINDING_BUFFER
#define GL_TEXTURE_BINDING_BUFFER 0x8C2C
#endif
#ifndef GL_RGBA32F
#define GL_RGBA32F 0x8814
#endif
#ifndef GL_BLEND_SRC_RGB
#define GL_BLEND_SRC_RGB 0x80C9
#endif
#ifndef GL_BLEND_DST_RGB
#define GL_BLEND_DST_RGB 0x80C8
#endif
#ifndef GL_BLEND_SRC_ALPHA
#define GL_BLEND_SRC_ALPHA 0x80CB
#endif
#ifndef GL_BLEND_DST_ALPHA
#define GL_BLEND_DST_ALPHA 0x80CA
#endif
#ifndef GL_COLOR_WRITEMASK
#define GL_COLOR_WRITEMASK 0x0C23
#endif
#ifndef GL_POLYGON_OFFSET_FACTOR
#define GL_POLYGON_OFFSET_FACTOR 0x8038
#endif
#ifndef GL_POLYGON_OFFSET_UNITS
#define GL_POLYGON_OFFSET_UNITS 0x2A00
#endif
#ifndef GL_POLYGON_OFFSET_FILL
#define GL_POLYGON_OFFSET_FILL 0x8037
#endif

namespace draw {

namespace {

constexpr uint64_t kOutfitAlbedoBytes = 2048ull * 2048ull * 4ull;
constexpr uint64_t kOutfitMaskBytes = 1024ull * 1024ull * 4ull;
constexpr uint64_t kOutfitTotalBytes = kOutfitAlbedoBytes + kOutfitMaskBytes;
constexpr uint32_t kDefaultPoseFrames = 16u;
constexpr uint32_t kMaxPoseClips = 32u;
constexpr uint32_t kInstanceTexels = 7u;
constexpr uint32_t kPropInstanceTexels = 5u;
constexpr uint32_t kMax3dsChunks = 4096u;
constexpr uint32_t kMax3dsVertices = 65535u;

constexpr float kIdentity3x4[12] = {
    1.f, 0.f, 0.f, 0.f,
    0.f, 1.f, 0.f, 0.f,
    0.f, 0.f, 1.f, 0.f,
};

const char* const kCanonicalClipNames[Actors::kCanonicalClipCount] = {
    "idle", "walk", "run", "sit", "sit_eat", "work_console", "work_kneel",
    "talk_gesture", "talk_nod", "salute", "brace", "sleep", "carry", "cower",
};

#define OSM_ACT_GL_PROCS(F) \
    F(void, ActiveTexture, (GLenum)) \
    F(void, AttachShader, (GLuint, GLuint)) \
    F(void, BindAttribLocation, (GLuint, GLuint, const char*)) \
    F(void, BindBuffer, (GLenum, GLuint)) \
    F(void, BindTexture, (GLenum, GLuint)) \
    F(void, BindVertexArray, (GLuint)) \
    F(void, BlendFuncSeparate, (GLenum, GLenum, GLenum, GLenum)) \
    F(void, BufferData, (GLenum, GLsizeiptr, const void*, GLenum)) \
    F(void, ColorMask, (GLboolean, GLboolean, GLboolean, GLboolean)) \
    F(void, CompileShader, (GLuint)) \
    F(GLuint, CreateProgram, ()) \
    F(GLuint, CreateShader, (GLenum)) \
    F(void, DeleteBuffers, (GLsizei, const GLuint*)) \
    F(void, DeleteProgram, (GLuint)) \
    F(void, DeleteShader, (GLuint)) \
    F(void, DeleteTextures, (GLsizei, const GLuint*)) \
    F(void, DeleteVertexArrays, (GLsizei, const GLuint*)) \
    F(void, DepthFunc, (GLenum)) \
    F(void, DepthMask, (GLboolean)) \
    F(void, Disable, (GLenum)) \
    F(void, DrawElementsInstanced, (GLenum, GLsizei, GLenum, const void*, GLsizei)) \
    F(void, Enable, (GLenum)) \
    F(void, EnableVertexAttribArray, (GLuint)) \
    F(void, GenBuffers, (GLsizei, GLuint*)) \
    F(void, GenTextures, (GLsizei, GLuint*)) \
    F(void, GenVertexArrays, (GLsizei, GLuint*)) \
    F(void, GetBooleanv, (GLenum, GLboolean*)) \
    F(void, GetFloatv, (GLenum, GLfloat*)) \
    F(void, GetIntegerv, (GLenum, GLint*)) \
    F(void, GetProgramiv, (GLuint, GLenum, GLint*)) \
    F(void, GetShaderiv, (GLuint, GLenum, GLint*)) \
    F(GLint, GetUniformLocation, (GLuint, const char*)) \
    F(GLboolean, IsEnabled, (GLenum)) \
    F(void, LinkProgram, (GLuint)) \
    F(void, PixelStorei, (GLenum, GLint)) \
    F(void, PolygonOffset, (GLfloat, GLfloat)) \
    F(void, ShaderSource, (GLuint, GLsizei, const char* const*, const GLint*)) \
    F(void, TexBuffer, (GLenum, GLenum, GLuint)) \
    F(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*)) \
    F(void, TexParameteri, (GLenum, GLenum, GLint)) \
    F(void, Uniform1f, (GLint, GLfloat)) \
    F(void, Uniform1i, (GLint, GLint)) \
    F(void, Uniform3f, (GLint, GLfloat, GLfloat, GLfloat)) \
    F(void, Uniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat)) \
    F(void, UniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat*)) \
    F(void, UseProgram, (GLuint)) \
    F(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*))

struct ActorGlProcs
{
#define OSM_ACT_FIELD(ret, name, args) ret(APIENTRY* name) args = nullptr;
    OSM_ACT_GL_PROCS(OSM_ACT_FIELD)
#undef OSM_ACT_FIELD

    bool resolve(QOpenGLContext* ctx)
    {
        const QSurfaceFormat fmt = ctx->format();
        if (ctx->isOpenGLES() || fmt.version() < qMakePair(3, 2))
            return false;
#define OSM_ACT_LOAD(ret, name, args)                                                      \
    name = reinterpret_cast<ret(APIENTRY*) args>(ctx->getProcAddress("gl" #name));         \
    if (!name) return false;
        OSM_ACT_GL_PROCS(OSM_ACT_LOAD)
#undef OSM_ACT_LOAD
        return true;
    }
};

class KeptGl
{
public:
    explicit KeptGl(const ActorGlProcs& gl) : m_gl(gl)
    {
        gl.GetIntegerv(GL_CURRENT_PROGRAM, &m_program);
        gl.GetIntegerv(GL_VERTEX_ARRAY_BINDING, &m_vao);
        gl.GetIntegerv(GL_ARRAY_BUFFER_BINDING, &m_vbo);
        gl.GetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &m_ebo);
        gl.GetIntegerv(GL_TEXTURE_BUFFER_BINDING, &m_tbo);
        gl.GetIntegerv(GL_ACTIVE_TEXTURE, &m_unit);
        gl.ActiveTexture(GL_TEXTURE0);
        gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &m_tex0);
        gl.ActiveTexture(GL_TEXTURE1);
        gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &m_tex1);
        gl.ActiveTexture(GL_TEXTURE2);
        gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &m_tex2);
        gl.ActiveTexture(GL_TEXTURE3);
        gl.GetIntegerv(GL_TEXTURE_BINDING_BUFFER, &m_texBuf3);
        gl.ActiveTexture(GL_TEXTURE4);
        gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &m_tex4);
        gl.GetIntegerv(GL_UNPACK_ALIGNMENT, &m_unpackAlign);
        for (int i = 0; i < 4; ++i)
            m_switches[i] = gl.IsEnabled(kSwitches[i]);
        gl.GetIntegerv(GL_DEPTH_FUNC, &m_depthFunc);
        gl.GetBooleanv(GL_DEPTH_WRITEMASK, &m_depthMask);
        gl.GetBooleanv(GL_COLOR_WRITEMASK, m_colorMask);
        gl.GetIntegerv(GL_BLEND_SRC_RGB, &m_blendSrcRgb);
        gl.GetIntegerv(GL_BLEND_DST_RGB, &m_blendDstRgb);
        gl.GetIntegerv(GL_BLEND_SRC_ALPHA, &m_blendSrcAlpha);
        gl.GetIntegerv(GL_BLEND_DST_ALPHA, &m_blendDstAlpha);
        gl.GetFloatv(GL_POLYGON_OFFSET_FACTOR, &m_offFactor);
        gl.GetFloatv(GL_POLYGON_OFFSET_UNITS, &m_offUnits);
    }

    ~KeptGl()
    {
        m_gl.PolygonOffset(m_offFactor, m_offUnits);
        m_gl.BlendFuncSeparate(GLenum(m_blendSrcRgb), GLenum(m_blendDstRgb), GLenum(m_blendSrcAlpha), GLenum(m_blendDstAlpha));
        m_gl.ColorMask(m_colorMask[0], m_colorMask[1], m_colorMask[2], m_colorMask[3]);
        m_gl.DepthMask(m_depthMask);
        m_gl.DepthFunc(GLenum(m_depthFunc));
        for (int i = 0; i < 4; ++i)
            m_switches[i] ? m_gl.Enable(kSwitches[i]) : m_gl.Disable(kSwitches[i]);
        m_gl.PixelStorei(GL_UNPACK_ALIGNMENT, m_unpackAlign);
        m_gl.ActiveTexture(GL_TEXTURE4);
        m_gl.BindTexture(GL_TEXTURE_2D, GLuint(m_tex4));
        m_gl.ActiveTexture(GL_TEXTURE3);
        m_gl.BindTexture(GL_TEXTURE_BUFFER, GLuint(m_texBuf3));
        m_gl.ActiveTexture(GL_TEXTURE2);
        m_gl.BindTexture(GL_TEXTURE_2D, GLuint(m_tex2));
        m_gl.ActiveTexture(GL_TEXTURE1);
        m_gl.BindTexture(GL_TEXTURE_2D, GLuint(m_tex1));
        m_gl.ActiveTexture(GL_TEXTURE0);
        m_gl.BindTexture(GL_TEXTURE_2D, GLuint(m_tex0));
        m_gl.ActiveTexture(GLenum(m_unit));
        m_gl.BindBuffer(GL_TEXTURE_BUFFER, GLuint(m_tbo));
        m_gl.BindVertexArray(GLuint(m_vao));
        m_gl.BindBuffer(GL_ARRAY_BUFFER, GLuint(m_vbo));
        m_gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, GLuint(m_ebo));
        m_gl.UseProgram(GLuint(m_program));
    }

    KeptGl(const KeptGl&) = delete;
    KeptGl& operator=(const KeptGl&) = delete;

private:
    static constexpr GLenum kSwitches[4] = {GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_POLYGON_OFFSET_FILL};
    const ActorGlProcs& m_gl;
    GLint m_program = 0, m_vao = 0, m_vbo = 0, m_ebo = 0, m_tbo = 0, m_unit = 0;
    GLint m_tex0 = 0, m_tex1 = 0, m_tex2 = 0, m_texBuf3 = 0, m_tex4 = 0;
    GLint m_unpackAlign = 4, m_depthFunc = GL_LESS;
    GLint m_blendSrcRgb = GL_ONE, m_blendDstRgb = GL_ZERO, m_blendSrcAlpha = GL_ONE, m_blendDstAlpha = GL_ZERO;
    GLboolean m_switches[4] = {}, m_depthMask = GL_TRUE, m_colorMask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
    GLfloat m_offFactor = 0.f, m_offUnits = 0.f;
};

struct ActorGlBuffer
{
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;
    GLuint poseTex = 0;
    GLuint customAlbedoTex = 0;
    GLuint helmetTex = 0;
    GLsizei indexCount = 0;
    uint32_t boneCount = 61u;
    uint32_t poseClipCount = 1u;
    uint32_t poseFramesPerClip = 1u;
    uint32_t poseVersion = 0u;
    bool hasCustomAlbedo = false;
    bool hasHelmetTex = false;
};

struct OutfitGlTextures
{
    GLuint albedo = 0;
    GLuint mask = 0;
};

struct PropGlBuffer
{
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;
    GLsizei indexCount = 0;
    int vertCount = 0;
};

struct ActorGlState
{
    QOpenGLContext* context = nullptr;
    ActorGlProcs gl;
    GLuint program = 0;
    GLuint shadowProgram = 0;
    GLuint propProgram = 0;
    GLuint instBuffer = 0;
    GLuint instTex = 0;
    GLuint propInstBuffer = 0;
    GLuint propInstTex = 0;
    GLuint whiteTex = 0;
    GLuint zeroMaskTex = 0;

    GLint uMv = -1, uMvp = -1, uInstances = -1, uPoseTex = -1;
    GLint uBoneCount = -1, uClipCount = -1, uFramesPerClip = -1;
    GLint uNeckBone = -1, uHeadBone = -1, uNeckPivot = -1, uHeadPivot = -1;
    GLint uOutfitUOffset = -1, uBodyScale = -1;
    GLint uAlbedo = -1, uMask = -1, uAccentPrimary = -1, uAccentSecondary = -1;
    GLint uHelmetTex = -1, uHasHelmetTex = -1, uHelmetTint = -1;
    GLint uAmbient = -1, uFogColor = -1, uFogDensity = -1;
    GLint uFarStart = -1, uFarEnd = -1;

    GLint suMvp = -1, suInstances = -1, suPoseTex = -1;
    GLint suBoneCount = -1, suClipCount = -1, suFramesPerClip = -1;
    GLint suNeckBone = -1, suHeadBone = -1, suBodyScale = -1;

    GLint puMvp = -1, puInstances = -1, puAmbient = -1;

    QHash<OsmArchetype, ActorGlBuffer> archetypes;
    QHash<uint64_t, OutfitGlTextures> outfits;
    QHash<OsmMesh, PropGlBuffer> props;
};

QHash<const Actors*, std::shared_ptr<ActorGlState>>& actorGlStates()
{
    static QHash<const Actors*, std::shared_ptr<ActorGlState>> s;
    return s;
}

const char* const kActorVS = R"(#version 150
uniform mat4 u_mv;
uniform mat4 u_mvp;
uniform samplerBuffer u_instances;
uniform sampler2D u_poseTex;
uniform int u_boneCount;
uniform int u_clipCount;
uniform int u_framesPerClip;
uniform int u_neckBone;
uniform int u_headBone;
uniform vec3 u_neckPivot;
uniform vec3 u_headPivot;
uniform float u_outfitUOffset;
uniform float u_bodyScale;
uniform float u_farStart;
uniform float u_farEnd;

in vec3 a_pos;
in vec3 a_norm;
in vec2 a_uv;
in vec4 a_boneIdx;
in vec4 a_boneWt;
in float a_matSlot;

out vec3 v_norm;
out vec2 v_uv;
out vec4 v_tint;
out vec4 v_light;
out float v_viewDist;
out float v_alpha;
out float v_matSlot;

void fetchBoneRows(int bone, int clipId, float phase, out vec4 r0, out vec4 r1, out vec4 r2)
{
    int b = clamp(bone, 0, max(u_boneCount - 1, 0));
    int c = clamp(clipId, 0, max(u_clipCount - 1, 0));
    float p = fract(phase);
    float fPos = p * float(max(u_framesPerClip, 1));
    int f0 = int(floor(fPos)) % max(u_framesPerClip, 1);
    int f1 = (f0 + 1) % max(u_framesPerClip, 1);
    float t = fPos - floor(fPos);
    int y0 = c * u_framesPerClip + f0;
    int y1 = c * u_framesPerClip + f1;
    int x = b * 3;
    r0 = mix(texelFetch(u_poseTex, ivec2(x + 0, y0), 0), texelFetch(u_poseTex, ivec2(x + 0, y1), 0), t);
    r1 = mix(texelFetch(u_poseTex, ivec2(x + 1, y0), 0), texelFetch(u_poseTex, ivec2(x + 1, y1), 0), t);
    r2 = mix(texelFetch(u_poseTex, ivec2(x + 2, y0), 0), texelFetch(u_poseTex, ivec2(x + 2, y1), 0), t);
}

mat3 rotYawPitch(float yaw, float pitch)
{
    // Z-up right-handed rotZ(yaw) * rotX(pitch) (GLSL column-major).
    float cy = cos(yaw), sy = sin(yaw);
    float cp = cos(pitch), sp = sin(pitch);
    return mat3(
        cy,       sy,       0.0,
       -sy * cp,  cy * cp,  sp,
        sy * sp, -cy * sp,  cp
    );
}

void main()
{
    int base = gl_InstanceID * 7;
    vec4 xf0 = texelFetch(u_instances, base + 0);
    vec4 xf1 = texelFetch(u_instances, base + 1);
    vec4 xf2 = texelFetch(u_instances, base + 2);
    vec4 anim = texelFetch(u_instances, base + 3);
    vec4 ctrl = texelFetch(u_instances, base + 4);
    v_tint = texelFetch(u_instances, base + 5);
    v_light = texelFetch(u_instances, base + 6);

    int clipA = int(anim.x + 0.5);
    int clipB = int(anim.y + 0.5);
    float blend = clamp(ctrl.x, 0.0, 1.0);
    float headYaw = ctrl.y;
    float headPitch = ctrl.z;
    int flags = int(ctrl.w + 0.5);

    vec3 localPos = a_pos * u_bodyScale;
    if ((flags & 1) != 0 && a_matSlot > 1.5 && a_matSlot < 2.5) {
        localPos.z += sin(anim.z * 25.1327) * 0.025;
    }

    vec3 neckPivot = u_neckPivot * u_bodyScale;
    vec3 headPivot = u_headPivot * u_bodyScale;

    vec4 pPos = vec4(0.0);
    vec3 pNorm = vec3(0.0);
    float wSum = max(a_boneWt.x + a_boneWt.y + a_boneWt.z + a_boneWt.w, 1e-5);
    vec4 weights = a_boneWt / wSum;
    vec4 bIdx = a_boneIdx;
    for (int i = 0; i < 4; ++i) {
        float w = weights[i];
        if (w <= 0.0)
            continue;
        int bi = int(bIdx[i] + 0.5);
        vec4 a0, a1, a2, b0, b1, b2;
        fetchBoneRows(bi, clipA, anim.z, a0, a1, a2);
        fetchBoneRows(bi, clipB, anim.w, b0, b1, b2);
        vec4 r0 = mix(a0, b0, blend);
        vec4 r1 = mix(a1, b1, blend);
        vec4 r2 = mix(a2, b2, blend);
        vec3 sp = vec3(dot(r0, vec4(localPos, 1.0)), dot(r1, vec4(localPos, 1.0)), dot(r2, vec4(localPos, 1.0)));
        vec3 sn = vec3(dot(r0.xyz, a_norm), dot(r1.xyz, a_norm), dot(r2.xyz, a_norm));
        if (bi == u_neckBone) {
            mat3 hp = rotYawPitch(headYaw * 0.4, headPitch * 0.4);
            sp = neckPivot + hp * (sp - neckPivot);
            sn = hp * sn;
        } else if (bi == u_headBone) {
            mat3 hp = rotYawPitch(headYaw * 0.6, headPitch * 0.6);
            sp = headPivot + hp * (sp - headPivot);
            sn = hp * sn;
        }
        pPos += vec4(sp, 1.0) * w;
        pNorm += sn * w;
    }

    vec3 worldPos = vec3(dot(xf0, pPos), dot(xf1, pPos), dot(xf2, pPos));
    vec3 worldNorm = vec3(dot(xf0.xyz, pNorm), dot(xf1.xyz, pNorm), dot(xf2.xyz, pNorm));
    v_norm = normalize(length(worldNorm) > 1e-5 ? worldNorm : vec3(0.0, 0.0, 1.0));
    v_uv = vec2(a_uv.x + u_outfitUOffset, a_uv.y);
    v_matSlot = a_matSlot;

    vec4 viewPos = u_mv * vec4(worldPos, 1.0);
    v_viewDist = length(viewPos.xyz);
    v_alpha = 1.0 - smoothstep(u_farStart, u_farEnd, v_viewDist);
    gl_Position = u_mvp * vec4(worldPos, 1.0);
}
)";

const char* const kActorFS = R"(#version 150
uniform sampler2D u_albedo;
uniform sampler2D u_mask;
uniform sampler2D u_helmetTex;
uniform int u_hasHelmetTex;
uniform vec3 u_helmetTint;
uniform vec4 u_accentPrimary;
uniform vec4 u_accentSecondary;
uniform vec3 u_ambient;
uniform vec3 u_fogColor;
uniform float u_fogDensity;

in vec3 v_norm;
in vec2 v_uv;
in vec4 v_tint;
in vec4 v_light;
in float v_viewDist;
in float v_alpha;
in float v_matSlot;

out vec4 o_color;

void main()
{
    if (v_alpha <= 0.01)
        discard;
    vec3 tinted;
    float outAlpha;
    if (u_hasHelmetTex != 0 && v_matSlot > 1.5) {
        // PA<0..7>Skull.3dsN carries its own helmet UV space (Vac<0..7>Helmet.png / PA<0..7>Helmet0.png) separate from the body suit sheet.
        vec4 hTex = texture(u_helmetTex, v_uv);
        if (hTex.a <= 0.05)
            discard;
        tinted = hTex.rgb * u_helmetTint;
        outAlpha = hTex.a;
    } else {
        vec4 base = texture(u_albedo, v_uv);
        if (base.a <= 0.05)
            discard;
        vec3 m = texture(u_mask, v_uv).rgb;
        tinted = base.rgb;
        tinted = mix(tinted, tinted * u_accentPrimary.rgb, m.r);
        tinted = mix(tinted, tinted * u_accentSecondary.rgb, m.g);
        tinted = mix(tinted, tinted * v_tint.rgb, m.b);
        outAlpha = base.a;
    }

    vec3 n = normalize(v_norm);
    float ndl = max(dot(n, normalize(vec3(0.45, 0.35, 0.82))), 0.0);
    // Light-space shadow attenuation awaits verified cascade VP offsets in builds.h.
    float shadow = 1.0;

    vec3 amb = (v_light.a >= 0.0) ? v_light.rgb : u_ambient;
    vec3 lit = amb + vec3(0.45 * ndl * shadow);
    vec3 color = tinted * lit;
    float fogFactor = clamp(1.0 - exp(-u_fogDensity * v_viewDist), 0.0, 1.0);
    color = mix(color, u_fogColor, fogFactor);
    o_color = vec4(color, outAlpha * v_tint.a * v_alpha);
}
)";

const char* const kShadowVS = R"(#version 150
uniform mat4 u_mvp;
uniform samplerBuffer u_instances;
uniform sampler2D u_poseTex;
uniform int u_boneCount;
uniform int u_clipCount;
uniform int u_framesPerClip;
uniform int u_neckBone;
uniform int u_headBone;
uniform float u_bodyScale;

in vec3 a_pos;
in vec3 a_norm;
in vec2 a_uv;
in vec4 a_boneIdx;
in vec4 a_boneWt;
in float a_matSlot;

void fetchBoneRows(int bone, int clipId, float phase, out vec4 r0, out vec4 r1, out vec4 r2)
{
    int b = clamp(bone, 0, max(u_boneCount - 1, 0));
    int c = clamp(clipId, 0, max(u_clipCount - 1, 0));
    float p = fract(phase);
    float fPos = p * float(max(u_framesPerClip, 1));
    int f0 = int(floor(fPos)) % max(u_framesPerClip, 1);
    int f1 = (f0 + 1) % max(u_framesPerClip, 1);
    float t = fPos - floor(fPos);
    int y0 = c * u_framesPerClip + f0;
    int y1 = c * u_framesPerClip + f1;
    int x = b * 3;
    r0 = mix(texelFetch(u_poseTex, ivec2(x + 0, y0), 0), texelFetch(u_poseTex, ivec2(x + 0, y1), 0), t);
    r1 = mix(texelFetch(u_poseTex, ivec2(x + 1, y0), 0), texelFetch(u_poseTex, ivec2(x + 1, y1), 0), t);
    r2 = mix(texelFetch(u_poseTex, ivec2(x + 2, y0), 0), texelFetch(u_poseTex, ivec2(x + 2, y1), 0), t);
}

void main()
{
    int base = gl_InstanceID * 7;
    vec4 xf0 = texelFetch(u_instances, base + 0);
    vec4 xf1 = texelFetch(u_instances, base + 1);
    vec4 xf2 = texelFetch(u_instances, base + 2);
    vec4 anim = texelFetch(u_instances, base + 3);
    vec4 ctrl = texelFetch(u_instances, base + 4);
    int clipA = int(anim.x + 0.5);
    int clipB = int(anim.y + 0.5);
    float blend = clamp(ctrl.x, 0.0, 1.0);
    vec3 localPos = a_pos * u_bodyScale;
    vec4 pPos = vec4(0.0);
    float wSum = max(a_boneWt.x + a_boneWt.y + a_boneWt.z + a_boneWt.w, 1e-5);
    vec4 weights = a_boneWt / wSum;
    vec4 bIdx = a_boneIdx;
    for (int i = 0; i < 4; ++i) {
        float w = weights[i];
        if (w <= 0.0)
            continue;
        int bi = int(bIdx[i] + 0.5);
        vec4 a0, a1, a2, b0, b1, b2;
        fetchBoneRows(bi, clipA, anim.z, a0, a1, a2);
        fetchBoneRows(bi, clipB, anim.w, b0, b1, b2);
        vec4 r0 = mix(a0, b0, blend);
        vec4 r1 = mix(a1, b1, blend);
        vec4 r2 = mix(a2, b2, blend);
        vec3 sp = vec3(dot(r0, vec4(localPos, 1.0)), dot(r1, vec4(localPos, 1.0)), dot(r2, vec4(localPos, 1.0)));
        pPos += vec4(sp, 1.0) * w;
    }
    vec3 worldPos = vec3(dot(xf0, pPos), dot(xf1, pPos), dot(xf2, pPos));
    gl_Position = u_mvp * vec4(worldPos, 1.0);
}
)";

const char* const kShadowFS = R"(#version 150
void main()
{
}
)";

const char* const kPropVS = R"(#version 150
uniform mat4 u_mvp;
uniform samplerBuffer u_instances;

in vec3 a_pos;
in vec3 a_norm;

out vec3 v_norm;
out vec4 v_tint;
out vec4 v_light;

void main()
{
    int base = gl_InstanceID * 5;
    vec4 xf0 = texelFetch(u_instances, base + 0);
    vec4 xf1 = texelFetch(u_instances, base + 1);
    vec4 xf2 = texelFetch(u_instances, base + 2);
    v_tint = texelFetch(u_instances, base + 3);
    v_light = texelFetch(u_instances, base + 4);
    vec4 lp = vec4(a_pos, 1.0);
    vec3 wp = vec3(dot(xf0, lp), dot(xf1, lp), dot(xf2, lp));
    vec3 wn = vec3(dot(xf0.xyz, a_norm), dot(xf1.xyz, a_norm), dot(xf2.xyz, a_norm));
    v_norm = normalize(length(wn) > 1e-5 ? wn : vec3(0.0, 0.0, 1.0));
    gl_Position = u_mvp * vec4(wp, 1.0);
}
)";

const char* const kPropFS = R"(#version 150
uniform vec3 u_ambient;
in vec3 v_norm;
in vec4 v_tint;
in vec4 v_light;
out vec4 o_color;
void main()
{
    float ndl = max(dot(normalize(v_norm), normalize(vec3(0.45, 0.35, 0.82))), 0.0);
    vec3 amb = (v_light.a >= 0.0) ? v_light.rgb : u_ambient;
    o_color = vec4(v_tint.rgb * (amb + vec3(0.45 * ndl)), v_tint.a);
}
)";

GLuint compileShader(const ActorGlProcs& gl, GLenum type, const char* src)
{
    const GLuint sh = gl.CreateShader(type);
    if (!sh)
        return 0;
    gl.ShaderSource(sh, 1, &src, nullptr);
    gl.CompileShader(sh);
    GLint ok = 0;
    gl.GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        gl.DeleteShader(sh);
        return 0;
    }
    return sh;
}

GLuint linkActorProgram(const ActorGlProcs& gl, const char* vsSrc, const char* fsSrc, bool withSkinAttribs)
{
    const GLuint vs = compileShader(gl, GL_VERTEX_SHADER, vsSrc);
    const GLuint fs = compileShader(gl, GL_FRAGMENT_SHADER, fsSrc);
    if (!vs || !fs) {
        if (vs) gl.DeleteShader(vs);
        if (fs) gl.DeleteShader(fs);
        return 0;
    }
    const GLuint prog = gl.CreateProgram();
    gl.AttachShader(prog, vs);
    gl.AttachShader(prog, fs);
    gl.BindAttribLocation(prog, 0, "a_pos");
    gl.BindAttribLocation(prog, 1, "a_norm");
    if (withSkinAttribs) {
        gl.BindAttribLocation(prog, 2, "a_uv");
        gl.BindAttribLocation(prog, 3, "a_boneIdx");
        gl.BindAttribLocation(prog, 4, "a_boneWt");
        gl.BindAttribLocation(prog, 5, "a_matSlot");
    }
    gl.LinkProgram(prog);
    gl.DeleteShader(vs);
    gl.DeleteShader(fs);
    GLint linked = 0;
    gl.GetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        gl.DeleteProgram(prog);
        return 0;
    }
    return prog;
}

void destroyActorBuf(const ActorGlProcs& gl, ActorGlBuffer& b)
{
    if (b.helmetTex) gl.DeleteTextures(1, &b.helmetTex);
    if (b.customAlbedoTex) gl.DeleteTextures(1, &b.customAlbedoTex);
    if (b.poseTex) gl.DeleteTextures(1, &b.poseTex);
    if (b.ebo) gl.DeleteBuffers(1, &b.ebo);
    if (b.vbo) gl.DeleteBuffers(1, &b.vbo);
    if (b.vao) gl.DeleteVertexArrays(1, &b.vao);
    b = {};
}

void destroyOutfitTex(const ActorGlProcs& gl, OutfitGlTextures& t)
{
    if (t.mask) gl.DeleteTextures(1, &t.mask);
    if (t.albedo) gl.DeleteTextures(1, &t.albedo);
    t = {};
}

void destroyPropBuf(const ActorGlProcs& gl, PropGlBuffer& p)
{
    if (p.ebo) gl.DeleteBuffers(1, &p.ebo);
    if (p.vbo) gl.DeleteBuffers(1, &p.vbo);
    if (p.vao) gl.DeleteVertexArrays(1, &p.vao);
    p = {};
}

void destroyActorGlState(ActorGlState* st)
{
    if (!st)
        return;
    if (st->context && QOpenGLContext::currentContext() == st->context) {
        for (ActorGlBuffer& b : st->archetypes)
            destroyActorBuf(st->gl, b);
        for (OutfitGlTextures& t : st->outfits)
            destroyOutfitTex(st->gl, t);
        for (PropGlBuffer& p : st->props)
            destroyPropBuf(st->gl, p);
        if (st->zeroMaskTex) st->gl.DeleteTextures(1, &st->zeroMaskTex);
        if (st->whiteTex) st->gl.DeleteTextures(1, &st->whiteTex);
        if (st->propInstTex) st->gl.DeleteTextures(1, &st->propInstTex);
        if (st->propInstBuffer) st->gl.DeleteBuffers(1, &st->propInstBuffer);
        if (st->instTex) st->gl.DeleteTextures(1, &st->instTex);
        if (st->instBuffer) st->gl.DeleteBuffers(1, &st->instBuffer);
        if (st->propProgram) st->gl.DeleteProgram(st->propProgram);
        if (st->shadowProgram) st->gl.DeleteProgram(st->shadowProgram);
        if (st->program) st->gl.DeleteProgram(st->program);
    }
    st->archetypes.clear();
    st->outfits.clear();
    st->props.clear();
    st->program = 0;
    st->shadowProgram = 0;
    st->propProgram = 0;
}

ActorGlState* ensureActorGlState(const Actors* self, QOpenGLContext* ctx)
{
    auto& slot = actorGlStates()[self];
    if (slot && slot->context == ctx && slot->program)
        return slot.get();
    if (slot)
        destroyActorGlState(slot.get());
    auto st = std::make_shared<ActorGlState>();
    if (!st->gl.resolve(ctx)) {
        slot.reset();
        return nullptr;
    }
    st->context = ctx;
    const ActorGlProcs& gl = st->gl;
    // Guard all first-time init GL calls (including whiteTex/zeroMaskTex) so game state is untouched.
    const KeptGl keptInit(gl);
    st->program = linkActorProgram(gl, kActorVS, kActorFS, true);
    st->shadowProgram = linkActorProgram(gl, kShadowVS, kShadowFS, true);
    st->propProgram = linkActorProgram(gl, kPropVS, kPropFS, false);
    if (!st->program || !st->shadowProgram || !st->propProgram) {
        destroyActorGlState(st.get());
        slot.reset();
        return nullptr;
    }
    gl.GenBuffers(1, &st->instBuffer);
    gl.GenTextures(1, &st->instTex);
    gl.GenBuffers(1, &st->propInstBuffer);
    gl.GenTextures(1, &st->propInstTex);

    const uint8_t whitePx[4] = {255, 255, 255, 255};
    const uint8_t zeroPx[4] = {0, 0, 0, 255};
    gl.ActiveTexture(GL_TEXTURE0);
    gl.GenTextures(1, &st->whiteTex);
    gl.BindTexture(GL_TEXTURE_2D, st->whiteTex);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, whitePx);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl.GenTextures(1, &st->zeroMaskTex);
    gl.BindTexture(GL_TEXTURE_2D, st->zeroMaskTex);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, zeroPx);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    st->uMv = gl.GetUniformLocation(st->program, "u_mv");
    st->uMvp = gl.GetUniformLocation(st->program, "u_mvp");
    st->uInstances = gl.GetUniformLocation(st->program, "u_instances");
    st->uPoseTex = gl.GetUniformLocation(st->program, "u_poseTex");
    st->uBoneCount = gl.GetUniformLocation(st->program, "u_boneCount");
    st->uClipCount = gl.GetUniformLocation(st->program, "u_clipCount");
    st->uFramesPerClip = gl.GetUniformLocation(st->program, "u_framesPerClip");
    st->uNeckBone = gl.GetUniformLocation(st->program, "u_neckBone");
    st->uHeadBone = gl.GetUniformLocation(st->program, "u_headBone");
    st->uNeckPivot = gl.GetUniformLocation(st->program, "u_neckPivot");
    st->uHeadPivot = gl.GetUniformLocation(st->program, "u_headPivot");
    st->uOutfitUOffset = gl.GetUniformLocation(st->program, "u_outfitUOffset");
    st->uBodyScale = gl.GetUniformLocation(st->program, "u_bodyScale");
    st->uAlbedo = gl.GetUniformLocation(st->program, "u_albedo");
    st->uMask = gl.GetUniformLocation(st->program, "u_mask");
    st->uHelmetTex = gl.GetUniformLocation(st->program, "u_helmetTex");
    st->uHasHelmetTex = gl.GetUniformLocation(st->program, "u_hasHelmetTex");
    st->uHelmetTint = gl.GetUniformLocation(st->program, "u_helmetTint");
    st->uAccentPrimary = gl.GetUniformLocation(st->program, "u_accentPrimary");
    st->uAccentSecondary = gl.GetUniformLocation(st->program, "u_accentSecondary");
    st->uAmbient = gl.GetUniformLocation(st->program, "u_ambient");
    st->uFogColor = gl.GetUniformLocation(st->program, "u_fogColor");
    st->uFogDensity = gl.GetUniformLocation(st->program, "u_fogDensity");
    st->uFarStart = gl.GetUniformLocation(st->program, "u_farStart");
    st->uFarEnd = gl.GetUniformLocation(st->program, "u_farEnd");

    st->suMvp = gl.GetUniformLocation(st->shadowProgram, "u_mvp");
    st->suInstances = gl.GetUniformLocation(st->shadowProgram, "u_instances");
    st->suPoseTex = gl.GetUniformLocation(st->shadowProgram, "u_poseTex");
    st->suBoneCount = gl.GetUniformLocation(st->shadowProgram, "u_boneCount");
    st->suClipCount = gl.GetUniformLocation(st->shadowProgram, "u_clipCount");
    st->suFramesPerClip = gl.GetUniformLocation(st->shadowProgram, "u_framesPerClip");
    st->suNeckBone = gl.GetUniformLocation(st->shadowProgram, "u_neckBone");
    st->suHeadBone = gl.GetUniformLocation(st->shadowProgram, "u_headBone");
    st->suBodyScale = gl.GetUniformLocation(st->shadowProgram, "u_bodyScale");

    st->puMvp = gl.GetUniformLocation(st->propProgram, "u_mvp");
    st->puInstances = gl.GetUniformLocation(st->propProgram, "u_instances");
    st->puAmbient = gl.GetUniformLocation(st->propProgram, "u_ambient");

    ActorGlState* raw = st.get();
    slot = std::move(st);
    return raw;
}

void drainPendingGl(ActorGlState* st, const QVector<OsmArchetype>& freeArch, const QVector<uint64_t>& freeOutfits)
{
    if (!st)
        return;
    const ActorGlProcs& gl = st->gl;
    for (OsmArchetype a : freeArch) {
        auto it = st->archetypes.find(a);
        if (it != st->archetypes.end()) {
            destroyActorBuf(gl, it.value());
            st->archetypes.erase(it);
        }
    }
    for (uint64_t o : freeOutfits) {
        auto it = st->outfits.find(o);
        if (it != st->outfits.end()) {
            destroyOutfitTex(gl, it.value());
            st->outfits.erase(it);
        }
    }
}

bool isFiniteAffine12(const float m[12])
{
    for (int i = 0; i < 12; ++i)
        if (!std::isfinite(m[i]))
            return false;
    return true;
}

bool isFinite16d(const double m[16])
{
    for (int i = 0; i < 16; ++i)
        if (!std::isfinite(m[i]))
            return false;
    return true;
}

bool isNonZeroAffine12(const float m[12])
{
    if (!isFiniteAffine12(m))
        return false;
    const float mag = std::fabs(m[0]) + std::fabs(m[1]) + std::fabs(m[2]) +
                      std::fabs(m[4]) + std::fabs(m[5]) + std::fabs(m[6]) +
                      std::fabs(m[8]) + std::fabs(m[9]) + std::fabs(m[10]);
    return mag > 1e-4f;
}

void mul3x4(const float a[12], const float b[12], float out[12])
{
    out[0] = a[0] * b[0] + a[1] * b[4] + a[2] * b[8];
    out[1] = a[0] * b[1] + a[1] * b[5] + a[2] * b[9];
    out[2] = a[0] * b[2] + a[1] * b[6] + a[2] * b[10];
    out[3] = a[0] * b[3] + a[1] * b[7] + a[2] * b[11] + a[3];

    out[4] = a[4] * b[0] + a[5] * b[4] + a[6] * b[8];
    out[5] = a[4] * b[1] + a[5] * b[5] + a[6] * b[9];
    out[6] = a[4] * b[2] + a[5] * b[6] + a[6] * b[10];
    out[7] = a[4] * b[3] + a[5] * b[7] + a[6] * b[11] + a[7];

    out[8] = a[8] * b[0] + a[9] * b[4] + a[10] * b[8];
    out[9] = a[8] * b[1] + a[9] * b[5] + a[10] * b[9];
    out[10] = a[8] * b[2] + a[9] * b[6] + a[10] * b[10];
    out[11] = a[8] * b[3] + a[9] * b[7] + a[10] * b[11] + a[11];
}

void mulColMajor4(const double a[16], const double b[16], float out[16])
{
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 4; ++row) {
            double s = 0.0;
            for (int k = 0; k < 4; ++k)
                s += a[k * 4 + row] * b[col * 4 + k];
            out[col * 4 + row] = float(s);
        }
}

void eyeFromModelCol(const double model[16], float outEye[3])
{
    outEye[0] = float(-(model[0] * model[12] + model[1] * model[13] + model[2] * model[14]));
    outEye[1] = float(-(model[4] * model[12] + model[5] * model[13] + model[6] * model[14]));
    outEye[2] = float(-(model[8] * model[12] + model[9] * model[13] + model[10] * model[14]));
}

void unpackRgbaVec4(uint32_t rgba, float out[4])
{
    out[0] = float((rgba >> 24) & 0xffu) / 255.f;
    out[1] = float((rgba >> 16) & 0xffu) / 255.f;
    out[2] = float((rgba >> 8) & 0xffu) / 255.f;
    out[3] = float(rgba & 0xffu) / 255.f;
}

bool decodePngRgba(const QByteArray& bytes, QByteArray* outRgba, uint32_t* outW, uint32_t* outH)
{
    if (bytes.isEmpty() || !outRgba || !outW || !outH)
        return false;
    QImage img;
    if (!img.loadFromData(bytes, "PNG"))
        return false;
    if (img.width() <= 0 || img.height() <= 0 || img.width() > 2048 || img.height() > 2048)
        return false;
    img = img.convertToFormat(QImage::Format_RGBA8888);
    *outW = uint32_t(img.width());
    *outH = uint32_t(img.height());
    const int rowBytes = img.width() * 4;
    outRgba->resize(rowBytes * img.height());
    for (int y = 0; y < img.height(); ++y)
        std::memcpy(outRgba->data() + size_t(y) * size_t(rowBytes), img.constScanLine(y), size_t(rowBytes));
    return true;
}

QByteArray readRuntimeFile(const QString& path, uint32_t maxBytes)
{
    QFile f(path);
    if (!f.exists() || !f.open(QIODevice::ReadOnly))
        return {};
    if (f.size() <= 0 || uint64_t(f.size()) > uint64_t(maxBytes))
        return {};
    return f.read(qint64(maxBytes));
}

QByteArray compositeSkinAndOutfitPng(const QByteArray& baseSkinPng, const QByteArray& outfitPng,
                                     const QByteArray& maskPng, uint32_t* outW, uint32_t* outH)
{
    if (baseSkinPng.isEmpty() || outfitPng.isEmpty() || !outW || !outH)
        return {};
    QImage skin, outfit;
    if (!skin.loadFromData(baseSkinPng, "PNG") || !outfit.loadFromData(outfitPng, "PNG"))
        return {};
    if (skin.width() <= 0 || skin.height() <= 0 || outfit.width() <= 0 || outfit.height() <= 0)
        return {};
    const int w = std::min(2048, outfit.width());
    const int h = std::min(2048, outfit.height());
    skin = skin.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888);
    outfit = outfit.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888);
    QImage mask;
    if (!maskPng.isEmpty() && mask.loadFromData(maskPng, "PNG"))
        mask = mask.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888);

    QByteArray out(w * h * 4, '\0');
    uint8_t* dst = reinterpret_cast<uint8_t*>(out.data());
    for (int y = 0; y < h; ++y) {
        const uint8_t* sr = skin.constScanLine(y);
        const uint8_t* orow = outfit.constScanLine(y);
        const uint8_t* mr = mask.isNull() ? nullptr : mask.constScanLine(y);
        for (int x = 0; x < w; ++x) {
            const int i = x * 4;
            const float oa = float(orow[i + 3]) / 255.f;
            const float ma = mr ? std::min(1.f, (float(mr[i]) + float(mr[i + 1]) + float(mr[i + 2])) / 255.f) : 0.f;
            const float alpha = std::max(oa, ma * 0.85f);
            for (int c = 0; c < 3; ++c)
                dst[y * w * 4 + i + c] = uint8_t(std::clamp(float(sr[i + c]) * (1.f - alpha) + float(orow[i + c]) * alpha, 0.f, 255.f));
            dst[y * w * 4 + i + 3] = 255u;
        }
    }
    *outW = uint32_t(w);
    *outH = uint32_t(h);
    return out;
}

QString fixedText(const char* buf, size_t maxLen)
{
    size_t len = 0;
    while (len < maxLen && buf[len] != '\0')
        ++len;
    return QString::fromUtf8(buf, int(len)).trimmed();
}

// ---------------- .3dsN Binary Reader ----------------

struct Reader3ds
{
    const uint8_t* data = nullptr;
    size_t len = 0;
    size_t pos = 0;
    bool overflow = false;
    uint32_t chunkCount = 0;

    bool has(size_t n) const { return pos <= len && n <= len - pos; }
    uint8_t u8()
    {
        if (!has(1)) { overflow = true; return 0; }
        return data[pos++];
    }
    uint16_t u16()
    {
        if (!has(2)) { overflow = true; return 0; }
        uint16_t v = 0;
        std::memcpy(&v, data + pos, 2);
        pos += 2;
        return v;
    }
    uint32_t u32()
    {
        if (!has(4)) { overflow = true; return 0; }
        uint32_t v = 0;
        std::memcpy(&v, data + pos, 4);
        pos += 4;
        return v;
    }
    float f32()
    {
        if (!has(4)) { overflow = true; return 0.f; }
        float v = 0.f;
        std::memcpy(&v, data + pos, 4);
        pos += 4;
        return v;
    }
    QString cstr(size_t maxEnd)
    {
        const size_t start = pos;
        while (pos < maxEnd && pos < len && data[pos] != 0)
            ++pos;
        if (pos >= maxEnd || pos >= len) {
            overflow = true;
            return {};
        }
        const QString s = QString::fromLatin1(reinterpret_cast<const char*>(data + start), int(pos - start));
        ++pos;
        return s;
    }
};

bool read3dsGroup(Reader3ds& r, size_t end, Mesh3dsGroup* out)
{
    while (r.pos < end) {
        if (++r.chunkCount > kMax3dsChunks || r.pos + 6 > end)
            return false;
        const uint16_t id = r.u16();
        const uint32_t size = r.u32();
        if (r.overflow || size < 6u || size > end - (r.pos - 6))
            return false;
        const size_t bodyEnd = (r.pos - 6) + size;
        if (id == 0x4113) {
            out->name = r.cstr(bodyEnd);
            if (r.overflow)
                return false;
        } else if (id == 0x4114) {
            const uint16_t n = r.u16();
            if (r.overflow || size_t(n) * 16u > bodyEnd - r.pos)
                return false;
            out->points.reserve(int(n) * 3);
            out->weights.reserve(int(n));
            for (uint16_t i = 0; i < n; ++i) {
                const float x = r.f32(), y = r.f32(), z = r.f32(), w = r.f32();
                if (r.overflow || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || !std::isfinite(w))
                    return false;
                out->points << x << y << z;
                out->weights << w;
            }
        }
        r.pos = bodyEnd;
    }
    return true;
}

bool read3dsFaceList(Reader3ds& r, size_t end, Mesh3dsObject* obj)
{
    if (end - r.pos < 2)
        return false;
    const uint16_t faceCount = r.u16();
    // Each .3dsN face stores: 3 u16 indices + u16 flags + 3 vertex normals (3 * 3 * f32 = 36 bytes) = 44 bytes.
    if (size_t(faceCount) * 44u > end - r.pos)
        return false;
    obj->indices.reserve(int(faceCount) * 3);
    obj->normals.reserve(int(faceCount) * 9);
    for (uint16_t f = 0; f < faceCount; ++f) {
        const uint16_t i0 = r.u16(), i1 = r.u16(), i2 = r.u16();
        (void)r.u16(); // edge flags
        if (r.overflow)
            return false;
        float nrm[9];
        for (int k = 0; k < 9; ++k) {
            nrm[k] = r.f32();
            if (r.overflow || !std::isfinite(nrm[k]))
                return false;
        }
        obj->indices << i0 << i1 << i2;
        for (float nf : nrm)
            obj->normals << nf;
    }

    while (r.pos < end) {
        if (++r.chunkCount > kMax3dsChunks || r.pos + 6 > end)
            return false;
        const uint16_t id = r.u16();
        const uint32_t size = r.u32();
        if (r.overflow || size < 6u || size > end - (r.pos - 6))
            return false;
        const size_t bodyEnd = (r.pos - 6) + size;
        if (id == 0x4130) {
            const QString matName = r.cstr(bodyEnd);
            if (r.overflow || bodyEnd - r.pos < 2)
                return false;
            const uint16_t mCount = r.u16();
            if (size_t(mCount) * 2u > bodyEnd - r.pos)
                return false;
            QVector<uint16_t> faces;
            faces.reserve(int(mCount));
            for (uint16_t i = 0; i < mCount; ++i)
                faces.append(r.u16());
            if (!matName.isEmpty() && !faces.isEmpty())
                obj->materials.insert(matName, std::move(faces));
        }
        r.pos = bodyEnd;
    }
    return true;
}

bool read3dsMesh(Reader3ds& r, size_t end, Mesh3dsObject* obj)
{
    while (r.pos < end) {
        if (++r.chunkCount > kMax3dsChunks || r.pos + 6 > end)
            return false;
        const uint16_t id = r.u16();
        const uint32_t size = r.u32();
        if (r.overflow || size < 6u || size > end - (r.pos - 6))
            return false;
        const size_t bodyEnd = (r.pos - 6) + size;
        if (id == 0x4110) {
            if (bodyEnd - r.pos < 2)
                return false;
            const uint16_t n = r.u16();
            if (n > kMax3dsVertices || size_t(n) * 12u > bodyEnd - r.pos)
                return false;
            obj->positions.reserve(int(n) * 3);
            for (uint16_t i = 0; i < n; ++i) {
                const float x = r.f32(), y = r.f32(), z = r.f32();
                if (r.overflow || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
                    return false;
                obj->positions << x << y << z;
            }
        } else if (id == 0x4112) {
            Mesh3dsGroup g;
            if (!read3dsGroup(r, bodyEnd, &g))
                return false;
            obj->groups.append(std::move(g));
        } else if (id == 0x4120) {
            if (!read3dsFaceList(r, bodyEnd, obj))
                return false;
        } else if (id == 0x4140) {
            if (bodyEnd - r.pos < 2)
                return false;
            const uint16_t n = r.u16();
            if (size_t(n) * 8u > bodyEnd - r.pos)
                return false;
            obj->uvs.reserve(int(n) * 2);
            for (uint16_t i = 0; i < n; ++i) {
                const float u = r.f32(), v = r.f32();
                if (r.overflow || !std::isfinite(u) || !std::isfinite(v))
                    return false;
                obj->uvs << u << v;
            }
        }
        r.pos = bodyEnd;
    }

    const uint32_t vertCount = uint32_t(obj->positions.size() / 3);
    for (uint16_t idx : qAsConst(obj->indices)) {
        if (uint32_t(idx) >= vertCount)
            return false;
    }
    return true;
}

uint8_t guessBoneForPieceName(const QString& pieceName)
{
    const QString low = pieceName.toLower();
    const bool isLeft = low.contains(QStringLiteral("left")) || low.contains(QStringLiteral("_l."));
    if (low.contains(QStringLiteral("skull")) || low.contains(QStringLiteral("head"))) return 7u;
    if (low.contains(QStringLiteral("neck"))) return 8u;
    if (low.contains(QStringLiteral("hand"))) return isLeft ? 23u : 26u;
    if (low.contains(QStringLiteral("arm"))) return isLeft ? 25u : 28u;
    if (low.contains(QStringLiteral("foot"))) return isLeft ? 41u : 44u;
    if (low.contains(QStringLiteral("leg"))) return isLeft ? 43u : 46u;
    if (low.contains(QStringLiteral("tail"))) return 17u;
    return 1u; // torso / pelvis root
}

bool loadDna3FromQtResources(const SpeciesMapping& sm, const OutfitSpec& outfit,
                             const QString& modId, const QString& outfitPack, const QString& outfitTexOverride,
                             const mods::Packs* packs,
                             QVector<float>& outPos, QVector<float>& outNorm, QVector<float>& outUv,
                             QVector<uint32_t>& outIdx, QVector<uint8_t>& outBoneIdx, QVector<uint8_t>& outBoneWt,
                             QVector<float>& outMatSlot,
                             QByteArray& outCompositeRgba, uint32_t& outCompW, uint32_t& outCompH,
                             QByteArray& outHelmetRgba, uint32_t& outHelmetW, uint32_t& outHelmetH)
{
    static QMutex resLock;
    static bool scanned = false;
    static QStringList all3dsN;
    {
        QMutexLocker locked(&resLock);
        if (!scanned) {
            scanned = true;
            QDirIterator it(QStringLiteral(":/"), QStringList{QStringLiteral("*.3dsN")},
                            QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext())
                all3dsN.append(it.next());
            all3dsN.sort();
        }
    }
    if (all3dsN.isEmpty())
        return false;

    const int skinIdx = std::clamp(sm.skinFamily, 0, 7);
    const QString skinType = sm.skinFamily == 1 ? QStringLiteral("Exo")
                             : sm.skinFamily == 2 ? QStringLiteral("Scales")
                             : sm.skinFamily == 3 ? QStringLiteral("FurFeathers")
                             : QStringLiteral("Skin");
    const QString pieceSkinKey = outfit.isArmoredSuit ? QString::number(skinIdx) : skinType;

    QStringList chosen;
    QSet<QString> pickedRoles;
    for (const QString& path : qAsConst(all3dsN)) {
        const QString base = path.section(QLatin1Char('/'), -1);
        const QString roleKey = Actors::dna3PieceRoleKey(base, pieceSkinKey, outfit.isArmoredSuit);
        if (roleKey.isEmpty() || pickedRoles.contains(roleKey))
            continue;
        chosen.append(path);
        pickedRoles.insert(roleKey);
        if (chosen.size() >= 16)
            break;
    }
    if (chosen.isEmpty())
        return false;

    struct WeldKey
    {
        uint32_t p[3], n[3], u[2];
        uint8_t bone;
        bool operator==(const WeldKey& o) const
        {
            return bone == o.bone && std::memcmp(p, o.p, sizeof p) == 0 &&
                   std::memcmp(n, o.n, sizeof n) == 0 && std::memcmp(u, o.u, sizeof u) == 0;
        }
    };
    auto hashWeld = [](const WeldKey& k) -> size_t {
        size_t h = size_t(k.bone);
        for (uint32_t x : k.p) h = h * 1315423911u ^ size_t(x);
        for (uint32_t x : k.n) h = h * 2654435761u ^ size_t(x);
        for (uint32_t x : k.u) h = h * 16777619u ^ size_t(x);
        return h;
    };
    std::unordered_map<WeldKey, uint32_t, decltype(hashWeld)> weld(256, hashWeld);
    outPos.clear(); outNorm.clear(); outUv.clear(); outIdx.clear();
    outBoneIdx.clear(); outBoneWt.clear(); outMatSlot.clear();

    // Flip CW OpenShores faces to CCW (i0, i2, i1) for OpenGL front-face culling.
    for (const QString& path : qAsConst(chosen)) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const QByteArray bytes = f.read(Actors::kMaxAssetBytes);
        Mesh3dsData md;
        if (!Actors::parse3dsN(bytes, &md))
            continue;
        const QString base = path.section(QLatin1Char('/'), -1);
        const uint8_t defaultBone = guessBoneForPieceName(base);
        const float slotTag = Actors::dna3MatSlotForPiece(base, outfit.isArmoredSuit);
        // Align piece origin to its ConnectPt vertex group (if present) so standing FK joints weld cleanly.
        float cOff[3] = {0.f, 0.f, 0.f};
        for (const Mesh3dsObject& obj : qAsConst(md.objects)) {
            bool foundConnect = false;
            for (const Mesh3dsGroup& g : qAsConst(obj.groups)) {
                if (g.name.compare(QStringLiteral("ConnectPt"), Qt::CaseInsensitive) == 0 && g.points.size() >= 3) {
                    const int n = g.points.size() / 3;
                    for (int k = 0; k < n; ++k) {
                        cOff[0] += g.points[k * 3 + 0];
                        cOff[1] += g.points[k * 3 + 1];
                        cOff[2] += g.points[k * 3 + 2];
                    }
                    cOff[0] /= float(n);
                    cOff[1] /= float(n);
                    cOff[2] /= float(n);
                    foundConnect = true;
                    break;
                }
            }
            if (foundConnect)
                break;
        }
        // Rest-frame joint anchor matching buildDefaultHumanStandRig (waist origin, +Y ahead, +Z up).
        float jRest[3] = {0.f, 0.f, 0.f};
        switch (defaultBone) {
        case 1u:  jRest[1] = 0.0f;  break; // torso base
        case 7u:  jRest[1] = 2.35f; break; // head center
        case 8u:  jRest[1] = 1.75f; break; // neck base
        case 23u: jRest[0] = -0.82f; jRest[1] = 3.50f; break; // left hand
        case 25u: jRest[0] = -0.82f; jRest[1] = 1.60f; break; // left arm
        case 26u: jRest[0] =  0.82f; jRest[1] = 3.50f; break; // right hand
        case 28u: jRest[0] =  0.82f; jRest[1] = 1.60f; break; // right arm
        case 41u: jRest[0] = -0.38f; jRest[1] = 2.65f; break; // left foot
        case 43u: jRest[0] = -0.38f; jRest[1] = 0.0f;  break; // left leg
        case 44u: jRest[0] =  0.38f; jRest[1] = 2.65f; break; // right foot
        case 46u: jRest[0] =  0.38f; jRest[1] = 0.0f;  break; // right leg
        default: break;
        }
        for (const Mesh3dsObject& obj : qAsConst(md.objects)) {
            const uint32_t idxCount = uint32_t(obj.indices.size());
            const bool hasUv = uint32_t(obj.uvs.size()) >= uint32_t(obj.positions.size() / 3) * 2u;
            for (uint32_t t = 0; t + 2u < idxCount; t += 3u) {
                const uint32_t order[3] = {t, t + 2u, t + 1u};
                for (uint32_t ci : order) {
                    const uint32_t vi = uint32_t(obj.indices[int(ci)]);
                    const float px = obj.positions[int(vi * 3u + 0u)] - cOff[0] + jRest[0];
                    const float py = obj.positions[int(vi * 3u + 1u)] - cOff[1] + jRest[1];
                    const float pz = obj.positions[int(vi * 3u + 2u)] - cOff[2] + jRest[2];
                    const float nx = obj.normals[int(ci * 3u + 0u)];
                    const float ny = obj.normals[int(ci * 3u + 1u)];
                    const float nz = obj.normals[int(ci * 3u + 2u)];
                    const float u = hasUv ? obj.uvs[int(vi * 2u + 0u)] : 0.f;
                    const float v = hasUv ? obj.uvs[int(vi * 2u + 1u)] : 0.f;
                    WeldKey wk = {};
                    std::memcpy(&wk.p[0], &px, 4); std::memcpy(&wk.p[1], &py, 4); std::memcpy(&wk.p[2], &pz, 4);
                    std::memcpy(&wk.n[0], &nx, 4); std::memcpy(&wk.n[1], &ny, 4); std::memcpy(&wk.n[2], &nz, 4);
                    std::memcpy(&wk.u[0], &u, 4); std::memcpy(&wk.u[1], &v, 4);
                    wk.bone = defaultBone;
                    const auto wit = weld.find(wk);
                    if (wit != weld.end()) {
                        outIdx.append(wit->second);
                    } else {
                        const uint32_t nv = uint32_t(outPos.size() / 3);
                        weld.emplace(wk, nv);
                        outPos << px << py << pz;
                        outNorm << nx << ny << nz;
                        outUv << u << v;
                        outBoneIdx << defaultBone << 0u << 0u << 0u;
                        outBoneWt << 255u << 0u << 0u << 0u;
                        outMatSlot << slotTag;
                        outIdx.append(nv);
                    }
                }
            }
        }
    }

    if (outPos.isEmpty() || outIdx.isEmpty())
        return false;

    const QString texDir = QCoreApplication::applicationDirPath() + QStringLiteral("/tex/");
    QByteArray basePng;
    if (outfit.isArmoredSuit) {
        basePng = readRuntimeFile(texDir + Actors::suitBaseTexFile(outfit.outfitId), Actors::kMaxAssetBytes);
        if (basePng.isEmpty() && outfit.outfitId != uint32_t(OSM_OUTFIT_VACSUIT))
            basePng = readRuntimeFile(texDir + Actors::suitBaseTexFile(OSM_OUTFIT_VACSUIT), Actors::kMaxAssetBytes);
    } else {
        basePng = readRuntimeFile(texDir + skinType + QStringLiteral(".png"), Actors::kMaxAssetBytes);
    }
    if (!basePng.isEmpty()) {
        Actors::resolveAlbedoRgba(basePng, outfit, modId, outfitPack, outfitTexOverride, packs,
                                  &outCompositeRgba, &outCompW, &outCompH);
    }
    if (outfit.isArmoredSuit) {
        QByteArray helmetPng = readRuntimeFile(texDir + Actors::helmetTexFileForSkin(skinIdx, outfit.outfitId),
                                               Actors::kMaxAssetBytes);
        if (helmetPng.isEmpty() && outfit.outfitId != uint32_t(OSM_OUTFIT_VACSUIT)) {
            helmetPng = readRuntimeFile(texDir + Actors::helmetTexFileForSkin(skinIdx, OSM_OUTFIT_VACSUIT),
                                        Actors::kMaxAssetBytes);
        }
        if (!helmetPng.isEmpty())
            decodePngRgba(helmetPng, &outHelmetRgba, &outHelmetW, &outHelmetH);
    }
    return true;
}

// Compact procedural humanoid proxy used ONLY when running headless tests without libAuBodyPartsRes.dll.
void buildProxyHumanoid(QVector<float>& outPos, QVector<float>& outNorm, QVector<float>& outUv,
                        QVector<uint32_t>& outIdx, QVector<uint8_t>& outBoneIdx, QVector<uint8_t>& outBoneWt,
                        QVector<float>& outMatSlot)
{
    struct Box { float cx, cy, cz, hx, hy, hz; uint8_t bone; float slot; };
    const Box boxes[] = {
        {0.f, 0.f, 3.0f, 0.65f, 0.35f, 1.15f, 1u, 1.f},
        {0.f, 0.f, 4.9f, 0.38f, 0.38f, 0.48f, 7u, 2.f},
        {0.f, 0.f, 1.1f, 0.50f, 0.30f, 0.90f, 0u, 1.f},
        {-0.95f, 0.f, 3.1f, 0.22f, 0.22f, 0.95f, 23u, 1.f},
        {0.95f, 0.f, 3.1f, 0.22f, 0.22f, 0.95f, 26u, 1.f},
    };
    const int kBoxVerts = 8;
    const uint32_t kCubeIdx[36] = {
        0, 1, 2, 0, 2, 3, 4, 6, 5, 4, 7, 6,
        0, 4, 5, 0, 5, 1, 2, 6, 7, 2, 7, 3,
        0, 3, 7, 0, 7, 4, 1, 5, 6, 1, 6, 2,
    };
    outPos.clear(); outNorm.clear(); outUv.clear(); outIdx.clear();
    outBoneIdx.clear(); outBoneWt.clear(); outMatSlot.clear();
    for (const Box& b : boxes) {
        const uint32_t base = uint32_t(outPos.size() / 3);
        for (int i = 0; i < kBoxVerts; ++i) {
            const float sx = (i & 1) ? 1.f : -1.f;
            const float sy = (i & 2) ? 1.f : -1.f;
            const float sz = (i & 4) ? 1.f : -1.f;
            outPos << b.cx + sx * b.hx << b.cy + sy * b.hy << b.cz + sz * b.hz;
            const float invL = 1.f / std::sqrt(3.f);
            outNorm << sx * invL << sy * invL << sz * invL;
            outUv << ((i & 1) ? 0.24f : 0.01f) << ((i & 4) ? 0.95f : 0.05f);
            outBoneIdx << b.bone << 0u << 0u << 0u;
            outBoneWt << 255u << 0u << 0u << 0u;
            outMatSlot << b.slot;
        }
        for (uint32_t ci : kCubeIdx)
            outIdx << (base + ci);
    }
}

void fillIdentityPoseTable(uint32_t boneCount, uint32_t clipCount, uint32_t framesPerClip, QVector<float>& outRgba32f)
{
    const uint32_t texW = boneCount * 3u;
    const uint32_t texH = clipCount * framesPerClip;
    outRgba32f.fill(0.f, int(texW * texH * 4u));
    for (uint32_t y = 0; y < texH; ++y) {
        for (uint32_t b = 0; b < boneCount; ++b) {
            const size_t base = (size_t(y) * size_t(texW) + size_t(b) * 3u) * 4u;
            outRgba32f[int(base + 0)] = 1.f;
            outRgba32f[int(base + 5)] = 1.f;
            outRgba32f[int(base + 10)] = 1.f;
        }
    }
}

void writeBonePoseRow(QVector<float>& poseTex, uint32_t boneCount, uint32_t rowY, const float* bones12, uint32_t writeBones)
{
    const uint32_t texW = boneCount * 3u;
    const uint32_t n = std::min(boneCount, writeBones);
    for (uint32_t b = 0; b < n; ++b) {
        const size_t dst = (size_t(rowY) * size_t(texW) + size_t(b) * 3u) * 4u;
        std::memcpy(poseTex.data() + dst, bones12 + size_t(b) * 12u, 12u * sizeof(float));
    }
}

void writeLocalAboutPivot(const float delta[12], float px, float py, float pz, float out[12])
{
    const float d00 = delta[0], d01 = delta[1], d02 = delta[2], tx = delta[3];
    const float d10 = delta[4], d11 = delta[5], d12 = delta[6], ty = delta[7];
    const float d20 = delta[8], d21 = delta[9], d22 = delta[10], tz = delta[11];
    out[0] = d00; out[1] = d01; out[2] = d02;
    out[3] = px + tx - (d00 * px + d01 * py + d02 * pz);
    out[4] = d10; out[5] = d11; out[6] = d12;
    out[7] = py + ty - (d10 * px + d11 * py + d12 * pz);
    out[8] = d20; out[9] = d21; out[10] = d22;
    out[11] = pz + tz - (d20 * px + d21 * py + d22 * pz);
}

void writeRotXAboutJoint(float restJoint[3], float targetWorld[3], float angleRad, float out[12])
{
    const float c = std::cos(angleRad);
    const float s = std::sin(angleRad);
    // R_x(angle) * (p - restJoint) + targetWorld
    out[0] = 1.f; out[1] = 0.f; out[2] = 0.f;
    out[3] = targetWorld[0] - restJoint[0];
    out[4] = 0.f; out[5] = c; out[6] = -s;
    out[7] = targetWorld[1] - (c * restJoint[1] - s * restJoint[2]);
    out[8] = 0.f; out[9] = s; out[10] = c;
    out[11] = targetWorld[2] - (s * restJoint[1] + c * restJoint[2]);
}

void buildDefaultHumanStandRig(float outBones[Actors::kCanonicalBoneCount * 12u],
                               float outPivots[Actors::kCanonicalBoneCount * 3u])
{
    constexpr float kHipZ = 2.95f;
    constexpr float kPiOver2 = 1.57079632679f;
    for (uint32_t b = 0; b < Actors::kCanonicalBoneCount; ++b) {
        std::memcpy(outBones + size_t(b) * 12u, kIdentity3x4, sizeof kIdentity3x4);
        outBones[b * 12u + 11u] = kHipZ;
        outPivots[b * 3u + 0u] = 0.f;
        outPivots[b * 3u + 1u] = 0.f;
        outPivots[b * 3u + 2u] = kHipZ;
    }
    // Torso, neck, head stand straight up (+Y rest -> +Z standing).
    float torsoR[3] = {0.f, 0.f, 0.f}, torsoW[3] = {0.f, 0.f, kHipZ};
    for (uint32_t b = 0; b < 7u; ++b)
        writeRotXAboutJoint(torsoR, torsoW, kPiOver2, outBones + size_t(b) * 12u);
    float neckR[3] = {0.f, 1.75f, 0.f}, neckW[3] = {0.f, 0.f, kHipZ + 1.75f};
    for (uint32_t b = 8; b <= 11; ++b) {
        writeRotXAboutJoint(neckR, neckW, kPiOver2, outBones + size_t(b) * 12u);
        outPivots[b * 3u + 0u] = neckW[0];
        outPivots[b * 3u + 1u] = neckW[1];
        outPivots[b * 3u + 2u] = neckW[2];
    }
    float headR[3] = {0.f, 2.35f, 0.f}, headW[3] = {0.f, 0.f, kHipZ + 2.35f};
    writeRotXAboutJoint(headR, headW, kPiOver2, outBones + 7u * 12u);
    outPivots[7u * 3u + 0u] = headW[0];
    outPivots[7u * 3u + 1u] = headW[1];
    outPivots[7u * 3u + 2u] = headW[2];

    // Arms hang down (-Z) from shoulders; legs hang down (-Z) from hips; feet stay flat (+Y).
    for (int side = 0; side < 2; ++side) {
        const float sx = side == 0 ? -0.82f : 0.82f;
        float shR[3] = {sx, 1.60f, 0.f}, shW[3] = {sx, 0.f, kHipZ + 1.60f};
        float elR[3] = {sx, 2.55f, 0.f}, elW[3] = {sx, 0.f, kHipZ + 0.65f};
        float wrR[3] = {sx, 3.50f, 0.f}, wrW[3] = {sx, 0.f, kHipZ - 0.30f};
        const uint32_t aBase = 23u + uint32_t(side) * 3u;
        writeRotXAboutJoint(shR, shW, -kPiOver2, outBones + size_t(aBase + 2u) * 12u);
        writeRotXAboutJoint(elR, elW, -kPiOver2, outBones + size_t(aBase + 1u) * 12u);
        writeRotXAboutJoint(wrR, wrW, -kPiOver2, outBones + size_t(aBase + 0u) * 12u);
        std::memcpy(outPivots + size_t(aBase + 2u) * 3u, shW, sizeof shW);
        std::memcpy(outPivots + size_t(aBase + 1u) * 3u, elW, sizeof elW);
        std::memcpy(outPivots + size_t(aBase + 0u) * 3u, wrW, sizeof wrW);

        const float hx = side == 0 ? -0.38f : 0.38f;
        float hpR[3] = {hx, 0.0f, 0.f}, hpW[3] = {hx, 0.f, kHipZ};
        float knR[3] = {hx, 1.32f, 0.f}, knW[3] = {hx, 0.f, kHipZ - 1.32f};
        float akR[3] = {hx, 2.65f, 0.f}, akW[3] = {hx, 0.f, kHipZ - 2.65f};
        const uint32_t lBase = 41u + uint32_t(side) * 3u;
        writeRotXAboutJoint(hpR, hpW, -kPiOver2, outBones + size_t(lBase + 2u) * 12u);
        writeRotXAboutJoint(knR, knW, -kPiOver2, outBones + size_t(lBase + 1u) * 12u);
        writeRotXAboutJoint(akR, akW, 0.f, outBones + size_t(lBase + 0u) * 12u);
        std::memcpy(outPivots + size_t(lBase + 2u) * 3u, hpW, sizeof hpW);
        std::memcpy(outPivots + size_t(lBase + 1u) * 3u, knW, sizeof knW);
        std::memcpy(outPivots + size_t(lBase + 0u) * 3u, akW, sizeof akW);
    }
}

} // namespace

// ---------------- ArchetypeLruCache ----------------

ArchetypeLruCache::ArchetypeLruCache(uint64_t maxBytes)
    : m_maxBytes(maxBytes)
{
}

QVector<uint64_t> ArchetypeLruCache::put(uint64_t key, uint64_t bytes)
{
    QVector<uint64_t> evicted;
    if (bytes > m_maxBytes)
        return evicted;

    const auto existing = m_map.find(key);
    if (existing != m_map.end()) {
        m_totalBytes -= existing->second->second;
        m_order.erase(existing->second);
        m_map.erase(existing);
    }

    while (!m_order.empty() && m_totalBytes + bytes > m_maxBytes) {
        const auto tail = m_order.back();
        m_totalBytes -= tail.second;
        evicted.append(tail.first);
        m_map.erase(tail.first);
        m_order.pop_back();
    }

    m_order.emplace_front(key, bytes);
    m_map[key] = m_order.begin();
    m_totalBytes += bytes;
    return evicted;
}

bool ArchetypeLruCache::touch(uint64_t key)
{
    const auto it = m_map.find(key);
    if (it == m_map.end())
        return false;
    m_order.splice(m_order.begin(), m_order, it->second);
    return true;
}

bool ArchetypeLruCache::remove(uint64_t key)
{
    const auto it = m_map.find(key);
    if (it == m_map.end())
        return false;
    m_totalBytes -= it->second->second;
    m_order.erase(it->second);
    m_map.erase(it);
    return true;
}

bool ArchetypeLruCache::contains(uint64_t key) const
{
    return m_map.find(key) != m_map.end();
}

void ArchetypeLruCache::clear()
{
    m_order.clear();
    m_map.clear();
    m_totalBytes = 0;
}

// ---------------- Actors static helpers ----------------

int Actors::canonicalClipIndexForFile(const QString& file)
{
    QString stem = file.section(QLatin1Char('/'), -1).section(QLatin1Char('\\'), -1).toLower();
    if (stem.endsWith(QStringLiteral(".osma")))
        stem.chop(5);
    if (stem.startsWith(QStringLiteral("anim_")))
        stem.remove(0, 5);
    for (uint32_t i = 0; i < kCanonicalClipCount; ++i) {
        if (stem == QLatin1String(kCanonicalClipNames[i]))
            return int(i);
    }
    return -1;
}

bool Actors::shouldHideForCloak(bool aboard, float amount, float mode)
{
    return !aboard && mode < 1.5f && amount >= 0.5f;
}

QString Actors::dna3PieceRoleKey(const QString& fileName, const QString& skinType, bool isArmoredSuit)
{
    const QString base = fileName.section(QLatin1Char('/'), -1).section(QLatin1Char('\\'), -1);
    if (base.isEmpty() || base.contains(QStringLiteral("Missing"), Qt::CaseInsensitive))
        return {};
    const bool isPa = base.startsWith(QStringLiteral("PA"));
    if (isArmoredSuit != isPa)
        return {};
    if (!isArmoredSuit && !base.startsWith(QLatin1Char('0')))
        return {};

    const QString low = base.toLower();
    if (isArmoredSuit && low.contains(QStringLiteral("skull"))) {
        QString wantDigit;
        const QString stLow = skinType.trimmed().toLower();
        if (stLow.size() == 1 && stLow[0] >= QLatin1Char('0') && stLow[0] <= QLatin1Char('7'))
            wantDigit = stLow;
        else if (stLow == QStringLiteral("skin"))
            wantDigit = QStringLiteral("0");
        else if (stLow == QStringLiteral("exo"))
            wantDigit = QStringLiteral("1");
        else if (stLow == QStringLiteral("scales"))
            wantDigit = QStringLiteral("2");
        else if (stLow == QStringLiteral("furfeathers"))
            wantDigit = QStringLiteral("3");
        else
            return {};
        const QString want = QStringLiteral("pa") + wantDigit + QStringLiteral("skull");
        if (!low.startsWith(want))
            return {};
        if (low.size() > want.size() && low.at(want.size()).isLetter())
            return {};
        return QStringLiteral("skull");
    }

    auto sideSuffix = [&low]() -> QString {
        if (low.contains(QStringLiteral("left")) || low.contains(QStringLiteral("_l.")))
            return QStringLiteral("_left");
        if (low.contains(QStringLiteral("right")) || low.contains(QStringLiteral("_r.")))
            return QStringLiteral("_right");
        return {};
    };

    if (low.contains(QStringLiteral("torso"))) return QStringLiteral("torso");
    if (low.contains(QStringLiteral("skull"))) return QStringLiteral("skull");
    if (!isArmoredSuit && low.contains(QStringLiteral("head"))) return QStringLiteral("head");
    if (!isArmoredSuit && low.contains(QStringLiteral("neck"))) return QStringLiteral("neck");
    if (low.contains(QStringLiteral("arm"))) return QStringLiteral("arm") + sideSuffix();
    if (low.contains(QStringLiteral("hand"))) return QStringLiteral("hand") + sideSuffix();
    if (low.contains(QStringLiteral("leg"))) return QStringLiteral("leg") + sideSuffix();
    if (low.contains(QStringLiteral("foot"))) return QStringLiteral("foot") + sideSuffix();
    return {};
}

float Actors::dna3MatSlotForPiece(const QString& fileName, bool isArmoredSuit)
{
    const QString base = fileName.section(QLatin1Char('/'), -1).section(QLatin1Char('\\'), -1);
    if (isArmoredSuit) {
        if (base.startsWith(QStringLiteral("PA")) && base.contains(QStringLiteral("skull"), Qt::CaseInsensitive))
            return 2.f;
        return 1.f;
    }
    const uint8_t defaultBone = guessBoneForPieceName(base);
    return (defaultBone == 7u || defaultBone == 8u) ? 2.f : 1.f;
}

QString Actors::suitBaseTexFile(uint32_t outfitKind)
{
    return (outfitKind == uint32_t(OSM_OUTFIT_ARMOR)) ? QStringLiteral("PAMetal.png") : QStringLiteral("VacSuit.png");
}

QString Actors::helmetTexFileForSkin(int skinIdx, uint32_t outfitKind)
{
    const int clamped = std::clamp(skinIdx, 0, 7);
    return (outfitKind == uint32_t(OSM_OUTFIT_ARMOR))
               ? QStringLiteral("PA%1Helmet0.png").arg(clamped)
               : QStringLiteral("Vac%1Helmet.png").arg(clamped);
}

bool Actors::resolveAlbedoRgba(const QByteArray& basePng, const OutfitSpec& outfit,
                               const QString& modId, const QString& outfitPack,
                               const QString& outfitTexOverride, const mods::Packs* packs,
                               QByteArray* outRgba, uint32_t* outW, uint32_t* outH)
{
    if (basePng.isEmpty() || !outRgba || !outW || !outH)
        return false;
    const QString albedoName = outfitTexOverride.isEmpty() ? outfit.albedoFile : outfitTexOverride;
    if (albedoName.isEmpty())
        return decodePngRgba(basePng, outRgba, outW, outH);
    if (!packs)
        return false;
    const QByteArray outfitPng = packs->readFileForMod(modId, outfitPack, albedoName, kMaxAssetBytes);
    const QByteArray maskPng = outfit.maskFile.isEmpty()
                                   ? QByteArray()
                                   : packs->readFileForMod(modId, outfitPack, outfit.maskFile, kMaxAssetBytes);
    *outRgba = compositeSkinAndOutfitPng(basePng, outfitPng, maskPng, outW, outH);
    return !outRgba->isEmpty();
}

bool Actors::parse3dsN(const QByteArray& bytes, Mesh3dsData* out, QString* why)
{
    auto fail = [why](const QString& msg) {
        if (why)
            *why = msg;
        return false;
    };
    if (!out)
        return fail(QStringLiteral("null output"));
    *out = {};
    if (bytes.size() < 6)
        return fail(QStringLiteral("truncated 3dsN header"));
    if (uint64_t(bytes.size()) > uint64_t(kMaxAssetBytes))
        return fail(QStringLiteral("3dsN exceeds 4 MiB cap"));

    Reader3ds r{reinterpret_cast<const uint8_t*>(bytes.constData()), size_t(bytes.size()), 0, false, 0};
    const uint16_t mainId = r.u16();
    const uint32_t mainSize = r.u32();
    if (mainId != 0x4D4D || mainSize < 6u || mainSize > r.len)
        return fail(QStringLiteral("bad 3dsN main chunk"));
    const size_t mainEnd = mainSize;

    while (r.pos < mainEnd) {
        if (++r.chunkCount > kMax3dsChunks || r.pos + 6 > mainEnd)
            return fail(QStringLiteral("truncated 3dsN chunk"));
        const uint16_t id = r.u16();
        const uint32_t size = r.u32();
        if (r.overflow || size < 6u || size > mainEnd - (r.pos - 6))
            return fail(QStringLiteral("invalid 3dsN chunk size"));
        const size_t edEnd = (r.pos - 6) + size;
        if (id == 0x3D3D) {
            while (r.pos < edEnd) {
                if (++r.chunkCount > kMax3dsChunks || r.pos + 6 > edEnd)
                    return fail(QStringLiteral("truncated 3D3D subchunk"));
                const uint16_t sid = r.u16();
                const uint32_t ssize = r.u32();
                if (r.overflow || ssize < 6u || ssize > edEnd - (r.pos - 6))
                    return fail(QStringLiteral("invalid 3D3D subchunk size"));
                const size_t subEnd = (r.pos - 6) + ssize;
                if (sid == 0x4000) {
                    Mesh3dsObject obj;
                    obj.name = r.cstr(subEnd);
                    if (r.overflow)
                        return fail(QStringLiteral("unterminated object name"));
                    while (r.pos < subEnd) {
                        if (++r.chunkCount > kMax3dsChunks || r.pos + 6 > subEnd)
                            return fail(QStringLiteral("truncated object subchunk"));
                        const uint16_t oid = r.u16();
                        const uint32_t osize = r.u32();
                        if (r.overflow || osize < 6u || osize > subEnd - (r.pos - 6))
                            return fail(QStringLiteral("invalid object subchunk size"));
                        const size_t oEnd = (r.pos - 6) + osize;
                        if (oid == 0x4100 && !read3dsMesh(r, oEnd, &obj))
                            return fail(QStringLiteral("invalid mesh chunk in 3dsN"));
                        r.pos = oEnd;
                    }
                    if (!obj.positions.isEmpty() && !obj.indices.isEmpty())
                        out->objects.append(std::move(obj));
                }
                r.pos = subEnd;
            }
        }
        r.pos = edEnd;
    }

    if (out->objects.isEmpty())
        return fail(QStringLiteral("3dsN contained no mesh objects"));
    if (why)
        why->clear();
    return true;
}

bool Actors::parseOsma(const QByteArray& bytes, OsmaClipData* out, QString* why)
{
    auto fail = [why](const QString& msg) {
        if (why)
            *why = msg;
        return false;
    };
    if (!out)
        return fail(QStringLiteral("null output"));
    *out = {};
    if (bytes.size() < 24)
        return fail(QStringLiteral("truncated osma header"));
    if (uint64_t(bytes.size()) > uint64_t(kMaxOsmaFileBytes))
        return fail(QStringLiteral("osma exceeds 4 MiB cap"));

    const char* raw = bytes.constData();
    const uint64_t totalLen = uint64_t(bytes.size());
    if (std::memcmp(raw, "OSMA", 4) != 0)
        return fail(QStringLiteral("bad osma magic"));

    auto readU16 = [raw](uint64_t off) -> uint16_t {
        uint16_t v = 0;
        std::memcpy(&v, raw + off, sizeof v);
        return v;
    };
    auto readF32 = [raw](uint64_t off) -> float {
        float v = 0.f;
        std::memcpy(&v, raw + off, sizeof v);
        return v;
    };

    const uint16_t version = readU16(4);
    const uint16_t flags = readU16(6);
    const float fps = readF32(8);
    const uint16_t frames = readU16(12);
    const uint8_t loop = uint8_t(raw[14]);
    const uint8_t jointMode = uint8_t(raw[15]);
    const float strideFt = readF32(16);
    const uint16_t jointCount = readU16(20);
    const uint16_t reserved = readU16(22);

    if (version != 1u || flags != 0u || reserved != 0u)
        return fail(QStringLiteral("unsupported osma header fields"));
    if (!std::isfinite(fps) || fps <= 0.f)
        return fail(QStringLiteral("invalid osma fps"));
    if (frames == 0u)
        return fail(QStringLiteral("osma has zero frames"));
    if (loop > 1u)
        return fail(QStringLiteral("invalid osma loop flag"));
    if (jointMode > 1u)
        return fail(QStringLiteral("invalid osma joint_mode"));
    if (!std::isfinite(strideFt) || strideFt < 0.f)
        return fail(QStringLiteral("invalid osma stride_ft"));
    if (jointCount == 0u || jointCount > kMaxJoints)
        return fail(QStringLiteral("invalid osma joint_count"));

    const uint64_t jointTableBytes = (jointMode == 0u) ? uint64_t(jointCount) : (uint64_t(jointCount) * 32ull);
    const uint64_t matrixCount = uint64_t(frames) * uint64_t(jointCount);
    const uint64_t poseBytes = matrixCount * 48ull;
    if (24ull + jointTableBytes + poseBytes != totalLen)
        return fail(QStringLiteral("osma size mismatch"));

    uint64_t offset = 24ull;
    if (jointMode == 0u) {
        out->canonicalJoints.resize(int(jointCount));
        for (uint16_t j = 0u; j < jointCount; ++j) {
            const uint8_t slot = uint8_t(raw[offset + j]);
            if (slot >= kCanonicalBoneCount)
                return fail(QStringLiteral("canonical bone slot out of range"));
            out->canonicalJoints[int(j)] = slot;
        }
    } else {
        out->namedJoints.reserve(int(jointCount));
        for (uint16_t j = 0u; j < jointCount; ++j)
            out->namedJoints.append(fixedText(raw + offset + uint64_t(j) * 32ull, 32));
    }
    offset += jointTableBytes;

    const uint64_t floatCount = matrixCount * 12ull;
    out->poses.resize(int(floatCount));
    std::memcpy(out->poses.data(), raw + offset, size_t(poseBytes));
    for (float f : qAsConst(out->poses)) {
        if (!std::isfinite(f))
            return fail(QStringLiteral("non-finite osma pose matrix"));
    }

    out->flags = flags;
    out->fps = fps;
    out->frames = frames;
    out->loop = loop != 0u;
    out->jointMode = jointMode;
    out->strideFt = strideFt;
    out->jointCount = jointCount;
    if (why)
        why->clear();
    return true;
}

bool Actors::sampleOsmaPose(const OsmaClipData& clip, float phase, float* outBones12, uint32_t boneCount)
{
    if (!outBones12 || boneCount == 0u || clip.frames == 0u || clip.jointCount == 0u)
        return false;
    const size_t expected = size_t(clip.frames) * size_t(clip.jointCount) * 12u;
    if (size_t(clip.poses.size()) < expected)
        return false;

    for (uint32_t b = 0u; b < boneCount; ++b)
        std::memcpy(outBones12 + size_t(b) * 12u, kIdentity3x4, sizeof kIdentity3x4);

    float p = std::isfinite(phase) ? phase : 0.f;
    uint32_t f0 = 0u;
    uint32_t f1 = 0u;
    float t = 0.f;
    if (clip.frames > 1u) {
        if (clip.loop) {
            p = p - std::floor(p);
            const float fPos = p * float(clip.frames);
            f0 = uint32_t(std::floor(fPos)) % uint32_t(clip.frames);
            f1 = (f0 + 1u) % uint32_t(clip.frames);
            t = fPos - std::floor(fPos);
        } else {
            p = std::clamp(p, 0.f, 1.f);
            const float fPos = p * float(clip.frames - 1u);
            f0 = std::min<uint32_t>(uint32_t(std::floor(fPos)), uint32_t(clip.frames - 1u));
            f1 = std::min<uint32_t>(f0 + 1u, uint32_t(clip.frames - 1u));
            t = fPos - float(f0);
        }
    }

    for (uint16_t j = 0u; j < clip.jointCount; ++j) {
        const uint32_t dstBone = (clip.jointMode == 0u && j < clip.canonicalJoints.size())
                                     ? uint32_t(clip.canonicalJoints[int(j)])
                                     : uint32_t(j);
        if (dstBone >= boneCount)
            continue;
        const float* m0 = clip.poses.constData() + (size_t(f0) * size_t(clip.jointCount) + size_t(j)) * 12u;
        const float* m1 = clip.poses.constData() + (size_t(f1) * size_t(clip.jointCount) + size_t(j)) * 12u;
        float* dst = outBones12 + size_t(dstBone) * 12u;
        for (int k = 0; k < 12; ++k) {
            const float v = m0[k] + (m1[k] - m0[k]) * t;
            dst[k] = std::isfinite(v) ? v : kIdentity3x4[k];
        }
    }
    return true;
}

static void dampDeltaRotation(const float in12[12], float rotScale, float out12[12])
{
    const float k = std::clamp(rotScale, 0.f, 1.f);
    // Approximate small-angle blend toward identity with Gram-Schmidt re-orthogonalization.
    float m[9];
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            const float id = (r == c) ? 1.f : 0.f;
            m[r * 3 + c] = id + (in12[r * 4 + c] - id) * k;
        }
    }
    auto norm3 = [](float& x, float& y, float& z, float fx, float fy, float fz) {
        const float l = std::sqrt(x * x + y * y + z * z);
        if (l > 1e-5f && std::isfinite(l)) { x /= l; y /= l; z /= l; }
        else { x = fx; y = fy; z = fz; }
    };
    norm3(m[0], m[3], m[6], 1.f, 0.f, 0.f);
    const float dot01 = m[0] * m[1] + m[3] * m[4] + m[6] * m[7];
    m[1] -= dot01 * m[0]; m[4] -= dot01 * m[3]; m[7] -= dot01 * m[6];
    norm3(m[1], m[4], m[7], 0.f, 1.f, 0.f);
    m[2] = m[3] * m[7] - m[6] * m[4];
    m[5] = m[6] * m[1] - m[0] * m[7];
    m[8] = m[0] * m[4] - m[3] * m[1];
    out12[0] = m[0]; out12[1] = m[1]; out12[2] = m[2]; out12[3] = in12[3];
    out12[4] = m[3]; out12[5] = m[4]; out12[6] = m[5]; out12[7] = in12[7];
    out12[8] = m[6]; out12[9] = m[7]; out12[10] = m[8]; out12[11] = in12[11];
}

static void makeRotZ3x4(float angleRad, float out12[12])
{
    const float c = std::cos(angleRad);
    const float s = std::sin(angleRad);
    out12[0] = c;   out12[1] = -s;  out12[2] = 0.f; out12[3] = 0.f;
    out12[4] = s;   out12[5] = c;   out12[6] = 0.f; out12[7] = 0.f;
    out12[8] = 0.f; out12[9] = 0.f; out12[10] = 1.f; out12[11] = 0.f;
}

void Actors::composeCanonicalFkPose(const float* localDeltas61x12, const float* standBones61x12,
                                     const float* standPivots61x3, float* outBones61x12)
{
    MorphologyInfo defaultMorph;
    composeCanonicalFkPose(localDeltas61x12, standBones61x12, standPivots61x3, defaultMorph, outBones61x12);
}

void Actors::composeCanonicalFkPose(const float* localDeltas61x12, const float* standBones61x12,
                                     const float* standPivots61x3, const MorphologyInfo& morph,
                                     float* outBones61x12)
{
    if (!localDeltas61x12 || !standBones61x12 || !standPivots61x3 || !outBones61x12)
        return;

    float world[kCanonicalBoneCount * 12u];
    for (uint32_t b = 0; b < kCanonicalBoneCount; ++b)
        std::memcpy(world + size_t(b) * 12u, kIdentity3x4, sizeof kIdentity3x4);

    const float hipX = standPivots61x3[0];
    const float hipY = standPivots61x3[1];
    const float hipZ = (morph.hipHeight > 0.f && std::isfinite(morph.hipHeight))
                           ? morph.hipHeight
                           : standPivots61x3[2];
    const float headPivotZ = standPivots61x3[7u * 3u + 2u];
    const float chestZ = (morph.torsoBack == 0u)
                             ? hipZ
                             : (headPivotZ > hipZ ? 0.5f * (hipZ + headPivotZ) : (hipZ + 0.30f * hipZ));

    const float hipRatio = std::clamp(hipZ / 2.86f, 0.15f, 2.5f);
    const float minClearance = std::max(0.20f, morph.torsoThick * 0.5f);
    const float maxDrop = std::max(0.f, hipZ - minClearance);
    const float uprightFactor = (morph.torsoBack == 0u)
                                    ? 0.f
                                    : std::clamp((morph.backUpRad - 0.35f) / 0.85f, 0.f, 1.f);
    const float spinePitchScale = 0.25f + 0.75f * uprightFactor;

    float rootDelta[12], spineDelta[12], chestDelta[12];
    dampDeltaRotation(localDeltas61x12 + 0u, spinePitchScale, rootDelta);
    rootDelta[3] *= hipRatio;
    rootDelta[7] *= hipRatio;
    rootDelta[11] = std::max(-maxDrop, rootDelta[11] * hipRatio);

    dampDeltaRotation(localDeltas61x12 + 12u, spinePitchScale, spineDelta);
    spineDelta[3] = 0.f; spineDelta[7] = 0.f; spineDelta[11] = 0.f;
    dampDeltaRotation(localDeltas61x12 + 24u, spinePitchScale, chestDelta);
    chestDelta[3] = 0.f; chestDelta[7] = 0.f; chestDelta[11] = 0.f;

    float tmpA[12], tmpB[12], tmpC[12], wRoot[12], wSpine[12], wChest[12], wNeck[12];
    writeLocalAboutPivot(rootDelta, hipX, hipY, hipZ, wRoot);
    if (morph.torsoBack == 0u) {
        std::memcpy(wSpine, wRoot, sizeof wRoot);
        std::memcpy(wChest, wRoot, sizeof wRoot);
    } else {
        writeLocalAboutPivot(spineDelta, hipX, hipY, hipZ, tmpA);
        mul3x4(wRoot, tmpA, wSpine);
        writeLocalAboutPivot(chestDelta, hipX, hipY, chestZ, tmpA);
        mul3x4(wSpine, tmpA, wChest);
    }

    // DpBody torso segments run top-down from the neck (0 = chest, 1 = waist, 2..6 = pelvis/lower).
    std::memcpy(world + 0u * 12u, wChest, sizeof wChest);
    std::memcpy(world + 1u * 12u, wSpine, sizeof wSpine);
    for (uint32_t k = 2u; k < 7u; ++k)
        std::memcpy(world + size_t(k) * 12u, wRoot, sizeof wRoot);

    // Hierarchical tail chain (slots 17..22) with damped counterbalance yaw (plus slither ripple when legless).
    const float rootYaw = std::atan2(rootDelta[4], rootDelta[0]);
    const uint32_t tailLen = std::min<uint32_t>(morph.tailCount, 6u);
    if (tailLen == 0u) {
        for (uint32_t k = 17u; k < 23u; ++k)
            std::memcpy(world + size_t(k) * 12u, wRoot, sizeof wRoot);
    } else {
        float prevTail[12];
        std::memcpy(prevTail, wRoot, sizeof wRoot);
        const float legDrive = std::atan2(localDeltas61x12[43u * 12u + 9u], localDeltas61x12[43u * 12u + 10u]);
        for (uint32_t k = 0u; k < 6u; ++k) {
            if (k < tailLen) {
                const float* tp = standPivots61x3 + size_t(17u + k) * 3u;
                float sway = -rootYaw * (0.35f / float(tailLen));
                if (morph.legPairs == 0u)
                    sway += std::sin(float(k) * 0.85f) * legDrive * 0.35f;
                float tDelta[12];
                makeRotZ3x4(std::clamp(sway, -0.35f, 0.35f), tDelta);
                writeLocalAboutPivot(tDelta, tp[0], tp[1], tp[2], tmpA);
                mul3x4(prevTail, tmpA, world + size_t(17u + k) * 12u);
                std::memcpy(prevTail, world + size_t(17u + k) * 12u, sizeof prevTail);
            } else {
                std::memcpy(world + size_t(17u + k) * 12u, prevTail, sizeof prevTail);
            }
        }
    }

    // Necks and heads (head 0 = 7, neck = 8..11; head 1 = 12, neck = 13..16).
    if (morph.neckCount == 0u) {
        std::memcpy(wNeck, wChest, sizeof wChest);
    } else {
        const uint32_t clampedNeck = std::min<uint32_t>(morph.neckCount, 4u);
        const float* np = standPivots61x3 + size_t(7u + clampedNeck) * 3u;
        writeLocalAboutPivot(localDeltas61x12 + 8u * 12u, np[0], np[1], np[2], tmpA);
        writeLocalAboutPivot(localDeltas61x12 + 9u * 12u, np[0], np[1], np[2], tmpB);
        mul3x4(tmpB, tmpA, tmpC);
        mul3x4(wChest, tmpC, wNeck);
    }
    for (uint32_t n = 8u; n <= 11u; ++n)
        std::memcpy(world + size_t(n) * 12u, wNeck, sizeof wNeck);
    for (uint32_t n = 13u; n <= 16u; ++n)
        std::memcpy(world + size_t(n) * 12u, wNeck, sizeof wNeck);

    const float* hp = standPivots61x3 + 7u * 3u;
    writeLocalAboutPivot(localDeltas61x12 + 7u * 12u, hp[0], hp[1], hp[2], tmpA);
    mul3x4(wNeck, tmpA, world + 7u * 12u);
    if (morph.headCount >= 2u) {
        const float* hp2 = standPivots61x3 + 12u * 3u;
        float h2Delta[12];
        dampDeltaRotation(localDeltas61x12 + 7u * 12u, 0.75f, h2Delta);
        float zOff[12];
        makeRotZ3x4(-0.14f, zOff);
        mul3x4(zOff, h2Delta, tmpB);
        writeLocalAboutPivot(tmpB, hp2[0], hp2[1], hp2[2], tmpA);
        mul3x4(wNeck, tmpA, world + 12u * 12u);
    } else {
        std::memcpy(world + 12u * 12u, world + 7u * 12u, sizeof wNeck);
    }

    // Arms (pairs 0..2; keep wing pair folded on back, attenuate secondary non-wing pairs).
    const uint32_t armPairCount = std::min<uint32_t>(morph.armPairs, 3u);
    for (uint32_t pair = 0; pair < 3u; ++pair) {
        const bool isWingPair = morph.hasWings && armPairCount > 0u && pair == (armPairCount - 1u);
        const bool skipPair = (pair >= armPairCount) || !morph.hasArms || isWingPair;
        const float pairScale = (pair == 0u) ? 1.f : 0.55f;
        for (uint32_t side = 0; side < 2u; ++side) {
            const uint32_t base = 23u + pair * 6u + side * 3u;
            if (skipPair) {
                // Keep wings and absent arm pairs cleanly anchored to chest in their standing pose.
                std::memcpy(world + size_t(base + 2u) * 12u, wChest, sizeof wChest);
                std::memcpy(world + size_t(base + 1u) * 12u, wChest, sizeof wChest);
                std::memcpy(world + size_t(base + 0u) * 12u, wChest, sizeof wChest);
                continue;
            }
            const uint32_t sBase = 23u + side * 3u;
            float dUp[12], dFo[12], dHa[12];
            dampDeltaRotation(localDeltas61x12 + size_t(sBase + 2u) * 12u, pairScale, dUp);
            dampDeltaRotation(localDeltas61x12 + size_t(sBase + 1u) * 12u, pairScale, dFo);
            dampDeltaRotation(localDeltas61x12 + size_t(sBase + 0u) * 12u, pairScale, dHa);
            const float* pUp = standPivots61x3 + size_t(base + 2u) * 3u;
            const float* pFo = standPivots61x3 + size_t(base + 1u) * 3u;
            const float* pHa = standPivots61x3 + size_t(base + 0u) * 3u;
            writeLocalAboutPivot(dUp, pUp[0], pUp[1], pUp[2], tmpA);
            mul3x4(wChest, tmpA, world + size_t(base + 2u) * 12u);
            writeLocalAboutPivot(dFo, pFo[0], pFo[1], pFo[2], tmpA);
            mul3x4(world + size_t(base + 2u) * 12u, tmpA, world + size_t(base + 1u) * 12u);
            writeLocalAboutPivot(dHa, pHa[0], pHa[1], pHa[2], tmpA);
            mul3x4(world + size_t(base + 1u) * 12u, tmpA, world + size_t(base + 0u) * 12u);
        }
    }

    // Legs (pairs 0..2; skip if legless, diagonal/tripod alternating sweep + bend clamp if shelled/multi-legged).
    const uint32_t legPairCount = std::min<uint32_t>(morph.legPairs, 3u);
    const bool multiOrShelled = morph.shelled || (legPairCount >= 2u);
    for (uint32_t pair = 0; pair < 3u; ++pair) {
        for (uint32_t side = 0; side < 2u; ++side) {
            const uint32_t base = 41u + pair * 6u + side * 3u;
            if (pair >= legPairCount) {
                std::memcpy(world + size_t(base + 2u) * 12u, wRoot, sizeof wRoot);
                std::memcpy(world + size_t(base + 1u) * 12u, wRoot, sizeof wRoot);
                std::memcpy(world + size_t(base + 0u) * 12u, wRoot, sizeof wRoot);
                continue;
            }
            const uint32_t sBase = 41u + side * 3u;
            const float* pTh = standPivots61x3 + size_t(base + 2u) * 3u;
            const float* pCa = standPivots61x3 + size_t(base + 1u) * 3u;
            const float* pFt = standPivots61x3 + size_t(base + 0u) * 3u;
            if (multiOrShelled) {
                // Alternating diagonal (quad) / tripod (hex) phase without humanoid sit/kneel pretzel folds.
                const float altSign = (((pair + side) & 1u) == 0u) ? 1.f : -1.f;
                const float* srcTh = localDeltas61x12 + 43u * 12u;
                const float swing = std::clamp(std::atan2(srcTh[9], srcTh[10]), -0.40f, 0.40f) * 0.55f * altSign;
                float dTh[12], dCa[12], dFt[12];
                if (morph.shelled) {
                    makeRotZ3x4(swing, dTh);
                    dampDeltaRotation(kIdentity3x4, 1.f, dCa);
                    dampDeltaRotation(kIdentity3x4, 1.f, dFt);
                } else {
                    const float c = std::cos(swing), s = std::sin(swing);
                    dTh[0] = 1.f; dTh[1] = 0.f; dTh[2] = 0.f; dTh[3] = 0.f;
                    dTh[4] = 0.f; dTh[5] = c;   dTh[6] = -s;  dTh[7] = 0.f;
                    dTh[8] = 0.f; dTh[9] = s;   dTh[10] = c;  dTh[11] = 0.f;
                    dampDeltaRotation(localDeltas61x12 + size_t(sBase + 1u) * 12u, 0.25f, dCa);
                    dampDeltaRotation(kIdentity3x4, 1.f, dFt);
                }
                writeLocalAboutPivot(dTh, pTh[0], pTh[1], pTh[2], tmpA);
                mul3x4(wRoot, tmpA, world + size_t(base + 2u) * 12u);
                writeLocalAboutPivot(dCa, pCa[0], pCa[1], pCa[2], tmpA);
                mul3x4(world + size_t(base + 2u) * 12u, tmpA, world + size_t(base + 1u) * 12u);
                writeLocalAboutPivot(dFt, pFt[0], pFt[1], pFt[2], tmpA);
                mul3x4(world + size_t(base + 1u) * 12u, tmpA, world + size_t(base + 0u) * 12u);
            } else {
                writeLocalAboutPivot(localDeltas61x12 + size_t(sBase + 2u) * 12u, pTh[0], pTh[1], pTh[2], tmpA);
                mul3x4(wRoot, tmpA, world + size_t(base + 2u) * 12u);
                writeLocalAboutPivot(localDeltas61x12 + size_t(sBase + 1u) * 12u, pCa[0], pCa[1], pCa[2], tmpA);
                mul3x4(world + size_t(base + 2u) * 12u, tmpA, world + size_t(base + 1u) * 12u);
                writeLocalAboutPivot(localDeltas61x12 + size_t(sBase + 0u) * 12u, pFt[0], pFt[1], pFt[2], tmpA);
                mul3x4(world + size_t(base + 1u) * 12u, tmpA, world + size_t(base + 0u) * 12u);
            }
        }
    }
    std::memcpy(world + 59u * 12u, world + 7u * 12u, sizeof wNeck);
    std::memcpy(world + 60u * 12u, world + 7u * 12u, sizeof wNeck);

    for (uint32_t b = 0; b < kCanonicalBoneCount; ++b)
        mul3x4(world + size_t(b) * 12u, standBones61x12 + size_t(b) * 12u, outBones61x12 + size_t(b) * 12u);
}

bool Actors::parseRetargetMap(const QByteArray& jsonBytes, RetargetMap* out, QString* why)
{
    auto fail = [why](const QString& msg) {
        if (why)
            *why = msg;
        return false;
    };
    if (!out)
        return fail(QStringLiteral("null output"));
    *out = {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return fail(QStringLiteral("invalid retarget json"));

    const QJsonObject root = doc.object();
    const QJsonObject slotsObj = root.contains(QStringLiteral("slots")) && root.value(QStringLiteral("slots")).isObject()
                                     ? root.value(QStringLiteral("slots")).toObject()
                                     : root;
    for (auto it = slotsObj.constBegin(); it != slotsObj.constEnd(); ++it) {
        bool ok = false;
        const int targetSlot = it.key().toInt(&ok);
        if (!ok || targetSlot < 0 || targetSlot >= int(kMaxJoints))
            continue;
        QVector<int> fallbacks;
        if (it.value().isArray()) {
            const QJsonArray arr = it.value().toArray();
            for (const QJsonValue& v : arr) {
                if (v.isDouble()) {
                    const int s = v.toInt(-1);
                    if (s >= 0 && s < int(kMaxJoints))
                        fallbacks.append(s);
                }
            }
        } else if (it.value().isDouble()) {
            const int s = it.value().toInt(-1);
            if (s >= 0 && s < int(kMaxJoints))
                fallbacks.append(s);
        }
        if (!fallbacks.isEmpty())
            out->slotFallbacks.insert(targetSlot, std::move(fallbacks));
    }
    if (why)
        why->clear();
    return true;
}

bool Actors::retargetPose(const float* srcBones12, uint32_t srcCount, const uint8_t* srcPresent,
                          uint32_t dstCount, const RetargetMap* map, float* outDstBones12)
{
    if (!outDstBones12 || dstCount == 0u)
        return false;
    for (uint32_t d = 0u; d < dstCount; ++d) {
        float* dst = outDstBones12 + size_t(d) * 12u;
        bool filled = false;
        if (srcBones12 && d < srcCount && (!srcPresent || srcPresent[d] != 0u)) {
            const float* src = srcBones12 + size_t(d) * 12u;
            if (isNonZeroAffine12(src)) {
                std::memcpy(dst, src, sizeof kIdentity3x4);
                filled = true;
            }
        }
        if (!filled && map && srcBones12) {
            const auto fit = map->slotFallbacks.constFind(int(d));
            if (fit != map->slotFallbacks.constEnd()) {
                for (int s : fit.value()) {
                    if (s >= 0 && uint32_t(s) < srcCount && (!srcPresent || srcPresent[s] != 0u)) {
                        const float* src = srcBones12 + size_t(s) * 12u;
                        if (isNonZeroAffine12(src)) {
                            std::memcpy(dst, src, sizeof kIdentity3x4);
                            filled = true;
                            break;
                        }
                    }
                }
            }
        }
        if (!filled)
            std::memcpy(dst, kIdentity3x4, sizeof kIdentity3x4);
    }
    return true;
}

SpeciesMapping Actors::resolveSpecies(const QString& speciesKey, uint32_t dnaHash)
{
    Q_UNUSED(dnaHash);
    SpeciesMapping m;
    const QString low = speciesKey.trimmed().toLower();
    if (low == QStringLiteral("dna4") || low.startsWith(QStringLiteral("dna4:")) ||
        low.startsWith(QStringLiteral("dna4_")) || low.startsWith(QStringLiteral("dna4/")) ||
        low == QStringLiteral("animalia") || low == QStringLiteral("auanimalia") ||
        low == QStringLiteral("au_animalia") || low == QStringLiteral("human-dna4") ||
        low.contains(QStringLiteral("auanimalia"))) {
        m.resolvedKey = QStringLiteral("human");
        m.isDna4Fallback = true;
        m.skinFamily = 0;
        return m;
    }

    m.resolvedKey = low.isEmpty() ? QStringLiteral("human") : low;
    if (low.contains(QStringLiteral("exo")) || low.contains(QStringLiteral("chitin")) || low.contains(QStringLiteral("insect")))
        m.skinFamily = 1;
    else if (low.contains(QStringLiteral("scale")) || low.contains(QStringLiteral("reptil")) || low.contains(QStringLiteral("drac")))
        m.skinFamily = 2;
    else if (low.contains(QStringLiteral("fur")) || low.contains(QStringLiteral("feather")) || low.contains(QStringLiteral("avian")) || low.contains(QStringLiteral("lupin")))
        m.skinFamily = 3;
    else
        m.skinFamily = 0;
    return m;
}

OutfitSpec Actors::resolveOutfit(uint32_t outfitKind, int skinFamily)
{
    const uint32_t id = (outfitKind <= uint32_t(OSM_OUTFIT_WORKWEAR)) ? outfitKind : uint32_t(OSM_OUTFIT_CIVILIAN);
    const int fam = std::clamp(skinFamily, 0, 3);
    OutfitSpec spec;
    spec.outfitId = id;
    switch (id) {
    case OSM_OUTFIT_UNIFORM:
        spec.albedoFile = QStringLiteral("outfit_uniform.png");
        spec.maskFile = QStringLiteral("outfit_uniform_mask.png");
        break;
    case OSM_OUTFIT_VACSUIT:
        spec.albedoFile = QString();
        spec.maskFile = QString();
        spec.isArmoredSuit = true;
        break;
    case OSM_OUTFIT_ARMOR:
        spec.albedoFile = QString();
        spec.maskFile = QString();
        spec.isArmoredSuit = true;
        break;
    case OSM_OUTFIT_WORKWEAR:
        spec.albedoFile = QStringLiteral("outfit_workwear.png");
        spec.maskFile = QStringLiteral("outfit_workwear_mask.png");
        break;
    case OSM_OUTFIT_CIVILIAN:
    default:
        spec.albedoFile = QStringLiteral("outfit_civilian.png");
        spec.maskFile = QStringLiteral("outfit_civilian_mask.png");
        break;
    }

    if (spec.isArmoredSuit) {
        spec.uOffset = 0.f;
        spec.uvMin[0] = 0.f; spec.uvMin[1] = 0.f;
        spec.uvMax[0] = 1.f; spec.uvMax[1] = 1.f;
        spec.bodyMeshPattern = QStringLiteral("PA*.3dsN");
        spec.skullMeshPattern = QStringLiteral("PA<0..7>Skull.3dsN");
    } else {
        spec.uOffset = float(fam) * 0.25f;
        spec.uvMin[0] = spec.uOffset; spec.uvMin[1] = 0.f;
        spec.uvMax[0] = spec.uOffset + 0.25f; spec.uvMax[1] = 1.f;
        spec.bodyMeshPattern = QStringLiteral("[0..7]*.3dsN");
    }
    return spec;
}

LodBucket Actors::classifyLod(float distanceFt, bool isShip)
{
    if (!std::isfinite(distanceFt))
        return LodBucket::Far;
    const float d = distanceFt < 0.f ? 0.f : distanceFt;
    if (isShip) {
        if (d < 40.f) return LodBucket::Near;
        if (d <= 150.f) return LodBucket::Mid;
        return LodBucket::Far;
    }
    if (d < 80.f) return LodBucket::Near;
    if (d <= 280.f) return LodBucket::Mid;
    return LodBucket::Far;
}

const char* Actors::vertexShaderSource() { return kActorVS; }
const char* Actors::fragmentShaderSource() { return kActorFS; }
const char* Actors::shadowVertexShaderSource() { return kShadowVS; }
const char* Actors::shadowFragmentShaderSource() { return kShadowFS; }
const char* Actors::propVertexShaderSource() { return kPropVS; }
const char* Actors::propFragmentShaderSource() { return kPropFS; }

// ---------------- Actors lifecycle & wiring ----------------

Actors::~Actors()
{
    auto it = actorGlStates().find(this);
    if (it != actorGlStates().end()) {
        destroyActorGlState(it.value().get());
        actorGlStates().erase(it);
    }
}

void Actors::bind(const Binding& game)
{
    QMutexLocker locked(&m_lock);
    m_scInteriorAmbientLight = reinterpret_cast<decltype(m_scInteriorAmbientLight)>(game.fn(names::kScInteriorAmbientLight));
    m_cloakLook = reinterpret_cast<decltype(m_cloakLook)>(game.fn(game::kCloakLook));
    m_matrixLookup = reinterpret_cast<decltype(m_matrixLookup)>(game.fn(game::kMatrix));
    m_identityMatrix = reinterpret_cast<decltype(m_identityMatrix)>(game.fn(game::kIdentity));
    m_scAmbientRgbOffset = game.at().scAmbientRgb;
    m_scIsAboardOffset = game.at().scIsAboard;
    m_atomIdOffset = game.at().atomId;
}

void Actors::setPacks(const mods::Packs* packs)
{
    QMutexLocker locked(&m_lock);
    m_packs = packs;
}

void Actors::setParts(const Parts* parts)
{
    QMutexLocker locked(&m_lock);
    m_parts = parts;
}

void Actors::setFrameContext(const void* matrices, const void* sceneAtom)
{
    QMutexLocker locked(&m_lock);
    m_frameMatrices = matrices;
    m_frameSceneAtom = sceneAtom;
}

void Actors::setRetargetMap(const RetargetMap& map)
{
    QMutexLocker locked(&m_lock);
    m_defaultRetargetMap = map;
    m_hasDefaultRetargetMap = true;
}

uint32_t Actors::resolveClipRowLocked(const ArchetypeRecord& arch, uint32_t clipId)
{
    if (clipId < kFirstCustomClipHandle) {
        if (arch.poseClipCount == 0u)
            return 0u;
        return std::min<uint32_t>(clipId, arch.poseClipCount - 1u);
    }
    return arch.clipHandleToRow.value(OsmClip(clipId), 0u);
}

uint64_t Actors::ensureOutfitKeyLocked(const OutfitCacheKey& ock)
{
    const auto it = m_outfitKeyToLruId.constFind(ock);
    if (it != m_outfitKeyToLruId.constEnd())
        return it.value();
    const uint64_t key = (1ull << 62) | (m_nextOutfitLruId++);
    m_outfitKeyToLruId.insert(ock, key);
    return key;
}

void Actors::maybeLoadRetargetLocked(const QString& modId, const QString& packId, const mods::Packs* packs)
{
    if (!packs || m_retargetByMod.contains(modId))
        return;
    const QByteArray rtBytes = packs->readFileForMod(modId, packId, QStringLiteral("retarget.json"), kMaxAssetBytes);
    if (rtBytes.isEmpty())
        return;
    RetargetMap parsedRt;
    if (parseRetargetMap(rtBytes, &parsedRt))
        m_retargetByMod.insert(modId, std::move(parsedRt));
}

void Actors::handleEvictionsLocked(const QVector<uint64_t>& evicted)
{
    for (uint64_t key : evicted) {
        if (key & (1ull << 62)) {
            const auto oit = m_cachedOutfits.find(key);
            if (oit != m_cachedOutfits.end()) {
                m_outfitKeyToLruId.remove(oit.value());
                m_cachedOutfits.erase(oit);
            }
            for (auto ait = m_archetypes.begin(); ait != m_archetypes.end(); ++ait) {
                if (ait->outfitLruKey == key)
                    ait->outfitLruKey = 0;
            }
            m_pendingOutfitFree.append(key);
        } else {
            const OsmArchetype arch = OsmArchetype(key);
            auto it = m_archetypes.find(arch);
            if (it != m_archetypes.end()) {
                it->readyState = 2u;
                it->vertices.clear();
                it->indices.clear();
                it->poseTexRgba32f.clear();
                it->customAlbedoRgba.clear();
                it->helmetRgba.clear();
                m_pendingGlFree.append(arch);
            }
        }
    }
}

void Actors::bakePoseTableLocked(ArchetypeRecord& rec)
{
    rec.clipHandleToRow.clear();
    if (rec.boneCount == 0u)
        return;
    const uint32_t framesPerClip = rec.poseFramesPerClip ? rec.poseFramesPerClip : kDefaultPoseFrames;
    rec.poseFramesPerClip = framesPerClip;

    QVector<const ClipRecord*> modClips;
    for (auto it = m_clips.cbegin(); it != m_clips.cend(); ++it) {
        if (it->modId == rec.modId)
            modClips.append(&it.value());
    }
    std::sort(modClips.begin(), modClips.end(), [](const ClipRecord* a, const ClipRecord* b) {
        return a->handle < b->handle;
    });

    if (!rec.isCustomRig) {
        uint32_t nextExtraRow = kCanonicalClipCount;
        QHash<OsmClip, uint32_t> clipRows;
        for (const ClipRecord* cr : qAsConst(modClips)) {
            if (cr->canonicalIndex >= 0 && uint32_t(cr->canonicalIndex) < kCanonicalClipCount) {
                clipRows.insert(cr->handle, uint32_t(cr->canonicalIndex));
            } else if (nextExtraRow < kMaxPoseClips) {
                clipRows.insert(cr->handle, nextExtraRow++);
            }
        }
        rec.poseClipCount = std::max<uint32_t>(kCanonicalClipCount, nextExtraRow);
        fillIdentityPoseTable(rec.boneCount, rec.poseClipCount, framesPerClip, rec.poseTexRgba32f);

        QVector<float> sampled(int(kCanonicalBoneCount * 12u));
        QVector<float> composed(int(kCanonicalBoneCount * 12u));
        QVector<float> retargeted(int(rec.boneCount * 12u));
        QVector<uint8_t> present(int(kCanonicalBoneCount), 0u);
        for (const ClipRecord* cr : qAsConst(modClips)) {
            if (!clipRows.contains(cr->handle))
                continue;
            const uint32_t row = clipRows.value(cr->handle);
            rec.clipHandleToRow.insert(cr->handle, row);
            if (cr->data.jointMode == 0u) {
                present.fill(0u);
                for (uint8_t slot : qAsConst(cr->data.canonicalJoints)) {
                    if (slot < kCanonicalBoneCount)
                        present[int(slot)] = 1u;
                }
                for (uint32_t f = 0; f < framesPerClip; ++f) {
                    const float phase = framesPerClip > 1u ? (float(f) / float(framesPerClip)) : 0.f;
                    if (!sampleOsmaPose(cr->data, phase, sampled.data(), kCanonicalBoneCount))
                        continue;
                    const float* posePtr = sampled.constData();
                    if (rec.hasStandRig && rec.boneCount == kCanonicalBoneCount) {
                        composeCanonicalFkPose(sampled.constData(), rec.standBones, rec.standPivots, composed.data());
                        posePtr = composed.constData();
                    }
                    const auto rIt = m_retargetByMod.constFind(rec.modId);
                    const RetargetMap* activeRt = (rIt != m_retargetByMod.constEnd())
                                                      ? &rIt.value()
                                                      : (m_hasDefaultRetargetMap ? &m_defaultRetargetMap : nullptr);
                    if (activeRt) {
                        retargetPose(posePtr, kCanonicalBoneCount, present.constData(),
                                     rec.boneCount, activeRt, retargeted.data());
                        writeBonePoseRow(rec.poseTexRgba32f, rec.boneCount, row * framesPerClip + f,
                                         retargeted.constData(), rec.boneCount);
                    } else {
                        writeBonePoseRow(rec.poseTexRgba32f, rec.boneCount, row * framesPerClip + f,
                                         posePtr, kCanonicalBoneCount);
                    }
                }
            }
        }
    } else {
        uint32_t clipRowsNeeded = std::max<uint32_t>(1u, uint32_t(rec.clipNames.size()));
        QHash<QString, uint32_t> nameToRow;
        for (int i = 0; i < rec.clipNames.size() && uint32_t(i) < kMaxPoseClips; ++i)
            nameToRow.insert(rec.clipNames[i].toLower(), uint32_t(i));
        QVector<std::pair<const ClipRecord*, uint32_t>> matched;
        for (const ClipRecord* cr : qAsConst(modClips)) {
            QString rawStem = cr->file.section(QLatin1Char('/'), -1).section(QLatin1Char('\\'), -1).toLower();
            if (rawStem.endsWith(QStringLiteral(".osma")))
                rawStem.chop(5);
            QString strippedStem = rawStem;
            if (strippedStem.startsWith(QStringLiteral("anim_")))
                strippedStem.remove(0, 5);
            if (nameToRow.contains(rawStem)) {
                matched.append({cr, nameToRow.value(rawStem)});
            } else if (nameToRow.contains(strippedStem)) {
                matched.append({cr, nameToRow.value(strippedStem)});
            } else if (cr->data.jointMode == 1u && clipRowsNeeded < kMaxPoseClips) {
                bool overlaps = false;
                for (const QString& jn : qAsConst(cr->data.namedJoints)) {
                    if (rec.jointNameToIndex.contains(jn.toLower())) {
                        overlaps = true;
                        break;
                    }
                }
                if (overlaps)
                    matched.append({cr, clipRowsNeeded++});
            }
        }
        rec.poseClipCount = std::clamp<uint32_t>(clipRowsNeeded, 1u, kMaxPoseClips);
        fillIdentityPoseTable(rec.boneCount, rec.poseClipCount, framesPerClip, rec.poseTexRgba32f);

        QVector<float> frameBones(int(rec.boneCount * 12u));
        for (const auto& pair : qAsConst(matched)) {
            const ClipRecord* cr = pair.first;
            const uint32_t row = pair.second;
            rec.clipHandleToRow.insert(cr->handle, row);
            const OsmaClipData& clip = cr->data;
            for (uint32_t f = 0; f < framesPerClip; ++f) {
                for (uint32_t b = 0; b < rec.boneCount; ++b)
                    std::memcpy(frameBones.data() + size_t(b) * 12u, kIdentity3x4, sizeof kIdentity3x4);
                const float phase = framesPerClip > 1u ? (float(f) / float(framesPerClip)) : 0.f;
                uint32_t f0 = 0u, f1 = 0u;
                float t = 0.f;
                if (clip.frames > 1u) {
                    if (clip.loop) {
                        const float p = phase - std::floor(phase);
                        const float fPos = p * float(clip.frames);
                        f0 = uint32_t(std::floor(fPos)) % uint32_t(clip.frames);
                        f1 = (f0 + 1u) % uint32_t(clip.frames);
                        t = fPos - std::floor(fPos);
                    } else {
                        const float p = std::clamp(phase, 0.f, 1.f);
                        const float fPos = p * float(clip.frames - 1u);
                        f0 = std::min<uint32_t>(uint32_t(std::floor(fPos)), uint32_t(clip.frames - 1u));
                        f1 = std::min<uint32_t>(f0 + 1u, uint32_t(clip.frames - 1u));
                        t = fPos - float(f0);
                    }
                }
                for (uint16_t j = 0; j < clip.jointCount; ++j) {
                    int dstBone = -1;
                    if (clip.jointMode == 1u && j < clip.namedJoints.size()) {
                        // Resolve strictly by joint name, never by array index.
                        dstBone = rec.jointNameToIndex.value(clip.namedJoints[int(j)].toLower(), -1);
                    } else if (clip.jointMode == 0u && j < clip.canonicalJoints.size()) {
                        dstBone = int(clip.canonicalJoints[int(j)]);
                    }
                    if (dstBone < 0 || uint32_t(dstBone) >= rec.boneCount)
                        continue;
                    const float* m0 = clip.poses.constData() + (size_t(f0) * size_t(clip.jointCount) + size_t(j)) * 12u;
                    const float* m1 = clip.poses.constData() + (size_t(f1) * size_t(clip.jointCount) + size_t(j)) * 12u;
                    float* dst = frameBones.data() + size_t(dstBone) * 12u;
                    for (int k = 0; k < 12; ++k) {
                        const float v = m0[k] + (m1[k] - m0[k]) * t;
                        dst[k] = std::isfinite(v) ? v : kIdentity3x4[k];
                    }
                }
                writeBonePoseRow(rec.poseTexRgba32f, rec.boneCount, row * framesPerClip + f,
                                 frameBones.constData(), rec.boneCount);
            }
        }
    }

    const uint64_t geoBytes = uint64_t(rec.vertices.size()) * sizeof(SkinnedVertex) +
                              uint64_t(rec.indices.size()) * sizeof(uint32_t);
    const uint64_t poseBytes = uint64_t(rec.poseTexRgba32f.size()) * sizeof(float);
    const uint64_t texBytes = uint64_t(rec.customAlbedoRgba.size()) + uint64_t(rec.helmetRgba.size());
    rec.geoPoseBytes = geoBytes + poseBytes + texBytes;
    ++rec.poseVersion;
}

OsmArchetype Actors::archetypeFromSpecies(const QString& modId, const OsmArchetypeDesc* desc)
{
    if (modId.isEmpty() || !desc)
        return 0;

    const QString speciesKey = fixedText(desc->species_key, sizeof desc->species_key);
    const QString customPack = fixedText(desc->custom_pack_id, sizeof desc->custom_pack_id);
    const QString customRig = fixedText(desc->custom_rig_file, sizeof desc->custom_rig_file);
    const QString outfitPack = fixedText(desc->outfit_pack_id, sizeof desc->outfit_pack_id);
    const QString outfitTex = fixedText(desc->outfit_tex_file, sizeof desc->outfit_tex_file);
    const SpeciesMapping sm = resolveSpecies(speciesKey, desc->dna_hash);
    const OutfitSpec outfit = resolveOutfit(desc->outfit_kind, sm.skinFamily);
    const float bodyScale = std::isfinite(desc->body_scale_hint) && desc->body_scale_hint > 0.f
                                ? std::clamp(desc->body_scale_hint, 0.25f, 4.f)
                                : 1.f;

    const mods::Packs* packs = nullptr;
    {
        QMutexLocker locked(&m_lock);
        packs = m_packs;
    }

    ArchetypeRecord rec;
    rec.modId = modId;
    rec.outfitPack = outfitPack;
    rec.outfitTexOverride = outfitTex;
    rec.species = sm;
    rec.outfit = outfit;
    rec.chroma = desc->chroma;
    rec.accentPrimary = desc->accent_rgba_primary ? desc->accent_rgba_primary : 0xffffffffu;
    rec.accentSecondary = desc->accent_rgba_secondary ? desc->accent_rgba_secondary : 0xffffffffu;
    rec.bodyScale = bodyScale;
    rec.familyVariantKey = (uint64_t(::qHash(sm.resolvedKey)) << 32) ^
                           (uint64_t(outfit.outfitId) << 8) ^
                           uint64_t(sm.skinFamily & 3);

    if (!customRig.isEmpty()) {
        if (!packs)
            return 0;
        const QByteArray rigBytes = packs->readFileForMod(modId, customPack, customRig, kMaxAssetBytes);
        if (rigBytes.isEmpty())
            return 0;
        OsmmData parsed;
        if (!Parts::parseOsmm(rigBytes, &parsed))
            return 0;
        rec.isCustomRig = true;
        rec.clipNames = parsed.clipNames;
        rec.boneCount = parsed.version == 2u ? std::clamp<uint32_t>(parsed.jointCount, 1u, kMaxJoints) : 1u;
        rec.neckBone = rec.boneCount > 1u ? std::min<uint32_t>(1u, rec.boneCount - 1u) : 0u;
        rec.headBone = rec.boneCount > 2u ? std::min<uint32_t>(2u, rec.boneCount - 1u) : rec.neckBone;
        rec.handBone = rec.boneCount - 1u;
        if (parsed.version == 2u) {
            for (int j = 0; j < parsed.joints.size(); ++j) {
                const QString jn = fixedText(parsed.joints[j].name, sizeof parsed.joints[j].name).toLower();
                rec.jointNameToIndex.insert(jn, j);
                if (jn.contains(QStringLiteral("neck"))) {
                    rec.neckBone = uint32_t(j);
                    std::memcpy(rec.neckPivot, parsed.joints[j].restPos, sizeof rec.neckPivot);
                } else if (jn.contains(QStringLiteral("head"))) {
                    rec.headBone = uint32_t(j);
                    std::memcpy(rec.headPivot, parsed.joints[j].restPos, sizeof rec.headPivot);
                } else if (jn.contains(QStringLiteral("hand_r")) || jn.contains(QStringLiteral("righthand")) || jn.contains(QStringLiteral("wrist_r"))) {
                    rec.handBone = uint32_t(j);
                    std::memcpy(rec.handRestPivot, parsed.joints[j].restPos, sizeof rec.handRestPivot);
                }
            }
        }
        rec.vertices.resize(int(parsed.vertexCount));
        for (uint32_t v = 0u; v < parsed.vertexCount; ++v) {
            SkinnedVertex sv = {};
            sv.pos[0] = parsed.positions[int(v * 3u + 0u)];
            sv.pos[1] = parsed.positions[int(v * 3u + 1u)];
            sv.pos[2] = parsed.positions[int(v * 3u + 2u)];
            sv.norm[0] = parsed.normals[int(v * 3u + 0u)];
            sv.norm[1] = parsed.normals[int(v * 3u + 1u)];
            sv.norm[2] = parsed.normals[int(v * 3u + 2u)];
            sv.uv[0] = parsed.uvs[int(v * 2u + 0u)];
            sv.uv[1] = parsed.uvs[int(v * 2u + 1u)];
            if (parsed.version == 2u) {
                for (int k = 0; k < 4; ++k) {
                    sv.boneIdx[k] = float(parsed.boneIdx[int(v * 4u + uint32_t(k))]);
                    sv.boneWt[k] = float(parsed.boneWt[int(v * 4u + uint32_t(k))]);
                }
            } else {
                sv.boneIdx[0] = 0.f;
                sv.boneWt[0] = 255.f;
            }
            sv.matSlot = 1.f;
            rec.vertices[int(v)] = sv;
        }
        rec.indices = parsed.indices;
        rec.poseFramesPerClip = kDefaultPoseFrames;

        const int dot = customRig.lastIndexOf(QLatin1Char('.'));
        if (dot > 0) {
            const QString pngName = customRig.left(dot) + QStringLiteral(".png");
            const QByteArray pngBytes = packs->readFileForMod(modId, customPack, pngName, kMaxAssetBytes);
            if (!pngBytes.isEmpty())
                decodePngRgba(pngBytes, &rec.customAlbedoRgba, &rec.customAlbedoW, &rec.customAlbedoH);
        }
    } else {
        QVector<float> pos, norm, uv, matSlot;
        QVector<uint32_t> idx;
        QVector<uint8_t> bIdx, bWt;
        const bool loadedReal = loadDna3FromQtResources(sm, outfit, modId, outfitPack, outfitTex, packs,
                                                        pos, norm, uv, idx, bIdx, bWt, matSlot,
                                                        rec.customAlbedoRgba, rec.customAlbedoW, rec.customAlbedoH,
                                                        rec.helmetRgba, rec.helmetW, rec.helmetH);
        if (!loadedReal) {
            buildProxyHumanoid(pos, norm, uv, idx, bIdx, bWt, matSlot);
        } else {
            buildDefaultHumanStandRig(rec.standBones, rec.standPivots);
            rec.hasStandRig = true;
            rec.neckPivot[0] = 0.f; rec.neckPivot[1] = 0.f; rec.neckPivot[2] = 4.70f;
            rec.headPivot[0] = 0.f; rec.headPivot[1] = 0.f; rec.headPivot[2] = 5.30f;
            // Invert standBones[kDefaultRightHandBone] on standPivots[kDefaultRightHandBone] to recover
            // the rest-pose wrist point, then offset +0.25 ft along rest +y into the palm.
            {
                const float* rb = rec.standBones + size_t(kDefaultRightHandBone) * 12u;
                const float* sp = rec.standPivots + size_t(kDefaultRightHandBone) * 3u;
                const float a00 = rb[0], a01 = rb[1], a02 = rb[2];
                const float a10 = rb[4], a11 = rb[5], a12 = rb[6];
                const float a20 = rb[8], a21 = rb[9], a22 = rb[10];
                const float det = a00 * (a11 * a22 - a12 * a21) - a01 * (a10 * a22 - a12 * a20) + a02 * (a10 * a21 - a11 * a20);
                if (std::fabs(det) > 1e-6f && std::isfinite(det)) {
                    const float invDet = 1.f / det;
                    const float dx = sp[0] - rb[3];
                    const float dy = sp[1] - rb[7];
                    const float dz = sp[2] - rb[11];
                    const float rx = ((a11 * a22 - a12 * a21) * dx + (a02 * a21 - a01 * a22) * dy + (a01 * a12 - a02 * a11) * dz) * invDet;
                    const float ry = ((a12 * a20 - a10 * a22) * dx + (a00 * a22 - a02 * a20) * dy + (a02 * a10 - a00 * a12) * dz) * invDet;
                    const float rz = ((a10 * a21 - a11 * a20) * dx + (a01 * a20 - a00 * a21) * dy + (a00 * a11 - a01 * a10) * dz) * invDet;
                    if (std::isfinite(rx) && std::isfinite(ry) && std::isfinite(rz)) {
                        rec.handRestPivot[0] = rx;
                        rec.handRestPivot[1] = ry + 0.25f;
                        rec.handRestPivot[2] = rz;
                    }
                }
            }
        }
        const int vCount = pos.size() / 3;
        rec.vertices.resize(vCount);
        for (int v = 0; v < vCount; ++v) {
            SkinnedVertex sv = {};
            sv.pos[0] = pos[v * 3 + 0]; sv.pos[1] = pos[v * 3 + 1]; sv.pos[2] = pos[v * 3 + 2];
            sv.norm[0] = norm[v * 3 + 0]; sv.norm[1] = norm[v * 3 + 1]; sv.norm[2] = norm[v * 3 + 2];
            sv.uv[0] = uv[v * 2 + 0]; sv.uv[1] = uv[v * 2 + 1];
            for (int k = 0; k < 4; ++k) {
                sv.boneIdx[k] = float(bIdx[v * 4 + k]);
                sv.boneWt[k] = float(bWt[v * 4 + k]);
            }
            sv.matSlot = matSlot[v];
            rec.vertices[v] = sv;
        }
        rec.indices = idx;
        rec.boneCount = kCanonicalBoneCount;
        rec.neckBone = 8u;
        rec.headBone = 7u;
        rec.handBone = kDefaultRightHandBone;
        rec.poseFramesPerClip = kDefaultPoseFrames;
        if (rec.customAlbedoRgba.isEmpty() && !outfitTex.isEmpty() && packs) {
            const QByteArray pngBytes = packs->readFileForMod(modId, outfitPack, outfitTex, kMaxAssetBytes);
            if (!pngBytes.isEmpty())
                decodePngRgba(pngBytes, &rec.customAlbedoRgba, &rec.customAlbedoW, &rec.customAlbedoH);
        }
    }

    QMutexLocker locked(&m_lock);
    maybeLoadRetargetLocked(modId, outfitPack, packs);
    bakePoseTableLocked(rec);
    rec.readyState = 1u;

    const OsmArchetype handle = m_nextArchetype++;
    rec.handle = handle;
    const bool usesPackOutfit = !outfit.albedoFile.isEmpty() || !outfitTex.isEmpty();
    if (!rec.isCustomRig && rec.customAlbedoRgba.isEmpty() && usesPackOutfit) {
        const OutfitCacheKey ock{modId, outfitPack, outfitTex, outfit.outfitId};
        const uint64_t oKey = ensureOutfitKeyLocked(ock);
        rec.outfitLruKey = oKey;
        if (!m_cachedOutfits.contains(oKey)) {
            const QVector<uint64_t> evOutfit = m_lru.put(oKey, kOutfitTotalBytes);
            handleEvictionsLocked(evOutfit);
            if (m_lru.contains(oKey))
                m_cachedOutfits.insert(oKey, ock);
            else
                rec.outfitLruKey = 0;
        } else {
            m_lru.touch(oKey);
        }
    }

    const QVector<uint64_t> evicted = m_lru.put(uint64_t(handle), rec.geoPoseBytes);
    handleEvictionsLocked(evicted);
    if (rec.outfitLruKey != 0 && !m_cachedOutfits.contains(rec.outfitLruKey))
        rec.outfitLruKey = 0;
    if (!m_lru.contains(uint64_t(handle)))
        rec.readyState = 2u;
    m_archetypes.insert(handle, std::move(rec));
    return handle;
}

uint32_t Actors::archetypeReady(const QString& modId, OsmArchetype arch) const
{
    if (modId.isEmpty() || !arch)
        return 0u;
    QMutexLocker locked(&m_lock);
    const auto it = m_archetypes.constFind(arch);
    if (it == m_archetypes.constEnd() || it->modId != modId)
        return 0u;
    return it->readyState;
}

void Actors::archetypeFree(const QString& modId, OsmArchetype arch)
{
    if (modId.isEmpty() || !arch)
        return;
    QMutexLocker locked(&m_lock);
    const auto it = m_archetypes.find(arch);
    if (it == m_archetypes.end() || it->modId != modId)
        return;
    m_lru.remove(uint64_t(arch));
    m_archetypes.erase(it);
    m_pendingGlFree.append(arch);
    for (auto qit = m_queues.begin(); qit != m_queues.end();) {
        QVector<QueuedActor>& list = qit.value();
        list.erase(std::remove_if(list.begin(), list.end(), [&](const QueuedActor& qa) {
            return qa.modId == modId && qa.inst.archetype == arch;
        }), list.end());
        if (list.isEmpty())
            qit = m_queues.erase(qit);
        else
            ++qit;
    }
}

OsmClip Actors::clipLoad(const QString& modId, const QString& packId, const QString& file)
{
    if (modId.isEmpty() || file.isEmpty())
        return 0u;
    const mods::Packs* packs = nullptr;
    {
        QMutexLocker locked(&m_lock);
        packs = m_packs;
    }
    if (!packs)
        return 0u;
    const QByteArray bytes = packs->readFileForMod(modId, packId, file, kMaxOsmaFileBytes);
    if (bytes.isEmpty())
        return 0u;
    OsmaClipData parsed;
    if (!parseOsma(bytes, &parsed))
        return 0u;

    QMutexLocker locked(&m_lock);
    maybeLoadRetargetLocked(modId, packId, packs);
    const OsmClip handle = m_nextClip++;
    m_clips.insert(handle, ClipRecord{handle, modId, packId, file, canonicalClipIndexForFile(file), std::move(parsed)});
    // Re-bake existing ready archetypes owned by this mod so late-loaded clips update GPU poseTex cleanly.
    for (auto ait = m_archetypes.begin(); ait != m_archetypes.end(); ++ait) {
        if (ait->modId == modId && ait->readyState == 1u) {
            bakePoseTableLocked(ait.value());
            const QVector<uint64_t> ev = m_lru.put(uint64_t(ait.key()), ait->geoPoseBytes);
            handleEvictionsLocked(ev);
            if (!m_lru.contains(uint64_t(ait.key())))
                ait->readyState = 2u;
        }
    }
    return handle;
}

uint32_t Actors::submit(const QString& modId, uint32_t frameKind, uint32_t frameHandle,
                        const OsmActorInstance* list, uint32_t stride, uint32_t count,
                        QVector<AcceptedAnchor>* outAcceptedAnchors)
{
    if (outAcceptedAnchors)
        outAcceptedAnchors->clear();
    if (modId.isEmpty() || !list || count == 0u)
        return 0u;
    if (frameKind != OSM_FRAME_SHIP && frameKind != OSM_FRAME_BUILDING && frameKind != OSM_FRAME_WORLD)
        return 0u;
    if (stride < sizeof(OsmActorInstance))
        return 0u;
    if (count > std::numeric_limits<uint32_t>::max() / stride)
        return 0u;

    const uint32_t capped = std::min<uint32_t>(count, kMaxInstancesPerFrame);
    const uint8_t* raw = reinterpret_cast<const uint8_t*>(list);

    QMutexLocker locked(&m_lock);
    QVector<QueuedActor> accepted;
    accepted.reserve(int(capped));
    for (uint32_t i = 0u; i < capped; ++i) {
        OsmActorInstance inst = {};
        std::memcpy(&inst, raw + size_t(i) * size_t(stride), sizeof inst);
        if (!inst.archetype || !isFiniteAffine12(inst.xform))
            continue;
        if (!std::isfinite(inst.phase_a) || !std::isfinite(inst.phase_b) || !std::isfinite(inst.blend) ||
            !std::isfinite(inst.head_yaw) || !std::isfinite(inst.head_pitch) ||
            !std::isfinite(inst.light[0]) || !std::isfinite(inst.light[1]) ||
            !std::isfinite(inst.light[2]) || !std::isfinite(inst.light[3])) {
            continue;
        }
        const auto ait = m_archetypes.constFind(inst.archetype);
        if (ait == m_archetypes.constEnd() || ait->modId != modId)
            continue;
        m_lru.touch(uint64_t(inst.archetype));
        if (ait->outfitLruKey != 0)
            m_lru.touch(ait->outfitLruKey);
        accepted.append(QueuedActor{modId, inst});
    }

    const uint64_t fk = packFrameKey(frameKind, frameHandle);
    QVector<QueuedActor>& dst = m_queues[fk];
    dst.erase(std::remove_if(dst.begin(), dst.end(), [&](const QueuedActor& qa) {
        return qa.modId == modId;
    }), dst.end());
    uint32_t appended = 0u;
    if (outAcceptedAnchors)
        outAcceptedAnchors->reserve(accepted.size());
    for (const QueuedActor& qa : qAsConst(accepted)) {
        if (uint32_t(dst.size()) >= kMaxInstancesPerFrame)
            break;
        dst.append(qa);
        ++appended;
        if (outAcceptedAnchors && qa.inst.actor_id != 0u) {
            AcceptedAnchor anchor;
            anchor.actorId = qa.inst.actor_id;
            anchor.pos[0] = qa.inst.xform[3];
            anchor.pos[1] = qa.inst.xform[7];
            anchor.pos[2] = qa.inst.xform[11];
            outAcceptedAnchors->append(anchor);
        }
    }
    if (dst.isEmpty())
        m_queues.remove(fk);
    return appended;
}

void Actors::setFramePass(int pass, const double* projection)
{
    QMutexLocker locked(&m_lock);
    m_hasExplicitPass = true;
    m_renderPass = pass;
    if (projection && isFinite16d(projection)) {
        std::memcpy(m_passProjection, projection, sizeof m_passProjection);
        m_hasPassProjection = true;
    } else {
        m_hasPassProjection = false;
    }
}

void Actors::captureSunShadows(const void* cascadesA, const void* cascadesB)
{
    QMutexLocker locked(&m_lock);
    m_hasSunShadows = (cascadesA != nullptr || cascadesB != nullptr);
    ++m_sunShadowStamp;
    if (m_activeShadowStamp != m_sunShadowStamp) {
        m_activeShadowStamp = m_sunShadowStamp;
        m_shadowCascadeKeys.clear();
    }
}

void Actors::captureLightShadows(const void* lightShadows)
{
    QMutexLocker locked(&m_lock);
    m_hasLightShadows = (lightShadows != nullptr);
    ++m_lightShadowStamp;
}

void Actors::samplePoseRowLocked(const ArchetypeRecord& arch, uint32_t clipRow, float phase, uint32_t boneIdx, float out12[12]) const
{
    std::memcpy(out12, kIdentity3x4, sizeof kIdentity3x4);
    if (boneIdx >= arch.boneCount || arch.poseTexRgba32f.isEmpty() || arch.poseClipCount == 0u || arch.poseFramesPerClip == 0u)
        return;
    const uint32_t texW = arch.boneCount * 3u;
    const uint32_t c = std::min<uint32_t>(clipRow, arch.poseClipCount - 1u);
    const float p = std::isfinite(phase) ? (phase - std::floor(phase)) : 0.f;
    const float fPos = p * float(arch.poseFramesPerClip);
    const uint32_t f0 = uint32_t(std::floor(fPos)) % arch.poseFramesPerClip;
    const uint32_t f1 = (f0 + 1u) % arch.poseFramesPerClip;
    const float t = fPos - std::floor(fPos);
    const size_t b0 = (size_t(c * arch.poseFramesPerClip + f0) * size_t(texW) + size_t(boneIdx) * 3u) * 4u;
    const size_t b1 = (size_t(c * arch.poseFramesPerClip + f1) * size_t(texW) + size_t(boneIdx) * 3u) * 4u;
    if (b0 + 11u >= size_t(arch.poseTexRgba32f.size()) || b1 + 11u >= size_t(arch.poseTexRgba32f.size()))
        return;
    for (int k = 0; k < 12; ++k) {
        const float v0 = arch.poseTexRgba32f[int(b0 + uint32_t(k))];
        const float v1 = arch.poseTexRgba32f[int(b1 + uint32_t(k))];
        const float v = v0 + (v1 - v0) * t;
        out12[k] = std::isfinite(v) ? v : kIdentity3x4[k];
    }
}

void Actors::cacheHandBoneTransformLocked(uint32_t frameKind, uint32_t frameHandle,
                                          const QueuedActor& qa, const ArchetypeRecord& arch)
{
    const uint32_t rowA = resolveClipRowLocked(arch, qa.inst.clip_a);
    const uint32_t rowB = resolveClipRowLocked(arch, qa.inst.clip_b);
    float matA[12], matB[12], boneMat[12];
    samplePoseRowLocked(arch, rowA, qa.inst.phase_a, arch.handBone, matA);
    samplePoseRowLocked(arch, rowB, qa.inst.phase_b, arch.handBone, matB);
    const float blend = std::isfinite(qa.inst.blend) ? std::clamp(qa.inst.blend, 0.f, 1.f) : 0.f;
    for (int k = 0; k < 12; ++k)
        boneMat[k] = matA[k] + (matB[k] - matA[k]) * blend;

    // Transform rest-pose hand palm pivot (scaled by bodyScale) through the skinning matrix
    // so prop origin (0, 0, 0) lands inside the actor's posed hand instead of the rotated waist.
    const float px = arch.handRestPivot[0] * arch.bodyScale;
    const float py = arch.handRestPivot[1] * arch.bodyScale;
    const float pz = arch.handRestPivot[2] * arch.bodyScale;
    boneMat[3] = boneMat[0] * px + boneMat[1] * py + boneMat[2] * pz + boneMat[3];
    boneMat[7] = boneMat[4] * px + boneMat[5] * py + boneMat[6] * pz + boneMat[7];
    boneMat[11] = boneMat[8] * px + boneMat[9] * py + boneMat[10] * pz + boneMat[11];

    float worldHand[12];
    mul3x4(qa.inst.xform, boneMat, worldHand);
    HandBoneEntry entry;
    entry.modId = qa.modId;
    entry.mat4 = {
        worldHand[0], worldHand[4], worldHand[8], 0.f,
        worldHand[1], worldHand[5], worldHand[9], 0.f,
        worldHand[2], worldHand[6], worldHand[10], 0.f,
        worldHand[3], worldHand[7], worldHand[11], 1.f,
    };
    m_handBones.insert(ActorKey{frameKind, frameHandle, qa.inst.actor_id}, std::move(entry));
}

bool Actors::resolveAtomModelMatrixLocked(const void* atomPtr, double outModel[16]) const
{
    if (!atomPtr || !m_matrixLookup || !m_frameMatrices || !m_atomIdOffset)
        return false;
    const void* idPtr = static_cast<const char*>(atomPtr) + m_atomIdOffset;
    const double* model = m_matrixLookup(m_frameMatrices, idPtr);
    if (!model || (m_identityMatrix && model == m_identityMatrix()))
        return false;
    if (!isFinite16d(model))
        return false;
    std::memcpy(outModel, model, 16u * sizeof(double));
    return true;
}

void Actors::renderFrameBatch(uint32_t frameKind, uint32_t frameHandle, bool isShip,
                              const double modelCol[16], const double projCol[16],
                              const float eyeLocal[3], const float ambientRgb[3],
                              bool useSunShadow, bool useLightShadow)
{
    Q_UNUSED(useSunShadow);
    Q_UNUSED(useLightShadow);

    struct PropDrawItem
    {
        QString modId;
        OsmMesh mesh = 0;
        std::array<float, 16> mat4 = {};
        float tint[4] = {};
        float light[4] = {};
    };
    QVector<QueuedActor> batch;
    QHash<OsmArchetype, ArchetypeRecord> archCopies;
    QVector<PropDrawItem> propItems;
    const mods::Packs* packs = nullptr;
    const Parts* parts = nullptr;
    {
        QMutexLocker locked(&m_lock);
        packs = m_packs;
        parts = m_parts;
        const auto qit = m_queues.constFind(packFrameKey(frameKind, frameHandle));
        if (qit != m_queues.constEnd() && !qit->isEmpty()) {
            batch = qit.value();
            for (const QueuedActor& qa : qAsConst(batch)) {
                const auto ait = m_archetypes.constFind(qa.inst.archetype);
                if (ait == m_archetypes.constEnd() || ait->readyState != 1u)
                    continue;
                const float dx = qa.inst.xform[3] - eyeLocal[0];
                const float dy = qa.inst.xform[7] - eyeLocal[1];
                const float dz = qa.inst.xform[11] - eyeLocal[2];
                if (classifyLod(std::sqrt(dx * dx + dy * dy + dz * dz), isShip) == LodBucket::Near) {
                    cacheHandBoneTransformLocked(frameKind, frameHandle, qa, ait.value());
                    if (qa.inst.prop_mesh != 0u) {
                        const auto hit = m_handBones.constFind(ActorKey{frameKind, frameHandle, qa.inst.actor_id});
                        if (hit != m_handBones.constEnd()) {
                            PropDrawItem pi;
                            pi.modId = qa.modId;
                            pi.mesh = qa.inst.prop_mesh;
                            pi.mat4 = hit->mat4;
                            unpackRgbaVec4(qa.inst.tint_rgba ? qa.inst.tint_rgba : 0xffffffffu, pi.tint);
                            std::memcpy(pi.light, qa.inst.light, sizeof pi.light);
                            propItems.append(pi);
                        }
                    }
                }
                if (!archCopies.contains(qa.inst.archetype))
                    archCopies.insert(qa.inst.archetype, ait.value());
            }
        }
    }

    QOpenGLContext* ctx = QOpenGLContext::currentContext();
    if (!ctx)
        return;
    ActorGlState* st = ensureActorGlState(this, ctx);
    if (!st)
        return;

    // Drain pending GL deletions ONLY after confirming valid GL context & state (even if batch is empty).
    QVector<OsmArchetype> freeArch;
    QVector<uint64_t> freeOutfits;
    {
        QMutexLocker locked(&m_lock);
        freeArch = std::move(m_pendingGlFree);
        freeOutfits = std::move(m_pendingOutfitFree);
    }
    const ActorGlProcs& gl = st->gl;
    const KeptGl kept(gl);
    drainPendingGl(st, freeArch, freeOutfits);

    if (batch.isEmpty() || archCopies.isEmpty())
        return;

    float mv[16], mvp[16];
    for (int i = 0; i < 16; ++i)
        mv[i] = float(modelCol[i]);
    mulColMajor4(projCol, modelCol, mvp);

    QHash<OsmArchetype, QVector<float>> grouped;
    for (const QueuedActor& qa : qAsConst(batch)) {
        const auto arIt = archCopies.constFind(qa.inst.archetype);
        if (arIt == archCopies.constEnd())
            continue;
        const float dx = qa.inst.xform[3] - eyeLocal[0];
        const float dy = qa.inst.xform[7] - eyeLocal[1];
        const float dz = qa.inst.xform[11] - eyeLocal[2];
        const LodBucket lod = classifyLod(std::sqrt(dx * dx + dy * dy + dz * dz), isShip);
        float tint[4];
        unpackRgbaVec4(qa.inst.tint_rgba ? qa.inst.tint_rgba : 0xffffffffu, tint);
        const float headYaw = (lod == LodBucket::Near) ? qa.inst.head_yaw : 0.f;
        const float headPitch = (lod == LodBucket::Near) ? qa.inst.head_pitch : 0.f;
        const uint32_t rowA = resolveClipRowLocked(arIt.value(), qa.inst.clip_a);
        const uint32_t rowB = resolveClipRowLocked(arIt.value(), qa.inst.clip_b);
        QVector<float>& buf = grouped[qa.inst.archetype];
        buf << qa.inst.xform[0] << qa.inst.xform[1] << qa.inst.xform[2] << qa.inst.xform[3]
            << qa.inst.xform[4] << qa.inst.xform[5] << qa.inst.xform[6] << qa.inst.xform[7]
            << qa.inst.xform[8] << qa.inst.xform[9] << qa.inst.xform[10] << qa.inst.xform[11]
            << float(rowA) << float(rowB) << qa.inst.phase_a << qa.inst.phase_b
            << qa.inst.blend << headYaw << headPitch << float(qa.inst.flags)
            << tint[0] << tint[1] << tint[2] << tint[3]
            << qa.inst.light[0] << qa.inst.light[1] << qa.inst.light[2] << qa.inst.light[3];
    }

    auto ensureUploaded = [&](OsmArchetype archHandle, const ArchetypeRecord& rec) {
        if (!st->archetypes.contains(archHandle)) {
            ActorGlBuffer ab;
            ab.boneCount = rec.boneCount;
            ab.poseClipCount = rec.poseClipCount;
            ab.poseFramesPerClip = rec.poseFramesPerClip;
            ab.indexCount = GLsizei(rec.indices.size());
            gl.GenVertexArrays(1, &ab.vao);
            gl.GenBuffers(1, &ab.vbo);
            gl.GenBuffers(1, &ab.ebo);
            gl.BindVertexArray(ab.vao);
            gl.BindBuffer(GL_ARRAY_BUFFER, ab.vbo);
            gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(size_t(rec.vertices.size()) * sizeof(SkinnedVertex)), rec.vertices.constData(), GL_STATIC_DRAW);
            gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, ab.ebo);
            gl.BufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(size_t(rec.indices.size()) * sizeof(uint32_t)), rec.indices.constData(), GL_STATIC_DRAW);
            const GLsizei stride = GLsizei(sizeof(SkinnedVertex));
            gl.EnableVertexAttribArray(0);
            gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SkinnedVertex, pos)));
            gl.EnableVertexAttribArray(1);
            gl.VertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SkinnedVertex, norm)));
            gl.EnableVertexAttribArray(2);
            gl.VertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SkinnedVertex, uv)));
            gl.EnableVertexAttribArray(3);
            gl.VertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SkinnedVertex, boneIdx)));
            gl.EnableVertexAttribArray(4);
            gl.VertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SkinnedVertex, boneWt)));
            gl.EnableVertexAttribArray(5);
            gl.VertexAttribPointer(5, 1, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SkinnedVertex, matSlot)));
            gl.GenTextures(1, &ab.poseTex);
            if (!rec.customAlbedoRgba.isEmpty() && rec.customAlbedoW && rec.customAlbedoH) {
                gl.ActiveTexture(GL_TEXTURE0);
                gl.GenTextures(1, &ab.customAlbedoTex);
                gl.BindTexture(GL_TEXTURE_2D, ab.customAlbedoTex);
                gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
                gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(rec.customAlbedoW), GLsizei(rec.customAlbedoH),
                              0, GL_RGBA, GL_UNSIGNED_BYTE, rec.customAlbedoRgba.constData());
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                ab.hasCustomAlbedo = true;
            }
            if (!rec.helmetRgba.isEmpty() && rec.helmetW && rec.helmetH) {
                gl.ActiveTexture(GL_TEXTURE4);
                gl.GenTextures(1, &ab.helmetTex);
                gl.BindTexture(GL_TEXTURE_2D, ab.helmetTex);
                gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
                gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(rec.helmetW), GLsizei(rec.helmetH),
                              0, GL_RGBA, GL_UNSIGNED_BYTE, rec.helmetRgba.constData());
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                ab.hasHelmetTex = true;
            }
            st->archetypes.insert(archHandle, ab);
        }
        ActorGlBuffer& ab = st->archetypes[archHandle];
        if (!ab.hasCustomAlbedo && !rec.customAlbedoRgba.isEmpty() && rec.customAlbedoW && rec.customAlbedoH) {
            gl.ActiveTexture(GL_TEXTURE0);
            gl.GenTextures(1, &ab.customAlbedoTex);
            gl.BindTexture(GL_TEXTURE_2D, ab.customAlbedoTex);
            gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
            gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(rec.customAlbedoW), GLsizei(rec.customAlbedoH),
                          0, GL_RGBA, GL_UNSIGNED_BYTE, rec.customAlbedoRgba.constData());
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            ab.hasCustomAlbedo = true;
        }
        if (!ab.hasHelmetTex && !rec.helmetRgba.isEmpty() && rec.helmetW && rec.helmetH) {
            gl.ActiveTexture(GL_TEXTURE4);
            gl.GenTextures(1, &ab.helmetTex);
            gl.BindTexture(GL_TEXTURE_2D, ab.helmetTex);
            gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
            gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(rec.helmetW), GLsizei(rec.helmetH),
                          0, GL_RGBA, GL_UNSIGNED_BYTE, rec.helmetRgba.constData());
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            ab.hasHelmetTex = true;
        }
        if (ab.poseVersion != rec.poseVersion) {
            ab.boneCount = rec.boneCount;
            ab.poseClipCount = rec.poseClipCount;
            ab.poseFramesPerClip = rec.poseFramesPerClip;
            gl.ActiveTexture(GL_TEXTURE2);
            gl.BindTexture(GL_TEXTURE_2D, ab.poseTex);
            gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, GLsizei(rec.boneCount * 3u),
                          GLsizei(rec.poseClipCount * rec.poseFramesPerClip), 0,
                          GL_RGBA, GL_FLOAT, rec.poseTexRgba32f.constData());
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            ab.poseVersion = rec.poseVersion;
        }
    };

    gl.Enable(GL_DEPTH_TEST);
    gl.DepthMask(GL_TRUE);
    gl.Enable(GL_BLEND);
    gl.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    gl.UseProgram(st->program);
    gl.UniformMatrix4fv(st->uMv, 1, GL_FALSE, mv);
    gl.UniformMatrix4fv(st->uMvp, 1, GL_FALSE, mvp);
    gl.Uniform1i(st->uAlbedo, 0);
    gl.Uniform1i(st->uMask, 1);
    gl.Uniform1i(st->uPoseTex, 2);
    gl.Uniform1i(st->uInstances, 3);
    gl.Uniform1i(st->uHelmetTex, 4);
    gl.Uniform3f(st->uAmbient, ambientRgb[0], ambientRgb[1], ambientRgb[2]);
    gl.Uniform3f(st->uFogColor, ambientRgb[0], ambientRgb[1], ambientRgb[2]);
    gl.Uniform1f(st->uFogDensity, isShip ? 0.f : 0.0008f);
    gl.Uniform1f(st->uFarStart, isShip ? 220.f : 400.f);
    gl.Uniform1f(st->uFarEnd, isShip ? 280.f : 520.f);

    for (auto git = grouped.cbegin(); git != grouped.cend(); ++git) {
        const OsmArchetype archHandle = git.key();
        const QVector<float>& instFloats = git.value();
        const GLsizei instCount = GLsizei(instFloats.size() / int(kInstanceTexels * 4u));
        if (instCount <= 0)
            continue;
        const ArchetypeRecord& rec = archCopies[archHandle];
        ensureUploaded(archHandle, rec);

        const ActorGlBuffer& abRef = st->archetypes[archHandle];
        OutfitGlTextures ot;
        bool outfitStillCached = false;
        const bool hasPackOutfit = !rec.outfit.albedoFile.isEmpty() || !rec.outfitTexOverride.isEmpty();
        if (!rec.isCustomRig && !abRef.hasCustomAlbedo && hasPackOutfit && rec.outfitLruKey != 0) {
            QMutexLocker locked(&m_lock);
            outfitStillCached = m_cachedOutfits.contains(rec.outfitLruKey);
        }
        if (outfitStillCached) {
            if (!st->outfits.contains(rec.outfitLruKey)) {
                OutfitGlTextures created;
                if (packs) {
                    QByteArray rgba;
                    uint32_t w = 0, h = 0;
                    const QString albedoFile = rec.outfitTexOverride.isEmpty() ? rec.outfit.albedoFile : rec.outfitTexOverride;
                    if (!albedoFile.isEmpty()) {
                        const QByteArray abBytes = packs->readFileForMod(rec.modId, rec.outfitPack, albedoFile, kMaxAssetBytes);
                        if (decodePngRgba(abBytes, &rgba, &w, &h)) {
                            gl.ActiveTexture(GL_TEXTURE0);
                            gl.GenTextures(1, &created.albedo);
                            gl.BindTexture(GL_TEXTURE_2D, created.albedo);
                            gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
                            gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(w), GLsizei(h), 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.constData());
                            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                        }
                    }
                    rgba.clear();
                    if (!rec.outfit.maskFile.isEmpty()) {
                        const QByteArray mkBytes = packs->readFileForMod(rec.modId, rec.outfitPack, rec.outfit.maskFile, kMaxAssetBytes);
                        if (decodePngRgba(mkBytes, &rgba, &w, &h)) {
                            gl.ActiveTexture(GL_TEXTURE1);
                            gl.GenTextures(1, &created.mask);
                            gl.BindTexture(GL_TEXTURE_2D, created.mask);
                            gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
                            gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(w), GLsizei(h), 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.constData());
                            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                        }
                    }
                }
                st->outfits.insert(rec.outfitLruKey, created);
            }
            ot = st->outfits.value(rec.outfitLruKey);
        }

        const ActorGlBuffer& ab = st->archetypes[archHandle];
        const GLuint albedoTex = ab.hasCustomAlbedo ? ab.customAlbedoTex : (ot.albedo ? ot.albedo : st->whiteTex);
        const GLuint maskTex = ot.mask ? ot.mask : st->zeroMaskTex;

        gl.BindBuffer(GL_TEXTURE_BUFFER, st->instBuffer);
        gl.BufferData(GL_TEXTURE_BUFFER, GLsizeiptr(size_t(instFloats.size()) * sizeof(float)), instFloats.constData(), GL_STREAM_DRAW);
        gl.ActiveTexture(GL_TEXTURE3);
        gl.BindTexture(GL_TEXTURE_BUFFER, st->instTex);
        gl.TexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, st->instBuffer);
        gl.ActiveTexture(GL_TEXTURE0);
        gl.BindTexture(GL_TEXTURE_2D, albedoTex);
        gl.ActiveTexture(GL_TEXTURE1);
        gl.BindTexture(GL_TEXTURE_2D, maskTex);
        gl.ActiveTexture(GL_TEXTURE2);
        gl.BindTexture(GL_TEXTURE_2D, ab.poseTex);
        gl.ActiveTexture(GL_TEXTURE4);
        gl.BindTexture(GL_TEXTURE_2D, ab.hasHelmetTex ? ab.helmetTex : st->whiteTex);
        gl.Uniform1i(st->uHasHelmetTex, ab.hasHelmetTex ? 1 : 0);
        gl.Uniform3f(st->uHelmetTint, 1.f, 1.f, 1.f);

        float accP[4], accS[4];
        unpackRgbaVec4(rec.accentPrimary, accP);
        unpackRgbaVec4(rec.accentSecondary, accS);
        gl.Uniform1i(st->uBoneCount, GLint(ab.boneCount));
        gl.Uniform1i(st->uClipCount, GLint(ab.poseClipCount));
        gl.Uniform1i(st->uFramesPerClip, GLint(ab.poseFramesPerClip));
        gl.Uniform1i(st->uNeckBone, GLint(rec.neckBone));
        gl.Uniform1i(st->uHeadBone, GLint(rec.headBone));
        gl.Uniform3f(st->uNeckPivot, rec.neckPivot[0], rec.neckPivot[1], rec.neckPivot[2]);
        gl.Uniform3f(st->uHeadPivot, rec.headPivot[0], rec.headPivot[1], rec.headPivot[2]);
        gl.Uniform1f(st->uOutfitUOffset, rec.isCustomRig ? 0.f : rec.outfit.uOffset);
        gl.Uniform1f(st->uBodyScale, rec.bodyScale);
        gl.Uniform4f(st->uAccentPrimary, accP[0], accP[1], accP[2], accP[3]);
        gl.Uniform4f(st->uAccentSecondary, accS[0], accS[1], accS[2], accS[3]);

        gl.BindVertexArray(ab.vao);
        gl.DrawElementsInstanced(GL_TRIANGLES, ab.indexCount, GL_UNSIGNED_INT, nullptr, instCount);
    }

    if (parts && !propItems.isEmpty()) {
        struct PropKey
        {
            QString modId;
            OsmMesh mesh = 0;
            bool operator==(const PropKey& o) const { return mesh == o.mesh && modId == o.modId; }
        };
        auto propKeyHash = [](const PropKey& k) -> size_t {
            return size_t(::qHash(k.modId)) ^ (size_t(k.mesh) * 2654435761u);
        };
        std::unordered_map<PropKey, QVector<float>, decltype(propKeyHash)> propBatches(16, propKeyHash);
        for (const PropDrawItem& pi : qAsConst(propItems)) {
            QVector<float>& pb = propBatches[PropKey{pi.modId, pi.mesh}];
            pb << pi.mat4[0] << pi.mat4[4] << pi.mat4[8] << pi.mat4[12]
               << pi.mat4[1] << pi.mat4[5] << pi.mat4[9] << pi.mat4[13]
               << pi.mat4[2] << pi.mat4[6] << pi.mat4[10] << pi.mat4[14]
               << pi.tint[0] << pi.tint[1] << pi.tint[2] << pi.tint[3]
               << pi.light[0] << pi.light[1] << pi.light[2] << pi.light[3];
        }
        gl.UseProgram(st->propProgram);
        gl.UniformMatrix4fv(st->puMvp, 1, GL_FALSE, mvp);
        gl.Uniform1i(st->puInstances, 3);
        gl.Uniform3f(st->puAmbient, ambientRgb[0], ambientRgb[1], ambientRgb[2]);
        for (const auto& entry : propBatches) {
            const PropKey& pk = entry.first;
            // Enforce strict mod ownership without copying vertex/index vectors on cached frames.
            if (!st->props.contains(pk.mesh)) {
                PartGeomData g;
                if (!parts->copyMeshGeometryForMod(pk.modId, pk.mesh, &g))
                    continue;
                const int vCount = g.positions.size() / 3;
                QVector<float> inter(vCount * 6);
                const bool hasNorm = g.normals.size() >= vCount * 3;
                for (int v = 0; v < vCount; ++v) {
                    inter[v * 6 + 0] = g.positions[v * 3 + 0];
                    inter[v * 6 + 1] = g.positions[v * 3 + 1];
                    inter[v * 6 + 2] = g.positions[v * 3 + 2];
                    inter[v * 6 + 3] = hasNorm ? g.normals[v * 3 + 0] : 0.f;
                    inter[v * 6 + 4] = hasNorm ? g.normals[v * 3 + 1] : 0.f;
                    inter[v * 6 + 5] = hasNorm ? g.normals[v * 3 + 2] : 1.f;
                }
                PropGlBuffer pb;
                pb.indexCount = GLsizei(g.indices.size());
                pb.vertCount = vCount;
                gl.GenVertexArrays(1, &pb.vao);
                gl.GenBuffers(1, &pb.vbo);
                gl.GenBuffers(1, &pb.ebo);
                gl.BindVertexArray(pb.vao);
                gl.BindBuffer(GL_ARRAY_BUFFER, pb.vbo);
                gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(size_t(inter.size()) * sizeof(float)), inter.constData(), GL_STATIC_DRAW);
                gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, pb.ebo);
                gl.BufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(size_t(g.indices.size()) * sizeof(uint32_t)), g.indices.constData(), GL_STATIC_DRAW);
                gl.EnableVertexAttribArray(0);
                gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, GLsizei(6 * sizeof(float)), nullptr);
                gl.EnableVertexAttribArray(1);
                gl.VertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, GLsizei(6 * sizeof(float)), reinterpret_cast<const void*>(3 * sizeof(float)));
                st->props.insert(pk.mesh, pb);
            } else if (!parts->meshOwnedByMod(pk.modId, pk.mesh)) {
                continue;
            }
            const PropGlBuffer& pb = st->props[pk.mesh];
            const QVector<float>& pFloats = entry.second;
            const GLsizei pCount = GLsizei(pFloats.size() / int(kPropInstanceTexels * 4u));
            if (pCount <= 0)
                continue;
            gl.BindBuffer(GL_TEXTURE_BUFFER, st->propInstBuffer);
            gl.BufferData(GL_TEXTURE_BUFFER, GLsizeiptr(size_t(pFloats.size()) * sizeof(float)), pFloats.constData(), GL_STREAM_DRAW);
            gl.ActiveTexture(GL_TEXTURE3);
            gl.BindTexture(GL_TEXTURE_BUFFER, st->propInstTex);
            gl.TexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, st->propInstBuffer);
            gl.BindVertexArray(pb.vao);
            gl.DrawElementsInstanced(GL_TRIANGLES, pb.indexCount, GL_UNSIGNED_INT, nullptr, pCount);
        }
    }
}

void Actors::renderShip(OsmShip ship, const void* shipPtr, const double* model, const double* projection)
{
    if (!ship || !model || !projection)
        return;
    decltype(m_cloakLook) cloakFn = nullptr;
    decltype(m_scInteriorAmbientLight) ambFn = nullptr;
    int ambOffset = 0;
    int aboardOffset = 0;
    {
        QMutexLocker locked(&m_lock);
        if (m_hasExplicitPass && m_renderPass != kRenderPassNear)
            return;
        cloakFn = m_cloakLook;
        ambFn = m_scInteriorAmbientLight;
        ambOffset = m_scAmbientRgbOffset;
        aboardOffset = m_scIsAboardOffset;
    }

    bool aboard = false;
    if (aboardOffset && shipPtr) {
        uint8_t aboardByte = 0;
        std::memcpy(&aboardByte, static_cast<const char*>(shipPtr) + aboardOffset, 1);
        aboard = (aboardByte == 1);
    }
    if (cloakFn && shipPtr) {
        float amount = 0.f, mode = 0.f;
        if (cloakFn(shipPtr, &amount, &mode) && shouldHideForCloak(aboard, amount, mode))
            return;
    }

    float ambient[3] = {0.35f, 0.35f, 0.35f};
    if (ambFn && shipPtr) {
        float r = ambient[0], g = ambient[1], b = ambient[2];
        bool sunsBlocked = false;
        const QString defaultRoom;
        ambFn(shipPtr, &defaultRoom, &r, &g, &b, &sunsBlocked);
        ambient[0] = std::isfinite(r) ? std::clamp(r, 0.f, 1.f) : 0.35f;
        ambient[1] = std::isfinite(g) ? std::clamp(g, 0.f, 1.f) : 0.35f;
        ambient[2] = std::isfinite(b) ? std::clamp(b, 0.f, 1.f) : 0.35f;
    } else if (ambOffset && shipPtr) {
        float rawAmb[3] = {0.35f, 0.35f, 0.35f};
        std::memcpy(rawAmb, static_cast<const char*>(shipPtr) + ambOffset, sizeof rawAmb);
        for (int i = 0; i < 3; ++i)
            ambient[i] = std::isfinite(rawAmb[i]) ? std::clamp(rawAmb[i], 0.f, 1.f) : 0.35f;
    }

    float eyeLocal[3];
    eyeFromModelCol(model, eyeLocal);
    {
        QMutexLocker locked(&m_lock);
        std::memcpy(m_lastShipEye, eyeLocal, sizeof eyeLocal);
        m_hasShipEye = true;
    }
    renderFrameBatch(OSM_FRAME_SHIP, uint32_t(ship), true, model, projection, eyeLocal, ambient, false, false);
}

void Actors::renderWorld(const void* worldAtom, const double* projection)
{
    if (!projection)
        return;
    QVector<FrameBatchKey> keys;
    double model[16] = {
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0,
    };
    bool useSun = false;
    bool useLight = false;
    float eyeLocal[3] = {0.f, 0.f, 0.f};
    {
        QMutexLocker locked(&m_lock);
        if (m_hasExplicitPass && m_renderPass != kRenderPassNear)
            return;
        useSun = m_hasSunShadows;
        useLight = m_hasLightShadows;
        resolveAtomModelMatrixLocked(worldAtom, model);
        eyeFromModelCol(model, eyeLocal);
        std::memcpy(m_lastWorldEye, eyeLocal, sizeof eyeLocal);
        m_hasWorldEye = true;
        for (auto it = m_queues.cbegin(); it != m_queues.cend(); ++it) {
            const uint32_t fk = uint32_t(it.key() >> 32);
            const uint32_t fh = uint32_t(it.key() & 0xffffffffu);
            if (fk == OSM_FRAME_WORLD || fk == OSM_FRAME_BUILDING)
                keys.append(FrameBatchKey{fk, fh});
        }
    }
    if (keys.isEmpty())
        return;
    const float ambient[3] = {0.42f, 0.44f, 0.48f};
    for (const FrameBatchKey& k : qAsConst(keys))
        renderFrameBatch(k.frameKind, k.frameHandle, false, model, projection, eyeLocal, ambient, useSun, useLight);
}

void Actors::renderShadowDepth(const void* worldAtom, const void* passData)
{
    Q_UNUSED(worldAtom);
    // Deduplicate across both DaWorldGlobe and DaWorldRingSection by cascade/passData alone.
    const uint64_t cascadeKey = uint64_t(reinterpret_cast<uintptr_t>(passData));
    QHash<OsmArchetype, QVector<float>> grouped;
    QHash<OsmArchetype, ArchetypeRecord> archCopies;
    double proj[16] = {
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0,
    };
    {
        QMutexLocker locked(&m_lock);
        if (m_hasPassProjection)
            std::memcpy(proj, m_passProjection, sizeof proj);
        const QSet<uint64_t>& alreadyClaimed = m_shadowCascadeKeys[cascadeKey];
        for (auto qit = m_queues.cbegin(); qit != m_queues.cend(); ++qit) {
            const uint32_t fk = uint32_t(qit.key() >> 32);
            const bool isShip = (fk == OSM_FRAME_SHIP);
            const float* eye = isShip ? (m_hasShipEye ? m_lastShipEye : nullptr)
                                      : (m_hasWorldEye ? m_lastWorldEye : nullptr);
            for (const QueuedActor& qa : qit.value()) {
                if ((qa.inst.flags & OSM_ACTOR_CAST_SHADOW) == 0u)
                    continue;
                const float ex = eye ? eye[0] : 0.f;
                const float ey = eye ? eye[1] : 0.f;
                const float ez = eye ? eye[2] : 0.f;
                const float dx = qa.inst.xform[3] - ex;
                const float dy = qa.inst.xform[7] - ey;
                const float dz = qa.inst.xform[11] - ez;
                if (classifyLod(std::sqrt(dx * dx + dy * dy + dz * dz), isShip) != LodBucket::Near)
                    continue;
                const auto ait = m_archetypes.constFind(qa.inst.archetype);
                if (ait == m_archetypes.constEnd() || ait->readyState != 1u)
                    continue;
                if (alreadyClaimed.contains(ait->familyVariantKey) && !grouped.contains(qa.inst.archetype))
                    continue;
                const uint32_t rowA = resolveClipRowLocked(ait.value(), qa.inst.clip_a);
                const uint32_t rowB = resolveClipRowLocked(ait.value(), qa.inst.clip_b);
                QVector<float>& buf = grouped[qa.inst.archetype];
                buf << qa.inst.xform[0] << qa.inst.xform[1] << qa.inst.xform[2] << qa.inst.xform[3]
                    << qa.inst.xform[4] << qa.inst.xform[5] << qa.inst.xform[6] << qa.inst.xform[7]
                    << qa.inst.xform[8] << qa.inst.xform[9] << qa.inst.xform[10] << qa.inst.xform[11]
                    << float(rowA) << float(rowB) << qa.inst.phase_a << qa.inst.phase_b
                    << qa.inst.blend << 0.f << 0.f << float(qa.inst.flags)
                    << 1.f << 1.f << 1.f << 1.f
                    << 0.f << 0.f << 0.f << 0.f;
                if (!archCopies.contains(qa.inst.archetype))
                    archCopies.insert(qa.inst.archetype, ait.value());
            }
        }
    }

    QOpenGLContext* ctx = QOpenGLContext::currentContext();
    if (!ctx)
        return;
    ActorGlState* st = ensureActorGlState(this, ctx);
    if (!st)
        return;

    QVector<OsmArchetype> freeArch;
    QVector<uint64_t> freeOutfits;
    {
        QMutexLocker locked(&m_lock);
        freeArch = std::move(m_pendingGlFree);
        freeOutfits = std::move(m_pendingOutfitFree);
    }
    const ActorGlProcs& gl = st->gl;
    const KeptGl kept(gl);
    drainPendingGl(st, freeArch, freeOutfits);

    if (grouped.isEmpty())
        return;

    float mvp[16];
    for (int i = 0; i < 16; ++i)
        mvp[i] = float(proj[i]);

    gl.Enable(GL_DEPTH_TEST);
    gl.DepthMask(GL_TRUE);
    gl.ColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    gl.UseProgram(st->shadowProgram);
    gl.UniformMatrix4fv(st->suMvp, 1, GL_FALSE, mvp);
    gl.Uniform1i(st->suPoseTex, 2);
    gl.Uniform1i(st->suInstances, 3);

    for (auto git = grouped.cbegin(); git != grouped.cend(); ++git) {
        const OsmArchetype archHandle = git.key();
        const ArchetypeRecord& rec = archCopies[archHandle];
        const QVector<float>& instFloats = git.value();
        const GLsizei instCount = GLsizei(instFloats.size() / int(kInstanceTexels * 4u));
        if (instCount <= 0)
            continue;
        if (!st->archetypes.contains(archHandle)) {
            ActorGlBuffer ab;
            ab.boneCount = rec.boneCount;
            ab.poseClipCount = rec.poseClipCount;
            ab.poseFramesPerClip = rec.poseFramesPerClip;
            ab.indexCount = GLsizei(rec.indices.size());
            gl.GenVertexArrays(1, &ab.vao);
            gl.GenBuffers(1, &ab.vbo);
            gl.GenBuffers(1, &ab.ebo);
            gl.BindVertexArray(ab.vao);
            gl.BindBuffer(GL_ARRAY_BUFFER, ab.vbo);
            gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(size_t(rec.vertices.size()) * sizeof(SkinnedVertex)), rec.vertices.constData(), GL_STATIC_DRAW);
            gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, ab.ebo);
            gl.BufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(size_t(rec.indices.size()) * sizeof(uint32_t)), rec.indices.constData(), GL_STATIC_DRAW);
            const GLsizei stride = GLsizei(sizeof(SkinnedVertex));
            gl.EnableVertexAttribArray(0);
            gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SkinnedVertex, pos)));
            gl.EnableVertexAttribArray(1);
            gl.VertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SkinnedVertex, norm)));
            gl.EnableVertexAttribArray(2);
            gl.VertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SkinnedVertex, uv)));
            gl.EnableVertexAttribArray(3);
            gl.VertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SkinnedVertex, boneIdx)));
            gl.EnableVertexAttribArray(4);
            gl.VertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SkinnedVertex, boneWt)));
            gl.EnableVertexAttribArray(5);
            gl.VertexAttribPointer(5, 1, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SkinnedVertex, matSlot)));
            gl.GenTextures(1, &ab.poseTex);
            st->archetypes.insert(archHandle, ab);
        }
        ActorGlBuffer& ab = st->archetypes[archHandle];
        if (!ab.hasCustomAlbedo && !rec.customAlbedoRgba.isEmpty() && rec.customAlbedoW && rec.customAlbedoH) {
            gl.ActiveTexture(GL_TEXTURE0);
            gl.GenTextures(1, &ab.customAlbedoTex);
            gl.BindTexture(GL_TEXTURE_2D, ab.customAlbedoTex);
            gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
            gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(rec.customAlbedoW), GLsizei(rec.customAlbedoH),
                          0, GL_RGBA, GL_UNSIGNED_BYTE, rec.customAlbedoRgba.constData());
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            ab.hasCustomAlbedo = true;
        }
        if (ab.poseVersion != rec.poseVersion) {
            ab.boneCount = rec.boneCount;
            ab.poseClipCount = rec.poseClipCount;
            ab.poseFramesPerClip = rec.poseFramesPerClip;
            gl.ActiveTexture(GL_TEXTURE2);
            gl.BindTexture(GL_TEXTURE_2D, ab.poseTex);
            gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, GLsizei(rec.boneCount * 3u),
                          GLsizei(rec.poseClipCount * rec.poseFramesPerClip), 0,
                          GL_RGBA, GL_FLOAT, rec.poseTexRgba32f.constData());
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            ab.poseVersion = rec.poseVersion;
        }
        // Claim familyVariantKey only after confirming archetype is uploaded and will actually draw.
        if (!shadowKeyClaim(cascadeKey, rec.familyVariantKey))
            continue;

        gl.BindBuffer(GL_TEXTURE_BUFFER, st->instBuffer);
        gl.BufferData(GL_TEXTURE_BUFFER, GLsizeiptr(size_t(instFloats.size()) * sizeof(float)), instFloats.constData(), GL_STREAM_DRAW);
        gl.ActiveTexture(GL_TEXTURE3);
        gl.BindTexture(GL_TEXTURE_BUFFER, st->instTex);
        gl.TexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, st->instBuffer);
        gl.ActiveTexture(GL_TEXTURE2);
        gl.BindTexture(GL_TEXTURE_2D, ab.poseTex);
        gl.Uniform1i(st->suBoneCount, GLint(ab.boneCount));
        gl.Uniform1i(st->suClipCount, GLint(ab.poseClipCount));
        gl.Uniform1i(st->suFramesPerClip, GLint(ab.poseFramesPerClip));
        gl.Uniform1i(st->suNeckBone, GLint(rec.neckBone));
        gl.Uniform1i(st->suHeadBone, GLint(rec.headBone));
        gl.Uniform1f(st->suBodyScale, rec.bodyScale);
        gl.BindVertexArray(ab.vao);
        gl.DrawElementsInstanced(GL_TRIANGLES, ab.indexCount, GL_UNSIGNED_INT, nullptr, instCount);
    }
}

void Actors::stopMod(const QString& modId)
{
    if (modId.isEmpty())
        return;
    QMutexLocker locked(&m_lock);
    for (auto qit = m_queues.begin(); qit != m_queues.end();) {
        QVector<QueuedActor>& list = qit.value();
        list.erase(std::remove_if(list.begin(), list.end(), [&](const QueuedActor& qa) {
            return qa.modId == modId;
        }), list.end());
        if (list.isEmpty())
            qit = m_queues.erase(qit);
        else
            ++qit;
    }
    for (auto ait = m_archetypes.begin(); ait != m_archetypes.end();) {
        if (ait->modId == modId) {
            m_lru.remove(uint64_t(ait.key()));
            m_pendingGlFree.append(ait.key());
            ait = m_archetypes.erase(ait);
        } else {
            ++ait;
        }
    }
    for (auto oit = m_cachedOutfits.begin(); oit != m_cachedOutfits.end();) {
        if (oit->modId == modId) {
            m_outfitKeyToLruId.remove(oit.value());
            m_lru.remove(oit.key());
            m_pendingOutfitFree.append(oit.key());
            oit = m_cachedOutfits.erase(oit);
        } else {
            ++oit;
        }
    }
    m_retargetByMod.remove(modId);
    for (auto cit = m_clips.begin(); cit != m_clips.end();) {
        if (cit->modId == modId)
            cit = m_clips.erase(cit);
        else
            ++cit;
    }
    for (auto hit = m_handBones.begin(); hit != m_handBones.end();) {
        if (hit->modId == modId)
            hit = m_handBones.erase(hit);
        else
            ++hit;
    }
}

uint32_t Actors::queuedCount(uint32_t frameKind, uint32_t frameHandle) const
{
    QMutexLocker locked(&m_lock);
    return uint32_t(m_queues.value(packFrameKey(frameKind, frameHandle)).size());
}

uint32_t Actors::totalQueuedCount() const
{
    QMutexLocker locked(&m_lock);
    uint32_t total = 0u;
    for (auto it = m_queues.cbegin(); it != m_queues.cend(); ++it)
        total += uint32_t(it->size());
    return total;
}

uint32_t Actors::pendingFreeCount() const
{
    QMutexLocker locked(&m_lock);
    return uint32_t(m_pendingGlFree.size() + m_pendingOutfitFree.size());
}

uint32_t Actors::cachedOutfitCount() const
{
    QMutexLocker locked(&m_lock);
    return uint32_t(m_cachedOutfits.size());
}

uint32_t Actors::archetypeHandBone(const QString& modId, OsmArchetype arch) const
{
    QMutexLocker locked(&m_lock);
    const auto it = m_archetypes.constFind(arch);
    if (it == m_archetypes.constEnd() || it->modId != modId)
        return 0u;
    return it->handBone;
}

uint64_t Actors::archetypeOutfitLruId(const QString& modId, OsmArchetype arch) const
{
    QMutexLocker locked(&m_lock);
    const auto it = m_archetypes.constFind(arch);
    if (it == m_archetypes.constEnd() || it->modId != modId)
        return 0ull;
    return it->outfitLruKey;
}

uint32_t Actors::resolveClipRow(const QString& modId, OsmArchetype arch, uint32_t clipId) const
{
    QMutexLocker locked(&m_lock);
    const auto it = m_archetypes.constFind(arch);
    if (it == m_archetypes.constEnd() || it->modId != modId)
        return 0u;
    return resolveClipRowLocked(it.value(), clipId);
}

void Actors::setMatrixHooksForTest(const double* (*lookup)(const void*, const void*), const double* (*identity)(), int atomIdOffset)
{
    QMutexLocker locked(&m_lock);
    m_matrixLookup = lookup;
    m_identityMatrix = identity;
    m_atomIdOffset = atomIdOffset;
}

bool Actors::resolveAtomModelMatrixForTest(const void* atomPtr, double outModel[16]) const
{
    if (!outModel)
        return false;
    QMutexLocker locked(&m_lock);
    return resolveAtomModelMatrixLocked(atomPtr, outModel);
}

bool Actors::archetypePoseSnapshot(const QString& modId, OsmArchetype arch, QVector<float>* outPose,
                                   uint32_t* outBoneCount, uint32_t* outClipCount,
                                   uint32_t* outFramesPerClip, uint32_t* outPoseVersion) const
{
    if (modId.isEmpty() || !arch || !outPose)
        return false;
    QMutexLocker locked(&m_lock);
    const auto it = m_archetypes.constFind(arch);
    if (it == m_archetypes.constEnd() || it->modId != modId)
        return false;
    *outPose = it->poseTexRgba32f;
    if (outBoneCount) *outBoneCount = it->boneCount;
    if (outClipCount) *outClipCount = it->poseClipCount;
    if (outFramesPerClip) *outFramesPerClip = it->poseFramesPerClip;
    if (outPoseVersion) *outPoseVersion = it->poseVersion;
    return true;
}

bool Actors::handBoneTransform(uint32_t frameKind, uint32_t frameHandle, uint32_t actorId, float outMat4[16]) const
{
    if (!outMat4)
        return false;
    QMutexLocker locked(&m_lock);
    const auto it = m_handBones.constFind(ActorKey{frameKind, frameHandle, actorId});
    if (it == m_handBones.constEnd())
        return false;
    std::copy_n(it->mat4.begin(), 16, outMat4);
    return true;
}

bool Actors::shadowKeyClaim(uint64_t cascadeKey, uint64_t familyVariantKey)
{
    QMutexLocker locked(&m_lock);
    QSet<uint64_t>& set = m_shadowCascadeKeys[cascadeKey];
    if (set.contains(familyVariantKey))
        return false;
    set.insert(familyVariantKey);
    return true;
}

void Actors::resetShadowCascade(uint64_t cascadeKey)
{
    QMutexLocker locked(&m_lock);
    m_shadowCascadeKeys.remove(cascadeKey);
}

} // namespace draw
