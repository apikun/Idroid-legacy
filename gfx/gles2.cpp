/* gles2.cpp — GLES 2.0 subset: context, objects, state, draw dispatch.
 *
 * All gl* / gles2_context_* / bridge functions are C-linkage entry points
 * at global scope (declared in gles2.h / gles2_int.h); internal helpers are
 * static. Object models and stage runners live in namespace gles2. */
#include "gles2_int.h"

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace gles2; /* object models, vs_run/fs_run, draw */

/* ------------------------------------------------------------------ */
/* Current context                                                     */
/* ------------------------------------------------------------------ */

gles2_context *g_current = NULL;

/* ------------------------------------------------------------------ */
/* Context lifecycle                                                   */
/* ------------------------------------------------------------------ */

gles2_context *gles2_context_create(int api) {
    if (api != 2 && api != 3) return NULL; /* subset has no ES1 pipeline */
    gles2_context *c = new gles2_context();
    c->api = api;
    return c;
}
void gles2_context_destroy(gles2_context *c) {
    if (!c) return;
    if (g_current == c) g_current = NULL;
    for (auto &kv : c->shaders) shader_free_ast(kv.second);
    for (auto &kv : c->programs) program_free_link(kv.second);
    if (c->default_surface) gfx_surface_release(c->default_surface);
    delete c;
}
int gles2_context_api(const gles2_context *c) { return c ? c->api : 0; }
void gles2_make_current(gles2_context *c) { g_current = c; }
gles2_context *gles2_get_current(void) { return g_current; }
size_t gles2_context_object_count(const gles2_context *c) {
    return c ? c->object_count() : 0;
}

/* Extension used by the EAGL layer and tests: attach a surface as the
 * default framebuffer color target. Retains the surface. */
void gles2_context_set_default_surface(gles2_context *c, gfx_surface *s) {
    if (!c) return;
    if (c->default_surface) gfx_surface_release(c->default_surface);
    c->default_surface = s ? gfx_surface_retain(s) : NULL;
}

/* EAGL bridge: point a renderbuffer at a drawable back-buffer surface. */
bool gles2_rb_attach_surface(gles2_context *c, GLuint rb, gfx_surface *s) {
    if (!c) return false;
    auto it = c->renderbuffers.find(rb);
    if (it == c->renderbuffers.end()) return false;
    if (!s) return false;
    it->second.attached = s;
    it->second.w = gfx_surface_width(s);
    it->second.h = gfx_surface_height(s);
    it->second.is_depth = false;
    it->second.color.clear();
    return true;
}
gfx_surface *gles2_rb_surface(gles2_context *c, GLuint rb) {
    if (!c) return NULL;
    auto it = c->renderbuffers.find(rb);
    if (it == c->renderbuffers.end()) return NULL;
    return it->second.attached;
}

/* ------------------------------------------------------------------ */
/* Internal helpers                                                    */
/* ------------------------------------------------------------------ */

static gles2_context *cur(void) { return g_current; }

static void set_err(gles2_context &c, GLenum e) {
    if (c.error == GL_NO_ERROR) c.error = e; /* first error sticks */
}

/* ------------------------------------------------------------------ */
/* Errors and info                                                     */
/* ------------------------------------------------------------------ */

GLenum glGetError(void) {
    gles2_context *c = cur();
    if (!c) return GL_NO_ERROR;
    GLenum e = c->error;
    c->error = GL_NO_ERROR;
    return e;
}
const GLchar *glGetString(GLenum name) {
    switch (name) {
    case GL_VENDOR: return (const GLchar *)"iDroid Legacy";
    case GL_RENDERER: return (const GLchar *)"GLES 2.0 software subset";
    case GL_VERSION: return (const GLchar *)"OpenGL ES 2.0 subset (software)";
    default: return NULL;
    }
}
void glGetIntegerv(GLenum pname, GLint *params) {
    gles2_context *c = cur();
    if (!c || !params) return;
    switch (pname) {
    case GL_VIEWPORT:
        params[0] = c->viewport[0]; params[1] = c->viewport[1];
        params[2] = c->viewport[2]; params[3] = c->viewport[3];
        break;
    case GL_MAX_TEXTURE_SIZE: params[0] = 4096; break;
    case GL_MAX_VERTEX_ATTRIBS: params[0] = 16; break;
    case GL_FRAMEBUFFER_BINDING: params[0] = (GLint)c->cur_fbo; break;
    case GL_RENDERBUFFER_BINDING: params[0] = (GLint)c->cur_color_rb; break;
    default: set_err(*c, GL_INVALID_ENUM); break;
    }
}

/* ------------------------------------------------------------------ */
/* Enable/state                                                        */
/* ------------------------------------------------------------------ */

