
// Distributed under the GNU General Public License, version 2.


#include <stdio.h>
#include <stdlib.h>

#include "doomdef.h"
#include "command.h"
#include "console.h"
#include "d_main.h"
#include "doomstat.h"
#include "g_game.h"
#include "g_input.h"
#include "hu_stuff.h"
#include "i_system.h"
#include "i_video.h"
#include "m_custombuild.h"
#include "m_inputlatency.h"
#include "m_menu.h"
#include "p_local.h"
#include "r_fps.h"
#include "screen.h"
#include "netcode/d_clisrv.h"
#include "netcode/tic_command.h"

enum
{
	IL_EVENT,
	IL_RESPONDED,
	IL_COMMAND,
	IL_SENT,
	IL_RECEIVED,
	IL_TICK_START,
	IL_APPLIED,
	IL_FRAME_START,
	IL_PRESENT_START,
	IL_PRESENTED,
	IL_PHASES
};

#define INPUT_LATENCY_SAMPLES 128

typedef struct
{
	INT32 control;
	UINT16 button;
	const char *name;
} input_latency_action_t;

static const input_latency_action_t actions[] = {
	{GC_JUMP, BT_JUMP, "Jump"},
	{GC_SPIN, BT_SPIN, "Spin"},
	{GC_FIRE, BT_ATTACK, "Fire"},
	{GC_FIRENORMAL, BT_FIRENORMAL, "Normal Fire"}
};

typedef struct
{
	const input_latency_action_t *action;
	precise_t at[IL_PHASES];
	precise_t source;
	boolean remote;
	boolean vsync;
	boolean recovered_gap;
	UINT32 ping;
	UINT32 queue_tics;
	UINT32 sent_commands;
	UINT32 sequence;
	INT32 buffer_mode;
	INT32 buffer_setting;
	INT32 effective_buffer;
	INT32 map;
	INT32 fps_cap;
	INT32 width, height;
	tic_t applied_tic;
	rendermode_t renderer;
} input_latency_sample_t;

boolean inputlatency_recording;
static input_latency_sample_t probe;
static tic_t probe_tic;
static INT32 probe_player;
static INT32 probe_key;
static boolean probe_released;
static ticcmd_t probe_commands[INPUT_LATENCY_SAMPLES];
static input_latency_sample_t samples[INPUT_LATENCY_SAMPLES];
static UINT32 next_sample, sample_count, completed_samples;
static UINT32 no_command, no_send, no_echo, no_tick, no_present;
static UINT32 interrupted_samples, busy_presses;

void M_InputLatencyCancel(void)
{
	if (probe.action)
		interrupted_samples++;
	probe.action = NULL;
}

void M_InputLatencyKeyDown(INT32 key, precise_t posted, precise_t source)
{
	if (!posted || key <= 0 || key >= NUMINPUTS || gamekeydown[key]
		|| gamestate != GS_LEVEL || demoplayback || dedicated || menuactive || CON_Ready()
		|| chat_on || paused || P_AutoPause() || displayplayer != consoleplayer
		|| consoleplayer < 0 || consoleplayer >= MAXPLAYERS
		|| !playeringame[consoleplayer] || players[consoleplayer].spectator
		|| players[consoleplayer].playerstate != PST_LIVE || players[consoleplayer].exiting)
		return;

	const boolean remote = client && netgame;
	for (size_t i = 0; i < sizeof actions / sizeof *actions; i++)
	{
		const input_latency_action_t *action = &actions[i];
		const INT32 *bindings = gamecontrol[action->control];
		if (key != bindings[0] && key != bindings[1])
			continue;

		if ((localcmds.buttons & action->button)
			|| (remote && neededtic && (netcmds[(neededtic - 1) % BACKUPTICS][consoleplayer].buttons & action->button)))
			continue;

		if (probe.action)
		{
			busy_presses++;
			return;
		}

		memset(&probe, 0, sizeof probe);
		probe.action = action;
		probe.at[IL_EVENT] = posted;
		probe.source = source;
		probe.at[IL_RESPONDED] = I_GetPreciseTime();
		probe.remote = remote;
		probe.ping = remote ? playerpingtable[consoleplayer] : 0;
		probe.buffer_mode = remote ? cv_netlowlatency.value : 0;
		probe.buffer_setting = remote ? cv_netticbuffer.value : 0;
		probe.map = gamemap;
		probe.renderer = rendermode;
		probe.width = vid.width;
		probe.height = vid.height;
		probe.fps_cap = cv_fpscap.value;
		probe.vsync = cv_vidwait.value != 0;
		probe_player = consoleplayer;
		probe_key = key;
		probe_released = false;
		return;
	}
}

void M_InputLatencyReleased(INT32 key)
{
	if (probe.action && key == probe_key)
		probe_released = true;
}

