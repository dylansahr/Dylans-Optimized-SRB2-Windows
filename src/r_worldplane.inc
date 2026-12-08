static INT32 R_WrapWorldFlatCoordinate(INT64 coord, INT32 size)
{
	if (!(size & (size - 1)))
		return (UINT64)coord & (size - 1);
	const INT32 remainder = (INT32)(coord % size);
	return remainder < 0 ? remainder + size : remainder;
}

boolean R_DrawWorldPlane(const RGBA_t *world_flat_rgba, INT32 world_span_type, boolean tilted, boolean sprite, UINT8 flips)
{
	if (!world_flat_rgba && !V_HasSoftwareColors())
		return false;
	UINT8 *dest = topleft + (size_t)ds_y * vid.width + ds_x1;
	const INT32 count = ds_x2 - ds_x1 + 1;
	if (count <= 0)
		return true;
	RGBA_t *colors = V_SoftwareColorsAt(dest, world_flat_rgba != NULL);
	if (!colors)
		return false;

	const boolean mask = world_span_type == SPANDRAWFUNC_SPLAT || world_span_type == SPANDRAWFUNC_TILTEDSPLAT
		|| world_span_type == SPANDRAWFUNC_TRANSSPLAT || world_span_type == SPANDRAWFUNC_TILTEDTRANSSPLAT;
	const boolean water = world_span_type == SPANDRAWFUNC_WATER || world_span_type == SPANDRAWFUNC_TILTEDWATER
		|| world_span_type == SPANDRAWFUNC_WATERSOLID || world_span_type == SPANDRAWFUNC_TILTEDWATERSOLID;
	const boolean translucent = (sprite && ds_transmap) || water || world_span_type == SPANDRAWFUNC_TRANS || world_span_type == SPANDRAWFUNC_TILTEDTRANS
		|| world_span_type == SPANDRAWFUNC_TRANSSPLAT || world_span_type == SPANDRAWFUNC_TILTEDTRANSSPLAT
		|| world_span_type == SPANDRAWFUNC_TRANSSOLID || world_span_type == SPANDRAWFUNC_TILTEDTRANSSOLID;

	if (!world_flat_rgba && !sprite && !mask && !translucent)
	{
		memset(colors, 0, count * sizeof *colors);
		return false;
	}

	if (world_flat_rgba && !tilted && !sprite && !translucent && !mask)
	{
		const RGBA_t *palette = V_SoftwarePalette();
		const INT32 width = ds_flatwidth, height = ds_flatheight;
		INT64 u = ds_xfrac, v = ds_yfrac;
		for (INT32 x = 0; x < count; x++, u += ds_xstep, v += ds_ystep)
		{
			const size_t spot = ds_solidcolor ? 0
				: (size_t)R_WrapWorldFlatCoordinate(v >> FRACBITS, height) * width
					+ R_WrapWorldFlatCoordinate(u >> FRACBITS, width);
			const RGBA_t color = world_flat_rgba[spot];
			if (!color.s.alpha)
				continue;
			const UINT8 raw = ds_source[spot], lit = ds_colormap[raw];
			RGBA_t front = R_LightWorldColor(color, palette, raw, lit);
			front.s.alpha = 255;
			R_BlendWorldColor(colors + x, front, palette, dest[x], color.s.alpha, AST_TRANSLUCENT);
			dest[x] = lit;
		}
		return true;
	}

	const UINT8 *blend = translucent ? ds_transmap : NULL;
	const softwareblend_t effect = R_GetSoftwareBlend(blend);
	const RGBA_t *palette = V_SoftwarePalette();
	const UINT16 *sprite_indices = (const UINT16 *)ds_source;
	const UINT8 *background = water ? screens[1] + (dest - screens[0]) + ds_bgofs * vid.width : dest;
	double iz = ds_sz.z + ds_sz.y * (centery - ds_y) + ds_sz.x * (ds_x1 - centerx);
	double uz = ds_su.z + ds_su.y * (centery - ds_y) + ds_su.x * (ds_x1 - centerx);
	double vz = ds_sv.z + ds_sv.y * (centery - ds_y) + ds_sv.x * (ds_x1 - centerx);
	INT64 u = ds_xfrac, v = ds_yfrac + (water ? ds_waterofs : 0);
	if (tilted && !sprite)
		R_CalcSlopeLight();

	for (INT32 x = 0; x < count; x++)
	{
		const lighttable_t *light = tilted && !sprite
			? planezlight[tiltlighting[ds_x1 + x]] + (ds_colormap - colormaps) : ds_colormap;
		size_t spot = 0;
		if (!ds_solidcolor)
		{
			if (tilted)
			{
				const double a = uz / iz, b = vz / iz;
				iz += ds_sz.x;
				uz += ds_su.x;
				vz += ds_sv.x;
				if (!isfinite(a) || !isfinite(b) || fabs(a) >= (double)INT64_MAX || fabs(b) >= (double)INT64_MAX)
					continue;
				u = (INT64)a;
				v = (INT64)b + (water ? ((INT64)ds_waterofs * ((INT64)1 << (ds_powersoftwo ? nflatshiftup : 0))) : 0);
			}
			if (tilted && ds_powersoftwo)
				spot = (((UINT32)v >> nflatyshift) & nflatmask) | ((UINT32)u >> nflatxshift);
			else
			{
				const INT32 s = R_WrapWorldFlatCoordinate(u >> FRACBITS, ds_flatwidth);
				const INT32 t = R_WrapWorldFlatCoordinate(v >> FRACBITS, ds_flatheight);
				spot = (size_t)t * ds_flatwidth + s;
			}
		}
		u += ds_xstep;
		v += ds_ystep;
		if (sprite && (ds_y <= mceilingclip[ds_x1 + x] || ds_y >= mfloorclip[ds_x1 + x]))
			continue;

		const UINT16 texel = sprite && !ds_solidcolor ? sprite_indices[spot] : ds_source[spot] | 0xff00;
		const UINT8 raw = (UINT8)texel;
		const RGBA_t *color = NULL;
		if (world_flat_rgba)
		{
			size_t color_spot = spot;
			if (flips)
			{
				const size_t s = spot % ds_flatwidth, t = spot / ds_flatwidth;
				const size_t col = (flips & PICFLAGS_XFLIP) ? ds_flatwidth - 1 - s : s;
				const size_t row = (flips & PICFLAGS_YFLIP) ? ds_flatheight - 1 - t : t;
				color_spot = row * ds_flatwidth + col;
			}
			color = world_flat_rgba + color_spot;
		}
		if (color ? !color->s.alpha : (!(texel & 0xff00) || (mask && raw == TRANSPARENTPIXEL)))
			continue;
		const UINT8 index = sprite && !ds_solidcolor ? ds_translation[raw] : raw;
		const UINT8 lit = light[index];
		R_WriteWorldColor(&colors[x], color, palette, index, lit, background[x], effect.opacity, effect.style);
		dest[x] = !blend ? lit : water ? light[blend[(raw << 8) | background[x]]] : blend[(lit << 8) | background[x]];
	}
	return true;
}
