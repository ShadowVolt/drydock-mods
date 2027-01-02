// SPDX-License-Identifier: MIT
#include "actors.h"
#include "core/binding.h"
#include "draw/body.h"
#include "draw/lights.h"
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
#include <QObject>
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
#ifndef GL_CULL_FACE_MODE
#define GL_CULL_FACE_MODE 0x0B45
#endif
#ifndef GL_UNIFORM_BUFFER_BINDING
#define GL_UNIFORM_BUFFER_BINDING 0x8A28
#endif
#ifndef GL_INVALID_INDEX
#define GL_INVALID_INDEX 0xFFFFFFFFu
#endif
#ifndef GL_FRONT_FACE
#define GL_FRONT_FACE 0x0B46
#endif
#ifndef GL_SAMPLES_PASSED
#define GL_SAMPLES_PASSED 0x8914
#endif
#ifndef GL_ANY_SAMPLES_PASSED
#define GL_ANY_SAMPLES_PASSED 0x8C2F
#endif
#ifndef GL_MAJOR_VERSION
#define GL_MAJOR_VERSION 0x821B
#endif
#ifndef GL_MINOR_VERSION
#define GL_MINOR_VERSION 0x821C
#endif
#ifndef GL_QUERY_RESULT
#define GL_QUERY_RESULT 0x8866
#endif
#ifndef GL_QUERY_RESULT_AVAILABLE
#define GL_QUERY_RESULT_AVAILABLE 0x8867
#endif

namespace draw {

namespace {

constexpr uint64_t kOutfitAlbedoBytes = 2048ull * 2048ull * 4ull;
constexpr uint64_t kOutfitMaskBytes = 1024ull * 1024ull * 4ull;
constexpr uint64_t kOutfitTotalBytes = kOutfitAlbedoBytes + kOutfitMaskBytes;
constexpr uint32_t kDefaultPoseFrames = 16u;
constexpr uint32_t kMaxPoseClips = 32u;
constexpr uint32_t kMaxCustomPoseClips = 65u;
constexpr uint32_t kMaxCustomPoseFrames = 256u;
constexpr uint32_t kMaxPoseTexHeight = 4096u;
constexpr uint32_t kInstanceTexels = 7u;
constexpr uint32_t kPropInstanceTexels = 5u;
constexpr uint32_t kMax3dsChunks = 4096u;
constexpr uint32_t kMax3dsVertices = 65535u;
constexpr float kOcclusionCellXY = 48.f;
constexpr float kOcclusionCellZ = 32.f;
constexpr uint32_t kMaxOcclusionCells = 256u;
constexpr uint32_t kOcclusionStaleFrames = 60u;

struct Frustum5
{
    float p[5][4] = {};
    bool valid = false;

    static Frustum5 fromMvp(const float m[16])
    {
        Frustum5 f;
        if (!m)
            return f;
        for (int i = 0; i < 16; ++i) {
            if (!std::isfinite(m[i]))
                return f;
        }
        const float raw[5][4] = {
            {m[3] + m[0], m[7] + m[4], m[11] + m[8],  m[15] + m[12]}, // Left
            {m[3] - m[0], m[7] - m[4], m[11] - m[8],  m[15] - m[12]}, // Right
            {m[3] + m[1], m[7] + m[5], m[11] + m[9],  m[15] + m[13]}, // Bottom
            {m[3] - m[1], m[7] - m[5], m[11] - m[9],  m[15] - m[13]}, // Top
            {m[3] + m[2], m[7] + m[6], m[11] + m[10], m[15] + m[14]}, // Near
        };
        for (int i = 0; i < 5; ++i) {
            const float len = std::sqrt(raw[i][0] * raw[i][0] + raw[i][1] * raw[i][1] + raw[i][2] * raw[i][2]);
            if (!std::isfinite(len) || len < 1e-6f)
                return f;
            const float inv = 1.f / len;
            f.p[i][0] = raw[i][0] * inv;
            f.p[i][1] = raw[i][1] * inv;
            f.p[i][2] = raw[i][2] * inv;
            f.p[i][3] = raw[i][3] * inv;
        }
        f.valid = true;
        return f;
    }

    bool testSphere(const float center[3], float radius) const
    {
        if (!valid || !center)
            return true;
        if (!std::isfinite(center[0]) || !std::isfinite(center[1]) || !std::isfinite(center[2]))
            return true;
        const float r = (std::isfinite(radius) && radius > 0.f) ? radius : 0.f;
        for (int i = 0; i < 5; ++i) {
            const float d = p[i][0] * center[0] + p[i][1] * center[1] + p[i][2] * center[2] + p[i][3];
            if (d < -r)
                return false;
        }
        return true;
    }
};

struct CellKey
{
    int64_t cx = 0;
    int64_t cy = 0;
    int64_t cz = 0;
    bool operator==(const CellKey& o) const { return cx == o.cx && cy == o.cy && cz == o.cz; }
};

struct CellKeyHash
{
    size_t operator()(const CellKey& k) const noexcept
    {
        uint64_t h = uint64_t(k.cx) * 73856093ull;
        h ^= uint64_t(k.cy) * 19349663ull;
        h ^= uint64_t(k.cz) * 83492791ull;
        return size_t(h ^ (h >> 32));
    }
};

struct OcclusionCellState
{
    GLuint queryId = 0;
    bool queryPending = false;
    bool occluded = false;
    uint32_t lastSeenFrame = 0;
    uint32_t lastQueriedFrame = 0;
};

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
    F(void, CullFace, (GLenum)) \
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
    F(void, FrontFace, (GLenum)) \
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
    F(void, Uniform3fv, (GLint, GLsizei, const GLfloat*)) \
    F(void, Uniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat)) \
    F(void, Uniform4fv, (GLint, GLsizei, const GLfloat*)) \
    F(void, UniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat*)) \
    F(void, UseProgram, (GLuint)) \
    F(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*))

struct ActorGlProcs
{
#define OSM_ACT_FIELD(ret, name, args) ret(APIENTRY* name) args = nullptr;
    OSM_ACT_GL_PROCS(OSM_ACT_FIELD)
#undef OSM_ACT_FIELD
    GLuint(APIENTRY* GetUniformBlockIndex)(GLuint, const char*) = nullptr;
    void(APIENTRY* UniformBlockBinding)(GLuint, GLuint, GLuint) = nullptr;
    void(APIENTRY* GetIntegeri_v)(GLenum, GLuint, GLint*) = nullptr;
    void(APIENTRY* GenQueries)(GLsizei, GLuint*) = nullptr;
    void(APIENTRY* DeleteQueries)(GLsizei, const GLuint*) = nullptr;
    void(APIENTRY* BeginQuery)(GLenum, GLuint) = nullptr;
    void(APIENTRY* EndQuery)(GLenum) = nullptr;
    void(APIENTRY* GetQueryObjectuiv)(GLuint, GLenum, GLuint*) = nullptr;
    void(APIENTRY* DrawElements)(GLenum, GLsizei, GLenum, const void*) = nullptr;

    bool hasOcclusionQueries() const
    {
        return GenQueries && DeleteQueries && BeginQuery && EndQuery && GetQueryObjectuiv && DrawElements;
    }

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
        GetUniformBlockIndex = reinterpret_cast<GLuint(APIENTRY*)(GLuint, const char*)>(ctx->getProcAddress("glGetUniformBlockIndex"));
        UniformBlockBinding = reinterpret_cast<void(APIENTRY*)(GLuint, GLuint, GLuint)>(ctx->getProcAddress("glUniformBlockBinding"));
        GetIntegeri_v = reinterpret_cast<void(APIENTRY*)(GLenum, GLuint, GLint*)>(ctx->getProcAddress("glGetIntegeri_v"));
        GenQueries = reinterpret_cast<void(APIENTRY*)(GLsizei, GLuint*)>(ctx->getProcAddress("glGenQueries"));
        DeleteQueries = reinterpret_cast<void(APIENTRY*)(GLsizei, const GLuint*)>(ctx->getProcAddress("glDeleteQueries"));
        BeginQuery = reinterpret_cast<void(APIENTRY*)(GLenum, GLuint)>(ctx->getProcAddress("glBeginQuery"));
        EndQuery = reinterpret_cast<void(APIENTRY*)(GLenum)>(ctx->getProcAddress("glEndQuery"));
        GetQueryObjectuiv = reinterpret_cast<void(APIENTRY*)(GLuint, GLenum, GLuint*)>(ctx->getProcAddress("glGetQueryObjectuiv"));
        DrawElements = reinterpret_cast<void(APIENTRY*)(GLenum, GLsizei, GLenum, const void*)>(ctx->getProcAddress("glDrawElements"));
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
        gl.ActiveTexture(GL_TEXTURE5);
        gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &m_tex5);
        gl.ActiveTexture(GL_TEXTURE6);
        gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &m_tex6);
        gl.GetIntegerv(GL_UNPACK_ALIGNMENT, &m_unpackAlign);
        for (int i = 0; i < 4; ++i)
            m_switches[i] = gl.IsEnabled(kSwitches[i]);
        gl.GetIntegerv(GL_DEPTH_FUNC, &m_depthFunc);
        gl.GetBooleanv(GL_DEPTH_WRITEMASK, &m_depthMask);
        gl.GetBooleanv(GL_COLOR_WRITEMASK, m_colorMask);
        gl.GetIntegerv(GL_FRONT_FACE, &m_frontFace);
        gl.GetIntegerv(GL_CULL_FACE_MODE, &m_cullFace);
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
        m_gl.CullFace(GLenum(m_cullFace));
        m_gl.FrontFace(GLenum(m_frontFace));
        m_gl.ColorMask(m_colorMask[0], m_colorMask[1], m_colorMask[2], m_colorMask[3]);
        m_gl.DepthMask(m_depthMask);
        m_gl.DepthFunc(GLenum(m_depthFunc));
        for (int i = 0; i < 4; ++i)
            m_switches[i] ? m_gl.Enable(kSwitches[i]) : m_gl.Disable(kSwitches[i]);
        m_gl.PixelStorei(GL_UNPACK_ALIGNMENT, m_unpackAlign);
        m_gl.ActiveTexture(GL_TEXTURE6);
        m_gl.BindTexture(GL_TEXTURE_2D, GLuint(m_tex6));
        m_gl.ActiveTexture(GL_TEXTURE5);
        m_gl.BindTexture(GL_TEXTURE_2D, GLuint(m_tex5));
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
    GLint m_tex0 = 0, m_tex1 = 0, m_tex2 = 0, m_texBuf3 = 0, m_tex4 = 0, m_tex5 = 0, m_tex6 = 0;
    GLint m_unpackAlign = 4, m_depthFunc = GL_LESS, m_frontFace = GL_CCW, m_cullFace = GL_BACK;
    GLint m_blendSrcRgb = GL_ONE, m_blendDstRgb = GL_ZERO, m_blendSrcAlpha = GL_ONE, m_blendDstAlpha = GL_ZERO;
    GLboolean m_switches[4] = {}, m_depthMask = GL_TRUE, m_colorMask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
    GLfloat m_offFactor = 0.f, m_offUnits = 0.f;
};

struct ActorLodGlMesh
{
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;
    GLsizei indexCount = 0;
};

struct ActorGlBuffer
{
    ActorLodGlMesh lods[3];
    GLuint poseTex = 0;
    GLuint customAlbedoTex = 0;
    GLuint customMaskTex = 0;
    GLuint helmetTex = 0;
    GLuint bareSkinTex = 0;
    GLuint wingTex = 0;
    uint32_t boneCount = 61u;
    uint32_t poseClipCount = 1u;
    uint32_t poseFramesPerClip = 1u;
    uint32_t poseVersion = 0u;
    bool hasCustomAlbedo = false;
    bool hasCustomMask = false;
    bool hasHelmetTex = false;
    bool hasBareSkinTex = false;
    bool hasWingTex = false;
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
    GLuint tex = 0;
    GLsizei indexCount = 0;
    int vertCount = 0;
    bool hasTex = false;
    float emissive = 0.f;
    bool doubleSided = false;
};

struct ActorGlState
{
    QOpenGLContext* context = nullptr;
    bool failed = false;
    std::shared_ptr<QObject> watch;
    ActorGlProcs gl;
    GLuint program = 0;
    GLuint shadowProgram = 0;
    GLuint propProgram = 0;
    GLuint occProgram = 0;
    GLuint occVao = 0;
    GLuint occVbo = 0;
    GLuint occEbo = 0;
    GLuint instBuffer = 0;
    GLuint instTex = 0;
    GLuint propInstBuffer = 0;
    GLuint propInstTex = 0;
    GLuint whiteTex = 0;
    GLuint zeroMaskTex = 0;

    GLint ouMvp = -1, ouBoxMin = -1, ouBoxSize = -1;
    GLenum occQueryTarget = GL_SAMPLES_PASSED;
    uint32_t occFrameCounter = 0;
    std::unordered_map<CellKey, OcclusionCellState, CellKeyHash> occCells;

    GLint uMv = -1, uMvp = -1, uInstances = -1, uPoseTex = -1;
    GLint uBoneCount = -1, uClipCount = -1, uFramesPerClip = -1;
    GLint uNeckBone = -1, uHeadBone = -1, uNeckPivot = -1, uHeadPivot = -1;
    GLint uOutfitUOffset = -1, uBodyScale = -1;
    GLint uAlbedo = -1, uMask = -1, uAccentPrimary = -1, uAccentSecondary = -1;
    GLint uHelmetTex = -1, uHasHelmetTex = -1, uHelmetTint = -1;
    GLint uBareSkinTex = -1, uHasBareSkin = -1, uWingTex = -1, uHasWingTex = -1;
    GLint uAmbient = -1, uSunScale = -1, uUseSceneLights = -1;
    GLint uHasExpLight = -1, uExpInterior = -1;
    GLint uSunCount = -1, uSunDir = -1, uSunColor = -1;
    GLint uFogColor = -1, uFogDensity = -1;
    GLint uFarStart = -1, uFarEnd = -1;
    GLint uLightCount = -1, uLightPos = -1, uLightDir = -1, uLightColor = -1, uLightAtten = -1;

    GLint suMvp = -1, suInstances = -1, suPoseTex = -1;
    GLint suBoneCount = -1, suClipCount = -1, suFramesPerClip = -1;
    GLint suNeckBone = -1, suHeadBone = -1, suBodyScale = -1;

    GLint puMv = -1, puMvp = -1, puInstances = -1, puAmbient = -1, puSunScale = -1, puUseSceneLights = -1;
    GLint puHasExpLight = -1, puExpInterior = -1;
    GLint puSunCount = -1, puSunDir = -1, puSunColor = -1;
    GLint puLightCount = -1, puLightPos = -1, puLightDir = -1, puLightColor = -1, puLightAtten = -1;
    GLint puHasTex = -1, puTex = -1, puEmissive = -1;

    QHash<OsmArchetype, ActorGlBuffer> archetypes;
    QHash<uint64_t, OutfitGlTextures> outfits;
    QHash<OsmMesh, PropGlBuffer> props;
    QVector<OsmArchetype> pendingArchFree;
    QVector<uint64_t> pendingOutfitFree;

    void destroyIfCurrent();
};

