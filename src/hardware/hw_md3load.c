/*
	From the 'Wizard2' engine by Spaddlewit Inc. ( http://www.spaddlewit.com )
	An experimental work-in-progress.

	Donated to Sonic Team Junior and adapted to work with
	Sonic Robo Blast 2. The license of this code matches whatever
	the licensing is for Sonic Robo Blast 2.
*/

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "../doomdef.h"
#include "hw_md3load.h"
#include "hw_model.h"
#include "../z_zone.h"

typedef struct
{
	int ident;			// A "magic number" that's used to identify the .md3 file
	int version;		// The version of the file, always 15
	char name[64];
	int flags;
	int numFrames;		// Number of frames
	int numTags;
	int numSurfaces;
	int numSkins;		// Number of skins with the model
	int offsetFrames;
	int offsetTags;
	int offsetSurfaces;
	int offsetEnd;		// Offset, in bytes from the start of the file, to the end of the file (filesize)
} md3modelHeader;

typedef struct
{
	float minBounds[3];		// First corner of the bounding box
	float maxBounds[3];		// Second corner of the bounding box
	float localOrigin[3];	// Local origin, usually (0, 0, 0)
	float radius;			// Radius of bounding sphere
	char name[16];			// Name of frame
} md3Frame;

typedef struct
{
	char name[64];		// Name of tag
	float origin[3];	// Coordinates of tag
	float axis[9];		// Orientation of tag object
} md3Tag;

typedef struct
{
	int ident;
	char name[64];			// Name of this surface
	int flags;
	int numFrames;			// # of keyframes
	int numShaders;			// # of shaders
	int numVerts;			// # of vertices
	int numTriangles;		// # of triangles
	int offsetTriangles;	// Relative offset from start of this struct to where the list of Triangles start
	int offsetShaders;		// Relative offset from start of this struct to where the list of Shaders start
	int offsetST;			// Relative offset from start of this struct to where the list of tex coords start
	int offsetXYZNormal;	// Relative offset from start of this struct to where the list of vertices start
	int offsetEnd;			// Relative offset from start of this struct to where this surface ends
} md3Surface;

typedef struct
{
	char name[64]; // Name of this shader
	int shaderIndex; // Shader index number
} md3Shader;

typedef struct
{
	int index[3]; // List of offset values into the list of Vertex objects that constitute the corners of the Triangle object.
} md3Triangle;

typedef struct
{
	float st[2];
} md3TexCoord;

typedef struct
{
	short x, y, z, n;
} md3Vertex;

static float latlnglookup[256][256][3];

static void GetNormalFromLatLong(short latlng, float *out)
{
	float *lookup = latlnglookup[(unsigned char)(latlng >> 8)][(unsigned char)(latlng & 255)];

	out[0] = *lookup++;
	out[1] = *lookup++;
	out[2] = *lookup++;
}

#if 0
static void NormalToLatLng(float *n, short *out)
{
	// Special cases
	if (0.0f == n[0] && 0.0f == n[1])
	{
		if (n[2] > 0.0f)
			*out = 0;
		else
			*out = 128;
	}
	else
	{
		char x, y;

		x = (char)(57.2957795f * (atan2(n[1], n[0])) * (255.0f / 360.0f));
		y = (char)(57.2957795f * (acos(n[2])) * (255.0f / 360.0f));

		*out = (x << 8) + y;
	}
}
#endif

static inline void LatLngToNormal(short n, float *out)
{
	const float PI = (3.1415926535897932384626433832795f);
	float lat = (float)(n >> 8);
	float lng = (float)(n & 255);

	lat *= PI / 128.0f;
	lng *= PI / 128.0f;

	out[0] = cosf(lat) * sinf(lng);
	out[1] = sinf(lat) * sinf(lng);
	out[2] = cosf(lng);
}

static void LatLngInit(void)
{
	int i, j;
	for (i = 0; i < 256; i++)
	{
		for (j = 0; j < 256; j++)
			LatLngToNormal((short)((i << 8) + j), latlnglookup[i][j]);
	}
}

static boolean latlnginit = false;

enum { MD3_DECODED_FRAMES = 32 };

