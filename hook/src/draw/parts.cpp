// SPDX-License-Identifier: MIT
#include "parts.h"
#include "lights.h"

#include <QMutexLocker>
#include <QOpenGLContext>
#include <QSurfaceFormat>
#include <qopengl.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>

#ifndef GL_VERTEX_ARRAY_BINDING
#define GL_VERTEX_ARRAY_BINDING 0x85B5
#endif
#ifndef GL_ELEMENT_ARRAY_BUFFER_BINDING
#define GL_ELEMENT_ARRAY_BUFFER_BINDING 0x8895
#endif

namespace draw {

namespace {

#define OSM_PM_GL_PROCS(F) \
    F(void, ActiveTexture, (GLenum)) \
    F(void, AttachShader, (GLuint, GLuint)) \
    F(void, BindAttribLocation, (GLuint, GLuint, const char*)) \
    F(void, BindBuffer, (GLenum, GLuint)) \
    F(void, BindTexture, (GLenum, GLuint)) \
    F(void, BindVertexArray, (GLuint)) \
    F(void, BufferData, (GLenum, GLsizeiptr, const void*, GLenum)) \
    F(void, CompileShader, (GLuint)) \
    F(GLuint, CreateProgram, ()) \
    F(GLuint, CreateShader, (GLenum)) \
    F(void, DeleteBuffers, (GLsizei, const GLuint*)) \
    F(void, DeleteProgram, (GLuint)) \
    F(void, DeleteShader, (GLuint)) \
    F(void, DeleteTextures, (GLsizei, const GLuint*)) \
    F(void, DeleteVertexArrays, (GLsizei, const GLuint*)) \
    F(void, DepthMask, (GLboolean)) \
    F(void, Disable, (GLenum)) \
    F(void, DrawElements, (GLenum, GLsizei, GLenum, const void*)) \
    F(void, Enable, (GLenum)) \
    F(void, EnableVertexAttribArray, (GLuint)) \
    F(void, FrontFace, (GLenum)) \
    F(void, GenBuffers, (GLsizei, GLuint*)) \
    F(void, GenTextures, (GLsizei, GLuint*)) \
    F(void, GenVertexArrays, (GLsizei, GLuint*)) \
    F(void, GetBooleanv, (GLenum, GLboolean*)) \
    F(void, GetIntegerv, (GLenum, GLint*)) \
    F(void, GetProgramiv, (GLuint, GLenum, GLint*)) \
    F(void, GetShaderiv, (GLuint, GLenum, GLint*)) \
    F(GLint, GetUniformLocation, (GLuint, const char*)) \
    F(GLboolean, IsEnabled, (GLenum)) \
    F(void, LinkProgram, (GLuint)) \
    F(void, PixelStorei, (GLenum, GLint)) \
    F(void, ShaderSource, (GLuint, GLsizei, const char* const*, const GLint*)) \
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

struct PmGlProcs
{
#define OSM_PM_FIELD(ret, name, args) ret(APIENTRY* name) args = nullptr;
    OSM_PM_GL_PROCS(OSM_PM_FIELD)
#undef OSM_PM_FIELD

