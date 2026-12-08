// Textured CPU models share the Software renderer's world clipping and sprite ordering.
#include "hardware/hw_modelinterp.h"
#include "hardware/hw_md3load.h"

typedef struct
{
	float x, y, z, u, v;
} sw_model_vertex_t;

typedef struct
{
	float x, y, depth, u, v;
} sw_model_screenvertex_t;

typedef struct
{
	sw_model_vertex_t view;
	sw_model_screenvertex_t screen;
	boolean valid;
	UINT8 outside;
} sw_model_meshvertex_t;

typedef struct
{
	float depth;
	UINT32 pending;
} sw_model_pixel_t;

typedef struct
{
	const UINT16 *texture;
	const RGBA_t *rgba, *palette;
	const UINT8 *translation;
	const lighttable_t *colormap;
	const vissprite_t *sprite;
	boolean opaque, reverse_winding, rgb_lighting, deferred_color;
	RGBA_t light;
	RGBA_t *colors;
	sw_model_pixel_t *pixels;
	UINT8 *indices;
	INT32 width, height, stride, pitch;
	INT32 left, top, right, bottom;
} sw_model_draw_t;

typedef struct
{
	INT32 left, right, top, bottom;
	float ax, ay, depth, u, v;
	float dbx, dby, dcx, dcy;
	float dd_b, dd_c, du_b, du_c, dv_b, dv_c;
	float inv_b, inv_c, inv_a;
	boolean wide;
} sw_model_triangle_t;

typedef struct
{
	const sw_model_draw_t *draw;
	sw_model_triangle_t *triangles;
	size_t count;
} sw_model_batch_t;

enum { MODEL_ROWS_PER_JOB = 32, MODEL_CLIP_VERTICES = 6 };
enum { MODEL_CLIP_NEAR = 1, MODEL_CLIP_BELOW = 2, MODEL_CLIP_ABOVE = 4 };

static boolean R_CacheModelBounds(md2_t *definition, INT32 first, INT32 next)
{
	if (definition->software_bounds.ready && definition->software_bounds.frame == first
		&& definition->software_bounds.next == next)
		return definition->software_bounds.valid;

	for (INT32 axis = 0; axis < 3; axis++)
	{
		definition->software_bounds.min[axis] = FLT_MAX;
		definition->software_bounds.max[axis] = -FLT_MAX;
	}

	const model_t *model = definition->model;
	for (INT32 i = 0; i < model->numMeshes; i++)
	{
		const mesh_t *mesh = &model->meshes[i];
		const boolean tiny = mesh->tinyframes != NULL;
		if ((!tiny && !mesh->frames) || mesh->numTriangles <= 0 || mesh->numFrames <= 0
			|| mesh->numTriangles > INT32_MAX / 3 || mesh->numVertices <= 0)
			continue;

		const INT32 count = tiny ? mesh->numVertices : mesh->numTriangles * 3;
		const float unit = tiny ? 1.0f / 64.0f : 1.0f;
		const INT32 start = first % mesh->numFrames;
		const INT32 end = next >= 0 ? next % mesh->numFrames : start;
		const INT32 frames[2] = {start, end};
		for (INT32 i_frame = 0; i_frame < (start == end ? 1 : 2); i_frame++)
		{
			const INT32 frame = frames[i_frame];
			const short *small = tiny ? mesh->tinyframes[frame].vertices : NULL;
			const float *large = tiny ? NULL : mesh->frames[frame].vertices;
			if (!small && !large)
				continue;
			for (INT32 vertex = 0; vertex < count; vertex++)
			{
				for (INT32 axis = 0; axis < 3; axis++)
				{
					const size_t n = (size_t)vertex * 3 + axis;
					const float coord = small ? small[n] * unit : large[n];
					if (!isfinite(coord))
						continue;
					definition->software_bounds.min[axis] = min(definition->software_bounds.min[axis], coord);
					definition->software_bounds.max[axis] = max(definition->software_bounds.max[axis], coord);
				}
			}
		}
	}
	definition->software_bounds.frame = first;
	definition->software_bounds.next = next;
	definition->software_bounds.ready = true;
	definition->software_bounds.valid =
		definition->software_bounds.min[0] <= definition->software_bounds.max[0]
		&& definition->software_bounds.min[1] <= definition->software_bounds.max[1]
		&& definition->software_bounds.min[2] <= definition->software_bounds.max[2];
	return definition->software_bounds.valid;
}

