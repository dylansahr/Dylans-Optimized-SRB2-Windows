// SONIC ROBO BLAST 2
//-----------------------------------------------------------------------------
// Copyright (C) 2014-2023 by Sonic Team Junior.
//
// This program is free software distributed under the
// terms of the GNU General Public License, version 2.
// See the 'LICENSE' file for more details.
//-----------------------------------------------------------------------------
/// \file
/// \brief SDL Mixer interface for sound

#ifdef HAVE_GME
#ifdef HAVE_ZLIB
#ifndef _MSC_VER
#ifndef _LARGEFILE64_SOURCE
#define _LARGEFILE64_SOURCE
#endif
#endif

#ifndef _LFS64_LARGEFILE
#define _LFS64_LARGEFILE
#endif

#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 0
#endif

#include <zlib.h>
#endif // HAVE_ZLIB
#endif // HAVE_GME

#include "../doomdef.h"
#include "../doomstat.h" // menuactive

#if defined(HAVE_SDL) && defined(HAVE_MIXER) && SOUND==SOUND_MIXER

#include "../sounds.h"
#include "../s_sound.h"
#include "../i_time.h"
#include "../i_sound.h"
#include "../w_wad.h"
#include "../z_zone.h"
#include "../byteptr.h"

#include <SDL3/SDL.h>
#include <SDL3_mixer/SDL_mixer.h>

#ifdef HAVE_GME
#include <gme/gme.h>
#define GME_TREBLE 5.0f
#define GME_BASS 1.0f
#endif // HAVE_GME

#define SAMPLERATE 44100
#define SFX_MIX_CHANNELS 256
static const SDL_AudioSpec game_audio_format = {SDL_AUDIO_S16, 2, SAMPLERATE};
static MIX_Mixer *game_mixer;
static MIX_Track *music_track;
static MIX_Track *sfx_tracks[SFX_MIX_CHANNELS];
static SDL_AudioStream *music_stream;
static boolean mixer_initialized;

#include "mixer_pcm.inc"

static FILE *movie_audio_file;
static UINT32 movie_audio_bytes;
#define MOVIE_AUDIO_BUFFER_SIZE (1024*1024)
static UINT8 movie_audio_pending[MOVIE_AUDIO_BUFFER_SIZE];
static UINT8 movie_audio_drain[MOVIE_AUDIO_BUFFER_SIZE];
static size_t movie_audio_pending_bytes;
static UINT64 movie_audio_dropped_bytes;

static void I_MixMusicLayers(float *samples, int sample_count);

static void SDLCALL I_MixerPostMix(void *userdata, MIX_Mixer *mixer,
	const SDL_AudioSpec *spec, float *samples, int sample_count)
{
	(void)userdata;
	(void)mixer;
	if (spec->channels != 2 || spec->freq != SAMPLERATE)
		return;

	I_MixMusicLayers(samples, sample_count);
	if (!movie_audio_file)
		return;

	const size_t remaining = (MOVIE_AUDIO_BUFFER_SIZE - movie_audio_pending_bytes) / 2;
	const size_t copied = min((size_t)sample_count, remaining);
	movie_audio_dropped_bytes += ((size_t)sample_count - copied) * 2;
	UINT8 *bytes = movie_audio_pending + movie_audio_pending_bytes;
	for (size_t i = 0; i < copied; ++i)
	{
		const float value = max(-32768.0f, min(32767.0f, samples[i] * 32768.0f));
		const UINT16 pcm = (UINT16)(Sint16)roundf(value);
		*bytes++ = (UINT8)pcm;
		*bytes++ = (UINT8)(pcm >> 8);
	}
	movie_audio_pending_bytes += copied * 2;
}

static void I_WriteWav16(FILE *file, UINT16 value)
{
	UINT8 bytes[2] = {(UINT8)value, (UINT8)(value >> 8)};
	fwrite(bytes, 1, sizeof bytes, file);
}

static void I_WriteWav32(FILE *file, UINT32 value)
{
	UINT8 bytes[4] = {(UINT8)value, (UINT8)(value >> 8),
		(UINT8)(value >> 16), (UINT8)(value >> 24)};
	fwrite(bytes, 1, sizeof bytes, file);
}

boolean I_StartMovieAudioCapture(const char *filename)
{
	if (!sound_started || !filename || movie_audio_file)
		return false;
	FILE *file = fopen(filename, "wb+");
	if (!file)
		return false;
	setvbuf(file, NULL, _IOFBF, 1024*1024);
	fwrite("RIFF", 1, 4, file);
	I_WriteWav32(file, 0);
	fwrite("WAVEfmt ", 1, 8, file);
	I_WriteWav32(file, 16);
	I_WriteWav16(file, 1);
	I_WriteWav16(file, 2);
	I_WriteWav32(file, SAMPLERATE);
	I_WriteWav32(file, (UINT32)SAMPLERATE * 4);
	I_WriteWav16(file, 4);
	I_WriteWav16(file, 16);
	fwrite("data", 1, 4, file);
	I_WriteWav32(file, 0);
	MIX_LockMixer(game_mixer);
	movie_audio_bytes = 0;
	movie_audio_pending_bytes = 0;
	movie_audio_dropped_bytes = 0;
	movie_audio_file = file;
	MIX_UnlockMixer(game_mixer);
	return true;
}

void I_UpdateMovieAudioCapture(void)
{
	size_t bytes;
	if (!movie_audio_file)
		return;
	MIX_LockMixer(game_mixer);
	bytes = movie_audio_pending_bytes;
	if (bytes)
	{
		memcpy(movie_audio_drain, movie_audio_pending, bytes);
		movie_audio_pending_bytes = 0;
	}
	MIX_UnlockMixer(game_mixer);
	if (bytes && fwrite(movie_audio_drain, 1, bytes, movie_audio_file) == bytes)
		movie_audio_bytes += (UINT32)bytes;
}

void I_StopMovieAudioCapture(void)
{
	if (!movie_audio_file)
		return;
	MIX_LockMixer(game_mixer);
	I_UpdateMovieAudioCapture();
	FILE *file = movie_audio_file;
	movie_audio_file = NULL;
	MIX_UnlockMixer(game_mixer);
	if (movie_audio_dropped_bytes)
		CONS_Alert(CONS_WARNING,
			"Movie audio buffer overflowed; %llu bytes were dropped. The video may contain a brief silent gap.\n",
			(unsigned long long)movie_audio_dropped_bytes);
	fseek(file, 4, SEEK_SET);
	I_WriteWav32(file, 36 + movie_audio_bytes);
	fseek(file, 40, SEEK_SET);
	I_WriteWav32(file, movie_audio_bytes);
	fclose(file);
	movie_audio_bytes = 0;
	movie_audio_pending_bytes = 0;
	movie_audio_dropped_bytes = 0;
}

#ifdef HAVE_OPENMPT
#include "libopenmpt/libopenmpt.h"
#endif

