// Filtered paletted spans and columns. The original drawers handle Crisp mode.
typedef struct
{
	INT64 u, v;
	INT32 taps;
} software_footprint_t;

static software_footprint_t R_SoftwareFootprint(INT64 xu, INT64 xv, INT64 yu, INT64 yv)
{
	const INT64 length_x = max(llabs(xu), llabs(xv));
	const INT64 length_y = max(llabs(yu), llabs(yv));
	const INT64 major = max(length_x, length_y);
	const INT64 minor = min(length_x, length_y);
	const boolean along_y = length_y > length_x;
	software_footprint_t footprint = {0, 0, 0};

	if (cv_swanisotropic.value && major > 2 * FRACUNIT && major > minor + minor / 2)
	{
		footprint.taps = cv_swanisotropic.value;
		if (footprint.taps == 4 && major <= 4 * FRACUNIT)
			footprint.taps = 2;

		// The footprint and sample spacing are constant along this span.
		const INT32 divisor = footprint.taps == 2 ? 4 : 8;
		footprint.u = (along_y ? yu : xu) / divisor;
		footprint.v = (along_y ? yv : xv) / divisor;
	}
	return footprint;
}

static inline UINT32 R_SoftwareWrapTexel(INT64 pixel, UINT32 size)
{
	if (!(size & (size - 1)))
		return (UINT32)pixel & (size - 1);
	const INT64 remainder = pixel % (INT64)size;
	return (UINT32)(remainder < 0 ? remainder + size : remainder);
}

static inline UINT8 R_SoftwareFlatTexel(const UINT8 *pixels, UINT32 width, UINT32 height, INT64 u, INT64 v)
{
	const UINT32 x = R_SoftwareWrapTexel(u >> FRACBITS, width);
	const UINT32 y = R_SoftwareWrapTexel(v >> FRACBITS, height);
	return pixels[(size_t)y * width + x];
}

static inline UINT8 R_FilterSoftwareFlat(const UINT8 *pixels, UINT32 width, UINT32 height,
	INT64 u, INT64 v, software_footprint_t footprint, INT32 mode)
{
	if (footprint.taps)
	{
		// Average samples along the larger texture-space change between pixels.
		// Clip the tap count to keep the cost predictable on the CPU.
		const INT64 du = footprint.u;
		const INT64 dv = footprint.v;
		const UINT8 a = R_SoftwareFlatTexel(pixels, width, height, u - du, v - dv);
		const UINT8 b = R_SoftwareFlatTexel(pixels, width, height, u + du, v + dv);
		const UINT8 middle = R_SoftwareFilterMix(a, b, 5);
		if (footprint.taps == 2)
			return middle;
		const UINT8 c = R_SoftwareFlatTexel(pixels, width, height, u - 3 * du, v - 3 * dv);
		const UINT8 d = R_SoftwareFlatTexel(pixels, width, height, u + 3 * du, v + 3 * dv);
		return R_SoftwareFilterMix(middle, R_SoftwareFilterMix(c, d, 5), 5);
	}

	u -= FRACUNIT / 2;
	v -= FRACUNIT / 2;
	const UINT32 x = R_SoftwareWrapTexel(u >> FRACBITS, width);
	const UINT32 y = R_SoftwareWrapTexel(v >> FRACBITS, height);
	const UINT32 next_x = x + 1 < width ? x + 1 : 0;
	const UINT32 next_y = y + 1 < height ? y + 1 : 0;
	const UINT8 *top = pixels + (size_t)y * width;
	const UINT8 *bottom = pixels + (size_t)next_y * width;
	return R_SoftwareFilterQuad(top[x], top[next_x], bottom[x], bottom[next_x],
		R_SoftwareFilterWeight(u, mode), R_SoftwareFilterWeight(v, mode));
}

static inline UINT8 R_SquareFlatTexel(const UINT8 *pixels, UINT32 u, UINT32 v,
	UINT32 column_mask, UINT32 row_mask, UINT32 row_shift)
{
	return pixels[((v >> row_shift) & row_mask) | ((u >> FRACBITS) & column_mask)];
}