static sw_model_vertex_t R_ModelViewVertex(const sw_model_pose_t *pose,
	float x, float y, float z, float u, float v)
{
	return (sw_model_vertex_t){
		pose->origin[0] + x * pose->axes[0][0] + y * pose->axes[0][1] + z * pose->axes[0][2],
		pose->origin[1] + x * pose->axes[1][0] + y * pose->axes[1][1] + z * pose->axes[1][2],
		pose->origin[2] + x * pose->axes[2][0] + y * pose->axes[2][1] + z * pose->axes[2][2],
		u, v
	};
}

static boolean R_ProjectSoftwareModel(sw_model_pose_t *pose, md2_t *definition, mobj_t *thing,
	interpmobjstate_t *interp, boolean oriented, boolean hflip, boolean vflip)
{
#ifdef HAVE_ARCHIVE_RENDER_PRECACHE
	if (R_SoftwareModelAssetsPending(definition))
		return false;
#endif
	if (!R_LoadModelGeometry(definition))
		return false;

	modelanimation_t anim;
	R_GetModelAnimation(definition, thing, &anim);
	const float scale = definition->scale * 0.5f * FIXED_TO_FLOAT(interp->scale);
	const float xs = FIXED_TO_FLOAT(interp->spritexscale);
	const float ys = FIXED_TO_FLOAT(interp->spriteyscale);
	if (!isfinite(scale) || scale <= 0 || xs <= 0 || ys <= 0 || anim.frame < 0
		|| !R_CacheModelBounds(definition, anim.frame, anim.next))
		return false;

	pose->definition = definition;
	pose->reverse_winding = hflip != vflip;
	pose->frame = anim.frame;
	pose->nextframe = anim.next;
	pose->fraction = (anim.next >= 0 && anim.duration > 0 && anim.tics >= 0)
		? max(0.0f, min(1.0f, (anim.duration - anim.tics) / anim.duration)) : 0.0f;

	const angle_t yaw = oriented ? interp->angle : R_PointToAngle(interp->x, interp->y) - ANGLE_180;
	const float yawcos = FIXED_TO_FLOAT(FINECOSINE(yaw >> ANGLETOFINESHIFT));
	const float yawsin = FIXED_TO_FLOAT(FINESINE(yaw >> ANGLETOFINESHIFT));
	const float camcos = FIXED_TO_FLOAT(viewcos), camsin = FIXED_TO_FLOAT(viewsin);
	const float spriteScale = FIXED_TO_FLOAT(interp->scale);
	const float offsetx = spriteScale * xs * FIXED_TO_FLOAT(interp->spritexoffset);
	const float offsety = spriteScale * ys * FIXED_TO_FLOAT(interp->spriteyoffset);
	const float local_scale[3] = {scale * xs, scale * ys * (vflip ? -1.0f : 1.0f),
		scale * xs * (hflip ? -1.0f : 1.0f)};
	vector_t axes[3] = {vectorXaxis, vectorYaxis, vectorZaxis};

	float dx = ((float)((INT64)interp->x - viewx) / FRACUNIT) - offsetx * camsin;
	float dy = ((float)((INT64)interp->y - viewy) / FRACUNIT) + offsetx * camcos + definition->offset;
	float dz = ((float)((INT64)interp->z - viewz + (vflip ? interp->height : 0)) / FRACUNIT) + offsety;
	const angle_t roll = R_ModelRotationAngle(interp);
	if (roll)
	{
		const angle_t diff = (viewangle - yaw) >> ANGLETOFINESHIFT;
		const vector_t axis = {FIXED_TO_FLOAT(FINECOSINE(diff)), 0, FIXED_TO_FLOAT(FINESINE(diff))};
		const float degrees = FIXED_TO_FLOAT(AngleFixed(roll));
		vector_t pivot = {FIXED_TO_FLOAT(interp->radius / 2), FIXED_TO_FLOAT(interp->height / 2), 0};
		vector_t rotated = pivot;
		VectorRotate(&rotated, &axis, degrees);
		for (INT32 i = 0; i < 3; i++)
			VectorRotate(&axes[i], &axis, degrees);

		dx += (pivot.x - rotated.x) * yawcos + rotated.z * yawsin;
		dy += (pivot.x - rotated.x) * yawsin - rotated.z * yawcos;
		dz += pivot.y - rotated.y;
	}

	pose->origin[0] = dx * camsin - dy * camcos;
	pose->origin[1] = dz;
	pose->origin[2] = dx * camcos + dy * camsin;
	for (INT32 i = 0; i < 3; i++)
	{
		const float wx = (axes[i].x * yawcos - axes[i].z * yawsin) * local_scale[i];
		const float wy = (axes[i].x * yawsin + axes[i].z * yawcos) * local_scale[i];
		pose->axes[0][i] = wx * camsin - wy * camcos;
		pose->axes[1][i] = axes[i].y * local_scale[i];
		pose->axes[2][i] = wx * camcos + wy * camsin;
	}

	pose->near_plane = max(0.125f, FIXED_TO_FLOAT(MINZ) * spriteScale);
	pose->cx = FIXED_TO_FLOAT(centerxfrac);
	pose->cy = FIXED_TO_FLOAT(centeryfrac);
	pose->fx = FIXED_TO_FLOAT(projection);
	pose->fy = FIXED_TO_FLOAT(projectiony);

	float xmin = FLT_MAX, xmax = -FLT_MAX, ymin = FLT_MAX, ymax = -FLT_MAX;
	float zmin = FLT_MAX, zmax = -FLT_MAX;
	float min_depth = FLT_MAX, max_depth = 0.0f;
	for (INT32 i = 0; i < 8; i++)
	{
		const float x = i & 1 ? definition->software_bounds.max[0] : definition->software_bounds.min[0];
		const float y = i & 2 ? definition->software_bounds.max[1] : definition->software_bounds.min[1];
		const float z = i & 4 ? definition->software_bounds.max[2] : definition->software_bounds.min[2];
		const sw_model_vertex_t p = R_ModelViewVertex(pose, x, y, z, 0, 0);
		if (!isfinite(p.x) || !isfinite(p.y) || !isfinite(p.z))
			return false;
		min_depth = min(min_depth, p.z);
		max_depth = max(max_depth, p.z);
		const float invz = 1.0f / max(pose->near_plane, p.z);
		const float sx = pose->cx + p.x * (pose->fx * invz);
		const float sy = pose->cy - p.y * (pose->fy * invz);
		xmin = min(xmin, sx);
		xmax = max(xmax, sx);
		ymin = min(ymin, sy);
		ymax = max(ymax, sy);
		zmin = min(zmin, p.y);
		zmax = max(zmax, p.y);
	}
	if (max_depth >= pose->near_plane && min_depth < pose->near_plane)
	{
		xmin = portalclipstart;
		xmax = portalclipend - 1;
		ymin = 0;
		ymax = viewheight - 1;
	}
	if (max_depth < pose->near_plane || xmax < portalclipstart || xmin >= portalclipend || ymax < 0 || ymin >= viewheight)
		return false;

	pose->left = (INT32)max(portalclipstart, floorf(xmin));
	pose->right = (INT32)min(portalclipend - 1, ceilf(xmax));
	pose->top = (INT32)max(0, floorf(ymin));
	pose->bottom = (INT32)min(viewheight - 1, ceilf(ymax));
	pose->min_depth = max(min_depth, pose->near_plane);
	pose->max_depth = max_depth;
	pose->world_bottom = (fixed_t)max(INT32_MIN, min(INT32_MAX, (double)zmin * FRACUNIT + viewz));
	pose->world_top = (fixed_t)max(INT32_MIN, min(INT32_MAX, (double)zmax * FRACUNIT + viewz));
	return true;
}

