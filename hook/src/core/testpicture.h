// SPDX-License-Identifier: MIT
// The test picture and the test cube, and how they are drawn with OpenGL. Nothing here knows the game.
#pragma once

#include "testface.h"

#include <QHash>
#include <QImage>
#include <QObject>
#include <QString>
#include <QVector>
#include <qopengl.h>

class QOpenGLContext;

// A picture that tells which way it lies: a frame at the very edge, a thin cross, an arrow up and the word TEST.
QImage testPicture(const QSize& size);
// The size in pixels for a face: 1,024 on the long side.
QSize testPictureSize(double width, double height);

// The OpenGL 3.2 functions that are used, asked of the context by name.
#define DRYDOCK_GL_FUNCTIONS(F) \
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
    F(void, DepthFunc, (GLenum)) \
    F(void, DepthMask, (GLboolean)) \
    F(void, Disable, (GLenum)) \
    F(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    F(void, Enable, (GLenum)) \
    F(void, EnableVertexAttribArray, (GLuint)) \
    F(void, GenBuffers, (GLsizei, GLuint*)) \
    F(void, GenTextures, (GLsizei, GLuint*)) \
    F(void, GenVertexArrays, (GLsizei, GLuint*)) \
    F(void, GenerateMipmap, (GLenum)) \
    F(GLenum, GetError, ()) \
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
    F(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*)) \
    F(void, TexParameteri, (GLenum, GLenum, GLint)) \
    F(void, Uniform1i, (GLint, GLint)) \
    F(void, UniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat*)) \
    F(void, UseProgram, (GLuint)) \
    F(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*))

struct Gl
{
#define DRYDOCK_GL_MEMBER(result, name, arguments) result(APIENTRY* name) arguments = nullptr;
    DRYDOCK_GL_FUNCTIONS(DRYDOCK_GL_MEMBER)
#undef DRYDOCK_GL_MEMBER
    // False, with the reason, if the context isn't desktop OpenGL 3.2 or later or lacks a function.
    bool resolve(QOpenGLContext* context, QString* why);
};

// Draws the test picture on faces and the cube over the level ones, in whatever context is current.
class TestPainter
{
public:
    // What one call did.
    struct Did
    {
        bool setUp = false;     // made its program, buffer or a picture this time
        GLenum foreign = 0;     // an error that was waiting before anything was drawn here, and is now read
    };
    // `ship` turns the ship's feet into what the graphics card clips (column order, as OpenGL has it).
    // `solid`: the cube also writes its depth, for what is drawn after it. Every state that is touched is put
    // back, whatever happens. False, with the reason, on any error; then nothing should be drawn again.
    bool paint(const double ship[16], const QVector<TestFace>& faces, bool solid, Did* did, QString* why);

private:
    struct Objects
    {
        Gl gl;
        GLuint program = 0, array = 0, buffer = 0;
        GLint place = -1, textured = -1;
        QHash<quint32, GLuint> pictures; // by size
    };
    bool make(Objects* o, QString* why);
    void draw(const Objects& o, const double ship[16], const QVector<TestFace>& faces, bool solid);

    // Per context: a program and a buffer could be shared, a vertex array never is. An entry goes with its context.
    QHash<QOpenGLContext*, Objects> m_objects;
    QObject m_watch; // the connections to the contexts end with the painter
};