typedef struct md3frame_source_s
{
	int tag;
	UINT32 next;
	INT32 frames[MD3_DECODED_FRAMES];
	md3Vertex poses[];
} md3frame_source_t;

static void MD3_DecodeTinyFrame(tinyframe_t *frame, const md3Vertex *vertices, INT32 count, int tag)
{
	if (!frame->vertices)
	{
		frame->vertices = Z_Malloc((size_t)count * 3 * sizeof *frame->vertices, tag, NULL);
		frame->normals = Z_Malloc((size_t)count * 3 * sizeof *frame->normals, tag, NULL);
	}
	for (INT32 i = 0; i < count; i++)
	{
		const md3Vertex *vertex = &vertices[i];
		float normal[3];
		GetNormalFromLatLong(vertex->n, normal);
		frame->vertices[i * 3] = vertex->x;
		frame->vertices[i * 3 + 1] = vertex->z;
		frame->vertices[i * 3 + 2] = (short)(1 - vertex->y);
		frame->normals[i * 3] = (char)(normal[0] * 127);
		frame->normals[i * 3 + 1] = (char)(normal[2] * 127);
		frame->normals[i * 3 + 2] = (char)(normal[1] * 127);
	}
}

static void MD3_PrepareFrame(mesh_t *mesh, INT32 frame, INT32 keep)
{
	tinyframe_t *pose = &mesh->tinyframes[frame];
	if (pose->vertices)
		return;
	md3frame_source_t *source = mesh->md3frames;
	UINT32 slot = source->next;
	if (source->frames[slot] == keep)
		slot = (slot + 1) % MD3_DECODED_FRAMES;
	const INT32 evicted = source->frames[slot];
	if (evicted >= 0)
	{
		tinyframe_t *old = &mesh->tinyframes[evicted];
		pose->vertices = old->vertices;
		pose->normals = old->normals;
		old->vertices = NULL;
		old->normals = NULL;
	}
	source->frames[slot] = frame;
	source->next = (slot + 1) % MD3_DECODED_FRAMES;
	MD3_DecodeTinyFrame(pose, source->poses + (size_t)frame * mesh->numVertices,
		mesh->numVertices, source->tag);
}

void MD3_PrepareModelFrames(const model_t *model, INT32 first, INT32 next)
{
	if (first < 0)
		return;
	for (INT32 i = 0; i < model->numMeshes; i++)
	{
		mesh_t *mesh = &model->meshes[i];
		if (!mesh->md3frames)
			continue;
		const INT32 a = first % mesh->numFrames;
		const INT32 b = next < 0 ? a : next % mesh->numFrames;
		MD3_PrepareFrame(mesh, a, b);
		if (b != a)
			MD3_PrepareFrame(mesh, b, a);
	}
}

