// Keep the indexed framebuffer for game effects, and augment visible PNG pixels with RGB.
static INT32 R_ColorWrap(INT64 x, INT32 size)
{
	if (!(size & (size - 1)))
		return (UINT64)x & (size - 1);
	const INT32 wrapped = (INT32)(x % size);
	return wrapped < 0 ? wrapped + size : wrapped;
}

static boolean R_DrawWorldColumn(boolean clamped, boolean masked, boolean translated,
	boolean translucent, INT64 sky_step)
{
	if (!dc_rgba_column && !V_HasSoftwareColors())
		return false;
	if (dc_yl < 0 || dc_yh >= vid.height || dc_yl > dc_yh
		|| (unsigned)dc_x >= (unsigned)vid.width)
		return true;

	UINT8 *dest = topleft + (size_t)dc_yl * vid.width + dc_x;
	RGBA_t *colors = V_SoftwareColorsAt(dest, dc_rgba_column != NULL);
	if (!colors)
		return false;

	const INT32 pitch = vid.width;
	if (!dc_rgba_column && !clamped && !masked && !translucent)
	{
		for (INT32 y = dc_yl; y <= dc_yh; y++, colors += pitch)
			colors->rgba = 0;
		return false;
	}

	const boolean sky = sky_step != 0;
	const INT32 length = dc_texheight > 0 ? dc_texheight : dc_postlength;
	if (length <= 0)
		return false;
	INT64 frac = sky
		? (INT64)dc_texturemid * FRACUNIT + sky_step / 2 + ((INT64)dc_yl - (centeryfrac >> FRACBITS)) * sky_step
			- (((centeryfrac & (FRACUNIT - 1)) * sky_step) >> FRACBITS)
		: (INT64)dc_texturemid + FixedMul((dc_yl << FRACBITS) - centeryfrac, dc_iscale);
	const INT64 step = sky ? sky_step : dc_iscale;
	const unsigned shift = sky ? 32 : FRACBITS;
	const UINT8 *blend = translucent ? dc_transmap : NULL;
	const softwareblend_t effect = R_GetSoftwareBlend(blend);
	const UINT8 *translation = translated ? dc_translation : NULL;
	const RGBA_t *palette = V_SoftwarePalette();

	if (dc_rgba_column)
	{
		// Magnified columns often sample the same texel on several scanlines.
		INT32 previous = -1;
		UINT8 lit = 0, opacity = 0;
		RGBA_t front = {0};
		for (INT32 y = dc_yl; y <= dc_yh; y++, frac += step, dest += pitch, colors += pitch)
		{
			const INT64 sample = frac >> shift;
			const INT32 index = dc_texheight > 0 ? R_ColorWrap(sample, length) : (INT32)sample;
			if ((unsigned)index >= (unsigned)length || (clamped && index >= dc_postlength))
				continue;

			if (index != previous)
			{
				const UINT8 raw = dc_source[index];
				const UINT8 mapped = translation ? translation[raw] : raw;
				lit = dc_colormap[mapped];
				const RGBA_t color = dc_rgba_column[(ptrdiff_t)index * dc_rgba_stride];
				opacity = (UINT8)(((unsigned)effect.opacity * color.s.alpha + 127) / 255);
				front = R_LightWorldColor(color, palette, mapped, lit);
				front.s.alpha = color.s.alpha;
				previous = index;
			}
			if (!front.s.alpha)
				continue;
			RGBA_t opaque = front;
			opaque.s.alpha = 255;
			R_BlendWorldColor(colors, opaque, palette, *dest, opacity, effect.style);
			*dest = blend ? blend[(lit << 8) | *dest] : lit;
		}
	}
	else
	{
		for (INT32 y = dc_yl; y <= dc_yh; y++, frac += step, dest += pitch, colors += pitch)
		{
			const INT64 sample = frac >> shift;
			const INT32 index = dc_texheight > 0 ? R_ColorWrap(sample, length) : (INT32)sample;
			if ((unsigned)index >= (unsigned)length || (clamped && index >= dc_postlength))
				continue;
			const UINT8 raw = dc_source[index];
			if (masked && raw == TRANSPARENTPIXEL)
				continue;
			const UINT8 mapped = translation ? translation[raw] : raw;
			const UINT8 lit = dc_colormap[mapped];
			R_WriteWorldColor(colors, NULL, palette, mapped, lit, *dest, effect.opacity, effect.style);
			*dest = blend ? blend[(lit << 8) | *dest] : lit;
		}
	}
	return true;
}
