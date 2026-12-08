// Import only assets referenced by the model definitions. The source pack stays intact.
#define MODEL_IMPORT_LIMIT 512
#define MODEL_PACK_BYTE_LIMIT (512u * 1024u * 1024u)

typedef struct
{
	const char *folder;
	wadfile_t *zip;
	model7z_t *sevenzip;
} modelpack_t;

typedef struct
{
	modelmapping_t mapping;
	char source[MODEL_PATH_SIZE];
	INT32 target_index;
	unsigned created_assets;
} modelimport_t;

static size_t R_PackFileCount(const modelpack_t *pack)
{
	return pack->zip ? pack->zip->numlumps : R_Model7zCount(pack->sevenzip);
}

static const char *R_PackFileName(const modelpack_t *pack, size_t index)
{
	return pack->zip ? pack->zip->lumpinfo[index].fullname : R_Model7zName(pack->sevenzip, index);
}

static size_t R_FindPackFile(const modelpack_t *pack, const char *path)
{
	const size_t count = R_PackFileCount(pack);
	for (size_t i = 0; i < count; ++i)
	{
		const char *name = R_PackFileName(pack, i);
		if (name && !stricmp(path, name))
			return i;
	}
	return SIZE_MAX;
}

static boolean R_ModelPackPath(const modelpack_t *pack, const char *name, char path[MAX_WADPATH])
{
	const int length = snprintf(path, MAX_WADPATH, "%s%s%s", pack->folder ? pack->folder : "",
		pack->folder ? "/" : "", name);
	return length >= 0 && length < MAX_WADPATH;
}

static boolean R_PackHasFile(const void *userdata, const char *name)
{
	const modelpack_t *pack = userdata;
	char path[MAX_WADPATH];
	if (!R_ModelPackPath(pack, name, path))
		return false;
	if (pack->folder)
	{
		SDL_PathInfo info;
		return SDL_GetPathInfo(path, &info) && info.type == SDL_PATHTYPE_FILE;
	}
	return R_FindPackFile(pack, path) != SIZE_MAX;
}

static UINT8 *R_ReadPackFile(const modelpack_t *pack, const char *name, size_t limit, size_t *size)
{
	char path[MAX_WADPATH];
	if (!R_ModelPackPath(pack, name, path))
		return NULL;
	if (pack->folder)
	{
		SDL_IOStream *stream = SDL_IOFromFile(path, "rb");
		if (!stream)
			return NULL;
		const Sint64 file_size = SDL_GetIOSize(stream);
		UINT8 *data = NULL;
		if (file_size > 0 && (Uint64)file_size <= limit)
		{
			data = malloc((size_t)file_size + 1);
			if (data && SDL_ReadIO(stream, data, (size_t)file_size) != (size_t)file_size)
			{
				free(data);
				data = NULL;
			}
		}
		SDL_CloseIO(stream);
		if (data)
		{
			*size = (size_t)file_size;
			data[*size] = 0;
		}
		return data;
	}

	const size_t index = R_FindPackFile(pack, path);
	if (index == SIZE_MAX)
		return NULL;
	if (pack->sevenzip)
		return R_ReadModel7z(pack->sevenzip, index, limit, size);

	const lumpinfo_t *entry = &pack->zip->lumpinfo[index];
	if (!entry->size || entry->size > limit || entry->disksize > limit)
		return NULL;
	UINT8 *data = malloc(entry->size + 1);
	if (!data || W_ReadLocalZipLump(pack->zip, (UINT16)index, data) != entry->size)
	{
		free(data);
		return NULL;
	}
	*size = entry->size;
	data[*size] = 0;
	return data;
}

