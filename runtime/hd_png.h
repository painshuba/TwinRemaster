/* Just enough PNG: 8 bits a channel, not interlaced; grey, RGB, palette or RGBA. Pixels are R G B A bytes. */
#ifndef HD_PNG_H
#define HD_PNG_H
#include "dsr.h"
int png_write(const char *path, const u32 *px, u32 w, u32 h);           /* 0 when written, whole or not at all */
u32 *png_read(const char *path, u32 *w, u32 *h, u32 max_side);          /* malloc'd, or 0 */
#endif
