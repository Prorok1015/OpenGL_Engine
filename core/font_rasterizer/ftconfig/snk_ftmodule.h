/*
 * The FreeType modules this library links (EPIC-68, #1651): the TrueType driver with the modules it needs, the smooth renderer
 * and the SDF renderers. The default list also has the BDF, PCF, Type 1, CFF, PFR, FNT and CID drivers and an SVG renderer: their
 * parsers are not reachable from FT_New_Memory_Face (the BDF and PCF code is under its own MIT licence, which we do not ship).
 * No include guard and no #pragma once: ftinit.c includes this file twice with different FT_USE_MODULE definitions.
 * Add a driver here together with its licence in THIRD_PARTY_NOTICES.md (a CFF font needs psaux, pshinter and cff_driver_class).
 */
FT_USE_MODULE( FT_Driver_ClassRec, tt_driver_class )
FT_USE_MODULE( FT_Module_Class, psnames_module_class )
FT_USE_MODULE( FT_Module_Class, sfnt_module_class )
FT_USE_MODULE( FT_Renderer_Class, ft_smooth_renderer_class )
FT_USE_MODULE( FT_Renderer_Class, ft_sdf_renderer_class )
FT_USE_MODULE( FT_Renderer_Class, ft_bitmap_sdf_renderer_class )
