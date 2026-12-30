// SPDX-License-Identifier: MIT
#include "particles.h"

#include <QHash>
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

namespace draw {

namespace {

#define OSM_PT_GL_PROCS(F) \
    F(void, AttachShader, (GLuint, GLuint)) \
    F(void, BindAttribLocation, (GLuint, GLuint, const char*)) \
    F(void, BindBuffer, (GLenum, GLuint)) \
    F(void, BindVertexArray, (GLuint)) \
    F(void, BlendFunc, (GLenum, GLenum)) \
    F(void, BlendFuncSeparate, (GLenum, GLenum, GLenum, GLenum)) \
    F(void, BufferData, (GLenum, GLsizeiptr, const void*, GLenum)) \
    F(void, CompileShader, (GLuint)) \
    F(GLuint, CreateProgram, ()) \
    F(GLuint, CreateShader, (GLenum)) \
    F(void, DeleteBuffers, (GLsizei, const GLuint*)) \
    F(void, DeleteProgram, (GLuint)) \
    F(void, DeleteShader, (GLuint)) \
    F(void, DeleteVertexArrays, (GLsizei, const GLuint*)) \
    F(void, DepthMask, (GLboolean)) \
    F(void, Disable, (GLenum)) \
    F(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    F(void, Enable, (GLenum)) \
    F(void, EnableVertexAttribArray, (GLuint)) \
    F(void, GenBuffers, (GLsizei, GLuint*)) \
    F(void, GenVertexArrays, (GLsizei, GLuint*)) \
    F(void, GetBooleanv, (GLenum, GLboolean*)) \
    F(void, GetIntegerv, (GLenum, GLint*)) \
    F(void, GetProgramiv, (GLuint, GLenum, GLint*)) \
    F(void, GetShaderiv, (GLuint, GLenum, GLint*)) \
    F(GLint, GetUniformLocation, (GLuint, const char*)) \
    F(GLboolean, IsEnabled, (GLenum)) \
    F(void, LinkProgram, (GLuint)) \
    F(void, ShaderSource, (GLuint, GLsizei, const char* const*, const GLint*)) \
    F(void, UniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat*)) \
    F(void, UseProgram, (GLuint)) \
    F(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*))

struct PtGlProcs
{
#define OSM_PT_FIELD(ret, name, args) ret(APIENTRY* name) args = nullptr;
    OSM_PT_GL_PROCS(OSM_PT_FIELD)
#undef OSM_PT_FIELD

