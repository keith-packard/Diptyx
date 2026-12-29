/****************************************************************************
 *
 * ftpstore.h
 *
 *   Diptyx: the point store, a glyph's points kept outside arrays that
 *   grow with the glyph (specification).
 *
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be included
 * in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 */


#ifndef FTPSTORE_H_
#define FTPSTORE_H_


#include <freetype/freetype.h>


FT_BEGIN_HEADER


  /*
   * A loaded glyph's points lie in arrays as large as the glyph: its
   * outline's points and tags and its contours' ends, and for hinting a
   * copy of the points as they were scaled (`org') and as the font gives
   * them (`orus'), 25 bytes a point, in arrays FreeType grows to the
   * largest glyph loaded.  A font may give a glyph any number of points,
   * so on a board without the memory for that (FT_STORED_POINTS) the
   * points are kept in the point store, which the firmware provides: a
   * fixed number of points in memory, and the rest wherever it can keep
   * them (the card).  There is one store, holding one glyph (with its
   * components, as it is being loaded): the last loaded, of whatever
   * face.  A glyph slot's outline is thus good only until another glyph
   * is loaded, of any face.
   *
   * An outline whose points are in the store has no arrays (`points' is
   * null) and is the store's points and contours from the first to its
   * own counts.  Code that reads an outline's points through
   * FT_OUTLINE_POINT, FT_OUTLINE_TAG, and FT_OUTLINE_CONTOUR works with
   * either kind.  A point is read through a pointer to a copy of it,
   * which stays good until FT_PSTORE_COPIES - 1 more points have been
   * read; the macros may evaluate their arguments more than once.
   */

#if !defined( FT_STORED_POINTS )
#define FT_STORED_POINTS  0
#endif


#if FT_STORED_POINTS

  /* which of a point's three positions */
#define FT_PSTORE_CUR   0   /* as it is now: the outline's point */
#define FT_PSTORE_ORG   1   /* as it was scaled, before hinting  */
#define FT_PSTORE_ORUS  2   /* as the font gives it              */

  /* how many points read stay good at once */
