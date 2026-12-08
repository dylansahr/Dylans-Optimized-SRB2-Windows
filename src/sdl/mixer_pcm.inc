// Decoded PCM stays available for peak estimation and layered music.
typedef struct
{
	MIX_Audio *audio;
	UINT8 *abuf;
	UINT32 alen;
	boolean zone_owned;
} sound_chunk_t;

static void I_FreePCMChunk(sound_chunk_t *sound)
{
	if (!sound)
		return;
	MIX_DestroyAudio(sound->audio);
	if (sound->zone_owned)
		Z_Free(sound->abuf);
	else
		free(sound->abuf);
	free(sound);
}

static sound_chunk_t *I_MakePCMChunk(UINT8 *bytes, UINT32 length, boolean zone_owned)
{
	MIX_Audio *audio = length ? MIX_LoadRawAudioNoCopy(NULL, bytes, length,
		&game_audio_format, false) : NULL;
	sound_chunk_t *sound = audio ? malloc(sizeof *sound) : NULL;
	if (sound)
	{
		*sound = (sound_chunk_t){audio, bytes, length, zone_owned};
		return sound;
	}
	MIX_DestroyAudio(audio);
	if (zone_owned)
		Z_Free(bytes);
	else
		free(bytes);
	return NULL;
}

static sound_chunk_t *I_DecodePCMChunk(SDL_IOStream *input, sfxloadfailure_t *failure)
{
	MIX_AudioDecoder *decoder = MIX_CreateAudioDecoder_IO(input, true, 0);
	if (!decoder)
		return NULL;

	UINT8 *data = NULL;
	size_t used = 0, capacity = 0;
	UINT8 buffer[8192];
	int count;
	while ((count = MIX_DecodeAudio(decoder, buffer, sizeof buffer, &game_audio_format)) > 0)
	{
		if ((size_t)count > UINT32_MAX - used)
		{
			if (failure)
				*failure = SFX_LOAD_TOO_LARGE;
			count = -1;
			break;
		}
		const size_t required = used + (size_t)count;
		if (required > capacity)
		{
			capacity = max(required, min((UINT64)UINT32_MAX, (UINT64)capacity * 2));
			void *grown = realloc(data, capacity);
			if (!grown)
			{
				if (failure)
					*failure = SFX_LOAD_NO_MEMORY;
				count = -1;
				break;
			}
			data = grown;
		}
		memcpy(data + used, buffer, (size_t)count);
		used = required;
	}
	MIX_DestroyAudioDecoder(decoder);
	if (count < 0 || !used)
	{
		if (failure && count == 0)
			*failure = SFX_LOAD_EMPTY;
		free(data);
		return NULL;
	}
	return I_MakePCMChunk(data, (UINT32)used, false);
}
