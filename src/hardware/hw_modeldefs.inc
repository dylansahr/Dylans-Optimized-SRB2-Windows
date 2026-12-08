// Definitions use the same four fields on disk and in add-ons.
typedef struct
{
	char target[26];
	char filename[MODEL_PATH_SIZE];
	float scale, offset;
} modelmapping_t;

typedef struct
{
	char filename[MODEL_PATH_SIZE];
	float scale, offset;
	UINT16 wad;
} modelsource_t;

#define MODEL_MANIFEST_LIMIT (1024u * 1024u)

static boolean R_ModelExtension(const char *filename)
{
	const char *ext = strrchr(filename, '.');
	return ext && (!stricmp(ext, ".md2") || !stricmp(ext, ".md3")
		|| !stricmp(ext, ".md2s") || !stricmp(ext, ".md3s"));
}

static boolean R_ModelRelativePath(char *path)
{
	for (char *p = path; *p; p++)
	{
		if (*p == '\\')
			*p = '/';
		if ((unsigned char)*p < 32 || strchr(":*?\"<>|", *p))
			return false;
	}
	for (const char *part = path; ; )
	{
		const size_t len = strcspn(part, "/");
		if (!len || (len == 1 && part[0] == '.') || (len == 2 && part[0] == '.' && part[1] == '.')
			|| part[len - 1] == '.' || part[len - 1] == ' ')
			return false;
		if (!part[len])
			return true;
		part += len + 1;
	}
}

// A positive result is a valid mapping. Empty/comment lines return zero.
static int R_ParseModelMapping(const char *line, modelmapping_t *entry)
{
	int end = 0;
	if (!strncmp(line, "\xef\xbb\xbf", 3))
		line += 3;
	line += strspn(line, " \t\r\n");
	if (!*line || *line == '#' || *line == ';' || !strncmp(line, "//", 2))
		return 0;
	if (sscanf(line, "%25s %239s %f %f %n", entry->target, entry->filename,
		&entry->scale, &entry->offset, &end) != 4 || !end
		|| !isfinite(entry->scale) || !isfinite(entry->offset)
		|| !R_ModelRelativePath(entry->filename) || !R_ModelExtension(entry->filename))
		return -1;
	const char *tail = line + end;
	return !*tail || *tail == '#' || *tail == ';' || !strncmp(tail, "//", 2) ? 1 : -1;
}

static INT32 R_ModelTargetIndex(const char *target)
{
	const size_t prefix = sizeof PLAYERMODELPREFIX - 1;
	if (!strnicmp(target, PLAYERMODELPREFIX, prefix) && target[prefix])
		target += prefix;
	else if (strlen(target) == 4)
	{
		for (size_t i = 0; i < numsprites; i++)
			if (!stricmp(target, sprnames[i]))
				return (INT32)i;
	}
	for (INT32 i = 0; i < numskins; i++)
		if (!stricmp(target, skins[i]->name))
			return (INT32)numsprites + i;
	return -1;
}

static UINT8 *R_ReadModelDiskFile(const char *path, size_t limit, size_t *size)
{
	FILE *file = fopenfile(path, "rb");
	if (!file)
		return NULL;

	fseek(file, 0, SEEK_END);
	const long length = ftell(file);
	UINT8 *data = NULL;
	if (length > 0 && (unsigned long)length <= limit && fseek(file, 0, SEEK_SET) == 0)
	{
		data = malloc((size_t)length + 1);
		if (data && fread(data, 1, (size_t)length, file) != (size_t)length)
		{
			free(data);
			data = NULL;
		}
	}
	fclose(file);
	if (data)
	{
		*size = (size_t)length;
		data[*size] = 0;
	}
	return data;
}

static UINT8 *R_ReadModelLump(UINT16 wad, UINT16 lump, size_t limit, size_t *size)
{
	const lumpinfo_t *entry = &wadfiles[wad]->lumpinfo[lump];
	if (!entry->size || entry->size > limit || entry->disksize > limit
		|| (entry->compression != CM_NOCOMPRESSION && entry->compression != CM_DEFLATE)
		|| (wadfiles[wad]->type == RET_PK3 && (entry->position > wadfiles[wad]->filesize
			|| entry->disksize > wadfiles[wad]->filesize - entry->position
			|| (entry->compression == CM_NOCOMPRESSION && entry->size != entry->disksize))))
		return NULL;

	UINT8 *data = malloc(entry->size + 1);
	if (!data || W_ReadLumpHeaderPwad(wad, lump, data, entry->size, 0) != entry->size)
	{
		free(data);
		return NULL;
	}
	*size = entry->size;
	data[*size] = 0;
	return data;
}

