/* Shared by hd.c, hd_raster.c and hd_tex.c. */
#ifndef HD_INT_H
#define HD_INT_H
#include <stdlib.h>
#include "nds.h"
#include "hd.h"

/* A texture of the game and its remastered versions, R G B A bytes. The machine's thread makes the entry and `raw`;
 * the drawing thread makes and uses the rest. */
#define HD_LEVELS 5
typedef struct HdTex {
    u64 key;                    /* what it looks like and how it repeats: the same in every run, so it names the PNG */
    u32 w, h, wrap;             /* wrap: TEXIMAGE_PARAM bits 16-19 */
    int white;                  /* every colour in it is white: only its alpha matters */
    int cutout;                 /* texels are there or not, nothing between */
    u32 *raw;
    u32 last;                   /* the frame it was last used in */
    u32 bytes;
    struct HdTex *next;
    int built, saved;           /* built: 1 + the filter it was made with */
    u32 gl;                     /* its name there, 0 when not made; gl_built: 1 + the filter it was made with */
    int gl_built;
    int kshift;                 /* level 0 is 1 << kshift times the original's size */
    u32 *lv[HD_LEVELS];         /* each half the one before, down to half the original's size; 0 beyond */
} HdTex;

/* what a drawn frame needs besides its 2D notes */
typedef struct {
    u32 *color, *depth, *pattr;
    u8 regs[0x100];
    u16 disp3dcnt;
    const u16 *rear;            /* the rear plane bitmap: 65536 colours, then as many depths */
    const HdTex **ptex;         /* by polygon */
    const u8 *plod;
} HdGfx;

/* the 3D scene as the game sent it (graphics chip only) */
#define GEO_POLYS 6144
#define GEO_VERTS (GEO_POLYS * 4)
#define GEO_PROJ 32
typedef struct { s32 x, y, z, w, s, t; u8 r, g, b, pad; } GeoVtx;       /* clip space, before anything is cut off */
typedef struct { u32 attr, tex, pltt, viewport; u16 first; u8 n, proj, hidden; } GeoPoly;
typedef struct {
    u32 npoly, nvtx, nproj, swap;
    GeoPoly poly[GEO_POLYS];
    GeoVtx vtx[GEO_VERTS];
    s32 proj[GEO_PROJ][16];
    HdTex *tex[GEO_POLYS];
} Geo;

typedef struct {
    u32 frame;
    Geo geo;
    u32 fb[2][SCREEN_W * SCREEN_H];
    G3dList L;
    u64 order[G3D_MAX_POLYS];
    u32 nop;
    u8 regs[0x100];
    u16 disp3dcnt;
    u16 rear[0x20000];
    HdTex *ptex[G3D_MAX_POLYS];
    int has3d;
    HdRec rec[2][SCREEN_H][SCREEN_W];
    HdLine line[2][SCREEN_H];
} HdSnap;

/* hd_raster.c: snap's polygons, 1 << shift times the DS's size, into g (color, depth, pattr given) */
void hd_raster(HdSnap *snap, HdGfx *g, int shift);

/* hd_tex.c */
HdTex *hd_tex_find(u32 tex, u32 pltt, u32 frame);       /* machine's thread, for a polygon of `frame` */
void hd_tex_trim(u32 oldest);                           /* machine's thread: forgets textures not used since long; none used in `oldest` or later */
void hd_tex_prepare(HdTex *const *list, u32 count, int filter);          /* drawing thread: makes what the frame uses, a limited amount per frame */
void hd_tex_dir(const char *dir);
void hd_tex_shutdown(void);
extern u32 hd_tex_made;

/* hd_mesh.c: the scene as triangles in view space, sorted into runs that are drawn alike */
typedef struct { float p[3], n[3], uv[2]; u8 c[4]; } MeshVtx;
typedef struct { u32 attr, viewport; HdTex *tex; u8 proj, hidden, late, flat; u32 first, count; } MeshRun;      /* flat: drawn without a view: no light on it */
typedef struct { MeshVtx *v; u32 nv; MeshRun *run; u32 nrun; float proj[GEO_PROJ][16]; int main_proj; float light; } Mesh;
void mesh_build(const Geo *g, u32 disp3dcnt, const HdSettings *set, Mesh *m);

/* hd_gl.c: everything on the drawing thread */
int gl_open(void);                                      /* 0 when it works */
void gl_close(void);
void gl_window(int screen, void *window);
void gl_draw(HdSnap *n, const HdSettings *set);         /* draws and shows */
int gl_grab(HdSnap *n, const HdSettings *set, int screen, int w, int h, u32 *px);
void gl_forget(u32 name);                               /* a texture's name to delete; any thread */

/* gpu3d_render.c */
void gpu3d_decode_texture(u32 tex, u32 pltt, u32 *out);

/* hd_pool.c: threads of the drawing thread's own */
void hd_workers_run(int jobs, void (*fn)(void *, int), void *arg);
#endif