QHash<const Actors*, QHash<QOpenGLContext*, std::shared_ptr<ActorGlState>>>& actorGlStates()
{
    static QHash<const Actors*, QHash<QOpenGLContext*, std::shared_ptr<ActorGlState>>> s;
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
uniform vec3 u_ambient;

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
out vec3 v_relPos;
out vec3 v_sunDir;
out vec3 v_upDir;
out vec3 v_eyeNorm;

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

vec3 sunDirFromUp(vec3 rawUp)
{
    float ul = length(rawUp);
    vec3 upDir = ul > 1e-4 ? (rawUp / ul) : vec3(0.0, 0.0, 1.0);
    if (upDir.z > 0.999)
        return normalize(vec3(0.45, 0.35, 0.82));
    vec3 refAxis = abs(upDir.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    vec3 eastDir = normalize(cross(refAxis, upDir));
    vec3 northDir = cross(upDir, eastDir);
    return normalize(eastDir * 0.45 + northDir * 0.35 + upDir * 0.82);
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
    if ((flags & 256) != 0)
        v_light = vec4(u_ambient + v_light.rgb, 1.0);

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
        vec4 r0, r1, r2;
        fetchBoneRows(bi, clipA, anim.z, r0, r1, r2);
        if (blend > 0.001) {
            vec4 b0, b1, b2;
            fetchBoneRows(bi, clipB, anim.w, b0, b1, b2);
            r0 = mix(r0, b0, blend);
            r1 = mix(r1, b1, blend);
            r2 = mix(r2, b2, blend);
        }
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

    vec3 relPos = vec3(dot(xf0, pPos), dot(xf1, pPos), dot(xf2, pPos));
    vec3 relNorm = vec3(dot(xf0.xyz, pNorm), dot(xf1.xyz, pNorm), dot(xf2.xyz, pNorm));
    v_relPos = relPos;
    vec3 rawUp = vec3(xf0.z, xf1.z, xf2.z);
    v_upDir = length(rawUp) > 1e-4 ? normalize(rawUp) : vec3(0.0, 0.0, 1.0);
    v_sunDir = sunDirFromUp(rawUp);
    v_norm = normalize(length(relNorm) > 1e-5 ? relNorm : vec3(0.0, 0.0, 1.0));
    vec3 eyeN = mat3(u_mv) * v_norm;
    v_eyeNorm = normalize(length(eyeN) > 1e-5 ? eyeN : vec3(0.0, 0.0, 1.0));
    v_uv = vec2(a_uv.x + u_outfitUOffset, a_uv.y);
    v_matSlot = a_matSlot;

    vec4 viewPos = u_mv * vec4(relPos, 1.0);
    v_viewDist = length(viewPos.xyz);
    v_alpha = 1.0 - smoothstep(u_farStart, u_farEnd, v_viewDist);
    gl_Position = u_mvp * vec4(relPos, 1.0);
}
)";

const char* const kActorFS = R"(#version 150
uniform sampler2D u_albedo;
uniform sampler2D u_mask;
uniform sampler2D u_helmetTex;
uniform int u_hasHelmetTex;
uniform vec3 u_helmetTint;
uniform sampler2D u_bareSkinTex;
uniform int u_hasBareSkin;
uniform sampler2D u_wingTex;
uniform int u_hasWingTex;
uniform vec4 u_accentPrimary;
uniform vec4 u_accentSecondary;
uniform vec3 u_ambient;
uniform float u_sunScale;
uniform int u_useSceneLights;
uniform int u_hasExpLight;
uniform float u_expInterior;
uniform int u_sunCount;
uniform vec3 u_sunDir[3];
uniform vec3 u_sunColor[3];
uniform vec3 u_fogColor;
uniform float u_fogDensity;
uniform int u_lightCount;
uniform vec3 u_lightPos[16];
uniform vec3 u_lightDir[16];
uniform vec3 u_lightColor[16];
uniform vec4 u_lightAtten[16];

// Matches OpenShoresMain H_ExpLight.glsl ExpLightBlock bound at GL_UNIFORM_BUFFER binding 8 (auglsl.cpp:105).
layout(std140) uniform ExpLightBlock
{
    vec4 expLightA;
    vec4 expLightB;
    vec4 expLightC;
    vec4 expLightD;
    vec4 expSkySH[9];
    vec4 expSkyRot[3];
    vec4 expGroundA;
    vec4 expGroundB;
    vec4 expGroundC;
};

vec3 expDecode(vec3 c)
{
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

vec3 expEncode(vec3 c)
{
    return pow(max(c, vec3(0.0)), vec3(1.0 / 2.2));
}

vec3 expSkyIrr(vec3 N)
{
    vec3 rv = vec3(dot(expSkyRot[0].xyz, N), dot(expSkyRot[1].xyz, N), dot(expSkyRot[2].xyz, N));
    vec3 n = normalize(length(rv) > 1e-5 ? rv : vec3(0.0, 0.0, 1.0));
    vec3 band0 = expSkySH[0].rgb * 0.282095;
    vec3 band1 = (expSkySH[1].rgb * n.y + expSkySH[2].rgb * n.z + expSkySH[3].rgb * n.x) * 0.488603;
    vec3 band2 = (expSkySH[4].rgb * n.x * n.y + expSkySH[5].rgb * n.y * n.z + expSkySH[7].rgb * n.x * n.z) * 1.092548;
    vec3 e = band0 + band1 + band2 + expSkySH[6].rgb * 0.315392 * (3.0 * n.z * n.z - 1.0)
             + expSkySH[8].rgb * 0.546274 * (n.x * n.x - n.y * n.y);
    return max(e, vec3(0.0));
}

vec3 expCity(vec3 ambient)
{
    vec3 c = expGroundC.rgb;
    float k = max((ambient.r - ambient.b) / max(c.r - c.b, 1e-3), 0.0);
    vec3 base = vec3(max(ambient.b - k * c.b, 0.0));
    return max(expDecode(base + k * c) - expDecode(base), vec3(0.0));
}

vec3 expGroundFill(vec3 N)
{
    vec3 n = normalize(N);
    return expGroundA.rgb * clamp(dot(n, expGroundB.xyz) * 0.5 + 0.5, 0.0, 1.0) + expSkyIrr(n) + vec3(expGroundB.w);
}

vec3 applyExpLight(vec3 color, vec3 ambient, vec3 N)
{
    if (expGroundA.w > 0.0) {
        vec3 fill = (u_expInterior > 0.5) ? expDecode(ambient) : (expGroundFill(N) + expCity(ambient));
        return mix(color, expEncode(max(color - ambient, vec3(0.0)) + fill), expGroundA.w);
    }
    if (expLightA.w <= 0.0)
        return color;
    vec3 sky = max(pow(max(ambient, vec3(0.0)), vec3(2.2)), expLightA.rgb * (1.0 - u_expInterior));
    float wrap = expLightB.w;
    float shine = clamp((dot(normalize(N), expLightC.xyz) + wrap) / (1.0 + wrap), 0.0, 1.0);
    vec3 lin = max(color - ambient, vec3(0.0)) + sky + expLightB.rgb * shine * (1.0 - u_expInterior);
    return mix(color, pow(max(lin, vec3(0.0)), vec3(1.0 / 2.2)), expLightA.w);
}

in vec3 v_norm;
in vec2 v_uv;
in vec4 v_tint;
in vec4 v_light;
in float v_viewDist;
in float v_alpha;
in float v_matSlot;
in vec3 v_relPos;
in vec3 v_sunDir;
in vec3 v_upDir;
in vec3 v_eyeNorm;

out vec4 o_color;

void main()
{
    if (v_alpha <= 0.01)
        discard;
    vec3 tinted;
    float outAlpha;
    if (u_hasHelmetTex != 0 && v_matSlot > 1.5 && v_matSlot < 2.5) {
        // PA<0..7>Skull.3dsN carries its own helmet UV space (Vac<0..7>Helmet.png / PA<0..7>Helmet0.png) separate from the body suit sheet.
        vec4 hTex = texture(u_helmetTex, v_uv);
        if (hTex.a <= 0.05)
            discard;
        tinted = hTex.rgb * u_helmetTint;
        outAlpha = hTex.a;
    } else if (v_matSlot > 3.5 && u_hasWingTex != 0) {
        // Wings use their own horizontal strip cropped from Wings.png and never receive outfit fabric tinting.
        vec4 wTex = texture(u_wingTex, v_uv);
        if (wTex.a <= 0.05)
            discard;
        tinted = wTex.rgb;
        outAlpha = wTex.a;
    } else if ((u_hasBareSkin == 1 && v_matSlot > 1.5) || (u_hasBareSkin == 2 && v_matSlot > 2.5)) {
        // Organic head/neck (slot 2) and tail/tip (slot 3, even in a suit) sample pure species skin/fur/scales without outfit tinting.
        // When suited (u_hasBareSkin == 2), slot 2 (helmet) never falls back to bare skin if helmetTex is absent.
        vec4 sTex = texture(u_bareSkinTex, v_uv);
        if (sTex.a <= 0.05)
            discard;
        tinted = sTex.rgb;
        outAlpha = sTex.a;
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
    // Light-space shadow attenuation awaits verified cascade VP offsets in builds.h.
    float shadow = 1.0;

    vec3 baseAmb = (v_light.a >= 0.0) ? v_light.rgb : (v_light.a < -1.5 ? (u_ambient + v_light.rgb) : u_ambient);
    vec3 amb = baseAmb;
    vec3 lit;
    if (u_useSceneLights != 0) {
        vec3 upDir = normalize(length(v_upDir) > 1e-4 ? v_upDir : vec3(0.0, 0.0, 1.0));
        // Matches Body.f.glsl:360 spherical ambient hemisphere term.
        amb = mix(baseAmb * 0.15, baseAmb, (dot(n, upDir) + 1.0) * 0.5);
        lit = amb;
        for (int i = 0; i < 3; ++i) {
            if (i >= u_sunCount)
                break;
            vec3 sDir = normalize(length(u_sunDir[i]) > 1e-4 ? u_sunDir[i] : vec3(0.0, 0.0, 1.0));
            lit += u_sunColor[i] * (max(dot(n, sDir), 0.0) * shadow);
        }
    } else {
        vec3 sDir = normalize(length(v_sunDir) > 1e-4 ? v_sunDir : vec3(0.45, 0.35, 0.82));
        float ndl = max(dot(n, sDir), 0.0);
        lit = baseAmb + vec3(u_sunScale * ndl * shadow);
    }

    for (int i = 0; i < 16; ++i) {
        if (i >= u_lightCount)
            break;
        vec3 toLight = u_lightPos[i] - v_relPos;
        float dist = length(toLight);
        if (dist < 1e-4)
            continue;
        vec3 lDir = toLight / dist;
        float lNdl = max(dot(n, lDir), 0.0);
        if (lNdl <= 0.0)
            continue;
        vec4 att = u_lightAtten[i];
        // Matches Body.f.glsl:297 linear+quadratic attenuation with a 1.0 constant term to prevent close-range blowout under kL=0.005..0.0065 lamps.
        float denom = 1.0 + max(att.x * dist + att.y * dist * dist, 0.0);
        float falloff = 1.0 / denom;
        if (att.w > -1.0 || att.z > -1.0) {
            float cosAng = dot(-lDir, normalize(u_lightDir[i]));
            float spot = (att.z > att.w) ? smoothstep(att.w, att.z, cosAng) : step(att.w, cosAng);
            falloff *= spot;
        }
        lit += u_lightColor[i] * (lNdl * falloff);
    }
    if (u_hasExpLight != 0) {
        vec3 eyeN = normalize(length(v_eyeNorm) > 1e-5 ? v_eyeNorm : vec3(0.0, 0.0, 1.0));
        lit = applyExpLight(lit, amb, eyeN);
    }
    // Clamp lighting like Body.f.glsl:367 (leaving headroom for OSM_ACTOR_GLOW).
    lit = (v_light.a < -1.5) ? clamp(lit, vec3(0.0), vec3(1.5)) : clamp(lit, vec3(0.0), vec3(1.0));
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
        vec4 r0, r1, r2;
        fetchBoneRows(bi, clipA, anim.z, r0, r1, r2);
        if (blend > 0.001) {
            vec4 b0, b1, b2;
            fetchBoneRows(bi, clipB, anim.w, b0, b1, b2);
            r0 = mix(r0, b0, blend);
            r1 = mix(r1, b1, blend);
            r2 = mix(r2, b2, blend);
        }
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

const char* const kOccVS = R"(#version 150
uniform mat4 u_mvp;
uniform vec3 u_boxMin;
uniform vec3 u_boxSize;

in vec3 a_pos;

void main()
{
    vec3 p = u_boxMin + a_pos * u_boxSize;
    gl_Position = u_mvp * vec4(p, 1.0);
}
)";

const char* const kOccFS = R"(#version 150
void main()
{
}
)";

const char* const kPropVS = R"(#version 150
uniform mat4 u_mv;
uniform mat4 u_mvp;
uniform samplerBuffer u_instances;

in vec3 a_pos;
in vec3 a_norm;
in vec2 a_uv;

out vec3 v_norm;
out vec2 v_uv;
out vec4 v_tint;
out vec4 v_light;
out vec3 v_relPos;
out vec3 v_sunDir;
out vec3 v_upDir;
out vec3 v_eyeNorm;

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
    v_relPos = wp;
    v_norm = normalize(length(wn) > 1e-5 ? wn : vec3(0.0, 0.0, 1.0));
    vec3 eyeN = mat3(u_mv) * v_norm;
    v_eyeNorm = normalize(length(eyeN) > 1e-5 ? eyeN : vec3(0.0, 0.0, 1.0));
    v_uv = a_uv;
    vec3 rawUp = vec3(xf0.z, xf1.z, xf2.z);
    float ul = length(rawUp);
    vec3 upDir = ul > 1e-4 ? (rawUp / ul) : vec3(0.0, 0.0, 1.0);
    v_upDir = upDir;
    if (upDir.z > 0.999) {
        v_sunDir = normalize(vec3(0.45, 0.35, 0.82));
    } else {
        vec3 refAxis = abs(upDir.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
        vec3 eastDir = normalize(cross(refAxis, upDir));
        vec3 northDir = cross(upDir, eastDir);
        v_sunDir = normalize(eastDir * 0.45 + northDir * 0.35 + upDir * 0.82);
    }
    gl_Position = u_mvp * vec4(wp, 1.0);
}
)";

const char* const kPropFS = R"(#version 150
uniform vec3 u_ambient;
uniform float u_sunScale;
uniform int u_useSceneLights;
uniform int u_hasExpLight;
uniform float u_expInterior;
uniform int u_sunCount;
uniform vec3 u_sunDir[3];
uniform vec3 u_sunColor[3];
uniform int u_lightCount;
uniform vec3 u_lightPos[16];
uniform vec3 u_lightDir[16];
uniform vec3 u_lightColor[16];
uniform vec4 u_lightAtten[16];
uniform int u_hasTex;
uniform sampler2D u_tex;
uniform float u_emissive;

layout(std140) uniform ExpLightBlock
{
    vec4 expLightA;
    vec4 expLightB;
    vec4 expLightC;
    vec4 expLightD;
    vec4 expSkySH[9];
    vec4 expSkyRot[3];
    vec4 expGroundA;
    vec4 expGroundB;
    vec4 expGroundC;
};

vec3 expDecode(vec3 c)
{
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

vec3 expEncode(vec3 c)
{
    return pow(max(c, vec3(0.0)), vec3(1.0 / 2.2));
}

vec3 expSkyIrr(vec3 N)
{
    vec3 rv = vec3(dot(expSkyRot[0].xyz, N), dot(expSkyRot[1].xyz, N), dot(expSkyRot[2].xyz, N));
    vec3 n = normalize(length(rv) > 1e-5 ? rv : vec3(0.0, 0.0, 1.0));
    vec3 band0 = expSkySH[0].rgb * 0.282095;
    vec3 band1 = (expSkySH[1].rgb * n.y + expSkySH[2].rgb * n.z + expSkySH[3].rgb * n.x) * 0.488603;
    vec3 band2 = (expSkySH[4].rgb * n.x * n.y + expSkySH[5].rgb * n.y * n.z + expSkySH[7].rgb * n.x * n.z) * 1.092548;
    vec3 e = band0 + band1 + band2 + expSkySH[6].rgb * 0.315392 * (3.0 * n.z * n.z - 1.0)
             + expSkySH[8].rgb * 0.546274 * (n.x * n.x - n.y * n.y);
    return max(e, vec3(0.0));
}

vec3 expCity(vec3 ambient)
{
    vec3 c = expGroundC.rgb;
    float k = max((ambient.r - ambient.b) / max(c.r - c.b, 1e-3), 0.0);
    vec3 base = vec3(max(ambient.b - k * c.b, 0.0));
    return max(expDecode(base + k * c) - expDecode(base), vec3(0.0));
}

vec3 expGroundFill(vec3 N)
{
    vec3 n = normalize(N);
    return expGroundA.rgb * clamp(dot(n, expGroundB.xyz) * 0.5 + 0.5, 0.0, 1.0) + expSkyIrr(n) + vec3(expGroundB.w);
}

vec3 applyExpLight(vec3 color, vec3 ambient, vec3 N)
{
    if (expGroundA.w > 0.0) {
        vec3 fill = (u_expInterior > 0.5) ? expDecode(ambient) : (expGroundFill(N) + expCity(ambient));
        return mix(color, expEncode(max(color - ambient, vec3(0.0)) + fill), expGroundA.w);
    }
    if (expLightA.w <= 0.0)
        return color;
    vec3 sky = max(pow(max(ambient, vec3(0.0)), vec3(2.2)), expLightA.rgb * (1.0 - u_expInterior));
    float wrap = expLightB.w;
    float shine = clamp((dot(normalize(N), expLightC.xyz) + wrap) / (1.0 + wrap), 0.0, 1.0);
    vec3 lin = max(color - ambient, vec3(0.0)) + sky + expLightB.rgb * shine * (1.0 - u_expInterior);
    return mix(color, pow(max(lin, vec3(0.0)), vec3(1.0 / 2.2)), expLightA.w);
}

in vec3 v_norm;
in vec2 v_uv;
in vec4 v_tint;
in vec4 v_light;
in vec3 v_relPos;
in vec3 v_sunDir;
in vec3 v_upDir;
in vec3 v_eyeNorm;

out vec4 o_color;

void main()
{
    vec4 base = (u_hasTex != 0) ? texture(u_tex, v_uv) : vec4(1.0);
    if (base.a <= 0.05)
        discard;
    vec3 n = normalize(v_norm);
    vec3 baseAmb = (v_light.a >= 0.0) ? v_light.rgb : (v_light.a < -1.5 ? (u_ambient + v_light.rgb) : u_ambient);
    vec3 amb = baseAmb;
    vec3 lit;
    if (u_useSceneLights != 0) {
        vec3 upDir = normalize(length(v_upDir) > 1e-4 ? v_upDir : vec3(0.0, 0.0, 1.0));
        amb = mix(baseAmb * 0.15, baseAmb, (dot(n, upDir) + 1.0) * 0.5);
        lit = amb;
        for (int i = 0; i < 3; ++i) {
            if (i >= u_sunCount)
                break;
            vec3 sDir = normalize(length(u_sunDir[i]) > 1e-4 ? u_sunDir[i] : vec3(0.0, 0.0, 1.0));
            lit += u_sunColor[i] * max(dot(n, sDir), 0.0);
        }
    } else {
        vec3 sDir = normalize(length(v_sunDir) > 1e-4 ? v_sunDir : vec3(0.45, 0.35, 0.82));
        float ndl = max(dot(n, sDir), 0.0);
        lit = baseAmb + vec3(u_sunScale * ndl);
    }
    for (int i = 0; i < 16; ++i) {
        if (i >= u_lightCount)
            break;
        vec3 toLight = u_lightPos[i] - v_relPos;
        float dist = length(toLight);
        if (dist < 1e-4)
            continue;
        vec3 lDir = toLight / dist;
        float lNdl = max(dot(n, lDir), 0.0);
        if (lNdl <= 0.0)
            continue;
        vec4 att = u_lightAtten[i];
        float denom = 1.0 + max(att.x * dist + att.y * dist * dist, 0.0);
        float falloff = 1.0 / denom;
        if (att.w > -1.0 || att.z > -1.0) {
            float cosAng = dot(-lDir, normalize(u_lightDir[i]));
            float spot = (att.z > att.w) ? smoothstep(att.w, att.z, cosAng) : step(att.w, cosAng);
            falloff *= spot;
        }
        lit += u_lightColor[i] * (lNdl * falloff);
    }
    if (u_hasExpLight != 0) {
        vec3 eyeN = normalize(length(v_eyeNorm) > 1e-5 ? v_eyeNorm : vec3(0.0, 0.0, 1.0));
        lit = applyExpLight(lit, amb, eyeN);
    }
    lit = clamp(lit + vec3(u_emissive), vec3(0.0), vec3(1.5));
    o_color = vec4(base.rgb * v_tint.rgb * lit, base.a * v_tint.a);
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
    gl.BindAttribLocation(prog, 2, "a_uv");
    if (withSkinAttribs) {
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

GLuint linkOccProgram(const ActorGlProcs& gl)
{
    const GLuint vs = compileShader(gl, GL_VERTEX_SHADER, kOccVS);
    const GLuint fs = compileShader(gl, GL_FRAGMENT_SHADER, kOccFS);
    if (!vs || !fs) {
        if (vs) gl.DeleteShader(vs);
        if (fs) gl.DeleteShader(fs);
        return 0;
    }
    const GLuint prog = gl.CreateProgram();
    gl.AttachShader(prog, vs);
    gl.AttachShader(prog, fs);
    gl.BindAttribLocation(prog, 0, "a_pos");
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
    if (b.wingTex) gl.DeleteTextures(1, &b.wingTex);
    if (b.bareSkinTex) gl.DeleteTextures(1, &b.bareSkinTex);
    if (b.helmetTex) gl.DeleteTextures(1, &b.helmetTex);
    if (b.customMaskTex) gl.DeleteTextures(1, &b.customMaskTex);
    if (b.customAlbedoTex) gl.DeleteTextures(1, &b.customAlbedoTex);
    if (b.poseTex) gl.DeleteTextures(1, &b.poseTex);
    for (ActorLodGlMesh& lod : b.lods) {
        if (lod.ebo) gl.DeleteBuffers(1, &lod.ebo);
        if (lod.vbo) gl.DeleteBuffers(1, &lod.vbo);
        if (lod.vao) gl.DeleteVertexArrays(1, &lod.vao);
    }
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
    if (p.tex) gl.DeleteTextures(1, &p.tex);
    if (p.ebo) gl.DeleteBuffers(1, &p.ebo);
    if (p.vbo) gl.DeleteBuffers(1, &p.vbo);
    if (p.vao) gl.DeleteVertexArrays(1, &p.vao);
    p = {};
}

void ActorGlState::destroyIfCurrent()
{
    if (context && QOpenGLContext::currentContext() == context && !failed) {
        if (gl.DeleteQueries) {
            for (auto& kv : occCells) {
                if (kv.second.queryId)
                    gl.DeleteQueries(1, &kv.second.queryId);
            }
        }
        if (occEbo) gl.DeleteBuffers(1, &occEbo);
        if (occVbo) gl.DeleteBuffers(1, &occVbo);
        if (occVao) gl.DeleteVertexArrays(1, &occVao);
        if (occProgram) gl.DeleteProgram(occProgram);
        for (ActorGlBuffer& b : archetypes)
            destroyActorBuf(gl, b);
        for (OutfitGlTextures& t : outfits)
            destroyOutfitTex(gl, t);
        for (PropGlBuffer& p : props)
            destroyPropBuf(gl, p);
        if (zeroMaskTex) gl.DeleteTextures(1, &zeroMaskTex);
        if (whiteTex) gl.DeleteTextures(1, &whiteTex);
        if (propInstTex) gl.DeleteTextures(1, &propInstTex);
        if (propInstBuffer) gl.DeleteBuffers(1, &propInstBuffer);
        if (instTex) gl.DeleteTextures(1, &instTex);
        if (instBuffer) gl.DeleteBuffers(1, &instBuffer);
        if (propProgram) gl.DeleteProgram(propProgram);
        if (shadowProgram) gl.DeleteProgram(shadowProgram);
        if (program) gl.DeleteProgram(program);
    }
    occCells.clear();
    archetypes.clear();
    outfits.clear();
    props.clear();
    occProgram = 0;
    occVao = 0;
    occVbo = 0;
    occEbo = 0;
    occFrameCounter = 0;
    program = 0;
    shadowProgram = 0;
    propProgram = 0;
    instBuffer = 0;
    instTex = 0;
    propInstBuffer = 0;
    propInstTex = 0;
    whiteTex = 0;
    zeroMaskTex = 0;
    context = nullptr;
}

void destroyActorGlState(ActorGlState* st)
{
    if (st)
        st->destroyIfCurrent();
}

ActorGlState* ensureActorGlState(const Actors* self, QOpenGLContext* ctx)
{
    auto& byCtx = actorGlStates()[self];
    auto it = byCtx.find(ctx);
    if (it != byCtx.end() && it.value()) {
        if (it.value()->failed)
            return nullptr;
        if (it.value()->program)
            return it.value().get();
    }
    auto st = std::make_shared<ActorGlState>();
    st->context = ctx;
    st->watch = std::make_shared<QObject>();
    QObject::connect(ctx, &QOpenGLContext::aboutToBeDestroyed, st->watch.get(), [self, ctx] {
        auto sit = actorGlStates().find(self);
        if (sit == actorGlStates().end())
            return;
        auto cit = sit->find(ctx);
        if (cit == sit->end())
            return;
        std::shared_ptr<ActorGlState> dying = cit.value();
        sit->erase(cit);
        if (dying)
            destroyActorGlState(dying.get());
    }, Qt::DirectConnection);

    if (!st->gl.resolve(ctx)) {
        st->failed = true;
        byCtx.insert(ctx, std::move(st));
        return nullptr;
    }
    const ActorGlProcs& gl = st->gl;
    // Guard all first-time init GL calls (including whiteTex/zeroMaskTex) so game state is untouched.
    const KeptGl keptInit(gl);
    st->program = linkActorProgram(gl, kActorVS, kActorFS, true);
    st->shadowProgram = linkActorProgram(gl, kShadowVS, kShadowFS, true);
    st->propProgram = linkActorProgram(gl, kPropVS, kPropFS, false);
    if (!st->program || !st->shadowProgram || !st->propProgram) {
        if (st->program) gl.DeleteProgram(st->program);
        if (st->shadowProgram) gl.DeleteProgram(st->shadowProgram);
        if (st->propProgram) gl.DeleteProgram(st->propProgram);
        st->program = st->shadowProgram = st->propProgram = 0;
        st->failed = true;
        byCtx.insert(ctx, std::move(st));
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
    st->uBareSkinTex = gl.GetUniformLocation(st->program, "u_bareSkinTex");
    st->uHasBareSkin = gl.GetUniformLocation(st->program, "u_hasBareSkin");
    st->uWingTex = gl.GetUniformLocation(st->program, "u_wingTex");
    st->uHasWingTex = gl.GetUniformLocation(st->program, "u_hasWingTex");
    st->uAccentPrimary = gl.GetUniformLocation(st->program, "u_accentPrimary");
    st->uAccentSecondary = gl.GetUniformLocation(st->program, "u_accentSecondary");
    st->uAmbient = gl.GetUniformLocation(st->program, "u_ambient");
    st->uSunScale = gl.GetUniformLocation(st->program, "u_sunScale");
    st->uUseSceneLights = gl.GetUniformLocation(st->program, "u_useSceneLights");
    st->uHasExpLight = gl.GetUniformLocation(st->program, "u_hasExpLight");
    st->uExpInterior = gl.GetUniformLocation(st->program, "u_expInterior");
    if (gl.GetUniformBlockIndex && gl.UniformBlockBinding) {
        const GLuint expBi = gl.GetUniformBlockIndex(st->program, "ExpLightBlock");
        if (expBi != GL_INVALID_INDEX)
            gl.UniformBlockBinding(st->program, expBi, 8u);
    }
    st->uSunCount = gl.GetUniformLocation(st->program, "u_sunCount");
    st->uSunDir = gl.GetUniformLocation(st->program, "u_sunDir");
    st->uSunColor = gl.GetUniformLocation(st->program, "u_sunColor");
    st->uFogColor = gl.GetUniformLocation(st->program, "u_fogColor");
    st->uFogDensity = gl.GetUniformLocation(st->program, "u_fogDensity");
    st->uFarStart = gl.GetUniformLocation(st->program, "u_farStart");
    st->uFarEnd = gl.GetUniformLocation(st->program, "u_farEnd");
    st->uLightCount = gl.GetUniformLocation(st->program, "u_lightCount");
    st->uLightPos = gl.GetUniformLocation(st->program, "u_lightPos");
    st->uLightDir = gl.GetUniformLocation(st->program, "u_lightDir");
    st->uLightColor = gl.GetUniformLocation(st->program, "u_lightColor");
    st->uLightAtten = gl.GetUniformLocation(st->program, "u_lightAtten");

    st->suMvp = gl.GetUniformLocation(st->shadowProgram, "u_mvp");
    st->suInstances = gl.GetUniformLocation(st->shadowProgram, "u_instances");
    st->suPoseTex = gl.GetUniformLocation(st->shadowProgram, "u_poseTex");
    st->suBoneCount = gl.GetUniformLocation(st->shadowProgram, "u_boneCount");
    st->suClipCount = gl.GetUniformLocation(st->shadowProgram, "u_clipCount");
    st->suFramesPerClip = gl.GetUniformLocation(st->shadowProgram, "u_framesPerClip");
    st->suNeckBone = gl.GetUniformLocation(st->shadowProgram, "u_neckBone");
    st->suHeadBone = gl.GetUniformLocation(st->shadowProgram, "u_headBone");
    st->suBodyScale = gl.GetUniformLocation(st->shadowProgram, "u_bodyScale");

    st->puMv = gl.GetUniformLocation(st->propProgram, "u_mv");
    st->puMvp = gl.GetUniformLocation(st->propProgram, "u_mvp");
    st->puInstances = gl.GetUniformLocation(st->propProgram, "u_instances");
    st->puAmbient = gl.GetUniformLocation(st->propProgram, "u_ambient");
    st->puSunScale = gl.GetUniformLocation(st->propProgram, "u_sunScale");
    st->puUseSceneLights = gl.GetUniformLocation(st->propProgram, "u_useSceneLights");
    st->puHasExpLight = gl.GetUniformLocation(st->propProgram, "u_hasExpLight");
    st->puExpInterior = gl.GetUniformLocation(st->propProgram, "u_expInterior");
    if (gl.GetUniformBlockIndex && gl.UniformBlockBinding) {
        const GLuint expBi = gl.GetUniformBlockIndex(st->propProgram, "ExpLightBlock");
        if (expBi != GL_INVALID_INDEX)
            gl.UniformBlockBinding(st->propProgram, expBi, 8u);
    }
    st->puSunCount = gl.GetUniformLocation(st->propProgram, "u_sunCount");
    st->puSunDir = gl.GetUniformLocation(st->propProgram, "u_sunDir");
    st->puSunColor = gl.GetUniformLocation(st->propProgram, "u_sunColor");
    st->puLightCount = gl.GetUniformLocation(st->propProgram, "u_lightCount");
    st->puLightPos = gl.GetUniformLocation(st->propProgram, "u_lightPos");
    st->puLightDir = gl.GetUniformLocation(st->propProgram, "u_lightDir");
    st->puLightColor = gl.GetUniformLocation(st->propProgram, "u_lightColor");
    st->puLightAtten = gl.GetUniformLocation(st->propProgram, "u_lightAtten");
    st->puHasTex = gl.GetUniformLocation(st->propProgram, "u_hasTex");
    st->puTex = gl.GetUniformLocation(st->propProgram, "u_tex");
    st->puEmissive = gl.GetUniformLocation(st->propProgram, "u_emissive");

    if (gl.hasOcclusionQueries()) {
        GLint glMajor = 0, glMinor = 0;
        gl.GetIntegerv(GL_MAJOR_VERSION, &glMajor);
        gl.GetIntegerv(GL_MINOR_VERSION, &glMinor);
        st->occQueryTarget = GLenum(Actors::occlusionQueryTargetForGlVersion(glMajor, glMinor));
        st->occProgram = linkOccProgram(gl);
        if (st->occProgram) {
            st->ouMvp = gl.GetUniformLocation(st->occProgram, "u_mvp");
            st->ouBoxMin = gl.GetUniformLocation(st->occProgram, "u_boxMin");
            st->ouBoxSize = gl.GetUniformLocation(st->occProgram, "u_boxSize");
            static constexpr float kOccCubeVerts[8 * 3] = {
                0.f, 0.f, 0.f,
                1.f, 0.f, 0.f,
                1.f, 1.f, 0.f,
                0.f, 1.f, 0.f,
                0.f, 0.f, 1.f,
                1.f, 0.f, 1.f,
                1.f, 1.f, 1.f,
                0.f, 1.f, 1.f,
            };
            static constexpr uint16_t kOccCubeIndices[36] = {
                0, 3, 2, 0, 2, 1,
                4, 5, 6, 4, 6, 7,
                0, 1, 5, 0, 5, 4,
                3, 7, 6, 3, 6, 2,
                0, 4, 7, 0, 7, 3,
                1, 2, 6, 1, 6, 5,
            };
            gl.GenVertexArrays(1, &st->occVao);
            gl.GenBuffers(1, &st->occVbo);
            gl.GenBuffers(1, &st->occEbo);
            gl.BindVertexArray(st->occVao);
            gl.BindBuffer(GL_ARRAY_BUFFER, st->occVbo);
            gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(sizeof(kOccCubeVerts)), kOccCubeVerts, GL_STATIC_DRAW);
            gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, st->occEbo);
            gl.BufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(sizeof(kOccCubeIndices)), kOccCubeIndices, GL_STATIC_DRAW);
            gl.EnableVertexAttribArray(0);
            gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, GLsizei(3 * sizeof(float)), nullptr);
        }
    }

    ActorGlState* raw = st.get();
    byCtx.insert(ctx, std::move(st));
    return raw;
}

void drainPendingGl(const Actors* self, ActorGlState* st, const QVector<OsmArchetype>& freeArch, const QVector<uint64_t>& freeOutfits)
{
    if (!st)
        return;
    // Propagate newly freed handles to all other live contexts of this Actors instance so none leak.
    if (!freeArch.isEmpty() || !freeOutfits.isEmpty()) {
        auto sit = actorGlStates().find(self);
        if (sit != actorGlStates().end()) {
            for (auto cit = sit->begin(); cit != sit->end(); ++cit) {
                if (cit.value() && cit.value().get() != st && !cit.value()->failed) {
                    cit.value()->pendingArchFree += freeArch;
                    cit.value()->pendingOutfitFree += freeOutfits;
                }
            }
        }
    }
    const ActorGlProcs& gl = st->gl;
    auto freeOneArch = [&](OsmArchetype a) {
        auto it = st->archetypes.find(a);
        if (it != st->archetypes.end()) {
            destroyActorBuf(gl, it.value());
            st->archetypes.erase(it);
        }
    };
    auto freeOneOutfit = [&](uint64_t o) {
        auto it = st->outfits.find(o);
        if (it != st->outfits.end()) {
            destroyOutfitTex(gl, it.value());
            st->outfits.erase(it);
        }
    };
    for (OsmArchetype a : freeArch)
        freeOneArch(a);
    for (OsmArchetype a : qAsConst(st->pendingArchFree))
        freeOneArch(a);
    st->pendingArchFree.clear();
    for (uint64_t o : freeOutfits)
        freeOneOutfit(o);
    for (uint64_t o : qAsConst(st->pendingOutfitFree))
        freeOneOutfit(o);
    st->pendingOutfitFree.clear();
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

void eyeFromModelColD(const double model[16], double outEye[3])
{
    outEye[0] = -(model[0] * model[12] + model[1] * model[13] + model[2] * model[14]);
    outEye[1] = -(model[4] * model[12] + model[5] * model[13] + model[6] * model[14]);
    outEye[2] = -(model[8] * model[12] + model[9] * model[13] + model[10] * model[14]);
}

void eyeFromModelCol(const double model[16], float outEye[3])
{
    double e[3];
    eyeFromModelColD(model, e);
    outEye[0] = float(e[0]);
    outEye[1] = float(e[1]);
    outEye[2] = float(e[2]);
}

void shiftModelToEye(const double model[16], const double eye[3], double outShifted[16])
{
    std::memcpy(outShifted, model, 16u * sizeof(double));
    for (int row = 0; row < 4; ++row)
        outShifted[12 + row] = model[row] * eye[0] + model[4 + row] * eye[1] + model[8 + row] * eye[2] + model[12 + row];
}

void restLocal(const OsmmJoint& j, float o[12])
{
    float x = j.restRot[0], y = j.restRot[1], z = j.restRot[2], w = j.restRot[3];
    const float l = std::sqrt(x * x + y * y + z * z + w * w);
    if (l > 1e-6f && std::isfinite(l)) {
        x /= l; y /= l; z /= l; w /= l;
    } else {
        x = y = z = 0.f; w = 1.f;
    }
    const float* s = j.restScale;
    const float* t = j.restPos;
    o[0] = (1.f - 2.f * (y * y + z * z)) * s[0]; o[1] = 2.f * (x * y - w * z) * s[1];         o[2] = 2.f * (x * z + w * y) * s[2];         o[3] = t[0];
    o[4] = 2.f * (x * y + w * z) * s[0];         o[5] = (1.f - 2.f * (x * x + z * z)) * s[1]; o[6] = 2.f * (y * z - w * x) * s[2];         o[7] = t[1];
    o[8] = 2.f * (x * z - w * y) * s[0];         o[9] = 2.f * (y * z + w * x) * s[1];         o[10] = (1.f - 2.f * (x * x + y * y)) * s[2]; o[11] = t[2];
}

bool invBindOrigin(const float ib[12], float out[3])
{
    const double a00 = ib[0], a01 = ib[1], a02 = ib[2];
    const double a10 = ib[4], a11 = ib[5], a12 = ib[6];
    const double a20 = ib[8], a21 = ib[9], a22 = ib[10];
    const double det = a00 * (a11 * a22 - a12 * a21) - a01 * (a10 * a22 - a12 * a20) + a02 * (a10 * a21 - a11 * a20);
    if (!std::isfinite(det) || std::fabs(det) <= 1e-8)
        return false;
    const double invDet = 1.0 / det;
    const double tx = -double(ib[3]), ty = -double(ib[7]), tz = -double(ib[11]);
    const double ox = ((a11 * a22 - a12 * a21) * tx + (a02 * a21 - a01 * a22) * ty + (a01 * a12 - a02 * a11) * tz) * invDet;
    const double oy = ((a12 * a20 - a10 * a22) * tx + (a00 * a22 - a02 * a20) * ty + (a02 * a10 - a00 * a12) * tz) * invDet;
    const double oz = ((a10 * a21 - a11 * a20) * tx + (a01 * a20 - a00 * a21) * ty + (a00 * a11 - a01 * a10) * tz) * invDet;
    if (!std::isfinite(ox) || !std::isfinite(oy) || !std::isfinite(oz))
        return false;
    out[0] = float(ox);
    out[1] = float(oy);
    out[2] = float(oz);
    return true;
}

QByteArray bottomRowFirstRgba(const QByteArray& rgba, uint32_t w, uint32_t h)
{
    const size_t row = size_t(w) * 4u;
    if (w == 0u || h == 0u || size_t(rgba.size()) < row * size_t(h))
        return {};
    QByteArray out(int(row * size_t(h)), Qt::Uninitialized);
    for (uint32_t y = 0u; y < h; ++y)
        std::memcpy(out.data() + size_t(y) * row, rgba.constData() + size_t(h - 1u - y) * row, row);
    return out;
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
        std::memcpy(outRgba->data() + size_t(y) * size_t(rowBytes), img.constScanLine(img.height() - 1 - y), size_t(rowBytes)); // bottom row first, as the game uploads (v = 0 at the bottom)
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
        const int sy = h - 1 - y;
        const uint8_t* sr = skin.constScanLine(sy);
        const uint8_t* orow = outfit.constScanLine(sy);
        const uint8_t* mr = mask.isNull() ? nullptr : mask.constScanLine(sy);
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

QImage cropAtlasCell(const QImage& img, int col, int row, int targetSize)
{
    if (img.isNull() || img.width() < 4 || img.height() < 4)
        return {};
    const int cw = img.width() / 4;
    const int ch = img.height() / 4;
    const int cx = std::clamp(col, 0, 3) * cw;
    const int cy = std::clamp(row, 0, 3) * ch;
    QImage cell = img.copy(cx, cy, cw, ch);
    if (targetSize > 0 && (cell.width() != targetSize || cell.height() != targetSize))
        cell = cell.scaled(targetSize, targetSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    return cell.convertToFormat(QImage::Format_RGBA8888);
}

QByteArray imageToBottomRowFirstRgba(const QImage& rgbaImg)
{
    if (rgbaImg.isNull() || rgbaImg.width() <= 0 || rgbaImg.height() <= 0)
        return {};
    const int w = rgbaImg.width(), h = rgbaImg.height();
    const int rowBytes = w * 4;
    QByteArray out(rowBytes * h, Qt::Uninitialized);
    for (int y = 0; y < h; ++y)
        std::memcpy(out.data() + size_t(y) * size_t(rowBytes), rgbaImg.constScanLine(h - 1 - y), size_t(rowBytes));
    return out;
}

bool loadSkinAtlasCached(const QString& path, int col, int row, QImage* outCell)
{
    if (path.isEmpty() || !outCell)
        return false;
    static QMutex cacheLock;
    static QHash<QString, QImage> cellCache;
    const QString key = QStringLiteral("%1|%2|%3").arg(path).arg(col).arg(row);
    {
        QMutexLocker locked(&cacheLock);
        const auto it = cellCache.constFind(key);
        if (it != cellCache.constEnd()) {
            *outCell = it.value();
            return !outCell->isNull();
        }
    }
    const QByteArray bytes = readRuntimeFile(path, Actors::kMaxGameTexBytes);
    if (bytes.isEmpty())
        return false;
    QImage full;
    if (!full.loadFromData(bytes, "PNG") || full.width() < 4 || full.height() < 4)
        return false;
    QImage cell = cropAtlasCell(full, col, row, 512);
    if (cell.isNull())
        return false;
    {
        QMutexLocker locked(&cacheLock);
        if (cellCache.size() >= 16)
            cellCache.clear();
        cellCache.insert(key, cell);
    }
    *outCell = std::move(cell);
    return true;
}

bool loadWingStripCached(const QString& path, int wingSubType, QByteArray* outRgba, uint32_t* outW, uint32_t* outH)
{
    if (path.isEmpty() || !outRgba || !outW || !outH)
        return false;
    const int stripIdx = std::clamp(wingSubType, 0, 7);
    static QMutex cacheLock;
    static QHash<QString, QImage> stripCache;
    const QString key = QStringLiteral("%1|%2").arg(path).arg(stripIdx);
    QImage strip;
    {
        QMutexLocker locked(&cacheLock);
        const auto it = stripCache.constFind(key);
        if (it != stripCache.constEnd())
            strip = it.value();
    }
    if (strip.isNull()) {
        const QByteArray bytes = readRuntimeFile(path, Actors::kMaxGameTexBytes);
        if (bytes.isEmpty())
            return false;
        QImage full;
        if (!full.loadFromData(bytes, "PNG") || full.width() < 8 || full.height() < 8)
            return false;
        // Wings.png is a 1x8 vertical strip; strip 0 is at the top of the PNG (dpbody.cpp:2362-2364).
        const int stripH = full.height() / 8;
        strip = full.copy(0, stripIdx * stripH, full.width(), stripH).convertToFormat(QImage::Format_RGBA8888);
        if (strip.isNull())
            return false;
        QMutexLocker locked(&cacheLock);
        if (stripCache.size() >= 16)
            stripCache.clear();
        stripCache.insert(key, strip);
    }
    *outRgba = imageToBottomRowFirstRgba(strip);
    *outW = uint32_t(strip.width());
    *outH = uint32_t(strip.height());
    return !outRgba->isEmpty();
}

QImage scaleCellRgbForceOpaque(const QImage& src, float dim)
{
    if (src.isNull())
        return {};
    QImage out = src.convertToFormat(QImage::Format_RGBA8888);
    const int w = out.width(), h = out.height();
    const float k = std::clamp(dim, 0.f, 1.f);
    for (int y = 0; y < h; ++y) {
        uint8_t* row = out.scanLine(y);
        for (int x = 0; x < w; ++x) {
            const int i = x * 4;
            row[i + 0] = uint8_t(std::clamp(float(row[i + 0]) * k, 0.f, 255.f));
            row[i + 1] = uint8_t(std::clamp(float(row[i + 1]) * k, 0.f, 255.f));
            row[i + 2] = uint8_t(std::clamp(float(row[i + 2]) * k, 0.f, 255.f));
            row[i + 3] = 255u;
        }
    }
    return out;
}

bool compositeOrganicCells(const QString& skinPath, int skinCol, int skinRow, float skinDim,
                           const QByteArray& outfitPng, const QByteArray& maskPng,
                           int outfitCol, int outfitRow,
                           QByteArray* outBareSkin, uint32_t* outBareW, uint32_t* outBareH,
                           QByteArray* outAlbedo, uint32_t* outW, uint32_t* outH,
                           QByteArray* outMask, uint32_t* outMaskW, uint32_t* outMaskH)
{
    QImage skinCell;
    const bool hasSkin = loadSkinAtlasCached(skinPath, skinCol, skinRow, &skinCell);
    if (hasSkin) {
        skinCell = scaleCellRgbForceOpaque(skinCell, skinDim);
        if (outBareSkin && outBareW && outBareH) {
            *outBareSkin = imageToBottomRowFirstRgba(skinCell);
            *outBareW = uint32_t(skinCell.width());
            *outBareH = uint32_t(skinCell.height());
        }
    }
    QImage outfitCell;
    if (!outfitPng.isEmpty()) {
        QImage fullOutfit;
        if (fullOutfit.loadFromData(outfitPng, "PNG")) {
            outfitCell = (fullOutfit.width() >= 256 && fullOutfit.height() >= 256)
                             ? cropAtlasCell(fullOutfit, outfitCol, outfitRow, 512)
                             : fullOutfit.convertToFormat(QImage::Format_RGBA8888);
        }
    }
    QImage maskCell;
    if (!maskPng.isEmpty()) {
        QImage fullMask;
        if (fullMask.loadFromData(maskPng, "PNG")) {
            maskCell = (fullMask.width() >= 256 && fullMask.height() >= 256)
                           ? cropAtlasCell(fullMask, outfitCol, outfitRow, 256)
                           : fullMask.convertToFormat(QImage::Format_RGBA8888);
        }
    }
    if (!maskCell.isNull() && outMask && outMaskW && outMaskH) {
        *outMask = imageToBottomRowFirstRgba(maskCell);
        *outMaskW = uint32_t(maskCell.width());
        *outMaskH = uint32_t(maskCell.height());
    }
    if (!hasSkin && outfitCell.isNull())
        return false;
    if (hasSkin && outfitCell.isNull()) {
        *outAlbedo = imageToBottomRowFirstRgba(skinCell);
        *outW = uint32_t(skinCell.width());
        *outH = uint32_t(skinCell.height());
        return !outAlbedo->isEmpty();
    }
    if (!hasSkin && !outfitCell.isNull()) {
        *outAlbedo = imageToBottomRowFirstRgba(outfitCell);
        *outW = uint32_t(outfitCell.width());
        *outH = uint32_t(outfitCell.height());
        return !outAlbedo->isEmpty();
    }

    const int w = outfitCell.width();
    const int h = outfitCell.height();
    if (skinCell.width() != w || skinCell.height() != h)
        skinCell = skinCell.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888);
    QImage scaledMask;
    if (!maskCell.isNull()) {
        scaledMask = (maskCell.width() == w && maskCell.height() == h)
                         ? maskCell
                         : maskCell.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888);
    }

    QByteArray out(w * h * 4, '\0');
    uint8_t* dst = reinterpret_cast<uint8_t*>(out.data());
    for (int y = 0; y < h; ++y) {
        const int sy = h - 1 - y;
        const uint8_t* sr = skinCell.constScanLine(sy);
        const uint8_t* orow = outfitCell.constScanLine(sy);
        const uint8_t* mr = scaledMask.isNull() ? nullptr : scaledMask.constScanLine(sy);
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
    *outAlbedo = std::move(out);
    *outW = uint32_t(w);
    *outH = uint32_t(h);
    return true;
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

bool hasRealQtBodyResources()
{
    static int cached = -1;
    if (cached < 0)
        cached = QFile::exists(QStringLiteral(":/data/2TopLimbToNoLimb.3dsN")) ? 1 : 0;
    return cached == 1;
}

bool loadQtBodyPiece(const QString& name, Mesh3dsData* out)
{
    QFile f(QStringLiteral(":/data/") + name + QStringLiteral(".3dsN"));
    if (!f.exists() || !f.open(QIODevice::ReadOnly))
        return false;
    return Actors::parse3dsN(f.read(Actors::kMaxAssetBytes), out);
}

QString skinFileNameForFamily(int skinFamily)
{
    switch (skinFamily) {
    case 1: return QStringLiteral("Exo.png");
    case 2: return QStringLiteral("Scales.png");
    case 3: return QStringLiteral("FurFeathers.png");
    default: return QStringLiteral("Skin.png");
    }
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

void fillPoseTableWithBones(uint32_t boneCount, uint32_t clipCount, uint32_t framesPerClip,
                            const float* bones12, uint32_t srcBones, QVector<float>& outRgba32f)
{
    const uint32_t texW = boneCount * 3u;
    const uint32_t texH = clipCount * framesPerClip;
    outRgba32f.fill(0.f, int(texW * texH * 4u));
    for (uint32_t y = 0; y < texH; ++y) {
        for (uint32_t b = 0; b < boneCount; ++b) {
            const size_t base = (size_t(y) * size_t(texW) + size_t(b) * 3u) * 4u;
            const float* src = (bones12 && b < srcBones) ? (bones12 + size_t(b) * 12u) : kIdentity3x4;
            std::memcpy(outRgba32f.data() + base, src, 12u * sizeof(float));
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

uint8_t Actors::selectMeshLod(float pxH, bool isShip, bool hasMid, bool hasFar)
{
    const float nearMin = isShip ? 110.f : 150.f;
    const float midMin = isShip ? 18.f : 48.f;
    if (std::isfinite(pxH) && pxH >= nearMin)
        return 0u;
    if (std::isfinite(pxH) && pxH >= midMin)
        return hasMid ? 1u : 0u;
    if (hasFar)
        return 2u;
    if (hasMid)
        return 1u;
    return 0u;
}

bool Actors::isSphereInFrustum(const float mvpCol[16], const float center[3], float radius)
{
    return Frustum5::fromMvp(mvpCol).testSphere(center, radius);
}

bool Actors::isPointInAabb(const float pt[3], const float lo[3], const float hi[3])
{
    if (!pt || !lo || !hi)
        return false;
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(pt[i]) || !std::isfinite(lo[i]) || !std::isfinite(hi[i]))
            return false;
        if (pt[i] < lo[i] || pt[i] > hi[i])
            return false;
    }
    return true;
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
    {
        QMutexLocker lk(&m_jobMutex);
        m_workerStop = true;
    }
    m_jobCv.wakeAll();
    if (m_worker.joinable())
        m_worker.join();

    auto it = actorGlStates().find(this);
    if (it != actorGlStates().end()) {
        for (auto cit = it->begin(); cit != it->end(); ++cit) {
            if (cit.value())
                destroyActorGlState(cit.value().get());
        }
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

void Actors::setSceneLights(const SceneLights& lights)
{
    QMutexLocker locked(&m_lock);
    m_sceneLights = lights;
    m_sceneLights.sunCount = std::min<uint32_t>(m_sceneLights.sunCount, 3u);
    m_sceneLights.lightCount = std::min<uint32_t>(m_sceneLights.lightCount, 8u);
}

void Actors::setSpeciesDnaLookup(SpeciesDnaFn fn)
{
    QMutexLocker locked(&m_lock);
    m_speciesDnaLookup = std::move(fn);
}

uint32_t Actors::resolveClipRowLocked(const ArchetypeRecord& arch, uint32_t clipId)
{
    if (arch.isCustomRig) {
        if (clipId < kFirstCustomClipHandle)
            return arch.restPoseRow;
        return arch.clipHandleToRow.value(OsmClip(clipId), arch.restPoseRow);
    }
    if (clipId < kFirstCustomClipHandle) {
        if (arch.poseClipCount == 0u)
            return 0u;
        return std::min<uint32_t>(clipId, arch.poseClipCount - 1u);
    }
    return arch.clipHandleToRow.value(OsmClip(clipId), 0u);
}

float Actors::phaseForRow(const ArchetypeRecord& arch, uint32_t row, float phase)
{
    if (!std::isfinite(phase))
        return 0.f;
    if (row < uint32_t(arch.rowOneShot.size()) && arch.rowOneShot[int(row)] != 0u && arch.poseFramesPerClip > 1u) {
        const float clamped = std::clamp(phase, 0.f, 1.f);
        return clamped * float(arch.poseFramesPerClip - 1u) / float(arch.poseFramesPerClip);
    }
    return phase;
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
                it->midVertices.clear();
                it->midIndices.clear();
                it->farVertices.clear();
                it->farIndices.clear();
                it->poseTexRgba32f.clear();
                it->customAlbedoRgba.clear();
                it->customMaskRgba.clear();
                it->helmetRgba.clear();
                it->bareSkinRgba.clear();
                it->wingRgba.clear();
                m_pendingGlFree.append(arch);
            }
        }
    }
}

void Actors::bakePoseTableLocked(ArchetypeRecord& rec)
{
    rec.clipHandleToRow.clear();
    rec.rowOneShot.clear();
    if (rec.boneCount == 0u)
        return;

    QVector<const ClipRecord*> modClips;
    for (auto it = m_clips.cbegin(); it != m_clips.cend(); ++it) {
        if (it->modId != rec.modId)
            continue;
        if (rec.isCustomRig && it->packId != rec.customPack)
            continue;
        modClips.append(&it.value());
    }
    std::sort(modClips.begin(), modClips.end(), [](const ClipRecord* a, const ClipRecord* b) {
        return a->handle < b->handle;
    });

    if (!rec.isCustomRig) {
        const uint32_t framesPerClip = rec.poseFramesPerClip ? rec.poseFramesPerClip : kDefaultPoseFrames;
        rec.poseFramesPerClip = framesPerClip;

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
        rec.rowOneShot.fill(0u, int(rec.poseClipCount));
        rec.restPoseRow = 0u;
        const float* defaultBones = (rec.hasStandRig && rec.boneCount == kCanonicalBoneCount) ? rec.standBones : nullptr;
        fillPoseTableWithBones(rec.boneCount, rec.poseClipCount, framesPerClip, defaultBones,
                               defaultBones ? kCanonicalBoneCount : 0u, rec.poseTexRgba32f);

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
                const bool oneShot = !cr->data.loop;
                if (row < uint32_t(rec.rowOneShot.size()))
                    rec.rowOneShot[int(row)] = oneShot ? 1u : 0u;
                present.fill(0u);
                for (uint8_t slot : qAsConst(cr->data.canonicalJoints)) {
                    if (slot < kCanonicalBoneCount)
                        present[int(slot)] = 1u;
                }
                for (uint32_t f = 0; f < framesPerClip; ++f) {
                    const float phase = framesPerClip > 1u
                                            ? (oneShot ? (float(f) / float(framesPerClip - 1u))
                                                       : (float(f) / float(framesPerClip)))
                                            : 0.f;
                    if (!sampleOsmaPose(cr->data, phase, sampled.data(), kCanonicalBoneCount))
                        continue;
                    if (rec.hasStandRig && rec.boneCount == kCanonicalBoneCount) {
                        composeCanonicalFkPose(sampled.constData(), rec.standBones, rec.standPivots, rec.morph, composed.data());
                        writeBonePoseRow(rec.poseTexRgba32f, rec.boneCount, row * framesPerClip + f,
                                         composed.constData(), kCanonicalBoneCount);
                    } else {
                        const auto rIt = m_retargetByMod.constFind(rec.modId);
                        const RetargetMap* activeRt = (rIt != m_retargetByMod.constEnd())
                                                          ? &rIt.value()
                                                          : (m_hasDefaultRetargetMap ? &m_defaultRetargetMap : nullptr);
                        if (activeRt) {
                            retargetPose(sampled.constData(), kCanonicalBoneCount, present.constData(),
                                         rec.boneCount, activeRt, retargeted.data());
                            writeBonePoseRow(rec.poseTexRgba32f, rec.boneCount, row * framesPerClip + f,
                                             retargeted.constData(), rec.boneCount);
                        } else {
                            writeBonePoseRow(rec.poseTexRgba32f, rec.boneCount, row * framesPerClip + f,
                                             sampled.constData(), kCanonicalBoneCount);
                        }
                    }
                }
            }
        }
    } else {
        const uint32_t maxNamedRows = kMaxCustomPoseClips - 1u;
        uint32_t clipRowsNeeded = std::min<uint32_t>(uint32_t(rec.clipNames.size()), maxNamedRows);
        QHash<QString, uint32_t> nameToRow;
        for (int i = 0; i < rec.clipNames.size() && uint32_t(i) < maxNamedRows; ++i)
            nameToRow.insert(rec.clipNames[i].toLower(), uint32_t(i));
        QVector<std::pair<const ClipRecord*, uint32_t>> matched;
        for (const ClipRecord* cr : qAsConst(modClips)) {
            if (cr->data.jointMode == 0u)
                continue;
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
            } else if (cr->data.jointMode == 1u && clipRowsNeeded < maxNamedRows) {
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
        rec.restPoseRow = clipRowsNeeded;
        rec.poseClipCount = std::clamp<uint32_t>(clipRowsNeeded + 1u, 1u, kMaxCustomPoseClips);
        uint32_t maxFrames = kDefaultPoseFrames;
        for (const auto& pair : qAsConst(matched)) {
            if (pair.first->data.jointMode == 1u)
                maxFrames = std::max<uint32_t>(maxFrames, uint32_t(pair.first->data.frames));
        }
        uint32_t framesPerClip = std::clamp<uint32_t>(maxFrames, kDefaultPoseFrames, kMaxCustomPoseFrames);
        if (rec.poseClipCount * framesPerClip > kMaxPoseTexHeight)
            framesPerClip = std::max<uint32_t>(1u, kMaxPoseTexHeight / rec.poseClipCount);
        rec.poseFramesPerClip = framesPerClip;
        rec.rowOneShot.fill(0u, int(rec.poseClipCount));

        // Compute rest-pose skin matrices (world * invBind) so unused/rest rows stand in the rig's rest pose.
        QVector<float> restLocalBones(int(rec.boneCount * 12u));
        for (uint32_t b = 0; b < rec.boneCount; ++b) {
            if (int(b) < rec.joints.size())
                restLocal(rec.joints[int(b)], restLocalBones.data() + size_t(b) * 12u);
            else
                std::memcpy(restLocalBones.data() + size_t(b) * 12u, kIdentity3x4, sizeof kIdentity3x4);
        }
        auto evaluateSkin = [&](const QVector<float>& locals, QVector<float>& outSkin) {
            outSkin = locals;
            if (rec.joints.isEmpty())
                return;
            QVector<float> world(locals.size());
            const int jCount = std::min<int>(rec.joints.size(), int(rec.boneCount));
            QVector<uint8_t> done(jCount, 0u);
            auto evalWorld = [&](auto& self, int b) -> void {
                if (done[b])
                    return;
                done[b] = 1u;
                const int p = rec.joints[b].parentIndex;
                if (p >= 0 && p < jCount && p != b) {
                    self(self, p);
                    mul3x4(world.constData() + size_t(p) * 12u, locals.constData() + size_t(b) * 12u, world.data() + size_t(b) * 12u);
                } else {
                    std::memcpy(world.data() + size_t(b) * 12u, locals.constData() + size_t(b) * 12u, 12u * sizeof(float));
                }
            };
            for (int b = 0; b < jCount; ++b)
                evalWorld(evalWorld, b);
            for (int b = 0; b < jCount; ++b)
                mul3x4(world.constData() + size_t(b) * 12u, rec.joints[b].invBind, outSkin.data() + size_t(b) * 12u);
        };
        QVector<float> restSkin;
        evaluateSkin(restLocalBones, restSkin);
        fillPoseTableWithBones(rec.boneCount, rec.poseClipCount, framesPerClip, restSkin.constData(), rec.boneCount, rec.poseTexRgba32f);

        QVector<float> frameLocals(int(rec.boneCount * 12u));
        QVector<float> frameSkin(int(rec.boneCount * 12u));
        for (const auto& pair : qAsConst(matched)) {
            const ClipRecord* cr = pair.first;
            const uint32_t row = pair.second;
            if (row >= rec.restPoseRow)
                continue;
            rec.clipHandleToRow.insert(cr->handle, row);
            const OsmaClipData& clip = cr->data;
            // On a custom rig a joint_mode 0 clip moves nothing; the rig stands in its rest pose.
            if (clip.jointMode == 0u)
                continue;
            const bool oneShot = !clip.loop;
            if (row < uint32_t(rec.rowOneShot.size()))
                rec.rowOneShot[int(row)] = oneShot ? 1u : 0u;
            for (uint32_t f = 0; f < framesPerClip; ++f) {
                frameLocals = restLocalBones;
                const float phase = framesPerClip > 1u
                                        ? (oneShot ? (float(f) / float(framesPerClip - 1u))
                                                   : (float(f) / float(framesPerClip)))
                                        : 0.f;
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
                    if (j >= clip.namedJoints.size())
                        continue;
                    const int dstBone = rec.jointNameToIndex.value(clip.namedJoints[int(j)].toLower(), -1);
                    if (dstBone < 0 || uint32_t(dstBone) >= rec.boneCount)
                        continue;
                    const float* m0 = clip.poses.constData() + (size_t(f0) * size_t(clip.jointCount) + size_t(j)) * 12u;
                    const float* m1 = clip.poses.constData() + (size_t(f1) * size_t(clip.jointCount) + size_t(j)) * 12u;
                    float* dst = frameLocals.data() + size_t(dstBone) * 12u;
                    for (int k = 0; k < 12; ++k) {
                        const float v = m0[k] + (m1[k] - m0[k]) * t;
                        dst[k] = std::isfinite(v) ? v : kIdentity3x4[k];
                    }
                }
                evaluateSkin(frameLocals, frameSkin);
                writeBonePoseRow(rec.poseTexRgba32f, rec.boneCount, row * framesPerClip + f,
                                 frameSkin.constData(), rec.boneCount);
            }
        }
    }

    const uint64_t geoBytes = uint64_t(rec.vertices.size() + rec.midVertices.size() + rec.farVertices.size()) * sizeof(SkinnedVertex) +
                              uint64_t(rec.indices.size() + rec.midIndices.size() + rec.farIndices.size()) * sizeof(uint32_t);
    const uint64_t poseBytes = uint64_t(rec.poseTexRgba32f.size()) * sizeof(float);
    const uint64_t texBytes = uint64_t(rec.customAlbedoRgba.size()) + uint64_t(rec.customMaskRgba.size()) +
                              uint64_t(rec.helmetRgba.size()) + uint64_t(rec.bareSkinRgba.size()) +
                              uint64_t(rec.wingRgba.size());
    rec.geoPoseBytes = geoBytes + poseBytes + texBytes;
    ++rec.poseVersion;
}

void Actors::runBuildJob(const BuildJob& job, ArchetypeRecord& rec)
{
    if (job.isCustomRig) {
        if (!job.rigPng.isEmpty())
            decodePngRgba(job.rigPng, &rec.customAlbedoRgba, &rec.customAlbedoW, &rec.customAlbedoH);
        return;
    }

    body::DhDna dna = body::DhDna::defaultHuman(body::skinTypeOfFamily(job.species.skinFamily));
    if (job.hasDna && !job.dnaBytes.isEmpty()) {
        body::DhDna parsed;
        if (body::DhDna::fromBytes(reinterpret_cast<const uint8_t*>(job.dnaBytes.constData()), size_t(job.dnaBytes.size()), &parsed))
            dna = parsed;
    }
    const int skinType = int(dna.SkinType & 7u);
    const bool suit = job.outfit.isArmoredSuit;
    const auto toSkinned = [&](const body::Figure& fig, float v0,
                               QVector<SkinnedVertex>& outVerts, QVector<uint32_t>& outIdx) {
        const int vCount = fig.slot.size();
        outVerts.resize(vCount);
        for (int v = 0; v < vCount; ++v) {
            SkinnedVertex sv = {};
            sv.pos[0] = fig.pos[v * 3 + 0]; sv.pos[1] = fig.pos[v * 3 + 1]; sv.pos[2] = fig.pos[v * 3 + 2];
            sv.norm[0] = fig.norm[v * 3 + 0]; sv.norm[1] = fig.norm[v * 3 + 1]; sv.norm[2] = fig.norm[v * 3 + 2];
            float u = fig.uv[v * 2 + 0];
            float vv = fig.uv[v * 2 + 1];
            const float slot = fig.slot[v];
            if (slot > 3.5f) {
                // Wing*.3dsN UVs lie in [0, 1] x [0.875, 1.0]; remap into cropped 1x8 Wings.png strip.
                u = std::clamp(u, 0.f, 1.f);
                vv = std::clamp((vv - 0.875f) * 8.f, 0.f, 1.f);
            } else if (!suit || slot > 2.5f) {
                // Bare body/head/neck and tail (slot 3, even in a suit) lie in the [0, 0.25] x [v0, v0+0.25] atlas cell.
                u = std::clamp(u * 4.f, 0.f, 1.f);
                vv = std::clamp((vv - v0) * 4.f, 0.f, 1.f);
            }
            sv.uv[0] = u; sv.uv[1] = vv;
            for (int k = 0; k < 4; ++k) {
                sv.boneIdx[k] = float(fig.bone[v * 4 + k]);
                sv.boneWt[k] = fig.weight[v * 4 + k];
            }
            sv.matSlot = slot;
            outVerts[v] = sv;
        }
        outIdx = fig.faces;
    };

    body::Figure fullFig;
    const bool builtReal = job.pieces && body::build(dna, suit, job.pieces, &fullFig);
    if (builtReal) {
        body::Figure midFig, farFig;
        body::coarser(fullFig, 0.14f, &midFig);
        body::farFigure(fullFig, &farFig);
        const float v0 = (skinType >= 4) ? 0.25f : 0.75f;
        rec.croppedUvCell = !suit;
        toSkinned(fullFig, v0, rec.vertices, rec.indices);
        toSkinned(midFig, v0, rec.midVertices, rec.midIndices);
        toSkinned(farFig, v0, rec.farVertices, rec.farIndices);

        body::stand(dna, suit, rec.standBones, rec.standPivots);
        rec.morph = body::morphology(dna, suit);
        rec.hasStandRig = true;
        std::memcpy(rec.neckPivot, rec.standPivots + 8u * 3u, sizeof rec.neckPivot);
        std::memcpy(rec.headPivot, rec.standPivots + 7u * 3u, sizeof rec.headPivot);
        // Invert standBones[kDefaultRightHandBone] on standPivots[kDefaultRightHandBone] for rest-pose wrist + 0.25 ft into palm.
        if (dna.hasArms()) {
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

        const QString texDir = job.gameTexDir;
        const int skinFamily = dna.skinFamily();
        const QString skinPath = texDir + skinFileNameForFamily(skinFamily);
        const int baseRow = (skinType >= 4) ? 2 : 0;
        const int topSub = job.hasDna ? int(dna.TopSkinSubtype & 7u) : int(job.chroma & 7u);
        const int skinCol = job.hasDna ? (topSub & 3)
                                       : ((skinFamily == 0) ? ((2 + int(job.chroma)) & 3) : (int(job.chroma) & 3));
        const int skinRow = baseRow + ((topSub & 4) ? 1 : 0);
        // DpBody::SetupSkinMaterial (dpbody.cpp:1212): TopSkinThickness dims skin linearly by /14.
        const float skinDim = job.hasDna ? std::clamp((255.f - 255.f * float(dna.TopSkinThickness) / 14.f) / 255.f, 0.f, 1.f) : 1.f;

        if (dna.hasWings())
            loadWingStripCached(texDir + QStringLiteral("Wings.png"), int(dna.WingSubType), &rec.wingRgba, &rec.wingW, &rec.wingH);

        if (suit) {
            QByteArray basePng = readRuntimeFile(texDir + suitBaseTexFile(job.outfit.outfitId), kMaxGameTexBytes);
            if (basePng.isEmpty() && job.outfit.outfitId != uint32_t(OSM_OUTFIT_VACSUIT))
                basePng = readRuntimeFile(texDir + suitBaseTexFile(OSM_OUTFIT_VACSUIT), kMaxGameTexBytes);
            if (!basePng.isEmpty()) {
                if (!job.outfitPng.isEmpty())
                    rec.customAlbedoRgba = compositeSkinAndOutfitPng(basePng, job.outfitPng, job.maskPng, &rec.customAlbedoW, &rec.customAlbedoH);
                else
                    decodePngRgba(basePng, &rec.customAlbedoRgba, &rec.customAlbedoW, &rec.customAlbedoH);
            }
            QByteArray helmetPng = readRuntimeFile(texDir + helmetTexFileForSkin(skinType, job.outfit.outfitId), kMaxGameTexBytes);
            if (helmetPng.isEmpty() && job.outfit.outfitId != uint32_t(OSM_OUTFIT_VACSUIT))
                helmetPng = readRuntimeFile(texDir + helmetTexFileForSkin(skinType, OSM_OUTFIT_VACSUIT), kMaxGameTexBytes);
            if (!helmetPng.isEmpty())
                decodePngRgba(helmetPng, &rec.helmetRgba, &rec.helmetW, &rec.helmetH);
            // Tail/tip (slot 3) shows bare species skin even when wearing a suit.
            if (dna.TailType != 0) {
                QImage tailCell;
                if (loadSkinAtlasCached(skinPath, skinCol, skinRow, &tailCell)) {
                    tailCell = scaleCellRgbForceOpaque(tailCell, skinDim);
                    rec.bareSkinRgba = imageToBottomRowFirstRgba(tailCell);
                    rec.bareSkinW = uint32_t(tailCell.width());
                    rec.bareSkinH = uint32_t(tailCell.height());
                }
            }
        } else {
            const int outfitCol = std::clamp(skinFamily, 0, 3);
            compositeOrganicCells(skinPath, skinCol, skinRow, skinDim, job.outfitPng, job.maskPng, outfitCol, baseRow,
                                  &rec.bareSkinRgba, &rec.bareSkinW, &rec.bareSkinH,
                                  &rec.customAlbedoRgba, &rec.customAlbedoW, &rec.customAlbedoH,
                                  &rec.customMaskRgba, &rec.customMaskW, &rec.customMaskH);
        }
    } else {
        QVector<float> pos, norm, uv, matSlot;
        QVector<uint32_t> idx;
        QVector<uint8_t> bIdx, bWt;
        buildProxyHumanoid(pos, norm, uv, idx, bIdx, bWt, matSlot);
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
        if (!rec.outfitTexOverride.isEmpty() && !job.outfitPng.isEmpty())
            decodePngRgba(job.outfitPng, &rec.customAlbedoRgba, &rec.customAlbedoW, &rec.customAlbedoH);
    }
}

void Actors::enqueueBuildJob(BuildJob job)
{
    QMutexLocker lk(&m_jobMutex);
    if (!m_worker.joinable()) {
        m_workerStop = false;
        m_worker = std::thread([this] { workerLoop(); });
    }
    m_jobs.push_back(std::move(job));
    m_jobCv.wakeOne();
}

void Actors::workerLoop()
{
    for (;;) {
        BuildJob job;
        {
            QMutexLocker lk(&m_jobMutex);
            while (!m_workerStop && m_jobs.empty())
                m_jobCv.wait(&m_jobMutex);
            if (m_workerStop) {
                m_jobs.clear();
                if (m_activeJobs == 0)
                    m_jobDoneCv.wakeAll();
                return;
            }
            job = std::move(m_jobs.front());
            m_jobs.pop_front();
            ++m_activeJobs;
        }

        ArchetypeRecord built;
        built.isCustomRig = job.isCustomRig;
        built.species = job.species;
        built.outfit = job.outfit;
        built.chroma = job.chroma;
        runBuildJob(job, built);

        {
            QMutexLocker locked(&m_lock);
            auto it = m_archetypes.find(job.handle);
            if (it != m_archetypes.end() && it->readyState == 0u) {
                if (job.isCustomRig) {
                    it->customAlbedoRgba = std::move(built.customAlbedoRgba);
                    it->customAlbedoW = built.customAlbedoW;
                    it->customAlbedoH = built.customAlbedoH;
                } else {
                    it->vertices = std::move(built.vertices);
                    it->indices = std::move(built.indices);
                    it->midVertices = std::move(built.midVertices);
                    it->midIndices = std::move(built.midIndices);
                    it->farVertices = std::move(built.farVertices);
                    it->farIndices = std::move(built.farIndices);
                    it->croppedUvCell = built.croppedUvCell;
                    it->hasStandRig = built.hasStandRig;
                    it->morph = built.morph;
                    std::memcpy(it->standBones, built.standBones, sizeof built.standBones);
                    std::memcpy(it->standPivots, built.standPivots, sizeof built.standPivots);
                    std::memcpy(it->neckPivot, built.neckPivot, sizeof built.neckPivot);
                    std::memcpy(it->headPivot, built.headPivot, sizeof built.headPivot);
                    std::memcpy(it->handRestPivot, built.handRestPivot, sizeof built.handRestPivot);
                    it->customAlbedoRgba = std::move(built.customAlbedoRgba);
                    it->customAlbedoW = built.customAlbedoW;
                    it->customAlbedoH = built.customAlbedoH;
                    it->customMaskRgba = std::move(built.customMaskRgba);
                    it->customMaskW = built.customMaskW;
                    it->customMaskH = built.customMaskH;
                    it->helmetRgba = std::move(built.helmetRgba);
                    it->helmetW = built.helmetW;
                    it->helmetH = built.helmetH;
                    it->bareSkinRgba = std::move(built.bareSkinRgba);
                    it->bareSkinW = built.bareSkinW;
                    it->bareSkinH = built.bareSkinH;
                    it->wingRgba = std::move(built.wingRgba);
                    it->wingW = built.wingW;
                    it->wingH = built.wingH;
                }
                bakePoseTableLocked(it.value());
                it->readyState = 1u;
                const QVector<uint64_t> evicted = m_lru.put(uint64_t(job.handle), it->geoPoseBytes);
                handleEvictionsLocked(evicted);
                if (it->outfitLruKey != 0 && !m_cachedOutfits.contains(it->outfitLruKey))
                    it->outfitLruKey = 0;
                if (!m_lru.contains(uint64_t(job.handle)))
                    it->readyState = 2u;
            }
        }

        {
            QMutexLocker lk(&m_jobMutex);
            --m_activeJobs;
            if (m_jobs.empty() && m_activeJobs == 0)
                m_jobDoneCv.wakeAll();
        }
    }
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
    SpeciesMapping sm = resolveSpecies(speciesKey, desc->dna_hash);
    const float bodyScale = std::isfinite(desc->body_scale_hint) && desc->body_scale_hint > 0.f
                                ? std::clamp(desc->body_scale_hint, 0.25f, 4.f)
                                : 1.f;

    const mods::Packs* packs = nullptr;
    std::function<bool(const QString&, Mesh3dsData*)> piecesLoader;
    SpeciesDnaFn dnaLookup;
    QString gameTexDir;
    bool forceAsync = false;
    {
        QMutexLocker locked(&m_lock);
        packs = m_packs;
        piecesLoader = m_testBodyPieces;
        dnaLookup = m_speciesDnaLookup;
        gameTexDir = m_testGameTexDir;
        forceAsync = m_forceAsyncBuild;
    }

    QByteArray dnaBytes;
    bool hasDna = false;
    uint64_t dnaHash64 = 0ull;
    if (customRig.isEmpty() && dnaLookup && !sm.isDna4Fallback && dnaLookup(speciesKey, &dnaBytes) && !dnaBytes.isEmpty()) {
        body::DhDna parsedDna;
        if (body::DhDna::fromBytes(reinterpret_cast<const uint8_t*>(dnaBytes.constData()), size_t(dnaBytes.size()), &parsedDna)) {
            hasDna = true;
            sm.skinFamily = parsedDna.skinFamily();
            dnaHash64 = 14695981039346656037ull;
            for (unsigned char ch : qAsConst(dnaBytes))
                dnaHash64 = (dnaHash64 ^ uint64_t(ch)) * 1099511628211ull;
        } else {
            dnaBytes.clear();
        }
    }
    const OutfitSpec outfit = resolveOutfit(desc->outfit_kind, sm.skinFamily);

    const bool hasRealBodies = bool(piecesLoader) || hasRealQtBodyResources();
    if (!piecesLoader && hasRealQtBodyResources())
        piecesLoader = loadQtBodyPiece;
    if (gameTexDir.isEmpty())
        gameTexDir = QCoreApplication::applicationDirPath() + QStringLiteral("/tex/");
    else if (!gameTexDir.endsWith(QLatin1Char('/')) && !gameTexDir.endsWith(QLatin1Char('\\')))
        gameTexDir.append(QLatin1Char('/'));

    ArchetypeRecord rec;
    rec.modId = modId;
    rec.customPack = customPack;
    rec.outfitPack = outfitPack;
    rec.outfitTexOverride = outfitTex;
    rec.species = sm;
    rec.outfit = outfit;
    rec.chroma = desc->chroma;
    rec.accentPrimary = desc->accent_rgba_primary ? desc->accent_rgba_primary : 0xffffffffu;
    rec.accentSecondary = desc->accent_rgba_secondary ? desc->accent_rgba_secondary : 0xffffffffu;
    rec.bodyScale = bodyScale;
    rec.familyVariantKey = ((uint64_t(::qHash(sm.resolvedKey)) << 32) ^
                            (uint64_t(outfit.outfitId) << 8) ^
                            uint64_t(sm.skinFamily & 3)) ^ dnaHash64;

    BuildJob job;
    job.hasDna = hasDna;
    job.dnaBytes = std::move(dnaBytes);
    job.species = sm;
    job.outfit = outfit;
    job.chroma = desc->chroma;
    job.gameTexDir = gameTexDir;
    job.pieces = piecesLoader;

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
        job.isCustomRig = true;
        rec.clipNames = parsed.clipNames;
        rec.boneCount = parsed.version == 2u ? std::clamp<uint32_t>(parsed.jointCount, 1u, kMaxJoints) : 1u;
        rec.neckBone = rec.boneCount > 1u ? std::min<uint32_t>(1u, rec.boneCount - 1u) : 0u;
        rec.headBone = rec.boneCount > 2u ? std::min<uint32_t>(2u, rec.boneCount - 1u) : rec.neckBone;
        rec.handBone = rec.boneCount - 1u;
        if (parsed.version == 2u) {
            rec.joints = parsed.joints;
            for (int j = 0; j < parsed.joints.size(); ++j) {
                const QString jn = fixedText(parsed.joints[j].name, sizeof parsed.joints[j].name).toLower();
                rec.jointNameToIndex.insert(jn, j);
                float pivot[3];
                if (!invBindOrigin(parsed.joints[j].invBind, pivot))
                    std::memcpy(pivot, parsed.joints[j].restPos, sizeof pivot);
                if (jn.contains(QStringLiteral("neck"))) {
                    rec.neckBone = uint32_t(j);
                    std::memcpy(rec.neckPivot, pivot, sizeof rec.neckPivot);
                } else if (jn.contains(QStringLiteral("head"))) {
                    rec.headBone = uint32_t(j);
                    std::memcpy(rec.headPivot, pivot, sizeof rec.headPivot);
                } else if (jn.contains(QStringLiteral("hand_r")) || jn.contains(QStringLiteral("righthand")) || jn.contains(QStringLiteral("wrist_r"))) {
                    rec.handBone = uint32_t(j);
                    std::memcpy(rec.handRestPivot, pivot, sizeof rec.handRestPivot);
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

        if (!outfitTex.isEmpty()) {
            const QString texPack = outfitPack.isEmpty() ? customPack : outfitPack;
            job.rigPng = packs->readFileForMod(modId, texPack, outfitTex, kMaxAssetBytes);
        } else {
            const int dot = customRig.lastIndexOf(QLatin1Char('.'));
            if (dot > 0) {
                const QString pngName = customRig.left(dot) + QStringLiteral(".png");
                job.rigPng = packs->readFileForMod(modId, customPack, pngName, kMaxAssetBytes);
            }
        }
    } else {
        rec.boneCount = kCanonicalBoneCount;
        rec.neckBone = 8u;
        rec.headBone = 7u;
        rec.handBone = kDefaultRightHandBone;
        rec.poseFramesPerClip = kDefaultPoseFrames;
        if (packs) {
            const QString albedoName = outfitTex.isEmpty() ? outfit.albedoFile : outfitTex;
            if (!albedoName.isEmpty())
                job.outfitPng = packs->readFileForMod(modId, outfitPack, albedoName, kMaxAssetBytes);
            if (!outfit.maskFile.isEmpty())
                job.maskPng = packs->readFileForMod(modId, outfitPack, outfit.maskFile, kMaxAssetBytes);
        }
    }

    const bool runAsync = forceAsync || (!rec.isCustomRig && hasRealQtBodyResources() && !piecesLoader) ||
                          (rec.isCustomRig && hasRealQtBodyResources() && !job.rigPng.isEmpty() && !piecesLoader);
    (void)hasRealBodies;
    if (runAsync) {
        OsmArchetype handle = 0;
        {
            QMutexLocker locked(&m_lock);
            maybeLoadRetargetLocked(modId, outfitPack, packs);
            handle = m_nextArchetype++;
            rec.handle = handle;
            rec.readyState = 0u;
            m_archetypes.insert(handle, std::move(rec));
        }
        job.handle = handle;
        enqueueBuildJob(std::move(job));
        return handle;
    }

    runBuildJob(job, rec);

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
    const uint8_t loadedJointMode = parsed.jointMode;
    m_clips.insert(handle, ClipRecord{handle, modId, packId, file, canonicalClipIndexForFile(file), std::move(parsed)});
    // Re-bake only ready archetypes owned by this mod that can actually use this clip (same pack for custom rigs).
    for (auto ait = m_archetypes.begin(); ait != m_archetypes.end(); ++ait) {
        if (ait->modId != modId || ait->readyState != 1u)
            continue;
        if (ait->isCustomRig) {
            if (ait->customPack != packId)
                continue;
        } else if (loadedJointMode != 0u) {
            continue;
        }
        bakePoseTableLocked(ait.value());
        const QVector<uint64_t> ev = m_lru.put(uint64_t(ait.key()), ait->geoPoseBytes);
        handleEvictionsLocked(ev);
        if (!m_lru.contains(uint64_t(ait.key())))
            ait->readyState = 2u;
    }
    return handle;
}

uint32_t Actors::submit(const QString& modId, uint32_t frameKind, uint32_t frameHandle,
                        const OsmActorInstance* list, uint32_t stride, uint32_t count,
                        QVector<AcceptedAnchor>* outAcceptedAnchors)
{
    if (outAcceptedAnchors)
        outAcceptedAnchors->clear();
    if (modId.isEmpty())
        return 0u;
    if (frameKind != OSM_FRAME_SHIP && frameKind != OSM_FRAME_BUILDING && frameKind != OSM_FRAME_WORLD)
        return 0u;

    const uint64_t fk = packFrameKey(frameKind, frameHandle);
    if (!list || count == 0u) {
        QMutexLocker locked(&m_lock);
        auto qit = m_queues.find(fk);
        if (qit != m_queues.end()) {
            QVector<QueuedActor>& dst = qit.value();
            dst.erase(std::remove_if(dst.begin(), dst.end(), [&](const QueuedActor& qa) {
                return qa.modId == modId;
            }), dst.end());
            if (dst.isEmpty()) {
                m_queues.erase(qit);
                m_drawnLast.remove(fk);
            }
        }
        for (auto hit = m_handBones.begin(); hit != m_handBones.end();) {
            if (hit.key().frameKind == frameKind && hit.key().frameHandle == frameHandle && hit->modId == modId)
                hit = m_handBones.erase(hit);
            else
                ++hit;
        }
        return 0u;
    }

    if (stride < sizeof(OsmActorInstance))
        return 0u;
    if (count > std::numeric_limits<uint32_t>::max() / stride)
        return 0u;

    const uint8_t* raw = reinterpret_cast<const uint8_t*>(list);

    QMutexLocker locked(&m_lock);
    QVector<QueuedActor> accepted;
    accepted.reserve(int(std::min<uint32_t>(count, kMaxInstancesPerFrame)));
    for (uint32_t i = 0u; i < count; ++i) {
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

    QVector<QueuedActor>& dst = m_queues[fk];
    dst.erase(std::remove_if(dst.begin(), dst.end(), [&](const QueuedActor& qa) {
        return qa.modId == modId;
    }), dst.end());

    const uint32_t roomLeft = uint32_t(dst.size()) < kMaxInstancesPerFrame
                                  ? (kMaxInstancesPerFrame - uint32_t(dst.size()))
                                  : 0u;
    if (uint32_t(accepted.size()) > roomLeft && roomLeft > 0u) {
        float refEye[3] = {0.f, 0.f, 0.f};
        bool hasRefEye = false;
        const auto feit = m_frameEyes.constFind(fk);
        if (feit != m_frameEyes.constEnd()) {
            std::copy_n(feit->begin(), 3, refEye);
            hasRefEye = true;
        } else if (frameKind == OSM_FRAME_SHIP && m_hasShipEye) {
            std::memcpy(refEye, m_lastShipEye, sizeof refEye);
            hasRefEye = true;
        } else if (frameKind != OSM_FRAME_SHIP && m_hasWorldEye) {
            std::memcpy(refEye, m_lastWorldEye, sizeof refEye);
            hasRefEye = true;
        }
        if (hasRefEye) {
            auto distSq = [&](const QueuedActor& qa) -> double {
                const double dx = double(qa.inst.xform[3]) - double(refEye[0]);
                const double dy = double(qa.inst.xform[7]) - double(refEye[1]);
                const double dz = double(qa.inst.xform[11]) - double(refEye[2]);
                return dx * dx + dy * dy + dz * dz;
            };
            std::nth_element(accepted.begin(), accepted.begin() + int(roomLeft), accepted.end(),
                             [&](const QueuedActor& a, const QueuedActor& b) { return distSq(a) < distSq(b); });
        }
        accepted.resize(int(roomLeft));
    }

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
            float headTopLocal = 6.2f;
            const auto ait = m_archetypes.constFind(qa.inst.archetype);
            if (ait != m_archetypes.constEnd()) {
                const float rawHead = (ait->headPivot[2] > 0.1f) ? (ait->headPivot[2] + 1.4f) : 6.2f;
                headTopLocal = std::max(rawHead, 2.0f) * ait->bodyScale;
            }
            const float ax = qa.inst.xform[3] + qa.inst.xform[2] * headTopLocal;
            const float ay = qa.inst.xform[7] + qa.inst.xform[6] * headTopLocal;
            const float az = qa.inst.xform[11] + qa.inst.xform[10] * headTopLocal;
            if (std::isfinite(ax) && std::isfinite(ay) && std::isfinite(az)) {
                anchor.pos[0] = ax;
                anchor.pos[1] = ay;
                anchor.pos[2] = az;
            } else {
                anchor.pos[0] = qa.inst.xform[3];
                anchor.pos[1] = qa.inst.xform[7];
                anchor.pos[2] = qa.inst.xform[11];
            }
            outAcceptedAnchors->append(anchor);
        }
    }
    if (dst.isEmpty()) {
        m_queues.remove(fk);
        m_drawnLast.remove(fk);
    }
    return appended;
}

void Actors::setFrameAtom(uint32_t frameKind, uint32_t frameHandle, uint32_t atomId)
{
    QMutexLocker locked(&m_lock);
    const uint64_t fk = packFrameKey(frameKind, frameHandle);
    if (atomId)
        m_frameAtoms.insert(fk, atomId);
    else
        m_frameAtoms.remove(fk);
}

void Actors::setWorldLight(float sunlight)
{
    QMutexLocker locked(&m_lock);
    m_worldSunlight = std::isfinite(sunlight) ? std::clamp(sunlight, 0.f, 1.f) : 1.f;
    m_hasWorldSunlight = true;
}

void Actors::setWorldAtmosphere(float sunlight, const float ambientRgb[3], const float fogRgb[3],
                                float fogDensity, bool hasSceneAmbient)
{
    QMutexLocker locked(&m_lock);
    m_worldSunlight = std::isfinite(sunlight) ? std::clamp(sunlight, 0.f, 1.f) : 1.f;
    m_hasWorldSunlight = true;
    m_hasWorldAtmosphere = hasSceneAmbient && ambientRgb != nullptr;
    if (m_hasWorldAtmosphere) {
        for (int c = 0; c < 3; ++c)
            m_worldAmbientRgb[c] = std::isfinite(ambientRgb[c]) ? std::clamp(ambientRgb[c], 0.f, 1.f) : 0.f;
    }
    if (fogRgb) {
        for (int c = 0; c < 3; ++c)
            m_worldFogRgb[c] = std::isfinite(fogRgb[c]) ? std::clamp(fogRgb[c], 0.f, 1.f) : 0.f;
    } else {
        std::memset(m_worldFogRgb, 0, sizeof m_worldFogRgb);
    }
    m_worldFogDensity = (std::isfinite(fogDensity) && fogDensity > 0.f) ? fogDensity : 0.f;
}

uint32_t Actors::drawnLast(uint32_t frameKind, uint32_t frameHandle) const
{
    QMutexLocker locked(&m_lock);
    return m_drawnLast.value(packFrameKey(frameKind, frameHandle), 0u);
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
    samplePoseRowLocked(arch, rowA, phaseForRow(arch, rowA, qa.inst.phase_a), arch.handBone, matA);
    samplePoseRowLocked(arch, rowB, phaseForRow(arch, rowB, qa.inst.phase_b), arch.handBone, matB);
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

bool Actors::resolveAtomIdModelMatrixLocked(uint32_t atomId, const void* matrices, double outModel[16]) const
{
    if (!atomId || !m_matrixLookup || !matrices)
        return false;
    const double* model = m_matrixLookup(matrices, &atomId);
    if (!model || (m_identityMatrix && model == m_identityMatrix()))
        return false;
    if (!isFinite16d(model))
        return false;
    std::memcpy(outModel, model, 16u * sizeof(double));
    return true;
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
                              float sunDiffuseScale,
                              const CollectedLight* lights, uint32_t lightCount,
                              bool useSunShadow, bool useLightShadow,
                              const SceneSun* suns, uint32_t sunCount,
                              bool lightsEyeRelative, bool useSceneLights,
                              const float* fogRgb, float fogDensity)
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
    const uint64_t fk = packFrameKey(frameKind, frameHandle);
    {
        QMutexLocker locked(&m_lock);
        packs = m_packs;
        parts = m_parts;
        const auto qit = m_queues.constFind(fk);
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
    drainPendingGl(this, st, freeArch, freeOutfits);

    if (batch.isEmpty() || archCopies.isEmpty()) {
        QMutexLocker locked(&m_lock);
        m_drawnLast.insert(fk, 0u);
        return;
    }

    // Subtract eye in double so planet-sized coordinates never shimmer in 32-bit GPU floats.
    double eyeD[3];
    eyeFromModelColD(modelCol, eyeD);
    double modelShifted[16];
    shiftModelToEye(modelCol, eyeD, modelShifted);
    float mv[16], mvp[16];
    for (int i = 0; i < 16; ++i)
        mv[i] = float(modelShifted[i]);
    mulColMajor4(projCol, modelShifted, mvp);

    GLint vp[4] = {0, 0, 1, 1};
    gl.GetIntegerv(GL_VIEWPORT, vp);
    const float vpH = float(std::max(1, vp[3]));
    const float projY = float(std::fabs(projCol[5]));
    const Frustum5 frustum = Frustum5::fromMvp(mvp);
    const bool useOcclusion = (!isShip && frameKind == OSM_FRAME_WORLD &&
                               st->occProgram != 0 && st->occVao != 0 &&
                               gl.hasOcclusionQueries());

    struct VisibleActor
    {
        const QueuedActor* qa = nullptr;
        const ArchetypeRecord* rec = nullptr;
        float rx = 0.f, ry = 0.f, rz = 0.f;
        uint8_t meshLod = 0u;
        LodBucket lodBucket = LodBucket::Near;
        bool occlusionCandidate = false;
        CellKey cell = {};
    };
    struct ActiveCellBounds
    {
        float lo[3] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
        float hi[3] = {-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
        bool eyeInside = false;
    };

    QVector<VisibleActor> visibleActors;
    visibleActors.reserve(batch.size());
    std::unordered_map<CellKey, ActiveCellBounds, CellKeyHash> activeCells;

    for (const QueuedActor& qa : qAsConst(batch)) {
        const auto arIt = archCopies.constFind(qa.inst.archetype);
        if (arIt == archCopies.constEnd())
            continue;
        const ArchetypeRecord& rec = arIt.value();
        const double rx = double(qa.inst.xform[3]) - eyeD[0];
        const double ry = double(qa.inst.xform[7]) - eyeD[1];
        const double rz = double(qa.inst.xform[11]) - eyeD[2];
        const float dist = float(std::sqrt(rx * rx + ry * ry + rz * rz));
        if (!isShip && !rec.isCustomRig && dist > kWorldDrawFt)
            continue;

        const float ux = qa.inst.xform[2];
        const float uy = qa.inst.xform[6];
        const float uz = qa.inst.xform[10];
        const float rawUpLen = std::sqrt(ux * ux + uy * uy + uz * uz);
        const float upScale = std::max(std::isfinite(rawUpLen) ? rawUpLen : 1.f, 0.25f);
        float upDir[3] = {0.f, 0.f, 1.f};
        if (rawUpLen > 1e-5f && std::isfinite(rawUpLen)) {
            upDir[0] = ux / rawUpLen;
            upDir[1] = uy / rawUpLen;
            upDir[2] = uz / rawUpLen;
        }
        if (frustum.valid && !rec.isCustomRig) {
            const float rawCol0Len = std::sqrt(qa.inst.xform[0] * qa.inst.xform[0] +
                                               qa.inst.xform[4] * qa.inst.xform[4] +
                                               qa.inst.xform[8] * qa.inst.xform[8]);
            const float rawCol1Len = std::sqrt(qa.inst.xform[1] * qa.inst.xform[1] +
                                               qa.inst.xform[5] * qa.inst.xform[5] +
                                               qa.inst.xform[9] * qa.inst.xform[9]);
            const float col0Len = std::isfinite(rawCol0Len) ? rawCol0Len : 1.f;
            const float col1Len = std::isfinite(rawCol1Len) ? rawCol1Len : 1.f;
            const float maxScale = std::max({col0Len, col1Len, upScale});
            const float lift = 3.5f * rec.bodyScale * upScale;
            const float sphereCenter[3] = {
                float(rx) + upDir[0] * lift,
                float(ry) + upDir[1] * lift,
                float(rz) + upDir[2] * lift,
            };
            const float sphereRadius = std::max(5.5f, 4.5f * rec.bodyScale * maxScale);
            if (!frustum.testSphere(sphereCenter, sphereRadius))
                continue;
        }

        uint8_t meshLod = 0u;
        const LodBucket lodBucket = classifyLod(dist, isShip);
        if (projY > 1e-4f && vpH > 1.f && !rec.isCustomRig) {
            const float pxH = (6.f * rec.bodyScale) * projY * 0.5f * vpH / std::max(dist, 0.5f);
            if (!isShip && pxH < 2.f)
                continue;
            meshLod = selectMeshLod(pxH, isShip, !rec.midIndices.isEmpty(), !rec.farIndices.isEmpty());
        } else if (!rec.isCustomRig) {
            if (lodBucket == LodBucket::Mid && !rec.midIndices.isEmpty())
                meshLod = 1u;
            else if (lodBucket == LodBucket::Far && !rec.farIndices.isEmpty())
                meshLod = 2u;
        }

        VisibleActor va;
        va.qa = &qa;
        va.rec = &rec;
        va.rx = float(rx);
        va.ry = float(ry);
        va.rz = float(rz);
        va.meshLod = meshLod;
        va.lodBucket = lodBucket;
        if (useOcclusion && !rec.isCustomRig && dist >= kOcclusionExemptFt) {
            va.occlusionCandidate = true;
            va.cell = CellKey{
                int64_t(std::floor(double(qa.inst.xform[3]) / double(kOcclusionCellXY))),
                int64_t(std::floor(double(qa.inst.xform[7]) / double(kOcclusionCellXY))),
                int64_t(std::floor(double(qa.inst.xform[11]) / double(kOcclusionCellZ))),
            };
            ActiveCellBounds& bounds = activeCells[va.cell];
            const float h = 9.f * rec.bodyScale * upScale;
            const float foot[3] = {va.rx, va.ry, va.rz};
            const float bot[3] = {va.rx - upDir[0], va.ry - upDir[1], va.rz - upDir[2]};
            const float top[3] = {va.rx + upDir[0] * h, va.ry + upDir[1] * h, va.rz + upDir[2] * h};
            for (int k = 0; k < 3; ++k) {
                const float mn = std::min(foot[k], std::min(bot[k], top[k])) - 4.5f;
                const float mx = std::max(foot[k], std::max(bot[k], top[k])) + 4.5f;
                bounds.lo[k] = std::min(bounds.lo[k], mn);
                bounds.hi[k] = std::max(bounds.hi[k], mx);
            }
        }
        visibleActors.append(va);
    }

    if (useOcclusion) {
        uint32_t frameNo = ++st->occFrameCounter;
        if (frameNo == 0u)
            frameNo = ++st->occFrameCounter;

        // Harvest completed queries without blocking the GPU pipeline.
        for (auto& kv : st->occCells) {
            OcclusionCellState& cs = kv.second;
            if (cs.queryPending && cs.queryId != 0u) {
                GLuint available = 0u;
                gl.GetQueryObjectuiv(cs.queryId, GL_QUERY_RESULT_AVAILABLE, &available);
                if (available != 0u) {
                    GLuint samples = 0u;
                    gl.GetQueryObjectuiv(cs.queryId, GL_QUERY_RESULT, &samples);
                    cs.occluded = (samples == 0u);
                    cs.queryPending = false;
                }
            }
        }

        const float eyeOrigin[3] = {0.f, 0.f, 0.f};
        for (auto& kv : activeCells) {
            kv.second.eyeInside = isPointInAabb(eyeOrigin, kv.second.lo, kv.second.hi);
            auto it = st->occCells.find(kv.first);
            if (it != st->occCells.end()) {
                it->second.lastSeenFrame = frameNo;
                if (kv.second.eyeInside)
                    it->second.occluded = false;
            }
        }

        // Prune stale cells unseen for > kOcclusionStaleFrames.
        for (auto it = st->occCells.begin(); it != st->occCells.end();) {
            if (frameNo - it->second.lastSeenFrame > kOcclusionStaleFrames) {
                if (it->second.queryId)
                    gl.DeleteQueries(1, &it->second.queryId);
                it = st->occCells.erase(it);
            } else {
                ++it;
            }
        }

        // Register newly active cells within kMaxOcclusionCells cap (LRU-evicting oldest inactive cell).
        for (const auto& kv : activeCells) {
            if (st->occCells.find(kv.first) != st->occCells.end())
                continue;
            if (st->occCells.size() >= kMaxOcclusionCells) {
                auto oldest = st->occCells.end();
                for (auto it = st->occCells.begin(); it != st->occCells.end(); ++it) {
                    if (it->second.lastSeenFrame == frameNo)
                        continue;
                    if (oldest == st->occCells.end() || it->second.lastSeenFrame < oldest->second.lastSeenFrame)
                        oldest = it;
                }
                if (oldest == st->occCells.end())
                    break;
                if (oldest->second.queryId)
                    gl.DeleteQueries(1, &oldest->second.queryId);
                st->occCells.erase(oldest);
            }
            OcclusionCellState cs;
            cs.lastSeenFrame = frameNo;
            cs.occluded = false;
            st->occCells.insert({kv.first, cs});
        }

        // Issue depth-only occlusion box queries against OpenShores's populated depth buffer BEFORE drawing actors.
        bool occStateBound = false;
        for (const auto& kv : activeCells) {
            if (kv.second.eyeInside)
                continue;
            auto it = st->occCells.find(kv.first);
            if (it == st->occCells.end())
                continue;
            OcclusionCellState& cs = it->second;
            if (cs.queryPending)
                continue;
            if (!cs.occluded && cs.lastQueriedFrame != 0u && (frameNo - cs.lastQueriedFrame) < 2u)
                continue;
            if (cs.queryId == 0u)
                gl.GenQueries(1, &cs.queryId);
            if (cs.queryId == 0u)
                continue;
            if (!occStateBound) {
                gl.ColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
                gl.DepthMask(GL_FALSE);
                gl.Enable(GL_DEPTH_TEST);
                gl.DepthFunc(GL_LEQUAL);
                gl.Disable(GL_CULL_FACE);
                gl.Disable(GL_POLYGON_OFFSET_FILL);
                gl.Disable(GL_BLEND);
                gl.UseProgram(st->occProgram);
                gl.UniformMatrix4fv(st->ouMvp, 1, GL_FALSE, mvp);
                gl.BindVertexArray(st->occVao);
                occStateBound = true;
            }
            const float sx = std::max(kv.second.hi[0] - kv.second.lo[0], 0.1f);
            const float sy = std::max(kv.second.hi[1] - kv.second.lo[1], 0.1f);
            const float sz = std::max(kv.second.hi[2] - kv.second.lo[2], 0.1f);
            gl.Uniform3f(st->ouBoxMin, kv.second.lo[0], kv.second.lo[1], kv.second.lo[2]);
            gl.Uniform3f(st->ouBoxSize, sx, sy, sz);
            gl.BeginQuery(st->occQueryTarget, cs.queryId);
            gl.DrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
            gl.EndQuery(st->occQueryTarget);
            cs.queryPending = true;
            cs.lastQueriedFrame = frameNo;
        }
    }

    struct DrawGroupKey
    {
        OsmArchetype arch = 0;
        uint8_t lod = 0;
        bool twoSided = false;
        bool operator==(const DrawGroupKey& o) const { return arch == o.arch && lod == o.lod && twoSided == o.twoSided; }
    };
    auto drawGroupHash = [](const DrawGroupKey& k) -> size_t {
        return (size_t(k.arch) * 2654435761u) ^ (size_t(k.lod) << 1) ^ size_t(k.twoSided ? 1u : 0u);
    };
    std::unordered_map<DrawGroupKey, QVector<float>, decltype(drawGroupHash)> grouped(16, drawGroupHash);

    for (const VisibleActor& va : qAsConst(visibleActors)) {
        if (useOcclusion && va.occlusionCandidate) {
            const auto cit = st->occCells.find(va.cell);
            if (cit != st->occCells.end() && cit->second.occluded)
                continue;
        }
        const QueuedActor& qa = *va.qa;
        const ArchetypeRecord& rec = *va.rec;
        float tint[4];
        unpackRgbaVec4(qa.inst.tint_rgba ? qa.inst.tint_rgba : 0xffffffffu, tint);
        const float headYaw = (va.lodBucket == LodBucket::Near) ? qa.inst.head_yaw : 0.f;
        const float headPitch = (va.lodBucket == LodBucket::Near) ? qa.inst.head_pitch : 0.f;
        const uint32_t rowA = resolveClipRowLocked(rec, qa.inst.clip_a);
        const uint32_t rowB = resolveClipRowLocked(rec, qa.inst.clip_b);
        const float phaseA = phaseForRow(rec, rowA, qa.inst.phase_a);
        const float phaseB = phaseForRow(rec, rowB, qa.inst.phase_b);
        const bool twoSided = (qa.inst.flags & OSM_ACTOR_TWO_SIDED) != 0u;
        const bool glow = (qa.inst.flags & OSM_ACTOR_GLOW) != 0u;
        const float lightA = glow ? -2.f : qa.inst.light[3];
        QVector<float>& buf = grouped[DrawGroupKey{qa.inst.archetype, va.meshLod, twoSided}];
        buf << qa.inst.xform[0] << qa.inst.xform[1] << qa.inst.xform[2] << va.rx
            << qa.inst.xform[4] << qa.inst.xform[5] << qa.inst.xform[6] << va.ry
            << qa.inst.xform[8] << qa.inst.xform[9] << qa.inst.xform[10] << va.rz
            << float(rowA) << float(rowB) << phaseA << phaseB
            << qa.inst.blend << headYaw << headPitch << float(qa.inst.flags)
            << tint[0] << tint[1] << tint[2] << tint[3]
            << qa.inst.light[0] << qa.inst.light[1] << qa.inst.light[2] << lightA;
    }

    auto uploadLodMesh = [&](ActorLodGlMesh& lod, const QVector<SkinnedVertex>& verts, const QVector<uint32_t>& idx) {
        if (verts.isEmpty() || idx.isEmpty())
            return;
        lod.indexCount = GLsizei(idx.size());
        gl.GenVertexArrays(1, &lod.vao);
        gl.GenBuffers(1, &lod.vbo);
        gl.GenBuffers(1, &lod.ebo);
        gl.BindVertexArray(lod.vao);
        gl.BindBuffer(GL_ARRAY_BUFFER, lod.vbo);
        gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(size_t(verts.size()) * sizeof(SkinnedVertex)), verts.constData(), GL_STATIC_DRAW);
        gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, lod.ebo);
        gl.BufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(size_t(idx.size()) * sizeof(uint32_t)), idx.constData(), GL_STATIC_DRAW);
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
    };

    int uploadsThisFrame = 0;
    auto ensureUploaded = [&](OsmArchetype archHandle, const ArchetypeRecord& rec) -> bool {
        if (!st->archetypes.contains(archHandle)) {
            if (uploadsThisFrame >= kMaxUploadsPerFrame)
                return false;
            ++uploadsThisFrame;
            ActorGlBuffer ab;
            ab.boneCount = rec.boneCount;
            ab.poseClipCount = rec.poseClipCount;
            ab.poseFramesPerClip = rec.poseFramesPerClip;
            uploadLodMesh(ab.lods[0], rec.vertices, rec.indices);
            uploadLodMesh(ab.lods[1], rec.midVertices, rec.midIndices);
            uploadLodMesh(ab.lods[2], rec.farVertices, rec.farIndices);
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
            if (!rec.customMaskRgba.isEmpty() && rec.customMaskW && rec.customMaskH) {
                gl.ActiveTexture(GL_TEXTURE1);
                gl.GenTextures(1, &ab.customMaskTex);
                gl.BindTexture(GL_TEXTURE_2D, ab.customMaskTex);
                gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
                gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(rec.customMaskW), GLsizei(rec.customMaskH),
                              0, GL_RGBA, GL_UNSIGNED_BYTE, rec.customMaskRgba.constData());
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                ab.hasCustomMask = true;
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
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                ab.hasHelmetTex = true;
            }
            if (!rec.bareSkinRgba.isEmpty() && rec.bareSkinW && rec.bareSkinH) {
                gl.ActiveTexture(GL_TEXTURE5);
                gl.GenTextures(1, &ab.bareSkinTex);
                gl.BindTexture(GL_TEXTURE_2D, ab.bareSkinTex);
                gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
                gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(rec.bareSkinW), GLsizei(rec.bareSkinH),
                              0, GL_RGBA, GL_UNSIGNED_BYTE, rec.bareSkinRgba.constData());
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                ab.hasBareSkinTex = true;
            }
            if (!rec.wingRgba.isEmpty() && rec.wingW && rec.wingH) {
                gl.ActiveTexture(GL_TEXTURE6);
                gl.GenTextures(1, &ab.wingTex);
                gl.BindTexture(GL_TEXTURE_2D, ab.wingTex);
                gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
                gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(rec.wingW), GLsizei(rec.wingH),
                              0, GL_RGBA, GL_UNSIGNED_BYTE, rec.wingRgba.constData());
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                ab.hasWingTex = true;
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
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            ab.hasCustomAlbedo = true;
        }
        if (!ab.hasCustomMask && !rec.customMaskRgba.isEmpty() && rec.customMaskW && rec.customMaskH) {
            gl.ActiveTexture(GL_TEXTURE1);
            gl.GenTextures(1, &ab.customMaskTex);
            gl.BindTexture(GL_TEXTURE_2D, ab.customMaskTex);
            gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
            gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(rec.customMaskW), GLsizei(rec.customMaskH),
                          0, GL_RGBA, GL_UNSIGNED_BYTE, rec.customMaskRgba.constData());
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            ab.hasCustomMask = true;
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
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            ab.hasHelmetTex = true;
        }
        if (!ab.hasBareSkinTex && !rec.bareSkinRgba.isEmpty() && rec.bareSkinW && rec.bareSkinH) {
            gl.ActiveTexture(GL_TEXTURE5);
            gl.GenTextures(1, &ab.bareSkinTex);
            gl.BindTexture(GL_TEXTURE_2D, ab.bareSkinTex);
            gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
            gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(rec.bareSkinW), GLsizei(rec.bareSkinH),
                          0, GL_RGBA, GL_UNSIGNED_BYTE, rec.bareSkinRgba.constData());
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            ab.hasBareSkinTex = true;
        }
        if (!ab.hasWingTex && !rec.wingRgba.isEmpty() && rec.wingW && rec.wingH) {
            gl.ActiveTexture(GL_TEXTURE6);
            gl.GenTextures(1, &ab.wingTex);
            gl.BindTexture(GL_TEXTURE_2D, ab.wingTex);
            gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
            gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(rec.wingW), GLsizei(rec.wingH),
                          0, GL_RGBA, GL_UNSIGNED_BYTE, rec.wingRgba.constData());
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            ab.hasWingTex = true;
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
        return true;
    };

    const uint32_t nLights = lights ? std::min<uint32_t>(lightCount, 16u) : 0u;
    GLfloat lPos[16 * 3] = {}, lDir[16 * 3] = {}, lCol[16 * 3] = {}, lAtt[16 * 4] = {};
    for (uint32_t i = 0; i < nLights; ++i) {
        const CollectedLight& l = lights[i];
        if (lightsEyeRelative) {
            lPos[i * 3 + 0] = l.at[0];
            lPos[i * 3 + 1] = l.at[1];
            lPos[i * 3 + 2] = l.at[2];
        } else {
            lPos[i * 3 + 0] = GLfloat(double(l.at[0]) - eyeD[0]);
            lPos[i * 3 + 1] = GLfloat(double(l.at[1]) - eyeD[1]);
            lPos[i * 3 + 2] = GLfloat(double(l.at[2]) - eyeD[2]);
        }
        lDir[i * 3 + 0] = l.dir[0];
        lDir[i * 3 + 1] = l.dir[1];
        lDir[i * 3 + 2] = l.dir[2];
        lCol[i * 3 + 0] = l.rgb[0];
        lCol[i * 3 + 1] = l.rgb[1];
        lCol[i * 3 + 2] = l.rgb[2];
        lAtt[i * 4 + 0] = l.kL;
        lAtt[i * 4 + 1] = l.kQ;
        lAtt[i * 4 + 2] = l.cosInner;
        lAtt[i * 4 + 3] = l.cosOuter;
    }

    const uint32_t nSuns = (useSceneLights && suns) ? std::min<uint32_t>(sunCount, 3u) : 0u;
    GLfloat sDir[3 * 3] = {}, sCol[3 * 3] = {};
    for (uint32_t i = 0; i < nSuns; ++i) {
        sDir[i * 3 + 0] = suns[i].dirEye[0];
        sDir[i * 3 + 1] = suns[i].dirEye[1];
        sDir[i * 3 + 2] = suns[i].dirEye[2];
        sCol[i * 3 + 0] = suns[i].color[0];
        sCol[i * 3 + 1] = suns[i].color[1];
        sCol[i * 3 + 2] = suns[i].color[2];
    }

    GLint expUbo = 0;
    if (gl.GetIntegeri_v)
        gl.GetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, 8u, &expUbo);
    const int hasExpLight = (expUbo != 0) ? 1 : 0;
    const float expInterior = (isShip || frameKind == OSM_FRAME_BUILDING) ? 1.f : 0.f;
    const float useFogRgb[3] = {
        fogRgb ? fogRgb[0] : ambientRgb[0],
        fogRgb ? fogRgb[1] : ambientRgb[1],
        fogRgb ? fogRgb[2] : ambientRgb[2],
    };
    const float useFogDensity = (fogDensity >= 0.f) ? fogDensity : (isShip ? 0.f : 0.0005f);

    gl.Enable(GL_DEPTH_TEST);
    gl.DepthFunc(GL_LESS);
    gl.DepthMask(GL_TRUE);
    gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.Enable(GL_CULL_FACE);
    gl.CullFace(GL_BACK);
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
    gl.Uniform1i(st->uBareSkinTex, 5);
    gl.Uniform1i(st->uWingTex, 6);
    gl.Uniform3f(st->uAmbient, ambientRgb[0], ambientRgb[1], ambientRgb[2]);
    gl.Uniform1f(st->uSunScale, sunDiffuseScale);
    gl.Uniform1i(st->uUseSceneLights, useSceneLights ? 1 : 0);
    gl.Uniform1i(st->uHasExpLight, hasExpLight);
    gl.Uniform1f(st->uExpInterior, expInterior);
    gl.Uniform1i(st->uSunCount, GLint(nSuns));
    if (nSuns > 0u) {
        gl.Uniform3fv(st->uSunDir, GLsizei(nSuns), sDir);
        gl.Uniform3fv(st->uSunColor, GLsizei(nSuns), sCol);
    }
    gl.Uniform3f(st->uFogColor, useFogRgb[0], useFogRgb[1], useFogRgb[2]);
    gl.Uniform1f(st->uFogDensity, useFogDensity);
    gl.Uniform1i(st->uLightCount, GLint(nLights));
    if (nLights > 0u) {
        gl.Uniform3fv(st->uLightPos, GLsizei(nLights), lPos);
        gl.Uniform3fv(st->uLightDir, GLsizei(nLights), lDir);
        gl.Uniform3fv(st->uLightColor, GLsizei(nLights), lCol);
        gl.Uniform4fv(st->uLightAtten, GLsizei(nLights), lAtt);
    }

    uint32_t drawnCount = 0u;
    for (const auto& entry : grouped) {
        const DrawGroupKey& gk = entry.first;
        const OsmArchetype archHandle = gk.arch;
        const QVector<float>& instFloats = entry.second;
        const GLsizei instCount = GLsizei(instFloats.size() / int(kInstanceTexels * 4u));
        if (instCount <= 0)
            continue;
        const ArchetypeRecord& rec = archCopies[archHandle];
        if (!ensureUploaded(archHandle, rec))
            continue;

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
        const ActorLodGlMesh& lodMesh = (gk.lod < 3u && ab.lods[gk.lod].vao && ab.lods[gk.lod].indexCount > 0)
                                            ? ab.lods[gk.lod]
                                            : ab.lods[0];
        if (!lodMesh.vao || lodMesh.indexCount <= 0)
            continue;

        const GLuint albedoTex = ab.hasCustomAlbedo ? ab.customAlbedoTex : (ot.albedo ? ot.albedo : st->whiteTex);
        const GLuint maskTex = ab.hasCustomMask ? ab.customMaskTex : (ot.mask ? ot.mask : st->zeroMaskTex);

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
        gl.ActiveTexture(GL_TEXTURE5);
        gl.BindTexture(GL_TEXTURE_2D, ab.hasBareSkinTex ? ab.bareSkinTex : st->whiteTex);
        gl.ActiveTexture(GL_TEXTURE6);
        gl.BindTexture(GL_TEXTURE_2D, ab.hasWingTex ? ab.wingTex : st->whiteTex);
        gl.Uniform1i(st->uHasHelmetTex, ab.hasHelmetTex ? 1 : 0);
        gl.Uniform3f(st->uHelmetTint, 1.f, 1.f, 1.f);
        gl.Uniform1i(st->uHasBareSkin, ab.hasBareSkinTex ? (rec.outfit.isArmoredSuit ? 2 : 1) : 0);
        gl.Uniform1i(st->uHasWingTex, ab.hasWingTex ? 1 : 0);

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
        gl.Uniform1f(st->uOutfitUOffset, (rec.isCustomRig || rec.croppedUvCell) ? 0.f : rec.outfit.uOffset);
        gl.Uniform1f(st->uBodyScale, rec.bodyScale);
        gl.Uniform4f(st->uAccentPrimary, accP[0], accP[1], accP[2], accP[3]);
        gl.Uniform4f(st->uAccentSecondary, accS[0], accS[1], accS[2], accS[3]);
        if (rec.isCustomRig && isShip) {
            gl.Uniform1f(st->uFarStart, 1e9f);
            gl.Uniform1f(st->uFarEnd, 1e9f);
        } else if (isShip) {
            gl.Uniform1f(st->uFarStart, 220.f);
            gl.Uniform1f(st->uFarEnd, 280.f);
        } else {
            gl.Uniform1f(st->uFarStart, 1350.f);
            gl.Uniform1f(st->uFarEnd, kWorldDrawFt);
        }

        if (gk.twoSided)
            gl.Disable(GL_CULL_FACE);
        else
            gl.Enable(GL_CULL_FACE);
        gl.FrontFace(rec.isCustomRig ? GL_CCW : GL_CW);
        gl.BindVertexArray(lodMesh.vao);
        gl.DrawElementsInstanced(GL_TRIANGLES, lodMesh.indexCount, GL_UNSIGNED_INT, nullptr, instCount);
        drawnCount += uint32_t(instCount);
    }

    {
        QMutexLocker locked(&m_lock);
        m_drawnLast.insert(fk, drawnCount);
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
            pb << pi.mat4[0] << pi.mat4[4] << pi.mat4[8] << float(double(pi.mat4[12]) - eyeD[0])
               << pi.mat4[1] << pi.mat4[5] << pi.mat4[9] << float(double(pi.mat4[13]) - eyeD[1])
               << pi.mat4[2] << pi.mat4[6] << pi.mat4[10] << float(double(pi.mat4[14]) - eyeD[2])
               << pi.tint[0] << pi.tint[1] << pi.tint[2] << pi.tint[3]
               << pi.light[0] << pi.light[1] << pi.light[2] << pi.light[3];
        }
        gl.UseProgram(st->propProgram);
        gl.FrontFace(GL_CCW);
        gl.UniformMatrix4fv(st->puMv, 1, GL_FALSE, mv);
        gl.UniformMatrix4fv(st->puMvp, 1, GL_FALSE, mvp);
        gl.Uniform1i(st->puInstances, 3);
        gl.Uniform1i(st->puTex, 0);
        gl.Uniform3f(st->puAmbient, ambientRgb[0], ambientRgb[1], ambientRgb[2]);
        gl.Uniform1f(st->puSunScale, sunDiffuseScale);
        gl.Uniform1i(st->puUseSceneLights, useSceneLights ? 1 : 0);
        gl.Uniform1i(st->puHasExpLight, hasExpLight);
        gl.Uniform1f(st->puExpInterior, expInterior);
        gl.Uniform1i(st->puSunCount, GLint(nSuns));
        if (nSuns > 0u) {
            gl.Uniform3fv(st->puSunDir, GLsizei(nSuns), sDir);
            gl.Uniform3fv(st->puSunColor, GLsizei(nSuns), sCol);
        }
        gl.Uniform1i(st->puLightCount, GLint(nLights));
        if (nLights > 0u) {
            gl.Uniform3fv(st->puLightPos, GLsizei(nLights), lPos);
            gl.Uniform3fv(st->puLightDir, GLsizei(nLights), lDir);
            gl.Uniform3fv(st->puLightColor, GLsizei(nLights), lCol);
            gl.Uniform4fv(st->puLightAtten, GLsizei(nLights), lAtt);
        }
        for (const auto& entry : propBatches) {
            const PropKey& pk = entry.first;
            // Enforce strict mod ownership without copying vertex/index vectors on cached frames.
            if (!st->props.contains(pk.mesh)) {
                PartGeomData g;
                if (!parts->copyMeshGeometryForMod(pk.modId, pk.mesh, &g))
                    continue;
                const int vCount = g.positions.size() / 3;
                QVector<float> inter(vCount * 8);
                const bool hasNorm = g.normals.size() >= vCount * 3;
                const bool hasUv = g.uvs.size() >= vCount * 2;
                for (int v = 0; v < vCount; ++v) {
                    inter[v * 8 + 0] = g.positions[v * 3 + 0];
                    inter[v * 8 + 1] = g.positions[v * 3 + 1];
                    inter[v * 8 + 2] = g.positions[v * 3 + 2];
                    inter[v * 8 + 3] = hasNorm ? g.normals[v * 3 + 0] : 0.f;
                    inter[v * 8 + 4] = hasNorm ? g.normals[v * 3 + 1] : 0.f;
                    inter[v * 8 + 5] = hasNorm ? g.normals[v * 3 + 2] : 1.f;
                    inter[v * 8 + 6] = hasUv ? g.uvs[v * 2 + 0] : 0.f;
                    inter[v * 8 + 7] = hasUv ? g.uvs[v * 2 + 1] : 0.f;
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
                const GLsizei pStride = GLsizei(8 * sizeof(float));
                gl.EnableVertexAttribArray(0);
                gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, pStride, nullptr);
                gl.EnableVertexAttribArray(1);
                gl.VertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, pStride, reinterpret_cast<const void*>(3 * sizeof(float)));
                gl.EnableVertexAttribArray(2);
                gl.VertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, pStride, reinterpret_cast<const void*>(6 * sizeof(float)));

                QByteArray texRgba;
                uint32_t tw = 0u, th = 0u;
                if (parts->copyMeshTextureForMod(pk.modId, pk.mesh, &texRgba, &tw, &th, &pb.emissive, &pb.doubleSided)) {
                    const QByteArray flipped = bottomRowFirstRgba(texRgba, tw, th);
                    if (!flipped.isEmpty()) {
                        gl.ActiveTexture(GL_TEXTURE0);
                        gl.GenTextures(1, &pb.tex);
                        gl.BindTexture(GL_TEXTURE_2D, pb.tex);
                        gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
                        gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(tw), GLsizei(th), 0, GL_RGBA, GL_UNSIGNED_BYTE, flipped.constData());
                        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                        pb.hasTex = true;
                    }
                }
                st->props.insert(pk.mesh, pb);
            } else if (!parts->meshOwnedByMod(pk.modId, pk.mesh)) {
                continue;
            }
            const PropGlBuffer& pb = st->props[pk.mesh];
            const QVector<float>& pFloats = entry.second;
            const GLsizei pCount = GLsizei(pFloats.size() / int(kPropInstanceTexels * 4u));
            if (pCount <= 0)
                continue;
            if (pb.doubleSided)
                gl.Disable(GL_CULL_FACE);
            else
                gl.Enable(GL_CULL_FACE);
            gl.ActiveTexture(GL_TEXTURE0);
            gl.BindTexture(GL_TEXTURE_2D, pb.hasTex ? pb.tex : st->whiteTex);
            gl.Uniform1i(st->puHasTex, pb.hasTex ? 1 : 0);
            gl.Uniform1f(st->puEmissive, pb.emissive);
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