static UINT16 R_FindModelLump(UINT16 wad, const char *name)
{
	UINT16 start = 0;
	while (start < wadfiles[wad]->numlumps)
	{
		const UINT16 lump = W_CheckNumForFullNamePK3(name, wad, start);
		if (lump == INT16_MAX || lump >= wadfiles[wad]->numlumps)
			break;
		if (!stricmp(wadfiles[wad]->lumpinfo[lump].fullname, name))
			return lump;
		start = lump + 1;
	}
	return INT16_MAX;
}

static boolean R_IsModelManifest(const char *path)
{
	const char *name = strrchr(path, '/');
	return !stricmp(name ? name + 1 : path, "models.dat");
}

typedef boolean (*model_file_exists_fn)(const void *pack, const char *path);

static boolean R_TryModelPath(char path[MODEL_PATH_SIZE], const char *manifest,
	size_t prefix, const char *folder, const char *name, model_file_exists_fn exists, const void *pack)
{
	if (prefix >= MODEL_PATH_SIZE)
		return false;
	const int length = snprintf(path, MODEL_PATH_SIZE, "%.*s%s%s", (int)prefix, manifest, folder, name);
	return length > 0 && length < MODEL_PATH_SIZE && R_ModelRelativePath(path) && exists(pack, path);
}

static boolean R_ResolveModelPath(char path[MODEL_PATH_SIZE], const char *name,
	const char *manifest, model_file_exists_fn exists, const void *pack)
{
	const char *separator = strrchr(manifest, '/');
	const size_t directory = separator ? (size_t)(separator + 1 - manifest) : 0;
	size_t prefix = directory;
	for (;;)
	{
		if ((strnicmp(name, "models/", 7) && R_TryModelPath(path, manifest, prefix, "models/", name, exists, pack))
			|| R_TryModelPath(path, manifest, prefix, "", name, exists, pack))
			return true;
		if (!prefix)
			break;
		--prefix;
		while (prefix && manifest[prefix - 1] != '/')
			--prefix;
	}

	// A per-model manifest may keep a path from the original pack after the
	// model and its manifest have been moved together into a smaller folder.
	const char *basename = strrchr(name, '/');
	return basename && R_TryModelPath(path, manifest, directory, "", basename + 1, exists, pack);
}

static boolean R_WadModelExists(const void *pack, const char *path)
{
	return R_FindModelLump(*(const UINT16 *)pack, path) != INT16_MAX;
}

static void R_LoadModelMappings(modelsource_t *sources, char *manifest, UINT16 wad, const char *path)
{
	for (char *line = manifest; line && *line; )
	{
		char *next = strchr(line, '\n');
		if (next)
			*next++ = '\0';
		modelmapping_t entry;
		if (R_ParseModelMapping(line, &entry) == 1)
		{
			const INT32 index = R_ModelTargetIndex(entry.target);
			if (index >= 0)
			{
				modelsource_t model = { .scale = entry.scale, .offset = entry.offset, .wad = wad };
				if (wad == UINT16_MAX)
					strlcpy(model.filename, entry.filename, sizeof model.filename);
				else if (!R_ResolveModelPath(model.filename, entry.filename, path, R_WadModelExists, &wad))
					model.filename[0] = '\0';
				if (model.filename[0])
					sources[index] = model;
			}
		}
		line = next;
	}
}

static boolean R_LoadPackManifest(modelsource_t *sources, UINT16 wad, UINT16 index)
{
	size_t size;
	UINT8 *contents = R_ReadModelLump(wad, index, MODEL_MANIFEST_LIMIT, &size);
	if (!contents)
		return false;

	const boolean valid = memchr(contents, 0, size) == NULL;
	if (valid)
		R_LoadModelMappings(sources, (char *)contents, wad, wadfiles[wad]->lumpinfo[index].fullname);
	free(contents);
	return valid;
}