// Clip in view space so a waterline or light boundary stays on its own plane
// at every depth of the model.
static INT32 R_ClipModelPolygon(sw_model_vertex_t *out, const sw_model_vertex_t *in,
	INT32 vertices, float plane, UINT8 side)
{
	INT32 count = 0;
	for (INT32 i = 0; i < vertices; i++)
	{
		const sw_model_vertex_t a = in[i];
		const sw_model_vertex_t b = in[(i + 1) % vertices];
		const float from = side == MODEL_CLIP_NEAR ? a.z : a.y;
		const float to = side == MODEL_CLIP_NEAR ? b.z : b.y;
		const boolean a_inside = side == MODEL_CLIP_ABOVE ? from <= plane : from >= plane;
		const boolean b_inside = side == MODEL_CLIP_ABOVE ? to <= plane : to >= plane;
		if (a_inside)
			out[count++] = a;
		if (a_inside != b_inside)
		{
			const float t = (plane - from) / (to - from);
			out[count++] = (sw_model_vertex_t){
				a.x + t * (b.x - a.x),
				side == MODEL_CLIP_NEAR ? a.y + t * (b.y - a.y) : plane,
				side == MODEL_CLIP_NEAR ? plane : a.z + t * (b.z - a.z),
				a.u + t * (b.u - a.u), a.v + t * (b.v - a.v)
			};
		}
	}
	return count;
}

static sw_model_screenvertex_t R_ModelScreenVertex(const sw_model_pose_t *pose, sw_model_vertex_t p)
{
	const float depth = 1.0f / p.z;
	return (sw_model_screenvertex_t){
		pose->cx + p.x * (pose->fx * depth), pose->cy - p.y * (pose->fy * depth),
		depth, p.u * depth, p.v * depth
	};
}

