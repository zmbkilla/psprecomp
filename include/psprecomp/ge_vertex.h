/* psprecomp — the GE's per-vertex stages: skinning, lighting and texture
 * coordinate generation.
 *
 * These run on the decoded vertex before projection, and they are the same
 * for every backend: a backend receives vertices that are already skinned,
 * lit and carry their final texture coordinates. Keeping them here, as pure
 * functions of the register file, means a new backend (or a GPU vertex
 * shader port) has one reference to match, and the tests exercise them
 * without a display list.
 *
 * Sources. The GE command numbers and how their arguments are packed are
 * pspsdk's sceGu (BSD): guInternal.h's LIGHT_ENABLE0 0x18, MATERIAL_COLOR
 * 0x53 .. AMBIENT_LIGHT_ALPHA 0x5D, LIGHT_TYPE0 0x5F, LIGHT0_X 0x63,
 * LIGHT0_DIRECTION_X 0x6F, the attenuations 0x7B / 0x87 / 0x8B, the light
 * colours 0x8F.., TEX_SHADE_MAPPING 0xC1; sceGuLight packs the light's kind
 * in bits 8-9 and its components (0 diffuse, 1 + specular, 2 powered) in the
 * low bits. The lighting itself is the fixed-function model of OpenGL ES 1.1
 * (Khronos): emissive + global ambient, then per light ambient + diffuse *
 * (n.l), constant / linear / quadratic attenuation, a spot cutoff and
 * exponent, specular with the viewer at infinity (+z). Two details on top:
 * the attenuation factor capped at 1, and the shade map's (1 + n.l) / 2.
 */
#ifndef PSPRECOMP_GE_VERTEX_H
#define PSPRECOMP_GE_VERTEX_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A GE 4x3 matrix: 12 floats, columns x, y, z, then the translation. */
void psp_ge_mul43(const float *m, const float in[3], float out[3]);
/* The same matrix applied to a direction: no translation. */
void psp_ge_mul33(const float *m, const float in[3], float out[3]);

/* Skinning: the position (and normal) is the weighted sum of the vertex
 * transformed by each bone matrix. `bones` holds `n` 4x3 matrices back to
 * back (the GE has 8). `nrm`/`nrm_out` may be NULL. */
void psp_ge_skin(const float *bones, const float *weights, int n,
                 const float pos[3], const float nrm[3], float pos_out[3], float nrm_out[3]);

/* Lighting state, decoded once per draw from the register file. */
typedef struct {
    int   enabled[4];
    int   type[4];          /* 0 directional, 1 point, 2 spot (3 = spot) */
    int   comp[4];          /* 0 diffuse, 1 diffuse + specular, 2 powered diffuse */
    float pos[4][3], dir[4][3], att[4][3];
    float spot_exp[4], spot_cut[4];
    float ambient[4][3], diffuse[4][3], specular[4][3];   /* light colours, 0..1 */
    float mat_emissive[3], mat_ambient[4], mat_diffuse[3], mat_specular[3];
    float global_ambient[4];
    float shininess;
    int   mat_update;       /* bit 0 ambient, 1 diffuse, 2 specular from the vertex colour */
} psp_ge_lighting;

/* Decode the lighting registers. `regs[cmd]` is the 24-bit argument last
 * written for GE command `cmd` (the 256-entry register file). Material update applies only when the vertex
 * format carries a colour. */
void psp_ge_lighting_from_regs(const uint32_t *regs, int vertex_has_color, psp_ge_lighting *L);

/* Light one vertex. `color` is the unlit colour, 0..1 (the vertex colour, or
 * the material ambient colour and alpha when the vertex has none). `pos` and
 * `nrm` are in world space; `nrm` is unit length. `out` receives the lit
 * colour, 0..1: the primary colour with the specular term added (the GE's
 * separate-specular mode adds it after texturing; see gpu.c). */
void psp_ge_light(const psp_ge_lighting *L, const float color[4], const float pos[3],
                  const float nrm[3], float out[4]);

/* Shade (environment) mapping, texture map mode 2: u and v from two lights'
 * directions against the world-space normal, in 0..1 before UV scale. */
void psp_ge_shade_map(const uint32_t *regs, const float nrm[3], float uv[2]);

#ifdef __cplusplus
}
#endif

#endif /* PSPRECOMP_GE_VERTEX_H */