static boolean R_ImplicitImportMapping(modelimport_t *entry, const char *path)
{
	if (strlen(path) >= MODEL_PATH_SIZE || !R_ModelExtension(path))
		return false;
	const char *slash = strrchr(path, '/');
	const char *name = slash ? slash + 1 : path;
	const size_t length = (size_t)(strrchr(name, '.') - name);
	modelmapping_t *mapping = &entry->mapping;
	if (!length || length >= sizeof mapping->target)
		return false;
	memcpy(mapping->target, name, length);
	mapping->target[length] = '\0';
	entry->target_index = R_ModelTargetIndex(mapping->target);
	if (entry->target_index < 0 || strpbrk(mapping->target, " \t\r\n"))
		return false;
	strlcpy(entry->source, path, sizeof entry->source);
	const char *destination = !strnicmp(path, "models/", 7) ? path + 7 : path;
	strlcpy(mapping->filename, strchr(destination, ' ') ? name : destination, sizeof mapping->filename);
	mapping->scale = 1.0f;
	mapping->offset = 0.0f;
	return R_ModelRelativePath(entry->source) && R_ModelRelativePath(mapping->filename);
}

static boolean R_AddImportManifest(const modelpack_t *pack, const char *path,
	modelimport_t *entries, size_t *count, size_t *missing)
{
	size_t size;
	UINT8 *manifest = R_ReadPackFile(pack, path, MODEL_MANIFEST_LIMIT, &size);
	if (!manifest)
		return false;

	boolean valid = memchr(manifest, 0, size) == NULL;
	for (char *line = (char *)manifest; valid && line && *line; )
	{
		char *next = strchr(line, '\n');
		if (next)
			*next++ = '\0';
		modelimport_t entry = {0};
		modelmapping_t *mapping = &entry.mapping;
		const int status = R_ParseModelMapping(line, mapping);
		if (status < 0)
			valid = false;
		else if (status > 0)
		{
			if (!R_ResolveModelPath(entry.source, mapping->filename, path, R_PackHasFile, pack))
				++*missing;
			else if (*count == MODEL_IMPORT_LIMIT)
				valid = false;
			else
			{
				if (!strnicmp(mapping->filename, "models/", 7))
					memmove(mapping->filename, mapping->filename + 7, strlen(mapping->filename + 7) + 1);
				entry.target_index = R_ModelTargetIndex(mapping->target);
				entries[(*count)++] = entry;
			}
		}
		line = next;
	}
	free(manifest);
	return valid;
}

typedef struct
{
	const modelpack_t *pack;
	modelimport_t *entries;
	size_t *count, *missing;
	boolean has_manifest;
	char root_manifest[sizeof "models.dat"];
} modelfolderscan_t;

typedef struct
{
	modelfolderscan_t *scan;
	const char *relative;
	unsigned depth;
} modelfolder_t;

static SDL_EnumerationResult SDLCALL R_CollectFolderModelFile(void *userdata,
	const char *dirname, const char *name)
{
	const modelfolder_t *folder = userdata;
	modelfolderscan_t *scan = folder->scan;
	char relative[MODEL_PATH_SIZE], path[MAX_WADPATH];
	SDL_PathInfo info;
	(void)dirname;

	const int length = snprintf(relative, sizeof relative, "%s%s%s", folder->relative,
		*folder->relative ? "/" : "", name);
	if (length < 0 || length >= (int)sizeof relative || !R_ModelRelativePath(relative)
		|| !R_ModelPackPath(scan->pack, relative, path) || !SDL_GetPathInfo(path, &info))
		return SDL_ENUM_CONTINUE;

	if (info.type == SDL_PATHTYPE_DIRECTORY)
	{
		// SDL follows directory links, so bound recursion if a selected tree has a cycle.
		if (folder->depth == 32)
			return SDL_ENUM_CONTINUE;
		modelfolder_t child = {scan, relative, folder->depth + 1};
		return SDL_EnumerateDirectory(path, R_CollectFolderModelFile, &child)
			? SDL_ENUM_CONTINUE : SDL_ENUM_FAILURE;
	}
	if (info.type != SDL_PATHTYPE_FILE)
		return SDL_ENUM_CONTINUE;

	if (R_IsModelManifest(relative))
	{
		// Explicit mappings take precedence over any filenames seen earlier in the walk.
		if (!scan->has_manifest)
		{
			*scan->count = 0;
			scan->has_manifest = true;
		}
		if (!*folder->relative)
			strlcpy(scan->root_manifest, name, sizeof scan->root_manifest);
		else if (!R_AddImportManifest(scan->pack, relative, scan->entries, scan->count, scan->missing))
			return SDL_ENUM_FAILURE;
	}
	else if (!scan->has_manifest && *scan->count < MODEL_IMPORT_LIMIT
		&& R_ImplicitImportMapping(&scan->entries[*scan->count], relative))
		++*scan->count;

	return SDL_ENUM_CONTINUE;
}