static inline void R_ModelEdgeRange(float weight, float inverse_step, INT32 *first, INT32 *last)
{
	if (inverse_step > 0)
		*first = max(*first, (INT32)min(*last + 1, max(0.0f, floorf((-0.00001f - weight) * inverse_step))));
	else if (inverse_step < 0)
		*last = min(*last, (INT32)max(-1, min(*last, ceilf((-0.00001f - weight) * inverse_step))));
}

static boolean R_SetupModelTriangle(const sw_model_draw_t *draw, sw_model_triangle_t *triangle,
	sw_model_screenvertex_t a, sw_model_screenvertex_t b, sw_model_screenvertex_t c)
{
	const float abx = b.x - a.x, aby = b.y - a.y;
	const float acx = c.x - a.x, acy = c.y - a.y;
	const float area = abx * acy - aby * acx;
	const float facing = draw->reverse_winding ? area : -area;
	if (!isfinite(area) || facing < 0.001f)
		return false;

	const INT32 left = (INT32)max(draw->left, min(draw->right + 1, floorf(min(a.x, min(b.x, c.x)))));
	const INT32 right = (INT32)min(draw->right, max(draw->left - 1, ceilf(max(a.x, max(b.x, c.x)))));
	const INT32 top = (INT32)max(draw->top, min(draw->bottom + 1, floorf(min(a.y, min(b.y, c.y)))));
	const INT32 bottom = (INT32)min(draw->bottom, max(draw->top - 1, ceilf(max(a.y, max(b.y, c.y)))));
	if (left > right || top > bottom)
		return false;

	const float invarea = 1.0f / area;
	const float dbx = acy * invarea, dby = -acx * invarea;
	const float dcx = -aby * invarea, dcy = abx * invarea;
	const boolean wide = right - left >= 24;
	const float dax = -dbx - dcx;

	*triangle = (sw_model_triangle_t){
		.left = left, .right = right, .top = top, .bottom = bottom,
		.ax = a.x, .ay = a.y, .depth = a.depth,
		.u = a.u * draw->width, .v = a.v * draw->height,
		.dbx = dbx, .dby = dby, .dcx = dcx, .dcy = dcy,
		.dd_b = b.depth - a.depth, .dd_c = c.depth - a.depth,
		.du_b = (b.u - a.u) * draw->width, .du_c = (c.u - a.u) * draw->width,
		.dv_b = (b.v - a.v) * draw->height, .dv_c = (c.v - a.v) * draw->height,
		.inv_b = wide && fabsf(dbx) > FLT_EPSILON ? 1.0f / dbx : 0.0f,
		.inv_c = wide && fabsf(dcx) > FLT_EPSILON ? 1.0f / dcx : 0.0f,
		.inv_a = wide && fabsf(dax) > FLT_EPSILON ? 1.0f / dax : 0.0f,
		.wide = wide
	};
	return true;
}

static inline RGBA_t R_ModelTextureColor(const sw_model_draw_t *draw, size_t sample, UINT8 raw, UINT8 lit)
{
	RGBA_t color = draw->rgba[sample];
	if (!draw->rgb_lighting)
		return R_LightWorldColor(color, draw->palette, raw, lit);

	// Keep the full RGB texture and apply one sector light to every texel.
	color.s.red = (color.s.red * draw->light.s.red + 127) / 255;
	color.s.green = (color.s.green * draw->light.s.green + 127) / 255;
	color.s.blue = (color.s.blue * draw->light.s.blue + 127) / 255;
	return color;
}