static void R_LoadPackModels(modelsource_t *sources, UINT16 wad)
{
	const wadfile_t *pack = wadfiles[wad];
	const UINT16 root = R_FindModelLump(wad, "models.dat");
	boolean has_manifest = false;
	for (UINT16 i = 0; i < pack->numlumps; ++i)
	{
		const lumpinfo_t *file = &pack->lumpinfo[i];
		if (i != root && file->size && R_IsModelManifest(file->fullname))
			has_manifest |= R_LoadPackManifest(sources, wad, i);
	}
	// A pack-wide manifest may override a mapping in a model's folder.
	if (root != INT16_MAX)
		has_manifest |= R_LoadPackManifest(sources, wad, root);
	if (has_manifest)
		return;

	const UINT16 start = W_CheckNumForFolderStartPK3("models/", wad, 0);
	if (start == INT16_MAX)
		return;
	for (UINT16 i = start; i < wadfiles[wad]->numlumps; i++)
	{
		const lumpinfo_t *lump = &wadfiles[wad]->lumpinfo[i];
		if (lump->size && !strnicmp(lump->fullname, "models/", 7)
			&& strlen(lump->fullname) < MODEL_PATH_SIZE && R_ModelExtension(lump->fullname))
		{
			const INT32 index = R_ModelTargetIndex(lump->longname);
			if (index >= 0)
			{
				modelsource_t model = { .scale = 1.0f, .wad = wad };
				strlcpy(model.filename, lump->fullname, sizeof model.filename);
				if (R_ModelRelativePath(model.filename))
					sources[index] = model;
			}
		}
	}
}

static void R_ReleaseSoftwareModelImage(md2_t *model);
static void R_ApplyModelSource(md2_t *model, const modelsource_t *source)
{
	if (model->found && (model->wad != source->wad || !source->filename[0]
		|| strcmp(model->filename, source->filename)))
	{
		R_ReleaseSoftwareModelImage(model);
		md2_releaseTexture(model);
		if (model->blendgrpatch)
			Patch_Free(model->blendgrpatch);
		if (model->model)
			UnloadModel(model->model);
		*model = (md2_t){0};
	}
	model->found = source->filename[0] != '\0';
	model->scale = source->scale;
	model->offset = source->offset;
	model->wad = source->wad;
	strlcpy(model->filename, source->filename, sizeof model->filename);
}

static boolean model_definitions_initialized;

#ifdef HAVE_ARCHIVE_RENDER_PRECACHE
static void R_PrecacheModelAssets(md2_t *model,
	render_precache_state_t *geometry, render_precache_state_t *texture)
{
	const UINT16 wad = model->wad;
	*geometry = *texture = RENDER_ASSET_UNAVAILABLE;
	if (wad == UINT16_MAX || wad < mainwads || wadfiles[wad]->type != RET_PK3)
		return;
	const lumpnum_t archive = (lumpnum_t)wad << 16;
#if defined(HAVE_PNG) && !defined(NO_PNG_LUMPS)
	if (rendermode == render_soft ? !model->software_image : !model->grpatch)
		R_ShareModelPNG(model, false);
#endif
	const boolean needs_texture = rendermode == render_soft
		? !model->software_image : !model->grpatch && !model->notexturefile;
	if (!model->model && !model->error)
	{
		const UINT16 lump = R_FindModelLump(wad, model->filename);
		// Small animation banks can use a resident texture immediately.
		if (lump != INT16_MAX && (needs_texture || W_LumpLengthPwad(wad, lump) > 1024 * 1024))
			*geometry = W_PrecacheRenderAsset(archive | lump, false);
	}
	if (needs_texture)
	{
		const UINT16 lump = R_FindModelImageLump(wad, model->filename, ".png");
		if (lump != INT16_MAX)
			*texture = W_PrecacheRenderAsset(archive | lump, true);
	}
}

static void R_PrecachePlayerPackGraphic(UINT16 wad, const char *folder)
{
	UINT16 first = W_CheckNumForFolderStartPK3(folder, wad, 0);
	if (first == INT16_MAX)
		return;
	const UINT16 end = W_CheckNumForFolderEndPK3(folder, wad, first);
	UINT16 pick = INT16_MAX;
	size_t size = 0;
	for (UINT16 i = first; i < end; ++i)
	{
		const lumpinfo_t *entry = &wadfiles[wad]->lumpinfo[i];
		const char *ext = strrchr(entry->fullname, '.');
		if (entry->size > size && ext && !stricmp(ext, ".png"))
		{
			pick = i;
			size = entry->size;
		}
	}
	if (pick != INT16_MAX)
		W_PrecacheRenderAsset(((lumpnum_t)wad << 16) | pick, true);
}