    bool resolve(QOpenGLContext* ctx)
    {
        const QSurfaceFormat fmt = ctx->format();
        if (ctx->isOpenGLES() || fmt.version() < qMakePair(3, 2))
            return false;
#define OSM_PT_LOAD(ret, name, args)                                                       \
    name = reinterpret_cast<ret(APIENTRY*) args>(ctx->getProcAddress("gl" #name));         \
    if (!name) return false;
        OSM_PT_GL_PROCS(OSM_PT_LOAD)
#undef OSM_PT_LOAD
        return true;
    }
};

struct PtVertex
{
    float at[3];
    float offset[2]; // quad corner in [-0.5, 0.5] * size
    float uv[2];     // [-1, 1] for radial falloff
    float rgba[4];
    float soft;      // 1.0 = smoke puff, 0.0 = hot spark/fire/flash
};

struct PtGlState
{
    QOpenGLContext* context = nullptr;
    PtGlProcs gl;
    GLuint program = 0;
    GLint uMvp = -1;
    GLuint vao = 0;
    GLuint vbo = 0;
};

QHash<const Particles*, std::shared_ptr<PtGlState>>& ptStates()
{
    static QHash<const Particles*, std::shared_ptr<PtGlState>> s;
    return s;
}

const char* const kParticleVS = R"(#version 150
uniform mat4 u_mvp;
in vec3 a_at;
in vec2 a_offset;
in vec2 a_uv;
in vec4 a_rgba;
in float a_soft;
out vec2 v_uv;
out vec4 v_rgba;
out float v_soft;
void main()
{
    v_uv = a_uv;
    v_rgba = a_rgba;
    v_soft = a_soft;
    vec3 right = vec3(u_mvp[0][0], u_mvp[1][0], u_mvp[2][0]);
    vec3 up = vec3(u_mvp[0][1], u_mvp[1][1], u_mvp[2][1]);
    float rl = length(right);
    float ul = length(up);
    right = rl > 1e-6 ? right / rl : vec3(1.0, 0.0, 0.0);
    up = ul > 1e-6 ? up / ul : vec3(0.0, 1.0, 0.0);
    vec3 world = a_at + right * a_offset.x + up * a_offset.y;
    gl_Position = u_mvp * vec4(world, 1.0);
}
)";

const char* const kParticleFS = R"(#version 150
in vec2 v_uv;
in vec4 v_rgba;
in float v_soft;
out vec4 o_color;
void main()
{
    float d2 = dot(v_uv, v_uv);
    if (d2 > 1.0)
        discard;
    float falloff = mix(pow(max(1.0 - d2, 0.0), 1.6), smoothstep(1.0, 0.0, d2), v_soft);
    o_color = vec4(v_rgba.rgb, v_rgba.a * falloff);
}
)";

GLuint compilePtShader(const PtGlProcs& gl, GLenum type, const char* src)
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

void destroyPtState(PtGlState* st)
{
    if (!st)
        return;
    if (st->context && QOpenGLContext::currentContext() == st->context) {
        if (st->vbo) st->gl.DeleteBuffers(1, &st->vbo);
        if (st->vao) st->gl.DeleteVertexArrays(1, &st->vao);
        if (st->program) st->gl.DeleteProgram(st->program);
    }
    st->vbo = 0;
    st->vao = 0;
    st->program = 0;
}

PtGlState* ensurePtState(const Particles* self, QOpenGLContext* ctx)
{
    auto& slot = ptStates()[self];
    if (slot && slot->context == ctx && slot->program)
        return slot.get();
    if (slot)
        destroyPtState(slot.get());
    auto st = std::make_shared<PtGlState>();
    if (!st->gl.resolve(ctx)) {
        slot.reset();
        return nullptr;
    }
    st->context = ctx;
    const GLuint vs = compilePtShader(st->gl, GL_VERTEX_SHADER, kParticleVS);
    const GLuint fs = compilePtShader(st->gl, GL_FRAGMENT_SHADER, kParticleFS);
    if (!vs || !fs) {
        if (vs) st->gl.DeleteShader(vs);
        if (fs) st->gl.DeleteShader(fs);
        slot.reset();
        return nullptr;
    }
    const GLuint prog = st->gl.CreateProgram();
    st->gl.AttachShader(prog, vs);
    st->gl.AttachShader(prog, fs);
    st->gl.BindAttribLocation(prog, 0, "a_at");
    st->gl.BindAttribLocation(prog, 1, "a_offset");
    st->gl.BindAttribLocation(prog, 2, "a_uv");
    st->gl.BindAttribLocation(prog, 3, "a_rgba");
    st->gl.BindAttribLocation(prog, 4, "a_soft");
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
    st->uMvp = st->gl.GetUniformLocation(prog, "u_mvp");
    st->gl.GenVertexArrays(1, &st->vao);
    st->gl.GenBuffers(1, &st->vbo);
    PtGlState* raw = st.get();
    slot = std::move(st);
    return raw;
}

void unpackRgba(uint32_t rgba, float out[4])
{
    out[0] = float((rgba >> 24) & 0xffu) / 255.f;
    out[1] = float((rgba >> 16) & 0xffu) / 255.f;
    out[2] = float((rgba >> 8) & 0xffu) / 255.f;
    out[3] = float(rgba & 0xffu) / 255.f;
}

} // namespace

Particles::~Particles()
{
    auto it = ptStates().find(this);
    if (it != ptStates().end()) {
        destroyPtState(it.value().get());
        ptStates().erase(it);
    }
}