static void R_DrawAnisotropicSquareSpan_8(software_footprint_t footprint)
{
	const UINT8 *pixels = ds_source;
	const lighttable_t *colormap = ds_colormap;
	const UINT32 column_mask = ds_flatwidth - 1;
	const UINT32 row_mask = nflatmask, row_shift = nflatshiftup;
	const UINT32 ustep = (UINT32)ds_xstep, vstep = (UINT32)ds_ystep;
	const UINT32 du = (UINT32)footprint.u, dv = (UINT32)footprint.v;
	const UINT32 outer_u = 3 * du, outer_v = 3 * dv;
	const INT32 end = ds_x2;
	UINT32 u = (UINT32)ds_xfrac, v = (UINT32)ds_yfrac;
	UINT8 *dest = topleft + (size_t)ds_y * vid.width + ds_x1;

	// A wrapped square texture repeats within the low 32 bits of each coordinate.
	// Use its row and column masks and keep the same taps and palette blends.
	for (INT32 x = ds_x1; x <= end; ++x, u += ustep, v += vstep)
	{
		const UINT8 a = R_SquareFlatTexel(pixels, u - du, v - dv, column_mask, row_mask, row_shift);
		const UINT8 b = R_SquareFlatTexel(pixels, u + du, v + dv, column_mask, row_mask, row_shift);
		UINT8 sample = R_SoftwareFilterMix(a, b, 5);

		if (footprint.taps == 4)
		{
			const UINT8 c = R_SquareFlatTexel(pixels, u - outer_u, v - outer_v, column_mask, row_mask, row_shift);
			const UINT8 d = R_SquareFlatTexel(pixels, u + outer_u, v + outer_v, column_mask, row_mask, row_shift);
			sample = R_SoftwareFilterMix(sample, R_SoftwareFilterMix(c, d, 5), 5);
		}
		*dest++ = colormap[sample];
	}
}

void R_DrawFilteredFlatSpan_8(INT64 projected_u, INT64 projected_v)
{
	const INT32 mode = cv_swtexturefilter.value;
	software_footprint_t footprint = {0, 0, 0};
	if (cv_swanisotropic.value)
	{
		const INT32 distance_to_horizon = max(1, abs(centery - ds_y));
		footprint = R_SoftwareFootprint(ds_xstep, ds_ystep, projected_u / distance_to_horizon,
			projected_v / distance_to_horizon);
	}

	if (mode == SW_FILTER_CRISP && !footprint.taps)
	{
		(ds_powersoftwo ? R_DrawSpan_8 : R_DrawSpan_NPO2_8)();
		return;
	}

	if (footprint.taps && ds_powersoftwo && ds_flatwidth > 1)
	{
		R_DrawAnisotropicSquareSpan_8(footprint);
		return;
	}

	const UINT8 *pixels = ds_source;
	const UINT32 width = ds_flatwidth, height = ds_flatheight;
	const lighttable_t *colormap = ds_colormap;
	const fixed_t ustep = ds_xstep, vstep = ds_ystep;
	INT64 u = ds_xfrac, v = ds_yfrac;
	UINT8 *dest = topleft + (size_t)ds_y * vid.width + ds_x1;
	const INT32 end = ds_x2;
	for (INT32 x = ds_x1; x <= end; ++x, u += ustep, v += vstep)
		*dest++ = colormap[R_FilterSoftwareFlat(pixels, width, height, u, v, footprint, mode)];
}

static inline INT64 R_SlopeFilterCoordinate(double value)
{
	// World coordinates normally fit in fixed_t. Bound values near the
	// projected horizon before converting or using them as sample offsets.
	const double limit = 1099511627776.0; // 2^40, with ample headroom for taps.
	return value > -limit ? (INT64)min(limit, value) : (INT64)-limit;
}

void R_DrawFilteredSlopeSpan_8(void)
{
	const INT32 mode = cv_swtexturefilter.value;
	const INT32 count = ds_x2 - ds_x1 + 1;
	const INT32 x = ds_x1 - centerx, y = centery - ds_y;
	const double scale = ds_powersoftwo ? 1.0 / (1u << nflatshiftup) : 1.0;
	double numerator_u = scale * (ds_su.z + ds_su.y * y + ds_su.x * x);
	double numerator_v = scale * (ds_sv.z + ds_sv.y * y + ds_sv.x * x);
	double depth = ds_sz.z + ds_sz.y * y + ds_sz.x * x;
	const double final_depth = depth + ds_sz.x * (count - 1);
	const double du_x = ds_su.x * scale, dv_x = ds_sv.x * scale;
	if (depth * final_depth <= 0.0 || !isfinite(depth) || !isfinite(final_depth))
	{
		(ds_powersoftwo ? R_DrawTiltedSpan_8 : R_DrawTiltedSpan_NPO2_8)();
		return;
	}

	const double middle = (count - 1) * 0.5;
	const double mid_inverse = 1.0 / (depth + ds_sz.x * middle);
	const double mu = (numerator_u + du_x * middle) * mid_inverse;
	const double mv = (numerator_v + dv_x * middle) * mid_inverse;
	const software_footprint_t footprint = R_SoftwareFootprint(
		R_SlopeFilterCoordinate((du_x - mu * ds_sz.x) * mid_inverse),
		R_SlopeFilterCoordinate((dv_x - mv * ds_sz.x) * mid_inverse),
		R_SlopeFilterCoordinate((ds_su.y * scale - mu * ds_sz.y) * mid_inverse),
		R_SlopeFilterCoordinate((ds_sv.y * scale - mv * ds_sz.y) * mid_inverse));

	if (mode == SW_FILTER_CRISP && !footprint.taps)
	{
		(ds_powersoftwo ? R_DrawTiltedSpan_8 : R_DrawTiltedSpan_NPO2_8)();
		return;
	}

	R_CalcSlopeLight();
	const UINT8 *pixels = ds_source;
	const UINT32 width = ds_flatwidth, height = ds_flatheight;
	UINT8 *dest = topleft + (size_t)ds_y * vid.width + ds_x1;
	const ptrdiff_t extra_light = ds_colormap - colormaps;
	for (INT32 i = ds_x1; i <= ds_x2; ++i)
	{
		const double inverse = 1.0 / depth;
		const UINT8 sample = R_FilterSoftwareFlat(pixels, width, height,
			R_SlopeFilterCoordinate(numerator_u * inverse), R_SlopeFilterCoordinate(numerator_v * inverse),
			footprint, mode);
		*dest++ = planezlight[tiltlighting[i]][extra_light + sample];
		numerator_u += du_x;
		numerator_v += dv_x;
		depth += ds_sz.x;
	}
}

