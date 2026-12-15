/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this
 * software and associated documentation files (the "Software"), to deal in the Software
 * without restriction, including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
 * to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or
 * substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
 * PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
 * FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

/* font-check: how evenly a font's hinted 1-bit glyphs are spaced, as the firmware sets them.
 *
 *     font-check [--sizes MIN-MAX] SAMPLE.txt FONT...
 *
 * Text is set as the firmware sets it (src/outlineFont.cpp): FreeType built with the
 * firmware's modules and engines, the v35 TrueType interpreter and FreeType's own CFF and
 * Type 1 engines, glyphs loaded FT_LOAD_RENDER | FT_LOAD_TARGET_MONO at a whole pixel size,
 * each placed at the pen position and the pen advanced by its unhinted advance, rounded.
 *
 * For each pair of adjacent characters within a word of SAMPLE, the gap between their ink as
 * drawn is compared with the gap the unhinted outlines have. Hints that move or widen a
 * glyph within its cell make these differ; a difference shared by a whole word reads as
 * tighter or looser setting, so each pair's difference is taken from its word's mean, and
 * what remains is unevenness. Printed per size: "uneven", the RMS of that remainder in
 * pixels; "bad", the share of pairs a pixel or more off, the gaps and collisions a reader
 * sees; and "color", the ink drawn over the ink the unhinted outlines cover, 1.00 being the
 * design's weight. The last line averages the sizes.
 */
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MODULE_H
#include FT_DRIVER_H
#include FT_OUTLINE_H
#include FT_ADVANCES_H
#include FT_BBOX_H
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int known, ink;        /* loaded; has ink */
    int advance;           /* pixels, rounded unhinted advance */
    double linear;         /* unhinted advance, pixels */
    int inkLeft, inkRight; /* hinted ink columns from the origin: first, and one past the last */
    double idealLeft, idealRight; /* unhinted outline's extent from the origin */
    long drawn;            /* hinted ink pixels */
    double covered;        /* unhinted coverage, in pixels */
    int runs, run[4];      /* ink runs across the row at half the x-height: vertical stems */
} Glyph;

static int stemRow; /* the row (above the baseline) where stems are measured */

static FT_Library library;

typedef struct { double sum, x, y, startX, startY; } Area;

static void edge(Area *a, double x, double y)
{
    a->sum += a->x * y - x * a->y;
    a->x = x;
    a->y = y;
}

static int moveTo(const FT_Vector *to, void *user)
{
    Area *a = user;
    a->sum += a->x * a->startY - a->startX * a->y; /* close the last contour */
    a->x = a->startX = to->x;
    a->y = a->startY = to->y;
    return 0;
}

static int lineTo(const FT_Vector *to, void *user)
{
    edge(user, to->x, to->y);
    return 0;
}

static int conicTo(const FT_Vector *c, const FT_Vector *to, void *user)
{
    Area *a = user;
    double x0 = a->x, y0 = a->y;
    for (int i = 1; i <= 8; i++) {
        double t = i / 8.0, u = 1 - t;
        edge(a, u * u * x0 + 2 * u * t * c->x + t * t * to->x, u * u * y0 + 2 * u * t * c->y + t * t * to->y);
    }
    return 0;
}

static int cubicTo(const FT_Vector *c1, const FT_Vector *c2, const FT_Vector *to, void *user)
{
    Area *a = user;
    double x0 = a->x, y0 = a->y;
    for (int i = 1; i <= 8; i++) {
        double t = i / 8.0, u = 1 - t;
        edge(a, u * u * u * x0 + 3 * u * u * t * c1->x + 3 * u * t * t * c2->x + t * t * t * to->x,
             u * u * u * y0 + 3 * u * u * t * c1->y + 3 * u * t * t * c2->y + t * t * t * to->y);
    }
    return 0;
}

static int decode(const unsigned char **p)
{
    int c = *(*p)++;
    if (c < 0x80) return c;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
    c &= 0x3F >> extra;
    while (extra-- && (**p & 0xC0) == 0x80) c = (c << 6) | (*(*p)++ & 0x3F);
    return c;
}

