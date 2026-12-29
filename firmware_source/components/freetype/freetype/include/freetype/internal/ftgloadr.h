/****************************************************************************
 *
 * ftgloadr.h
 *
 *   The FreeType glyph loader (specification).
 *
 * Copyright (C) 2002-2026 by
 * David Turner, Robert Wilhelm, and Werner Lemberg
 *
 * This file is part of the FreeType project, and may only be used,
 * modified, and distributed under the terms of the FreeType project
 * license, LICENSE.TXT.  By continuing to use, modify, or distribute
 * this file you indicate that you have read the license and
 * understand and accept it fully.
 *
 */


#ifndef FTGLOADR_H_
#define FTGLOADR_H_


#include <freetype/freetype.h>
#include <freetype/internal/ftpstore.h>   /* Diptyx: the point store */

#include "compiler-macros.h"

FT_BEGIN_HEADER


  /**************************************************************************
   *
   * @struct:
   *   FT_GlyphLoader
   *
   * @description:
   *   The glyph loader is an internal object used to load several glyphs
   *   together (for example, in the case of composites).
   */
  typedef struct  FT_SubGlyphRec_
  {
    FT_Int     index;
    FT_UShort  flags;
    FT_Int     arg1;
    FT_Int     arg2;
    FT_Matrix  transform;

  } FT_SubGlyphRec;


  typedef struct  FT_GlyphLoadRec_
  {
    FT_Outline   outline;       /* outline                   */
    FT_Vector*   extra_points;  /* extra points table        */
    FT_Vector*   extra_points2; /* second extra points table */
    FT_UInt      num_subglyphs; /* number of subglyphs       */
    FT_SubGlyph  subglyphs;     /* subglyphs                 */

  } FT_GlyphLoadRec, *FT_GlyphLoad;


  typedef struct  FT_GlyphLoaderRec_
  {
    FT_Memory        memory;
    FT_UInt          max_points;
    FT_UInt          max_contours;
    FT_UInt          max_subglyphs;
    FT_Bool          use_extra;

    FT_GlyphLoadRec  base;
    FT_GlyphLoadRec  current;

    void*            other;            /* for possible future extension? */

#if FT_STORED_POINTS
    /* Diptyx: its points are in the point store (ftpstore.h), and it  */
    /* has no arrays of them: set by a driver that reaches a loader's  */
    /* points through FT_GLYPHLOADER_POINT and the rest alone, before  */
    /* the loader is first used (the TrueType driver's, tt_slot_init). */
    FT_Bool          stored;
#endif

  } FT_GlyphLoaderRec, *FT_GlyphLoader;


  /* create new empty glyph loader */
  FT_BASE( FT_Error )
  FT_GlyphLoader_New( FT_Memory        memory,
                      FT_GlyphLoader  *aloader );

  /* add an extra points table to a glyph loader */
  FT_BASE( FT_Error )
  FT_GlyphLoader_CreateExtra( FT_GlyphLoader  loader );

  /* destroy a glyph loader */
  FT_BASE( void )
  FT_GlyphLoader_Done( FT_GlyphLoader  loader );

  /* reset a glyph loader (frees everything int it) */
  FT_BASE( void )
  FT_GlyphLoader_Reset( FT_GlyphLoader  loader );

  /* rewind a glyph loader */
  FT_BASE( void )
  FT_GlyphLoader_Rewind( FT_GlyphLoader  loader );

  /* check that there is enough space to add `n_points' and `n_contours' */
  /* to the glyph loader                                                 */
  FT_BASE( FT_Error )
  FT_GlyphLoader_CheckPoints( FT_GlyphLoader  loader,
                              FT_UInt         n_points,
                              FT_UInt         n_contours );


#define FT_GLYPHLOADER_CHECK_P( _loader, _count )       \
  ( (_count) == 0                                    || \
    ( (FT_UInt)(_loader)->base.outline.n_points    +    \
      (FT_UInt)(_loader)->current.outline.n_points +    \
      (FT_UInt)(_count) ) <= (_loader)->max_points   )

#define FT_GLYPHLOADER_CHECK_C( _loader, _count )         \
  ( (_count) == 0                                      || \
    ( (FT_UInt)(_loader)->base.outline.n_contours    +    \
      (FT_UInt)(_loader)->current.outline.n_contours +    \
      (FT_UInt)(_count) ) <= (_loader)->max_contours   )

#define FT_GLYPHLOADER_CHECK_POINTS( _loader, _points, _contours ) \
  ( ( FT_GLYPHLOADER_CHECK_P( _loader, _points )   &&              \
      FT_GLYPHLOADER_CHECK_C( _loader, _contours ) )               \
    ? 0                                                            \
    : FT_GlyphLoader_CheckPoints( (_loader),                       \
                                  (FT_UInt)(_points),              \
                                  (FT_UInt)(_contours) ) )


  /* Diptyx: a loader's points, their tags, and its contours' ends,     */
  /* each by its index among all the loader holds (the base glyph's     */
  /* first, then the current one's, so a point of the current glyph is  */
  /* `base.outline.n_points' past its own index).  A driver that reads  */
  /* and writes them through these alone works as well where they are   */
  /* kept in the point store (ftpstore.h) rather than in arrays that    */
  /* grow with the glyph.  A point is read through a pointer to a copy, */
  /* good for a few more reads (as a zone's, tttypes.h); the macros may */
  /* evaluate their arguments more than once.                           */
#if FT_STORED_POINTS

#define FT_GLYPHLOADER_POINT( _loader, _i )                              \
          ( (_loader)->stored                                            \
              ? ft_pstore_point( FT_PSTORE_CUR, (FT_UInt)( _i ) )        \
              : (const FT_Vector*)( (_loader)->base.outline.points +     \
                                    (_i) ) )
