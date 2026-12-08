// Horizontal views for steep Software camera angles.
// A steep view crosses the horizon of the original horizontal camera. Cover
// those rays with adjacent views, each drawing a bounded portion of the image.
typedef enum
{
	SW_LOOK_FRONT,
	SW_LOOK_RIGHT,
	SW_LOOK_BACK,
	SW_LOOK_LEFT,
	SW_LOOK_DIRECTIONS
} sw_look_direction_t;

typedef struct
{
	double forward, up;
} sw_look_row_t;

typedef struct
{
	INT32 first, end;
} sw_look_span_t;

typedef struct
{
	const sw_look_row_t *rays;
	const double *side, *inverse_side;
	double focal, sample_scale;
	INT32 width, height;
	UINT8 *output;
	UINT32 *sample_offsets;
	boolean reuse_samples;
	RGBA_t *colors;
} sw_look_view_t;

static UINT8 *sw_look_pages;
static UINT32 *sw_look_offsets;
static size_t sw_look_offset_capacity;
static INT32 sw_look_previous_width, sw_look_previous_height;
static angle_t sw_look_previous_pitch;
static double sw_look_previous_focal, sw_look_previous_scale;
static boolean sw_look_offsets_ready;
static size_t sw_look_capacity;
static size_t sw_look_covered;
static RGBA_t *sw_look_output_colors;
static size_t sw_look_color_capacity;
static RGBA_t *R_SoftwareLookColors(size_t count)
{
	if (sw_look_color_capacity < count)
	{
		RGBA_t *expanded = realloc(sw_look_output_colors, count * sizeof *expanded);
		if (!expanded)
			return NULL;
		sw_look_output_colors = expanded;
		sw_look_color_capacity = count;
	}
	memset(sw_look_output_colors, 0, count * sizeof *sw_look_output_colors);
	return sw_look_output_colors;
}

static double R_SoftwareLookPitch(void)
{
	return (double)(INT32)aimingangle * (M_PI / ANGLE_180);
}

// Both sides of a boundary use the same rounding so no pixel is skipped.
static INT32 R_SoftwareLookColumn(const sw_look_view_t *view, double side, boolean after)
{
	const double edge = view->width / 2 - 0.5 + view->focal * side;
	const double column = after ? floor(edge) + 1 : ceil(edge);
	return (INT32)max(0.0, min((double)view->width, column));
}

static sw_look_span_t R_SoftwareLookSpan(const sw_look_view_t *view, INT32 y,
	sw_look_direction_t direction, double lower_depth, double upper_depth)
{
	const double f = view->rays[y].forward;
	const double a = fabs(f);
	sw_look_span_t span = {0, 0};
	if (direction == SW_LOOK_FRONT || direction == SW_LOOK_BACK)
	{
		const double depth = direction == SW_LOOK_FRONT ? f : -f;
		if (depth >= lower_depth && depth < upper_depth)
		{
			span.first = R_SoftwareLookColumn(view, -depth, false);
			span.end = R_SoftwareLookColumn(view, depth, true);
		}
	}
	else if (direction == SW_LOOK_RIGHT)
	{
		span.first = max(R_SoftwareLookColumn(view, a, true),
			R_SoftwareLookColumn(view, lower_depth, false));
		span.end = R_SoftwareLookColumn(view, upper_depth, false);
	}
	else
	{
		span.first = R_SoftwareLookColumn(view, -upper_depth, true);
		span.end = min(R_SoftwareLookColumn(view, -a, false),
			R_SoftwareLookColumn(view, -lower_depth, true));
	}
	return span;
}

static void R_SoftwareLookSource(const sw_look_view_t *view, INT32 x, INT32 y,
	sw_look_direction_t direction, double *side, double *height)
{
	const sw_look_row_t ray = view->rays[y];
	const double sx = view->side[x];

	switch (direction)
	{
	case SW_LOOK_FRONT:
		*side = sx / ray.forward;
		*height = ray.up / ray.forward;
		break;
	case SW_LOOK_BACK:
		*side = sx / ray.forward;
		*height = -ray.up / ray.forward;
		break;
	case SW_LOOK_RIGHT:
		*side = -ray.forward / sx;
		*height = ray.up / sx;
		break;
	default:
		*side = -ray.forward / sx;
		*height = -ray.up / sx;
		break;
	}
}