#define FT_PSTORE_COPIES  8


  /* A copy of point `index', good until FT_PSTORE_COPIES - 1 more have */
  /* been read.                                                         */
  /* (The firmware defines these, outside the library: plain `extern'.) */
  extern const FT_Vector*
  ft_pstore_point( FT_UInt  which,
                   FT_UInt  index );

  extern void
  ft_pstore_set( FT_UInt  which,
                 FT_UInt  index,
                 FT_Pos   x,
                 FT_Pos   y );

  extern void
  ft_pstore_set_x( FT_UInt  which,
                   FT_UInt  index,
                   FT_Pos   x );

  extern void
  ft_pstore_set_y( FT_UInt  which,
                   FT_UInt  index,
                   FT_Pos   y );

  extern FT_Byte
  ft_pstore_tag( FT_UInt  index );

  extern void
  ft_pstore_set_tag( FT_UInt  index,
                     FT_Byte  tag );

  extern FT_UShort
  ft_pstore_contour( FT_UInt  index );

  extern void
  ft_pstore_set_contour( FT_UInt    index,
                         FT_UShort  end );

  /* Every point's current position moved, without touching the points: */
  /* what FT_Outline_Translate does to an outline in the store.         */
  extern void
  ft_pstore_translate( FT_Pos  x,
                       FT_Pos  y );

  /* Every point's current position, as moved, multiplied by `scale'    */
  /* as it is read, until 1 is given: for drawing an outline in the     */
  /* store at several times its size (a renderer's oversampling), which */
  /* reads its points and writes none.                                  */
  extern void
  ft_pstore_scale( FT_Int  scale );

  /* The store emptied for a new glyph, its translation and scale       */
  /* undone and its failure forgotten.                                  */
  extern void
  ft_pstore_reset( void );

  /* Whether a point could not be kept or read back since the store was */
  /* reset (the card failed): the glyph is then not to be used.         */
  extern FT_Bool
  ft_pstore_failed( void );


  /* The store's memory, of `*size' bytes, for a glyph that has no      */
  /* points: an embedded bitmap, decoded there in place of a block as   */
  /* large as the bitmap (ttsbit.c).  It is good until a glyph is next  */
  /* loaded, as a glyph's points are.                                   */
  extern FT_Byte*
  ft_pstore_scratch( FT_ULong*  size );


  /*
   * The word store: an array of FT_Long of any length, kept wherever
   * the firmware can keep it (the card), for what of a font's hinting
   * state a fixed memory does not hold: the bytecode interpreter's
   * control values and storage past those in memory, what a glyph's
   * program changed of them, and the depths of a stack deeper than its
   * memory (ttinterp.h).  A word never written reads as zero.  It lasts
   * until it is discarded, by the one user it has at a time.
   */
  extern FT_Long
  ft_wstore_get( FT_ULong  index );

  extern void
  ft_wstore_set( FT_ULong  index,
                 FT_Long   value );

  /* `count' words from `index' on, read or written together. */
  extern void
  ft_wstore_read( FT_ULong  index,
                  FT_Long*  words,
                  FT_ULong  count );

  extern void
  ft_wstore_write( FT_ULong        index,
                   const FT_Long*  words,
                   FT_ULong        count );

  /* Its contents forgotten, and its failure. */
  extern void
  ft_wstore_discard( void );

  /* Whether a word could not be kept or read back since the store was */
  /* discarded: what was computed from it is then not to be used.      */
  extern FT_Bool
  ft_wstore_failed( void );


  /*
   * The style store: the autohinter's style of each of a face's glyphs,
   * two bytes a glyph (afglobal.h), which it kept in an array as large
   * as the font has glyphs for as long as the face was open.  A face
   * takes `count' entries when it first needs them, numbered from what
   * ft_sstore_take returns (~0 if they cannot be had), and gives them
   * back as it closes.
   */
  extern FT_ULong
  ft_sstore_take( FT_ULong  count );

  extern void
  ft_sstore_give( FT_ULong  at,
                  FT_ULong  count );

  extern FT_UShort
  ft_sstore_get( FT_ULong  index );

  extern void
  ft_sstore_set( FT_ULong   index,
                 FT_UShort  value );

  extern FT_Bool
  ft_sstore_failed( void );


#define FT_OUTLINE_STORED( _outline )  ( !(_outline)->points )

#define FT_OUTLINE_POINT( _outline, _i )                               \
          ( FT_OUTLINE_STORED( _outline )                              \
              ? ft_pstore_point( FT_PSTORE_CUR, (FT_UInt)( _i ) )      \
              : (const FT_Vector*)( (_outline)->points + (_i) ) )
#define FT_OUTLINE_TAG( _outline, _i )                     \
          ( FT_OUTLINE_STORED( _outline )                  \
              ? ft_pstore_tag( (FT_UInt)( _i ) )           \
              : (_outline)->tags[_i] )
#define FT_OUTLINE_CONTOUR( _outline, _c )                 \
          ( FT_OUTLINE_STORED( _outline )                  \
              ? ft_pstore_contour( (FT_UInt)( _c ) )       \
              : (_outline)->contours[_c] )

#else /* !FT_STORED_POINTS */

#define FT_OUTLINE_STORED( _outline )  0

#define FT_OUTLINE_POINT( _outline, _i )                     \
          ( (const FT_Vector*)( (_outline)->points + (_i) ) )
#define FT_OUTLINE_TAG( _outline, _i )      ( (_outline)->tags[_i] )
#define FT_OUTLINE_CONTOUR( _outline, _c )  ( (_outline)->contours[_c] )

#endif /* !FT_STORED_POINTS */


FT_END_HEADER

#endif /* FTPSTORE_H_ */


/* END */
