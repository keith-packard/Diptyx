/****************************************************************************
 *
 * ttinterp.h
 *
 *   TrueType bytecode interpreter (specification).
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


#ifndef TTINTERP_H_
#define TTINTERP_H_

#include "ttobjs.h"
#include <freetype/internal/ftpstore.h>   /* Diptyx: the word store */


FT_BEGIN_HEADER


  /**************************************************************************
   *
   * Rounding mode constants.
   */
#define TT_Round_Off             5
#define TT_Round_To_Half_Grid    0
#define TT_Round_To_Grid         1
#define TT_Round_To_Double_Grid  2
#define TT_Round_Up_To_Grid      4
#define TT_Round_Down_To_Grid    3
#define TT_Round_Super           6
#define TT_Round_Super_45        7


  /**************************************************************************
   *
   * EXECUTION SUBTABLES
   *
   * These sub-tables relate to instruction execution.
   *
   */


#define TT_MAX_CODE_RANGES  3


  /**************************************************************************
   *
   * There can only be 3 active code ranges at once:
   *   - the Font Program
   *   - the CVT Program
   *   - a glyph's instructions set
   */
  typedef enum  TT_CodeRange_Tag_
  {
    tt_coderange_none = 0,
    tt_coderange_font,
    tt_coderange_cvt,
    tt_coderange_glyph

  } TT_CodeRange_Tag;


  typedef struct  TT_CodeRange_
  {
    FT_Byte*  base;
    FT_Long   size;

    /* Diptyx: a range of a font read from a stream is not in memory   */
    /* (`base' is null): it is at `offset' in the stream, and read     */
    /* through the execution context's code window as it runs          */
    /* (tt_set_code_range_at).                                         */
    FT_Bool   streamed;
    FT_ULong  offset;

  } TT_CodeRange;

  typedef TT_CodeRange  TT_CodeRangeTable[TT_MAX_CODE_RANGES];


  /**************************************************************************
   *
   * Defines a function/instruction definition record.
   */
  typedef struct  TT_DefRecord_
  {
    FT_Int    range;          /* in which code range is it located?     */
    FT_Long   start;          /* where does it start?                   */
    FT_Long   end;            /* where does it end?                     */
    FT_UInt   opc;            /* function #, or instruction code        */
    FT_Bool   active;         /* is it active?                          */

  } TT_DefRecord, *TT_DefArray;

#if TT_SHARED_STACK
  /* Diptyx: without PSRAM a definition is kept as these twelve bytes, */
  /* where a record is 20: a font may define any number of functions   */
  /* (the DejaVu faces have 141, 2.8 KB), and the size's memory holds  */
  /* the first of them, the word store (ftpstore.h) the rest, three    */
  /* words each.  The interpreter reads one as a copy (ttinterp.c's    */
  /* tt_def_at) and writes it back.                                    */
  typedef struct  TT_DefKeptRec_
  {
    FT_ULong   start;
    FT_ULong   end;
    FT_UShort  opc;
    FT_Byte    range;
    FT_Bool    active;

  } TT_DefKeptRec;
#endif


  /**************************************************************************
   *
   * Function types used by the interpreter, depending on various modes
   * (e.g. the rounding mode, whether to render a vertical or horizontal
   * line etc).
   *
   */

  /* Rounding function */
  typedef FT_F26Dot6
  (*TT_Round_Func)( TT_ExecContext  exc,
                    FT_F26Dot6      distance,
                    FT_F26Dot6      compensation );

  /* Point displacement along the freedom vector routine */
  typedef void
  (*TT_Move_Func)( TT_ExecContext  exc,
                   TT_GlyphZone    zone,
                   FT_UShort       point,
                   FT_F26Dot6      distance );

  /* Distance projection along one of the projection vectors */
  typedef FT_F26Dot6
  (*TT_Project_Func)( TT_ExecContext  exc,
                      FT_Pos          dx,
                      FT_Pos          dy );

  /* getting current ppem.  Take care of non-square pixels if necessary */
  typedef FT_Long
  (*TT_Cur_Ppem_Func)( TT_ExecContext  exc );

  /* reading a cvt value.  Take care of non-square pixels if necessary */
  typedef FT_F26Dot6
  (*TT_Get_CVT_Func)( TT_ExecContext  exc,
                      FT_ULong        idx );

  /* setting or moving a cvt value.  Take care of non-square pixels  */
  /* if necessary                                                    */
  typedef void
  (*TT_Set_CVT_Func)( TT_ExecContext  exc,
                      FT_ULong        idx,
                      FT_F26Dot6      value );


  /**************************************************************************
   *
   * This structure defines a call record, used to manage function calls.
   */
