// Workers own copied archive coordinates and heap buffers. Only the game thread
// publishes patches, model definitions, or textures to the renderer.
#define RENDER_PRECACHE_SLOTS 4
#define RENDER_PRECACHE_WORKERS 2
#define RENDER_PRECACHE_MODEL_LIMIT (64u * 1024u * 1024u)
#define RENDER_PRECACHE_PNG_LIMIT (16u * 1024u * 1024u)
#define RENDER_PRECACHE_MIN_SIZE (512u * 1024u)

typedef enum
{
	ASSET_EMPTY, ASSET_WAITING, ASSET_LOADING, ASSET_READY, ASSET_FAILED
} render_asset_state_t;

typedef struct
{
	render_asset_state_t state;
	lumpnum_t lump;
	boolean png;
	char path[MAX_WADPATH];
	unsigned long position, stored_size;
	size_t size;
	compmethod compression;
	UINT32 order;
	precise_t elapsed;
	UINT8 *bytes;
	decoded_png_t image;
} render_asset_t;

static I_mutex render_assets_mutex;
static render_asset_t render_assets[RENDER_PRECACHE_SLOTS];
static UINT32 render_asset_order;
static unsigned render_asset_waiting;
static unsigned render_asset_workers;
static boolean render_asset_used;

static void W_ClearRenderAsset(render_asset_t *asset)
{
	free(asset->bytes);
	free(asset->image.rows);
	*asset = (render_asset_t){0};
}

static UINT8 *W_ReadRenderAsset(const render_asset_t *asset)
{
	FILE *file = fopenfile(asset->path, "rb");
	if (!file)
		return NULL;
	UINT8 *data = malloc(asset->stored_size);
	const boolean read = data && fseek(file, (long)asset->position, SEEK_SET) == 0
		&& fread(data, 1, asset->stored_size, file) == asset->stored_size;
	fclose(file);
	if (!read)
	{
		free(data);
		return NULL;
	}
	if (asset->compression == CM_NOCOMPRESSION)
		return data;

	UINT8 *expanded = malloc(asset->size);
	if (expanded)
	{
		z_stream stream = {0};
		stream.next_in = data;
		stream.avail_in = (uInt)asset->stored_size;
		stream.next_out = expanded;
		stream.avail_out = (uInt)asset->size;
		int status = inflateInit2(&stream, -15);
		if (status == Z_OK)
		{
			status = inflate(&stream, Z_FINISH);
			inflateEnd(&stream);
		}
		if (status != Z_STREAM_END || stream.total_out != asset->size)
		{
			free(expanded);
			expanded = NULL;
		}
	}
	free(data);
	return expanded;
}

static void W_RenderAssetWorker(void *userdata)
{
	render_asset_t *asset = userdata;
	const precise_t started = I_GetPreciseTime();
	UINT8 *bytes = I_thread_is_stopped() ? NULL : W_ReadRenderAsset(asset);
	decoded_png_t image = {0};
	if (bytes && asset->png)
	{
		if (!I_thread_is_stopped())
			Picture_DecodeTrueColorPNG(bytes, asset->size, &image);
		free(bytes);
		bytes = NULL;
	}
	I_lock_mutex(&render_assets_mutex);
	asset->bytes = bytes;
	asset->image = image;
	asset->state = bytes || image.rows ? ASSET_READY : ASSET_FAILED;
	asset->elapsed = I_GetPreciseTime() - started;
	--render_asset_workers;
	I_unlock_mutex(render_assets_mutex);
}

void W_RunRenderPrecache(void)
{
	if (!render_asset_waiting || rendermode == render_none || I_thread_is_stopped())
		return;
	I_lock_mutex(&render_assets_mutex);
	for (size_t i = 0; i < RENDER_PRECACHE_SLOTS && render_asset_workers < RENDER_PRECACHE_WORKERS; ++i)
	{
		render_asset_t *asset = &render_assets[i];
		if (asset->state != ASSET_WAITING)
			continue;
		asset->state = ASSET_LOADING;
		--render_asset_waiting;
		++render_asset_workers;
		I_spawn_thread("add-on asset", W_RenderAssetWorker, asset);
	}
	I_unlock_mutex(render_assets_mutex);
}

static render_asset_t *W_FindRenderAsset(lumpnum_t lump, boolean png)
{
	for (size_t i = 0; i < RENDER_PRECACHE_SLOTS; ++i)
		if (render_assets[i].state != ASSET_EMPTY && render_assets[i].lump == lump
			&& render_assets[i].png == png)
			return &render_assets[i];
	return NULL;
}

void W_BeginRenderPrecacheFrame(void)
{
	render_asset_used = false;
}

