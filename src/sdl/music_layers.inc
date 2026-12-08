// Layered digital music for Lua add-ons. The mixer owns the sample clock.
#define MAX_MUSIC_LAYER_BANKS 4
#define MUSIC_LAYER_CHANNELS 2

typedef struct
{
	sound_chunk_t *tracks[MUSIC_LAYER_COUNT];
	lumpnum_t lumps[MUSIC_LAYER_COUNT];
	UINT32 offsets[MUSIC_LAYER_COUNT];
	UINT32 length, cursor;
	fixed_t from[MUSIC_LAYER_COUNT], target[MUSIC_LAYER_COUNT];
} music_layer_bank_t;

static SDL_Mutex *music_layer_lock;
static music_layer_bank_t music_layer_banks[MAX_MUSIC_LAYER_BANKS];
static INT32 music_layer_count;
static UINT32 music_layer_fade;
static fixed_t music_layer_volume;
static boolean music_layer_suspended;

static fixed_t I_MusicLayerGain(const music_layer_bank_t *bank, INT32 track, fixed_t fade)
{
	return bank->target[track] + FixedMul(bank->from[track] - bank->target[track], FRACUNIT - fade);
}

static void I_MixMusicLayers(float *out, int sample_count)
{
	const UINT32 fadeLength = SAMPLERATE / 7;
	const UINT32 frames = (UINT32)sample_count / MUSIC_LAYER_CHANNELS;
	const UINT32 overlap = SAMPLERATE / 200;
	INT32 b, t;
	UINT32 f;

	if (!music_layer_lock)
		return;
	SDL_LockMutex(music_layer_lock);
	if (music_layer_suspended || !music_layer_count)
	{
		SDL_UnlockMutex(music_layer_lock);
		return;
	}
	for (b = 0; b < music_layer_count; b++)
	{
		music_layer_bank_t *bank = &music_layer_banks[b];
		const INT16 *samples[MUSIC_LAYER_COUNT] = {NULL};
		boolean audible = false;

		for (t = 0; t < MUSIC_LAYER_COUNT; t++)
		{
			if (bank->target[t] || (bank->from[t] && music_layer_fade < fadeLength))
			{
				samples[t] = (const INT16 *)bank->tracks[t]->abuf
					+ MUSIC_LAYER_CHANNELS * bank->offsets[t];
				audible = true;
			}
		}
		if (!audible || !music_layer_volume)
		{
			bank->cursor += frames;
			if (bank->cursor >= bank->length)
				bank->cursor = overlap + (bank->cursor - bank->length) % (bank->length - overlap);
			continue;
		}
		for (f = 0; f < frames; f++)
		{
			const fixed_t fade = min(music_layer_fade + f, fadeLength) * FRACUNIT / fadeLength;
			const UINT32 cursor = bank->cursor;
			const INT32 seam = (INT32)cursor - (INT32)(bank->length - overlap);
			INT64 left = 0, right = 0;

			for (t = 0; t < MUSIC_LAYER_COUNT; t++)
			{
				INT32 l, r;
				fixed_t gain;
				if (!samples[t]) continue;
				gain = I_MusicLayerGain(bank, t, fade);
				l = samples[t][2 * cursor];
				r = samples[t][2 * cursor + 1];
				if (seam >= 0)
				{
					l += (samples[t][2 * seam] - l) * seam / (INT32)overlap;
					r += (samples[t][2 * seam + 1] - r) * seam / (INT32)overlap;
				}
				left += (INT64)l * gain;
				right += (INT64)r * gain;
			}
			const float scale = music_layer_volume / (FRACUNIT * (double)FRACUNIT * 32768.0);
			out[2 * f] += left * scale;
			out[2 * f + 1] += right * scale;
			if (++bank->cursor == bank->length)
				bank->cursor = overlap;
		}
	}
	music_layer_fade = min(fadeLength, music_layer_fade + frames);
	SDL_UnlockMutex(music_layer_lock);
}

static boolean I_StartMusicLayers(void)
{
	if (!game_mixer)
		return false;
	if (!music_layer_lock)
	{
		MIX_LockMixer(game_mixer);
		music_layer_suspended = true;
		music_layer_lock = SDL_CreateMutex();
		MIX_UnlockMixer(game_mixer);
	}
	return music_layer_lock != NULL;
}

static void I_UpdateMusicLayers(void)
{
	if (!music_layer_lock || !music_layer_count)
		return;
	SDL_LockMutex(music_layer_lock);
	music_layer_volume = S_DigMusicDisabled() ? 0 :
		(fixed_t)(cv_digmusicvolume.value * mix_headroom_gain / 100);
	music_layer_suspended = gamestate != GS_LEVEL || paused || S_MusicNotInFocus();
	SDL_UnlockMutex(music_layer_lock);
}