/// ------------------------
/// Audio Declarations
/// ------------------------

UINT8 sound_started = false;

static MIX_Audio *music;
static musictype_t music_type;
static UINT8 music_volume, sfx_volume, internal_volume;
static float loop_point;
static float song_length; // length in seconds
static boolean songpaused;
static boolean is_looping;

// fading
static boolean is_fading;
static UINT8 fading_source;
static UINT8 fading_target;
static UINT32 fading_timer;
static UINT32 fading_duration;
static UINT64 fading_update;
static void (*fading_callback)(void);
static boolean fading_do_callback;
static boolean fading_nocleanup;

#ifdef HAVE_GME
static Music_Emu *gme;
static UINT16 current_track;
#endif

#ifdef HAVE_OPENMPT
static int mod_err = OPENMPT_ERROR_OK;
static const char *mod_err_str;
static UINT16 current_subsong;
static size_t probesize;
static int result;
#endif

#include "mixer_headroom.inc"
#include "music_layers.inc"

#ifdef HAVE_SDL3_MIDI
enum { MIDI_FLUIDSYNTH, MIDI_TIMIDITY };
static CV_PossibleValue_t midi_players[] = {
	{MIDI_FLUIDSYNTH, "Fluidsynth"}, {MIDI_TIMIDITY, "Timidity"}, {0, NULL}
};

static void I_MidiSettingChanged(void)
{
	if (sound_started && music && music_type == MU_MID_EX)
		S_StartEx(true);
}

consvar_t cv_midiplayer = CVAR_INIT("midiplayer", "Fluidsynth",
	CV_SAVE|CV_CALL|CV_NOINIT, midi_players, I_MidiSettingChanged);
consvar_t cv_midisoundfontpath = CVAR_INIT("midisoundfont", "sf2/8bitsf.SF2",
	CV_SAVE|CV_CALL|CV_NOINIT, NULL, I_MidiSettingChanged);
consvar_t cv_miditimiditypath = CVAR_INIT("midisoundbank", "./timidity", CV_SAVE, NULL, NULL);

static MIX_Audio *I_LoadMidiAudio(const void *data, size_t length)
{
	SDL_PropertiesID properties = SDL_CreateProperties();
	if (!properties)
		return NULL;
	SDL_IOStream *source = SDL_IOFromConstMem(data, length);
	if (!source)
	{
		SDL_DestroyProperties(properties);
		return NULL;
	}
	SDL_SetPointerProperty(properties, MIX_PROP_AUDIO_LOAD_IOSTREAM_POINTER, source);
	SDL_SetBooleanProperty(properties, MIX_PROP_AUDIO_LOAD_CLOSEIO_BOOLEAN, true);
	SDL_SetStringProperty(properties, MIX_PROP_AUDIO_DECODER_STRING,
		cv_midiplayer.value == MIDI_TIMIDITY ? "TIMIDITY" : "FLUIDSYNTH");
	if (cv_midiplayer.value == MIDI_FLUIDSYNTH)
		SDL_SetStringProperty(properties, "SDL_mixer.decoder.fluidsynth.soundfont_path",
			cv_midisoundfontpath.string);
	MIX_Audio *audio = MIX_LoadAudioWithProperties(properties);
	SDL_DestroyProperties(properties);
	return audio;
}
#endif

static void var_cleanup(void)
{
	song_length = loop_point = 0.0f;
	fading_source = fading_target =\
	 fading_timer = fading_duration = 0;

	songpaused = is_looping =\
	 is_fading = false;

	// HACK: See music_loop, where we want the fade timing to proceed after a non-looping
	// song has stopped playing
	if (!fading_nocleanup)
	{
		fading_callback = NULL;
		fading_do_callback = false;
	}
	else
		fading_nocleanup = false; // use it once, set it back immediately

	internal_volume = 100;
}

#if defined (HAVE_GME) && defined (HAVE_ZLIB)
static const char* get_zlib_error(int zErr)
{
	switch (zErr)
	{
		case Z_ERRNO:
			return "Z_ERRNO";
		case Z_STREAM_ERROR:
			return "Z_STREAM_ERROR";
		case Z_DATA_ERROR:
			return "Z_DATA_ERROR";
		case Z_MEM_ERROR:
			return "Z_MEM_ERROR";
		case Z_BUF_ERROR:
			return "Z_BUF_ERROR";
		case Z_VERSION_ERROR:
			return "Z_VERSION_ERROR";
		default:
			return "unknown error";
	}
}
#endif

/// ------------------------
/// Audio System
/// ------------------------

static boolean I_InitAudioDriver(void)
{
	if (SDL_WasInit(SDL_INIT_AUDIO) || SDL_InitSubSystem(SDL_INIT_AUDIO))
		return true;
	CONS_Alert(CONS_ERROR, "Error initializing SDL audio: %s\n", SDL_GetError());
	return false;
}

#ifdef HAVE_AUDIO_OUTPUT_PICKER
static char active_audio_output[AUDIO_OUTPUT_KEY_SIZE];

static void I_AudioOutputKey(const char *name, char key[AUDIO_OUTPUT_KEY_SIZE])
{
	// Keep the same key when device indices change and keep raw device names out of the config.
	UINT64 hash = 14695981039346656037ULL;
	for (; *name; name++)
		hash = (hash ^ (UINT8)*name) * 1099511628211ULL;
	snprintf(key, AUDIO_OUTPUT_KEY_SIZE, "%016llx", (unsigned long long)hash);
}

INT32 I_ListAudioOutputs(audio_output_t **outputs)
{
	const boolean temporary = !SDL_WasInit(SDL_INIT_AUDIO);
	const boolean ready = I_InitAudioDriver();
	int count = 0;
	SDL_AudioDeviceID *devices = ready ? SDL_GetAudioPlaybackDevices(&count) : NULL;
	if (!devices)
		count = 0;
	audio_output_t *list = Z_Calloc(((size_t)count + 1) * sizeof *list, PU_STATIC, NULL);
	INT32 used = 1;

	strcpy(list[0].key, AUDIO_OUTPUT_DEFAULT);
	strcpy(list[0].name, "System Default");
	for (INT32 i = 0; i < count; i++)
	{
		const char *name = SDL_GetAudioDeviceName(devices[i]);
		INT32 j;
		if (!name || !*name)
			continue;
		I_AudioOutputKey(name, list[used].key);
		for (j = 1; j < used && strcmp(list[j].key, list[used].key); j++)
			;
		if (j != used)
			continue;
		strlcpy(list[used].name, name, sizeof list[used].name);
		used++;
	}

	if (temporary && ready)
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
	SDL_free(devices);
	*outputs = list;
	return used;
}

const char *I_ActiveAudioOutput(void)
{
	return active_audio_output;
}

UINT8 I_GetInternalMusicVolume(void)
{
	return internal_volume;
}

