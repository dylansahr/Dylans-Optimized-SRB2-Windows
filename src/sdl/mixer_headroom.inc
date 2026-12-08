
#define AUDIO_GAIN_ONE 65536u
static UINT32 mix_headroom_gain = AUDIO_GAIN_ONE;
typedef struct
{
	sound_chunk_t *chunk;
	INT32 peak, volume, applied;
	UINT8 left, right;
	boolean active, pan_applied;
	fixed_t distance;
	SDL_AtomicInt distance_target;
	// The mixer thread owns the ramp while the track is playing.
	INT32 ramp_target, ramp_frames;
	float distance_gain, ramp_step;
} mix_voice_t;

static mix_voice_t mix_voices[SFX_MIX_CHANNELS];
static struct {sound_chunk_t *chunk; INT32 peak;} mix_peaks[NUMSFX];
static INT32 mix_voice_limit;
static tic_t mix_headroom_tic;
static INT32 mix_music_applied = -1;
static UINT32 I_NominalMusicGain(void)
{
	if (music_stream)
	{
		// Retain the streamed music default gain and its 90% ceiling.
		const UINT32 default_percent = 52;
		if (music_volume <= default_percent)
			return AUDIO_GAIN_ONE * music_volume * 4 / (default_percent * 5);
		return AUDIO_GAIN_ONE * 4 / 5
			+ AUDIO_GAIN_ONE * (music_volume - default_percent) / ((100 - default_percent) * 10);
	}
	return AUDIO_GAIN_ONE * music_volume / 100;
}

static UINT32 I_MusicGain(void)
{
	return (UINT32)((UINT64)I_NominalMusicGain() * internal_volume * mix_headroom_gain
		/ (100 * AUDIO_GAIN_ONE));
}

static INT32 I_MusicPeakBound(void)
{
	if (!I_SongPlaying() || songpaused)
		return 0;
	return (INT32)((UINT64)32768 * I_NominalMusicGain() * max(100, internal_volume)
		/ (100 * AUDIO_GAIN_ONE));
}

static INT32 I_SfxPeak(sfxenum_t id, sound_chunk_t *chunk)
{
	INT32 peak = 0;
	Uint32 i;
	if (mix_peaks[id].chunk == chunk && mix_peaks[id].peak) return mix_peaks[id].peak;
	for (i = 0; i + 1 < chunk->alen; i += 2)
	{
		Sint16 sample;
		memcpy(&sample, chunk->abuf+i, sizeof sample);
		peak = max(peak, abs((INT32)sample));
	}
	mix_peaks[id].chunk = chunk;
	mix_peaks[id].peak = peak;
	return peak;
}

static void I_SetSfxPanning(INT32 channel, UINT8 separation)
{
	mix_voice_t *voice = &mix_voices[channel];
	const UINT8 left = min((255 - separation) * 2, 255);
	const UINT8 right = min(separation * 2, 255);
	if (voice->pan_applied && left == voice->left && right == voice->right)
		return;
	voice->left = left;
	voice->right = right;
	const MIX_StereoGains gains = {left / 255.0f, right / 255.0f};
	voice->pan_applied = MIX_SetTrackStereo(sfx_tracks[channel], &gains);
}

static void SDLCALL I_MixSfxDistance(void *data, MIX_Track *track, const SDL_AudioSpec *spec,
	float *pcm, int samples)
{
	mix_voice_t *voice = data;
	const INT32 target = SDL_GetAtomicInt(&voice->distance_target);
	(void)track;

	if (target != voice->ramp_target)
	{
		voice->ramp_target = target;
		voice->ramp_frames = max(1, spec->freq / 40); // 25 ms
		voice->ramp_step = (target / (float)FRACUNIT - voice->distance_gain) / voice->ramp_frames;
	}

	const int channels = spec->channels;
	const int ramp_samples = min(samples / channels, voice->ramp_frames) * channels;
	for (int i = 0; i < ramp_samples; i += channels)
	{
		for (int channel = 0; channel < channels; channel++)
			pcm[i + channel] *= voice->distance_gain;
		voice->distance_gain += voice->ramp_step;
	}
	voice->ramp_frames -= ramp_samples / channels;
	if (!voice->ramp_frames)
		voice->distance_gain = voice->ramp_target / (float)FRACUNIT;

	if (voice->distance_gain != 1.0f)
		for (int i = ramp_samples; i < samples; i++)
			pcm[i] *= voice->distance_gain;
}

static UINT32 I_SfxNominalGain(const mix_voice_t *voice)
{
	return (UINT32)voice->volume * sfx_volume * AUDIO_GAIN_ONE / (255 * 100);
}

static void I_ApplyMusicGain(void)
{
	const INT32 gain = I_MusicGain();
	if (music_track && gain != mix_music_applied
	&& MIX_SetTrackGain(music_track, gain / (float)AUDIO_GAIN_ONE))
		mix_music_applied = gain;
}

static void I_RebalanceSfx(INT32 pending, boolean recover)
{
	INT32 i;
	INT64 left = 0, right = 0, total;
	UINT32 target = AUDIO_GAIN_ONE;
	if (!sound_started) return;
	if (recover && mix_headroom_tic == I_GetTime()+1) return;
	if (recover) mix_headroom_tic = I_GetTime()+1;
	for (i = 0; i < mix_voice_limit; i++)
	{
		if (!mix_voices[i].active) continue;
		if (i != pending && !I_SoundIsPlaying(i)) { mix_voices[i].active = false; continue; }
		const mix_voice_t *voice = &mix_voices[i];
		const INT64 peak = (INT64)voice->peak * I_SfxNominalGain(voice)
			* voice->distance / FRACUNIT;
		left += peak * voice->left / (AUDIO_GAIN_ONE * 255);
		right += peak * voice->right / (AUDIO_GAIN_ONE * 255);
	}
	total = max(left,right);
	if (total && cv_soundclipping.value)
	{
		total += I_MusicPeakBound();
		if (total > 30000) target = (UINT32)(30000LL*AUDIO_GAIN_ONE/total);
	}
	if (!cv_soundclipping.value) mix_headroom_gain = AUDIO_GAIN_ONE;
	else if (target < mix_headroom_gain) mix_headroom_gain = target;
	else if (recover) mix_headroom_gain += min(target-mix_headroom_gain,2048u);




	for (i = 0; i < mix_voice_limit; i++)
	{
		mix_voice_t *voice = &mix_voices[i];
		if (!voice->active)
			continue;

		const INT32 gain = (INT32)((UINT64)I_SfxNominalGain(voice) * mix_headroom_gain / AUDIO_GAIN_ONE);
		if (gain != voice->applied)
		{
			MIX_SetTrackGain(sfx_tracks[i], gain / (float)AUDIO_GAIN_ONE);
			voice->applied = gain;
		}
	}
	I_ApplyMusicGain();
}