uint32_t Particles::emit(OsmShip ship, const OsmParticle* list, uint32_t count)
{
    if (!ship || !list || count == 0)
        return 0;

    QMutexLocker locked(&m_lock);
    QVector<LiveParticle>& bucket = m_byShip[ship];
    if (uint32_t(bucket.size()) >= kMaxParticlesPerShip)
        return 0;

    const uint32_t room = kMaxParticlesPerShip - uint32_t(bucket.size());
    const uint32_t take = std::min(room, count);
    uint32_t added = 0;
    for (uint32_t i = 0; i < take; ++i) {
        const OsmParticle& p = list[i];
        if (!std::isfinite(p.lifetime) || p.lifetime <= 0.f)
            continue;
        bool finite = std::isfinite(p.size_start) && std::isfinite(p.size_end) &&
                      std::isfinite(p.drag) && std::isfinite(p.gravity);
        for (int k = 0; k < 3 && finite; ++k)
            finite = std::isfinite(p.at[k]) && std::isfinite(p.vel[k]);
        if (!finite)
            continue;
        bucket.append({p, 0.f});
        ++added;
    }
    return added;
}

void Particles::step(double dtSec)
{
    if (!std::isfinite(dtSec) || dtSec <= 0.0)
        return;
    const float dt = float(std::min(dtSec, 0.25));

    QMutexLocker locked(&m_lock);
    for (auto sit = m_byShip.begin(); sit != m_byShip.end();) {
        QVector<LiveParticle>& bucket = sit.value();
        int dst = 0;
        for (int i = 0; i < bucket.size(); ++i) {
            LiveParticle lp = bucket[i];
            lp.age += dt;
            if (lp.age >= lp.p.lifetime)
                continue;
            const float damp = std::max(0.f, 1.f - std::max(0.f, lp.p.drag) * dt);
            lp.p.vel[0] *= damp;
            lp.p.vel[1] *= damp;
            lp.p.vel[2] = lp.p.vel[2] * damp - lp.p.gravity * dt;
            lp.p.at[0] += lp.p.vel[0] * dt;
            lp.p.at[1] += lp.p.vel[1] * dt;
            lp.p.at[2] += lp.p.vel[2] * dt;
            bucket[dst++] = lp;
        }
        bucket.resize(dst);
        if (bucket.isEmpty())
            sit = m_byShip.erase(sit);
        else
            ++sit;
    }
}

