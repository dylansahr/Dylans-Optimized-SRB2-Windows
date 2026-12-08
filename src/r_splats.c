// SONIC ROBO BLAST 2
//-----------------------------------------------------------------------------
// Copyright (C) 1998-2000 by DooM Legacy Team.
// Copyright (C) 1999-2024 by Sonic Team Junior.
//
// This program is free software distributed under the
// terms of the GNU General Public License, version 2.
// See the 'LICENSE' file for more details.
//-----------------------------------------------------------------------------
/// \file  r_splats.c
/// \brief Floor splats

#include "r_draw.h"
#include "v_video.h"
#include "r_fps.h"
#include "r_main.h"
#include "r_splats.h"
#include "r_bsp.h"
#include "p_local.h"
#include "p_slopes.h"
#include "w_wad.h"
#include "z_zone.h"

typedef struct
{
	INT32 first, last;
} splatrow_t;

static splatrow_t rastertab[MAXVIDHEIGHT];

static void R_RasterizeFloorSplat(floorsplat_t *splat, const dvector3_t *verts,
	INT32 count, vissprite_t *vis, UINT8 flips);

static INT32 R_ClipFloorSplat(dvector3_t clipped[6], const dvector3_t verts[4])
{
	INT32 count = 0;
	for (INT32 i = 0; i < 4; i++)
	{
		const dvector3_t a = verts[i], b = verts[(i + 1) & 3];
		const boolean a_visible = a.y >= 1.0, b_visible = b.y >= 1.0;
		if (a_visible)
			clipped[count++] = a;
		if (a_visible != b_visible)
		{
			const double t = (1.0 - a.y) / (b.y - a.y);
			clipped[count++] = (dvector3_t){a.x + t * (b.x - a.x), 1.0, a.z + t * (b.z - a.z)};
		}
	}
	return count;
}

void R_DrawFloorSplat(vissprite_t *spr)
{
	floorsplat_t splat;
	mobj_t *mobj = spr->mobj;
	fixed_t tr_x, tr_y, rot_z;
	dvector3_t camera[4], screen[6];
	vector2_t rotated[4];

	fixed_t x, y;
	fixed_t w, h;
	angle_t angle, splatangle;
	fixed_t ca, sa;
	fixed_t xscale, yscale;
	fixed_t xoffset, yoffset;
	fixed_t leftoffset, topoffset;
	INT32 i;

	boolean hflip = (spr->xiscale < 0);
	boolean vflip = (spr->cut & SC_VFLIP);
	UINT8 flipflags = 0;

	renderflags_t renderflags = spr->renderflags;

	if (hflip)
		flipflags |= PICFLAGS_XFLIP;
	if (vflip)
		flipflags |= PICFLAGS_YFLIP;

	if (!mobj || P_MobjWasRemoved(mobj))
		return;

	Patch_GenerateFlat(spr->patch, flipflags);
	splat.pic = spr->patch->flats[flipflags];
	if (splat.pic == NULL)
		return;

	splat.mobj = mobj;
	splat.width = spr->patch->width;
	splat.height = spr->patch->height;
	splat.scale = mobj->scale;

	if (mobj->skin && ((skin_t *)mobj->skin)->flags & SF_HIRES)
		splat.scale = FixedMul(splat.scale, ((skin_t *)mobj->skin)->highresscale);

	if (spr->rotateflags & SRF_3D || renderflags & RF_NOSPLATBILLBOARD)
		splatangle = spr->centerangle;
	else
		splatangle = spr->viewpoint.angle;

	if (!(spr->cut & SC_ISROTATED))
		splatangle += mobj->spriteroll;

	splat.angle = -splatangle;
	splat.angle += ANGLE_90;

	topoffset = spr->spriteyoffset;
	leftoffset = spr->spritexoffset;
	if (hflip)
		leftoffset = ((splat.width * FRACUNIT) - leftoffset);

	xscale = spr->spritexscale;
	yscale = spr->spriteyscale;

	splat.xscale = FixedMul(splat.scale, xscale);
	splat.yscale = FixedMul(splat.scale, yscale);

	xoffset = FixedMul(leftoffset, splat.xscale);
	yoffset = FixedMul(topoffset, splat.yscale);

	x = spr->gx;
	y = spr->gy;
	w = (splat.width * splat.xscale);
	h = (splat.height * splat.yscale);

	splat.x = x;
	splat.y = y;
	splat.z = spr->pz;
	splat.slope = NULL;

	// Set positions

	// 3--2
	// |  |
	// 0--1

	splat.verts[0].x = w - xoffset;
	splat.verts[0].y = yoffset;

	splat.verts[1].x = -xoffset;
	splat.verts[1].y = yoffset;

	splat.verts[2].x = -xoffset;
	splat.verts[2].y = -h + yoffset;

	splat.verts[3].x = w - xoffset;
	splat.verts[3].y = -h + yoffset;

	angle = -splat.angle>>ANGLETOFINESHIFT;
	ca = FINECOSINE(angle);
	sa = FINESINE(angle);

	// Rotate
	for (i = 0; i < 4; i++)
	{
		rotated[i].x = FixedMul(splat.verts[i].x, ca) - FixedMul(splat.verts[i].y, sa);
		rotated[i].y = FixedMul(splat.verts[i].x, sa) + FixedMul(splat.verts[i].y, ca);
	}

	if (renderflags & (RF_SLOPESPLAT | RF_OBJECTSLOPESPLAT))
	{
		pslope_t *standingslope = mobj->standingslope; // The slope that the object is standing on.

		// The slope that was defined for the sprite.
		if (renderflags & RF_SLOPESPLAT)
			splat.slope = mobj->floorspriteslope;

		if (standingslope && (renderflags & RF_OBJECTSLOPESPLAT))
			splat.slope = standingslope;
	}

	// Translate
	for (i = 0; i < 4; i++)
	{
		tr_x = rotated[i].x + x;
		tr_y = rotated[i].y + y;

		if (splat.slope)
		{
			rot_z = P_GetSlopeZAt(splat.slope, tr_x, tr_y);
			splat.verts[i].z = rot_z;
		}
		else
			splat.verts[i].z = splat.z;

		splat.verts[i].x = tr_x;
		splat.verts[i].y = tr_y;
	}

	angle = spr->viewpoint.angle >> ANGLETOFINESHIFT;
	ca = FINECOSINE(angle);
	sa = FINESINE(angle);

	// Floor effects can extend in front of the camera even when an edge is behind it.
	for (i = 0; i < 4; i++)
	{
		const double dx = ((double)splat.verts[i].x - spr->viewpoint.x) / FRACUNIT;
		const double dy = ((double)splat.verts[i].y - spr->viewpoint.y) / FRACUNIT;
		camera[i].x = (dx * sa - dy * ca) / FRACUNIT;
		camera[i].y = (dx * ca + dy * sa) / FRACUNIT;
		camera[i].z = ((double)splat.verts[i].z - spr->viewpoint.z) / FRACUNIT;
	}
	const INT32 count = R_ClipFloorSplat(screen, camera);
	if (count < 3)
		return;

	for (i = 0; i < count; i++)
	{
		screen[i].x = ((double)centerxfrac + projection * screen[i].x / screen[i].y) / FRACUNIT;
		screen[i].y = ((double)centeryfrac - projectiony * screen[i].z / screen[i].y) / FRACUNIT;
	}
	R_RasterizeFloorSplat(&splat, screen, count, spr, flipflags);
}