void glEnable(GLenum cap) {
    gles2_context *c = cur();
    if (!c) return;
    switch (cap) {
    case GL_BLEND: c->cap_blend = true; break;
    case GL_DEPTH_TEST: c->cap_depth = true; break;
    case GL_SCISSOR_TEST: break; /* documented subset limit: accepted, no-op */
    default: set_err(*c, GL_INVALID_ENUM); break;
    }
}
void glDisable(GLenum cap) {
    gles2_context *c = cur();
    if (!c) return;
    switch (cap) {
    case GL_BLEND: c->cap_blend = false; break;
    case GL_DEPTH_TEST: c->cap_depth = false; break;
    case GL_SCISSOR_TEST: break;
    default: set_err(*c, GL_INVALID_ENUM); break;
    }
}
void glBlendFunc(GLenum sfactor, GLenum dfactor) {
    gles2_context *c = cur();
    if (!c) return;
    bool s_ok = (sfactor == GL_ZERO || sfactor == GL_ONE ||
                 sfactor == GL_SRC_ALPHA || sfactor == GL_ONE_MINUS_SRC_ALPHA);
    bool d_ok = (dfactor == GL_ZERO || dfactor == GL_ONE ||
                 dfactor == GL_SRC_ALPHA || dfactor == GL_ONE_MINUS_SRC_ALPHA);
    if (!s_ok || !d_ok) { set_err(*c, GL_INVALID_ENUM); return; }
    c->blend_s = sfactor;
    c->blend_d = dfactor;
}
void glViewport(GLint x, GLint y, GLsizei width, GLsizei height) {
    gles2_context *c = cur();
    if (!c) return;
    if (width < 0 || height < 0) { set_err(*c, GL_INVALID_VALUE); return; }
    c->viewport[0] = x; c->viewport[1] = y;
    c->viewport[2] = width; c->viewport[3] = height;
}
void glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) {
    gles2_context *c = cur();
    if (!c) return;
    c->clear_color[0] = r; c->clear_color[1] = g;
    c->clear_color[2] = b; c->clear_color[3] = a;
}
void glClearDepthf(GLclampf d) {
    gles2_context *c = cur();
    if (!c) return;
    c->clear_depth = d;
}

static void clear_target(gles2_context &c) {
    int w, h;
    bool has_depth;
    float *depth;
    uint8_t *color8;
    size_t stride;
    fb_dimensions(c, w, h, has_depth, &depth, &color8, &stride);
    if (w <= 0 || h <= 0) return;
    if (color8) {
        uint8_t rgba[4] = {
            (uint8_t)std::min(255.f, std::max(0.f, c.clear_color[0] * 255.f)),
            (uint8_t)std::min(255.f, std::max(0.f, c.clear_color[1] * 255.f)),
            (uint8_t)std::min(255.f, std::max(0.f, c.clear_color[2] * 255.f)),
            (uint8_t)std::min(255.f, std::max(0.f, c.clear_color[3] * 255.f)) };
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                memcpy(color8 + (size_t)y * stride + x * 4, rgba, 4);
    }
    if (has_depth && depth)
        std::fill(depth, depth + (size_t)w * h, c.clear_depth);
}