void Particles::render(OsmShip ship, const double pmv[16]) const
{
    QOpenGLContext* ctx = QOpenGLContext::currentContext();
    if (!ship || !ctx || !pmv)
        return;

    QVector<LiveParticle> snapshot;
    {
        QMutexLocker locked(&m_lock);
        snapshot = m_byShip.value(ship);
    }
    if (snapshot.isEmpty())
        return;

    PtGlState* st = ensurePtState(this, ctx);
    if (!st)
        return;
    const PtGlProcs& gl = st->gl;

    QVector<PtVertex> smokeVerts;
    QVector<PtVertex> addVerts;
    smokeVerts.reserve(snapshot.size() * 6);
    addVerts.reserve(snapshot.size() * 6);

    static constexpr float kCorners[6][2] = {
        {-1.f, -1.f}, {1.f, -1.f}, {1.f, 1.f},
        {-1.f, -1.f}, {1.f, 1.f},  {-1.f, 1.f},
    };

    for (const LiveParticle& lp : qAsConst(snapshot)) {
        const float t = std::clamp(lp.age / lp.p.lifetime, 0.f, 1.f);
        const float halfSize = 0.5f * std::max(0.f, lp.p.size_start + (lp.p.size_end - lp.p.size_start) * t);
        if (!(halfSize > 1e-4f))
            continue;
        float c0[4], c1[4], c[4];
        unpackRgba(lp.p.rgba_start, c0);
        unpackRgba(lp.p.rgba_end, c1);
        for (int k = 0; k < 4; ++k)
            c[k] = c0[k] + (c1[k] - c0[k]) * t;
        const bool isSmoke = (lp.p.style == OSM_PARTICLE_SMOKE);
        QVector<PtVertex>& dst = isSmoke ? smokeVerts : addVerts;
        for (int k = 0; k < 6; ++k) {
            PtVertex v;
            v.at[0] = lp.p.at[0];
            v.at[1] = lp.p.at[1];
            v.at[2] = lp.p.at[2];
            v.offset[0] = kCorners[k][0] * halfSize;
            v.offset[1] = kCorners[k][1] * halfSize;
            v.uv[0] = kCorners[k][0];
            v.uv[1] = kCorners[k][1];
            v.rgba[0] = c[0];
            v.rgba[1] = c[1];
            v.rgba[2] = c[2];
            v.rgba[3] = c[3];
            v.soft = isSmoke ? 1.f : 0.f;
            dst.append(v);
        }
    }

    if (smokeVerts.isEmpty() && addVerts.isEmpty())
        return;

    // Save GL state we touch.
    GLint prevProg = 0, prevVao = 0, prevVbo = 0;
    GLint prevSrcRgb = 0, prevDstRgb = 0, prevSrcA = 0, prevDstA = 0;
    GLboolean prevDepthMask = GL_TRUE;
    gl.GetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
    gl.GetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    gl.GetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevVbo);
    gl.GetIntegerv(GL_BLEND_SRC_RGB, &prevSrcRgb);
    gl.GetIntegerv(GL_BLEND_DST_RGB, &prevDstRgb);
    gl.GetIntegerv(GL_BLEND_SRC_ALPHA, &prevSrcA);
    gl.GetIntegerv(GL_BLEND_DST_ALPHA, &prevDstA);
    gl.GetBooleanv(GL_DEPTH_WRITEMASK, &prevDepthMask);
    const GLboolean prevDepthTest = gl.IsEnabled(GL_DEPTH_TEST);
    const GLboolean prevBlend = gl.IsEnabled(GL_BLEND);
    const GLboolean prevCull = gl.IsEnabled(GL_CULL_FACE);

    // Transpose row-major pmv into column-major OpenGL mat4.
    GLfloat mvp[16];
    for (int r = 0; r < 4; ++r)
        for (int col = 0; col < 4; ++col)
            mvp[col * 4 + r] = GLfloat(pmv[r * 4 + col]);

    gl.Enable(GL_DEPTH_TEST);
    gl.DepthMask(GL_FALSE);
    gl.Enable(GL_BLEND);
    gl.Disable(GL_CULL_FACE);
    gl.UseProgram(st->program);
    gl.UniformMatrix4fv(st->uMvp, 1, GL_FALSE, mvp);
    gl.BindVertexArray(st->vao);
    gl.BindBuffer(GL_ARRAY_BUFFER, st->vbo);

    const GLsizei stride = GLsizei(sizeof(PtVertex));
    gl.EnableVertexAttribArray(0);
    gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(PtVertex, at)));
    gl.EnableVertexAttribArray(1);
    gl.VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(PtVertex, offset)));
    gl.EnableVertexAttribArray(2);
    gl.VertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(PtVertex, uv)));
    gl.EnableVertexAttribArray(3);
    gl.VertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(PtVertex, rgba)));
    gl.EnableVertexAttribArray(4);
    gl.VertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(PtVertex, soft)));

    if (!smokeVerts.isEmpty()) {
        gl.BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(smokeVerts.size() * int(sizeof(PtVertex))), smokeVerts.constData(), GL_STREAM_DRAW);
        gl.DrawArrays(GL_TRIANGLES, 0, GLsizei(smokeVerts.size()));
    }
    if (!addVerts.isEmpty()) {
        gl.BlendFunc(GL_SRC_ALPHA, GL_ONE);
        gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(addVerts.size() * int(sizeof(PtVertex))), addVerts.constData(), GL_STREAM_DRAW);
        gl.DrawArrays(GL_TRIANGLES, 0, GLsizei(addVerts.size()));
    }

    // Restore GL state.
    gl.BlendFuncSeparate(GLenum(prevSrcRgb), GLenum(prevDstRgb), GLenum(prevSrcA), GLenum(prevDstA));
    gl.BindBuffer(GL_ARRAY_BUFFER, GLuint(prevVbo));
    gl.BindVertexArray(GLuint(prevVao));
    gl.UseProgram(GLuint(prevProg));
    gl.DepthMask(prevDepthMask);
    if (prevCull) gl.Enable(GL_CULL_FACE);
    if (!prevDepthTest) gl.Disable(GL_DEPTH_TEST);
    if (!prevBlend) gl.Disable(GL_BLEND);
}

uint32_t Particles::activeCount(OsmShip ship) const
{
    QMutexLocker locked(&m_lock);
    return uint32_t(m_byShip.value(ship).size());
}

void Particles::clear(OsmShip ship)
{
    QMutexLocker locked(&m_lock);
    m_byShip.remove(ship);
}

} // namespace draw