static void load(FT_Face face, int codepoint, Glyph *g)
{
    g->known = 1;
    FT_UInt index = FT_Get_Char_Index(face, codepoint);
    if (!index) return;
    FT_Fixed linear = 0;
    FT_Get_Advance(face, index, FT_LOAD_NO_HINTING, &linear);
    g->advance = (int)((linear + 0x8000) >> 16);
    g->linear = linear / 65536.0;
    if (FT_Load_Glyph(face, index, FT_LOAD_RENDER | FT_LOAD_TARGET_MONO) != 0) return;
    FT_GlyphSlot slot = face->glyph;
    FT_Bitmap *b = &slot->bitmap;
    int lo = 1 << 30, hi = -1;
    long drawn = 0;
    for (unsigned r = 0; r < b->rows; r++)
        for (unsigned c = 0; c < b->width; c++)
            if (b->buffer[r * b->pitch + (c >> 3)] & (0x80 >> (c & 7))) {
                drawn++;
                if ((int)c < lo) lo = c;
                if ((int)c > hi) hi = c;
            }
    if (!drawn) return;
    int r = slot->bitmap_top - 1 - stemRow; /* bitmap rows count down from bitmap_top - 1 */
    if (r >= 0 && r < (int)b->rows) {
        int length = 0;
        for (unsigned c = 0; c <= b->width; c++) {
            int on = c < b->width && (b->buffer[r * b->pitch + (c >> 3)] & (0x80 >> (c & 7)));
            if (on) length++;
            else if (length) {
                if (g->runs < 4) g->run[g->runs++] = length;
                length = 0;
            }
        }
    }
    g->inkLeft = slot->bitmap_left + lo;
    g->inkRight = slot->bitmap_left + hi + 1;
    g->drawn = drawn;
    if (FT_Load_Glyph(face, index, FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0) return;
    FT_BBox box;
    FT_Outline_Get_BBox(&face->glyph->outline, &box); /* exact, not the control box */
    g->idealLeft = box.xMin / 64.0;
    g->idealRight = box.xMax / 64.0;
    /* The outline's area, by the shoelace formula over its segments, curves flattened;
     * the firmware's FreeType has no grayscale renderer to measure coverage with. */
    Area area = {0, 0, 0, 0};
    FT_Outline_Funcs funcs = {moveTo, lineTo, conicTo, cubicTo, 0, 0};
    FT_Outline_Decompose(&face->glyph->outline, &funcs, &area);
    area.sum += area.x * area.startY - area.startX * area.y;
    g->covered = fabs(area.sum) / 2 / (64.0 * 64.0);
    g->ink = 1;
}


/* --dump MIN-MAX FONT TEXT: for each character of TEXT at each pixel size, its hinted glyph as the
 * firmware renders it, for tuning hints: "G codepoint pixels bitmap_left bitmap_top width rows
 * advance", the advance unhinted in 16.16 as the firmware reads it,
 * the hinted outline's points ("P x y" in 26.6, in point order), then the bitmap's rows as 0s and
 * 1s. --dump-gray instead gives each pixel's level of ink, 0 to 3, as the firmware draws gray
 * glyphs: the outline hinted for black and white, rendered as coverage, each pixel's to the
 * nearest of four levels. */
static int dump(int lo, int hi, const char *path, const char *text, int gray)
{
    FT_Face face;
    if (FT_New_Face(library, path, 0, &face)) return 1;
    for (int px = lo; px <= hi; px++) {
        FT_Set_Pixel_Sizes(face, 0, px);
        for (const unsigned char *p = (const unsigned char *)text; *p;) {
            int c = decode(&p);
            FT_UInt index = FT_Get_Char_Index(face, c);
            if (!index || FT_Load_Glyph(face, index, FT_LOAD_TARGET_MONO) != 0) continue;
            FT_Outline *o = &face->glyph->outline;
            int points = o->n_points;
            FT_Vector *xy = malloc(sizeof *xy * (points ? points : 1));
            memcpy(xy, o->points, sizeof *xy * points);
            if (FT_Render_Glyph(face->glyph, gray ? FT_RENDER_MODE_NORMAL : FT_RENDER_MODE_MONO) != 0) { free(xy); continue; }
            FT_GlyphSlot g = face->glyph;
            FT_Fixed linear = 0;
            FT_Get_Advance(face, index, FT_LOAD_NO_HINTING, &linear);
            printf("G %d %d %d %d %d %d %ld\n", c, px, g->bitmap_left, g->bitmap_top, g->bitmap.width, g->bitmap.rows,
                   (long)linear);
            for (int i = 0; i < points; i++) printf("P %ld %ld\n", (long)xy[i].x, (long)xy[i].y);
            free(xy);
            for (unsigned r = 0; r < g->bitmap.rows; r++) {
                putchar('R');
                putchar(' ');
                for (unsigned col = 0; col < g->bitmap.width; col++)
                    if (gray) putchar('0' + (g->bitmap.buffer[r * g->bitmap.pitch + col] * 3 + 127) / 255);
                    else putchar(g->bitmap.buffer[r * g->bitmap.pitch + (col >> 3)] & (0x80 >> (col & 7)) ? '1' : '0');
                putchar('\n');
            }
        }
    }
    FT_Done_Face(face);
    return 0;
}

int main(int argc, char **argv)
{
    if (FT_Init_FreeType(&library)) return 1;
    FT_UInt interpreter = TT_INTERPRETER_VERSION_35;
    FT_Property_Set(library, "truetype", "interpreter-version", &interpreter);
    FT_UInt engine = FT_HINTING_FREETYPE;
    FT_Property_Set(library, "cff", "hinting-engine", &engine);
    FT_Property_Set(library, "type1", "hinting-engine", &engine);
    int lo = 10, hi = 22, stems = 0;
    int arg = 1;
    if (argc == 5 && (!strcmp(argv[1], "--dump") || !strcmp(argv[1], "--dump-gray"))) {
        if (sscanf(argv[2], "%d-%d", &lo, &hi) != 2) return 2;
        return dump(lo, hi, argv[3], argv[4], !strcmp(argv[1], "--dump-gray"));
    }
    if (arg < argc && !strcmp(argv[arg], "--stems")) {
        stems = 1;
        arg++;
    }
    if (arg + 1 < argc && !strcmp(argv[arg], "--sizes")) {
        if (sscanf(argv[arg + 1], "%d-%d", &lo, &hi) != 2) return 2;
        arg += 2;
    }
    if (argc - arg < 2) {
        fprintf(stderr, "usage: font-check [--stems] [--sizes MIN-MAX] SAMPLE.txt FONT...\n");
        return 2;
    }
    FILE *f = fopen(argv[arg], "rb");
    if (!f) { perror(argv[arg]); return 1; }
    static unsigned char text[1 << 20];
    size_t length = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[length] = 0;
    static int chars[1 << 20];
    int count = 0;
    for (const unsigned char *p = text; *p;) chars[count++] = decode(&p);


    for (arg++; arg < argc; arg++) {
        FT_Face face;
        if (FT_New_Face(library, argv[arg], 0, &face)) { fprintf(stderr, "%s: cannot open\n", argv[arg]); continue; }
        const char *name = strrchr(argv[arg], '/') ? strrchr(argv[arg], '/') + 1 : argv[arg];
        double sumUneven = 0, sumBad = 0, sumColor = 0;
        int sizes = 0;
        for (int px = lo; px <= hi; px++) {
            FT_Set_Pixel_Sizes(face, 0, px);
            static Glyph glyphs[0x3000];
            memset(glyphs, 0, sizeof glyphs);
            /* Half the hinted x-height, from the x's top. */
            stemRow = 0;
            if (FT_Load_Char(face, 'x', FT_LOAD_RENDER | FT_LOAD_TARGET_MONO) == 0) stemRow = face->glyph->bitmap_top / 2;
            double sq = 0, drawn = 0, covered = 0;
            long pairs = 0, bad = 0;
            double errors[64];
            int n = 0;
            for (int i = 0; i <= count; i++) {
                int c = i < count ? chars[i] : ' ';
                int inWord = c > ' ' && c < 0x3000 && c != 0xA0;
                Glyph *g = inWord ? &glyphs[c] : NULL;
                if (g && !g->known) load(face, c, g);
                if (g && g->ink) {
                    drawn += g->drawn;
                    covered += g->covered;
                }
                if (g && g->ink && n < 64 && i > 0) {
                    int p = chars[i - 1];
                    Glyph *a = p > ' ' && p < 0x3000 && p != 0xA0 ? &glyphs[p] : NULL;
                    if (a && a->ink) {
                        double drawnGap = (a->advance + g->inkLeft) - a->inkRight;
                        double idealGap = (a->linear + g->idealLeft) - a->idealRight;
                        errors[n++] = drawnGap - idealGap;
                    }
                }
                if (!inWord || (g && !g->ink)) {
                    if (n >= 2) {
                        double mean = 0;
                        for (int k = 0; k < n; k++) mean += errors[k];
                        mean /= n;
                        for (int k = 0; k < n; k++) {
                            double d = errors[k] - mean;
                            sq += d * d;
                            pairs++;
                            if (fabs(d) >= 1.0) bad++;
                        }
                    }
                    n = 0;
                }
            }
            double uneven = pairs ? sqrt(sq / pairs) : 0, badShare = pairs ? 100.0 * bad / pairs : 0;
            double color = covered > 0 ? drawn / covered : 0;
            printf("%-32s %2d px  uneven %.2f  bad %5.1f%%  color %.2f", name, px, uneven, badShare, color);
            if (stems) {
                /* Each straight stem's width: one width at a size means even stems. */
                int widths[16] = {0};
                for (const char *l = "ilnmhudbpq"; *l; l++) {
                    Glyph *g = &glyphs[(int)*l];
                    if (!g->known) load(face, *l, g);
                    for (int k = 0; k < g->runs; k++) widths[g->run[k] < 15 ? g->run[k] : 15]++;
                }
                printf("  stems");
                for (int w = 1; w < 16; w++)
                    if (widths[w]) printf(" %dx%d", widths[w], w);
            }
            printf("\n");
            sumUneven += uneven;
            sumBad += badShare;
            sumColor += color;
            sizes++;
        }
        printf("%-32s all    uneven %.2f  bad %5.1f%%  color %.2f\n\n", name, sumUneven / sizes, sumBad / sizes, sumColor / sizes);
        FT_Done_Face(face);
    }
    FT_Done_FreeType(library);
    return 0;
}
