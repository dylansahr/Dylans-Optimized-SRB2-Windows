// A floor shadow is sampled where each camera ray meets its ground plane.
static void R_ProjectFlatDropShadow(mobj_t *thing, const vissprite_t *vis, const interpmobjstate_t *interp,
	patch_t *patch, fixed_t groundz, fixed_t radius, fixed_t tx, fixed_t tz, UINT8 trans)
{
	const float center_x = FIXED_TO_FLOAT(tx);
	const float center_depth = FIXED_TO_FLOAT(tz);
	const float extent = FIXED_TO_FLOAT(radius);
	const float near_depth = max(1.0f, center_depth - extent);
	const float far_depth = center_depth + extent;
	if (far_depth <= near_depth || extent <= 0 || groundz == viewz)
		return;

	const float cx = FIXED_TO_FLOAT(centerxfrac), cy = FIXED_TO_FLOAT(centeryfrac);
	const float fx = FIXED_TO_FLOAT(projection), fy = FIXED_TO_FLOAT(projectiony);
	const float height = (float)((INT64)viewz - groundz) / FRACUNIT;
	const float left = (center_x - extent) * fx;
	const float right = (center_x + extent) * fx;
	const float top = cy + min(height * fy / near_depth, height * fy / far_depth);
	const float bottom = cy + max(height * fy / near_depth, height * fy / far_depth);
	const INT32 x1 = (INT32)max(portalclipstart, min(portalclipend, floorf(cx + min(left / near_depth, left / far_depth))));
	const INT32 x2 = (INT32)min(portalclipend - 1, max(portalclipstart - 1, ceilf(cx + max(right / near_depth, right / far_depth))));
	const INT32 y1 = (INT32)max(0, floorf(top));
	const INT32 y2 = (INT32)min(viewheight - 1, ceilf(bottom));
	if (x1 > x2 || y1 > y2)
		return;

	vissprite_t *shadow = R_NewVisSprite();
	shadow->mobj = thing;
	shadow->patch = patch;
	shadow->cut = SC_SHADOW | SC_FLATSHADOW;
	shadow->sector = vis->sector;
	shadow->viewpoint = vis->viewpoint;
	shadow->mobjflags = 0;
	shadow->renderflags = 0;
	shadow->linkdraw = NULL;
	shadow->scalestep = 0;
	shadow->extra_colormap = NULL;
	shadow->heightsec = vis->heightsec;
	shadow->gx = interp->x;
	shadow->gy = interp->y;
	shadow->pz = shadow->pzt = shadow->gz = shadow->gzt = groundz;
	shadow->thingheight = FRACUNIT;
	shadow->x1 = x1;
	shadow->x2 = x2;
	shadow->szt = y1;
	shadow->sz = y2;
	shadow->xscale = FixedDiv(projection, tz);
	shadow->scale = FixedDiv(projectiony, tz);
	shadow->sortscale = vis->sortscale;
	shadow->dispoffset = vis->dispoffset - 5;
	shadow->shadow_x = center_x;
	shadow->shadow_depth = center_depth;
	shadow->shadow_radius = extent;
	shadow->transmap = R_GetTranslucencyTable(trans + 1);
	shadow->colormap = colormaps + (NUMCOLORMAPS - 1) * 256;
	if (!(thing->renderflags & RF_NOCOLORMAPS))
		shadow->extra_colormap = P_GetColormapFromSectorAt(interp->subsector->sector, interp->x, interp->y, groundz);
	objectsdrawn++;
}

static void R_DrawFlatDropShadow(vissprite_t *shadow)
{
	patch_t *patch = shadow->patch;
	Patch_GenerateFlat(patch, 0);
	const UINT16 *mask = patch->flats[0];
	if (!mask || patch->width <= 0 || patch->height <= 0)
		return;

	const float cx = FIXED_TO_FLOAT(centerxfrac), cy = FIXED_TO_FLOAT(centeryfrac);
	const float fx = FIXED_TO_FLOAT(projection), fy = FIXED_TO_FLOAT(projectiony);
	const float height = (float)((INT64)shadow->viewpoint.z - shadow->pz) * fy / FRACUNIT;
	const float radius = shadow->shadow_radius;
	const float left = shadow->shadow_x - radius;
	const float right = shadow->shadow_x + radius;
	const float near_edge = shadow->shadow_depth - radius;
	const float far_edge = shadow->shadow_depth + radius;
	const float u_scale = patch->width / (2.0f * radius);
	const float v_scale = patch->height / (2.0f * radius);
	const lighttable_t *light = shadow->extra_colormap
		? shadow->extra_colormap->colormap + (shadow->colormap - colormaps) : shadow->colormap;
	const UINT8 index = light[31];
	const UINT8 *blend = shadow->transmap + ((size_t)index << 8);
	RGBA_t *colors = V_SoftwareColorsAt(topleft, false);
	const RGBA_t *palette = colors ? V_SoftwarePalette() : NULL;
	const softwareblend_t effect = R_GetSoftwareBlend(shadow->transmap);

	for (INT32 y = shadow->szt; y <= shadow->sz; y++)
	{
		const float dy = y + 0.5f - cy;
		if (fabsf(dy) < FLT_EPSILON)
			continue;
		const float depth = height / dy;
		if (depth < max(1.0f, near_edge) || depth >= far_edge)
			continue;

		const INT32 row = min(patch->height - 1, (INT32)((depth - near_edge) * v_scale));
		const float project = fx / depth;
		const INT32 x1 = max(shadow->x1, (INT32)ceilf(cx + left * project - 0.5f));
		const INT32 x2 = min(shadow->x2, (INT32)floorf(cx + right * project - 0.5f));
		const float step = u_scale / project;
		float u = (x1 + 0.5f - cx) * step - left * u_scale;
		const size_t offset = (size_t)y * vid.width;
		UINT8 *dest = topleft + offset;
		for (INT32 x = x1; x <= x2; x++, u += step)
		{
			const INT32 col = max(0, min(patch->width - 1, (INT32)u));
			if (y <= shadow->cliptop[x] || y >= shadow->clipbot[x]
				|| !(mask[(size_t)row * patch->width + col] & 0xff00))
				continue;
			if (colors)
				R_WriteWorldColor(colors + offset + x, NULL, palette, index, index, dest[x], effect.opacity, effect.style);
			dest[x] = blend[dest[x]];
		}
	}
}