void Actors::renderShip(OsmShip ship, const void* shipPtr, const double* model, const double* projection,
                        const CollectedLight* lights, uint32_t lightCount)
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
        m_frameEyes.insert(packFrameKey(OSM_FRAME_SHIP, uint32_t(ship)), {eyeLocal[0], eyeLocal[1], eyeLocal[2]});
    }
    renderFrameBatch(OSM_FRAME_SHIP, uint32_t(ship), true, model, projection, eyeLocal, ambient, 0.45f, lights, lightCount, false, false);
}

void Actors::renderWorld(const void* worldAtom, const double* projection)
{
    if (!projection)
        return;
    struct WorldBatchTarget
    {
        uint32_t frameKind = 0;
        uint32_t frameHandle = 0;
        double model[16] = {};
        float eye[3] = {};
    };
    QVector<WorldBatchTarget> targets;
    bool useSun = false;
    bool useLight = false;
    float sunlight = 1.f;
    bool hasWorldSunlight = false;
    bool hasWorldAtmosphere = false;
    float sceneAmbientRgb[3] = {};
    float sceneFogRgb[3] = {};
    float sceneFogDensity = -1.f;
    SceneLights sceneLights;
    {
        QMutexLocker locked(&m_lock);
        if (m_hasExplicitPass && m_renderPass != kRenderPassNear)
            return;
        useSun = m_hasSunShadows;
        useLight = m_hasLightShadows;
        sunlight = m_worldSunlight;
        hasWorldSunlight = m_hasWorldSunlight;
        hasWorldAtmosphere = m_hasWorldAtmosphere;
        if (hasWorldAtmosphere) {
            std::memcpy(sceneAmbientRgb, m_worldAmbientRgb, sizeof sceneAmbientRgb);
            std::memcpy(sceneFogRgb, m_worldFogRgb, sizeof sceneFogRgb);
            sceneFogDensity = m_worldFogDensity;
        }
        sceneLights = m_sceneLights;

        double worldModel[16] = {
            1.0, 0.0, 0.0, 0.0,
            0.0, 1.0, 0.0, 0.0,
            0.0, 0.0, 1.0, 0.0,
            0.0, 0.0, 0.0, 1.0,
        };
        const bool hasWorldModel = resolveAtomModelMatrixLocked(worldAtom, worldModel);
        float worldEye[3] = {0.f, 0.f, 0.f};
        eyeFromModelCol(worldModel, worldEye);
        std::memcpy(m_lastWorldEye, worldEye, sizeof worldEye);
        m_hasWorldEye = true;
        m_frameEyes.insert(packFrameKey(OSM_FRAME_WORLD, 0u), {worldEye[0], worldEye[1], worldEye[2]});

        for (auto it = m_queues.cbegin(); it != m_queues.cend(); ++it) {
            const uint32_t fk = uint32_t(it.key() >> 32);
            const uint32_t fh = uint32_t(it.key() & 0xffffffffu);
            if (fk == OSM_FRAME_WORLD) {
                if (!hasWorldModel && worldAtom && m_matrixLookup && m_frameMatrices)
                    continue;
                WorldBatchTarget t;
                t.frameKind = fk;
                t.frameHandle = fh;
                std::memcpy(t.model, worldModel, sizeof worldModel);
                std::memcpy(t.eye, worldEye, sizeof worldEye);
                targets.append(t);
            } else if (fk == OSM_FRAME_BUILDING) {
                const uint32_t atomId = m_frameAtoms.value(it.key(), 0u);
                double bdModel[16] = {};
                if (!resolveAtomIdModelMatrixLocked(atomId, m_frameMatrices, bdModel))
                    continue;
                WorldBatchTarget t;
                t.frameKind = fk;
                t.frameHandle = fh;
                std::memcpy(t.model, bdModel, sizeof bdModel);
                eyeFromModelCol(bdModel, t.eye);
                m_frameEyes.insert(it.key(), {t.eye[0], t.eye[1], t.eye[2]});
                targets.append(t);
            }
        }
    }
    if (targets.isEmpty())
        return;

    const float worldAmbient[3] = {
        0.08f + (0.42f - 0.08f) * sunlight,
        0.10f + (0.44f - 0.10f) * sunlight,
        0.14f + (0.48f - 0.14f) * sunlight,
    };
    const float worldSunDiff = 0.08f + 0.37f * sunlight;
    const float buildingAmbient[3] = {0.34f, 0.35f, 0.38f};

    auto mulRt = [](const double m[16], const float v[3], float out[3]) {
        out[0] = float(m[0] * double(v[0]) + m[1] * double(v[1]) + m[2] * double(v[2]));
        out[1] = float(m[4] * double(v[0]) + m[5] * double(v[1]) + m[6] * double(v[2]));
        out[2] = float(m[8] * double(v[0]) + m[9] * double(v[1]) + m[10] * double(v[2]));
    };
    auto norm3 = [](float v[3], float fx, float fy, float fz) {
        const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (l > 1e-6f && std::isfinite(l)) {
            v[0] /= l; v[1] /= l; v[2] /= l;
        } else {
            v[0] = fx; v[1] = fy; v[2] = fz;
        }
    };

    for (const WorldBatchTarget& t : qAsConst(targets)) {
        const bool isBuilding = (t.frameKind == OSM_FRAME_BUILDING);
        if (sceneLights.valid) {
            SceneSun localSuns[3];
            // Buildings disable outdoor suns indoors (OpenShoresMain dabd.cpp:13795-13846, 39962).
            // Outdoors, DaSolarSystem::SetupLights does not horizon-occlude single suns, so modulate by
            // WorldNav's SceneRenderParameters sunlight when available (planet night side / ring shadow squares).
            const uint32_t sCount = isBuilding ? 0u : std::min<uint32_t>(sceneLights.sunCount, 3u);
            const float sunOcclude = hasWorldSunlight ? std::clamp(sunlight, 0.f, 1.f) : 1.f;
            for (uint32_t i = 0u; i < sCount; ++i) {
                mulRt(t.model, sceneLights.suns[i].dirEye, localSuns[i].dirEye);
                norm3(localSuns[i].dirEye, 0.f, 0.f, 1.f);
                for (int c = 0; c < 3; ++c)
                    localSuns[i].color[c] = std::isfinite(sceneLights.suns[i].color[c])
                                                ? std::clamp(sceneLights.suns[i].color[c], 0.f, 4.f) * sunOcclude
                                                : 0.f;
            }
            CollectedLight localLights[8];
            const uint32_t lCount = std::min<uint32_t>(sceneLights.lightCount, 8u);
            for (uint32_t i = 0u; i < lCount; ++i) {
                const SceneLight& sl = sceneLights.lights[i];
                // t.model maps P_local -> P_eye = R * (P_local - eye), so R^T * posEye == posLocal - eye exactly.
                mulRt(t.model, sl.posEye, localLights[i].at);
                mulRt(t.model, sl.dirEye, localLights[i].dir);
                norm3(localLights[i].dir, 0.f, 1.f, 0.f);
                for (int c = 0; c < 3; ++c)
                    localLights[i].rgb[c] = std::isfinite(sl.color[c]) ? std::clamp(sl.color[c], 0.f, 4.f) : 0.f;
                localLights[i].kL = std::isfinite(sl.kL) && sl.kL >= 0.f ? sl.kL : 0.f;
                localLights[i].kQ = std::isfinite(sl.kQ) && sl.kQ >= 0.f ? sl.kQ : 0.f;
                localLights[i].cosInner = std::isfinite(sl.cosInner) ? sl.cosInner : -2.f;
                localLights[i].cosOuter = std::isfinite(sl.cosOuter) ? sl.cosOuter : -2.f;
            }
            // DaAtom::SetRenderLights receives deep-space StarLight() (0.03..0.25); prefer real
            // DaWorld::SceneRenderParameters ambient (starLight + sunLight/2 + city sodium) when live,
            // falling back to worldAmbient when only scalar sunlight is set.
            const float rawAmb = std::isfinite(sceneLights.ambient) ? std::clamp(sceneLights.ambient, 0.02f, 1.f) : 0.1f;
            const float scAmbient[3] = {
                hasWorldAtmosphere ? std::max(rawAmb, sceneAmbientRgb[0])
                                   : (hasWorldSunlight ? std::max(rawAmb, worldAmbient[0]) : rawAmb),
                hasWorldAtmosphere ? std::max(rawAmb, sceneAmbientRgb[1])
                                   : (hasWorldSunlight ? std::max(rawAmb, worldAmbient[1]) : rawAmb),
                hasWorldAtmosphere ? std::max(rawAmb, sceneAmbientRgb[2])
                                   : (hasWorldSunlight ? std::max(rawAmb, worldAmbient[2]) : rawAmb),
            };
            renderFrameBatch(t.frameKind, t.frameHandle, false, t.model, projection, t.eye,
                             isBuilding ? buildingAmbient : scAmbient,
                             0.f,
                             localLights, lCount, useSun, useLight,
                             localSuns, sCount, true, true,
                             hasWorldAtmosphere ? sceneFogRgb : nullptr,
                             hasWorldAtmosphere ? sceneFogDensity : -1.f);
        } else {
            const float fallbackAmb[3] = {
                hasWorldAtmosphere ? sceneAmbientRgb[0] : worldAmbient[0],
                hasWorldAtmosphere ? sceneAmbientRgb[1] : worldAmbient[1],
                hasWorldAtmosphere ? sceneAmbientRgb[2] : worldAmbient[2],
            };
            renderFrameBatch(t.frameKind, t.frameHandle, false, t.model, projection, t.eye,
                             isBuilding ? buildingAmbient : fallbackAmb,
                             isBuilding ? 0.35f : worldSunDiff,
                             nullptr, 0u, useSun, useLight,
                             nullptr, 0u, false, false,
                             hasWorldAtmosphere ? sceneFogRgb : nullptr,
                             hasWorldAtmosphere ? sceneFogDensity : -1.f);
        }
    }
}