#if TT_SHARED_STACK

  /*
   * Diptyx: without PSRAM, a size's storage area and scaled CVT are
   * cells of one array, the storage first, of which the size's memory
   * (its hint slot, ttobjs.h) holds as many of the first as it has room
   * for, and the word store (ftpstore.h) the rest: a font may have any
   * number of control values (Arial Unicode MS has 1,596, 6.4 KB, more
   * than a slot), and the interpreter reaches them only here.
   *
   * FreeType has a glyph's programs change a copy of both, made when
   * the first is written, so that the size's own are as its CVT program
   * left them for the next glyph: a second array as large, for most
   * glyphs of most fonts.  Here they change the size's own, each cell's
   * value noted the first time it is written (TT_UndoRec), and the
   * values are put back before the next glyph.  TT_UNDO_KEPT of them
   * are noted in memory, which is all that all but six glyphs in ten
   * thousand change (of 544 fonts' at two sizes; the most was 492), and
   * more in the word store, TT_UNDO_SPILL_MOST at most, where a cell
   * may be noted again each time it is written: past that the glyph is
   * short of memory.
   */
  typedef struct  TT_UndoRec_
  {
    FT_ULong  cell;
    FT_Long   value;

  } TT_UndoRec;

#if !defined( TT_UNDO_KEPT )
#define TT_UNDO_KEPT        128
#endif
#define TT_UNDO_SPILL_MOST  16384

  /* where each lies in the word store: the cells past those in memory */
  /* first, the others where tt_size_init_bytecode puts them           */
#define TT_KEPT_CELLS( exec )                                        \
          ( (FT_ULong)(exec)->storeSize + (exec)->cvtSize )
#define TT_WSTORE_CELL( exec, cell )  ( (cell) - (exec)->keptCells )
#define TT_WSTORE_STACK( exec )  ( (exec)->stackAt )
#define TT_WSTORE_UNDO( exec )   ( (exec)->undoAt )

#define TT_KEPT_GET( exec, cell )                                    \
          ( (cell) < (exec)->keptCells                               \
              ? (exec)->kept[cell]                                   \
              : ft_wstore_get( TT_WSTORE_CELL( exec, cell ) ) )
#define TT_KEPT_SET( exec, cell, value )                             \
          do                                                         \
          {                                                          \
            if ( (cell) < (exec)->keptCells )                        \
              (exec)->kept[cell] = (value);                          \
            else                                                     \
              ft_wstore_set( TT_WSTORE_CELL( exec, cell ), value );  \
          } while ( 0 )

#define TT_STORAGE_CELL( exec, i )  ( (FT_ULong)( i ) )
#define TT_CVT_CELL( exec, i )                                       \
          ( (FT_ULong)(exec)->storeSize + (FT_ULong)( i ) )

#define TT_STORAGE_GET( exec, i )                                    \
          TT_KEPT_GET( exec, TT_STORAGE_CELL( exec, i ) )
#define TT_STORAGE_SET( exec, i, value )                             \
          TT_KEPT_SET( exec, TT_STORAGE_CELL( exec, i ), value )
#define TT_CVT_GET( exec, i )                                        \
          TT_KEPT_GET( exec, TT_CVT_CELL( exec, i ) )
#define TT_CVT_SET( exec, i, value )                                 \
          TT_KEPT_SET( exec, TT_CVT_CELL( exec, i ), value )

#else /* !TT_SHARED_STACK */

#define TT_STORAGE_GET( exec, i )         ( (exec)->storage[i] )
#define TT_STORAGE_SET( exec, i, value )  ( (exec)->storage[i] = (value) )
#define TT_CVT_GET( exec, i )             ( (exec)->cvt[i] )
#define TT_CVT_SET( exec, i, value )      ( (exec)->cvt[i] = (value) )