static boolean R_CollectImportMappings(const modelpack_t *pack, modelimport_t *entries,
	size_t *count, size_t *missing)
{
	if (pack->folder)
	{
		modelfolderscan_t scan = {pack, entries, count, missing, false, {0}};
		modelfolder_t folder = {&scan, "", 0};
		if (!SDL_EnumerateDirectory(pack->folder, R_CollectFolderModelFile, &folder))
			return false;
		return !*scan.root_manifest || R_AddImportManifest(pack, scan.root_manifest, entries, count, missing);
	}

	const size_t files = R_PackFileCount(pack);
	boolean has_manifest = false;
	const char *root = NULL;
	for (size_t i = 0; i < files; ++i)
	{
		const char *path = R_PackFileName(pack, i);
		if (!path || !R_IsModelManifest(path))
			continue;
		if (!stricmp(path, "models.dat"))
			root = path;
		else
		{
			has_manifest = true;
			if (!R_AddImportManifest(pack, path, entries, count, missing))
				return false;
		}
	}
	if (root)
		return R_AddImportManifest(pack, root, entries, count, missing);
	if (!has_manifest)
	{
		for (size_t i = 0; i < files && *count < MODEL_IMPORT_LIMIT; ++i)
		{
			const char *path = R_PackFileName(pack, i);
			if (path && R_ImplicitImportMapping(&entries[*count], path) && R_PackHasFile(pack, path))
				++*count;
		}
	}
	return true;
}


static boolean R_WriteNewModelAsset(const char *path, const void *data, size_t bytes)
{
	SDL_IOStream *file = SDL_IOFromFile(path, "wbx");
	if (!file)
		return false;
	const boolean written = SDL_WriteIO(file, data, bytes) == bytes;
	if (SDL_CloseIO(file) && written)
		return true;
	SDL_RemovePath(path);
	return false;
}

// The first asset is the mesh. The others share the mesh filename stem.
#define MODEL_ASSET_COUNT 5
static const char *const model_image_extensions[MODEL_ASSET_COUNT - 1] = {
	".png", ".pcx", "_blend.png", "_blend.pcx"
};

typedef struct
{
	UINT8 *data;
	size_t size;
} modelimportasset_t;

static void R_ImportAssetPath(char path[MAX_WADPATH + 16], const char *models,
	const char *filename, size_t asset)
{
	snprintf(path, MAX_WADPATH + 16, "%s/%.*s", models, MODEL_PATH_SIZE - 1, filename);
	if (asset)
		FIL_ForceExtension(path, model_image_extensions[asset - 1]);
}

static boolean R_ModelAssetMatches(const char *path, const modelimportasset_t *asset, const SDL_PathInfo *info)
{
	if (!asset->data || info->type != SDL_PATHTYPE_FILE || info->size != asset->size)
		return false;
	SDL_IOStream *file = SDL_IOFromFile(path, "rb");
	if (!file)
		return false;

	UINT8 buffer[8192];
	boolean same = true;
	for (size_t pos = 0; pos < asset->size; )
	{
		const size_t bytes = min(sizeof buffer, asset->size - pos);
		if (SDL_ReadIO(file, buffer, bytes) != bytes || memcmp(buffer, asset->data + pos, bytes))
		{
			same = false;
			break;
		}
		pos += bytes;
	}
	SDL_CloseIO(file);
	return same;
}