static void R_RasterModelTriangleRows(const sw_model_draw_t *draw, const sw_model_triangle_t *triangle,
	INT32 top, INT32 bottom)
{
	const INT32 left = triangle->left, right = triangle->right;
	const float dbx = triangle->dbx, dby = triangle->dby;
	const float dcx = triangle->dcx, dcy = triangle->dcy;
	const float dx = left + 0.5f - triangle->ax;
	for (INT32 y = top; y <= bottom; y++)
	{
		const float dy = y + 0.5f - triangle->ay;
		float wb = dx * dbx + dy * dby, wc = dx * dcx + dy * dcy;
		INT32 first = 0, last = right - left;
		if (triangle->wide)
		{
			R_ModelEdgeRange(wb, triangle->inv_b, &first, &last);
			R_ModelEdgeRange(wc, triangle->inv_c, &first, &last);
			R_ModelEdgeRange(1.0f - wb - wc, triangle->inv_a, &first, &last);
			wb += first * dbx;
			wc += first * dcx;
		}
		const size_t row = (size_t)(y - draw->top) * draw->stride;
		UINT8 *dest = draw->indices + (size_t)y * draw->pitch;
		RGBA_t *output = draw->colors ? draw->colors + (size_t)y * draw->pitch : NULL;
		for (INT32 x = left + first; x <= left + last; x++, wb += dbx, wc += dcx)
		{
			const float wa = 1.0f - wb - wc;
			if (wa < -0.00001f || wb < -0.00001f || wc < -0.00001f
				|| y <= draw->sprite->cliptop[x] || y >= draw->sprite->clipbot[x])
				continue;

			sw_model_pixel_t *pixel = &draw->pixels[row + (x - draw->left)];
			const float depth = triangle->depth + wb * triangle->dd_b + wc * triangle->dd_c;
			if (depth <= pixel->depth)
				continue;

			const float inv_depth = 1.0f / depth;
			const float u = (triangle->u + wb * triangle->du_b + wc * triangle->du_c) * inv_depth;
			const float v = (triangle->v + wb * triangle->dv_b + wc * triangle->dv_c) * inv_depth;
			const INT32 s = (INT32)min(draw->width - 1, max(0.0f, u));
			const INT32 t = (INT32)min(draw->height - 1, max(0.0f, v));
			const size_t sample = (size_t)t * draw->width + s;
			const UINT16 texel = draw->texture[sample];
			if (!(texel & 0xff00))
				continue;

			pixel->depth = depth;
			if (draw->rgba && (!draw->opaque || draw->deferred_color))
			{
				pixel->pending = (UINT32)sample;
				continue;
			}
			const UINT8 index = (UINT8)texel;
			const UINT8 raw = draw->translation ? draw->translation[index] : index;
			const UINT8 color = draw->colormap[raw];
			if (draw->opaque)
			{
				if (output)
				{
					if (draw->rgba)
					{
						output[x] = R_ModelTextureColor(draw, sample, raw, color);
						output[x].s.alpha = 255;
					}
					else
						output[x].rgba = 0;
				}
				dest[x] = color;
			}
			else
			{
				pixel->pending = color;
			}
		}
	}
}

static void R_SubmitModelTriangle(sw_model_batch_t *batch,
	sw_model_screenvertex_t a, sw_model_screenvertex_t b, sw_model_screenvertex_t c)
{
	sw_model_triangle_t triangle;
	if (!R_SetupModelTriangle(batch->draw, &triangle, a, b, c))
		return;
	if (batch->triangles)
		batch->triangles[batch->count++] = triangle;
	else
		R_RasterModelTriangleRows(batch->draw, &triangle, triangle.top, triangle.bottom);
}