static void R_SetSoftwareLookSource(INT32 width, INT32 height, double focal, fixed_t vertical, double center_height)
{
	vid.width = scaledviewwidth = viewwidth = width;
	vid.height = viewheight = height;
	vid.rowbytes = width;
	centerx = width / 2;
	centerxfrac = centerx * FRACUNIT;
	for (INT32 x = 0; x < width; ++x)
		screenheightarray[x] = (INT16)height;

	R_SetViewProjectionAxes((fixed_t)ceil(centerxfrac / focal), vertical, false);
	centeryfrac = (fixed_t)lround(height * (FRACUNIT / 2.0) + projectiony * center_height);
	centery = FixedInt(FixedRound(centeryfrac));
	for (INT32 y = 0; y <= height; ++y)
		software_view_slopes[y] = FixedDiv(projectiony, abs(centeryfrac - y * FRACUNIT));
	yslope = software_view_slopes;
}

static void R_ProjectSoftwareLookTile(sw_look_view_t *view, const sw_look_span_t *spans,
	INT32 first_y, INT32 end_y, sw_look_direction_t direction)
{
	const RGBA_t *tile_colors = V_SoftwareColorsAt(topleft, false);
	if (tile_colors && !view->colors)
		view->colors = R_SoftwareLookColors((size_t)view->width * view->height);
	if (!view->colors)
		tile_colors = NULL;
	const double cx = centerx, cy = (double)centeryfrac / FRACUNIT;
	const double focal = (double)projection / FRACUNIT;
	const double vertical_focal = (double)projectiony / FRACUNIT;
	if (view->reuse_samples)
	{
		for (INT32 y = first_y; y < end_y; ++y)
		{
			const sw_look_span_t span = spans[y];
			const size_t row = (size_t)y * view->width;
			const UINT32 *offsets = view->sample_offsets + row;
			UINT8 *dest = view->output + row;
			for (INT32 x = span.first; x < span.end; ++x)
			{
				dest[x] = topleft[offsets[x]];
				if (tile_colors)
					view->colors[row + x] = tile_colors[offsets[x]];
			}
		}
		return;
	}
	for (INT32 y = first_y; y < end_y; ++y)
	{
		const sw_look_span_t span = spans[y];
		if (span.end <= span.first)
			continue;

		const size_t row = (size_t)y * view->width;
		UINT8 *dest = view->output + row;
		UINT32 *offsets = view->sample_offsets ? view->sample_offsets + row : NULL;
		const sw_look_row_t ray = view->rays[y];
		if (direction == SW_LOOK_FRONT || direction == SW_LOOK_BACK)
		{
			const double step = focal / ray.forward;
			const double v = (direction == SW_LOOK_FRONT ? ray.up : -ray.up) / ray.forward;
			const INT32 sy = max(0, min(viewheight - 1, (INT32)(cy - v * vertical_focal)));
			const UINT8 *src = &topleft[(size_t)sy * viewwidth];
			double sx = cx + view->side[span.first] * step;
			const double delta = step / view->focal;
			for (INT32 x = span.first; x < span.end; ++x, sx += delta)
			{
				const INT32 sample = max(0, min(viewwidth - 1, (INT32)sx));
				dest[x] = src[sample];
				if (tile_colors)
					view->colors[row + x] = tile_colors[(size_t)(src - topleft) + sample];
				if (offsets)
					offsets[x] = (UINT32)(src - topleft) + sample;
			}
		}
		else
		{
			const double horizontal = -focal * ray.forward;
			const double vertical = direction == SW_LOOK_RIGHT ? vertical_focal * ray.up : -vertical_focal * ray.up;
			for (INT32 x = span.first; x < span.end; ++x)
			{
				const double inverse = view->inverse_side[x];
				const INT32 sx = max(0, min(viewwidth - 1, (INT32)(cx + horizontal * inverse)));
				const INT32 sy = max(0, min(viewheight - 1, (INT32)(cy - vertical * inverse)));
				const UINT32 sample = (UINT32)sy * viewwidth + sx;
				dest[x] = topleft[sample];
				if (tile_colors)
					view->colors[row + x] = tile_colors[sample];
				if (offsets)
					offsets[x] = sample;
			}
		}
	}
}

typedef struct
{
	fixed_t x, y, z;
	angle_t angle;
	sector_t *sector;
	mobj_t *object;
} sw_look_camera_t;

