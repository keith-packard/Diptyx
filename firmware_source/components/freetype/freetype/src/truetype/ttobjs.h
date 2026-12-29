/****************************************************************************
 *
 * ttobjs.h
 *
 *   Objects manager (specification).
 *
 * Copyright (C) 1996-2026 by
 * David Turner, Robert Wilhelm, and Werner Lemberg.
 *
 * This file is part of the FreeType project, and may only be used,
 * modified, and distributed under the terms of the FreeType project
 * license, LICENSE.TXT.  By continuing to use, modify, or distribute
 * this file you indicate that you have read the license and
 * understand and accept it fully.
 *
 */


#ifndef TTOBJS_H_
#define TTOBJS_H_


#include <freetype/internal/ftobjs.h>
#include <freetype/internal/tttypes.h>


FT_BEGIN_HEADER


  /**************************************************************************
   *
   * @Type:
   *   TT_Driver
   *
   * @Description:
   *   A handle to a TrueType driver object.
   */
  typedef struct TT_DriverRec_*  TT_Driver;


  /**************************************************************************
   *
   * @Type:
   *   TT_GlyphSlot
   *
   * @Description:
   *   A handle to a TrueType glyph slot object.
   *
   * @Note:
   *   This is a direct typedef of FT_GlyphSlot, as there is nothing
   *   specific about the TrueType glyph slot.
   */
  typedef FT_GlyphSlot  TT_GlyphSlot;


#ifdef TT_USE_BYTECODE_INTERPRETER

  /**************************************************************************
   *
   * @Struct:
   *   TT_GraphicsState
   *
   * @Description:
   *   The TrueType graphics state used during bytecode interpretation.
   */
  typedef struct  TT_GraphicsState_
  {
    FT_UShort      rp0;
    FT_UShort      rp1;
    FT_UShort      rp2;

    FT_UShort      gep0;
    FT_UShort      gep1;
    FT_UShort      gep2;

    FT_UnitVector  dualVector;
    FT_UnitVector  projVector;
    FT_UnitVector  freeVector;

    FT_Long        loop;
    FT_Int         round_state;
    FT_F26Dot6     compensation[4];   /* device-specific compensations  */

    /* default values below can be modified by 'fpgm' and 'prep' */
    FT_F26Dot6     minimum_distance;
    FT_F26Dot6     control_value_cutin;
    FT_F26Dot6     single_width_cutin;
    FT_F26Dot6     single_width_value;
    FT_UShort      delta_base;
    FT_UShort      delta_shift;

    FT_Bool        auto_flip;
    FT_Byte        instruct_control;
    /* According to Greg Hitchcock from Microsoft, the `scan_control'     */
    /* variable as documented in the TrueType specification is a 32-bit   */
    /* integer; the high-word part holds the SCANTYPE value, the low-word */
    /* part the SCANCTRL value.  We separate it into two fields.          */
    FT_Bool        scan_control;
    FT_Int         scan_type;

  } TT_GraphicsState;


  FT_LOCAL( void )
  tt_glyphzone_done( FT_Memory     memory,
                     TT_GlyphZone  zone );

  FT_LOCAL( FT_Error )
  tt_glyphzone_new( FT_Memory     memory,
                    FT_UShort     maxPoints,
                    FT_UShort     maxContours,
                    TT_GlyphZone  zone );