static const UINT8 *filter_wall_columns[2];
static UINT32 filter_wall_weight;
static boolean filter_wall_flipped;
static UINT8 filter_wall_mixed[8192];

static void R_DrawFilteredWallSlice_8(void)
{
	const INT32 start = max(0, dc_yl), end = min(viewheight - 1, dc_yh);
	if (end < start || dc_texheight <= 0)
		return;

	const INT64 period = (INT64)dc_texheight * FRACUNIT;
	const INT64 position = (INT64)dc_texturemid
		+ (((INT64)start * FRACUNIT - centeryfrac) * dc_iscale >> FRACBITS) - FRACUNIT / 2;
	INT64 v = position % period;
	if (v < 0)
		v += period;
	INT64 step = dc_iscale % period;
	if (step < 0)
		step += period;

	UINT8 *dest = topleft + (size_t)start * vid.width + dc_x;
	RGBA_t *colors = V_SoftwareColorsAt(dest, false);
	const UINT8 *a = filter_wall_columns[0], *b = filter_wall_columns[1];
	const UINT8 *mixed = filter_wall_weight == 0 ? a : filter_wall_weight == 10 ? b : NULL;
	if (!mixed && end - start + 1 >= dc_texheight && (size_t)dc_texheight <= sizeof filter_wall_mixed)
	{
		const UINT8 (*weights)[256] = software_filter_blends[filter_wall_weight];
		for (INT32 i = 0; i < dc_texheight; ++i)
			filter_wall_mixed[i] = weights[a[i]][b[i]];
		mixed = filter_wall_mixed;
	}
	const INT32 mode = cv_swtexturefilter.value;
	for (INT32 y = start; y <= end; ++y)
	{
		INT32 first = (INT32)(v >> FRACBITS);
		INT32 second = first + 1 < dc_texheight ? first + 1 : 0;
		if (filter_wall_flipped)
		{
			first = dc_texheight - 1 - first;
			second = dc_texheight - 1 - second;
		}
		const UINT32 vertical = R_SoftwareFilterWeight(v, mode);
		const UINT8 index = mixed ? R_SoftwareFilterMix(mixed[first], mixed[second], vertical)
			: R_SoftwareFilterQuad(a[first], b[first], a[second], b[second], filter_wall_weight, vertical);
		*dest = dc_colormap[index];
		if (colors)
			colors[(size_t)(y - start) * vid.width].rgba = 0;
		dest += vid.width;
		v += step;
		if (v >= period)
			v -= period;
	}
}

void R_DrawFilteredWall_8(INT32 texture, fixed_t coordinate, boolean flipped)
{
	const INT64 u = (INT64)coordinate - FRACUNIT / 2;
	const UINT32 width = texturewidth[texture];
	const UINT32 first = R_SoftwareWrapTexel(u >> FRACBITS, width);
	filter_wall_columns[0] = R_GetSolidTextureColumn(texture, first);
	filter_wall_columns[1] = R_GetSolidTextureColumn(texture, first + 1 < width ? first + 1 : 0);
	filter_wall_weight = R_SoftwareFilterWeight(u, cv_swtexturefilter.value);
	filter_wall_flipped = flipped;
	if (dc_numlights)
		R_DrawLightListColumn(R_DrawFilteredWallSlice_8);
	else
		R_DrawFilteredWallSlice_8();
}