// The edges give each scanline its coverage. The existing span drawers map textures in world space.
static void R_RasterizeFloorSplat(floorsplat_t *pSplat, const dvector3_t *verts,
	INT32 count, vissprite_t *vis, UINT8 flips)
{
	INT32 miny = viewheight, maxy = -1;
	fixed_t offsetx = 0, offsety = 0, planeheight = 0;
	for (INT32 i = 0; i < count; i++)
	{
		miny = min(miny, (INT32)max(0, min(viewheight, ceil(verts[i].y - 0.5))));
		maxy = max(maxy, (INT32)min(viewheight - 1, max(-1, ceil(verts[i].y - 0.5) - 1)));
	}
	if (miny > maxy)
		return;
	for (INT32 y = miny; y <= maxy; y++)
		rastertab[y] = (splatrow_t){viewwidth, -1};

	for (INT32 i = 0; i < count; i++)
	{
		dvector3_t a = verts[i], b = verts[(i + 1) % count];
		if (a.y > b.y)
		{
			const dvector3_t temp = a;
			a = b;
			b = temp;
		}
		if (a.y == b.y)
			continue;
		const INT32 start = (INT32)max(miny, min(viewheight, ceil(a.y - 0.5)));
		const INT32 stop = (INT32)min(maxy + 1, max(0, ceil(b.y - 0.5)));
		const double step = (b.x - a.x) / (b.y - a.y);
		double x = a.x + (start + 0.5 - a.y) * step;
		for (INT32 y = start; y < stop; y++, x += step)
		{
			const INT32 edge = (INT32)max(0, min(viewwidth, ceil(x - 0.5)));
			rastertab[y].first = min(rastertab[y].first, edge);
			rastertab[y].last = max(rastertab[y].last, edge - 1);
		}
	}
	int spanfunctype;

	ds_source = (UINT8 *)pSplat->pic;
	ds_flatwidth = pSplat->width;
	ds_flatheight = pSplat->height;

	ds_powersoftwo = ds_solidcolor = ds_fog = false;

	if (R_CheckSolidColorFlat())
		ds_solidcolor = true;
	else if (R_CheckPowersOfTwo())
	{
		R_SetFlatVars(ds_flatwidth * ds_flatheight);
		ds_powersoftwo = true;
	}

	if (pSplat->slope)
	{
		R_SetScaledSlopePlane(pSplat->slope, vis->viewpoint.x, vis->viewpoint.y, vis->viewpoint.z, (INT64)pSplat->xscale, (INT64)pSplat->yscale, -pSplat->verts[0].x, pSplat->verts[0].y, vis->viewpoint.angle, pSplat->angle);
	}
	else if (!ds_solidcolor)
	{
		planeheight = abs(pSplat->z - vis->viewpoint.z);

		if (pSplat->angle)
		{
			// Add the view offset, rotated by the plane angle.
			fixed_t a = -pSplat->verts[0].x + vis->viewpoint.x;
			fixed_t b = -pSplat->verts[0].y + vis->viewpoint.y;
			angle_t angle = (pSplat->angle >> ANGLETOFINESHIFT);
			offsetx = FixedMul(a, FINECOSINE(angle)) - FixedMul(b, FINESINE(angle));
			offsety = -FixedMul(a, FINESINE(angle)) - FixedMul(b, FINECOSINE(angle));
		}
		else
		{
			offsetx = vis->viewpoint.x - pSplat->verts[0].x;
			offsety = pSplat->verts[0].y - vis->viewpoint.y;
		}
	}

	ds_colormap = vis->colormap;
	ds_translation = R_GetTranslationForThing(vis->mobj, vis->color, vis->translation);
	if (ds_translation == NULL)
		ds_translation = colormaps;

	if (vis->extra_colormap)
	{
		if (!ds_colormap)
			ds_colormap = vis->extra_colormap->colormap;
		else
			ds_colormap = &vis->extra_colormap->colormap[ds_colormap - colormaps];
	}

	ds_transmap = vis->transmap;

	// Determine which R_DrawWhatever to use

	// Solid color
	if (ds_solidcolor)
	{
		UINT16 px = *(UINT16 *)ds_source;

		// Uh, it's not visible.
		if (!(px & 0xFF00))
			return;

		// Pixel color is contained in the lower 8 bits (upper 8 are the opacity), so advance the pointer
		ds_source++;

		if (pSplat->slope)
		{
			if (ds_transmap)
				spanfunctype = SPANDRAWFUNC_TILTEDTRANSSOLID;
			else
				spanfunctype = SPANDRAWFUNC_TILTEDSOLID;
		}
		else
		{
			if (ds_transmap)
				spanfunctype = SPANDRAWFUNC_TRANSSOLID;
			else
				spanfunctype = SPANDRAWFUNC_SOLID;
		}
	}
	// Transparent
	else if (ds_transmap)
	{
		if (pSplat->slope)
			spanfunctype = SPANDRAWFUNC_TILTEDTRANSSPRITE;
		else
			spanfunctype = SPANDRAWFUNC_TRANSSPRITE;
	}
	// Opaque
	else
	{
		if (pSplat->slope)
			spanfunctype = SPANDRAWFUNC_TILTEDSPRITE;
		else
			spanfunctype = SPANDRAWFUNC_SPRITE;
	}

	if (ds_powersoftwo || ds_solidcolor)
		spanfunc = spanfuncs[spanfunctype];
	else
		spanfunc = spanfuncs_npo2[spanfunctype];

	const RGBA_t *rgba = NULL;
#ifdef HWRENDER
	if (V_SoftwareWorldTrueColor())
		rgba = vis->patch->hardware_pixels;
#endif

	for (INT32 y = miny; y <= maxy; y++)
	{
		INT32 x1 = rastertab[y].first, x2 = rastertab[y].last;
		while (x1 <= x2 && (y >= mfloorclip[x1] || y <= mceilingclip[x1]))
			x1++;
		while (x2 >= x1 && (y >= mfloorclip[x2] || y <= mceilingclip[x2]))
			x2--;
		if (x1 > x2)
			continue;

		if (!ds_solidcolor && !pSplat->slope)
		{
			fixed_t xstep, ystep;
			fixed_t distance, span;

			angle_t angle = (vis->viewpoint.angle + pSplat->angle)>>ANGLETOFINESHIFT;
			angle_t planecos = FINECOSINE(angle);
			angle_t planesin = FINESINE(angle);

			// [RH] Notice that I dumped the caching scheme used by Doom.
			// It did not offer any appreciable speedup.
			distance = FixedMul(planeheight, yslope[y]);
			span = abs(centery - y);

			if (span) // Don't divide by zero
			{
				xstep = FixedMul(planesin, planeheight) / span;
				ystep = FixedMul(planecos, planeheight) / span;
			}
			else
				xstep = ystep = FRACUNIT;

			ds_xstep = FixedDiv(xstep, pSplat->xscale);
			ds_ystep = FixedDiv(ystep, pSplat->yscale);

			ds_xfrac = FixedDiv(offsetx + FixedMul(planecos, distance) + (x1 - centerx) * xstep, pSplat->xscale);
			ds_yfrac = FixedDiv(offsety - FixedMul(planesin, distance) + (x1 - centerx) * ystep, pSplat->yscale);
		}

		ds_y = y;
		ds_x1 = x1;
		ds_x2 = x2;
		if (!R_DrawWorldPlane(rgba, spanfunctype, pSplat->slope != NULL, true, flips))
			spanfunc();

	}
}