void glClear(GLbitfield mask) {
    gles2_context *c = cur();
    if (!c) return;
    if (mask & ~(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) {
        set_err(*c, GL_INVALID_VALUE);
        return;
    }
    if (mask & (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)) clear_target(*c);
}
void glFinish(void) {}
void glFlush(void) {}

/* ------------------------------------------------------------------ */
/* Shaders and programs                                                */
/* ------------------------------------------------------------------ */

GLuint glCreateShader(GLenum type) {
    gles2_context *c = cur();
    if (!c) return 0;
    if (type != GL_VERTEX_SHADER && type != GL_FRAGMENT_SHADER) {
        set_err(*c, GL_INVALID_ENUM);
        return 0;
    }
    GLuint name = c->next_name++;
    c->shaders[name].type = type;
    return name;
}
void glShaderSource(GLuint shader, GLsizei count, const GLchar **string,
                    const GLint *length) {
    gles2_context *c = cur();
    if (!c) return;
    auto it = c->shaders.find(shader);
    if (it == c->shaders.end()) { set_err(*c, GL_INVALID_VALUE); return; }
    if (count <= 0 || !string) { set_err(*c, GL_INVALID_VALUE); return; }
    std::string src;
    for (GLsizei i = 0; i < count; i++) {
        if (!string[i]) continue;
        if (length && length[i] >= 0) src.append(string[i], (size_t)length[i]);
        else src.append(string[i]);
    }
    shader_free_ast(it->second);
    it->second.src = src;
    it->second.compiled = false;
    it->second.log.clear();
}
void glCompileShader(GLuint shader) {
    gles2_context *c = cur();
    if (!c) return;
    auto it = c->shaders.find(shader);
    if (it == c->shaders.end()) { set_err(*c, GL_INVALID_VALUE); return; }
    std::string err;
    it->second.compiled = shader_compile(*c, it->second, err);
    if (!it->second.compiled && err.empty()) err = "compile failed";
    it->second.log = err;
}
static size_t shader_refcount(const gles2_context &c, GLuint shader) {
    size_t n = 0;
    for (const auto &kv : c.programs)
        if (kv.second.vs == shader || kv.second.fs == shader) n++;
    return n;
}
/* GL semantics: a shader flagged for deletion is destroyed only when no
 * program still references it. */
static void sweep_pending_shaders(gles2_context &c) {
    std::vector<GLuint> gone;
    for (const auto &kv : c.shaders)
        if (kv.second.delete_pending && shader_refcount(c, kv.first) == 0)
            gone.push_back(kv.first);
    for (GLuint s : gone) {
        auto it = c.shaders.find(s);
        shader_free_ast(it->second);
        c.shaders.erase(it);
    }
}
void glDeleteShader(GLuint shader) {
    gles2_context *c = cur();
    if (!c) return;
    auto it = c->shaders.find(shader);
    if (it == c->shaders.end()) return;
    it->second.delete_pending = true;
    if (shader_refcount(*c, shader) == 0) {
        shader_free_ast(it->second);
        c->shaders.erase(it);
    }
}
GLboolean glIsShader(GLuint shader) {
    gles2_context *c = cur();
    return (c && c->shaders.count(shader)) ? GL_TRUE : GL_FALSE;
}
void glGetShaderiv(GLuint shader, GLenum pname, GLint *params) {
    gles2_context *c = cur();
    if (!c || !params) return;
    auto it = c->shaders.find(shader);
    if (it == c->shaders.end()) { set_err(*c, GL_INVALID_VALUE); return; }
    switch (pname) {
    case GL_SHADER_TYPE: *params = (GLint)it->second.type; break;
    case GL_COMPILE_STATUS: *params = it->second.compiled ? GL_TRUE : GL_FALSE; break;
    case GL_INFO_LOG_LENGTH:
        *params = it->second.log.empty() ? 0 : (GLint)(it->second.log.size() + 1);
        break;
    default: set_err(*c, GL_INVALID_ENUM); break;
    }
}
void glGetShaderInfoLog(GLuint shader, GLsizei bufsize, GLsizei *len,
                        GLchar *infolog) {
    gles2_context *c = cur();
    if (!c || bufsize < 0) return;
    auto it = c->shaders.find(shader);
    if (it == c->shaders.end()) { set_err(*c, GL_INVALID_VALUE); return; }
    const std::string &log = it->second.log;
    GLsizei n = (GLsizei)std::min((size_t)std::max(bufsize - 1, 0), log.size());
    if (infolog && n > 0) memcpy(infolog, log.data(), (size_t)n);
    if (infolog && bufsize > 0) infolog[n] = 0;
    if (len) *len = n;
}

GLuint glCreateProgram(void) {
    gles2_context *c = cur();
    if (!c) return 0;
    GLuint name = c->next_name++;
    c->programs[name];
    return name;
}
void glAttachShader(GLuint program, GLuint shader) {
    gles2_context *c = cur();
    if (!c) return;
    auto pit = c->programs.find(program);
    auto sit = c->shaders.find(shader);
    if (pit == c->programs.end() || sit == c->shaders.end()) {
        set_err(*c, GL_INVALID_VALUE);
        return;
    }
    if (sit->second.type == GL_VERTEX_SHADER) pit->second.vs = shader;
    else pit->second.fs = shader;
}
void glLinkProgram(GLuint program) {
    gles2_context *c = cur();
    if (!c) return;
    auto pit = c->programs.find(program);
    if (pit == c->programs.end()) { set_err(*c, GL_INVALID_VALUE); return; }
    GLProgram &p = pit->second;
    program_free_link(p);
    p.linked = false;
    auto vsit = c->shaders.find(p.vs);
    auto fsit = c->shaders.find(p.fs);
    if (vsit == c->shaders.end() || fsit == c->shaders.end()) {
        p.log = "link failed: vertex and fragment shaders must be attached";
        return;
    }
    if (!vsit->second.compiled || !fsit->second.compiled) {
        p.log = "link failed: shaders not compiled";
        return;
    }
    std::string err;
    bool ok = program_link(*c, p, vsit->second, fsit->second, err);
    p.log = ok ? "" : err;
    p.linked = ok;
}
void glUseProgram(GLuint program) {
    gles2_context *c = cur();
    if (!c) return;
    if (program != 0 && c->programs.find(program) == c->programs.end()) {
        set_err(*c, GL_INVALID_VALUE);
        return;
    }
    c->cur_program = program;
}
void glDeleteProgram(GLuint program) {
    gles2_context *c = cur();
    if (!c) return;
    auto it = c->programs.find(program);
    if (it == c->programs.end()) return;
    program_free_link(it->second);
    if (c->cur_program == program) c->cur_program = 0;
    c->programs.erase(it);
    sweep_pending_shaders(*c); /* release shaders that were waiting on this */
}
GLboolean glIsProgram(GLuint program) {
    gles2_context *c = cur();
    return (c && c->programs.count(program)) ? GL_TRUE : GL_FALSE;
}
void glGetProgramiv(GLuint program, GLenum pname, GLint *params) {
    gles2_context *c = cur();
    if (!c || !params) return;
    auto it = c->programs.find(program);
    if (it == c->programs.end()) { set_err(*c, GL_INVALID_VALUE); return; }
    switch (pname) {
    case GL_LINK_STATUS: *params = it->second.linked ? GL_TRUE : GL_FALSE; break;
    case GL_INFO_LOG_LENGTH:
        *params = it->second.log.empty() ? 0 : (GLint)(it->second.log.size() + 1);
        break;
    default: set_err(*c, GL_INVALID_ENUM); break;
    }
}
void glGetProgramInfoLog(GLuint program, GLsizei bufsize, GLsizei *len,
                         GLchar *infolog) {
    gles2_context *c = cur();
    if (!c || bufsize < 0) return;
    auto it = c->programs.find(program);
    if (it == c->programs.end()) { set_err(*c, GL_INVALID_VALUE); return; }
    const std::string &log = it->second.log;
    GLsizei n = (GLsizei)std::min((size_t)std::max(bufsize - 1, 0), log.size());
    if (infolog && n > 0) memcpy(infolog, log.data(), (size_t)n);
    if (infolog && bufsize > 0) infolog[n] = 0;
    if (len) *len = n;
}
GLint glGetUniformLocation(GLuint program, const GLchar *name) {
    gles2_context *c = cur();
    if (!c || !name) return -1;
    auto it = c->programs.find(program);
    if (it == c->programs.end()) { set_err(*c, GL_INVALID_VALUE); return -1; }
    if (!it->second.link_data) return -1;
    LinkData *ld = (LinkData *)it->second.link_data;
    std::string n(name);
    if (n.size() > 3 && n.compare(n.size() - 3, 3, "[0]") == 0)
        n.resize(n.size() - 3);
    for (const auto &u : ld->uniforms)
        if (u.name == n) return u.location;
    return -1;
}
GLint glGetAttribLocation(GLuint program, const GLchar *name) {
    gles2_context *c = cur();
    if (!c || !name) return -1;
    auto it = c->programs.find(program);
    if (it == c->programs.end()) { set_err(*c, GL_INVALID_VALUE); return -1; }
    if (!it->second.link_data) return -1;
    LinkData *ld = (LinkData *)it->second.link_data;
    for (const auto &a : ld->attribs)
        if (a.name == name) return a.location;
    return -1;
}

/* ------------------------------------------------------------------ */
/* Uniform setters                                                     */
/* ------------------------------------------------------------------ */

static LinkData *program_ld(gles2_context &c) {
    auto it = c.programs.find(c.cur_program);
    if (it == c.programs.end() || !it->second.link_data) return NULL;
    return (LinkData *)it->second.link_data;
}

static bool uniform_store(gles2_context &c, GLint location, const float *v,
                          int nfloats, GLint iv, bool sampler) {
    LinkData *ld = program_ld(c);
    if (!ld || location < 0 || location >= (int)ld->uniforms.size()) {
        set_err(c, GL_INVALID_OPERATION);
        return false;
    }
    const LinkData::UInfo &u = ld->uniforms[location];
    int want;
    bool is_sampler = u.type == gles2::V_SAMPLER;
    switch ((gles2::VType)u.type) {
    case gles2::V_FLOAT:
    case gles2::V_INT:
    case gles2::V_BOOL: want = 1; break;
    case gles2::V_VEC2: want = 2; break;
    case gles2::V_VEC3: want = 3; break;
    case gles2::V_VEC4: want = 4; break;
    case gles2::V_MAT4: want = 16; break;
    default: want = 1; break;
    }
    if (sampler != is_sampler) {
        set_err(c, GL_INVALID_OPERATION);
        return false;
    }
    if (!sampler && want != nfloats) {
        set_err(c, GL_INVALID_OPERATION);
        return false;
    }
    int base = u.location * 16;
    for (int i = 0; i < want; i++) ld->uniform_storage[base + i] = v[i];
    if (sampler) ld->sampler_units[location] = (GLuint)iv;
    return true;
}

void glUniform1i(GLint location, GLint x) {
    gles2_context *c = cur();
    if (!c) return;
    float v[4] = { (float)x, 0, 0, 0 };
    uniform_store(*c, location, v, 1, x, true);
}
void glUniform1f(GLint location, GLfloat x) {
    gles2_context *c = cur();
    if (!c) return;
    float v[4] = { x, 0, 0, 0 };
    uniform_store(*c, location, v, 1, 0, false);
}
void glUniform2f(GLint location, GLfloat x, GLfloat y) {
    gles2_context *c = cur();
    if (!c) return;
    float v[4] = { x, y, 0, 0 };
    uniform_store(*c, location, v, 2, 0, false);
}
void glUniform3f(GLint location, GLfloat x, GLfloat y, GLfloat z) {
    gles2_context *c = cur();
    if (!c) return;
    float v[4] = { x, y, z, 0 };
    uniform_store(*c, location, v, 3, 0, false);
}
void glUniform4f(GLint location, GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
    gles2_context *c = cur();
    if (!c) return;
    float v[4] = { x, y, z, w };
    uniform_store(*c, location, v, 4, 0, false);
}
void glUniformMatrix4fv(GLint location, GLsizei count, GLboolean transpose,
                        const GLfloat *value) {
    gles2_context *c = cur();
    if (!c) return;
    if (!value || count < 0) { set_err(*c, GL_INVALID_VALUE); return; }
    if (transpose != GL_FALSE) {
        /* subset: only transpose=false (column-major data, GL default) */
        set_err(*c, GL_INVALID_ENUM);
        return;
    }
    LinkData *ld = program_ld(*c);
    if (!ld || location < 0 || location >= (int)ld->uniforms.size()) {
        set_err(*c, GL_INVALID_OPERATION);
        return;
    }
    const LinkData::UInfo &u = ld->uniforms[location];
    if (u.type != gles2::V_MAT4) { set_err(*c, GL_INVALID_OPERATION); return; }
    int base = u.location * 16;
    for (int i = 0; i < 16 && i < 16 * count; i++)
        ld->uniform_storage[base + i] = value[i];
}

/* ------------------------------------------------------------------ */
/* Buffers                                                             */
/* ------------------------------------------------------------------ */

void glGenBuffers(GLsizei n, GLuint *buffers) {
    gles2_context *c = cur();
    if (!c || n < 0 || !buffers) { if (n > 0) set_err(*c, GL_INVALID_VALUE); return; }
    for (GLsizei i = 0; i < n; i++) buffers[i] = c->next_name++;
    for (GLsizei i = 0; i < n; i++) c->buffers[buffers[i]];
}
void glBindBuffer(GLenum target, GLuint buffer) {
    gles2_context *c = cur();
    if (!c) return;
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) {
        set_err(*c, GL_INVALID_ENUM);
        return;
    }
    if (buffer != 0 && c->buffers.find(buffer) == c->buffers.end()) {
        set_err(*c, GL_INVALID_VALUE);
        return;
    }
    if (target == GL_ARRAY_BUFFER) c->array_buffer = buffer;
    else c->element_buffer = buffer;
}
void glBufferData(GLenum target, GLsizeiptr size, const void *data,
                  GLenum usage) {
    gles2_context *c = cur();
    if (!c) return;
    if (usage != GL_STATIC_DRAW && usage != GL_DYNAMIC_DRAW &&
        usage != GL_STREAM_DRAW) {
        set_err(*c, GL_INVALID_ENUM);
        return;
    }
    if (size < 0) { set_err(*c, GL_INVALID_VALUE); return; }
    GLuint *bound = (target == GL_ARRAY_BUFFER) ? &c->array_buffer :
                    (target == GL_ELEMENT_ARRAY_BUFFER) ? &c->element_buffer : NULL;
    if (!bound) { set_err(*c, GL_INVALID_ENUM); return; }
    auto it = c->buffers.find(*bound);
    if (it == c->buffers.end()) { set_err(*c, GL_INVALID_OPERATION); return; }
    it->second.usage = usage;
    it->second.data.resize((size_t)size);
    if (data) memcpy(it->second.data.data(), data, (size_t)size);
}
void glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size,
                     const void *data) {
    gles2_context *c = cur();
    if (!c) return;
    if (offset < 0 || size < 0) { set_err(*c, GL_INVALID_VALUE); return; }
    GLuint *bound = (target == GL_ARRAY_BUFFER) ? &c->array_buffer :
                    (target == GL_ELEMENT_ARRAY_BUFFER) ? &c->element_buffer : NULL;
    if (!bound) { set_err(*c, GL_INVALID_ENUM); return; }
    auto it = c->buffers.find(*bound);
    if (it == c->buffers.end()) { set_err(*c, GL_INVALID_OPERATION); return; }
    if ((size_t)(offset + size) > it->second.data.size()) {
        set_err(*c, GL_INVALID_VALUE);
        return;
    }
    if (data) memcpy(it->second.data.data() + offset, data, (size_t)size);
}
void glDeleteBuffers(GLsizei n, const GLuint *buffers) {
    gles2_context *c = cur();
    if (!c || n < 0) { if (n < 0) set_err(*c, GL_INVALID_VALUE); return; }
    for (GLsizei i = 0; i < n; i++) {
        GLuint b = buffers[i];
        if (c->buffers.erase(b)) {
            if (c->array_buffer == b) c->array_buffer = 0;
            if (c->element_buffer == b) c->element_buffer = 0;
            for (auto &a : c->attribs)
                if (a.buffer == b) { a.buffer = 0; a.pointer = NULL; a.enabled = false; }
        }
    }
}
GLboolean glIsBuffer(GLuint buffer) {
    gles2_context *c = cur();
    return (c && c->buffers.count(buffer)) ? GL_TRUE : GL_FALSE;
}