void M_InputLatencyBuilt(void)
{
	if (!probe.action || probe_released || probe.at[IL_COMMAND] || !(localcmds.buttons & probe.action->button))
		return;

	probe.at[IL_COMMAND] = I_GetPreciseTime();
	if (!probe.remote)
	{
		probe.at[IL_SENT] = probe.at[IL_RECEIVED] = probe.at[IL_COMMAND];
		probe_tic = maketic;
	}
}

void M_InputLatencySent(void)
{
	if (!probe.action || !probe.remote || probe_released || !probe.at[IL_COMMAND] || probe.at[IL_RECEIVED]
		|| !(localcmds.buttons & probe.action->button))
		return;

	if (!probe.at[IL_SENT])
	{
		probe.at[IL_SENT] = I_GetPreciseTime();
		probe_tic = neededtic;
	}
	if (probe.sent_commands < sizeof probe_commands / sizeof *probe_commands)
		probe_commands[probe.sent_commands++] = localcmds;
}

static boolean M_InputLatencyIsEcho(const ticcmd_t *command)
{
	if (!(command->angleturn & TICCMD_RECEIVED) || !(command->buttons & probe.action->button))
		return false;

	// Include the command's existing level-time tag, so a later press or a
	// previous tick's reused input cannot count as this press's echo.
	for (UINT32 i = 0; i < probe.sent_commands; i++)
		if (!memcmp(command, &probe_commands[i], sizeof *command))
			return true;
	return false;
}

void M_InputLatencyServerTics(tic_t first, tic_t end, boolean recovering_from_gap)
{
	if (!probe.action || !probe.remote || !probe.at[IL_SENT] || probe.at[IL_RECEIVED])
		return;



	for (tic_t tic = max(first, probe_tic); tic < end; tic++)
	{
		if (!M_InputLatencyIsEcho(&netcmds[tic % BACKUPTICS][probe_player]))
			continue;
		probe.at[IL_RECEIVED] = I_GetPreciseTime();
		probe_tic = tic;
		probe.queue_tics = tic > gametic ? tic - gametic : 0;
		probe.effective_buffer = D_EffectiveNetTicBuffer();
		probe.recovered_gap = recovering_from_gap;
		return;
	}
}

void M_InputLatencyApplied(precise_t tick_started)
{
	if (!probe.action || !probe.at[IL_RECEIVED] || probe.at[IL_APPLIED])
		return;
	if (gametic != probe_tic
		|| !(netcmds[gametic % BACKUPTICS][probe_player].buttons & probe.action->button))
		return;

	probe.at[IL_TICK_START] = max(tick_started, probe.at[IL_RECEIVED]);
	probe.at[IL_APPLIED] = I_GetPreciseTime();
	probe.applied_tic = gametic;
}

void M_InputLatencyPresented(precise_t frame_started, precise_t present_started,
	precise_t finished, boolean presented)
{
	if (!probe.action)
		return;

	if (gamestate != GS_LEVEL || probe_player != consoleplayer || probe.map != gamemap
		|| probe.renderer != rendermode || probe.fps_cap != cv_fpscap.value
		|| probe.width != vid.width || probe.height != vid.height
		|| probe.vsync != (cv_vidwait.value != 0) || probe.remote != (client && netgame)
		|| (probe.remote && (probe.buffer_mode != cv_netlowlatency.value
			|| probe.buffer_setting != cv_netticbuffer.value)))
	{
		M_InputLatencyCancel();
		return;
	}
	if (finished - probe.at[IL_EVENT] >= 2 * I_GetPrecisePrecision())
	{
		if (!probe.at[IL_COMMAND])
			no_command++;
		else if (!probe.at[IL_SENT])
			no_send++;
		else if (!probe.at[IL_RECEIVED])
			no_echo++;
		else if (!probe.at[IL_APPLIED])
			no_tick++;
		else
			no_present++;
		probe.action = NULL;
		return;
	}
	if (!presented || !probe.at[IL_APPLIED])
		return;

	probe.at[IL_FRAME_START] = max(frame_started, probe.at[IL_APPLIED]);
	probe.at[IL_PRESENT_START] = max(present_started, probe.at[IL_FRAME_START]);
	probe.at[IL_PRESENTED] = finished;
	probe.sequence = ++completed_samples;
	samples[next_sample] = probe;
	next_sample = (next_sample + 1) % INPUT_LATENCY_SAMPLES;
	sample_count = min(sample_count + 1, INPUT_LATENCY_SAMPLES);
	probe.action = NULL;
}

static const input_latency_sample_t *M_InputLatencySample(UINT32 offset)
{
	return &samples[(next_sample + INPUT_LATENCY_SAMPLES - sample_count + offset) % INPUT_LATENCY_SAMPLES];
}

static int M_CompareInputLatency(const void *a, const void *b)
{
	const precise_t first = *(const precise_t *)a;
	const precise_t second = *(const precise_t *)b;
	return (first > second) - (first < second);
}

