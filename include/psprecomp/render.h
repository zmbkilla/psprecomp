/* psprecomp � render backend interface. See docs/RENDERER.md.
 *
 * Display-list *interpretation* has one implementation (src/hle/ge.c);
 * *presentation* is pluggable. The split matters because the software
 * rasterizer is the oracle every other backend is checked against, and it has
 * to keep working on a machine with no GPU.
 *
 * Primitives arrive assembled � vertex format decoding happens once, in the
 * interpreter, rather than being duplicated (and mis-duplicated) per backend.
 */
#ifndef PSPRECOMP_RENDER_H
#define PSPRECOMP_RENDER_H

#include <stdint.h>
#include <stdio.h>

/* A vertex after format decoding: screen space, colour resolved.
 * Texture coordinates extend this rather than replacing it. */
typedef struct {
    int      x, y;
    uint32_t rgba;
} psp_vertex;

/* GE primitive types, from the PRIM argument's type field. */
enum {
    PSP_PRIM_POINTS = 0,
    PSP_PRIM_LINES,
    PSP_PRIM_LINE_STRIP,
    PSP_PRIM_TRIANGLES,
    PSP_PRIM_TRIANGLE_STRIP,
    PSP_PRIM_TRIANGLE_FAN,
    PSP_PRIM_SPRITES
};

typedef struct {
    const char *name;

    int  (*init)(int width, int height);
    void (*shutdown)(void);

    /* GE_FBP / GE_FBW: the framebuffer being drawn into. */
    void (*set_target)(uint32_t addr, uint32_t stride, int fmt);

    /* One assembled primitive. `count` vertices, already in screen space. */
    void (*draw)(int prim, const psp_vertex *v, int count);

    /* End of a display list � a natural point to flush batched work. */
    void (*finish)(void);

    /* sceDisplaySetFrameBuf � show what has accumulated. */
    void (*present)(void);
} psp_render_backend;

/* Select a backend by name ("software", "null", ...). Returns 0 on success,
 * -1 if the name is unknown, leaving the current backend in place. */
int psp_render_select(const char *name);

/* The active backend. Never NULL � defaults to software. */
const psp_render_backend *psp_render_current(void);

/* Backends provided by the runtime. */
extern const psp_render_backend psp_render_software;
extern const psp_render_backend psp_render_null;

/* Pixels written by the active backend -- the proof of life during bring-up. */
uint64_t psp_render_pixels(void);
void     psp_render_reset_pixels(void);

/* ---- hardware rasterizer backend ---------------------------------------------
 *
 * The GE pipeline in src/hle/gpu.c does vertex work on the CPU (decoding,
 * transforms, near-plane clipping, culling). With a hardware backend
 * installed, it hands each draw over as a triangle list in screen space plus
 * the decoded draw state, instead of rasterizing in software -- or, for
 * transformed triangles and a backend with draw_tl, hands over the game's
 * vertex bytes and leaves the vertex work to the GPU (psp_gpu_tl). The backend owns
 * any copy of VRAM it keeps on the GPU and must keep emulated VRAM coherent
 * through sync_vram / vram_written. */

typedef struct {
    float x, y;            /* screen pixels (pixel centres at +0.5) */
    float z;               /* depth 0..65535 */
    float rhw;             /* 1/w (1 in through mode) */
    float u, v;            /* texel coordinates */
    float r, g, b, a;      /* 0..255 */
    float fog;             /* fog factor 0..1: 1 the colour as drawn, 0 all fog colour */
} psp_gpu_vertex;