static void R_DrawSoftwareModelMesh(const sw_model_pose_t *pose, mesh_t *mesh, sw_model_batch_t *batch)
{
	static sw_model_meshvertex_t *vertices;
	static size_t capacity;
	const boolean tiny = mesh->tinyframes != NULL;
	if (mesh->numFrames <= 0 || mesh->numTriangles <= 0 || mesh->numTriangles > INT32_MAX / 3
		|| mesh->numVertices <= 0 || !mesh->originaluvs || (tiny ? !mesh->indices : !mesh->frames))
		return;

	const INT32 frame = pose->frame % mesh->numFrames;
	const INT32 next_frame = pose->fraction > 0.0f ? pose->nextframe % mesh->numFrames : frame;
	const float fraction = R_ModelMeshCanBlend(mesh, frame, next_frame) ? pose->fraction : 0.0f;
	const INT32 next = fraction > 0.0f ? next_frame : frame;
	const size_t count = tiny ? (size_t)mesh->numVertices : (size_t)mesh->numTriangles * 3;
	if (count > SIZE_MAX / sizeof *vertices)
		return;
	if (capacity < count)
	{
		sw_model_meshvertex_t *expanded = realloc(vertices, count * sizeof *vertices);
		if (!expanded)
			return;
		vertices = expanded;
		capacity = count;
	}

	const short *small_a = tiny ? mesh->tinyframes[frame].vertices : NULL;
	const short *small_b = tiny ? mesh->tinyframes[next].vertices : NULL;
	const float *large_a = tiny ? NULL : mesh->frames[frame].vertices;
	const float *large_b = tiny ? NULL : mesh->frames[next].vertices;
	if (tiny ? !small_a || !small_b : !large_a || !large_b)
		return;

	const float unit = tiny ? 1.0f / 64.0f : 1.0f;
	const vissprite_t *sprite = batch->draw->sprite;
	const float lower = (sprite->cut & SC_BOTTOM) ? (float)((INT64)sprite->gz - viewz) / FRACUNIT : -FLT_MAX;
	const float upper = (sprite->cut & SC_TOP) ? (float)((INT64)sprite->gzt - viewz) / FRACUNIT : FLT_MAX;
	for (size_t i = 0; i < count; i++)
	{
		float xyz[3];
		for (size_t j = 0; j < 3; j++)
		{
			const size_t n = i * 3 + j;
			const float start = tiny ? small_a[n] : large_a[n];
			const float end = tiny ? small_b[n] : large_b[n];
			xyz[j] = (start + fraction * (end - start)) * unit;
		}
		sw_model_meshvertex_t *vertex = &vertices[i];
		vertex->view = R_ModelViewVertex(pose, xyz[0], xyz[1], xyz[2],
			mesh->originaluvs[i * 2], mesh->originaluvs[i * 2 + 1]);
		const sw_model_vertex_t p = vertex->view;
		vertex->valid = isfinite(p.x) && isfinite(p.y) && isfinite(p.z)
			&& isfinite(p.u) && isfinite(p.v);
		vertex->outside = (p.z < pose->near_plane ? MODEL_CLIP_NEAR : 0)
			| (p.y < lower ? MODEL_CLIP_BELOW : 0) | (p.y > upper ? MODEL_CLIP_ABOVE : 0);
		if (vertex->valid && !vertex->outside)
			vertex->screen = R_ModelScreenVertex(pose, p);
	}

	for (size_t tri = 0; tri < (size_t)mesh->numTriangles * 3; tri += 3)
	{
		const size_t ia = tiny ? mesh->indices[tri] : tri;
		const size_t ib = tiny ? mesh->indices[tri + 1] : tri + 1;
		const size_t ic = tiny ? mesh->indices[tri + 2] : tri + 2;
		if (ia >= count || ib >= count || ic >= count)
			continue;

		const sw_model_meshvertex_t *a = &vertices[ia], *b = &vertices[ib], *c = &vertices[ic];
		if (!a->valid || !b->valid || !c->valid)
			continue;

		const UINT8 outside = a->outside | b->outside | c->outside;
		if (!outside)
		{
			R_SubmitModelTriangle(batch, a->screen, b->screen, c->screen);
			continue;
		}
		if (a->outside & b->outside & c->outside)
			continue;

		sw_model_vertex_t vertices_a[MODEL_CLIP_VERTICES] = {a->view, b->view, c->view};
		sw_model_vertex_t vertices_b[MODEL_CLIP_VERTICES];
		sw_model_vertex_t *input = vertices_a, *output = vertices_b;
		const float planes[] = {pose->near_plane, lower, upper};
		INT32 points = 3;
		for (UINT8 plane = 0; plane < 3 && points >= 3; ++plane)
		{
			const UINT8 side = 1u << plane;
			if (!(outside & side))
				continue;
			points = R_ClipModelPolygon(output, input, points, planes[plane], side);
			sw_model_vertex_t *swap = input;
			input = output;
			output = swap;
		}
		if (points < 3)
			continue;
		const sw_model_screenvertex_t first = R_ModelScreenVertex(pose, input[0]);
		sw_model_screenvertex_t previous = R_ModelScreenVertex(pose, input[1]);
		for (INT32 j = 2; j < points; j++)
		{
			const sw_model_screenvertex_t current = R_ModelScreenVertex(pose, input[j]);
			R_SubmitModelTriangle(batch, first, previous, current);
			previous = current;
		}
	}
}

static void R_CompositeModelRows(const sw_model_draw_t *draw, INT32 top, INT32 bottom)
{
	if (draw->opaque)
	{
		if (!draw->deferred_color)
			return;
		// Shade the closest texel once after resolving opaque mesh overdraw.
		for (INT32 y = top; y <= bottom; y++)
		{
			const size_t offset = (size_t)y * draw->pitch + draw->left;
			UINT8 *dest = draw->indices + offset;
			RGBA_t *output = draw->colors + offset;
			const sw_model_pixel_t *row = draw->pixels + (size_t)(y - draw->top) * draw->stride;
			for (INT32 x = 0; x < draw->stride; x++)
			{
				if (row[x].depth <= 0)
					continue;
				const UINT32 sample = row[x].pending;
				const UINT8 raw = (UINT8)draw->texture[sample];
				const UINT8 lit = draw->colormap[raw];
				output[x] = R_ModelTextureColor(draw, sample, raw, lit);
				output[x].s.alpha = 255;
				dest[x] = lit;
			}
		}
		return;
	}
	const UINT8 *blend = draw->sprite->transmap;
	const softwareblend_t effect = R_GetSoftwareBlend(blend);
	for (INT32 y = top; y <= bottom; y++)
	{
		UINT8 *dest = draw->indices + (size_t)y * draw->pitch + draw->left;
		const sw_model_pixel_t *row = draw->pixels + (size_t)(y - draw->top) * draw->stride;
		for (INT32 x = 0; x < draw->stride; x++)
		{
			const sw_model_pixel_t pixel = row[x];
			if (pixel.depth > 0)
			{
				const UINT32 sample = pixel.pending;
				const UINT8 raw = draw->rgba ? (UINT8)draw->texture[sample] : (UINT8)sample;
				const UINT8 color = draw->rgba ? draw->colormap[raw] : raw;
				if (draw->colors)
				{
					RGBA_t *output = draw->colors + (size_t)y * draw->pitch + draw->left + x;
					if (draw->rgb_lighting)
					{
						RGBA_t front = R_ModelTextureColor(draw, sample, raw, color);
						const UINT8 opacity = (effect.opacity * front.s.alpha + 127) / 255;
						front.s.alpha = 255;
						R_BlendWorldColor(output, front, draw->palette, dest[x], opacity, effect.style);
					}
					else
						R_WriteWorldColor(output, draw->rgba ? draw->rgba + sample : NULL,
							draw->palette, raw, color, dest[x], effect.opacity, effect.style);
				}
				dest[x] = blend[(color << 8) + dest[x]];
			}
		}
	}
}

