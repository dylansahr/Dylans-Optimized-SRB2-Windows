#ifndef R_WORLDCOLOR_H
#define R_WORLDCOLOR_H

#include "r_data.h"
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

static inline RGBA_t R_LightWorldColor(RGBA_t color, const RGBA_t *palette, UINT8 source, UINT8 lit)
{
	if (source == lit)
		return color;

	// Preserve the PNG's color detail while applying the indexed light change.
	const RGBA_t base = palette[source], light = palette[lit];
#if defined(__SSE2__) || defined(_M_X64)
	const __m128i zero = _mm_setzero_si128();
	const __m128i rgb = _mm_unpacklo_epi8(_mm_cvtsi32_si128((INT32)color.rgba), zero);
	const __m128i from = _mm_unpacklo_epi8(_mm_cvtsi32_si128((INT32)base.rgba), zero);
	const __m128i to = _mm_unpacklo_epi8(_mm_cvtsi32_si128((INT32)light.rgba), zero);
	const __m128i result = _mm_add_epi16(rgb, _mm_sub_epi16(to, from));
	const UINT8 alpha = color.s.alpha;
	color.rgba = (UINT32)_mm_cvtsi128_si32(_mm_packus_epi16(result, zero));
	color.s.alpha = alpha;
#else
	color.s.red = max(0, min(255, color.s.red + light.s.red - base.s.red));
	color.s.green = max(0, min(255, color.s.green + light.s.green - base.s.green));
	color.s.blue = max(0, min(255, color.s.blue + light.s.blue - base.s.blue));
#endif
	return color;
}

static inline void R_BlendWorldColor(RGBA_t *dest, RGBA_t front, const RGBA_t *palette,
	UINT8 background, UINT8 opacity, INT32 style)
{
	if (opacity == 255 && style == AST_TRANSLUCENT)
	{
		*dest = front;
		return;
	}
	if (!opacity && style != AST_MODULATE)
		return;

	const RGBA_t back = dest->s.alpha ? *dest : palette[background];
	if (style == AST_ADD)
	{
		// The additive effect scales by 1/256 and saturates on each channel.
		dest->s.red = min(255u, back.s.red + ((front.s.red * (unsigned)opacity) >> 8));
		dest->s.green = min(255u, back.s.green + ((front.s.green * (unsigned)opacity) >> 8));
		dest->s.blue = min(255u, back.s.blue + ((front.s.blue * (unsigned)opacity) >> 8));
		dest->s.alpha = 255;
	}
	else
		dest->rgba = ASTBlendPixel(back, front, style, opacity);
}

static inline void R_WriteWorldColor(RGBA_t *dest, const RGBA_t *color, const RGBA_t *palette,
	UINT8 source, UINT8 lit, UINT8 background, UINT8 opacity, INT32 style)
{
	if (!color && opacity == 255 && style == AST_TRANSLUCENT)
	{
		dest->rgba = 0;
		return;
	}
	if (!color && !dest->s.alpha)
		return;

	RGBA_t front = palette[lit];
	if (color)
	{
		front = R_LightWorldColor(*color, palette, source, lit);
		opacity = (UINT8)(((unsigned)opacity * color->s.alpha + 127) / 255);
	}
	front.s.alpha = 255;
	R_BlendWorldColor(dest, front, palette, background, opacity, style);
}

#endif