render_precache_state_t W_PrecacheRenderAsset(lumpnum_t lump, boolean png)
{
	const UINT16 wad = WADFILENUM(lump), num = LUMPNUM(lump);
	if (rendermode == render_none || I_thread_is_stopped()
		|| wad < mainwads || !TestValidLump(wad, num) || wadfiles[wad]->type != RET_PK3)
		return RENDER_ASSET_UNAVAILABLE;
	const wadfile_t *archive = wadfiles[wad];
	const lumpinfo_t *info = &archive->lumpinfo[num];
	const size_t limit = png ? RENDER_PRECACHE_PNG_LIMIT : RENDER_PRECACHE_MODEL_LIMIT;
	const char *extension = png && info->fullname ? strrchr(info->fullname, '.') : NULL;
	if (info->size < RENDER_PRECACHE_MIN_SIZE || info->size > limit
		|| (png && (!extension || stricmp(extension, ".png")))
		|| !info->disksize || info->disksize > limit || info->position > LONG_MAX
		|| info->position > archive->filesize || info->disksize > archive->filesize - info->position
		|| (info->compression != CM_DEFLATE && (info->compression != CM_NOCOMPRESSION
			|| info->size != info->disksize)) || strlen(archive->filename) >= MAX_WADPATH)
		return RENDER_ASSET_UNAVAILABLE;

	render_precache_state_t state = RENDER_ASSET_UNAVAILABLE;
	I_lock_mutex(&render_assets_mutex);
	render_asset_t *asset = W_FindRenderAsset(lump, png);
	if (asset)
	{
		if (asset->state == ASSET_READY && !render_asset_used)
			state = RENDER_ASSET_READY;
		else if (asset->state != ASSET_FAILED)
			state = RENDER_ASSET_PENDING;
	}
	else
	{
		render_asset_t *oldest = NULL;
		for (size_t i = 0; i < RENDER_PRECACHE_SLOTS; ++i)
		{
			render_asset_t *candidate = &render_assets[i];
			if (candidate->state == ASSET_EMPTY)
			{
				oldest = candidate;
				break;
			}
			if ((candidate->state == ASSET_READY || candidate->state == ASSET_FAILED)
				&& (!oldest || candidate->order < oldest->order))
				oldest = candidate;
		}
		if (oldest)
		{
			W_ClearRenderAsset(oldest);
			*oldest = (render_asset_t){.state = ASSET_WAITING, .lump = lump, .png = png,
				.position = info->position, .stored_size = info->disksize, .size = info->size,
				.compression = info->compression, .order = ++render_asset_order};
			strlcpy(oldest->path, archive->filename, sizeof oldest->path);
			++render_asset_waiting;
			state = RENDER_ASSET_PENDING;
		}
	}
	I_unlock_mutex(render_assets_mutex);
	return state;
}

static boolean W_RenderPNGIsPending(lumpnum_t lump)
{
	boolean pending = false;
	I_lock_mutex(&render_assets_mutex);
	const render_asset_t *asset = W_FindRenderAsset(lump, true);
	if (asset)
		pending = asset->state == ASSET_LOADING || asset->state == ASSET_WAITING
			|| (asset->state == ASSET_READY && render_asset_used);
	I_unlock_mutex(render_assets_mutex);
	return pending;
}

static void W_LogRenderPrecache(const render_asset_t *asset)
{
	if (getenv("SRB2_VK_TEXTURE_PROFILE"))
		I_OutputMsg("Background %s prepared %s in %.1f ms.\n",
			asset->png ? "PNG" : "model data", wadfiles[WADFILENUM(asset->lump)]->lumpinfo[LUMPNUM(asset->lump)].fullname,
			asset->elapsed * (1000.0 / I_GetPrecisePrecision()));
}

boolean W_TakePrecachedPNG(lumpnum_t lump, decoded_png_t *image)
{
	if (!render_asset_order)
		return false;
	boolean found = false;
	I_lock_mutex(&render_assets_mutex);
	render_asset_t *asset = W_FindRenderAsset(lump, true);
	if (asset && asset->state == ASSET_READY)
	{
		W_LogRenderPrecache(asset);
		*image = asset->image;
		asset->image.rows = NULL;
		W_ClearRenderAsset(asset);
		render_asset_used = true;
		found = true;
	}
	I_unlock_mutex(render_assets_mutex);
	return found;
}

UINT8 *W_TakePrecachedModel(lumpnum_t lump, size_t *size)
{
	if (!render_asset_order)
		return NULL;
	UINT8 *bytes = NULL;
	I_lock_mutex(&render_assets_mutex);
	render_asset_t *asset = W_FindRenderAsset(lump, false);
	if (asset && asset->state == ASSET_READY)
	{
		W_LogRenderPrecache(asset);
		*size = asset->size;
		bytes = asset->bytes;
		asset->bytes = NULL;
		W_ClearRenderAsset(asset);
		render_asset_used = true;
	}
	I_unlock_mutex(render_assets_mutex);
	return bytes;
}

static void W_StopRenderPrecache(void)
{
	if (!render_asset_order)
		return;
	// I_stop_threads normally joined these already. A partial shutdown can
	// still have a worker, so leave its independent buffer owned by that job.
	I_lock_mutex(&render_assets_mutex);
	for (size_t i = 0; i < RENDER_PRECACHE_SLOTS; ++i)
		if (render_assets[i].state != ASSET_LOADING)
			W_ClearRenderAsset(&render_assets[i]);
	I_unlock_mutex(render_assets_mutex);
}
