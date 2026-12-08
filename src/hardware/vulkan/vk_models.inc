// Models use the same animation frames and texture coordinates as OpenGL.
#include "../hw_modelinterp.h"

static void VK_DrawModel(model_t *mesh_model, INT32 index, float duration, float tics, INT32 next,
	FTransform *transform, float hscale, float vscale, UINT8 flip, UINT8 hflip, FSurfaceInfo *info)
{
	if (index < 0 || fabsf(hscale) < FLT_EPSILON || fabsf(vscale) < FLT_EPSILON)
		return;
	float blend = 0.0f;
	if (next >= 0 && duration > 0.0f && tics >= 0.0f)
		blend = min(1.0f, max(0.0f, (duration - tics) / duration));
	const float xscale = hscale * 0.5f;
	const float yscale = vscale * (flip ? -0.5f : 0.5f);
	const float zscale = hscale * (hflip ? -0.5f : 0.5f);

	float pose[16], saved[16];
	Identity(pose);
	Translate(pose, transform->x, transform->z, transform->y);
	Rotate(pose, -transform->anglez, 2);
	Rotate(pose, transform->anglex, 0);
	Rotate(pose, -transform->angley, 1);
	if (transform->roll)
	{
		const vector_t axis = {transform->rollx, 0, transform->rollz};
		vector_t x = vectorXaxis, y = vectorYaxis, z = vectorZaxis;
		VectorRotate(&x, &axis, transform->rollangle);
		VectorRotate(&y, &axis, transform->rollangle);
		VectorRotate(&z, &axis, transform->rollangle);
		const float roll[16] = {x.x, x.y, x.z, 0, y.x, y.y, y.z, 0, z.x, z.y, z.z, 0, 0, 0, 0, 1};
		Translate(pose, transform->centerx, transform->centery, 0);
		Multiply(pose, pose, roll);
		Translate(pose, -transform->centerx, -transform->centery, 0);
	}
	memcpy(saved, model, sizeof saved);
	Multiply(model, model, pose);
	UpdateMatrix();

	FBITFIELD flags = info->PolyFlags | PF_Modulated;
	if (flags & (PF_Additive | PF_Subtractive | PF_ReverseSubtract | PF_Multiplicative))
		flags |= PF_Occlude;
	else if (info->PolyColor.s.alpha == 255)
		flags |= PF_Occlude | PF_Masked;
	const vk_draw_kind_t kind = (flip ^ hflip ^ view_reversed) ? VK_DRAW_MODEL_REVERSED : VK_DRAW_MODEL;
	const float light_x = pose[1] / xscale, light_y = pose[5] / yscale, light_z = pose[9] / zscale;
	for (int i = 0; i < mesh_model->numMeshes; ++i)
	{
		mesh_t *mesh = &mesh_model->meshes[i];
		if (!mesh->numFrames || !mesh->numVertices || !mesh->numTriangles)
			continue;
		const int a = index % mesh->numFrames;
		const int next_frame = blend > 0.0f ? next % mesh->numFrames : a;
		const float fraction = R_ModelMeshCanBlend(mesh, a, next_frame) ? blend : 0.0f;
		const int b = fraction > 0.0f ? next_frame : a;
		const boolean tiny = mesh->tinyframes != NULL;
		const unsigned count = tiny ? (unsigned)mesh->numVertices : (unsigned)mesh->numTriangles * 3;
		const float unit = tiny ? 1.0f / 64.0f : 1.0f;
		vk_upload_slice_t vertex_upload;
		gl_skyvertex_t *vertices = (gl_skyvertex_t *)AllocateUpload(count * sizeof *vertices, &vertex_upload);
		for (unsigned j = 0; j < count; ++j)
		{
			float xyz[3], normal[3] = {0};
			for (unsigned k = 0; k < 3; ++k)
			{
				const unsigned n = j * 3 + k;
				const float start = tiny ? mesh->tinyframes[a].vertices[n] : mesh->frames[a].vertices[n];
				const float end = tiny ? mesh->tinyframes[b].vertices[n] : mesh->frames[b].vertices[n];
				xyz[k] = (start + fraction * (end - start)) * unit;
				if (model_lighting)
				{
					const float start_normal = tiny ? (INT8)mesh->tinyframes[a].normals[n] : mesh->frames[a].normals[n];
					const float end_normal = tiny ? (INT8)mesh->tinyframes[b].normals[n] : mesh->frames[b].normals[n];
					normal[k] = start_normal + fraction * (end_normal - start_normal);
				}
			}
			RGBA_t color = info->PolyColor;
			if (model_lighting)
			{
				const float nx = normal[0] / xscale, ny = normal[1] / yscale, nz = normal[2] / zscale;
				const float length = sqrtf(nx * nx + ny * ny + nz * nz);
				float diffuse = 0.0f;
				if (length > FLT_EPSILON)
					diffuse = max(0.0f, (normal[0] * light_x + normal[1] * light_y + normal[2] * light_z) / length);
				color.s.red = (UINT8)min(255.0f, min(191.25f, color.s.red) + diffuse * color.s.red);
				color.s.green = (UINT8)min(255.0f, min(191.25f, color.s.green) + diffuse * color.s.green);
				color.s.blue = (UINT8)min(255.0f, min(191.25f, color.s.blue) + diffuse * color.s.blue);
			}
			vertices[j] = (gl_skyvertex_t){xyz[0] * xscale, xyz[1] * yscale, xyz[2] * zscale,
				mesh->uvs[j * 2], mesh->uvs[j * 2 + 1], color.s.red, color.s.green, color.s.blue, color.s.alpha};
		}
		vk_upload_slice_t index_upload;
		const unsigned indices = (unsigned)mesh->numTriangles * 3;
		if (tiny)
		{
			const size_t size = indices * sizeof *mesh->indices;
			memcpy(AllocateUpload(size, &index_upload), mesh->indices, size);
		}
		PrepareDraw(info, flags, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, kind, &vertex_upload,
			GetTexture(flags), SamplerFlags(flags));
		if (tiny)
			DrawUploadedIndices(index_upload, VK_INDEX_TYPE_UINT16, indices);
		else
			qvkCmdDraw(frame->command, count, 1, 0, 0);
	}
	memcpy(model, saved, sizeof saved);
	UpdateMatrix();
}