typedef struct {
    uint32_t fb_addr, fb_stride;      /* colour buffer (VRAM address, pixels per row) */
    int      fb_fmt;                  /* 0 5650, 1 5551, 2 4444, 3 8888 */
    uint32_t zb_addr, zb_stride;      /* depth buffer; zb_stride 0 = none */
    int      sx0, sy0, sx1, sy1;      /* scissor, inclusive */
    int      clear;                   /* clear mode */
    uint32_t clear_which;             /* 1 colour, 2 alpha/stencil, 4 depth */
    int      tex;                     /* texturing on */
    uint32_t tex_addr, tex_w, tex_h, tex_bufw;
    int      tex_psm, tex_swz;
    uint64_t tex_key;                 /* identifies format, size and CLUT state */
    int      tex_linear, tex_clamp_u, tex_clamp_v;
    int      tfunc, trgba, tdbl;
    uint32_t env;                     /* texture environment colour, 0xBBGGRR */
    int      atest; int afunc; uint32_t aref, amask;
    int      ztest; int zfunc; int zwrite;
    int      blend; int bsrc, bdst, beq; uint32_t fixa, fixb;
    uint32_t mask_rgb, mask_a;        /* write masks: set bits are preserved */
    int      fog;                     /* fog on: rgb = lerp(fog_color, rgb, the vertices' fog factor), after texturing */
    uint32_t fog_color;               /* 0xBBGGRR */
    int      through;                 /* through mode: 2D, screen coordinates (UI, sprites) */
} psp_gpu_state;

/* A transformed triangle draw with the vertex work left to the GPU (draw_tl):
 * the game's own vertex bytes, a triangle list of indices into them, and the
 * GE state the vertex stage needs. The backend's vertex shader decodes each
 * vertex (the format is the GE's vertex type, below), skins, transforms,
 * lights and maps its texture coordinates exactly as gpu.c's psp_gpu_prim
 * does on the CPU, and projects it through the viewport onto the target. It
 * clips (no near / far depth clipping: depth clamped, as the GE's 0..65535)
 * and culls itself.
 *
 * The vertex bytes: vertex i starts at byte `misalign + i * stride` of
 * `vdata` (`vdata` is word aligned and `vbytes` a multiple of 4, so a shader
 * reads 32-bit words). The uniforms are PSP_TL_NU vec4s and PSP_TL_NI ivec4s,
 * laid out as the PSP_TL_U_* / PSP_TL_I_* indices say. */
enum {
    PSP_TL_U_WORLD = 0,      /* 3 rows of the 4x3 world matrix: out.k = dot(row k, (p, 1)) */
    PSP_TL_U_VIEW = 3,       /* 3 rows */
    PSP_TL_U_PROJ = 6,       /* 4 rows of the 4x4 projection */
    PSP_TL_U_TGEN = 10,      /* 3 rows of the texture-generation matrix */
    PSP_TL_U_BONES = 13,     /* 8 bones x 3 rows */
    PSP_TL_U_VSCALE = 37,    /* viewport scale x, y, z */
    PSP_TL_U_VCENTRE = 38,   /* viewport centre minus the screen offset: x, y; centre z */
    PSP_TL_U_UV = 39,        /* UV scale u, v, offset u, v (scale 1, 1 when both are 0) */
    PSP_TL_U_TEXSIZE = 40,   /* level 0 width, height */
    PSP_TL_U_EMISSIVE = 41,  /* material colours, 0..1: emissive rgb */
    PSP_TL_U_AMBIENT = 42,   /* ambient rgba (also the colour of vertices without one) */
    PSP_TL_U_DIFFUSE = 43,
    PSP_TL_U_SPECULAR = 44,
    PSP_TL_U_GLOBAL = 45,    /* global ambient rgba */
    PSP_TL_U_SHINE = 46,     /* x: shininess */
    PSP_TL_U_LIGHTS = 47,    /* 4 lights x 8: pos, dir, att, ambient, diffuse, specular, (spot exp, spot cutoff) */
    PSP_TL_U_SHADE = 79,     /* the shade-map lights' unit directions, u then v (2 rows) */
    PSP_TL_U_FOG = 81,       /* fog: x FOG1 (far), y FOG2 (1 / (far - near)); factor = clamp((x + view z) * y, 0, 1) */
    PSP_TL_NU = 82
};
enum {
    PSP_TL_I_LAYOUT0 = 0,    /* stride, misalign, vertex type, weight count */
    PSP_TL_I_LAYOUT1 = 1,    /* byte offsets in the vertex (-1 = none): weights, texture, colour, normal */
    PSP_TL_I_LAYOUT2 = 2,    /* position offset, flags (PSP_TL_F_*), texture map mode, projection source */
    PSP_TL_I_LIGHT = 3,      /* x: per light (byte l) enabled | type << 1 | components << 3; y: material update bits */
    PSP_TL_NI = 4
};
enum { PSP_TL_F_LIT = 1, PSP_TL_F_SKIN = 2, PSP_TL_F_REVERSE_NORMALS = 4 };

