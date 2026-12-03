/*
 * The FreeType modules Diptyx builds in, replacing FreeType's default list through
 * FT_CONFIG_MODULES_H (set in platformio.ini). The panels are monochrome, so only the
 * monochrome rasterizer is kept; bitmap font formats (BDF, PCF, Windows FNT), SVG and
 * SDF rendering, and rarer outline formats (CID, Type 42, PFR, HVF) are left out.
 */
FT_USE_MODULE( FT_Module_Class, autofit_module_class )
FT_USE_MODULE( FT_Driver_ClassRec, tt_driver_class )
FT_USE_MODULE( FT_Driver_ClassRec, t1_driver_class )
FT_USE_MODULE( FT_Driver_ClassRec, cff_driver_class )
FT_USE_MODULE( FT_Module_Class, psaux_module_class )
FT_USE_MODULE( FT_Module_Class, psnames_module_class )
FT_USE_MODULE( FT_Module_Class, pshinter_module_class )
FT_USE_MODULE( FT_Module_Class, sfnt_module_class )
FT_USE_MODULE( FT_Renderer_Class, ft_raster1_renderer_class )