static void R_RenderSoftwareLookTile(sw_look_view_t *view, const sw_look_camera_t *camera_neutral,
	sw_look_direction_t direction, double lower_depth, double upper_depth)
{
	sw_look_span_t spans[MAXVIDHEIGHT];
	INT32 first_y = view->height, end_y = 0;
	size_t count = 0;
	double horizontal = 0.02;
	double low = DBL_MAX, high = -DBL_MAX;

	for (INT32 y = 0; y < view->height; ++y)
	{
		const sw_look_span_t span = R_SoftwareLookSpan(view, y, direction, lower_depth, upper_depth);
		spans[y] = span;
		if (span.first >= span.end)
			continue;
		count += span.end - span.first;
		first_y = min(first_y, y);
		end_y = y + 1;
		// The projected extents along one row reach their extrema at its ends.
		double a, b, lo, hi;
		R_SoftwareLookSource(view, span.first, y, direction, &a, &lo);
		R_SoftwareLookSource(view, span.end - 1, y, direction, &b, &hi);
		horizontal = max(horizontal, max(fabs(a), fabs(b)));
		low = min(low, min(lo, hi));
		high = max(high, max(lo, hi));
	}
	if (!count)
		return;

	// Size the intermediate view in proportion to the covered screen pixels.
	// Depth bands keep the pole from compressing the rest of the source image.
	const double vertical = max(0.02, high - low);
	const double safe_horizon = 28000.0 / max(1.0, max(fabs(low), fabs(high)));
	const double max_x = (view->width - 6) / (2.0 * horizontal);
	const double max_y = min(safe_horizon, (view->height - 6) / vertical);
	const double depth = min(1.0, 0.5 * (lower_depth + upper_depth));
	const double budget = 1.10 * view->sample_scale * count;
	const double area = 2.0 * horizontal * vertical;
	const double focal = sqrt(budget / (area * depth));
	// Near the pole, use the available sampling budget along both axes.
	const double focal_x = min(max_x, max(focal, budget / (area * max_y)));
	const double focal_y = min(max_y, max(focal * depth, budget / (area * max_x)));
	const INT32 width = min(view->width, max(24, 2 * (INT32)ceil(focal_x * horizontal + 3)));
	const INT32 height = min(view->height, max(16, (INT32)ceil(focal_y * vertical + 6)));
	const fixed_t vertical_focal = (fixed_t)floor(focal_y * FRACUNIT);

	R_SetSoftwareLookSource(width, height, focal_x, vertical_focal, (low + high) * 0.5);
	memset(topleft, 31, (size_t)width * height);
	viewx = camera_neutral->x;
	viewy = camera_neutral->y;
	viewz = camera_neutral->z;
	viewangle = camera_neutral->angle - ANGLE_90 * direction;
	viewsector = camera_neutral->sector;
	r_viewmobj = camera_neutral->object;
	R_SetViewTrig();
	V_ExchangeSoftwareColors(NULL);
	R_RenderSoftwareScene(false, false);
	R_ProjectSoftwareLookTile(view, spans, first_y, end_y, direction);
	sw_look_covered += count;
}