typedef enum
{
	MODEL_DESTINATION_FREE,
	MODEL_DESTINATION_IDENTICAL,
	MODEL_DESTINATION_OCCUPIED
} modeldestination_t;

static modeldestination_t R_CheckImportDestination(const char *models, const char *filename,
	const modelimportasset_t *assets)
{
	char path[MAX_WADPATH + 16];
	boolean existing = false, missing = false;
	for (size_t i = 0; i < MODEL_ASSET_COUNT; ++i)
	{
		SDL_PathInfo info;
		R_ImportAssetPath(path, models, filename, i);
		if (SDL_GetPathInfo(path, &info))
		{
			if (!R_ModelAssetMatches(path, &assets[i], &info))
				return MODEL_DESTINATION_OCCUPIED;
			existing = true;
		}
		else if (assets[i].data)
			missing = true;
	}

	if (existing)
		return missing ? MODEL_DESTINATION_OCCUPIED : MODEL_DESTINATION_IDENTICAL;

	// A different mesh format can also use the same texture basename.
	static const char *const mesh_extensions[] = {".md2", ".md3", ".md2s", ".md3s"};
	const char *extension = strrchr(filename, '.');
	for (size_t i = 0; i < sizeof mesh_extensions / sizeof mesh_extensions[0]; ++i)
	{
		if (!stricmp(extension, mesh_extensions[i]))
			continue;
		R_ImportAssetPath(path, models, filename, 0);
		FIL_ForceExtension(path, mesh_extensions[i]);
		if (SDL_GetPathInfo(path, NULL))
			return MODEL_DESTINATION_OCCUPIED;
	}

	return MODEL_DESTINATION_FREE;
}

static boolean R_InstallModelAssets(modelimport_t *entry, const char *models, const modelimportasset_t *assets)
{
	const char *requested = entry->mapping.filename;
	const char *extension = strrchr(requested, '.');
	const int stem = (int)(extension - requested);
	char filename[MODEL_PATH_SIZE], path[MAX_WADPATH + 16];
	strlcpy(filename, requested, sizeof filename);
	for (unsigned version = 2; ; ++version)
	{
		const modeldestination_t destination = R_CheckImportDestination(models, filename, assets);
		if (destination != MODEL_DESTINATION_OCCUPIED)
		{
			strlcpy(entry->mapping.filename, filename, sizeof entry->mapping.filename);
			if (destination == MODEL_DESTINATION_IDENTICAL)
				return true;
			break;
		}

		// Keep conflicting assets separate while retaining the pack's folder structure.
		const int length = snprintf(filename, sizeof filename, "%.*s-%u%s", stem, requested, version, extension);
		if (length < 0 || length >= (int)sizeof filename)
			return false;
	}

	R_ImportAssetPath(path, models, filename, 0);
	*strrchr(path, '/') = '\0';
	if (!SDL_CreateDirectory(path))
		return false;
	for (size_t i = 0; i < MODEL_ASSET_COUNT; ++i)
	{
		if (!assets[i].data)
			continue;
		R_ImportAssetPath(path, models, filename, i);
		if (!R_WriteNewModelAsset(path, assets[i].data, assets[i].size))
			return false;
		entry->created_assets |= 1u << i;
	}
	return true;
}