static SDL_AudioDeviceID I_FindAudioOutput(void)
{
	if (!stricmp(cv_audiooutput.string, AUDIO_OUTPUT_DEFAULT))
		return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;

	int count = 0;
	SDL_AudioDeviceID *devices = SDL_GetAudioPlaybackDevices(&count);
	SDL_AudioDeviceID selected = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
	for (int i = 0; devices && i < count; i++)
	{
		const char *name = SDL_GetAudioDeviceName(devices[i]);
		char key[AUDIO_OUTPUT_KEY_SIZE];
		if (!name || !*name)
			continue;
		I_AudioOutputKey(name, key);
		if (!stricmp(key, cv_audiooutput.string))
		{
			selected = devices[i];
			break;
		}
	}
	SDL_free(devices);
	if (selected == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK)
		CONS_Alert(CONS_NOTICE, "The preferred audio output is unavailable. Trying System Default.\n");
	return selected;
}
#endif

void I_StartupSound(void)
{
	if (sound_started || !I_InitAudioDriver())
		return;

	CONS_Printf("Audio driver: %s\n", SDL_GetCurrentAudioDriver());
	if (!mixer_initialized)
	{
#ifdef HAVE_SDL3_MIDI
		if (!SDL_getenv("TIMIDITY_CFG"))
			SDL_setenv_unsafe("TIMIDITY_CFG", va("%s/timidity.cfg", cv_miditimiditypath.string), 0);
#endif
		if (!MIX_Init())
		{
			CONS_Alert(CONS_ERROR, "Error initializing SDL3_mixer: %s\n", SDL_GetError());
			return;
		}
		mixer_initialized = true;
	}

	SDL_AudioDeviceID device = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
#ifdef HAVE_AUDIO_OUTPUT_PICKER
	device = I_FindAudioOutput();
#endif
	game_mixer = MIX_CreateMixerDevice(device, &game_audio_format);
	if (!game_mixer && device != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK)
	{
		CONS_Alert(CONS_WARNING, "Could not open the selected output. Trying System Default.\n");
		device = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
		game_mixer = MIX_CreateMixerDevice(device, &game_audio_format);
	}
	SDL_AudioSpec actual;
	if (game_mixer && (!MIX_GetMixerFormat(game_mixer, &actual)
		|| actual.freq != SAMPLERATE || actual.channels != 2))
		SDL_SetError("SDL3_mixer did not create a 44100 Hz stereo mixer");
	else if (game_mixer)
		music_track = MIX_CreateTrack(game_mixer);
	if (!music_track || !MIX_SetPostMixCallback(game_mixer, I_MixerPostMix, NULL))
	{
		CONS_Alert(CONS_ERROR, "Error starting SDL3_mixer: %s\n", SDL_GetError());
		if (game_mixer)
		MIX_DestroyMixer(game_mixer);
		game_mixer = NULL;
		music_track = NULL;
		return;
	}
#ifdef HAVE_AUDIO_OUTPUT_PICKER
	strcpy(active_audio_output, device == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK ? AUDIO_OUTPUT_DEFAULT : cv_audiooutput.string);
#endif
	CONS_Printf("Audio output: %s\n", device == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK ? "System Default" : SDL_GetAudioDeviceName(device));
	var_cleanup();
	music_volume = sfx_volume = 0;

#ifdef HAVE_OPENMPT
	CONS_Printf("libopenmpt version: %s\n", openmpt_get_string("library_version"));
	CONS_Printf("libopenmpt build date: %s\n", openmpt_get_string("build"));
#endif

	sound_started = true;
	songpaused = false;
	memset(sfx_tracks, 0, sizeof sfx_tracks);
	memset(mix_voices,0,sizeof mix_voices);
	memset(mix_peaks,0,sizeof mix_peaks);
	mix_headroom_gain=AUDIO_GAIN_ONE;
	mix_voice_limit=0; mix_headroom_tic=0; mix_music_applied=-1;
	if (music_layer_count)
		I_StartMusicLayers();
}