typedef struct {
    const uint8_t  *vdata;
    uint32_t        vbytes;
    const uint32_t *idx;            /* triangle list: vertex numbers, 3 per triangle */
    int             nidx;
    uint32_t        nverts;         /* vertices in vdata (every index is below this) */
    const float    *u;              /* PSP_TL_NU x 4 */
    const int32_t  *i;              /* PSP_TL_NI x 4 */
    int             cull;           /* 0 none; drop triangles whose screen-space signed area,
                                     * (b-a) x (c-a) with y down, is 1: > 0, 2: < 0 */
} psp_gpu_tl;

typedef struct {
    const char *name;
    /* Draw a triangle list. Returns 0 on success; nonzero makes the caller
     * rasterize this draw in software instead. */
    int  (*draw)(const psp_gpu_state *st, const psp_gpu_vertex *v, int nverts);
    /* Bring emulated VRAM up to date for [addr, addr+bytes) (CPU or display
     * is about to read it). */
    void (*sync_vram)(uint32_t addr, uint32_t bytes);
    /* Emulated VRAM in [addr, addr+bytes) was written outside the backend. */
    void (*vram_written)(uint32_t addr, uint32_t bytes);
    /* Nonzero: the backend keeps VRAM coherent on every CPU access itself
     * (psp_mem_set_vram_hook), so a GE sync needs no flush. */
    int  coherent_on_access;
    /* A transformed triangle draw with the vertex work on the GPU (psp_gpu_tl
     * above); NULL when the backend has none. Returns 0 on success; nonzero
     * makes the caller do the vertex work on the CPU and call draw(). */
    int  (*draw_tl)(const psp_gpu_state *st, const psp_gpu_tl *tl);
} psp_gpu_backend;

void psp_gpu_set_backend(const psp_gpu_backend *be);   /* NULL = software */

/* Vertex work for transformed triangles on the GPU when the backend can
 * (draw_tl): on by default; 0 keeps it all on the CPU (A/B testing). */
void psp_gpu_set_gpu_transform(int on);
/* Positions for a block of guest vertices: `nverts` vertices of `stride` bytes
 * from `addr` whose positions are 16-bit get `pos` (3 floats a vertex, in the
 * same normalized units, value / 32768) when the GPU path draws them: models
 * the host built keep full precision while the guest data stays as the game
 * reads it. `pos` stays the caller's until psp_gpu_pos_override_clear. */
void psp_gpu_pos_override_add(uint32_t addr, uint32_t stride, uint32_t nverts, const float *pos);
void psp_gpu_pos_override_clear(void);
/* 1 when `addr` lies in a block given to psp_gpu_pos_override_add. */
int psp_gpu_pos_override_has(uint32_t addr);
/* Diagnostics: called at each draw (PRIM) with its vertex address, vertex
 * count, vertex type, index address (if indexed) and texture address. NULL: off. */
void psp_gpu_set_prim_hook(void (*fn)(uint32_t vaddr, uint32_t count, uint32_t vt, uint32_t iaddr, uint32_t tex));
int  psp_gpu_gpu_transform(void);
const psp_gpu_backend *psp_gpu_get_backend(void);

/* GE sync point (sceGeDrawSync/ListSync): bring emulated VRAM up to date with
 * the hardware backend's render targets, and have the targets re-check VRAM
 * for CPU writes before their next draw. No-op for the software rasterizer. */
void psp_gpu_cpu_sync(void);

/* Diagnostics: describe every draw of the next whole frame (target, vertex
 * format, state, first vertices) into the text file `path`. */
void psp_gpu_dump_next_frame(const char *path);
/* The file that frame is being written to, while it is; NULL otherwise. A
 * backend adds its own lines there (what it did for those draws). */
FILE *psp_gpu_dump_out(void);

/* For backends: decode the current texture (level 0, as the draw state
 * describes it) into tex_w*tex_h RGBA8 pixels, 0xAABBGGRR. */
void psp_gpu_decode_texture(uint32_t *out);
/* For backends: a hash of the current texture's bytes (and CLUT). */
uint64_t psp_gpu_texture_hash(void);

#endif