static boolean R_CopyImportModel(const modelpack_t *pack, modelimport_t *entry,
	const char *models, size_t *total)
{
	modelimportasset_t assets[MODEL_ASSET_COUNT] = {{0}};
	assets[0].data = R_ReadPackFile(pack, entry->source, MODEL_MAX_FILE_SIZE, &assets[0].size);
	if (!assets[0].data)
		return false;

	const UINT8 *data = assets[0].data;
	const boolean md3 = !strnicmp(strrchr(entry->source, '.'), ".md3", 4);
	const boolean recognized = assets[0].size >= 8 && !memcmp(data, md3 ? "IDP3" : "IDP2", 4)
		&& data[4] == (md3 ? 15 : 8) && !data[5] && !data[6] && !data[7];
	model_t *checked = recognized && assets[0].size <= MODEL_PACK_BYTE_LIMIT - *total
		? LoadModelFromBuffer(entry->source, data, assets[0].size, PU_STATIC) : NULL;
	if (!checked)
	{
		free(assets[0].data);
		return false;
	}
	UnloadModel(checked);

	size_t bytes = assets[0].size;
	for (size_t i = 1; i < MODEL_ASSET_COUNT; ++i)
	{
		char name[MODEL_PATH_SIZE + 16];
		strlcpy(name, entry->source, sizeof name);
		FIL_ForceExtension(name, model_image_extensions[i - 1]);
		assets[i].data = R_ReadPackFile(pack, name, MODEL_MAX_FILE_SIZE, &assets[i].size);
		bytes += assets[i].size;
	}
	const boolean saved = bytes <= MODEL_PACK_BYTE_LIMIT - *total && R_InstallModelAssets(entry, models, assets);
	for (size_t i = 0; i < MODEL_ASSET_COUNT; ++i)
		free(assets[i].data);
	if (saved)
		*total += bytes;
	return saved;
}

static boolean R_ReplacedModelMapping(const char *line, const modelimport_t *entries, size_t count)
{
	modelmapping_t old;
	if (R_ParseModelMapping(line, &old) != 1)
		return false;
	const INT32 index = R_ModelTargetIndex(old.target);
	for (size_t i = 0; i < count; ++i)
		if (!stricmp(old.target, entries[i].mapping.target) || (index >= 0 && index == entries[i].target_index))
			return true;
	return false;
}

static boolean R_CommitImportedMappings(const modelimport_t *entries, size_t count)
{
	char config[MAX_WADPATH], stage[MAX_WADPATH];
	snprintf(config, sizeof config, "%s/models.dat", srb2home);
	size_t old_size = 0;
	char *old = (char *)R_ReadModelDiskFile(config, MODEL_MANIFEST_LIMIT, &old_size);
	if (!old)
	{
		SDL_PathInfo info;
		if (SDL_GetPathInfo(config, &info) && (info.type != SDL_PATHTYPE_FILE || info.size))
			return false;
		char shared[MAX_WADPATH];
		snprintf(shared, sizeof shared, "%s/models.dat", srb2path);
		old = (char *)R_ReadModelDiskFile(shared, MODEL_MANIFEST_LIMIT, &old_size);
		if (!old && SDL_GetPathInfo(shared, &info) && (info.type != SDL_PATHTYPE_FILE || info.size))
			return false;
	}

	const size_t capacity = old_size + count * (MODEL_PATH_SIZE + 96) + 3;
	char *combined = malloc(capacity);
	if (!combined)
	{
		free(old);
		return false;
	}
	const char *first_break = old ? strchr(old, '\n') : NULL;
	const char *newline = first_break && first_break > old && first_break[-1] == '\r' ? "\r\n" : "\n";
	const size_t bom = old_size >= 3 && !memcmp(old, "\xef\xbb\xbf", 3) ? 3 : 0;
	size_t length = bom;
	if (bom)
		memcpy(combined, old, bom);

	boolean ok = true;
	for (size_t i = 0; i < count; ++i)
	{
		const modelmapping_t *mapping = &entries[i].mapping;
		const int row = snprintf(combined + length, capacity - length, "%s %s %.9g %.9g%s",
			mapping->target, mapping->filename, mapping->scale, mapping->offset, newline);
		if (row < 0 || (size_t)row >= capacity - length)
		{
			ok = false;
			break;
		}
		length += row;
	}

	if (ok && old && old_size > bom)
	{
		// Leave existing comments and unrelated mappings byte-for-byte intact.
		for (char *line = old + bom; line < old + old_size; )
		{
			char *end = memchr(line, '\n', (size_t)(old + old_size - line));
			char *next = end ? end + 1 : old + old_size;
			if (end)
				*end = '\0';
			const boolean replaced = R_ReplacedModelMapping(line, entries, count);
			if (end)
				*end = '\n';
			if (!replaced)
			{
				memcpy(combined + length, line, (size_t)(next - line));
				length += (size_t)(next - line);
			}
			line = next;
		}
	}

	snprintf(stage, sizeof stage, "%s/.models-%016llx.tmp", srb2home, (unsigned long long)SDL_GetTicksNS());
	ok = ok && length <= MODEL_MANIFEST_LIMIT && R_WriteNewModelAsset(stage, combined, length);
	if (ok && !SDL_RenamePath(stage, config))
	{
		SDL_RemovePath(stage);
		ok = false;
	}
	free(combined);
	free(old);
	return ok;
}