#endif /* !TT_SHARED_STACK */


  typedef struct  TT_CallRec_
  {
    FT_Int   Caller_Range;
    FT_Long  Caller_IP;
    FT_Long  Cur_Count;

#if TT_SHARED_STACK
    FT_Long  Def_Start;  /* Diptyx: where the FDEF or IDEF starts and */
    FT_Long  Def_End;    /* ends, as its record may not be in memory  */
#else
    TT_DefRecord  *Def; /* either FDEF or IDEF */
#endif

  } TT_CallRec, *TT_CallStack;


  /**************************************************************************
   *
   * The main structure for the interpreter which collects all necessary
   * variables and states.
   *
   * Members that are initialized by `TT_Load_Context` are marked with '!'.
   * Members that are initialized by `TT_Run_Context` are marked with '@'.
   */
  typedef struct  TT_ExecContextRec_
  {
    TT_Face            face;       /* ! */
    TT_Size            size;       /* ! */
    FT_Memory          memory;
    TT_Interpreter     interpreter;

    /* instructions state */

    FT_Error           error;      /* last execution error */

    FT_Long            top;        /* @! top of exec. stack */

    FT_Long            stackSize;  /* ! size of exec. stack */
    FT_Long*           stack;      /* ! current exec. stack */
#if TT_SHARED_STACK
    FT_Long*           kept;       /* Diptyx: storage and CVT, which   */
                                   /* stay with the size (ttobjs.h):   */
    FT_ULong           keptCells;  /* the first of their cells, the    */
                                   /* rest being in the word store     */
                                   /* (TT_KEPT_GET, below)             */

    /* Diptyx: what a glyph's programs have changed of them, to be put */
    /* back before the next glyph (tt_kept_undo)                       */
    struct TT_UndoRec_*  undo;
    FT_UInt              undoCount;    /* in `undo'                    */
    FT_ULong             undoSpilled;  /* and past it, in the store    */

    /* Diptyx: the stack as the font may fill it, of which `stack' is  */
    /* the top `stackSize' elements at most, those beneath them in the */
    /* word store, `stackBase' of them (tt_stack_slide)                */
    FT_Long            stackMost;
    FT_Long            stackBase;
    FT_ULong           stackAt;    /* where in the store               */
    FT_ULong           undoAt;     /* and where the notes are          */

    /* Diptyx: the function and instruction definitions as they are   */
    /* kept (TT_DefKeptRec): the first `keptDefs' here, the rest in   */
    /* the word store from `defsAt'; `FDefs' and `IDefs' are unused.  */
    /* `defCopy' is the records read last (tt_def_at).                */
    TT_DefKeptRec*     defs;
    FT_UInt            keptDefs;
    FT_ULong           defsAt;
    TT_DefRecord       defCopy[2];
    FT_UInt            defNext;
#endif

    FT_Long            args;
    FT_Long            new_top;    /* new top after exec. */

    TT_GlyphZoneRec    zp0,        /* @! zone records */
                       zp1,        /* @!              */
                       zp2,        /* @!              */
                       pts,        /*  !              */
                       twilight;   /*  !              */

    FT_Long            pointSize;  /* ! in 26.6 format */
    FT_Size_Metrics    metrics;    /* !                */
    TT_Size_Metrics    tt_metrics; /* ! size metrics   */

    TT_GraphicsState   GS;         /* !@ current graphics state */

    FT_Int             iniRange;  /* initial code range number   */
    FT_Int             curRange;  /* current code range number   */
    FT_Byte*           code;      /* current code range          */
    FT_Long            IP;        /* current instruction pointer */
    FT_Long            codeSize;  /* size of current range       */

    /* Diptyx: the current range when it is a streamed one (`code' is  */
    /* null): where it is in the font's stream, and the bytes of it    */
    /* last read, `codeWindowLen' of them from `codeWindowAt' in the   */
    /* range.  The font's programs and its glyphs' instructions were   */
    /* copies in memory for a font read from a file, as large as the   */
    /* font makes them, the font program for as long as the face was   */
    /* open (3.6 KB for DejaVu Serif's italics).                       */
    FT_ULong           codeOffset;
    FT_Long            codeWindowAt;
    FT_Long            codeWindowLen;
    FT_Byte            codeWindow[64];

    FT_Byte            opcode;    /* current opcode             */
    FT_Int             length;    /* opcode length or increment */

    FT_ULong           cvtSize;   /* ! */
    FT_Long*           cvt;       /* ! */
    FT_ULong           glyfCvtSize;
    FT_Long*           glyfCvt;   /* cvt working copy for glyph */

    FT_UInt            glyphSize; /* ! glyph instructions buffer size */
    FT_Byte*           glyphIns;  /* ! glyph instructions buffer      */
    FT_Bool            glyphInsInPlace;  /* Diptyx: `glyphIns' is the   */
                                         /* font's own bytes (a font in */
                                         /* memory), not a copy to free */
    FT_Bool            glyphInsStreamed; /* Diptyx: or they are left in */
    FT_ULong           glyphInsOffset;   /* the font's stream, at this  */
                                         /* offset (`glyphIns' null)    */

    FT_UInt            numFDefs;  /* ! number of function defs         */
    FT_UInt            maxFDefs;  /* ! maximum number of function defs */
    TT_DefArray        FDefs;     /*   table of FDefs entries          */

    FT_UInt            numIDefs;  /* ! number of instruction defs */
    FT_UInt            maxIDefs;  /* ! maximum number of ins defs */
    TT_DefArray        IDefs;     /*   table of IDefs entries     */

    FT_UInt            maxFunc;   /* ! maximum function index    */
    FT_UInt            maxIns;    /* ! maximum instruction index */

    FT_Int             callTop,    /* @! top of call stack during execution */
                       callSize;   /*    size of call stack                 */
    TT_CallStack       callStack;  /*    call stack                         */

    FT_UShort          maxPoints;    /* capacity of this context's `pts' */
    FT_Short           maxContours;  /* record, expressed in points and  */
                                     /* contours.                        */

    TT_CodeRangeTable  codeRangeTable;  /* ! table of valid code ranges */
                                        /*   useful for the debugger    */

    FT_UShort          storeSize;    /* ! size of current storage */
    FT_Long*           storage;      /* ! storage area            */
    FT_UShort          glyfStoreSize;
    FT_Long*           glyfStorage;  /* storage working copy for glyph */

    FT_F26Dot6         period;     /* values used for the */
    FT_F26Dot6         phase;      /* `SuperRounding'     */
    FT_F26Dot6         threshold;

    FT_Bool            instruction_trap; /* ! If `True', the interpreter   */
                                         /*   exits after each instruction */

    FT_Bool            is_composite;     /* true if the glyph is composite  */
    FT_Bool            pedantic_hinting; /* true if pedantic interpretation */

    /* latest interpreter additions */

    TT_Round_Func      func_round;     /* current rounding function   */

    FT_Vector          moveVector;     /* "projected" freedom vector  */

    TT_Project_Func    func_project,   /* current projection function */
                       func_dualproj,  /* current dual proj. function */
                       func_freeProj;  /* current freedom proj. func  */

    TT_Move_Func       func_move;      /* current point move function     */
    TT_Move_Func       func_move_orig; /* move original position function */

    TT_Cur_Ppem_Func   func_cur_ppem;  /* get current proj. ppem value  */

    TT_Get_CVT_Func    func_read_cvt;  /* read a cvt entry              */
    TT_Set_CVT_Func    func_write_cvt; /* write a cvt entry (in pixels) */
    TT_Set_CVT_Func    func_move_cvt;  /* incr a cvt entry (in pixels)  */

    FT_Bool            grayscale;      /* bi-level hinting and */
                                       /* grayscale rendering  */

#ifdef TT_SUPPORT_SUBPIXEL_HINTING_MINIMAL
    /*
     * FreeType supports ClearType-like hinting of TrueType fonts through
     * the version 40 interpreter.  This is achieved through several hacks
     * in the base (v35) interpreter, as detailed below.
     *
     * ClearType is an umbrella term for several rendering techniques
     * employed by Microsoft's various GUI and rendering toolkit
     * implementations, most importantly: subpixel rendering for using the
     * RGB subpixels of LCDs to approximately triple the perceived
     * resolution on the x-axis and subpixel hinting for positioning stems
     * on subpixel borders.  TrueType programming is explicit, i.e., fonts
     * must be programmed to take advantage of ClearType's possibilities.
     *
     * When ClearType was introduced, it seemed unlikely that all fonts
     * would be reprogrammed, so Microsoft decided to implement a backward
     * compatibility mode.  It employs several simple to complicated
     * assumptions and tricks, many of them font-dependent, that modify the
     * interpretation of the bytecode contained in these fonts to retrofit
     * them into a ClearType-y look.  The quality of the results varies.
     * Most (web)fonts that were released since then have come to rely on
     * these hacks to render correctly, even some of Microsoft's flagship
     * fonts (e.g., Calibri, Cambria, Segoe UI).
     *
     * FreeType's minimal subpixel hinting code (interpreter version 40)
     * employs a small list of font-agnostic hacks loosely based on the
     * public information available on Microsoft's compatibility mode[2].
     * The focus is on modern (web)fonts rather than legacy fonts that were
     * made for monochrome rendering.  It will not match ClearType rendering
     * exactly.  Unlike the `Infinality' code (interpreter version 38) that
     * came before, it will not try to toggle hacks for specific fonts for
     * performance and complexity reasons.  It will fall back to version 35
     * behavior for tricky fonts[1] or when monochrome rendering is
     * requested.
     *
     * Major hacks
     *
     * - Any point movement on the x axis is ignored (cf. `Direct_Move' and
     *   `Direct_Move_X').  This has the smallest code footprint and single
     *   biggest effect.  The ClearType way to increase resolution is
     *   supersampling the x axis, the FreeType way is ignoring instructions
     *   on the x axis, which gives the same result in the majority of
     *   cases.
     *
     * - Points are not moved post-IUP (neither on the x nor on the y axis),
     *   except the x component of diagonal moves post-IUP (cf.
     *   `Direct_Move', `Direct_Move_Y', `Move_Zp2_Point').  Post-IUP
     *   changes are commonly used to `fix' pixel patterns which has little
     *   use outside monochrome rendering.
     *
     * - SHPIX and DELTAP don't execute unless moving a composite on the
     *   y axis or moving a previously y touched point.  SHPIX additionally
     *   denies movement on the x axis (cf. `Ins_SHPIX' and `Ins_DELTAP').
     *   Both instructions are commonly used to `fix' pixel patterns for
     *   monochrome or Windows's GDI rendering but make little sense for
     *   FreeType rendering.  Both can distort the outline.  See [2] for
     *   details.
     *
     * - The hdmx table and modifications to phantom points are ignored.
     *   Bearings and advance widths remain unchanged (except rounding them
     *   outside the interpreter!), cf. `compute_glyph_metrics' and
     *   `TT_Hint_Glyph'.  Letting non-native-ClearType fonts modify spacing
     *   might mess up spacing.
     *
     * Minor hacks
     *
     * - FLIPRGON, FLIPRGOFF, and FLIPPT don't execute post-IUP.  This
     *   prevents dents in e.g. Arial-Regular's `D' and `G' glyphs at
     *   various sizes.
     *
     * (Post-IUP is the state after both IUP[x] and IUP[y] have been
     * executed.)
     *
     * The best results are achieved for fonts that were from the outset
     * designed with ClearType in mind, meaning they leave the x axis mostly
     * alone and don't mess with the `final' outline to produce more
     * pleasing pixel patterns.  The harder the designer tried to produce
     * very specific patterns (`superhinting') for pre-ClearType-displays,
     * the worse the results.
     *
     * Microsoft defines a way to turn off backward compatibility and
     * interpret instructions as before (called `native ClearType')[2][3].
     * The font designer then regains full control and is responsible for
     * making the font work correctly with ClearType without any
     * hand-holding by the interpreter or rasterizer[4].  The v40
     * interpreter assumes backward compatibility by default, which can be
     * turned off the same way by executing the following in the control
     * program (cf. `Ins_INSTCTRL').
     *
     *   #PUSH 4,3
     *   INSTCTRL[]
     *
     * [1] Tricky fonts as FreeType defines them rely on the bytecode
     *     interpreter to display correctly.  Hacks can interfere with them,
     *     so they get treated like native ClearType fonts (v40 with
     *     backward compatibility turned off).  Cf. `TT_RunIns'.
     *
     * [2] Proposed by Microsoft's Greg Hitchcock in
     *     https://www.microsoft.com/typography/cleartype/truetypecleartype.aspx
     *
     * [3] Beat Stamm describes it in more detail:
     *     http://rastertragedy.com/RTRCh4.htm#Sec12.
     *
     * [4] The list of `native ClearType' fonts is small at the time of this
     *     writing; I found the following on a Windows 10 Update 1511
     *     installation: Constantia, Corbel, Sitka, Malgun Gothic, Microsoft
     *     JhengHei (Bold and UI Bold), Microsoft YaHei (Bold and UI Bold),
     *     SimSun, NSimSun, and Yu Gothic.
     *
     */

    /*
     * Native ClearType horizontal execution state.  Microsoft ClearType
     * uses a 1/16-pixel grid in the ClearType direction; version 40
     * approximates this by leaving rounded horizontal point moves
     * unrounded.
     */
    FT_Bool  native_cleartype_x;

    /* Activate backward compatibility (bit 2) and track IUP (bits 0-1). */
    /* If this is zero, it means that the interpreter is either in v35   */
    /* or in native ClearType mode.                                      */
    FT_Int             backward_compatibility;

    FT_Render_Mode     mode;  /* target render mode */

#endif /* TT_SUPPORT_SUBPIXEL_HINTING_MINIMAL */

    /* We maintain two counters (in addition to the instruction counter) */
    /* that act as loop detectors for LOOPCALL and jump opcodes with     */
    /* negative arguments.                                               */
    FT_ULong           loopcall_counter;
    FT_ULong           loopcall_counter_max;
    FT_ULong           neg_jump_counter;
    FT_ULong           neg_jump_counter_max;

  } TT_ExecContextRec;


  /* Diptyx: let go of a glyph's instructions: a copy is freed (with */
  /* `memory', in the caller's scope), the font's own bytes are not. */
