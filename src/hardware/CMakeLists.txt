target_sources(SRB2SDL2 PRIVATE
	hw_bsp.c
	hw_draw.c
	hw_light.c
	hw_main.c
	hw_clip.c
	hw_md2.c
	hw_cache.c
	hw_md2load.c
	hw_md3load.c
	hw_model.c
	hw_batching.c
	hw_shaders.c
	r_opengl/r_opengl.c
	model7z.c
	7z/Bcj2.c
	7z/Bra.c
	7z/Bra86.c
	7z/BraIA64.c
	7z/CpuArch.c
	7z/Delta.c
	7z/Lzma2Dec.c
	7z/LzmaDec.c
	7z/Ppmd7.c
	7z/Ppmd7Dec.c
	7z/7zCrc.c
	7z/7zCrcOpt.c
	7z/7zArcIn.c
	7z/7zBuf.c
	7z/7zBuf2.c
	7z/7zDec.c
	7z/7zStream.c
)

set_source_files_properties(7z/7zDec.c PROPERTIES COMPILE_DEFINITIONS "Z7_PPMD_SUPPORT;Z7_EXTRACT_ONLY")