#endif /* TT_USE_BYTECODE_INTERPRETER */



  /**************************************************************************
   *
   * A note regarding non-squared pixels:
   *
   * (This text will probably go into some docs at some time; for now, it
   * is kept here to explain some definitions in the TT_Size_Metrics
   * record).
   *
   * The CVT is a one-dimensional array containing values that control
   * certain important characteristics in a font, like the height of all
   * capitals, all lowercase letter, default spacing or stem width/height.
   *
   * These values are found in FUnits in the font file, and must be scaled
   * to pixel coordinates before being used by the CVT and glyph programs.
   * Unfortunately, when using distinct x and y resolutions (or distinct x
   * and y pointsizes), there are two possible scalings.
   *
   * A first try was to implement a `lazy' scheme where all values were
   * scaled when first used.  However, while some values are always used
   * in the same direction, some others are used under many different
   * circumstances and orientations.
   *
   * I have found a simpler way to do the same, and it even seems to work
   * in most of the cases:
   *
   * - All CVT values are scaled to the maximum ppem size.
   *
   * - When performing a read or write in the CVT, a ratio factor is used
   *   to perform adequate scaling.  Example:
   *
   *     x_ppem = 14
   *     y_ppem = 10
   *
   *   We choose ppem = x_ppem = 14 as the CVT scaling size.  All cvt
   *   entries are scaled to it.
   *
   *     x_ratio = 1.0
   *     y_ratio = y_ppem/ppem (< 1.0)
   *
   *   We compute the current ratio like:
   *
   *   - If projVector is horizontal,
   *       ratio = x_ratio = 1.0
   *
   *   - if projVector is vertical,
   *       ratio = y_ratio
   *
   *   - else,
   *       ratio = sqrt( (proj.x * x_ratio) ^ 2 + (proj.y * y_ratio) ^ 2 )
   *
   *   Reading a cvt value returns
   *     ratio * cvt[index]
   *
   *   Writing a cvt value in pixels:
   *     cvt[index] / ratio
   *
   *   The current ppem is simply
   *     ratio * ppem
   *
   */


  /**************************************************************************
   *
   * Metrics used by the TrueType size and context objects.
   */
  typedef struct  TT_Size_Metrics_
  {
    /* for non-square pixels */
    FT_Long     x_ratio;
    FT_Long     y_ratio;

    FT_Long     ratio;              /* current ratio                  */
    FT_Fixed    scale;
    FT_UShort   ppem;               /* maximum ppem size              */

    FT_Bool     rotated;            /* `is the glyph rotated?'-flag   */
    FT_Bool     stretched;          /* `is the glyph stretched?'-flag */

  } TT_Size_Metrics;


  /**************************************************************************
   *
   * TrueType size class.
   */
  typedef struct  TT_SizeRec_
  {
    FT_SizeRec         root;

    /* we have our own copy of metrics so that we can modify */
    /* it without affecting auto-hinting (when used)         */
    FT_Size_Metrics*   metrics;        /* for the current rendering mode */
    FT_Size_Metrics    hinted_metrics; /* for the hinted rendering mode  */

    TT_Size_Metrics    ttmetrics;

    FT_Byte*           widthp;          /* glyph widths from the hdmx table */

    FT_ULong           strike_index;      /* 0xFFFFFFFF to indicate invalid */

#ifdef TT_USE_BYTECODE_INTERPRETER

    FT_Long            point_size;    /* for the `MPS' bytecode instruction */

    TT_GraphicsState   GS;

    TT_GlyphZoneRec    twilight;     /* The instance's twilight zone    */

    TT_ExecContext     context;

    /* if negative, `fpgm' (resp. `prep'), wasn't executed yet; */
    /* otherwise it is the returned error code                  */
    FT_Error           bytecode_ready;
    FT_Error           cvt_ready;

    /* Diptyx: where its bytecode state was allocated, when that is not */
    /* the face's memory: a hint slot's (TT_HintSlotRec, below).        */
    FT_Memory          hint_memory;

#endif /* TT_USE_BYTECODE_INTERPRETER */

  } TT_SizeRec;


  /**************************************************************************
   *
   * TrueType driver class.
   */
  /* Diptyx: on a board without PSRAM, every size's execution context  */
  /* borrows one interpreter stack, kept by the driver, in place of a  */
  /* stack of its own (`maxStackElements` and half again, 6 to 9 KB a  */
  /* size for the Vera faces).  The stack holds nothing between runs:  */
  /* each run starts it empty, and `TT_Load_Context` points the        */
  /* context at it before every run.  The storage area and the scaled  */
  /* CVT, which do last between runs, stay with the size.  This needs  */
  /* the driver's glyphs loaded one at a time, as FreeType asks of one */
  /* library anyway.                                                   */
