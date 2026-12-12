/* gles2_int.h — internal object model shared by the GLES subset files.
 *
 * Layout: the context and object-model structs are GLOBAL-scope (gles2.h
 * declares `typedef struct gles2_context gles2_context;` at global scope).
 * The stage-runner functions live in namespace gles2. Entry points with C
 * linkage are declared extern "C" at global scope. */
#ifndef GFX_GLES2_INT_H
#define GFX_GLES2_INT_H

#include "gles2.h"
#include "gfx.h"

#include <map>
#include <string>
#include <vector>

/* EAGL/entry bridges (C linkage, defined in gles2.cpp) */
extern "C" {
void gles2_context_set_default_surface(gles2_context *c, gfx_surface *s);
bool gles2_rb_attach_surface(gles2_context *c, GLuint rb, gfx_surface *s);
gfx_surface *gles2_rb_surface(gles2_context *c, GLuint rb);
}

struct GLBuffer {
    std::vector<uint8_t> data;
    GLenum usage = GL_STATIC_DRAW;
};

struct GLTexture {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba; /* RGBA8888, w*h*4 */
    GLint min_filter = GL_NEAREST_MIPMAP_LINEAR; /* GL defaults */
    GLint mag_filter = GL_LINEAR;
    GLint wrap_s = GL_REPEAT;
    GLint wrap_t = GL_REPEAT;
    bool complete() const {
        return w > 0 && h > 0 && !rgba.empty() &&
               (min_filter == GL_NEAREST || min_filter == GL_LINEAR);
    }
};

struct GLRenderbuffer {
    int w = 0, h = 0;
    bool is_depth = false;
    std::vector<uint8_t> color;   /* RGBA8888 when !is_depth */
    std::vector<float> depth;     /* when is_depth */
    gfx_surface *attached = NULL; /* EAGL drawable back buffer (borrowed) */
    void *drawable_fb = NULL;     /* owning gfx_framebuffer, for present */
    uint64_t attached_generation = 0; /* fb generation at attach time */
};

struct GLFramebuffer {
    GLuint color_rb = 0;
    GLuint color_tex = 0;
    GLuint depth_rb = 0;
};

/* Vertex stage produced values for one vertex. */
struct VSOut {
    float pos[4] = {0, 0, 0, 1};
    std::vector<float> varyings; /* packed, program->varying_count floats */
};

struct GLShader {
    GLenum type = GL_NONE;
    std::string src;
    bool compiled = false;
    std::string log;
    bool delete_pending = false; /* GL: deletion is deferred while attached */
    void *ast = NULL; /* gles2_shader.cpp-owned */
};

struct GLProgram {
    GLuint vs = 0, fs = 0;
    bool linked = false;
    std::string log;
    void *link_data = NULL; /* gles2_shader.cpp-owned (LinkData) */
    int varying_count = 0;
};

struct VertexAttrib {
    bool enabled = false;
    GLint size = 4;
    GLenum type = GL_FLOAT;
    bool normalized = false;
    GLsizei stride = 0;
    const uint8_t *pointer = NULL;
    GLuint buffer = 0; /* VBO name the pointer was bound to */
};

struct gles2_context {
    int api = 2;
    GLuint next_name = 1;

    std::map<GLuint, GLBuffer> buffers;
    std::map<GLuint, GLTexture> textures;
    std::map<GLuint, GLShader> shaders;
    std::map<GLuint, GLProgram> programs;
    std::map<GLuint, GLRenderbuffer> renderbuffers;
    std::map<GLuint, GLFramebuffer> framebuffers;

    GLuint array_buffer = 0;
    GLuint element_buffer = 0;
    VertexAttrib attribs[16];

    GLuint tex_units[32] = {0};
    int active_unit = 0;

    GLuint cur_program = 0;
    GLuint cur_fbo = 0;
    GLuint cur_color_rb = 0;
    GLuint cur_depth_rb = 0;

    bool cap_blend = false, cap_depth = false;
    GLenum blend_s = GL_ONE, blend_d = GL_ZERO; /* GL defaults */

    GLfloat clear_color[4] = {0, 0, 0, 0};
    GLfloat clear_depth = 1.0f;

    GLint viewport[4] = {0, 0, 0, 0};

    GLenum error = GL_NO_ERROR;

    /* Default framebuffer (surface borrowed from EAGL drawable / test host). */
    gfx_surface *default_surface = NULL;
    std::vector<float> default_depth; /* w*h, sized on demand */

    size_t object_count() const {
        return buffers.size() + textures.size() + shaders.size() +
               programs.size() + renderbuffers.size() + framebuffers.size();
    }
};

namespace gles2 {

/* GLSL value types — shared by the shader interpreter and uniform storage. */
enum VType {
    V_VOID = 0, V_FLOAT, V_INT, V_BOOL, V_VEC2, V_VEC3, V_VEC4, V_MAT4,
    V_SAMPLER
};

/* defined in gles2_shader.cpp */
bool shader_compile(gles2_context &c, GLShader &s, std::string &err);
void shader_free_ast(GLShader &s);
struct LinkData {
    struct UInfo {
        std::string name;
        int type; /* 0 float,1 vec2,2 vec3,3 vec4,4 mat4,5 int,6 bool,7 sampler */
        int location;
    };
    struct AInfo {
        std::string name;
        int location;
        int type; /* 1 vec2,2 vec3,3 vec4 */
    };
    std::vector<UInfo> uniforms;
    std::vector<AInfo> attribs;
    std::vector<float> uniform_storage; /* packed values */
    std::vector<GLuint> sampler_units;  /* per sampler uniform */
    std::map<std::string, int> varying_offsets; /* VS declaration order */
};
bool program_link(gles2_context &c, GLProgram &p, GLShader &vs, GLShader &fs,
                  std::string &err);
void program_free_link(GLProgram &p);
/* Execute the vertex stage for one absolute vertex index. */
bool vs_run(gles2_context &c, GLProgram &p, int vertex_index, VSOut &out,
            std::string &err);
/* Execute the fragment stage. varyings = interpolated values. */
bool fs_run(gles2_context &c, GLProgram &p, const float *varyings,
            float frag_x, float frag_y, float frag_z, float *rgba_out,
            bool *discarded, std::string &err);

/* defined in gles2_raster.cpp */
bool draw(gles2_context &c, GLenum mode, GLint first, GLsizei count,
          const std::vector<GLuint> *indices, std::string &err);
/* current draw-target description (color + depth); non-const on purpose */
void fb_dimensions(gles2_context &c, int &w, int &h, bool &has_depth,
                   float **depth_buf, uint8_t **color8, size_t *color_stride);
/* write one RGBA pixel into the current draw target */
void fb_put(gles2_context &c, int x, int y, const float rgba[4]);
bool fb_read(gles2_context &c, int x, int y, float rgba[4]);

} /* namespace gles2 */

/* defined in gles2.cpp at global scope; used by the vertex stage */
bool attrib_fetch(const gles2_context &c, int idx, int vertex_index,
                  float out[4], std::string &err);

#endif /* GFX_GLES2_INT_H */