/* ------------------------------------------------------------------ */
/* Vertex attributes                                                   */
/* ------------------------------------------------------------------ */

void glEnableVertexAttribArray(GLuint index) {
    gles2_context *c = cur();
    if (!c) return;
    if (index >= 16) { set_err(*c, GL_INVALID_VALUE); return; }
    c->attribs[index].enabled = true;
}
void glDisableVertexAttribArray(GLuint index) {
    gles2_context *c = cur();
    if (!c) return;
    if (index >= 16) { set_err(*c, GL_INVALID_VALUE); return; }
    c->attribs[index].enabled = false;
}
void glVertexAttribPointer(GLuint index, GLint size, GLenum type,
                           GLboolean normalized, GLsizei stride,
                           const void *pointer) {
    gles2_context *c = cur();
    if (!c) return;
    if (index >= 16) { set_err(*c, GL_INVALID_VALUE); return; }
    if (size < 1 || size > 4) { set_err(*c, GL_INVALID_VALUE); return; }
    if (type != GL_FLOAT && type != GL_UNSIGNED_BYTE && type != GL_FIXED) {
        set_err(*c, GL_INVALID_ENUM);
        return;
    }
    if (stride < 0) { set_err(*c, GL_INVALID_VALUE); return; }
    VertexAttrib &a = c->attribs[index];
    a.size = size;
    a.type = type;
    a.normalized = normalized != GL_FALSE;
    a.stride = stride;
    a.pointer = (const uint8_t *)pointer;
    a.buffer = c->array_buffer; /* capture current binding */
}