static boolean R_PlayerModelPrecacheEnabled(void)
{
	return rendermode == render_soft ? cv_swmodels.value
		: VID_IsHardwareRenderer(rendermode) && cv_glmodels.value;
}

static boolean R_QueuePlayerModel(md2_t *model)
{
	if (!model->found || model->error)
		return false;

	render_precache_state_t geometry, texture;
	R_PrecacheModelAssets(model, &geometry, &texture);
	return geometry != RENDER_ASSET_UNAVAILABLE || texture != RENDER_ASSET_UNAVAILABLE;
}

void HWR_QueuePlayerModel(INT32 skinnum)
{
	if (R_PlayerModelPrecacheEnabled() && skinnum >= 0
		&& (size_t)skinnum < md2_numplayermodels && R_QueuePlayerModel(&md2_playermodels[skinnum]))
		W_RunRenderPrecache();
}
#endif

void HWR_InitModels(void)
{
	if (!model_definitions_initialized && numsprites && numskins)
		HWR_LoadModels();
}

void HWR_LoadModels(void)
{
	modelsource_t *sources = calloc(numsprites + numskins, sizeof *sources);
	if (!sources)
		return;

	if (numskins != (INT32)md2_numplayermodels)
	{
		const size_t old_count = md2_numplayermodels;
		md2_numplayermodels = (size_t)numskins;
		md2_playermodels = Z_Realloc(md2_playermodels, sizeof(md2_t) * md2_numplayermodels, PU_STATIC, NULL);
		for (size_t i = old_count; i < md2_numplayermodels; i++)
			md2_playermodels[i] = (md2_t){0};
	}

	for (UINT16 wad = 0; wad < numwadfiles; ++wad)
		if (wadfiles[wad]->type == RET_PK3 || wadfiles[wad]->type == RET_FOLDER)
			R_LoadPackModels(sources, wad);

	// Explicit choices in the player's models.dat take priority over bundled models.
	size_t size;
	UINT8 *config = R_ReadModelDiskFile(va("%s"PATHSEP"models.dat", srb2home), MODEL_MANIFEST_LIMIT, &size);
	if (!config && strcmp(srb2home, srb2path))
		config = R_ReadModelDiskFile(va("%s"PATHSEP"models.dat", srb2path), MODEL_MANIFEST_LIMIT, &size);
	if (config)
	{
		R_LoadModelMappings(sources, (char *)config, UINT16_MAX, NULL);
		free(config);
	}

	for (size_t i = 0; i < numsprites; i++)
		R_ApplyModelSource(&md2_models[i], &sources[i]);
	for (size_t i = 0; i < md2_numplayermodels; i++)
		R_ApplyModelSource(&md2_playermodels[i], &sources[numsprites + i]);
	free(sources);
	model_definitions_initialized = numsprites && numskins;
#ifdef HAVE_ARCHIVE_RENDER_PRECACHE
	if (R_PlayerModelPrecacheEnabled())
	{
		// Start the bounded CPU jobs now, so they can run during a map transition.
		for (size_t i = md2_numplayermodels; i-- > 0; )
		{
			md2_t *model = &md2_playermodels[i];
			if (!R_QueuePlayerModel(model))
				continue;
			R_PrecachePlayerPackGraphic(model->wad, "Graphics/");
			R_PrecachePlayerPackGraphic(model->wad, "Sprites/");
			W_RunRenderPrecache();
			break;
		}
	}
#endif
}

static UINT16 R_FindModelImageLump(UINT16 wad, const char *name, const char *extension)
{
	char path[MODEL_PATH_SIZE + 16];
	strlcpy(path, name, sizeof path);
	FIL_ForceExtension(path, extension);
	return R_FindModelLump(wad, path);
}

static UINT8 *R_ReadArchiveModelImage(UINT16 wad, const char *name, const char *extension, size_t *size)
{
	const UINT16 lump = R_FindModelImageLump(wad, name, extension);
	return lump == INT16_MAX ? NULL : R_ReadModelLump(wad, lump, MODEL_MAX_FILE_SIZE, size);
}