#define FT_GLYPHLOADER_SET_POINT( _loader, _i, _x, _y )                 \
          do                                                            \
          {                                                             \
            FT_Pos  x_ = _x;                                            \
            FT_Pos  y_ = _y;                                            \
                                                                        \
                                                                        \
            if ( (_loader)->stored )                                    \
              ft_pstore_set( FT_PSTORE_CUR, (FT_UInt)( _i ), x_, y_ );  \
            else                                                        \
            {                                                           \
              (_loader)->base.outline.points[_i].x = x_;                \
              (_loader)->base.outline.points[_i].y = y_;                \
            }                                                           \
          } while ( 0 )
#define FT_GLYPHLOADER_SET_POINT_X( _loader, _i, _x )                   \
          do                                                            \
          {                                                             \
            if ( (_loader)->stored )                                    \
              ft_pstore_set_x( FT_PSTORE_CUR, (FT_UInt)( _i ), _x );    \
            else                                                        \
              (_loader)->base.outline.points[_i].x = _x;                \
          } while ( 0 )
#define FT_GLYPHLOADER_SET_POINT_Y( _loader, _i, _y )                   \
          do                                                            \
          {                                                             \
            if ( (_loader)->stored )                                    \
              ft_pstore_set_y( FT_PSTORE_CUR, (FT_UInt)( _i ), _y );    \
            else                                                        \
              (_loader)->base.outline.points[_i].y = _y;                \
          } while ( 0 )
#define FT_GLYPHLOADER_TAG( _loader, _i )                 \
          ( (_loader)->stored                             \
              ? ft_pstore_tag( (FT_UInt)( _i ) )          \
              : (_loader)->base.outline.tags[_i] )
#define FT_GLYPHLOADER_SET_TAG( _loader, _i, _t )                        \
          do                                                             \
          {                                                              \
            if ( (_loader)->stored )                                     \
              ft_pstore_set_tag( (FT_UInt)( _i ), (FT_Byte)( _t ) );     \
            else                                                         \
              (_loader)->base.outline.tags[_i] = (FT_Byte)( _t );        \
          } while ( 0 )
#define FT_GLYPHLOADER_CONTOUR( _loader, _c )             \
          ( (_loader)->stored                             \
              ? ft_pstore_contour( (FT_UInt)( _c ) )      \
              : (_loader)->base.outline.contours[_c] )
#define FT_GLYPHLOADER_SET_CONTOUR( _loader, _c, _end )                  \
          do                                                             \
          {                                                              \
            if ( (_loader)->stored )                                     \
              ft_pstore_set_contour( (FT_UInt)( _c ),                    \
                                     (FT_UShort)( _end ) );              \
            else                                                         \
              (_loader)->base.outline.contours[_c] =                     \
                (FT_UShort)( _end );                                     \
          } while ( 0 )

  /* Where the outline handed to the PostScript hinter begins in the   */
  /* point store, its first point and its first contour: a builder's   */
  /* `current' outline, which follows the loader's `base' (an accent   */
  /* after the letter it is set on).  The decoders set it before they  */
  /* call the hinter (pshalgo.c), as an outline in the store has no    */
  /* pointers to say it.                                               */
  extern FT_UInt  ft_pstore_hint_base[2];

#else /* !FT_STORED_POINTS */

#define FT_GLYPHLOADER_POINT( _loader, _i )                           \
          ( (const FT_Vector*)( (_loader)->base.outline.points + (_i) ) )
#define FT_GLYPHLOADER_SET_POINT( _loader, _i, _x, _y )   \
          do                                              \
          {                                               \
            FT_Pos  x_ = _x;                              \
            FT_Pos  y_ = _y;                              \
                                                          \
                                                          \
            (_loader)->base.outline.points[_i].x = x_;    \
            (_loader)->base.outline.points[_i].y = y_;    \
          } while ( 0 )
#define FT_GLYPHLOADER_SET_POINT_X( _loader, _i, _x )   \
          ( (_loader)->base.outline.points[_i].x = _x )
#define FT_GLYPHLOADER_SET_POINT_Y( _loader, _i, _y )   \
          ( (_loader)->base.outline.points[_i].y = _y )
#define FT_GLYPHLOADER_TAG( _loader, _i )         \
          ( (_loader)->base.outline.tags[_i] )
#define FT_GLYPHLOADER_SET_TAG( _loader, _i, _t )                 \
          ( (_loader)->base.outline.tags[_i] = (FT_Byte)( _t ) )
#define FT_GLYPHLOADER_CONTOUR( _loader, _c )         \
          ( (_loader)->base.outline.contours[_c] )
#define FT_GLYPHLOADER_SET_CONTOUR( _loader, _c, _end )                  \
          ( (_loader)->base.outline.contours[_c] = (FT_UShort)( _end ) )

#endif /* !FT_STORED_POINTS */


  /* check that there is enough space to add `n_subs' sub-glyphs to */
  /* a glyph loader                                                 */
  FT_BASE( FT_Error )
  FT_GlyphLoader_CheckSubGlyphs( FT_GlyphLoader  loader,
                                 FT_UInt         n_subs );

  /* prepare a glyph loader, i.e. empty the current glyph */
  FT_BASE( void )
  FT_GlyphLoader_Prepare( FT_GlyphLoader  loader );

  /* add the current glyph to the base glyph */
  FT_BASE( void )
  FT_GlyphLoader_Add( FT_GlyphLoader  loader );


FT_END_HEADER

#endif /* FTGLOADR_H_ */


/* END */