bool attrib_fetch(const gles2_context &c, int idx, int vertex_index,
                  float out[4], std::string &err) {
    const VertexAttrib &a = c.attribs[idx];
    if (!a.buffer) {
        err = "vertex attribute array is not in a buffer object";
        return false;
    }
    auto it = c.buffers.find(a.buffer);
    if (it == c.buffers.end()) {
        err = "vertex attribute buffer is gone";
        return false;
    }
    int comp_size = a.type == GL_FLOAT ? 4 : a.type == GL_FIXED ? 4 : 1;
    int row = a.stride ? a.stride : comp_size * a.size;
    /* ES2 with VBOs: `pointer` is a byte offset into the buffer */
    size_t off = (size_t)vertex_index * row + (size_t)(uintptr_t)a.pointer;
    size_t need = (size_t)comp_size * a.size;
    if (off + need > it->second.data.size()) {
        err = "vertex attribute buffer too small for draw range";
        return false;
    }
    const uint8_t *p = it->second.data.data() + off;
    for (int i = 0; i < 4; i++) out[i] = 0.0f;
    out[3] = 1.0f;
    if (a.type == GL_FLOAT) {
        for (int i = 0; i < a.size && i < 4; i++) out[i] = ((const float *)p)[i];
    } else if (a.type == GL_FIXED) {
        for (int i = 0; i < a.size && i < 4; i++)
            out[i] = ((const GLint *)p)[i] / 65536.0f;
    } else {
        for (int i = 0; i < a.size && i < 4; i++) {
            float v = p[i] / 255.0f;
            out[i] = a.normalized ? v : p[i];
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Textures                                                            */
/* ------------------------------------------------------------------ */

void glGenTextures(GLsizei n, GLuint *textures) {
    gles2_context *c = cur();
    if (!c || n < 0 || !textures) { if (n > 0) set_err(*c, GL_INVALID_VALUE); return; }
    for (GLsizei i = 0; i < n; i++) textures[i] = c->next_name++;
    for (GLsizei i = 0; i < n; i++) c->textures[textures[i]];
}
void glBindTexture(GLenum target, GLuint texture) {
    gles2_context *c = cur();
    if (!c) return;
    if (target != GL_TEXTURE_2D) { set_err(*c, GL_INVALID_ENUM); return; }
    if (texture != 0 && c->textures.find(texture) == c->textures.end()) {
        set_err(*c, GL_INVALID_VALUE);
        return;
    }
    c->tex_units[c->active_unit] = texture;
}
void glActiveTexture(GLenum texture) {
    gles2_context *c = cur();
    if (!c) return;
    if (texture < GL_TEXTURE0 || texture >= GL_TEXTURE0 + 32) {
        set_err(*c, GL_INVALID_ENUM);
        return;
    }
    c->active_unit = texture - GL_TEXTURE0;
}
static void teximage_format_bytes(GLenum format, GLenum type, int *out_bytes,
                                  bool *supported) {
    *supported = false;
    *out_bytes = 0;
    if (type != GL_UNSIGNED_BYTE) return;
    switch (format) {
    case GL_RGBA: *out_bytes = 4; *supported = true; break;
    case GL_RGB: *out_bytes = 3; *supported = true; break;
    case GL_LUMINANCE_ALPHA: *out_bytes = 2; *supported = true; break;
    case GL_LUMINANCE: case GL_ALPHA: *out_bytes = 1; *supported = true; break;
    }
}
static void store_texel(GLTexture &t, int x, int y, GLenum format,
                        const uint8_t *src) {
    uint8_t *dst = t.rgba.data() + ((size_t)y * t.w + x) * 4;
    switch (format) {
    case GL_RGBA:
        dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst[3] = src[3];
        break;
    case GL_RGB:
        dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst[3] = 255;
        break;
    case GL_LUMINANCE_ALPHA:
        dst[0] = dst[1] = dst[2] = src[0]; dst[3] = src[1];
        break;
    case GL_LUMINANCE:
        dst[0] = dst[1] = dst[2] = src[0]; dst[3] = 255;
        break;
    case GL_ALPHA:
        dst[0] = dst[1] = dst[2] = 0; dst[3] = src[0];
        break;
    }
}
void glTexImage2D(GLenum target, GLint level, GLint internalformat,
                  GLsizei width, GLsizei height, GLint border, GLenum format,
                  GLenum type, const void *pixels) {
    (void)internalformat; /* accepted and normalized, per subset scope */
    gles2_context *c = cur();
    if (!c) return;
    if (target != GL_TEXTURE_2D) { set_err(*c, GL_INVALID_ENUM); return; }
    if (level != 0 || border != 0) { set_err(*c, GL_INVALID_VALUE); return; }
    if (width < 0 || height < 0 || width > 4096 || height > 4096) {
        set_err(*c, GL_INVALID_VALUE);
        return;
    }
    GLuint bound = c->tex_units[c->active_unit];
    auto it = c->textures.find(bound);
    if (it == c->textures.end() || bound == 0) {
        set_err(*c, GL_INVALID_OPERATION);
        return;
    }
    int bytes;
    bool supported;
    teximage_format_bytes(format, type, &bytes, &supported);
    if (!supported) { set_err(*c, GL_INVALID_ENUM); return; }
    GLTexture &t = it->second;
    t.w = width;
    t.h = height;
    t.rgba.assign((size_t)width * height * 4, 0);
    if (pixels) {
        const uint8_t *src = (const uint8_t *)pixels;
        for (int y = 0; y < height; y++)
            for (int x = 0; x < width; x++)
                store_texel(t, x, y, format, src + ((size_t)y * width + x) * bytes);
    }
}
void glTexParameteri(GLenum target, GLenum pname, GLint param) {
    gles2_context *c = cur();
    if (!c) return;
    if (target != GL_TEXTURE_2D) { set_err(*c, GL_INVALID_ENUM); return; }
    GLuint bound = c->tex_units[c->active_unit];
    auto it = c->textures.find(bound);
    if (it == c->textures.end() || bound == 0) {
        set_err(*c, GL_INVALID_OPERATION);
        return;
    }
    GLTexture &t = it->second;
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER: t.min_filter = param; break;
    case GL_TEXTURE_MAG_FILTER: t.mag_filter = param; break;
    case GL_TEXTURE_WRAP_S: t.wrap_s = param; break;
    case GL_TEXTURE_WRAP_T: t.wrap_t = param; break;
    default: set_err(*c, GL_INVALID_ENUM); return;
    }
    if (param != GL_NEAREST && param != GL_LINEAR && param != GL_REPEAT &&
        param != GL_CLAMP_TO_EDGE) {
        set_err(*c, GL_INVALID_ENUM);
        return;
    }
}
void glDeleteTextures(GLsizei n, const GLuint *textures) {
    gles2_context *c = cur();
    if (!c || n < 0) { if (n < 0) set_err(*c, GL_INVALID_VALUE); return; }
    for (GLsizei i = 0; i < n; i++) {
        if (c->textures.erase(textures[i])) {
            for (auto &u : c->tex_units)
                if (u == textures[i]) u = 0;
        }
    }
}
GLboolean glIsTexture(GLuint texture) {
    gles2_context *c = cur();
    return (c && c->textures.count(texture)) ? GL_TRUE : GL_FALSE;
}

/* ------------------------------------------------------------------ */
/* Renderbuffers and framebuffers                                      */
/* ------------------------------------------------------------------ */

void glGenRenderbuffers(GLsizei n, GLuint *rbs) {
    gles2_context *c = cur();
    if (!c || n < 0 || !rbs) { if (n > 0) set_err(*c, GL_INVALID_VALUE); return; }
    for (GLsizei i = 0; i < n; i++) rbs[i] = c->next_name++;
    for (GLsizei i = 0; i < n; i++) c->renderbuffers[rbs[i]];
}
void glBindRenderbuffer(GLenum target, GLuint rb) {
    gles2_context *c = cur();
    if (!c) return;
    if (target != GL_RENDERBUFFER) { set_err(*c, GL_INVALID_ENUM); return; }
    if (rb != 0 && c->renderbuffers.find(rb) == c->renderbuffers.end()) {
        set_err(*c, GL_INVALID_VALUE);
        return;
    }
    c->cur_color_rb = rb;
}
void glRenderbufferStorage(GLenum target, GLenum internalformat,
                           GLsizei width, GLsizei height) {
    gles2_context *c = cur();
    if (!c) return;
    if (target != GL_RENDERBUFFER) { set_err(*c, GL_INVALID_ENUM); return; }
    if (width <= 0 || height <= 0) { set_err(*c, GL_INVALID_VALUE); return; }
    auto it = c->renderbuffers.find(c->cur_color_rb);
    if (it == c->renderbuffers.end()) { set_err(*c, GL_INVALID_OPERATION); return; }
    GLRenderbuffer &rb = it->second;
    bool color_fmt = (internalformat == GL_RGBA8 || internalformat == GL_RGB5_A1 ||
                      internalformat == GL_RGBA4 || internalformat == GL_RGB565);
    if (!color_fmt && internalformat != GL_DEPTH_COMPONENT16) {
        set_err(*c, GL_INVALID_ENUM);
        return;
    }
    /* subset normalization: every color format stores RGBA8888 internally */
    rb.attached = NULL;
    rb.drawable_fb = NULL;
    rb.is_depth = !color_fmt;
    rb.w = width;
    rb.h = height;
    if (rb.is_depth) {
        rb.depth.assign((size_t)width * height, 1.0f);
        rb.color.clear();
    } else {
        rb.color.assign((size_t)width * height * 4, 0);
        rb.depth.clear();
    }
}
void glDeleteRenderbuffers(GLsizei n, const GLuint *rbs) {
    gles2_context *c = cur();
    if (!c || n < 0) { if (n < 0) set_err(*c, GL_INVALID_VALUE); return; }
    for (GLsizei i = 0; i < n; i++) {
        if (c->renderbuffers.erase(rbs[i])) {
            if (c->cur_color_rb == rbs[i]) c->cur_color_rb = 0;
            for (auto &kv : c->framebuffers) {
                if (kv.second.color_rb == rbs[i]) kv.second.color_rb = 0;
                if (kv.second.depth_rb == rbs[i]) kv.second.depth_rb = 0;
            }
        }
    }
}
GLboolean glIsRenderbuffer(GLuint rb) {
    gles2_context *c = cur();
    return (c && c->renderbuffers.count(rb)) ? GL_TRUE : GL_FALSE;
}

void glGenFramebuffers(GLsizei n, GLuint *fbs) {
    gles2_context *c = cur();
    if (!c || n < 0 || !fbs) { if (n > 0) set_err(*c, GL_INVALID_VALUE); return; }
    for (GLsizei i = 0; i < n; i++) fbs[i] = c->next_name++;
    for (GLsizei i = 0; i < n; i++) c->framebuffers[fbs[i]];
}
void glBindFramebuffer(GLenum target, GLuint fb) {
    gles2_context *c = cur();
    if (!c) return;
    if (target != GL_FRAMEBUFFER) { set_err(*c, GL_INVALID_ENUM); return; }
    if (fb != 0 && c->framebuffers.find(fb) == c->framebuffers.end()) {
        set_err(*c, GL_INVALID_VALUE);
        return;
    }
    c->cur_fbo = fb;
}
void glFramebufferRenderbuffer(GLenum target, GLenum attachment,
                               GLenum renderbuffertarget, GLuint renderbuffer) {
    gles2_context *c = cur();
    if (!c) return;
    if (target != GL_FRAMEBUFFER || renderbuffertarget != GL_RENDERBUFFER) {
        set_err(*c, GL_INVALID_ENUM);
        return;
    }
    if (attachment != GL_COLOR_ATTACHMENT0 && attachment != GL_DEPTH_ATTACHMENT) {
        set_err(*c, GL_INVALID_ENUM);
        return;
    }
    auto fit = c->framebuffers.find(c->cur_fbo);
    if (fit == c->framebuffers.end()) { set_err(*c, GL_INVALID_OPERATION); return; }
    if (renderbuffer != 0 &&
        c->renderbuffers.find(renderbuffer) == c->renderbuffers.end()) {
        set_err(*c, GL_INVALID_OPERATION);
        return;
    }
    bool want_depth = attachment == GL_DEPTH_ATTACHMENT;
    if (renderbuffer != 0) {
        const GLRenderbuffer &rb = c->renderbuffers[renderbuffer];
        if (rb.is_depth != want_depth) { set_err(*c, GL_INVALID_OPERATION); return; }
    }
    if (want_depth) fit->second.depth_rb = renderbuffer;
    else fit->second.color_rb = renderbuffer;
}
void glFramebufferTexture2D(GLenum target, GLenum attachment,
                            GLenum textarget, GLuint texture, GLint level) {
    gles2_context *c = cur();
    if (!c) return;
    if (target != GL_FRAMEBUFFER || textarget != GL_TEXTURE_2D) {
        set_err(*c, GL_INVALID_ENUM);
        return;
    }
    if (attachment != GL_COLOR_ATTACHMENT0) { set_err(*c, GL_INVALID_ENUM); return; }
    if (level != 0) { set_err(*c, GL_INVALID_VALUE); return; }
    auto fit = c->framebuffers.find(c->cur_fbo);
    if (fit == c->framebuffers.end()) { set_err(*c, GL_INVALID_OPERATION); return; }
    if (texture != 0 && c->textures.find(texture) == c->textures.end()) {
        set_err(*c, GL_INVALID_OPERATION);
        return;
    }
    fit->second.color_tex = texture;
}
GLenum glCheckFramebufferStatus(GLenum target) {
    gles2_context *c = cur();
    if (!c) return GL_FRAMEBUFFER_UNSUPPORTED;
    if (target != GL_FRAMEBUFFER) { set_err(*c, GL_INVALID_ENUM); return 0; }
    if (c->cur_fbo == 0) return GL_FRAMEBUFFER_COMPLETE; /* default target */
    auto fit = c->framebuffers.find(c->cur_fbo);
    if (fit == c->framebuffers.end()) return GL_FRAMEBUFFER_UNSUPPORTED;
    const GLFramebuffer &fb = fit->second;
    bool has_color = false;
    if (fb.color_rb) {
        auto rit = c->renderbuffers.find(fb.color_rb);
        if (rit != c->renderbuffers.end() &&
            (rit->second.attached || !rit->second.color.empty()))
            has_color = true;
    }
    if (fb.color_tex) {
        auto tit = c->textures.find(fb.color_tex);
        if (tit != c->textures.end() && !tit->second.rgba.empty()) has_color = true;
    }
    if (!has_color) return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
    if (fb.color_rb && fb.color_tex) return GL_FRAMEBUFFER_UNSUPPORTED;
    return GL_FRAMEBUFFER_COMPLETE;
}
void glDeleteFramebuffers(GLsizei n, const GLuint *fbs) {
    gles2_context *c = cur();
    if (!c || n < 0) { if (n < 0) set_err(*c, GL_INVALID_VALUE); return; }
    for (GLsizei i = 0; i < n; i++) {
        if (c->framebuffers.erase(fbs[i]) && c->cur_fbo == fbs[i]) c->cur_fbo = 0;
    }
}
GLboolean glIsFramebuffer(GLuint fb) {
    gles2_context *c = cur();
    return (c && c->framebuffers.count(fb)) ? GL_TRUE : GL_FALSE;
}

/* ------------------------------------------------------------------ */
/* readPixels                                                          */
/* ------------------------------------------------------------------ */

void glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height,
                  GLenum format, GLenum type, void *pixels) {
    gles2_context *c = cur();
    if (!c) return;
    if (format != GL_RGBA || type != GL_UNSIGNED_BYTE) {
        set_err(*c, GL_INVALID_ENUM);
        return;
    }
    if (width < 0 || height < 0 || !pixels) {
        set_err(*c, GL_INVALID_VALUE);
        return;
    }
    int w, h;
    bool has_depth;
    float *depth;
    uint8_t *color8;
    size_t stride;
    fb_dimensions(*c, w, h, has_depth, &depth, &color8, &stride);
    if (!color8) { set_err(*c, GL_INVALID_OPERATION); return; }
    for (GLsizei row = 0; row < height; row++) {
        for (GLsizei col = 0; col < width; col++) {
            int sx = x + col, sy = y + row;
            uint8_t *dst = (uint8_t *)pixels + ((size_t)row * width + col) * 4;
            if (sx < 0 || sy < 0 || sx >= w || sy >= h) {
                dst[0] = dst[1] = dst[2] = dst[3] = 0;
                continue;
            }
            /* window y is bottom-up: memory row = h-1-y */
            const uint8_t *src =
                color8 + (size_t)(h - 1 - sy) * stride + sx * 4;
            memcpy(dst, src, 4);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Draw dispatch                                                       */
/* ------------------------------------------------------------------ */

void glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    gles2_context *c = cur();
    if (!c) return;
    if (first < 0 || count < 0) { set_err(*c, GL_INVALID_VALUE); return; }
    if (mode != GL_TRIANGLES && mode != GL_TRIANGLE_STRIP &&
        mode != GL_TRIANGLE_FAN && mode != GL_POINTS && mode != GL_LINES &&
        mode != GL_LINE_STRIP && mode != GL_LINE_LOOP) {
        set_err(*c, GL_INVALID_ENUM);
        return;
    }
    std::string err;
    if (!draw(*c, mode, first, count, NULL, err))
        set_err(*c, GL_INVALID_OPERATION);
}
void glDrawElements(GLenum mode, GLsizei count, GLenum type,
                    const void *indices) {
    gles2_context *c = cur();
    if (!c) return;
    if (count < 0) { set_err(*c, GL_INVALID_VALUE); return; }
    if (type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_BYTE) {
        set_err(*c, GL_INVALID_ENUM);
        return;
    }
    if (indices == NULL) { set_err(*c, GL_INVALID_OPERATION); return; }
    if (c->element_buffer == 0) {
        /* client-side index arrays are not supported by the subset */
        set_err(*c, GL_INVALID_OPERATION);
        return;
    }
    if (mode != GL_TRIANGLES && mode != GL_TRIANGLE_STRIP &&
        mode != GL_TRIANGLE_FAN) {
        set_err(*c, GL_INVALID_ENUM);
        return;
    }
    auto it = c->buffers.find(c->element_buffer);
    if (it == c->buffers.end()) { set_err(*c, GL_INVALID_OPERATION); return; }
    const uint8_t *base = it->second.data.data();
    size_t total = it->second.data.size();
    std::vector<GLuint> idx((size_t)count);
    size_t esz = type == GL_UNSIGNED_SHORT ? 2 : 1;
    /* indices is an offset into the element buffer in ES2 */
    size_t start = (size_t)(uintptr_t)indices;
    for (GLsizei i = 0; i < count; i++) {
        size_t off = start + (size_t)i * esz;
        if (off + esz > total) { set_err(*c, GL_INVALID_OPERATION); return; }
        idx[i] = type == GL_UNSIGNED_SHORT
                     ? (GLuint)(base[off] | (base[off + 1] << 8))
                     : (GLuint)base[off];
    }
    std::string err;
    if (!draw(*c, mode, 0, count, &idx, err))
        set_err(*c, GL_INVALID_OPERATION);
}