void Actors::renderShadowDepth(const void* worldAtom, const void* passData, const void* matrices)
{
    if (!passData)
        return;
    // OpenShoresMain graphics/ausunshadow.h:252-260: m_Fit (ptr), m_Cascade (int), m_Family (int), m_Variant (int).
    // Only draw during SSF_Plants (3) non-Low passes; Terrain (1) is cached and must never include actors.
    struct ShadowPassHead
    {
        const double* fitEyeToClip;
        int cascade;
        int family;
        int variant;
    };
    ShadowPassHead pass = {};
    std::memcpy(&pass, passData, sizeof pass);
    if (!pass.fitEyeToClip || pass.family != 3 || pass.variant == 4)
        return;
    double eyeToClip[16];
    std::memcpy(eyeToClip, pass.fitEyeToClip, sizeof eyeToClip);
    if (!isFinite16d(eyeToClip))
        return;

    const uint64_t cascadeKey = uint64_t(reinterpret_cast<uintptr_t>(passData));
    struct ShadowBatch
    {
        OsmArchetype arch = 0;
        uint8_t lod = 0;
        bool twoSided = false;
        float mvp[16] = {};
        QVector<float> instFloats;
    };
    QVector<ShadowBatch> batches;
    QHash<OsmArchetype, ArchetypeRecord> archCopies;
    {
        QMutexLocker locked(&m_lock);
        const void* mats = matrices ? matrices : m_frameMatrices;
        if (!mats || !m_matrixLookup)
            return;
        double worldModel[16] = {};
        bool hasWorldModel = false;
        if (worldAtom && m_atomIdOffset) {
            uint32_t worldAtomId = 0u;
            std::memcpy(&worldAtomId, static_cast<const char*>(worldAtom) + m_atomIdOffset, 4u);
            hasWorldModel = resolveAtomIdModelMatrixLocked(worldAtomId, mats, worldModel);
        }
        const QSet<uint64_t>& alreadyClaimed = m_shadowCascadeKeys[cascadeKey];
        for (auto qit = m_queues.cbegin(); qit != m_queues.cend(); ++qit) {
            const uint32_t fk = uint32_t(qit.key() >> 32);
            if (fk != OSM_FRAME_WORLD && fk != OSM_FRAME_BUILDING)
                continue;
            double frameModel[16] = {};
            if (fk == OSM_FRAME_WORLD) {
                if (!hasWorldModel)
                    continue;
                std::memcpy(frameModel, worldModel, sizeof frameModel);
            } else {
                const uint32_t atomId = m_frameAtoms.value(qit.key(), 0u);
                if (!resolveAtomIdModelMatrixLocked(atomId, mats, frameModel))
                    continue;
            }
            double eyeD[3];
            eyeFromModelColD(frameModel, eyeD);
            double modelShifted[16];
            shiftModelToEye(frameModel, eyeD, modelShifted);
            float mvp[16];
            mulColMajor4(eyeToClip, modelShifted, mvp);

            struct SKey
            {
                OsmArchetype a;
                uint8_t lod;
                bool ts;
                bool operator==(const SKey& o) const { return a == o.a && lod == o.lod && ts == o.ts; }
            };
            auto sHash = [](const SKey& k) -> size_t {
                return (size_t(k.a) * 2654435761u) ^ (size_t(k.lod) << 1) ^ size_t(k.ts ? 1u : 0u);
            };
            std::unordered_map<SKey, QVector<float>, decltype(sHash)> frameGrouped(8, sHash);

            for (const QueuedActor& qa : qit.value()) {
                if ((qa.inst.flags & OSM_ACTOR_CAST_SHADOW) == 0u)
                    continue;
                const double rx = double(qa.inst.xform[3]) - eyeD[0];
                const double ry = double(qa.inst.xform[7]) - eyeD[1];
                const double rz = double(qa.inst.xform[11]) - eyeD[2];
                const float dist = float(std::sqrt(rx * rx + ry * ry + rz * rz));
                if (classifyLod(dist, false) != LodBucket::Near)
                    continue;
                const auto ait = m_archetypes.constFind(qa.inst.archetype);
                if (ait == m_archetypes.constEnd() || ait->readyState != 1u)
                    continue;
                const bool twoSided = (qa.inst.flags & OSM_ACTOR_TWO_SIDED) != 0u;
                uint8_t shadowLod = 0u;
                if (!ait->isCustomRig) {
                    if (dist < 45.f) {
                        if (!ait->midIndices.isEmpty())
                            shadowLod = 1u;
                    } else {
                        if (!ait->farIndices.isEmpty())
                            shadowLod = 2u;
                        else if (!ait->midIndices.isEmpty())
                            shadowLod = 1u;
                    }
                }
                const SKey sk{qa.inst.archetype, shadowLod, twoSided};
                if (alreadyClaimed.contains(ait->familyVariantKey) && frameGrouped.find(sk) == frameGrouped.end())
                    continue;
                const uint32_t rowA = resolveClipRowLocked(ait.value(), qa.inst.clip_a);
                const uint32_t rowB = resolveClipRowLocked(ait.value(), qa.inst.clip_b);
                const float phaseA = phaseForRow(ait.value(), rowA, qa.inst.phase_a);
                const float phaseB = phaseForRow(ait.value(), rowB, qa.inst.phase_b);
                QVector<float>& buf = frameGrouped[sk];
                buf << qa.inst.xform[0] << qa.inst.xform[1] << qa.inst.xform[2] << float(rx)
                    << qa.inst.xform[4] << qa.inst.xform[5] << qa.inst.xform[6] << float(ry)
                    << qa.inst.xform[8] << qa.inst.xform[9] << qa.inst.xform[10] << float(rz)
                    << float(rowA) << float(rowB) << phaseA << phaseB
                    << qa.inst.blend << 0.f << 0.f << float(qa.inst.flags)
                    << 1.f << 1.f << 1.f << 1.f
                    << 0.f << 0.f << 0.f << 0.f;
                if (!archCopies.contains(qa.inst.archetype))
                    archCopies.insert(qa.inst.archetype, ait.value());
            }
            for (auto& kv : frameGrouped) {
                ShadowBatch sb;
                sb.arch = kv.first.a;
                sb.lod = kv.first.lod;
                sb.twoSided = kv.first.ts;
                std::memcpy(sb.mvp, mvp, sizeof mvp);
                sb.instFloats = std::move(kv.second);
                batches.append(std::move(sb));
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
    drainPendingGl(this, st, freeArch, freeOutfits);

    if (batches.isEmpty())
        return;

    gl.Enable(GL_DEPTH_TEST);
    gl.DepthFunc(GL_LESS);
    gl.DepthMask(GL_TRUE);
    gl.ColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    gl.CullFace(GL_BACK);
    gl.UseProgram(st->shadowProgram);
    gl.Uniform1i(st->suPoseTex, 2);
    gl.Uniform1i(st->suInstances, 3);

    QSet<uint64_t> claimedThisCall;
    for (const ShadowBatch& sb : qAsConst(batches)) {
        const OsmArchetype archHandle = sb.arch;
        const ArchetypeRecord& rec = archCopies[archHandle];
        const GLsizei instCount = GLsizei(sb.instFloats.size() / int(kInstanceTexels * 4u));
        if (instCount <= 0)
            continue;
        auto abit = st->archetypes.find(archHandle);
        if (abit == st->archetypes.end())
            continue;
        ActorGlBuffer& ab = abit.value();
        const ActorLodGlMesh& lodMesh = (sb.lod < 3u && ab.lods[sb.lod].vao && ab.lods[sb.lod].indexCount > 0)
                                            ? ab.lods[sb.lod]
                                            : ab.lods[0];
        if (!lodMesh.vao || lodMesh.indexCount <= 0)
            continue;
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
        if (!claimedThisCall.contains(rec.familyVariantKey)) {
            if (!shadowKeyClaim(cascadeKey, rec.familyVariantKey))
                continue;
            claimedThisCall.insert(rec.familyVariantKey);
        }

        if (sb.twoSided)
            gl.Disable(GL_CULL_FACE);
        else
            gl.Enable(GL_CULL_FACE);
        gl.FrontFace(rec.isCustomRig ? GL_CCW : GL_CW);
        gl.UniformMatrix4fv(st->suMvp, 1, GL_FALSE, sb.mvp);
        gl.BindBuffer(GL_TEXTURE_BUFFER, st->instBuffer);
        gl.BufferData(GL_TEXTURE_BUFFER, GLsizeiptr(size_t(sb.instFloats.size()) * sizeof(float)), sb.instFloats.constData(), GL_STREAM_DRAW);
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
        gl.BindVertexArray(lodMesh.vao);
        gl.DrawElementsInstanced(GL_TRIANGLES, lodMesh.indexCount, GL_UNSIGNED_INT, nullptr, instCount);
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

bool Actors::resolveBuildingModelMatrixForTest(uint32_t frameHandle, double outModel[16]) const
{
    if (!outModel)
        return false;
    QMutexLocker locked(&m_lock);
    const uint32_t atomId = m_frameAtoms.value(packFrameKey(OSM_FRAME_BUILDING, frameHandle), 0u);
    return resolveAtomIdModelMatrixLocked(atomId, m_frameMatrices, outModel);
}

void Actors::setBodyPiecesForTest(std::function<bool(const QString&, Mesh3dsData*)> loader)
{
    QMutexLocker locked(&m_lock);
    m_testBodyPieces = std::move(loader);
}

void Actors::setGameTexDirForTest(const QString& dir)
{
    QMutexLocker locked(&m_lock);
    m_testGameTexDir = dir;
}

void Actors::setAsyncBuildForTest(bool enabled)
{
    QMutexLocker locked(&m_lock);
    m_forceAsyncBuild = enabled;
}

void Actors::waitForBuildsForTest()
{
    QMutexLocker lk(&m_jobMutex);
    while (!m_jobs.empty() || m_activeJobs != 0)
        m_jobDoneCv.wait(&m_jobMutex);
}

bool Actors::archetypeMeshCountsForTest(const QString& modId, OsmArchetype arch, uint32_t* nearTris,
                                        uint32_t* midTris, uint32_t* farTris,
                                        uint32_t* albedoW, uint32_t* albedoH) const
{
    if (modId.isEmpty() || !arch)
        return false;
    QMutexLocker locked(&m_lock);
    const auto it = m_archetypes.constFind(arch);
    if (it == m_archetypes.constEnd() || it->modId != modId)
        return false;
    if (nearTris) *nearTris = uint32_t(it->indices.size() / 3);
    if (midTris) *midTris = uint32_t(it->midIndices.size() / 3);
    if (farTris) *farTris = uint32_t(it->farIndices.size() / 3);
    if (albedoW) *albedoW = it->customAlbedoW;
    if (albedoH) *albedoH = it->customAlbedoH;
    return true;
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

uint32_t Actors::occlusionQueryTargetForGlVersion(int major, int minor)
{
    if (major > 3 || (major == 3 && minor >= 3))
        return uint32_t(GL_ANY_SAMPLES_PASSED);
    return uint32_t(GL_SAMPLES_PASSED);
}

} // namespace draw