#if defined(HAVE_THREADS) && defined(HAVE_SDL)
static sw_model_triangle_t *R_GetModelTriangleBuffer(const model_t *model, size_t pixels, INT32 rows, UINT16 cut)
{
	// Small models are cheaper to draw on the render thread, without a job queue.
	if (pixels < 65536 || rows < 2 * MODEL_ROWS_PER_JOB || I_render_thread_count() <= 1)
		return NULL;

	static sw_model_triangle_t *triangles;
	static size_t capacity;
	const size_t max_triangles = 131072;
	size_t count = 0;
	for (INT32 i = 0; i < model->numMeshes; ++i)
	{
		const INT32 triangles_in_mesh = model->meshes[i].numTriangles;
		if (triangles_in_mesh <= 0)
			continue;
		if ((size_t)triangles_in_mesh > max_triangles - count)
			return NULL;
		count += triangles_in_mesh;
	}
	if (count < 512)
		return NULL;

	// Each clipping plane can add one vertex to a triangle.
	count *= 2 + !!(cut & SC_TOP) + !!(cut & SC_BOTTOM);
	if (count > capacity)
	{
		sw_model_triangle_t *expanded = realloc(triangles, count * sizeof *triangles);
		if (!expanded)
			return NULL;
		triangles = expanded;
		capacity = count;
	}
	return triangles;
}

static void R_DrawModelStrip(void *data, INT32 job)
{
	const sw_model_batch_t *batch = data;
	const sw_model_draw_t *draw = batch->draw;
	const INT32 top = draw->top + job * MODEL_ROWS_PER_JOB;
	const INT32 bottom = min(draw->bottom, top + MODEL_ROWS_PER_JOB - 1);
	sw_model_pixel_t *pixels = draw->pixels + (size_t)(top - draw->top) * draw->stride;
	memset(pixels, 0, (size_t)(bottom - top + 1) * draw->stride * sizeof *pixels);

	// Each job owns distinct rows. Within a row, triangle and blend order stays the same.
	for (size_t i = 0; i < batch->count; ++i)
	{
		const sw_model_triangle_t *triangle = &batch->triangles[i];
		if (triangle->top <= bottom && triangle->bottom >= top)
			R_RasterModelTriangleRows(draw, triangle, max(top, triangle->top), min(bottom, triangle->bottom));
	}
	R_CompositeModelRows(draw, top, bottom);
}
#endif

static patch_t *R_GetSoftwareModelFallbackPatch(vissprite_t *spr)
{
	if (!spr->patch)
		spr->patch = W_CachePatchNum(spr->model.sprite_lump, PU_SPRITE);
	return spr->patch;
}