model_t *MD3_LoadModel(const void *data, size_t size, int ztag, boolean useFloat)
{
	const float WUNITS = 1.0f;
	model_t *retModel = NULL;
	const md3Frame *frames = NULL;
	char *fname = NULL;
	const md3modelHeader *mdh = data;
	const char *buffer = data;
	size_t surfEnd;
	int i, t;
	UINT64 triangle_frames = 0;
	int material_count = 0;

	if (size < sizeof *mdh || memcmp(data, "IDP3", 4) || mdh->version != 15
		|| mdh->numFrames <= 0 || mdh->numSurfaces <= 0 || mdh->numSurfaces > 256
		|| !ModelBufferRange(size, mdh->offsetFrames, mdh->numFrames, sizeof *frames)
		|| mdh->offsetSurfaces < (INT32)sizeof *mdh)
		return NULL;

	surfEnd = (size_t)mdh->offsetSurfaces;
	for (i = 0; i < mdh->numSurfaces; i++)
	{
		if (surfEnd > size || size - surfEnd < sizeof(md3Surface))
			return NULL;

		const md3Surface *surface = (const md3Surface *)(buffer + surfEnd);
		if (memcmp(surface, "IDP3", 4) || surface->numFrames != mdh->numFrames
			|| surface->offsetEnd < (INT32)sizeof *surface || (size_t)surface->offsetEnd > size - surfEnd
			|| surface->numVerts <= 0 || surface->numVerts > UINT16_MAX + 1
			|| surface->numTriangles <= 0 || surface->numShaders < 0 || surface->numShaders > 256)
			return NULL;

		const size_t surface_size = (size_t)surface->offsetEnd;
		const size_t vertices = (size_t)surface->numVerts * surface->numFrames;
		triangle_frames += (UINT64)surface->numFrames * surface->numTriangles;
		if (triangle_frames > MODEL_MAX_TRIANGLE_FRAMES
			|| !ModelBufferRange(surface_size, surface->offsetXYZNormal, vertices, sizeof(md3Vertex))
			|| !ModelBufferRange(surface_size, surface->offsetST, surface->numVerts, sizeof(md3TexCoord))
			|| !ModelBufferRange(surface_size, surface->offsetTriangles, surface->numTriangles, sizeof(md3Triangle)))
			return NULL;

		const md3Triangle *triangles = (const md3Triangle *)((const char *)surface + surface->offsetTriangles);
		for (int tri = 0; tri < surface->numTriangles; tri++)
			for (int vertex = 0; vertex < 3; vertex++)
				if ((unsigned)triangles[tri].index[vertex] >= (unsigned)surface->numVerts)
					return NULL;

		material_count += surface->numShaders;
		surfEnd += surface_size;
	}

	if (!latlnginit)
	{
		LatLngInit();
		latlnginit = true;
	}

	retModel = Z_Calloc(sizeof *retModel, ztag, NULL);
	retModel->numMeshes = mdh->numSurfaces;
	retModel->numMaterials = max(material_count, mdh->numSurfaces);

	// Initialize materials
	if (retModel->numMaterials <= 0) // Always at least one skin, duh
		retModel->numMaterials = 1;

	retModel->materials = (material_t*)Z_Calloc(sizeof(material_t)*retModel->numMaterials, ztag, 0);

	for (t = 0; t < retModel->numMaterials; t++)
	{
		retModel->materials[t].ambient[0] = 0.3686f;
		retModel->materials[t].ambient[1] = 0.3684f;
		retModel->materials[t].ambient[2] = 0.3684f;
		retModel->materials[t].ambient[3] = 1.0f;
		retModel->materials[t].diffuse[0] = 0.8863f;
		retModel->materials[t].diffuse[1] = 0.8850f;
		retModel->materials[t].diffuse[2] = 0.8850f;
		retModel->materials[t].diffuse[3] = 1.0f;
		retModel->materials[t].emissive[0] = 0.0f;
		retModel->materials[t].emissive[1] = 0.0f;
		retModel->materials[t].emissive[2] = 0.0f;
		retModel->materials[t].emissive[3] = 1.0f;
		retModel->materials[t].specular[0] = 0.4902f;
		retModel->materials[t].specular[1] = 0.4887f;
		retModel->materials[t].specular[2] = 0.4887f;
		retModel->materials[t].specular[3] = 1.0f;
		retModel->materials[t].shininess = 25.0f;
		retModel->materials[t].spheremap = false;
	}

	retModel->meshes = (mesh_t*)Z_Calloc(sizeof(mesh_t)*retModel->numMeshes, ztag, 0);

	frames = (const md3Frame *)(buffer + mdh->offsetFrames);
	retModel->frameNames = (char*)Z_Calloc(mdh->numFrames*16, ztag, 0);
	fname = retModel->frameNames;
	for (i = 0; i < mdh->numFrames; i++)
	{
		memcpy(fname, frames->name, 16);
		fname += 16;
		frames++;
	}

	for (i = 0, surfEnd = mdh->offsetSurfaces; i < mdh->numSurfaces; i++)
	{
		int j;
		const md3Surface *mdS = (const md3Surface *)(buffer + surfEnd);
		surfEnd += (size_t)mdS->offsetEnd;

		retModel->meshes[i].numFrames = mdS->numFrames;
		retModel->meshes[i].numTriangles = mdS->numTriangles;

		if (!useFloat) // 'tinyframe' mode with indices
		{
			mesh_t *mesh = &retModel->meshes[i];
			float *uvptr;
			const md3TexCoord *mdST;
			unsigned short *indexptr;
			const md3Triangle *mdT;
			const md3Vertex *poses = (const md3Vertex *)((const char *)mdS + mdS->offsetXYZNormal);
			const size_t pose_bytes = (size_t)mdS->numFrames * mdS->numVerts * sizeof *poses;

			mesh->tinyframes = Z_Calloc(sizeof(tinyframe_t) * mdS->numFrames, ztag, NULL);
			mesh->numVertices = mdS->numVerts;
			mesh->uvs = Z_Malloc(sizeof(float) * 2 * mdS->numVerts, ztag, NULL);
			mesh->indices = Z_Malloc(sizeof(unsigned short) * 3 * mdS->numTriangles, ztag, NULL);

			// Keep large animations in their compact file format. Only the poses
			// that are actually drawn need decoded vertex data.
			if (mdS->numFrames > MD3_DECODED_FRAMES && pose_bytes >= 1024 * 1024)
			{
				md3frame_source_t *source = Z_Malloc(sizeof *source + pose_bytes, ztag, NULL);
				source->tag = ztag;
				source->next = 0;
				for (size_t index = 0; index < MD3_DECODED_FRAMES; ++index)
					source->frames[index] = -1;
				memcpy(source->poses, poses, pose_bytes);
				mesh->md3frames = source;
			}
			for (j = 0; j < mdS->numFrames; j++)
			{
				tinyframe_t *frame = &mesh->tinyframes[j];
				frame->material = &retModel->materials[i];
				if (!mesh->md3frames)
					MD3_DecodeTinyFrame(frame, poses + (size_t)j * mdS->numVerts, mdS->numVerts, ztag);
			}

			uvptr = (float*)retModel->meshes[i].uvs;
			mdST = (const md3TexCoord *)((const char *)mdS + mdS->offsetST);
			for (j = 0; j < mdS->numVerts; j++)
			{
				*uvptr = mdST[j].st[0];
				uvptr++;
				*uvptr = mdST[j].st[1];
				uvptr++;
			}

			indexptr = retModel->meshes[i].indices;
			mdT = (const md3Triangle *)((const char *)mdS + mdS->offsetTriangles);
			for (j = 0; j < mdS->numTriangles; j++, mdT++)
			{
				// Indices
				*indexptr = (unsigned short)mdT->index[0];
				indexptr++;
				*indexptr = (unsigned short)mdT->index[1];
				indexptr++;
				*indexptr = (unsigned short)mdT->index[2];
				indexptr++;
			}
		}
		else // Traditional full-float loading method
		{
			float dataScale = 0.015624f * WUNITS;
			float tempNormal[3];
			const md3TexCoord *mdST;
			const md3Triangle *mdT;
			float *uvptr;
			int k;

			retModel->meshes[i].numVertices = mdS->numTriangles * 3;//mdS->numVerts;
			retModel->meshes[i].frames = (mdlframe_t*)Z_Calloc(sizeof(mdlframe_t)*mdS->numFrames, ztag, 0);
			retModel->meshes[i].uvs = (float*)Z_Malloc(sizeof(float)*2*mdS->numTriangles*3, ztag, 0);

			for (j = 0; j < mdS->numFrames; j++)
			{
				float *vertptr;
				float *normptr;
				const md3Vertex *mdV = (const md3Vertex *)((const char *)mdS + mdS->offsetXYZNormal + (mdS->numVerts*j*sizeof(md3Vertex)));
				retModel->meshes[i].frames[j].vertices = (float*)Z_Malloc(sizeof(float)*3*mdS->numTriangles*3, ztag, 0);
				retModel->meshes[i].frames[j].normals = (float*)Z_Malloc(sizeof(float)*3*mdS->numTriangles*3, ztag, 0);
//				if (retModel->materials[i].lightmap)
//					retModel->meshes[i].frames[j].tangents = (float*)malloc(sizeof(float));//(float*)Z_Malloc(sizeof(float)*3*mdS->numTriangles*3, ztag);
				vertptr = retModel->meshes[i].frames[j].vertices;
				normptr = retModel->meshes[i].frames[j].normals;
				retModel->meshes[i].frames[j].material = &retModel->materials[i];

				mdT = (const md3Triangle *)((const char *)mdS + mdS->offsetTriangles);

				for (k = 0; k < mdS->numTriangles; k++)
				{
					// Vertex 1
					*vertptr = mdV[mdT->index[0]].x * dataScale;
					vertptr++;
					*vertptr = mdV[mdT->index[0]].z * dataScale;
					vertptr++;
					*vertptr = 1.0f - mdV[mdT->index[0]].y * dataScale;
					vertptr++;

					GetNormalFromLatLong(mdV[mdT->index[0]].n, tempNormal);
					*normptr = tempNormal[0];
					normptr++;
					*normptr = tempNormal[2];
					normptr++;
					*normptr = tempNormal[1];
					normptr++;

					// Vertex 2
					*vertptr = mdV[mdT->index[1]].x * dataScale;
					vertptr++;
					*vertptr = mdV[mdT->index[1]].z * dataScale;
					vertptr++;
					*vertptr = 1.0f - mdV[mdT->index[1]].y * dataScale;
					vertptr++;

					GetNormalFromLatLong(mdV[mdT->index[1]].n, tempNormal);
					*normptr = tempNormal[0];
					normptr++;
					*normptr = tempNormal[2];
					normptr++;
					*normptr = tempNormal[1];
					normptr++;

					// Vertex 3
					*vertptr = mdV[mdT->index[2]].x * dataScale;
					vertptr++;
					*vertptr = mdV[mdT->index[2]].z * dataScale;
					vertptr++;
					*vertptr = 1.0f - mdV[mdT->index[2]].y * dataScale;
					vertptr++;

					GetNormalFromLatLong(mdV[mdT->index[2]].n, tempNormal);
					*normptr = tempNormal[0];
					normptr++;
					*normptr = tempNormal[2];
					normptr++;
					*normptr = tempNormal[1];
					normptr++;

					mdT++; // Advance to next triangle
				}
			}

			mdST = (const md3TexCoord *)((const char *)mdS + mdS->offsetST);
			uvptr = (float*)retModel->meshes[i].uvs;
			mdT = (const md3Triangle *)((const char *)mdS + mdS->offsetTriangles);

			for (k = 0; k < mdS->numTriangles; k++)
			{
				*uvptr = mdST[mdT->index[0]].st[0];
				uvptr++;
				*uvptr = mdST[mdT->index[0]].st[1];
				uvptr++;

				*uvptr = mdST[mdT->index[1]].st[0];
				uvptr++;
				*uvptr = mdST[mdT->index[1]].st[1];
				uvptr++;

				*uvptr = mdST[mdT->index[2]].st[0];
				uvptr++;
				*uvptr = mdST[mdT->index[2]].st[1];
				uvptr++;

				mdT++; // Advance to next triangle
			}
		}
	}
	/*
	// Tags?
	retModel->numTags = mdh->numTags;
	retModel->maxNumFrames = mdh->numFrames;
	retModel->tags = (tag_t*)Z_Calloc(sizeof(tag_t) * retModel->numTags * mdh->numFrames, ztag);
	md3Tag *mdTag = (md3Tag*)&buffer[mdh->offsetTags];
	tag_t *curTag = retModel->tags;
	for (i = 0; i < mdh->numFrames; i++)
	{
		int j;
		for (j = 0; j < retModel->numTags; j++, mdTag++)
		{
			strcpys(curTag->name, mdTag->name, sizeof(curTag->name) / sizeof(char));
			curTag->transform.m[0][0] = mdTag->axis[0];
			curTag->transform.m[0][1] = mdTag->axis[1];
			curTag->transform.m[0][2] = mdTag->axis[2];
			curTag->transform.m[1][0] = mdTag->axis[3];
			curTag->transform.m[1][1] = mdTag->axis[4];
			curTag->transform.m[1][2] = mdTag->axis[5];
			curTag->transform.m[2][0] = mdTag->axis[6];
			curTag->transform.m[2][1] = mdTag->axis[7];
			curTag->transform.m[2][2] = mdTag->axis[8];
			curTag->transform.m[3][0] = mdTag->origin[0] * WUNITS;
			curTag->transform.m[3][1] = mdTag->origin[1] * WUNITS;
			curTag->transform.m[3][2] = mdTag->origin[2] * WUNITS;
			curTag->transform.m[3][3] = 1.0f;

			Matrix::Rotate(&curTag->transform, 90.0f, &Vector::Xaxis);
			curTag++;
		}
	}*/



	return retModel;
}