static void M_PrintInputTimingRow(const char *label, const input_latency_sample_t *const *matching,
	UINT32 count, INT32 start, INT32 end)
{
	const double ms_per_count = 1000.0 / I_GetPrecisePrecision();
	precise_t elapsed[INPUT_LATENCY_SAMPLES];
	precise_t sum = 0;
	for (UINT32 i = 0; i < count; i++)
	{
		const input_latency_sample_t *sample = matching[i];
		const precise_t since = start >= 0 ? sample->at[start] : sample->source;
		elapsed[i] = sample->at[end] - since;
		sum += elapsed[i];
	}
	const precise_t last = elapsed[count - 1];
	qsort(elapsed, count, sizeof *elapsed, M_CompareInputLatency);
	CONS_Printf("%-25s %6.1f ms %6.1f ms %6.1f ms %6.1f ms\n", label,
		last * ms_per_count, sum * ms_per_count / count,
		elapsed[(95 * count + 99) / 100 - 1] * ms_per_count,
		elapsed[count - 1] * ms_per_count);
}

static void M_PrintInputLatency(void)
{
	CONS_Printf("Input latency recording %s. %u completed, %u timed out, %u interrupted, %u skipped while busy.\n",
		inputlatency_recording ? "on" : "off", completed_samples,
		no_command + no_send + no_echo + no_tick + no_present, interrupted_samples, busy_presses);
	if (no_command || no_send || no_echo || no_tick || no_present)
		CONS_Printf("Timed out at command %u, send %u, server echo %u, game tick %u, present %u.\n",
			no_command, no_send, no_echo, no_tick, no_present);
	if (!sample_count)
	{
		CONS_Printf("No completed samples. Use inputlatency on, close the console, then tap Jump, Spin, or Fire in a level.\n");
		return;
	}

	const input_latency_sample_t *last = M_InputLatencySample(sample_count - 1);
	const input_latency_sample_t *matching[INPUT_LATENCY_SAMPLES];
	UINT32 count = 0;
	for (UINT32 i = 0; i < sample_count; ++i)
	{
		const input_latency_sample_t *sample = M_InputLatencySample(i);
		if (sample->map == last->map && sample->renderer == last->renderer
			&& sample->remote == last->remote && sample->buffer_mode == last->buffer_mode
			&& sample->buffer_setting == last->buffer_setting
			&& sample->width == last->width && sample->height == last->height
			&& sample->fps_cap == last->fps_cap && sample->vsync == last->vsync
			&& sample->action == last->action && !!sample->source == !!last->source)
			matching[count++] = sample;
	}

	const char *const labels[IL_PRESENTED] = {
		"Game input queue", "Responder to command", "Command to send",
		"Send to server echo", "Waiting in tick queue", "Processing game tick",
		"Waiting to draw", "Drawing and frame work", "Present call"
	};
	CONS_Printf("%s. %u recent %s samples with the same settings.\n",
		last->action->name, count, last->remote ? "online" : "local");
	CONS_Printf("%s, %s at %dx%d, VSync %s, FPS cap %s.\n",
		G_BuildMapName(last->map), VID_RendererName(last->renderer), last->width, last->height,
		last->vsync ? "on" : "off", last->fps_cap ? va("%d", last->fps_cap) : "unlimited");
	if (last->remote)
	{
		const CV_PossibleValue_t *mode = cv_netlowlatency.PossibleValue;
		while (mode->strvalue && mode->value != last->buffer_mode)
			mode++;
		CONS_Printf("Net buffer reduction %s, configured buffer %d tics.\n",
			mode->strvalue ? mode->strvalue : "unknown", last->buffer_setting);
		CONS_Printf("Last press: %u ms ping, %d effective buffer, %u tics ahead when received.\n",
			last->ping, last->effective_buffer, last->queue_tics);
		CONS_Printf("Last server echo: %u commands sent while held, recovered missing tics: %s.\n",
			last->sent_commands, last->recovered_gap ? "yes" : "no");
	}
	CONS_Printf("%-25s %9s %9s %9s %9s\n", "Engine timing", "Last", "Average", "95th", "Peak");
	if (last->source)
		M_PrintInputTimingRow("SDL event to game queue", matching, count, -1, IL_EVENT);

	for (INT32 i = 0; i < IL_PRESENTED; i++)
	{
		if (!last->remote && (i == IL_COMMAND || i == IL_SENT))
			continue;

		const char *label = !last->remote && i == IL_RECEIVED ? "Command to tick start" : labels[i];
		M_PrintInputTimingRow(label, matching, count, i, i + 1);
	}
	M_PrintInputTimingRow("Total", matching, count, last->source ? -1 : IL_EVENT, IL_PRESENTED);
	CONS_Printf("Total starts at the %s and ends after the present call. Monitor timing is external.\n",
		last->source ? "SDL event timestamp" : "game input queue");
}