static boolean R_DrawSoftwareModel(vissprite_t *spr)
{
	static sw_model_pixel_t *pixels;
	static size_t capacity;
	const sw_model_pose_t *pose = &spr->model;
	sw_model_draw_t draw = {0};
	draw.left = max(spr->x1, pose->left);
	draw.right = min(spr->x2, pose->right);
	draw.top = pose->top;
	draw.bottom = pose->bottom;

	// Bound the projected slice conservatively using the whole mesh's depth
	// range. Wall columns still determine its exact visible pixels.
	if (spr->cut & SC_TOP)
	{
		const float height = (float)((INT64)spr->gzt - viewz) / FRACUNIT;
		const float depth = height >= 0 ? pose->min_depth : pose->max_depth;
		const float top = pose->cy - height * (pose->fy / depth);
		draw.top = (INT32)min(viewheight, max(draw.top, floorf(top) - 1));
	}
	if (spr->cut & SC_BOTTOM)
	{
		const float height = (float)((INT64)spr->gz - viewz) / FRACUNIT;
		const float depth = height >= 0 ? pose->max_depth : pose->min_depth;
		const float bottom = pose->cy - height * (pose->fy / depth);
		draw.bottom = (INT32)max(-1, min(draw.bottom, ceilf(bottom) + 1));
	}
	if (draw.left > draw.right || draw.top > draw.bottom)
		return true;
	INT32 first_row = draw.bottom + 1, last_row = draw.top - 1;
	for (INT32 x = draw.left; x <= draw.right; ++x)
	{
		first_row = min(first_row, spr->cliptop[x] + 1);
		last_row = max(last_row, spr->clipbot[x] - 1);
	}
	draw.top = max(draw.top, first_row);
	draw.bottom = min(draw.bottom, last_row);
	if (draw.top > draw.bottom)
		return true;

	draw.texture = R_GetSoftwareModelTexture(pose->definition, spr->mobj, spr->color,
		&draw.width, &draw.height, &draw.rgba);
	if (!V_SoftwareWorldTrueColor())
		draw.rgba = NULL;
	if (!draw.texture)
	{
		if (!R_GetSoftwareModelFallbackPatch(spr) || spr->patch->width <= 0 || spr->patch->height <= 0)
			return false;
		Patch_GenerateFlat(spr->patch, 0);
		draw.texture = spr->patch->flats[0];
		draw.width = spr->patch->width;
		draw.height = spr->patch->height;
		draw.translation = R_GetTranslationForThing(spr->mobj, spr->color, spr->translation);
	}
	if (!draw.texture)
		return false;

	draw.sprite = spr;
	draw.indices = topleft;
	draw.pitch = vid.width;
	draw.opaque = spr->transmap == NULL;
	draw.reverse_winding = pose->reverse_winding;
	draw.colors = V_SoftwareColorsAt(topleft, draw.rgba != NULL);
	draw.palette = draw.colors ? V_SoftwarePalette() : NULL;
	draw.rgb_lighting = draw.colors && draw.rgba && cv_swlook.value;
	if (draw.rgb_lighting)
	{
		// A mesh above the waterline uses the upper layer's light even when
		// the object's hitbox and the other part of the mesh are underwater.
		const fixed_t height = spr->cut & (SC_TOP | SC_BOTTOM)
			? (fixed_t)(((INT64)spr->gz + spr->gzt) / 2)
			: spr->mobj->z + spr->mobj->height;
		draw.light = R_SoftwareModelLighting(spr->mobj, height, !(spr->renderflags & RF_NOCOLORMAPS));
	}
	draw.colormap = spr->colormap ? spr->colormap : colormaps;
	if (spr->extra_colormap && !(spr->renderflags & RF_NOCOLORMAPS))
		draw.colormap = spr->extra_colormap->colormap + (draw.colormap - colormaps);

	draw.stride = draw.right - draw.left + 1;
	const size_t count = (size_t)draw.stride * (draw.bottom - draw.top + 1);
	if (capacity < count)
	{
		sw_model_pixel_t *expanded = realloc(pixels, count * sizeof *pixels);
		if (!expanded)
			return false;
		pixels = expanded;
		capacity = count;
	}

	draw.pixels = pixels;
	const model_t *model = pose->definition->model;
	MD3_PrepareModelFrames(model, pose->frame, pose->nextframe);
	sw_model_batch_t batch = {.draw = &draw};
#if defined(HAVE_THREADS) && defined(HAVE_SDL)
	const INT32 rows = draw.bottom - draw.top + 1;
	batch.triangles = R_GetModelTriangleBuffer(model, count, rows, spr->cut);
	draw.deferred_color = batch.triangles && draw.opaque && draw.rgba && draw.colors;
#endif
	if (!batch.triangles)
		memset(pixels, 0, count * sizeof *pixels);
	for (INT32 i = 0; i < model->numMeshes; i++)
		R_DrawSoftwareModelMesh(pose, &model->meshes[i], &batch);

#if defined(HAVE_THREADS) && defined(HAVE_SDL)
	if (batch.triangles)
	{
		if (batch.count)
			I_run_render_jobs(R_DrawModelStrip, &batch, (rows + MODEL_ROWS_PER_JOB - 1) / MODEL_ROWS_PER_JOB);
		return true;
	}
#endif
	R_CompositeModelRows(&draw, draw.top, draw.bottom);
	return true;
}