#if !defined( TT_SHARED_STACK )
#if defined( DIPTYX_BOARD_X3 )
#define TT_SHARED_STACK  1
#else
#define TT_SHARED_STACK  0
#endif
#endif
  /* Diptyx: how many sizes keep their bytecode state at once, about   */
  /* 5 KB each with its context and twilight zone: with one, a page's  */
  /* text and its status line took turns releasing it, and the font    */
  /* program and CVT program ran again at every switch, about 120      */
  /* times a page turn.  Two, so FreeType's pool fits its budget       */
  /* (allocation.cpp's POOL_CAPS); the glyph cache spares most runs.   */
  /* One again, now each is a hint slot of memory of its own (below):  */
  /* the second slot's 6 KB is what the X3 lacked of a fifteenth page  */
  /* (it booted with 14, where the pools' caps come to 15), and the    */
  /* rendered glyphs, kept in their ring whichever size made them,     */
  /* spare a page nearly every run.                                    */
#define TT_HINTED_KEPT  1

  /* Diptyx: without PSRAM, each of the sizes that keep their bytecode   */
  /* state keeps it in a hint slot: memory set aside once, of            */
  /* TT_HINT_SLOT_SIZE bytes, the state's blocks (the execution context  */
  /* and its call stack, the function definitions, the storage area and  */
  /* scaled CVT and a glyph program's copies of them, the twilight zone) */
  /* taken from it one after another and given back all at once as the   */
  /* size lets go of its state.  Making a size's state again, as text    */
  /* changes faces within a page, then allocates nothing, and cannot be  */
  /* refused.  A block the slot has no room for is taken from the face's */
  /* memory as before (and freed there), so a font of any size works: a  */
  /* slot is sized for the built-in faces, the largest of them DejaVu    */
  /* Serif's italics, 6.2 KB with their 141 function definitions and a   */
  /* glyph program's copies of the storage and CVT.                      */
  /*                                                                     */
  /* And the interpreter's stack is on the C stack while a program runs  */
  /* (TT_Run_Context), up to TT_STACK_ON_STACK elements, where the       */
  /* driver kept one as deep as the deepest font declared (6 KB for the  */
  /* Vera faces) for as long as any face was open: it holds nothing      */
  /* between runs, and the task's stack has the room, as it has for the  */
  /* rasterizer's pool, which is not in use at the same time.  A font    */
  /* that declares a deeper stack has the driver's, as before.           */
#if TT_SHARED_STACK
#define TT_HINT_SLOT_SIZE  6272
#define TT_STACK_ON_STACK  1600

  typedef struct  TT_HintSlotRec_
  {
    struct FT_MemoryRec_ memory;   /* what allocates from the slot */
    FT_Memory            heap;     /* the memory beyond it         */
    FT_Byte*             base;
    FT_ULong             used;
    FT_ULong             newest;   /* where its newest block begins: freed, */
                                   /* that one's room is had again (a       */
                                   /* glyph's instructions, copied from a   */
                                   /* file for each glyph)                  */
    struct TT_SizeRec_*  owner;    /* the size whose state it holds */

  } TT_HintSlotRec, *TT_HintSlot;
#endif

  typedef struct  TT_DriverRec_
  {
    FT_DriverRec  root;

    TT_GlyphZoneRec  zone;     /* glyph loader points zone */

    FT_UInt  interpreter_version;

#if TT_SHARED_STACK
    FT_Long*  stack;           /* Diptyx: the stack every size borrows */
    FT_Long   stackSize;       /* Diptyx: its size, in elements        */
    FT_Int    stackUsers;      /* Diptyx: the sizes borrowing it: with */
                               /* none, it is freed, so it lasts no    */
                               /* longer than the faces that need it   */
    /* Diptyx: the sizes whose bytecode state is kept, the one hinted  */
    /* last first; hinting another releases the last's               */
    /* (tt_size_release_bytecode).                                     */
    struct TT_SizeRec_*  hinted[TT_HINTED_KEPT];

    /* Diptyx: and where each keeps it (above). */
    TT_HintSlotRec  hint_slots[TT_HINTED_KEPT];
#endif

  } TT_DriverRec;