    bool resolve(QOpenGLContext* ctx)
    {
        const QSurfaceFormat fmt = ctx->format();
        if (ctx->isOpenGLES() || fmt.version() < qMakePair(3, 2))
            return false;
#define OSM_PM_LOAD(ret, name, args)                                                       \
    name = reinterpret_cast<ret(APIENTRY*) args>(ctx->getProcAddress("gl" #name));         \
    if (!name) return false;
        OSM_PM_GL_PROCS(OSM_PM_LOAD)
#undef OSM_PM_LOAD
        return true;
    }
};

// The rows of an RGBA picture turned over: the top one comes first in `rgba`, and v = 0 is the bottom, as the game uploads its own
// (OpenShoresMain@063e763 src/lib/graphics/augleffects.cpp, AuGLTexture::CreateFromBitmap).
QByteArray bottomRowFirst(const QByteArray& rgba, uint32_t width, uint32_t height)
{
    const int row = int(width) * 4;
    QByteArray out(rgba.size(), Qt::Uninitialized);
    for (int y = 0; y < int(height); ++y)
        std::memcpy(out.data() + y * row, rgba.constData() + (int(height) - 1 - y) * row, size_t(row));
    return out;
}

struct MeshVertex
{
    float pos[3];
    float norm[3];
    float uv[2];
};

struct SubMesh
{
    uint8_t texIndex = 0;
    GLsizei offsetBytes = 0;
    GLsizei indexCount = 0;
    bool usePalette = false;
};

struct MeshGlBuffer
{
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;
    GLuint tex = 0;
    GLsizei indexCount = 0;
    bool hasTex = false;
    QVector<SubMesh> subMeshes;
};

struct PmGlState
{
    QOpenGLContext* context = nullptr;
    PmGlProcs gl;
    GLuint program = 0;
    GLint uPmv = -1, uLocal = -1, uAmbient = -1, uTint = -1, uEmissive = -1, uHasTex = -1, uTex = -1;
    GLint uLightCount = -1, uLightPos = -1, uLightDir = -1, uLightColor = -1, uLightAtten = -1;
    QHash<OsmMesh, MeshGlBuffer> meshes;
};

QHash<const Parts*, std::shared_ptr<PmGlState>>& pmStates()
{
    static QHash<const Parts*, std::shared_ptr<PmGlState>> s;
    return s;
}

const char* const kMeshVS = R"(#version 150
uniform mat4 u_pmv;
uniform mat4 u_local;
in vec3 a_pos;
in vec3 a_norm;
in vec2 a_uv;
out vec3 v_shipPos;
out vec3 v_shipNorm;
out vec2 v_uv;
void main()
{
    vec4 shipPos = u_local * vec4(a_pos, 1.0);
    v_shipPos = shipPos.xyz;
    v_shipNorm = normalize(mat3(u_local) * a_norm);
    v_uv = a_uv;
    gl_Position = u_pmv * shipPos;
}
)";

const char* const kMeshFS = R"(#version 150
uniform vec3 u_ambient;
uniform vec4 u_tint;
uniform float u_emissive;
uniform int u_hasTex;
uniform sampler2D u_tex;
uniform int u_lightCount;
uniform vec3 u_lightPos[16];
uniform vec3 u_lightDir[16];
uniform vec3 u_lightColor[16];
uniform vec4 u_lightAtten[16]; // kL, kQ, cosInner, cosOuter
in vec3 v_shipPos;
in vec3 v_shipNorm;
in vec2 v_uv;
out vec4 o_color;
void main()
{
    vec4 base = u_hasTex != 0 ? texture(u_tex, v_uv) : vec4(1.0);
    base *= u_tint;
    if (base.a <= 0.01)
        discard;
    vec3 n = normalize(v_shipNorm);
    vec3 lit = u_ambient + vec3(u_emissive);
    for (int i = 0; i < 16; ++i) {
        if (i >= u_lightCount)
            break;
        vec3 toLight = u_lightPos[i] - v_shipPos;
        float dist = length(toLight);
        if (dist < 1e-4)
            continue;
        vec3 lDir = toLight / dist;
        float ndl = max(dot(n, lDir), 0.0);
        if (ndl <= 0.0)
            continue;
        vec4 att = u_lightAtten[i];
        float denom = max(att.x * dist + att.y * dist * dist, 1e-4);
        float falloff = 1.0 / denom;
        if (att.w > -1.0) {
            float cosAng = dot(-lDir, normalize(u_lightDir[i]));
            float edge = max(att.z - att.w, 1e-4);
            falloff *= clamp((cosAng - att.w) / edge, 0.0, 1.0);
        }
        lit += u_lightColor[i] * (ndl * falloff);
    }
    o_color = vec4(base.rgb * lit, base.a);
}
)";

GLuint compilePmShader(const PmGlProcs& gl, GLenum type, const char* src)
{
    const GLuint sh = gl.CreateShader(type);
    if (!sh) return 0;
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

void destroyMeshGl(const PmGlProcs& gl, MeshGlBuffer& mb)
{
    if (mb.tex) gl.DeleteTextures(1, &mb.tex);
    if (mb.ebo) gl.DeleteBuffers(1, &mb.ebo);
    if (mb.vbo) gl.DeleteBuffers(1, &mb.vbo);
    if (mb.vao) gl.DeleteVertexArrays(1, &mb.vao);
    mb = {};
}

void destroyPmState(PmGlState* st)
{
    if (!st) return;
    if (st->context && QOpenGLContext::currentContext() == st->context) {
        for (MeshGlBuffer& mb : st->meshes)
            destroyMeshGl(st->gl, mb);
        if (st->program) st->gl.DeleteProgram(st->program);
    }
    st->meshes.clear();
    st->program = 0;
}

PmGlState* ensurePmState(const Parts* self, QOpenGLContext* ctx)
{
    auto& slot = pmStates()[self];
    if (slot && slot->context == ctx && slot->program)
        return slot.get();
    if (slot)
        destroyPmState(slot.get());
    auto st = std::make_shared<PmGlState>();
    if (!st->gl.resolve(ctx)) {
        slot.reset();
        return nullptr;
    }
    st->context = ctx;
    const GLuint vs = compilePmShader(st->gl, GL_VERTEX_SHADER, kMeshVS);
    const GLuint fs = compilePmShader(st->gl, GL_FRAGMENT_SHADER, kMeshFS);
    if (!vs || !fs) {
        if (vs) st->gl.DeleteShader(vs);
        if (fs) st->gl.DeleteShader(fs);
        slot.reset();
        return nullptr;
    }
    const GLuint prog = st->gl.CreateProgram();
    st->gl.AttachShader(prog, vs);
    st->gl.AttachShader(prog, fs);
    st->gl.BindAttribLocation(prog, 0, "a_pos");
    st->gl.BindAttribLocation(prog, 1, "a_norm");
    st->gl.BindAttribLocation(prog, 2, "a_uv");
    st->gl.LinkProgram(prog);
    st->gl.DeleteShader(vs);
    st->gl.DeleteShader(fs);
    GLint linked = 0;
    st->gl.GetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        st->gl.DeleteProgram(prog);
        slot.reset();
        return nullptr;
    }
    st->program = prog;
    st->uPmv = st->gl.GetUniformLocation(prog, "u_pmv");
    st->uLocal = st->gl.GetUniformLocation(prog, "u_local");
    st->uAmbient = st->gl.GetUniformLocation(prog, "u_ambient");
    st->uTint = st->gl.GetUniformLocation(prog, "u_tint");
    st->uEmissive = st->gl.GetUniformLocation(prog, "u_emissive");
    st->uHasTex = st->gl.GetUniformLocation(prog, "u_hasTex");
    st->uTex = st->gl.GetUniformLocation(prog, "u_tex");
    st->uLightCount = st->gl.GetUniformLocation(prog, "u_lightCount");
    st->uLightPos = st->gl.GetUniformLocation(prog, "u_lightPos");
    st->uLightDir = st->gl.GetUniformLocation(prog, "u_lightDir");
    st->uLightColor = st->gl.GetUniformLocation(prog, "u_lightColor");
    st->uLightAtten = st->gl.GetUniformLocation(prog, "u_lightAtten");
    PmGlState* raw = st.get();
    slot = std::move(st);
    return raw;
}

void dropMeshGlBuffer(const Parts* self, OsmMesh mesh)
{
    auto it = pmStates().find(self);
    if (it == pmStates().end() || !it.value())
        return;
    PmGlState* st = it.value().get();
    auto mit = st->meshes.find(mesh);
    if (mit == st->meshes.end())
        return;
    if (st->context && QOpenGLContext::currentContext() == st->context)
        destroyMeshGl(st->gl, mit.value());
    st->meshes.erase(mit);
}

} // namespace

Parts::~Parts()
{
    auto it = pmStates().find(this);
    if (it != pmStates().end()) {
        destroyPmState(it.value().get());
        pmStates().erase(it);
    }
}

bool Parts::isAnimatablePartType(uint32_t partType)
{
    // Wave 2 scope: hull and generic Part_Mesh only.
    return partType == kPartTypeMesh || partType == kPartTypeHull;
}

bool Parts::parseOsmm(const QByteArray& bytes, OsmmData* out, QString* why)
{
    auto fail = [why](const QString& msg) {
        if (why)
            *why = msg;
        return false;
    };
    if (!out)
        return fail(QStringLiteral("null output"));
    *out = {};
    if (bytes.size() < 16)
        return fail(QStringLiteral("truncated header"));
    if (uint64_t(bytes.size()) > uint64_t(kMaxOsmmFileBytes))
        return fail(QStringLiteral("file exceeds 4 MiB cap"));

    const char* raw = bytes.constData();
    const uint64_t totalLen = uint64_t(bytes.size());
    if (std::memcmp(raw, "OSMM", 4) != 0)
        return fail(QStringLiteral("bad magic"));

    auto readU32 = [raw](uint64_t off) -> uint32_t {
        uint32_t v = 0;
        std::memcpy(&v, raw + off, sizeof v);
        return v;
    };
    auto readI16 = [raw](uint64_t off) -> int16_t {
        int16_t v = 0;
        std::memcpy(&v, raw + off, sizeof v);
        return v;
    };
    auto readF32 = [raw](uint64_t off) -> float {
        float v = 0.f;
        std::memcpy(&v, raw + off, sizeof v);
        return v;
    };

    const uint32_t version = readU32(4);
    if (version != 1u && version != 2u)
        return fail(QStringLiteral("unsupported osmm version"));

    const uint32_t vertCount = readU32(8);
    const uint32_t idxCount = readU32(12);
    if (vertCount == 0u || idxCount < 3u || (idxCount % 3u) != 0u)
        return fail(QStringLiteral("invalid vertex or index count"));
    const uint32_t triCount = idxCount / 3u;
    if (version == 2u && triCount > kMaxOsmmRigTriangles)
        return fail(QStringLiteral("skeletal rig exceeds 50000 triangles"));
    if (version == 1u && triCount > kMaxTrianglesPerPack)
        return fail(QStringLiteral("mesh exceeds triangle cap"));

    uint64_t offset = 16ull;
    uint32_t jointCount = 0u;
    uint32_t clipCount = 0u;
    if (version == 2u) {
        if (totalLen < 24ull)
            return fail(QStringLiteral("truncated v2 header"));
        jointCount = readU32(16);
        clipCount = readU32(20);
        if (jointCount == 0u || jointCount > kMaxOsmmJoints)
            return fail(QStringLiteral("invalid joint count"));
        if (clipCount > 256u)
            return fail(QStringLiteral("too many clips"));
        offset = 24ull;
    }

    auto hasBytes = [totalLen](uint64_t off, uint64_t need) -> bool {
        return off <= totalLen && need <= totalLen - off;
    };

    const uint64_t posBytes = uint64_t(vertCount) * 3ull * sizeof(float);
    const uint64_t normBytes = uint64_t(vertCount) * 3ull * sizeof(float);
    const uint64_t uvBytes = uint64_t(vertCount) * 2ull * sizeof(float);
    const uint64_t idxBytes = uint64_t(idxCount) * sizeof(uint32_t);
    if (!hasBytes(offset, posBytes))
        return fail(QStringLiteral("truncated positions"));
    out->positions.resize(int(vertCount * 3u));
    std::memcpy(out->positions.data(), raw + offset, size_t(posBytes));
    offset += posBytes;
    for (float f : qAsConst(out->positions)) {
        if (!std::isfinite(f))
            return fail(QStringLiteral("non-finite position"));
    }

    if (!hasBytes(offset, normBytes))
        return fail(QStringLiteral("truncated normals"));
    out->normals.resize(int(vertCount * 3u));
    std::memcpy(out->normals.data(), raw + offset, size_t(normBytes));
    offset += normBytes;
    for (float f : qAsConst(out->normals)) {
        if (!std::isfinite(f))
            return fail(QStringLiteral("non-finite normal"));
    }

    if (!hasBytes(offset, uvBytes))
        return fail(QStringLiteral("truncated uvs"));
    out->uvs.resize(int(vertCount * 2u));
    std::memcpy(out->uvs.data(), raw + offset, size_t(uvBytes));
    offset += uvBytes;
    for (float f : qAsConst(out->uvs)) {
        if (!std::isfinite(f))
            return fail(QStringLiteral("non-finite uv"));
    }

    if (!hasBytes(offset, idxBytes))
        return fail(QStringLiteral("truncated indices"));
    out->indices.resize(int(idxCount));
    std::memcpy(out->indices.data(), raw + offset, size_t(idxBytes));
    offset += idxBytes;
    for (uint32_t idx : qAsConst(out->indices)) {
        if (idx >= vertCount)
            return fail(QStringLiteral("index out of range"));
    }

    if (version == 2u) {
        const uint64_t boneBytes = uint64_t(vertCount) * 4ull;
        if (!hasBytes(offset, boneBytes))
            return fail(QStringLiteral("truncated bone indices"));
        out->boneIdx.resize(int(boneBytes));
        std::memcpy(out->boneIdx.data(), raw + offset, size_t(boneBytes));
        offset += boneBytes;

        if (!hasBytes(offset, boneBytes))
            return fail(QStringLiteral("truncated bone weights"));
        out->boneWt.resize(int(boneBytes));
        std::memcpy(out->boneWt.data(), raw + offset, size_t(boneBytes));
        offset += boneBytes;

        for (uint32_t v = 0u; v < vertCount; ++v) {
            const uint32_t base = v * 4u;
            uint32_t sum = 0u;
            for (uint32_t k = 0u; k < 4u; ++k) {
                if (out->boneIdx[int(base + k)] >= jointCount)
                    return fail(QStringLiteral("bone index out of range"));
                sum += uint32_t(out->boneWt[int(base + k)]);
            }
            if (sum != 255u)
                return fail(QStringLiteral("bone weights must sum strictly to 255"));
        }

        constexpr uint64_t kJointRecordBytes = 124ull;
        const uint64_t jointTotalBytes = uint64_t(jointCount) * kJointRecordBytes;
        if (!hasBytes(offset, jointTotalBytes))
            return fail(QStringLiteral("truncated joint table"));
        out->joints.reserve(int(jointCount));
        for (uint32_t j = 0u; j < jointCount; ++j) {
            OsmmJoint jt;
            std::memcpy(jt.name, raw + offset, 32);
            jt.name[31] = '\0';
            const int16_t parent = readI16(offset + 32);
            // Enforce strict topological ordering (parent < j or -1) to reject all cycles and forward refs.
            if (parent < -1 || (parent >= 0 && uint32_t(parent) >= j))
                return fail(QStringLiteral("invalid or cyclic joint parent"));
            jt.parentIndex = parent;
            uint64_t fOff = offset + 36;
            for (int k = 0; k < 12; ++k, fOff += 4) {
                jt.invBind[k] = readF32(fOff);
                if (!std::isfinite(jt.invBind[k]))
                    return fail(QStringLiteral("non-finite inv_bind"));
            }
            for (int k = 0; k < 3; ++k, fOff += 4) {
                jt.restPos[k] = readF32(fOff);
                if (!std::isfinite(jt.restPos[k]))
                    return fail(QStringLiteral("non-finite rest_pos"));
            }
            for (int k = 0; k < 4; ++k, fOff += 4) {
                jt.restRot[k] = readF32(fOff);
                if (!std::isfinite(jt.restRot[k]))
                    return fail(QStringLiteral("non-finite rest_rot"));
            }
            for (int k = 0; k < 3; ++k, fOff += 4) {
                jt.restScale[k] = readF32(fOff);
                if (!std::isfinite(jt.restScale[k]))
                    return fail(QStringLiteral("non-finite rest_scale"));
            }
            offset += kJointRecordBytes;
            out->joints.append(jt);
        }

        for (uint32_t c = 0u; c < clipCount; ++c) {
            const uint64_t start = offset;
            while (offset < totalLen && raw[offset] != '\0')
                ++offset;
            if (offset >= totalLen)
                return fail(QStringLiteral("truncated clip names"));
            out->clipNames.append(QString::fromUtf8(raw + start, int(offset - start)));
            ++offset;
        }
    }

    if (offset != totalLen)
        return fail(QStringLiteral("trailing bytes after osmm payload"));

    out->version = version;
    out->vertexCount = vertCount;
    out->indexCount = idxCount;
    out->jointCount = jointCount;
    if (why)
        why->clear();
    return true;
}

void Parts::registerShipParts(OsmShip ship, const QVector<OsmTaggedPart>& parts)
{
    if (!ship)
        return;
    QMutexLocker locked(&m_lock);
    m_shipParts.insert(ship, parts);
    QHash<uint16_t, uint32_t> types;
    for (const OsmTaggedPart& p : parts)
        types.insert(uint16_t(p.part), p.part_type);
    m_partTypes.insert(ship, std::move(types));
}

void Parts::registerPartGeometries(OsmShip ship, const QHash<uint16_t, PartGeomData>& geoms)
{
    if (!ship)
        return;
    QMutexLocker locked(&m_lock);
    m_partGeoms.insert(ship, geoms);
}

void Parts::registerRuntimeHidden(OsmShip ship, const QSet<uint32_t>& partIds)
{
    if (!ship)
        return;
    QMutexLocker locked(&m_lock);
    const auto it = m_runtimeHidden.constFind(ship);
    if (partIds.isEmpty()) {
        if (it != m_runtimeHidden.constEnd()) {
            m_runtimeHidden.remove(ship);
            m_dirtyShips.insert(ship);
        }
        return;
    }
    if (it != m_runtimeHidden.constEnd() && it.value() == partIds)
        return;
    m_runtimeHidden.insert(ship, partIds);
    m_dirtyShips.insert(ship);
}

void Parts::forgetShip(OsmShip ship)
{
    QMutexLocker locked(&m_lock);
    m_shipParts.remove(ship);
    m_partTypes.remove(ship);
    m_partGeoms.remove(ship);
    m_runtimeHidden.remove(ship);
    m_dirtyShips.remove(ship);
    m_lastRebuild.remove(ship);
    m_drawQueues.remove(ship);
    m_partTransforms.remove(ship);
    for (auto mit = m_modTransformedParts.begin(); mit != m_modTransformedParts.end();) {
        mit->remove(ship);
        if (mit->isEmpty())
            mit = m_modTransformedParts.erase(mit);
        else
            ++mit;
    }
    for (auto mit = m_hidden.begin(); mit != m_hidden.end();) {
        mit->remove(ship);
        if (mit->isEmpty())
            mit = m_hidden.erase(mit);
        else
            ++mit;
    }
}

uint32_t Parts::tagged(OsmShip ship, const QString& prefix, OsmTaggedPart* out, uint32_t stride, uint32_t most) const
{
    if (!ship)
        return 0;
    QVector<OsmTaggedPart> matched;
    {
        QMutexLocker locked(&m_lock);
        const QVector<OsmTaggedPart> all = m_shipParts.value(ship);
        for (const OsmTaggedPart& p : all) {
            if (prefix.isEmpty()) {
                matched.append(p);
                continue;
            }
            const QString grp = QString::fromUtf8(p.group);
            bool found = false;
            for (const QString& tok : grp.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
                if (tok.startsWith(prefix)) {
                    found = true;
                    break;
                }
            }
            if (found)
                matched.append(p);
        }
    }
    const uint32_t count = uint32_t(matched.size());
    if (out && stride) {
        const uint32_t copyN = std::min(count, most);
        for (uint32_t i = 0; i < copyN; ++i)
            std::memcpy(reinterpret_cast<char*>(out) + size_t(i) * stride, &matched[int(i)], std::min<size_t>(stride, sizeof(OsmTaggedPart)));
    }
    return count;
}

void Parts::hide(const QString& modId, OsmShip ship, uint16_t partId, bool hidden)
{
    if (modId.isEmpty() || !ship)
        return;
    QMutexLocker locked(&m_lock);
    // If part type metadata is known for this ship, enforce hull + Part_Mesh scope strictly.
    const auto ptMap = m_partTypes.constFind(ship);
    if (ptMap != m_partTypes.constEnd()) {
        const auto pt = ptMap->constFind(partId);
        if (pt != ptMap->constEnd() && !isAnimatablePartType(pt.value()))
            return;
    }

    if (hidden) {
        // Count unique hidden parts across all mods on this ship.
        QSet<uint16_t> uniqueHidden;
        for (auto mit = m_hidden.cbegin(); mit != m_hidden.cend(); ++mit) {
            const auto sit = mit->constFind(ship);
            if (sit != mit->constEnd())
                uniqueHidden.unite(sit.value());
        }
        if (!uniqueHidden.contains(partId) && uint32_t(uniqueHidden.size()) >= kMaxAnimatedPerShip)
            return;
        QSet<uint16_t>& set = m_hidden[modId][ship];
        if (!set.contains(partId)) {
            set.insert(partId);
            m_dirtyShips.insert(ship);
        }
    } else {
        auto mit = m_hidden.find(modId);
        if (mit == m_hidden.end())
            return;
        auto sit = mit->find(ship);
        if (sit == mit->end())
            return;
        if (sit->remove(partId))
            m_dirtyShips.insert(ship);
        if (sit->isEmpty())
            mit->erase(sit);
        auto trMod = m_modTransformedParts.find(modId);
        if (trMod != m_modTransformedParts.end()) {
            auto trShip = trMod->find(ship);
            if (trShip != trMod->end() && trShip->remove(partId)) {
                auto ptShip = m_partTransforms.find(ship);
                if (ptShip != m_partTransforms.end()) {
                    ptShip->remove(partId);
                    if (ptShip->isEmpty())
                        m_partTransforms.erase(ptShip);
                }
                if (trShip->isEmpty())
                    trMod->erase(trShip);
                if (trMod->isEmpty())
                    m_modTransformedParts.erase(trMod);
            }
        }
    }
}

bool Parts::isHidden(OsmShip ship, uint16_t partId) const
{
    QMutexLocker locked(&m_lock);
    const auto rit = m_runtimeHidden.constFind(ship);
    if (rit != m_runtimeHidden.constEnd() && rit->contains(uint32_t(partId)))
        return true;
    for (auto mit = m_hidden.cbegin(); mit != m_hidden.cend(); ++mit) {
        const auto sit = mit->constFind(ship);
        if (sit != mit->constEnd() && sit->contains(partId))
            return true;
    }
    return false;
}

bool Parts::hasHidden(OsmShip ship) const
{
    QMutexLocker locked(&m_lock);
    const auto rit = m_runtimeHidden.constFind(ship);
    if (rit != m_runtimeHidden.constEnd() && !rit->isEmpty())
        return true;
    for (auto mit = m_hidden.cbegin(); mit != m_hidden.cend(); ++mit) {
        const auto sit = mit->constFind(ship);
        if (sit != mit->constEnd() && !sit->isEmpty())
            return true;
    }
    return false;
}

bool Parts::takeRebuildNeeded(OsmShip ship, double nowSec)
{
    QMutexLocker locked(&m_lock);
    if (!m_dirtyShips.contains(ship))
        return false;
    const double last = m_lastRebuild.value(ship, -1000.0);
    if (nowSec - last < kRebuildMinIntervalSec)
        return false;
    m_dirtyShips.remove(ship);
    m_lastRebuild.insert(ship, nowSec);
    return true;
}

OsmMesh Parts::meshOf(const QString& modId, OsmShip ship, uint16_t partId)
{
    if (modId.isEmpty() || !ship)
        return 0;
    QMutexLocker locked(&m_lock);
    const auto ptMap = m_partTypes.constFind(ship);
    if (ptMap != m_partTypes.constEnd()) {
        const auto pt = ptMap->constFind(partId);
        if (pt != ptMap->constEnd() && !isAnimatablePartType(pt.value()))
            return 0;
    }
    // Reuse existing handle for this (modId, ship, partId) if already created.
    for (auto it = m_meshes.cbegin(); it != m_meshes.cend(); ++it) {
        if (it->modId == modId && it->sourceShip == ship && it->sourcePart == partId)
            return it.key();
    }
    const OsmMesh handle = m_nextMesh++;
    MeshRecord rec;
    rec.modId = modId;
    rec.sourceShip = ship;
    rec.sourcePart = partId;
    const auto gMap = m_partGeoms.constFind(ship);
    if (gMap != m_partGeoms.constEnd()) {
        const auto gIt = gMap->constFind(partId);
        if (gIt != gMap->constEnd()) {
            rec.positions = gIt->positions;
            rec.normals = gIt->normals;
            rec.uvs = gIt->uvs;
            rec.indices = gIt->indices;
            rec.triTexIndices = gIt->triTexIndices;
            rec.triangles = uint32_t(rec.indices.size() / 3);
        }
    }
    m_meshes.insert(handle, std::move(rec));
    return handle;
}

OsmMesh Parts::meshCreate(const QString& modId, const OsmMeshDesc* desc)
{
    if (modId.isEmpty() || !desc)
        return 0;
    if (!desc->positions || !desc->indices || desc->vertex_count == 0 || desc->index_count < 3)
        return 0;
    const uint32_t idxCount = desc->index_count - (desc->index_count % 3);
    const uint32_t triCount = idxCount / 3;
    if (triCount == 0 || triCount > kMaxTrianglesPerPack)
        return 0;

    for (uint32_t i = 0; i < idxCount; ++i)
        if (desc->indices[i] >= desc->vertex_count)
            return 0;
    for (uint32_t i = 0; i < desc->vertex_count * 3; ++i)
        if (!std::isfinite(desc->positions[i]))
            return 0;
    if (desc->normals) {
        for (uint32_t i = 0; i < desc->vertex_count * 3; ++i)
            if (!std::isfinite(desc->normals[i]))
                return 0;
    }
    if (desc->uvs) {
        for (uint32_t i = 0; i < desc->vertex_count * 2; ++i)
            if (!std::isfinite(desc->uvs[i]))
                return 0;
    }

    uint64_t bytes = uint64_t(desc->vertex_count) * 3 * sizeof(float) + uint64_t(idxCount) * sizeof(uint32_t);
    if (desc->normals)
        bytes += uint64_t(desc->vertex_count) * 3 * sizeof(float);
    if (desc->uvs)
        bytes += uint64_t(desc->vertex_count) * 2 * sizeof(float);
    uint64_t texBytes = 0;
    if (desc->texture_rgba && desc->texture_w && desc->texture_h) {
        constexpr uint64_t kMaxTexPixels = kMaxPackBytes / 4ull;
        if (uint64_t(desc->texture_w) > kMaxTexPixels || uint64_t(desc->texture_h) > kMaxTexPixels / uint64_t(desc->texture_w))
            return 0;
        texBytes = uint64_t(desc->texture_w) * uint64_t(desc->texture_h) * 4ull;
        if (texBytes > kMaxPackBytes)
            return 0;
        bytes += texBytes;
    }
    if (bytes > kMaxPackBytes)
        return 0;

    const QString packKey = modId + QLatin1Char('\0') + (desc->pack_id ? QString::fromUtf8(desc->pack_id) : QString());

    QMutexLocker locked(&m_lock);
    PackBudget& budget = m_packBudgets[packKey];
    if (budget.triangles + triCount > kMaxTrianglesPerPack || budget.bytes + bytes > kMaxPackBytes)
        return 0;

    MeshRecord rec;
    rec.modId = modId;
    rec.packId = packKey;
    rec.triangles = triCount;
    rec.bytes = bytes;
    rec.positions.resize(int(desc->vertex_count * 3));
    std::memcpy(rec.positions.data(), desc->positions, size_t(desc->vertex_count) * 3 * sizeof(float));
    if (desc->normals) {
        rec.normals.resize(int(desc->vertex_count * 3));
        std::memcpy(rec.normals.data(), desc->normals, size_t(desc->vertex_count) * 3 * sizeof(float));
    }
    if (desc->uvs) {
        rec.uvs.resize(int(desc->vertex_count * 2));
        std::memcpy(rec.uvs.data(), desc->uvs, size_t(desc->vertex_count) * 2 * sizeof(float));
    }
    rec.indices.resize(int(idxCount));
    std::memcpy(rec.indices.data(), desc->indices, size_t(idxCount) * sizeof(uint32_t));
    if (texBytes > 0) {
        rec.textureRgba = QByteArray(reinterpret_cast<const char*>(desc->texture_rgba), int(texBytes));
        rec.textureW = desc->texture_w;
        rec.textureH = desc->texture_h;
    }
    rec.emissive = std::clamp(std::isfinite(desc->emissive) ? desc->emissive : 0.f, 0.f, 4.f);
    rec.doubleSided = desc->double_sided != 0;

    budget.triangles += triCount;
    budget.bytes += bytes;

    const OsmMesh handle = m_nextMesh++;
    m_meshes.insert(handle, std::move(rec));
    return handle;
}

OsmMesh Parts::meshCreateFromOsmm(const QString& modId, const QByteArray& bytes, const QString& packId,
                                  const uint8_t* texRgba, uint32_t texW, uint32_t texH,
                                  float emissive, bool doubleSided)
{
    OsmmData parsed;
    if (!parseOsmm(bytes, &parsed))
        return 0;
    const QByteArray packUtf8 = packId.toUtf8();
    OsmMeshDesc desc = {};
    desc.positions = parsed.positions.constData();
    desc.normals = parsed.normals.isEmpty() ? nullptr : parsed.normals.constData();
    desc.uvs = parsed.uvs.isEmpty() ? nullptr : parsed.uvs.constData();
    desc.vertex_count = parsed.vertexCount;
    desc.indices = parsed.indices.constData();
    desc.index_count = parsed.indexCount;
    desc.texture_rgba = texRgba;
    desc.texture_w = texW;
    desc.texture_h = texH;
    desc.emissive = emissive;
    desc.double_sided = doubleSided ? 1u : 0u;
    desc.pack_id = packId.isEmpty() ? nullptr : packUtf8.constData();
    return meshCreate(modId, &desc);
}

bool Parts::copyMeshGeometry(OsmMesh mesh, PartGeomData* out) const
{
    if (!mesh || !out)
        return false;
    QMutexLocker locked(&m_lock);
    const auto it = m_meshes.constFind(mesh);
    if (it == m_meshes.constEnd() || it->positions.isEmpty() || it->indices.isEmpty())
        return false;
    out->positions = it->positions;
    out->normals = it->normals;
    out->uvs = it->uvs;
    out->indices = it->indices;
    out->triTexIndices = it->triTexIndices;
    return true;
}

bool Parts::copyMeshGeometryForMod(const QString& modId, OsmMesh mesh, PartGeomData* out) const
{
    if (modId.isEmpty() || !mesh || !out)
        return false;
    QMutexLocker locked(&m_lock);
    const auto it = m_meshes.constFind(mesh);
    if (it == m_meshes.constEnd() || it->modId != modId || it->positions.isEmpty() || it->indices.isEmpty())
        return false;
    out->positions = it->positions;
    out->normals = it->normals;
    out->uvs = it->uvs;
    out->indices = it->indices;
    out->triTexIndices = it->triTexIndices;
    return true;
}

bool Parts::copyMeshTextureForMod(const QString& modId, OsmMesh mesh, QByteArray* outRgba, uint32_t* outW, uint32_t* outH,
                                  float* outEmissive, bool* outDoubleSided) const
{
    if (modId.isEmpty() || !mesh)
        return false;
    QMutexLocker locked(&m_lock);
    const auto it = m_meshes.constFind(mesh);
    if (it == m_meshes.constEnd() || it->modId != modId)
        return false;
    if (outEmissive)
        *outEmissive = it->emissive;
    if (outDoubleSided)
        *outDoubleSided = it->doubleSided;
    if (outRgba)
        *outRgba = it->textureRgba;
    if (outW)
        *outW = it->textureW;
    if (outH)
        *outH = it->textureH;
    return !it->textureRgba.isEmpty() && it->textureW > 0u && it->textureH > 0u;
}

bool Parts::meshOwnedByMod(const QString& modId, OsmMesh mesh) const
{
    if (modId.isEmpty() || !mesh)
        return false;
    QMutexLocker locked(&m_lock);
    const auto it = m_meshes.constFind(mesh);
    return it != m_meshes.constEnd() && it->modId == modId && !it->positions.isEmpty() && !it->indices.isEmpty();
}

void Parts::meshFree(const QString& modId, OsmMesh mesh)
{
    {
        QMutexLocker locked(&m_lock);
        const auto it = m_meshes.find(mesh);
        if (it == m_meshes.end() || it->modId != modId)
            return;
        if (!it->packId.isEmpty()) {
            PackBudget& b = m_packBudgets[it->packId];
            b.triangles = b.triangles > it->triangles ? (b.triangles - it->triangles) : 0;
            b.bytes = b.bytes > it->bytes ? (b.bytes - it->bytes) : 0;
        }
        m_meshes.erase(it);
    }
    dropMeshGlBuffer(this, mesh);
}

void Parts::beginDraw(const QString& modId, OsmShip ship)
{
    if (modId.isEmpty() || !ship)
        return;
    QMutexLocker locked(&m_lock);
    auto qit = m_drawQueues.find(ship);
    if (qit != m_drawQueues.end()) {
        QVector<QueuedMeshDraw>& list = qit.value();
        list.erase(std::remove_if(list.begin(), list.end(), [&](const QueuedMeshDraw& d) { return d.modId == modId; }), list.end());
        if (list.isEmpty())
            m_drawQueues.erase(qit);
    }
    auto trIt = m_modTransformedParts.find(modId);
    if (trIt != m_modTransformedParts.end()) {
        auto sit = trIt->find(ship);
        if (sit != trIt->end()) {
            auto ptShip = m_partTransforms.find(ship);
            if (ptShip != m_partTransforms.end()) {
                for (uint16_t partId : qAsConst(sit.value()))
                    ptShip->remove(partId);
                if (ptShip->isEmpty())
                    m_partTransforms.erase(ptShip);
            }
            trIt->erase(sit);
            if (trIt->isEmpty())
                m_modTransformedParts.erase(trIt);
        }
    }
}

void Parts::drawMesh(const QString& modId, OsmShip ship, OsmMesh mesh, const float mat4[16], uint32_t tintRgba, float emissive)
{
    if (modId.isEmpty() || !ship || !mesh || !mat4)
        return;
    for (int i = 0; i < 16; ++i)
        if (!std::isfinite(mat4[i]))
            return;

    QMutexLocker locked(&m_lock);
    const auto it = m_meshes.constFind(mesh);
    if (it == m_meshes.constEnd() || it->modId != modId)
        return;

    QueuedMeshDraw d;
    d.modId = modId;
    d.mesh = mesh;
    std::copy_n(mat4, 16, d.mat4.begin());
    d.tintRgba = tintRgba;
    d.emissive = std::clamp(std::isfinite(emissive) ? emissive : 0.f, 0.f, 4.f);
    m_drawQueues[ship].append(d);

    if (it->sourceShip == ship && it->sourcePart != 0) {
        m_partTransforms[ship][it->sourcePart] = d.mat4;
        for (auto mit = m_modTransformedParts.begin(); mit != m_modTransformedParts.end();) {
            if (mit.key() != modId) {
                auto sit = mit->find(ship);
                if (sit != mit->end()) {
                    sit->remove(it->sourcePart);
                    if (sit->isEmpty())
                        mit->erase(sit);
                }
                if (mit->isEmpty()) {
                    mit = m_modTransformedParts.erase(mit);
                    continue;
                }
            }
            ++mit;
        }
        m_modTransformedParts[modId][ship].insert(it->sourcePart);
    }
}

bool Parts::partTransform(OsmShip ship, uint16_t partId, float outMat4[16]) const
{
    if (!ship || !partId || !outMat4)
        return false;
    QMutexLocker locked(&m_lock);
    const auto sit = m_partTransforms.constFind(ship);
    if (sit == m_partTransforms.constEnd())
        return false;
    const auto pit = sit->constFind(partId);
    if (pit == sit->constEnd())
        return false;
    std::copy_n(pit->begin(), 16, outMat4);
    return true;
}

bool Parts::hasQueuedDraws(OsmShip ship) const
{
    QMutexLocker locked(&m_lock);
    const auto it = m_drawQueues.constFind(ship);
    return it != m_drawQueues.constEnd() && !it->isEmpty();
}

QVector<QueuedMeshDraw> Parts::takeDrawQueue(OsmShip ship)
{
    QMutexLocker locked(&m_lock);
    return m_drawQueues.take(ship);
}

void Parts::renderQueued(OsmShip ship, const double pmv[16], const float ambientRgb[3], const CollectedLight* lights, uint32_t lightCount,
                         const uint32_t* surfaceTex, uint32_t surfaceTexCount)
{
    QVector<QueuedMeshDraw> queue;
    {
        QMutexLocker locked(&m_lock);
        const auto it = m_drawQueues.constFind(ship);
        if (it != m_drawQueues.constEnd())
            queue = it.value();
    }
    if (queue.isEmpty() || !pmv)
        return;
    QOpenGLContext* ctx = QOpenGLContext::currentContext();
    if (!ctx)
        return;
    PmGlState* st = ensurePmState(this, ctx);
    if (!st)
        return;
    const PmGlProcs& gl = st->gl;

    // Save GL state.
    GLint prevProg = 0, prevVao = 0, prevVbo = 0, prevEbo = 0, prevUnit = 0, prevTex = 0, prevFront = GL_CCW;
    GLboolean prevDepthMask = GL_TRUE;
    gl.GetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
    gl.GetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    gl.GetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevVbo);
    gl.GetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prevEbo);
    gl.GetIntegerv(GL_ACTIVE_TEXTURE, &prevUnit);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
    gl.GetBooleanv(GL_DEPTH_WRITEMASK, &prevDepthMask);
    const GLboolean prevDepthTest = gl.IsEnabled(GL_DEPTH_TEST);
    const GLboolean prevCull = gl.IsEnabled(GL_CULL_FACE);
    gl.GetIntegerv(GL_FRONT_FACE, &prevFront);

    GLfloat pmvCol[16];
    for (int r = 0; r < 4; ++r)
        for (int col = 0; col < 4; ++col)
            pmvCol[col * 4 + r] = GLfloat(pmv[r * 4 + col]);

    const uint32_t nLights = lights ? std::min<uint32_t>(lightCount, 16u) : 0u;
    GLfloat lPos[16 * 3] = {}, lDir[16 * 3] = {}, lCol[16 * 3] = {}, lAtt[16 * 4] = {};
    for (uint32_t i = 0; i < nLights; ++i) {
        const CollectedLight& l = lights[i];
        lPos[i * 3 + 0] = l.at[0]; lPos[i * 3 + 1] = l.at[1]; lPos[i * 3 + 2] = l.at[2];
        lDir[i * 3 + 0] = l.dir[0]; lDir[i * 3 + 1] = l.dir[1]; lDir[i * 3 + 2] = l.dir[2];
        lCol[i * 3 + 0] = l.rgb[0]; lCol[i * 3 + 1] = l.rgb[1]; lCol[i * 3 + 2] = l.rgb[2];
        lAtt[i * 4 + 0] = l.kL; lAtt[i * 4 + 1] = l.kQ; lAtt[i * 4 + 2] = l.cosInner; lAtt[i * 4 + 3] = l.cosOuter;
    }

    gl.Enable(GL_DEPTH_TEST);
    gl.DepthMask(GL_TRUE);
    // Meshes here go counterclockwise seen from outside. The game draws its own scene with GL_CW.
    gl.FrontFace(GL_CCW);
    gl.UseProgram(st->program);
    gl.UniformMatrix4fv(st->uPmv, 1, GL_FALSE, pmvCol);
    gl.Uniform3f(st->uAmbient, ambientRgb ? ambientRgb[0] : 0.35f, ambientRgb ? ambientRgb[1] : 0.35f, ambientRgb ? ambientRgb[2] : 0.35f);
    gl.Uniform1i(st->uTex, 0);
    gl.Uniform1i(st->uLightCount, GLint(nLights));
    if (nLights > 0) {
        gl.Uniform3fv(st->uLightPos, GLsizei(nLights), lPos);
        gl.Uniform3fv(st->uLightDir, GLsizei(nLights), lDir);
        gl.Uniform3fv(st->uLightColor, GLsizei(nLights), lCol);
        gl.Uniform4fv(st->uLightAtten, GLsizei(nLights), lAtt);
    }

    for (const QueuedMeshDraw& cmd : qAsConst(queue)) {
        MeshRecord recCopy;
        bool needUpload = false;
        {
            QMutexLocker locked(&m_lock);
            const auto it = m_meshes.constFind(cmd.mesh);
            if (it == m_meshes.constEnd() || it->positions.isEmpty() || it->indices.isEmpty())
                continue;
            recCopy.emissive = it->emissive;
            recCopy.doubleSided = it->doubleSided;
            if (!st->meshes.contains(cmd.mesh)) {
                recCopy = it.value();
                needUpload = true;
            }
        }
        if (needUpload) {
            MeshGlBuffer mb;
            const int vCount = recCopy.positions.size() / 3;
            QVector<MeshVertex> verts(vCount);
            const bool hasNorm = recCopy.normals.size() >= vCount * 3;
            const bool hasUv = recCopy.uvs.size() >= vCount * 2;
            for (int i = 0; i < vCount; ++i) {
                verts[i].pos[0] = recCopy.positions[i * 3 + 0];
                verts[i].pos[1] = recCopy.positions[i * 3 + 1];
                verts[i].pos[2] = recCopy.positions[i * 3 + 2];
                if (hasNorm) {
                    verts[i].norm[0] = recCopy.normals[i * 3 + 0];
                    verts[i].norm[1] = recCopy.normals[i * 3 + 1];
                    verts[i].norm[2] = recCopy.normals[i * 3 + 2];
                } else {
                    verts[i].norm[0] = 0.f; verts[i].norm[1] = 0.f; verts[i].norm[2] = 1.f;
                }
                if (hasUv) {
                    verts[i].uv[0] = recCopy.uvs[i * 2 + 0];
                    verts[i].uv[1] = recCopy.uvs[i * 2 + 1];
                } else {
                    verts[i].uv[0] = 0.f; verts[i].uv[1] = 0.f;
                }
            }
            QVector<uint32_t> uploadIndices;
            if (!recCopy.triTexIndices.isEmpty() && recCopy.triTexIndices.size() * 3 == recCopy.indices.size()) {
                // Group triangles by surface palette index (0..14) so each bucket binds one palette texture.
                QVector<int> buckets[15];
                QVector<int> overflow;
                const int triCount = recCopy.triTexIndices.size();
                for (int t = 0; t < triCount; ++t) {
                    const uint8_t ti = recCopy.triTexIndices[t];
                    if (ti < 15)
                        buckets[ti].append(t);
                    else
                        overflow.append(t);
                }
                uploadIndices.reserve(recCopy.indices.size());
                for (int ti = 0; ti < 15; ++ti) {
                    if (buckets[ti].isEmpty())
                        continue;
                    const GLsizei offsetBytes = GLsizei(size_t(uploadIndices.size()) * sizeof(uint32_t));
                    for (int t : qAsConst(buckets[ti])) {
                        uploadIndices.append(recCopy.indices[t * 3 + 0]);
                        uploadIndices.append(recCopy.indices[t * 3 + 1]);
                        uploadIndices.append(recCopy.indices[t * 3 + 2]);
                    }
                    mb.subMeshes.append({uint8_t(ti), offsetBytes, GLsizei(buckets[ti].size() * 3), true});
                }
                if (!overflow.isEmpty()) {
                    const GLsizei offsetBytes = GLsizei(size_t(uploadIndices.size()) * sizeof(uint32_t));
                    for (int t : qAsConst(overflow)) {
                        uploadIndices.append(recCopy.indices[t * 3 + 0]);
                        uploadIndices.append(recCopy.indices[t * 3 + 1]);
                        uploadIndices.append(recCopy.indices[t * 3 + 2]);
                    }
                    mb.subMeshes.append({0u, offsetBytes, GLsizei(overflow.size() * 3), false});
                }
            } else {
                uploadIndices = recCopy.indices;
                mb.subMeshes.append({0u, 0, GLsizei(uploadIndices.size()), false});
            }

            gl.GenVertexArrays(1, &mb.vao);
            gl.GenBuffers(1, &mb.vbo);
            gl.GenBuffers(1, &mb.ebo);
            gl.BindVertexArray(mb.vao);
            gl.BindBuffer(GL_ARRAY_BUFFER, mb.vbo);
            gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(verts.size() * int(sizeof(MeshVertex))), verts.constData(), GL_STATIC_DRAW);
            gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, mb.ebo);
            gl.BufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(uploadIndices.size() * int(sizeof(uint32_t))), uploadIndices.constData(), GL_STATIC_DRAW);
            const GLsizei stride = GLsizei(sizeof(MeshVertex));
            gl.EnableVertexAttribArray(0);
            gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(MeshVertex, pos)));
            gl.EnableVertexAttribArray(1);
            gl.VertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(MeshVertex, norm)));
            gl.EnableVertexAttribArray(2);
            gl.VertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(MeshVertex, uv)));
            mb.indexCount = GLsizei(uploadIndices.size());
            if (!recCopy.textureRgba.isEmpty() && recCopy.textureW && recCopy.textureH) {
                gl.GenTextures(1, &mb.tex);
                gl.BindTexture(GL_TEXTURE_2D, mb.tex);
                gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
                gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(recCopy.textureW), GLsizei(recCopy.textureH), 0, GL_RGBA, GL_UNSIGNED_BYTE, bottomRowFirst(recCopy.textureRgba, recCopy.textureW, recCopy.textureH).constData());
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                mb.hasTex = true;
            }
            st->meshes.insert(cmd.mesh, mb);
        }

        const MeshGlBuffer& mb = st->meshes[cmd.mesh];
        const float tr = float((cmd.tintRgba >> 24) & 0xffu) / 255.f;
        const float tg = float((cmd.tintRgba >> 16) & 0xffu) / 255.f;
        const float tb = float((cmd.tintRgba >> 8) & 0xffu) / 255.f;
        const float ta = float(cmd.tintRgba & 0xffu) / 255.f;
        gl.UniformMatrix4fv(st->uLocal, 1, GL_FALSE, cmd.mat4.data());
        gl.Uniform4f(st->uTint, tr, tg, tb, ta);
        gl.Uniform1f(st->uEmissive, std::max(recCopy.emissive, cmd.emissive));
        if (recCopy.doubleSided)
            gl.Disable(GL_CULL_FACE);
        else
            gl.Enable(GL_CULL_FACE);
        gl.BindVertexArray(mb.vao);
        for (const SubMesh& sub : mb.subMeshes) {
            if (sub.usePalette) {
                const GLuint palTex = (surfaceTex && sub.texIndex < surfaceTexCount) ? GLuint(surfaceTex[sub.texIndex]) : 0u;
                gl.Uniform1i(st->uHasTex, palTex ? 1 : 0);
                if (palTex)
                    gl.BindTexture(GL_TEXTURE_2D, palTex);
            } else {
                gl.Uniform1i(st->uHasTex, mb.hasTex ? 1 : 0);
                if (mb.hasTex)
                    gl.BindTexture(GL_TEXTURE_2D, mb.tex);
            }
            gl.DrawElements(GL_TRIANGLES, sub.indexCount, GL_UNSIGNED_INT, reinterpret_cast<const void*>(uintptr_t(sub.offsetBytes)));
        }
    }

    // Restore GL state.
    gl.BindTexture(GL_TEXTURE_2D, GLuint(prevTex));
    gl.ActiveTexture(GLenum(prevUnit));
    gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, GLuint(prevEbo));
    gl.BindBuffer(GL_ARRAY_BUFFER, GLuint(prevVbo));
    gl.BindVertexArray(GLuint(prevVao));
    gl.UseProgram(GLuint(prevProg));
    gl.DepthMask(prevDepthMask);
    if (prevCull) gl.Enable(GL_CULL_FACE); else gl.Disable(GL_CULL_FACE);
    gl.FrontFace(GLenum(prevFront));
    if (!prevDepthTest) gl.Disable(GL_DEPTH_TEST);
}

