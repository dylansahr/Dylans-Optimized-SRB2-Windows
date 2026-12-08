#ifdef HAVE_SDL

#include "model7z.h"
#include "7z/7z.h"
#include "7z/7zCrc.h"
#include <SDL3/SDL.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
	ISeekInStream callbacks;
	SDL_IOStream *io;
} model7z_stream_t;

typedef struct
{
	ISzAlloc callbacks;
	size_t allocated;
} model7z_allocator_t;

typedef union
{
	max_align_t alignment;
	size_t size;
} model7z_allocation_t;

struct model7z_s
{
	model7z_stream_t file;
	model7z_allocator_t allocator;
	CSzArEx index;
	CLookToRead2 reader;
	Byte look_buffer[16384];
	char **names;

	// Reused when several files share a compressed block in a solid archive.
	Byte *block_data;
	size_t block_size;
	UInt32 block;
};

static const size_t archive_memory_limit = 512u * 1024u * 1024u;

static void *R_Model7zAllocate(ISzAllocPtr callbacks, size_t size)
{
	model7z_allocator_t *allocator = (model7z_allocator_t *)(void *)callbacks;
	if (!size || size > archive_memory_limit - allocator->allocated)
		return NULL;

	model7z_allocation_t *allocation = malloc(sizeof *allocation + size);
	if (!allocation)
		return NULL;
	allocation->size = size;
	allocator->allocated += size;
	return allocation + 1;
}

static void R_Model7zFree(ISzAllocPtr callbacks, void *memory)
{
	if (memory)
	{
		model7z_allocator_t *allocator = (model7z_allocator_t *)(void *)callbacks;
		model7z_allocation_t *allocation = (model7z_allocation_t *)memory - 1;
		allocator->allocated -= allocation->size;
		free(allocation);
	}
}

static SRes R_Model7zStreamRead(ISeekInStreamPtr stream, void *dest, size_t *size)
{
	SDL_IOStream *file = ((const model7z_stream_t *)stream)->io;
	*size = SDL_ReadIO(file, dest, *size);
	return SDL_GetIOStatus(file) == SDL_IO_STATUS_ERROR ? SZ_ERROR_READ : SZ_OK;
}

static SRes R_Model7zStreamSeek(ISeekInStreamPtr stream, Int64 *position, ESzSeek from)
{
	SDL_IOStream *file = ((const model7z_stream_t *)stream)->io;
	const SDL_IOWhence whence = from == SZ_SEEK_SET ? SDL_IO_SEEK_SET
		: from == SZ_SEEK_CUR ? SDL_IO_SEEK_CUR : SDL_IO_SEEK_END;
	const Sint64 where = SDL_SeekIO(file, *position, whence);
	if (where < 0)
		return SZ_ERROR_READ;
	*position = where;
	return SZ_OK;
}

void R_CloseModel7z(model7z_t *archive)
{
	if (!archive)
		return;
	if (archive->names)
	{
		for (size_t i = 0; i < archive->index.NumFiles; ++i)
			SDL_free(archive->names[i]);
		free(archive->names);
	}
	R_Model7zFree(&archive->allocator.callbacks, archive->block_data);
	SzArEx_Free(&archive->index, &archive->allocator.callbacks);
	if (archive->file.io)
		SDL_CloseIO(archive->file.io);
	free(archive);
}

model7z_t *R_OpenModel7z(const char *path)
{
	model7z_t *archive = calloc(1, sizeof *archive);
	if (!archive)
		return NULL;
	archive->file.callbacks.Read = R_Model7zStreamRead;
	archive->file.callbacks.Seek = R_Model7zStreamSeek;
	archive->allocator.callbacks.Alloc = R_Model7zAllocate;
	archive->allocator.callbacks.Free = R_Model7zFree;
	archive->file.io = SDL_IOFromFile(path, "rb");
	archive->block = UINT32_MAX;
	SzArEx_Init(&archive->index);
	if (!archive->file.io)
		goto failed;

	archive->reader.realStream = &archive->file.callbacks;
	archive->reader.buf = archive->look_buffer;
	archive->reader.bufSize = sizeof archive->look_buffer;
	LookToRead2_CreateVTable(&archive->reader, 0);
	LookToRead2_INIT(&archive->reader);

	static bool crc_initialized;
	if (!crc_initialized)
	{
		CrcGenerateTable();
		crc_initialized = true;
	}

	ISzAllocPtr allocator = &archive->allocator.callbacks;
	if (SzArEx_Open(&archive->index, &archive->reader.vt, allocator, allocator) != SZ_OK
		|| archive->index.NumFiles > UINT16_MAX || !archive->index.NumFiles)
		goto failed;

	archive->names = calloc(archive->index.NumFiles, sizeof *archive->names);
	if (!archive->names)
		goto failed;
	for (size_t i = 0; i < archive->index.NumFiles; ++i)
	{
		UInt16 name[1024];
		if (SzArEx_IsDir(&archive->index, i))
			continue;
		const size_t units = SzArEx_GetFileNameUtf16(&archive->index, i, NULL);
		if (units <= 1 || units > sizeof name / sizeof *name)
			continue;
		SzArEx_GetFileNameUtf16(&archive->index, i, name);
		const char *encoding = SDL_BYTEORDER == SDL_LIL_ENDIAN ? "UTF-16LE" : "UTF-16BE";
		char *utf8 = SDL_iconv_string("UTF-8", encoding, (const char *)name, units * sizeof *name);
		for (char *c = utf8; c && *c; ++c)
			if (*c == '\\')
				*c = '/';
		archive->names[i] = utf8;
	}
	return archive;

failed:
	R_CloseModel7z(archive);
	return NULL;
}

size_t R_Model7zCount(const model7z_t *archive)
{
	return archive->index.NumFiles;
}

const char *R_Model7zName(const model7z_t *archive, size_t index)
{
	return index < archive->index.NumFiles ? archive->names[index] : NULL;
}

unsigned char *R_ReadModel7z(model7z_t *archive, size_t index, size_t limit, size_t *size)
{
	if (!R_Model7zName(archive, index) || SzArEx_GetFileSize(&archive->index, index) > limit)
		return NULL;

	size_t offset, bytes;
	ISzAllocPtr allocator = &archive->allocator.callbacks;
	if (SzArEx_Extract(&archive->index, &archive->reader.vt, (UInt32)index,
		&archive->block, &archive->block_data, &archive->block_size, &offset, &bytes,
		allocator, allocator) != SZ_OK)
	{
		R_Model7zFree(allocator, archive->block_data);
		archive->block_data = NULL;
		return NULL;
	}
	if (!bytes || bytes > limit || offset > archive->block_size || bytes > archive->block_size - offset)
		return NULL;

	unsigned char *data = malloc(bytes + 1);
	if (!data)
		return NULL;
	memcpy(data, archive->block_data + offset, bytes);
	data[bytes] = 0;
	*size = bytes;
	return data;
}

#endif
