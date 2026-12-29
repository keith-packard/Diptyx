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

/*
 * The FreeType modules Diptyx builds in, replacing FreeType's default list through
 * FT_CONFIG_MODULES_H (set in platformio.ini). The panels are monochrome, so only the
 * monochrome rasterizer is kept; bitmap font formats (BDF, PCF, Windows FNT), SVG and
 * SDF rendering, and rarer outline formats (CID, Type 42, PFR, HVF) are left out.
 *
 * A board without card or book fonts (board.h's BOARD_CARD_FONTS) reads only its built-in
 * faces, all TrueType or bitmap-only OpenType, each with its own hints: it keeps only the
 * TrueType driver and the sfnt tables, as CFF's and Type 1's drivers and the autohinter
 * cost memory when FreeType starts (the CFF driver's subroutine cache alone is 4 KB).
 */
/* (And a simulator of the X3 built with DIPTYX_X3_AUTOHINT has the autohinter, while it is
 * being made to work in the X3's memory.) */
#if !defined(DIPTYX_BOARD_X3) || defined(DIPTYX_X3_AUTOHINT)
FT_USE_MODULE( FT_Module_Class, autofit_module_class )
#endif
FT_USE_MODULE( FT_Driver_ClassRec, tt_driver_class )
/* (A simulator of the X3 built with DIPTYX_X3_FORMATS has the other formats too: board.h.) */
#if !defined(DIPTYX_BOARD_X3) || defined(DIPTYX_X3_FORMATS)
FT_USE_MODULE( FT_Driver_ClassRec, t1_driver_class )
FT_USE_MODULE( FT_Driver_ClassRec, cff_driver_class )
FT_USE_MODULE( FT_Module_Class, psaux_module_class )
#endif
FT_USE_MODULE( FT_Module_Class, psnames_module_class )
#if !defined(DIPTYX_BOARD_X3) || defined(DIPTYX_X3_FORMATS)
FT_USE_MODULE( FT_Module_Class, pshinter_module_class )
#endif
FT_USE_MODULE( FT_Module_Class, sfnt_module_class )
FT_USE_MODULE( FT_Renderer_Class, ft_raster1_renderer_class )
FT_USE_MODULE( FT_Renderer_Class, ft_smooth_renderer_class )