#define TT_EXEC_FORGET_GLYPH_INS( exec )       \
          do                                   \
          {                                    \
            if ( !(exec)->glyphInsInPlace )    \
              FT_FREE( (exec)->glyphIns );     \
            (exec)->glyphIns         = NULL;   \
            (exec)->glyphSize        = 0;      \
            (exec)->glyphInsInPlace  = 0;      \
            (exec)->glyphInsStreamed = 0;      \
          } while ( 0 )


  extern const TT_GraphicsState  tt_default_graphics_state;


  FT_LOCAL( void )
  TT_Set_CodeRange( TT_ExecContext  exec,
                    FT_Int          range,
                    FT_Byte*        base,
                    FT_Long         length );

  /* Diptyx: the same for a range left in the font's stream, `length' */
  /* bytes at `offset' (TT_CodeRange).                                */
  FT_LOCAL( void )
  tt_set_code_range_at( TT_ExecContext  exec,
                        FT_Int          range,
                        FT_ULong        offset,
                        FT_Long         length );

  FT_LOCAL( void )
  TT_Clear_CodeRange( TT_ExecContext  exec,
                      FT_Int          range );


  /**************************************************************************
   *
   * @Function:
   *   TT_New_Context
   *
   * @Description:
   *   Create a `TT_ExecContext`.  Note that there is now an execution
   *   context per `TT_Size` that is not shared among faces.
   *
   * @Input:
   *   driver ::
   *     A handle to the driver, used for memory allocation.
   *
   * @Return:
   *   A handle to a new empty execution context.
   *
   * @Note:
   *   Only the glyph loader and debugger should call this function.
   *   (And right now only the glyph loader uses it.)
   */
  FT_EXPORT( TT_ExecContext )
  TT_New_Context( TT_Driver  driver );

  /* Diptyx: the same, allocated (and later freed) with `memory', a */
  /* size's hint slot (ttobjs.h).                                   */
  FT_LOCAL( TT_ExecContext )
  tt_new_context_in( TT_Driver  driver,
                     FT_Memory  memory );


  FT_LOCAL( void )
  TT_Done_Context( TT_ExecContext  exec );

  FT_LOCAL( void )
  TT_Load_Context( TT_ExecContext  exec,
                   TT_Face         face,
                   TT_Size         size );

  FT_LOCAL( void )
  TT_Save_Context( TT_ExecContext  exec,
                   TT_Size         size );

  FT_LOCAL( FT_Error )
  TT_Run_Context( TT_ExecContext  exec,
                  TT_Size         size );


  /**************************************************************************
   *
   * @Function:
   *   TT_RunIns
   *
   * @Description:
   *   Executes one or more instruction in the execution context.  This
   *   is the main function of the TrueType opcode interpreter.
   *
   * @Input:
   *   exec ::
   *     A handle to the target execution context.
   *
   * @Return:
   *   FreeType error code.  0 means success.
   *
   * @Note:
   *   Only the object manager and debugger should call this function.
   *
   *   This function is publicly exported because it is directly
   *   invoked by the TrueType debugger.
   */
  FT_EXPORT( FT_Error )
  TT_RunIns( void*  exec );


FT_END_HEADER

#endif /* TTINTERP_H_ */


/* END */