static void I_CloseSound(boolean restarting)
{
	I_StopMovieAudioCapture();
	I_StopMusicLayers(restarting);
	I_UnloadSong();
	sound_started = false;
#ifdef HAVE_AUDIO_OUTPUT_PICKER
	active_audio_output[0] = '\0';
#endif
	if (game_mixer)
		MIX_DestroyMixer(game_mixer);
	game_mixer = NULL;
	music_track = NULL;
	memset(sfx_tracks, 0, sizeof sfx_tracks);

	if (!restarting && mixer_initialized)
	{
		MIX_Quit();
		mixer_initialized = false;
	}
	if (SDL_WasInit(SDL_INIT_AUDIO))
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void I_ShutdownSound(void)
{
	I_CloseSound(false);
}

void I_RestartSound(void)
{
	I_CloseSound(true);
	I_StartupSound();
}

static void I_UpdateMusicFade(void);

void I_UpdateSound(void)
{
	I_UpdateMusicFade();
	if (fading_do_callback)
	{
		if (fading_callback)
			(*fading_callback)();
		fading_callback = NULL;
		fading_do_callback = false;
	}
	I_RebalanceSfx(-1,true);
	I_UpdateMusicLayers();
}

/// ------------------------
/// SFX
/// ------------------------

// this is as fast as I can possibly make it.
// sorry. more asm needed.
static sound_chunk_t *ds2chunk(void *stream, size_t length, sfxloadfailure_t *failure)
{
	UINT16 ver,freq;
	UINT32 samples, i;
	UINT8 *sound;

	SINT8 *s;
	INT16 *d;
	INT16 o;
	fixed_t step, frac;

	if (length < 8)
		return NULL;

	// lump header
	ver = READUINT16(stream); // sound version format?
	if (ver != 3) // It should be 3 if it's a doomsound...
		return NULL; // onos! it's not a doomsound!
	freq = READUINT16(stream);
	samples = READUINT32(stream);
	if (!freq || samples > length - 8)
		return NULL;

	if (!samples)
	{
		*failure = SFX_LOAD_EMPTY;
		return NULL;
	}
	// Each output sample is 16-bit stereo. Round up before allocating the resampled buffer.
	const UINT64 newsamples = ((UINT64)samples * SAMPLERATE + freq - 1) / freq;
	if (newsamples > UINT32_MAX / 4)
	{
		*failure = SFX_LOAD_TOO_LARGE;
		return NULL;
	}
	sound = malloc((size_t)newsamples * 4);
	if (!sound)
	{
		*failure = SFX_LOAD_NO_MEMORY;
		return NULL;
	}

	s = (SINT8 *)stream;
	d = (INT16 *)sound;

	i = 0;
	switch(freq)
	{
	case 44100: // already at the same rate? well that makes it simple.
		while(i++ < samples)
		{
			o = ((INT16)(*s++)+0x80)<<8; // changed signedness and shift up to 16 bits
			*d++ = o; // left channel
			*d++ = o; // right channel
		}
		break;
	case 22050: // unwrap 2x
		while(i++ < samples)
		{
			o = ((INT16)(*s++)+0x80)<<8; // changed signedness and shift up to 16 bits
			*d++ = o; // left channel
			*d++ = o; // right channel
			*d++ = o; // left channel
			*d++ = o; // right channel
		}
		break;
	case 11025: // unwrap 4x
		while(i++ < samples)
		{
			o = ((INT16)(*s++)+0x80)<<8; // changed signedness and shift up to 16 bits
			*d++ = o; // left channel
			*d++ = o; // right channel
			*d++ = o; // left channel
			*d++ = o; // right channel
			*d++ = o; // left channel
			*d++ = o; // right channel
			*d++ = o; // left channel
			*d++ = o; // right channel
		}
		break;
	default: // convert arbitrary hz to 44100.
		step = 0;
		frac = ((UINT32)freq << FRACBITS) / 44100 + 1; //Add 1 to counter truncation.
		while (i < samples)
		{
			o = (INT16)(*s+0x80)<<8; // changed signedness and shift up to 16 bits
			while (step < FRACUNIT) // this is as fast as I can make it.
			{
				*d++ = o; // left channel
				*d++ = o; // right channel
				step += frac;
			}
			do {
				i++; s++;
				step -= FRACUNIT;
			} while (step >= FRACUNIT);
		}
		break;
	}

	// return Mixer Chunk.
	return I_MakePCMChunk(sound, (Uint32)((UINT8*)d-sound), false);
}

void *I_GetSfx(sfxinfo_t *sfx, sfxloadfailure_t *failure)
{
	void *lump;
	sound_chunk_t *chunk;
	SDL_IOStream *rw;
#ifdef HAVE_GME
	Music_Emu *emu;
	gme_info_t *info;
#endif

	lump = W_TryCacheLumpNum(sfx->lumpnum, PU_SOUND);
	if (!lump)
	{
		*failure = SFX_LOAD_UNREADABLE;
		return NULL;
	}

	// convert from standard DoomSound format.
	chunk = ds2chunk(lump, sfx->length, failure);
	if (chunk || *failure != SFX_LOAD_BAD_FORMAT)
	{
		Z_Free(lump);
		return chunk;
	}

	// Not a doom sound? Try something else.
#ifdef HAVE_GME
	// VGZ format
	if (sfx->length >= 18 && ((UINT8 *)lump)[0] == 0x1F
		&& ((UINT8 *)lump)[1] == 0x8B)
	{
#ifdef HAVE_ZLIB
		UINT8 *inflatedData;
		size_t inflatedLen;
		z_stream stream;
		int zErr; // Somewhere to handle any error messages zlib tosses out

		memset(&stream, 0x00, sizeof (z_stream)); // Init zlib stream
		// Begin the inflation process
		inflatedLen = *(UINT32 *)lump + (sfx->length-4); // Last 4 bytes are the decompressed size, typically
		inflatedData = (UINT8 *)Z_Malloc(inflatedLen, PU_SOUND, NULL); // Make room for the decompressed data
		stream.total_in = stream.avail_in = sfx->length;
		stream.total_out = stream.avail_out = inflatedLen;
		stream.next_in = (UINT8 *)lump;
		stream.next_out = inflatedData;

		zErr = inflateInit2(&stream, 32 + MAX_WBITS);
		if (zErr == Z_OK) // We're good to go
		{
			zErr = inflate(&stream, Z_FINISH);
			if (zErr == Z_STREAM_END) {
				// Run GME on new data
				if (!gme_open_data(inflatedData, inflatedLen, &emu, SAMPLERATE))
				{
					short *mem;
					UINT32 len;
					gme_equalizer_t eq = {GME_TREBLE, GME_BASS, 0,0,0,0,0,0,0,0};

					Z_Free(inflatedData); // GME supposedly makes a copy for itself, so we don't need this lying around
					Z_Free(lump); // We're done with the uninflated lump now, too.

					gme_start_track(emu, 0);
					gme_set_equalizer(emu, &eq);
					gme_track_info(emu, &info, 0);

					len = (info->play_length * 441 / 10) << 2;
					mem = Z_Malloc(len, PU_SOUND, 0);
					gme_play(emu, len >> 1, mem);
					gme_free_info(info);
					gme_delete(emu);

					return I_MakePCMChunk((Uint8 *)mem, len, true);
				}
			}
			else
				CONS_Alert(CONS_ERROR,"Encountered %s when running inflate: %s\n", get_zlib_error(zErr), stream.msg);
			(void)inflateEnd(&stream);
		}
		else // Hold up, zlib's got a problem
			CONS_Alert(CONS_ERROR,"Encountered %s when running inflateInit: %s\n", get_zlib_error(zErr), stream.msg);
		Z_Free(inflatedData); // GME didn't open jack, but don't let that stop us from freeing this up
#else
		return NULL; // No zlib support
#endif
	}
	// Try to read it as a GME sound
	else if (!gme_open_data(lump, sfx->length, &emu, SAMPLERATE))
	{
		short *mem;
		UINT32 len;
		gme_equalizer_t eq = {GME_TREBLE, GME_BASS, 0,0,0,0,0,0,0,0};

		Z_Free(lump);

		gme_start_track(emu, 0);
		gme_set_equalizer(emu, &eq);
		gme_track_info(emu, &info, 0);

		len = (info->play_length * 441 / 10) << 2;
		mem = Z_Malloc(len, PU_SOUND, 0);
		gme_play(emu, len >> 1, mem);
		gme_free_info(info);
		gme_delete(emu);

		return I_MakePCMChunk((Uint8 *)mem, len, true);
	}
#endif

	// Decode WAV, Vorbis and other supported formats to the game's PCM format.
	rw = SDL_IOFromConstMem(lump, sfx->length);
	chunk = rw ? I_DecodePCMChunk(rw, failure) : NULL;
	Z_Free(lump);
	return chunk;
}

void I_FreeSfx(sfxinfo_t *sfx)
{
	mix_peaks[sfx - S_sfx].chunk = NULL;
	sound_chunk_t *chunk = sfx->data;
	if (chunk)
	{
		for (INT32 i = 0; i < mix_voice_limit; i++)
			if (mix_voices[i].chunk == chunk)
			{
				I_StopSound(i);
				if (sfx_tracks[i])
					MIX_SetTrackAudio(sfx_tracks[i], NULL);
				mix_voices[i].chunk = NULL;
			}
		I_FreePCMChunk(chunk);
	}
	sfx->data = NULL;
	sfx->lumpnum = LUMPERROR;
}

INT32 I_StartSound(sfxenum_t id, UINT8 vol, UINT8 sep, UINT8 pitch, UINT8 priority, INT32 channel, fixed_t distance_gain)
{
	sound_chunk_t *chunk = S_sfx[id].data;
	if (!game_mixer || !chunk)
		return -1;
	if (channel < 0)
		for (INT32 i = 0; i < SFX_MIX_CHANNELS; ++i)
			if (!sfx_tracks[i] || !MIX_TrackPlaying(sfx_tracks[i]))
			{
				channel = i;
				break;
			}
	if (channel < 0 || channel >= SFX_MIX_CHANNELS)
		return -1;
	mix_voice_t *voice = &mix_voices[channel];
	MIX_Track *track = sfx_tracks[channel];
	if (!track)
	{
		track = MIX_CreateTrack(game_mixer);
		if (!track)
			return -1;
		if (!MIX_SetTrackCookedCallback(track, I_MixSfxDistance, voice))
		{
			MIX_DestroyTrack(track);
			return -1;
		}
		sfx_tracks[channel] = track;
	}
	MIX_StopTrack(track, 0);
	voice->active = false;
	voice->distance = distance_gain;
	SDL_SetAtomicInt(&voice->distance_target, distance_gain);
	voice->distance_gain = distance_gain / (float)FRACUNIT;
	voice->ramp_target = distance_gain;
	voice->ramp_frames = 0;
	if (!MIX_SetTrackAudio(track, chunk->audio))
		return -1;
	voice->chunk = chunk;
	voice->pan_applied = false;
	voice->peak = I_SfxPeak(id, chunk);
	voice->volume = vol;
	voice->active = true;
	voice->applied = -1;
	mix_voice_limit = max(mix_voice_limit, channel + 1);
	I_SetSfxPanning(channel, sep);
	I_RebalanceSfx(channel, false);
	if (!MIX_PlayTrack(track, 0))
		voice->active = false;
	(void)pitch;
	(void)priority;
	return voice->active ? channel : -1;
}

void I_StopSound(INT32 handle)
{
	if (handle < 0 || handle >= SFX_MIX_CHANNELS)
		return;
	if (sfx_tracks[handle])
		MIX_StopTrack(sfx_tracks[handle], 0);
	mix_voices[handle].active = false;
}

boolean I_SoundIsPlaying(INT32 handle)
{
	return handle >= 0 && handle < SFX_MIX_CHANNELS && sfx_tracks[handle]
		&& MIX_TrackPlaying(sfx_tracks[handle]);
}

void I_UpdateSoundParams(INT32 handle, UINT8 vol, UINT8 sep, UINT8 pitch, fixed_t distance_gain)
{
	if (handle < 0 || handle >= SFX_MIX_CHANNELS || !sfx_tracks[handle])
		return;
	mix_voice_t *voice = &mix_voices[handle];
	voice->volume = vol;
	if (voice->distance != distance_gain)
	{
		voice->distance = distance_gain;
		SDL_SetAtomicInt(&voice->distance_target, distance_gain);
	}
	I_SetSfxPanning(handle, sep);
	(void)pitch;
}

void I_SetSfxVolume(UINT8 volume)
{
	sfx_volume = volume;
	I_RebalanceSfx(-1, false);
}

/// ------------------------
/// Music Utilities
/// ------------------------

static UINT32 get_adjusted_position(UINT32 position)
{
	// all in milliseconds
	UINT32 length = I_GetSongLength();
	UINT32 looppoint = I_GetSongLoopPoint();
	if (position >= length && length > looppoint)
		return looppoint + (position - looppoint) % (length - looppoint);
	return position;
}

static void I_UpdateMusicFade(void)
{
	if (!is_fading)
		return;

	const UINT64 now = SDL_GetTicks();
	const UINT64 elapsed = now - fading_update;
	fading_update = now;
	if (songpaused)
		return;
	if (elapsed >= fading_timer)
	{
		I_SetInternalMusicVolume(fading_target);
		I_StopFadingSong();
		fading_do_callback = true;
		return;
	}

	fading_timer -= (UINT32)elapsed;
	const INT64 delta = (INT32)fading_target - (INT32)fading_source;
	I_SetInternalMusicVolume(fading_source + delta * (fading_duration - fading_timer) / fading_duration);
}

#if defined(HAVE_GME) || defined(HAVE_OPENMPT)
static void SDLCALL I_SupplyMusicStream(void *userdata, SDL_AudioStream *stream,
	int additional_amount, int total_amount)
{
	Sint16 pcm[2048];
	(void)userdata;
	(void)total_amount;
	int frames_left = (additional_amount + 3) / 4;
	while (frames_left > 0)
	{
		const int frames = min(frames_left, (int)(SDL_arraysize(pcm) / 2));
		memset(pcm, 0, frames * 4);
#ifdef HAVE_GME
		if (gme && !gme_track_ended(gme))
			gme_play(gme, frames * 2, pcm);
#endif
#ifdef HAVE_OPENMPT
		if (openmpt_mhandle)
			openmpt_module_read_interleaved_stereo(openmpt_mhandle, SAMPLERATE, frames, pcm);
#endif
		if (!SDL_PutAudioStreamData(stream, pcm, frames * 4))
			return;
		frames_left -= frames;
	}
}

static boolean I_PlayMusicStream(void)
{
	music_stream = SDL_CreateAudioStream(&game_audio_format, &game_audio_format);
	if (music_stream && SDL_SetAudioStreamGetCallback(music_stream, I_SupplyMusicStream, NULL)
		&& MIX_SetTrackAudioStream(music_track, music_stream) && MIX_PlayTrack(music_track, 0))
	{
		I_SetMusicVolume(music_volume);
		return true;
	}
	if (music_stream)
	{
		MIX_SetTrackAudio(music_track, NULL);
		SDL_DestroyAudioStream(music_stream);
		music_stream = NULL;
	}
	return false;
}
#endif

/// ------------------------
/// Music System
/// ------------------------

void I_InitMusic(void)
{
}

void I_ShutdownMusic(void)
{
	I_UnloadSong();
}

/// ------------------------
/// Music Properties
/// ------------------------

musictype_t I_SongType(void)
{
#ifdef HAVE_GME
	if (gme)
		return MU_GME;
	else
#endif
#ifdef HAVE_OPENMPT
	if (openmpt_mhandle)
		return MU_MOD_EX;
#endif
	return music ? music_type : MU_NONE;
}

boolean I_SongPlaying(void)
{
	return music_track && (MIX_TrackPlaying(music_track) || MIX_TrackPaused(music_track));
}

boolean I_SongPaused(void)
{
	return songpaused;
}

/// ------------------------
/// Music Effects
/// ------------------------

boolean I_SetSongSpeed(float speed)
{
	if (speed > 250.0f)
		speed = 250.0f; //limit speed up to 250x
#ifdef HAVE_GME
	if (gme)
	{
		MIX_LockMixer(game_mixer);
		gme_set_tempo(gme, speed);
		MIX_UnlockMixer(game_mixer);
		return true;
	}
	else
#endif
#ifdef HAVE_OPENMPT
	if (openmpt_mhandle)
	{
		if (speed > 4.0f)
			speed = 4.0f; // Limit this to 4x to prevent crashing, stupid fix but... ~SteelT 27/9/19
#if OPENMPT_API_VERSION_MAJOR < 1 && OPENMPT_API_VERSION_MINOR < 5
		{
			// deprecated in 0.5.0
			char modspd[13];
			sprintf(modspd, "%g", speed);
			openmpt_module_ctl_set(openmpt_mhandle, "play.tempo_factor", modspd);
		}
#else
		openmpt_module_ctl_set_floatingpoint(openmpt_mhandle, "play.tempo_factor", (double)speed);
#endif
		return true;
	}
#else
	(void)speed;
	return false;
#endif
	return false;
}

/// ------------------------
///  MUSIC SEEKING
/// ------------------------

UINT32 I_GetSongLength(void)
{
	INT32 length;

#ifdef HAVE_GME
	if (gme)
	{
		gme_info_t *info;
		gme_err_t gme_e = gme_track_info(gme, &info, current_track);

		if (gme_e != NULL)
		{
			CONS_Alert(CONS_ERROR, "GME error: %s\n", gme_e);
			length = 0;
		}
		else
		{
			// reconstruct info->play_length, from GME source
			// we only want intro + 1 loop, not 2
			length = info->length;
			if (length <= 0)
			{
				length = info->intro_length + info->loop_length; // intro + 1 loop
				if (length <= 0)
					length = 150 * 1000; // 2.5 minutes
			}
		}

		gme_free_info(info);
		return max(length, 0);
	}
	else
#endif
#ifdef HAVE_OPENMPT
	if (openmpt_mhandle)
		return (UINT32)(openmpt_module_get_duration_seconds(openmpt_mhandle) * 1000.);
	else
#endif
	if (!music)
		return 0;
	const Sint64 frames = MIX_GetAudioDuration(music);
	return frames >= 0 ? (UINT32)MIX_AudioFramesToMS(music, frames) : (UINT32)(song_length * 1000);
}

static boolean I_PlayDecodedMusic(boolean looping, UINT32 start_ms)
{
	SDL_PropertiesID options = SDL_CreateProperties();
	if (!options)
		return false;
	SDL_SetNumberProperty(options, MIX_PROP_PLAY_LOOPS_NUMBER, looping ? -1 : 0);
	SDL_SetNumberProperty(options, MIX_PROP_PLAY_START_MILLISECOND_NUMBER, start_ms);
	if (looping && loop_point > 0)
		SDL_SetNumberProperty(options, MIX_PROP_PLAY_LOOP_START_MILLISECOND_NUMBER, (Sint64)(loop_point * 1000));
	const bool playing = MIX_PlayTrack(music_track, options);
	SDL_DestroyProperties(options);
	return playing;
}

boolean I_SetSongLoopPoint(UINT32 looppoint)
{
	if (!music || !music_track || !is_looping || music_type == MU_MID_EX)
		return false;

	const UINT32 length = I_GetSongLength();
	if (length)
		looppoint %= length;
	const float updated = looppoint / 1000.0f;
	if (updated == loop_point)
		return true;

	MIX_LockMixer(game_mixer);
	const bool paused_track = MIX_TrackPaused(music_track);
	const bool active = paused_track || MIX_TrackPlaying(music_track);
	const UINT32 position = active ? I_GetSongPosition() : 0;
	const float previous = loop_point;
	loop_point = updated;
	bool applied = !active || I_PlayDecodedMusic(true, position);
	if (!applied)
	{
		loop_point = previous;
		I_PlayDecodedMusic(true, position);
	}
	if (paused_track)
		MIX_PauseTrack(music_track);
	MIX_UnlockMixer(game_mixer);
	return applied;
}

UINT32 I_GetSongLoopPoint(void)
{
#ifdef HAVE_GME
	if (gme)
	{
		INT32 looppoint;
		gme_info_t *info;
		gme_err_t gme_e = gme_track_info(gme, &info, current_track);

		if (gme_e != NULL)
		{
			CONS_Alert(CONS_ERROR, "GME error: %s\n", gme_e);
			looppoint = 0;
		}
		else
			looppoint = info->intro_length > 0 ? info->intro_length : 0;

		gme_free_info(info);
		return max(looppoint, 0);
	}
	else
#endif
	if (!music || I_SongType() == MU_MOD || I_SongType() == MU_MID)
		return 0;
	else
		return (UINT32)(loop_point * 1000);
}

boolean I_SetSongPosition(UINT32 position)
{

#ifdef HAVE_GME
	if (gme)
	{
		// this is unstable, so fail silently
		return true;
		// this isn't required technically, but GME thread-locks for a second
		// if you seek too high from the counter
		// length = I_GetSongLength();
		// if (length)
		// 	position = get_adjusted_position(position);

		// MIX_LockMixer(game_mixer);
		// gme_err_t gme_e = gme_seek(gme, position);
		// MIX_UnlockMixer(game_mixer);

		// if (gme_e != NULL)
		// {
		// 	CONS_Alert(CONS_ERROR, "GME error: %s\n", gme_e);
		// 	return false;
		// }
		// else
		// 	return true;
	}
	else
#endif
#ifdef HAVE_OPENMPT
	if (openmpt_mhandle)
	{
		// This isn't 100% correct because we don't account for loop points because we can't get them.
		// But if you seek past end of song, OpenMPT seeks to 0. So adjust the position anyway.
		openmpt_module_set_position_seconds(openmpt_mhandle, (double)(get_adjusted_position(position)/1000.0L)); // returns new position
		return true;
	}
	else
#endif
	if (!music || !music_track)
		return false;
	return MIX_SetTrackPlaybackPosition(music_track, MIX_AudioMSToFrames(music, get_adjusted_position(position)));
}

UINT32 I_GetSongPosition(void)
{
#ifdef HAVE_GME
	if (gme)
	{
		INT32 position = gme_tell(gme);

		gme_info_t *info;
		gme_err_t gme_e = gme_track_info(gme, &info, current_track);

		if (gme_e != NULL)
		{
			CONS_Alert(CONS_ERROR, "GME error: %s\n", gme_e);
			return position;
		}
		else
		{
			// adjust position, since GME's counter keeps going past loop
			if (info->length > 0)
				position %= info->length;
			else if (info->intro_length + info->loop_length > 0)
				position = position >= (info->intro_length + info->loop_length) ? (position % info->loop_length) : position;
			else
				position %= 150 * 1000; // 2.5 minutes
		}

		gme_free_info(info);
		return max(position, 0);
	}
	else
#endif
#ifdef HAVE_OPENMPT
	if (openmpt_mhandle)
		// This will be incorrect if we adjust for length because we can't get loop points.
		// So return unadjusted. See note in SetMusicPosition: we adjust for that.
		return (UINT32)(openmpt_module_get_position_seconds(openmpt_mhandle)*1000.);
		//return get_adjusted_position((UINT32)(openmpt_module_get_position_seconds(openmpt_mhandle)*1000.));
	else
#endif
	if (!music || !music_track)
		return 0;
	const Sint64 frames = MIX_GetTrackPlaybackPosition(music_track);
	return frames >= 0 ? (UINT32)MIX_TrackFramesToMS(music_track, frames) : 0;
}

/// ------------------------
/// Music Playback
/// ------------------------

boolean I_LoadSong(char *data, size_t len)
{
	const char *key1 = "LOOP";
	const char *key2 = "POINT=";
	const char *key3 = "MS=";
	const size_t key1len = strlen(key1);
	const size_t key2len = strlen(key2);
	const size_t key3len = strlen(key3);
	char *p = data;
	if (!game_mixer || !data || len < 4)
		return false;

	if (music
#ifdef HAVE_GME
		|| gme
#endif
#ifdef HAVE_OPENMPT
		|| openmpt_mhandle
#endif
	)
		I_UnloadSong();

	// always do this whether or not a music already exists
	var_cleanup();

#ifdef HAVE_GME
	if (len >= 18 && (UINT8)data[0] == 0x1F
		&& (UINT8)data[1] == 0x8B)
	{
#ifdef HAVE_ZLIB
		UINT8 *inflatedData;
		size_t inflatedLen;
		z_stream stream;
		int zErr; // Somewhere to handle any error messages zlib tosses out

		memset(&stream, 0x00, sizeof (z_stream)); // Init zlib stream
		// Begin the inflation process
		inflatedLen = *(UINT32 *)(data + (len-4)); // Last 4 bytes are the decompressed size, typically
		inflatedData = (UINT8 *)Z_Calloc(inflatedLen, PU_MUSIC, NULL); // Make room for the decompressed data
		stream.total_in = stream.avail_in = len;
		stream.total_out = stream.avail_out = inflatedLen;
		stream.next_in = (UINT8 *)data;
		stream.next_out = inflatedData;

		zErr = inflateInit2(&stream, 32 + MAX_WBITS);
		if (zErr == Z_OK) // We're good to go
		{
			zErr = inflate(&stream, Z_FINISH);
			if (zErr == Z_STREAM_END)
			{
				// Run GME on new data
				if (!gme_open_data(inflatedData, inflatedLen, &gme, SAMPLERATE))
				{
					Z_Free(inflatedData); // GME supposedly makes a copy for itself, so we don't need this lying around
					return true;
				}
			}
			else
				CONS_Alert(CONS_ERROR, "Encountered %s when running inflate: %s\n", get_zlib_error(zErr), stream.msg);
			(void)inflateEnd(&stream);
		}
		else // Hold up, zlib's got a problem
			CONS_Alert(CONS_ERROR, "Encountered %s when running inflateInit: %s\n", get_zlib_error(zErr), stream.msg);
		Z_Free(inflatedData); // GME didn't open jack, but don't let that stop us from freeing this up
		return false;
#else
		CONS_Alert(CONS_ERROR, "Cannot decompress VGZ; no zlib support\n");
		return false;
#endif
	}
	else if (!gme_open_data(data, len, &gme, SAMPLERATE))
		return true;
#endif

#ifdef HAVE_MIXERX
	if (Mix_GetMidiPlayer() != cv_midiplayer.value)
		Mix_SetMidiPlayer(cv_midiplayer.value);
	if (!Mix_GetSoundFonts() || stricmp(Mix_GetSoundFonts(), cv_midisoundfontpath.string))
		Mix_SetSoundFonts(cv_midisoundfontpath.string);
#if SDL_MIXER_VERSION_ATLEAST(2,5,0)
	Mix_SetTimidityCfg(cv_miditimiditypath.string);
#else
	Mix_Timidity_addToPathList(cv_miditimiditypath.string); // this overwrites previous custom path
#endif
#endif

#ifdef HAVE_OPENMPT
	/*
		If the size of the data to be checked is bigger than the recommended size (> 2048 bytes)
		Let's just set the probe size to the recommended size
		Otherwise let's give it the full data size
	*/

	if (len > openmpt_probe_file_header_get_recommended_size())
		probesize = openmpt_probe_file_header_get_recommended_size();
	else
		probesize = len;

	result = openmpt_probe_file_header(OPENMPT_PROBE_FILE_HEADER_FLAGS_DEFAULT, data, probesize, len, NULL, NULL, NULL, NULL, NULL, NULL);

	if (result == OPENMPT_PROBE_FILE_HEADER_RESULT_SUCCESS) // We only cared if it succeeded, continue on if not.
	{
		openmpt_mhandle = openmpt_module_create_from_memory2(data, len, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
		if (!openmpt_mhandle) // Failed to create module handle? Show error and return!
		{
			mod_err = openmpt_module_error_get_last(openmpt_mhandle);
			mod_err_str = openmpt_error_string(mod_err);
			CONS_Alert(CONS_ERROR, "openmpt_module_create_from_memory2: %s\n", mod_err_str);
			return false;
		}
		else
			return true; // All good and we're ready for music playback!
	}
#endif

	#ifdef HAVE_SDL3_MIDI
	if (!memcmp(data, "MThd", 4))
		music = I_LoadMidiAudio(data, len);
	else
#endif
		music = MIX_LoadAudioNoCopy(NULL, data, len, false);
	if (!music)
	{
		CONS_Alert(CONS_ERROR, "SDL3 music decode: %s\n", SDL_GetError());
		return false;
	}
	music_type = !memcmp(data, "OggS", 4) ? MU_OGG :
		!memcmp(data, "fLaC", 4) ? MU_FLAC :
		!memcmp(data, "MThd", 4) ? MU_MID_EX :
		!memcmp(data, "ID3", 3) || (((UINT8)data[0] == 0xff) && ((UINT8)data[1] & 0xe0) == 0xe0) ? MU_MP3 :
		MU_WAV;

	// Find the OGG loop point.
	loop_point = 0.0f;
	song_length = 0.0f;




	while ((size_t)(p - data) < len)
	{
		size_t remaining = len - (size_t)(p - data);
		p = memchr(p, key1[0], remaining);
		if (!p)
			break;
		remaining = len - (size_t)(p - data);

		if (fpclassify(loop_point) == FP_ZERO && remaining >= key1len && !memcmp(p, key1, key1len))
		{
			p += key1len; // skip LOOP
			remaining = len - (size_t)(p - data);
			if (remaining >= key2len && !memcmp(p, key2, key2len)) // is it LOOPPOINT=?
			{
				p += key2len; // skip POINT=
				loop_point = (float)((44.1L+atoi(p)) / 44100.0L); // LOOPPOINT works by sample count.
				// because SDL_Mixer is USELESS and can't even tell us
				// something simple like the frequency of the streaming music,
				// we are unfortunately forced to assume that ALL MUSIC is 44100hz.
				// This means a lot of tracks that are only 22050hz for a reasonable downloadable file size will loop VERY badly.
			}
			else if (remaining >= key3len && !memcmp(p, key3, key3len)) // is it LOOPMS=?
			{
				p += key3len; // skip MS=
				loop_point = (float)(atoi(p) / 1000.0L); // LOOPMS works by real time, as miliseconds.
				// Everything that uses LOOPMS will work perfectly with SDL_Mixer.
			}
		}

		if (fpclassify(loop_point) != FP_ZERO) // Got what we needed
			break;
		else // continue searching
			p++;
	}
	return true;
}

void I_UnloadSong(void)
{
	I_StopSong();

#ifdef HAVE_GME
	if (gme)
	{
		gme_delete(gme);
		gme = NULL;
	}
#endif
#ifdef HAVE_OPENMPT
	if (openmpt_mhandle)
	{
		openmpt_module_destroy(openmpt_mhandle);
		openmpt_mhandle = NULL;
	}
#endif
	if (music)
	{
		MIX_DestroyAudio(music);
		music = NULL;
	}
}

boolean I_PlaySong(boolean looping)
{
#ifdef HAVE_GME
	if (gme)
	{
		gme_equalizer_t eq = {GME_TREBLE, GME_BASS, 0,0,0,0,0,0,0,0};
#if defined (GME_VERSION) && GME_VERSION >= 0x000603
		if (looping)
			gme_set_autoload_playback_limit(gme, 0);
#endif
		gme_set_equalizer(gme, &eq);
		gme_start_track(gme, 0);
		current_track = 0;
		return I_PlayMusicStream();
	}
	else
#endif
#ifdef HAVE_OPENMPT
	if (openmpt_mhandle)
	{
		openmpt_module_select_subsong(openmpt_mhandle, 0);
		openmpt_module_set_render_param(openmpt_mhandle, OPENMPT_MODULE_RENDER_INTERPOLATIONFILTER_LENGTH, cv_modfilter.value);
		if (looping)
			openmpt_module_set_repeat_count(openmpt_mhandle, -1); // Always repeat
		current_subsong = 0;
		return I_PlayMusicStream();
	}
	else
#endif
	if (!music || !music_track)
		return false;
	if (!MIX_SetTrackAudio(music_track, music))
	{
		CONS_Alert(CONS_ERROR, "SDL3 music track: %s\n", SDL_GetError());
		return false;
	}
	const bool playing = I_PlayDecodedMusic(looping, 0);
	if (!playing)
		CONS_Alert(CONS_ERROR, "SDL3 music playback: %s\n", SDL_GetError());
	is_looping = looping && playing;
	I_SetMusicVolume(music_volume);
	return playing;
}

void I_StopSong(void)
{
	I_StopFadingSong();
	if (music_track)
	{
		MIX_StopTrack(music_track, 0);
		MIX_SetTrackAudio(music_track, NULL);
	}
	if (music_stream)
	{
		SDL_DestroyAudioStream(music_stream);
		music_stream = NULL;
	}
	var_cleanup();
}

void I_PauseSong(void)
{
	if (music_track && MIX_PauseTrack(music_track))
		songpaused = true;
}

void I_ResumeSong(void)
{
	if (music_track && MIX_ResumeTrack(music_track))
		songpaused = false;
}

void I_SetMusicVolume(UINT8 volume)
{
	music_volume = volume;
	mix_music_applied = -1;
	if (I_SongPlaying())
		I_RebalanceSfx(-1, false);
}

boolean I_SetSongTrack(INT32 track)
{
#ifdef HAVE_GME
	// If the specified track is within the number of tracks playing, then change it
	if (gme)
	{
		if (current_track == track)
			return false;
		MIX_LockMixer(game_mixer);
		if (track >= 0 && track < gme_track_count(gme)-1)
		{
			gme_err_t gme_e = gme_start_track(gme, track);
			if (gme_e != NULL)
			{
				MIX_UnlockMixer(game_mixer);
				CONS_Alert(CONS_ERROR, "GME error: %s\n", gme_e);
				return false;
			}
			current_track = track;
			if (music_stream)
				SDL_ClearAudioStream(music_stream);
			MIX_UnlockMixer(game_mixer);
			return true;
		}
		MIX_UnlockMixer(game_mixer);
		return false;
	}
	else
#endif
#ifdef HAVE_OPENMPT
	if (openmpt_mhandle)
	{
		if (current_subsong == track)
			return false;
		MIX_LockMixer(game_mixer);
		if (track >= 0 && track < openmpt_module_get_num_subsongs(openmpt_mhandle))
		{
			openmpt_module_select_subsong(openmpt_mhandle, track);
			current_subsong = track;
			MIX_UnlockMixer(game_mixer);
			return true;
		}
		MIX_UnlockMixer(game_mixer);

		return false;
	}
#endif
	(void)track;
	return false;
}

/// ------------------------
/// MUSIC FADING
/// ------------------------

void I_SetInternalMusicVolume(UINT8 volume)
{
	internal_volume = volume;
	if (!I_SongPlaying())
		return;
	I_ApplyMusicGain();
}

void I_StopFadingSong(void)
{
	is_fading = false;
	fading_source = fading_target = fading_timer = fading_duration = 0;
	// don't unset fading_nocleanup here just yet; fading_callback is cleaned up
	// in var_cleanup()
}

boolean I_FadeSongFromVolume(UINT8 target_volume, UINT8 source_volume, UINT32 ms, void (*callback)(void))
{
	INT16 volume_delta;

	source_volume = min(source_volume, 100);
	volume_delta = (INT16)(target_volume - source_volume);

	I_StopFadingSong();

	if (!ms && volume_delta)
	{
		I_SetInternalMusicVolume(target_volume);
		if (callback)
			(*callback)();
		return true;

	}
	else if (!volume_delta)
	{
		if (callback)
			(*callback)();
		return true;
	}

	is_fading = true;
	fading_timer = fading_duration = ms;
	fading_source = source_volume;
	fading_target = target_volume;
	fading_callback = callback;
	fading_update = SDL_GetTicks();
	I_SetInternalMusicVolume(source_volume);

	return is_fading;
}

boolean I_FadeSong(UINT8 target_volume, UINT32 ms, void (*callback)(void))
{
	return I_FadeSongFromVolume(target_volume, internal_volume, ms, callback);
}

boolean I_FadeOutStopSong(UINT32 ms)
{
	return I_FadeSongFromVolume(0, internal_volume, ms, &I_StopSong);
}

boolean I_FadeInPlaySong(UINT32 ms, boolean looping)
{
	if (I_PlaySong(looping))
		return I_FadeSongFromVolume(100, 0, ms, NULL);
	else
		return false;
}
#endif