static void M_SaveInputLatency(void)
{
	char directory[sizeof srb2home + sizeof PATHSEP "diagnostics"];
	char path[sizeof directory + sizeof PATHSEP "inputlatency.csv"];
	FILE *file;

	if (!sample_count)
	{
		CONS_Printf("No completed input latency samples to save.\n");
		return;
	}

	snprintf(directory, sizeof directory, "%s" PATHSEP "diagnostics", *srb2home ? srb2home : ".");
	I_mkdir(directory, 0755);
	snprintf(path, sizeof path, "%s" PATHSEP "inputlatency.csv", directory);
	file = fopen(path, "w");
	if (!file)
	{
		CONS_Alert(CONS_WARNING, "Could not open %s for writing.\n", path);
		return;
	}

	fputs("client_build,sample,map,game_tic,renderer,width,height,action,online,buffer_mode,configured_buffer_tics,fps_cap,vsync,"
		"reported_ping_ms,queue_tics,event_to_responder_us,responder_to_command_us,command_to_send_us,"
		"send_to_server_update_us,tick_queue_us,game_tick_us,tick_to_present_us,total_us,"
		"sdl_event_age_us,event_source_to_present_us,wait_to_draw_us,draw_frame_us,present_call_us,"
		"effective_buffer_tics,commands_sent_before_echo,recovered_tic_gap\n", file);
	const UINT64 precision = I_GetPrecisePrecision();
	for (UINT32 i = 0; i < sample_count; i++)
	{
		const input_latency_sample_t *sample = M_InputLatencySample(i);
		fprintf(file, "%s,%u,%s,%u,%s,%d,%d,%s,%d,%d,%d,%d,%d,%u,%u",
			CUSTOM_BUILD_ID, sample->sequence, G_BuildMapName(sample->map), (unsigned)sample->applied_tic,
			VID_RendererName(sample->renderer), sample->width, sample->height, sample->action->name, sample->remote,
			sample->buffer_mode, sample->buffer_setting, sample->fps_cap,
			sample->vsync, sample->ping, sample->queue_tics);
		for (size_t phase = 1; phase <= IL_APPLIED; phase++)
			fprintf(file, ",%llu", (unsigned long long)
				((sample->at[phase] - sample->at[phase - 1]) * 1000000ULL / precision));
		fprintf(file, ",%llu,%llu", (unsigned long long)
			((sample->at[IL_PRESENTED] - sample->at[IL_APPLIED]) * 1000000ULL / precision), (unsigned long long)
			((sample->at[IL_PRESENTED] - sample->at[IL_EVENT]) * 1000000ULL / precision));
		if (sample->source)
			fprintf(file, ",%llu,%llu", (unsigned long long)
				((sample->at[IL_EVENT] - sample->source) * 1000000ULL / precision), (unsigned long long)
				((sample->at[IL_PRESENTED] - sample->source) * 1000000ULL / precision));
		else
			fputs(",,", file);
		for (size_t phase = IL_FRAME_START; phase <= IL_PRESENTED; phase++)
			fprintf(file, ",%llu", (unsigned long long)
				((sample->at[phase] - sample->at[phase - 1]) * 1000000ULL / precision));
		fprintf(file, ",%d,%u,%d\n", sample->effective_buffer, sample->sent_commands, sample->recovered_gap);
	}

	const int write_failed = ferror(file);
	if (fclose(file) != 0 || write_failed)
		CONS_Alert(CONS_WARNING, "Could not finish writing %s.\n", path);
	else
		CONS_Printf("Saved %u input latency samples to %s\n", sample_count, path);
}

static void Command_InputLatency(void)
{
	const char *arg = COM_Argv(1);
	if (COM_Argc() == 1)
		M_PrintInputLatency();
	else if (COM_Argc() == 2 && !stricmp(arg, "on"))
	{
		M_InputLatencyCancel();
		sample_count = next_sample = completed_samples = 0;
		no_command = no_send = no_echo = no_tick = no_present = 0;
		interrupted_samples = busy_presses = 0;
		inputlatency_recording = true;
		CONS_Printf("Input latency recording on. Close the console and tap Jump, Spin, or Fire a few times in a level. Run inputlatency to read the results.\n");
	}
	else if (COM_Argc() == 2 && !stricmp(arg, "off"))
	{
		inputlatency_recording = false;
		M_InputLatencyCancel();
		M_PrintInputLatency();
	}
	else if (COM_Argc() == 2 && !stricmp(arg, "save"))
		M_SaveInputLatency();
	else
		CONS_Printf("inputlatency [on|off|save]\n");
}

void M_RegisterInputLatency(void)
{
	COM_AddCommand("inputlatency", Command_InputLatency, 0);
}
