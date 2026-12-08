#ifndef SRB2_HW_MODELINTERP_H
#define SRB2_HW_MODELINTERP_H

#include "hw_model.h"

static inline boolean R_ModelMeshCanBlend(mesh_t *mesh, INT32 first, INT32 second)
{
	if (first == second)
		return false;

	const UINT32 key = ((UINT32)first * 31u + (UINT32)second) & (MODEL_BLEND_CACHE_SIZE - 1);
	modelblendcheck_t *cached = &mesh->blend_checks[key];
	if (cached->known && cached->first == first && cached->second == second)
		return cached->safe;

	const boolean tiny = mesh->tinyframes != NULL;
	const size_t vertices = tiny ? (size_t)mesh->numVertices : (size_t)mesh->numTriangles * 3;
	if (!vertices)
		return false;
	const size_t step = (vertices + 63) / 64;
	const short *a_short = tiny ? mesh->tinyframes[first].vertices : NULL;
	const short *b_short = tiny ? mesh->tinyframes[second].vertices : NULL;
	const float *a_float = tiny ? NULL : mesh->frames[first].vertices;
	const float *b_float = tiny ? NULL : mesh->frames[second].vertices;
	if (tiny ? !a_short || !b_short : !a_float || !b_float)
		return false;

	double sums[3][3] = {{0}}, squares[3] = {0};
	size_t samples = 0;
	for (size_t vertex = 0; vertex < vertices; vertex += step, ++samples)
	{
		for (size_t axis = 0; axis < 3; ++axis)
		{
			const size_t index = 3 * vertex + axis;
			const double a = tiny ? a_short[index] : a_float[index];
			const double b = tiny ? b_short[index] : b_float[index];
			const double mid = (a + b) * 0.5;
			sums[0][axis] += a;
			sums[1][axis] += b;
			sums[2][axis] += mid;
			squares[0] += a * a;
			squares[1] += b * b;
			squares[2] += mid * mid;
		}
	}

	// Compare spread around the center so movement alone can't look like a collapse.
	// Loops can reuse a similar pose with vertices in a different order.
	for (size_t pose = 0; pose < 3; ++pose)
		for (size_t axis = 0; axis < 3; ++axis)
			squares[pose] -= sums[pose][axis] * sums[pose][axis] / samples;
	const double endpoint = min(squares[0], squares[1]);
	const boolean safe = endpoint <= 0.0 || squares[2] >= endpoint * 0.60;
	*cached = (modelblendcheck_t){.first = first, .second = second, .known = true, .safe = safe};
	return safe;
}

#endif