static void I_StopMusicLayers(boolean restarting)
{
	INT32 b, t;
	if (music_layer_lock)
	{
		MIX_LockMixer(game_mixer);
		SDL_DestroyMutex(music_layer_lock);
		music_layer_lock = NULL;
		MIX_UnlockMixer(game_mixer);
	}

	if (restarting)
		return;
	for (b = 0; b < music_layer_count; b++)
		for (t = 0; t < MUSIC_LAYER_COUNT; t++)
			I_FreePCMChunk(music_layer_banks[b].tracks[t]);
	memset(music_layer_banks, 0, sizeof music_layer_banks);
	music_layer_count = 0;
	music_layer_volume = 0;
	music_layer_fade = 0;
}

INT32 I_LoadMusicLayerBank(const char *const names[MUSIC_LAYER_COUNT], const UINT32 offsets[MUSIC_LAYER_COUNT])
{
	music_layer_bank_t bank = {0};
	INT32 b, t;

	if (!sound_started)
		return 0;
	for (t = 0; t < MUSIC_LAYER_COUNT; t++)
	{
		char lumpName[9];
		snprintf(lumpName, sizeof lumpName, "O_%.6s", names[t]);
		bank.lumps[t] = W_CheckNumForName(lumpName);
		bank.offsets[t] = offsets[t];
		if (bank.lumps[t] == LUMPERROR)
			return 0;
	}
	for (b = 0; b < music_layer_count; b++)
	{
		if (!memcmp(bank.lumps, music_layer_banks[b].lumps, sizeof bank.lumps)
			&& !memcmp(bank.offsets, music_layer_banks[b].offsets, sizeof bank.offsets))
			return I_StartMusicLayers() ? b + 1 : 0;
	}
	if (music_layer_count == MAX_MUSIC_LAYER_BANKS)
		return 0;
	bank.length = UINT32_MAX;
	for (t = 0; t < MUSIC_LAYER_COUNT; t++)
	{
		const size_t bytes = W_LumpLength(bank.lumps[t]);
		void *encoded;
		SDL_IOStream *rw;
		UINT32 frames;

		if (!bytes || bytes > 8 * 1024 * 1024)
			goto failed;
		encoded = Z_Malloc(bytes, PU_STATIC, NULL);
		if (W_ReadLumpHeader(bank.lumps[t], encoded, bytes, 0) != bytes)
		{
			Z_Free(encoded);
			goto failed;
		}
		rw = SDL_IOFromConstMem(encoded, (INT32)bytes);
		if (rw)
			bank.tracks[t] = I_DecodePCMChunk(rw, NULL);
		Z_Free(encoded);
		if (!bank.tracks[t])
			goto failed;
		frames = bank.tracks[t]->alen / (MUSIC_LAYER_CHANNELS * sizeof (INT16));
		if (frames > (UINT32)SAMPLERATE * 90 || frames <= bank.offsets[t] + SAMPLERATE / 100)
			goto failed;
		bank.length = min(bank.length, frames - bank.offsets[t]);
	}
	if (!I_StartMusicLayers())
		goto failed;
	SDL_LockMutex(music_layer_lock);
	music_layer_banks[music_layer_count++] = bank;
	SDL_UnlockMutex(music_layer_lock);
	return music_layer_count;

failed:
	for (t = 0; t < MUSIC_LAYER_COUNT; t++)
		if (bank.tracks[t])
			I_FreePCMChunk(bank.tracks[t]);
	return 0;
}

void I_SetMusicLayerGains(INT32 bank, const fixed_t gains[MUSIC_LAYER_COUNT])
{
	const UINT32 fadeLength = SAMPLERATE / 7;
	fixed_t fade;
	INT32 b, t;
	boolean changed = false;
	if (!music_layer_lock || !music_layer_count || bank < 0 || bank > music_layer_count)
		return;
	SDL_LockMutex(music_layer_lock);
	fade = music_layer_fade * FRACUNIT / fadeLength;
	for (b = 0; b < music_layer_count; b++)
	{
		music_layer_bank_t *layerBank = &music_layer_banks[b];
		for (t = 0; t < MUSIC_LAYER_COUNT; t++)
		{
			const fixed_t target = b + 1 == bank ? gains[t] : 0;
			if (layerBank->target[t] != target)
				changed = true;
		}
	}
	if (changed)
	{
		for (b = 0; b < music_layer_count; b++)
		{
			music_layer_bank_t *layerBank = &music_layer_banks[b];
			for (t = 0; t < MUSIC_LAYER_COUNT; t++)
			{
				layerBank->from[t] = I_MusicLayerGain(layerBank, t, fade);
				layerBank->target[t] = b + 1 == bank ? gains[t] : 0;
			}
		}
		music_layer_fade = 0;
	}
	SDL_UnlockMutex(music_layer_lock);
}

void I_ClearMusicLayers(void)
{
	INT32 b;
	if (!music_layer_count)
		return;
	if (music_layer_lock)
		SDL_LockMutex(music_layer_lock);
	for (b = 0; b < music_layer_count; b++)
	{
		music_layer_bank_t *bank = &music_layer_banks[b];
		bank->cursor = 0;
		memset(bank->from, 0, sizeof bank->from);
		memset(bank->target, 0, sizeof bank->target);
	}
	music_layer_fade = 0;
	if (music_layer_lock)
		SDL_UnlockMutex(music_layer_lock);
}