void Parts::stopMod(const QString& modId)
{
    QVector<OsmMesh> freed;
    {
        QMutexLocker locked(&m_lock);
        const auto hidIt = m_hidden.find(modId);
        if (hidIt != m_hidden.end()) {
            for (auto sit = hidIt->cbegin(); sit != hidIt->cend(); ++sit)
                m_dirtyShips.insert(sit.key());
            m_hidden.erase(hidIt);
        }
        for (auto it = m_meshes.begin(); it != m_meshes.end();) {
            if (it->modId == modId) {
                if (!it->packId.isEmpty()) {
                    PackBudget& b = m_packBudgets[it->packId];
                    b.triangles = b.triangles > it->triangles ? (b.triangles - it->triangles) : 0;
                    b.bytes = b.bytes > it->bytes ? (b.bytes - it->bytes) : 0;
                }
                freed.append(it.key());
                it = m_meshes.erase(it);
            } else {
                ++it;
            }
        }
        for (auto qit = m_drawQueues.begin(); qit != m_drawQueues.end();) {
            QVector<QueuedMeshDraw>& list = qit.value();
            list.erase(std::remove_if(list.begin(), list.end(), [&](const QueuedMeshDraw& d) { return d.modId == modId; }), list.end());
            if (list.isEmpty())
                qit = m_drawQueues.erase(qit);
            else
                ++qit;
        }
        const auto trIt = m_modTransformedParts.find(modId);
        if (trIt != m_modTransformedParts.end()) {
            for (auto sit = trIt->cbegin(); sit != trIt->cend(); ++sit) {
                auto ptShip = m_partTransforms.find(sit.key());
                if (ptShip == m_partTransforms.end())
                    continue;
                for (uint16_t partId : sit.value())
                    ptShip->remove(partId);
                if (ptShip->isEmpty())
                    m_partTransforms.erase(ptShip);
            }
            m_modTransformedParts.erase(trIt);
        }
    }
    for (OsmMesh m : freed)
        dropMeshGlBuffer(this, m);
}

} // namespace draw