static void R_RemoveImportedAssets(const char *models, const modelimport_t *entries, size_t count)
{
	char path[MAX_WADPATH + 16];
	for (size_t i = 0; i < count; ++i)
		for (size_t asset = 0; asset < MODEL_ASSET_COUNT; ++asset)
			if (entries[i].created_assets & (1u << asset))
			{
				R_ImportAssetPath(path, models, entries[i].mapping.filename, asset);
				SDL_RemovePath(path);
			}
}


size_t HWR_ImportModelPack(const char *path, size_t *missing, const char **error)
{
	SDL_PathInfo info;
	modelpack_t pack = {0};
	wadfile_t zip;
	*missing = 0;
	*error = "Could not open that model pack.";
	if (!SDL_GetPathInfo(path, &info))
		return 0;
	if (info.type == SDL_PATHTYPE_DIRECTORY)
		pack.folder = path;
	else if (info.type == SDL_PATHTYPE_FILE)
	{
		const char *ext = strrchr(path, '.');
		if (ext && !stricmp(ext, ".7z"))
			pack.sevenzip = R_OpenModel7z(path);
		else if (W_OpenLocalZip(path, &zip))
			pack.zip = &zip;
		if (!pack.sevenzip && !pack.zip)
			return 0;
	}
	else
		return 0;

	modelimport_t *entries = calloc(MODEL_IMPORT_LIMIT, sizeof *entries);
	size_t count = 0, attempted = 0, total = 0, installed = 0;
	char models[MAX_WADPATH - MODEL_PATH_SIZE];

	if (!entries || !R_CollectImportMappings(&pack, entries, &count, missing))
	{
		*error = "The pack has an invalid models.dat.";
		goto done;
	}
	if (!count)
	{
		*error = *missing ? "The pack did not contain any of the models listed."
			: "Choose a pack with models.dat or models\nnamed after a loaded sprite or skin.";
		goto done;
	}

	const int length = snprintf(models, sizeof models, "%s/models", srb2home);
	*error = "Could not create the model install folder.";
	if (length < 0 || length >= (int)sizeof models || !SDL_CreateDirectory(models))
		goto done;

	for (size_t i = 0; i < count; i++)
	{
		attempted++;
		if (!R_CopyImportModel(&pack, &entries[i], models, &total))
		{
			CONS_Printf("Could not import model %s from %s.\n", entries[i].mapping.target, entries[i].source);
			*error = "Could not read or install a model file.\nCheck the console for its name.";
			goto rollback;
		}
	}
	if (!R_CommitImportedMappings(entries, count))
	{
		*error = "Could not update models.dat.";
		goto rollback;
	}
	installed = count;
	HWR_ReloadModels();
	goto done;

rollback:
	R_RemoveImportedAssets(models, entries, attempted);
done:
	free(entries);
	if (pack.zip)
		W_CloseLocalZip(pack.zip);
	R_CloseModel7z(pack.sevenzip);
	return installed;
}