static boolean R_RenderFullSoftwareLook(void)
{
	if (!software_perspective.active || splitscreen || vid.bpp != 1
		|| viewwidth < 32 || viewheight < 24)
		return false;

	const double angle = R_SoftwareLookPitch();
	const double sine = sin(angle), cosine = cos(angle);
	const double focal = software_perspective.output_focal;
	if (fabs(sine) * (viewheight / 2.0) <= software_perspective_limit * cosine * focal)
		return false;

	const size_t pixels = (size_t)vid.width * vid.height;
	if (sw_look_capacity < pixels)
	{
		UINT8 *pages = realloc(sw_look_pages, 2 * pixels);
		if (!pages)
			return false;
		sw_look_pages = pages;
		sw_look_capacity = pixels;
	}

	const sw_look_camera_t camera_neutral = {viewx, viewy, viewz, viewangle, viewsector, r_viewmobj};
	const INT32 width = viewwidth, height = viewheight;
	const fixed_t old_tangent = fovtan, old_y = centeryfrac;
	const viddef_t full_video = vid;
	UINT8 *old_screen = screens[0], *old_back = screens[1], *old_top = topleft;
	sw_look_row_t rows[MAXVIDHEIGHT];
	double side[MAXVIDWIDTH], inverse_side[MAXVIDWIDTH];
	// Multiple CPU views are only needed at steep angles. Keep their total
	// sampling budget practical on larger windows when Adaptive Effects is on.
	const double sample_scale = cv_adaptiveeffects.value
		? min(1.0, (1280.0 * 720.0) / ((double)width * height)) : 1.0;
	const boolean same_view = width == sw_look_previous_width && height == sw_look_previous_height
		&& aimingangle == sw_look_previous_pitch && focal == sw_look_previous_focal
		&& sample_scale == sw_look_previous_scale;
	if (same_view && sw_look_offset_capacity < pixels)
	{
		UINT32 *offsets = realloc(sw_look_offsets, pixels * sizeof(*offsets));
		if (offsets)
		{
			sw_look_offsets = offsets;
			sw_look_offset_capacity = pixels;
		}
	}
	if (!same_view)
		sw_look_offsets_ready = false;
	UINT32 *offsets = same_view && sw_look_offset_capacity >= pixels ? sw_look_offsets : NULL;
	sw_look_view_t view = {rows, side, inverse_side, focal, sample_scale, width, height, old_top,
		offsets, offsets && sw_look_offsets_ready, NULL};

	const double near_limit = 0.5 / focal;
	double upper_depth = (width / 2.0) / focal;
	for (INT32 y = 0; y < height; ++y)
	{
		const double v = (height / 2 - (y + 0.5)) / focal;
		const double forward = cosine - sine * v;
		rows[y].forward = copysign(max(near_limit, fabs(forward)), forward);
		rows[y].up = sine + cosine * v;
		upper_depth = max(upper_depth, fabs(rows[y].forward));
	}
	for (INT32 x = 0; x < width; ++x)
	{
		side[x] = ((x + 0.5) - width / 2) / focal;
		inverse_side[x] = side[x] != 0.0 ? 1.0 / side[x] : 0.0;
	}
	upper_depth += 0.000001;

	NetUpdate();
	screens[0] = topleft = sw_look_pages;
	screens[1] = sw_look_pages + sw_look_capacity;
	sw_look_covered = 0;
	for (INT32 band = 0; upper_depth > near_limit; ++band)
	{
		// Use the densest source sampling for the bands covering most pixels.
		// Near straight up/down, a wide depth band forces most rays to
		// sample the same few source rows. Keep splitting until its
		// remaining footprint is only a few screen pixels wide.
		const double lower_depth = upper_depth > 4.0 / focal
			? max(near_limit, upper_depth / (band == 0 ? 3.2 : 4.5)) : near_limit;
		for (sw_look_direction_t direction = SW_LOOK_FRONT; direction < SW_LOOK_DIRECTIONS; ++direction)
			R_RenderSoftwareLookTile(&view, &camera_neutral, direction, lower_depth, upper_depth);
		upper_depth = lower_depth;
	}

	const boolean complete = sw_look_covered == (size_t)width * height;
	vid = full_video;
	screens[0] = old_screen;
	screens[1] = old_back;
	topleft = old_top;
	V_ExchangeSoftwareColors(NULL);
	if (complete && view.colors)
	{
		RGBA_t *canvas = V_SoftwareColorsAt(old_top, true);
		if (canvas)
			for (INT32 y = 0; y < height; y++)
				memcpy(canvas + (size_t)y * vid.width, view.colors + (size_t)y * width, width * sizeof *canvas);
	}
	viewx = camera_neutral.x;
	viewy = camera_neutral.y;
	viewz = camera_neutral.z;
	viewangle = camera_neutral.angle;
	viewsector = camera_neutral.sector;
	r_viewmobj = camera_neutral.object;
	R_SetViewTrig();
	scaledviewwidth = viewwidth = width;
	viewheight = height;
	centerx = width / 2;
	centerxfrac = centerx * FRACUNIT;
	centeryfrac = old_y;
	centery = FixedInt(FixedRound(centeryfrac));
	for (INT32 x = 0; x < width; ++x)
		screenheightarray[x] = (INT16)height;
	R_SetViewProjection(old_tangent, false);
	for (INT32 y = 0; y <= height; ++y)
		software_view_slopes[y] = FixedDiv(projectiony, abs(centeryfrac - y * FRACUNIT));
	yslope = software_view_slopes;
	sw_look_previous_width = width;
	sw_look_previous_height = height;
	sw_look_previous_pitch = aimingangle;
	sw_look_previous_focal = focal;
	sw_look_previous_scale = sample_scale;
	sw_look_offsets_ready = offsets && complete;
	return complete;
}