#if TT_SHARED_STACK
  /* Diptyx: let go of a size's bytecode state (its execution context, */
  /* storage and CVT, function definitions, and twilight zone), which  */
  /* is made again, the font program and the CVT program run again,   */
  /* when the size is next hinted.  On a board without PSRAM only the  */
  /* size hinted last keeps it: a book's text, headings, and status    */
  /* line had a dozen sizes, each holding about 3 KB.                  */
  FT_LOCAL( void )
  tt_size_release_bytecode( TT_Size  size );
#endif

  /* Note: All of the functions below (except tt_size_reset()) are used    */
  /* as function pointers in a FT_Driver_ClassRec.  Therefore their        */
  /* parameters are of types FT_Face, FT_Size, etc., rather than TT_Face,  */
  /* TT_Size, etc., so that the compiler can confirm that the types and    */
  /* number of parameters are correct.  In all cases the FT_xxx types are  */
  /* cast to their TT_xxx counterparts inside the functions since FreeType */
  /* will always use the TT driver to create them.                         */


  /**************************************************************************
   *
   * Face functions
   */
  FT_LOCAL( FT_Error )
  tt_face_init( FT_Stream      stream,
                FT_Face        ttface,      /* TT_Face */
                FT_Int         face_index,
                FT_Int         num_params,
                FT_Parameter*  params );

  FT_LOCAL( void )
  tt_face_done( FT_Face  ttface );          /* TT_Face */


  /**************************************************************************
   *
   * Size functions
   */
  FT_LOCAL( FT_Error )
  tt_size_init( FT_Size  ttsize );          /* TT_Size */

  FT_LOCAL( void )
  tt_size_done( FT_Size  ttsize );          /* TT_Size */

#ifdef TT_USE_BYTECODE_INTERPRETER

  FT_LOCAL( FT_Error )
  tt_size_run_fpgm( TT_Size  size );

  FT_LOCAL( FT_Error )
  tt_size_run_prep( TT_Size  size );

  FT_LOCAL( FT_Error )
  tt_size_init_bytecode( TT_Size  size,
                         FT_Bool  pedantic );

#endif /* TT_USE_BYTECODE_INTERPRETER */

  FT_LOCAL( void )
  tt_size_reset_height( FT_Size  size );

  FT_LOCAL( FT_Error )
  tt_size_reset( TT_Size  size );


  /**************************************************************************
   *
   * Driver functions
   */
  FT_LOCAL( FT_Error )
  tt_driver_init( FT_Module  ttdriver );    /* TT_Driver */

  FT_LOCAL( void )
  tt_driver_done( FT_Module  ttdriver );    /* TT_Driver */


  /**************************************************************************
   *
   * Slot functions
   */
  FT_LOCAL( FT_Error )
  tt_slot_init( FT_GlyphSlot  slot );


#ifdef TT_SUPPORT_SUBPIXEL_HINTING_MINIMAL

  /*
   * Return the DirectWrite-style ClearType policy for a face and PPEM.
   *
   * Either output pointer may be NULL.
   */
  FT_LOCAL( void )
  tt_face_get_cleartype_policy( TT_Face   face,
                                FT_UInt   ppem,
                                FT_Bool*  symmetric_smoothing,
                                FT_Bool*  grid_fit );

#endif


  /* auxiliary */
#define IS_HINTED( flags )  ( ( flags & FT_LOAD_NO_HINTING ) == 0 )


FT_END_HEADER

#endif /* TTOBJS_H_ */


/* END */
