// SONIC ROBO BLAST 2
//-----------------------------------------------------------------------------
// Copyright (C) 1998-2000 by DooM Legacy Team.
// Copyright (C) 1999-2024 by Sonic Team Junior.
//
// This program is free software distributed under the
// terms of the GNU General Public License, version 2.
// See the 'LICENSE' file for more details.
//-----------------------------------------------------------------------------
/// \file  gamestate.c
/// \brief Gamestate (re)sending

#include "d_clisrv.h"
#include "d_netfil.h"
#include "gamestate.h"
#include "i_net.h"
#include "protocol.h"
#include "server_connection.h"
#include "../am_map.h"
#include "../byteptr.h"
#include "../console.h"
#include "../d_main.h"
#include "../doomstat.h"
#include "../doomtype.h"
#include "../f_finale.h"
#include "../g_demo.h"
#include "../g_game.h"
#include "client_connection.h"
#include "../i_system.h"
#include "../i_time.h"
#include "../lua_script.h"
#include "../lzf.h"
#include "../md5.h"
#include "../m_menu.h"
#include "../m_misc.h"
#include "../p_local.h"
#include "../p_saveg.h"
#include "../r_main.h"
#include "../tables.h"
#include "../z_zone.h"
#if defined (__GNUC__) || defined (__unix__)
#include <unistd.h>
#endif

#define SAVEGAMESIZE (768*1024)

UINT8 hu_redownloadinggamestate = 0;
boolean cl_redownloadinggamestate = false;

typedef struct
{
	UINT64 report_id;
	precise_t started;
	size_t bytes;
	char payload_id[33];
} resync_transfer_t;

static resync_transfer_t host_resyncs[MAXNETNODES];
static resync_transfer_t client_resync;

static void RecordResyncPayload(resync_transfer_t *transfer, const UINT8 *data, size_t bytes)
{
	UINT8 digest[16];
	static const char hex[] = "0123456789abcdef";

	// Hash the transferred bytes, including the compression header, on both peers.
	md5_buffer((const char *)data, bytes, digest);
	for (size_t i = 0; i < sizeof digest; i++)
	{
		transfer->payload_id[2 * i] = hex[digest[i] >> 4];
		transfer->payload_id[2 * i + 1] = hex[digest[i] & 15];
	}
	transfer->payload_id[32] = '\0';
	transfer->bytes = bytes;
}

static void WriteResyncTransfer(const resync_transfer_t *transfer, INT32 node, const char *stage)
{
	const precise_t now = I_GetPreciseTime();
	char directory[sizeof srb2home + sizeof PATHSEP "diagnostics"];
	char path[sizeof directory + sizeof PATHSEP "resync-transfers.txt"];
	snprintf(directory, sizeof directory, "%s" PATHSEP "diagnostics", srb2home);
	I_mkdir(directory, 0755);
	snprintf(path, sizeof path, "%s" PATHSEP "resync-transfers.txt", directory);

	FILE *file = fopen(path, "a");
	if (!file)
	{
		CONS_Alert(CONS_WARNING, "Could not open resync transfer log %s.\n", path);
		return;
	}

	UINT16 retries;
	const UINT16 backlog = Net_GetReliableBacklog(node, &retries);
	const int written = fprintf(file,
		"side=%s stage=%s report_id=%llu node=%d map=%d tic=%u payload_id=%s "
		"bytes=%llu elapsed_ms=%.2f reliable_backlog=%u max_retries=%u\n",
		server ? "server" : "client", stage, (unsigned long long)transfer->report_id,
		node, gamemap, (unsigned)gametic, transfer->payload_id[0] ? transfer->payload_id : "unavailable",
		(unsigned long long)transfer->bytes, (now - transfer->started) * 1000.0 / I_GetPrecisePrecision(),
		(unsigned)backlog, (unsigned)retries);
	if (fclose(file) != 0 || written < 0)
		CONS_Alert(CONS_WARNING, "Could not finish writing resync transfer log %s.\n", path);
}

boolean SV_SendResyncNotice(SINT8 node, UINT64 report_id)
{
	resync_transfer_t request = {0};
	request.report_id = report_id;
	request.started = I_GetPreciseTime();

	netbuffer->packettype = PT_WILLRESENDGAMESTATE;
	const boolean sent = HSendPacket(node, true, 0, 0);
	WriteResyncTransfer(&request, node, sent ? "notice_sent" : "notice_send_failed");
	if (sent && !host_resyncs[node].started)
		host_resyncs[node] = request;
	return sent;
}

void SV_EndResyncTracking(INT32 node, const char *stage)
{
	resync_transfer_t *transfer = &host_resyncs[node];
	if (!transfer->started)
		return;
	WriteResyncTransfer(transfer, node, stage);
	memset(transfer, 0, sizeof *transfer);
}

void CL_ResetResyncTracking(void)
{
	if (client_resync.started)
		WriteResyncTransfer(&client_resync, servernode, "connection_closed_during_resync");
	memset(&client_resync, 0, sizeof client_resync);
}

boolean SV_ResendingSavegameToAnyone(void)
{
	for (INT32 i = 0; i < MAXNETNODES; i++)
		if (netnodes[i].resendingsavegame)
			return true;
	return false;
}

void SV_SendSaveGame(INT32 node, boolean resending)
{
	size_t length, compressedlen;
	save_t savebuffer;
	UINT8 *compressedsave;
	UINT8 *buffertosend;
	precise_t operation_started = I_GetPreciseTime();
	precise_t phase_started;

	// first save it in a malloced buffer
	savebuffer.size = SAVEGAMESIZE;
	savebuffer.buf = (UINT8 *)malloc(savebuffer.size);
	if (!savebuffer.buf)
	{
		CONS_Alert(CONS_ERROR, M_GetText("No more free memory for savegame\n"));
		if (resending)
			SV_EndResyncTracking(node, "snapshot_allocation_failed");
		return;
	}

	// Leave room for the uncompressed length.
	savebuffer.pos = sizeof(UINT32);

	phase_started = I_GetPreciseTime();
	P_SaveNetGame(&savebuffer, resending);
	I_ReportHitch(resending ? "resync state serialization" : "join state serialization",
		phase_started, 10);

	length = savebuffer.pos;

	// Allocate space for compressed save: one byte fewer than for the
	// uncompressed data to ensure that the compression is worthwhile.
	compressedsave = malloc(length - 1);
	if (!compressedsave)
	{
		CONS_Alert(CONS_ERROR, M_GetText("No more free memory for savegame\n"));
		free(savebuffer.buf);
		if (resending)
			SV_EndResyncTracking(node, "compression_buffer_allocation_failed");
		return;
	}

	// Attempt to compress it.
	phase_started = I_GetPreciseTime();
	compressedlen = lzf_compress(savebuffer.buf + sizeof(UINT32),
		length - sizeof(UINT32), compressedsave + sizeof(UINT32),
		length - sizeof(UINT32) - 1);
	I_ReportHitch(resending ? "resync state compression" : "join state compression",
		phase_started, 10);
	if (compressedlen)
	{
		// Compressing succeeded; send compressed data

		free(savebuffer.buf);

		// State that we're compressed.
		buffertosend = compressedsave;
		WRITEUINT32(compressedsave, length - sizeof(UINT32));
		length = compressedlen + sizeof(UINT32);
	}
	else
	{
		// Compression failed to make it smaller; send original

		free(compressedsave);

		// State that we're not compressed
		buffertosend = savebuffer.buf;
		savebuffer.pos = 0;
		P_WriteUINT32(&savebuffer, 0);
	}

	if (resending)
	{
		resync_transfer_t *transfer = &host_resyncs[node];
		if (!transfer->started)
			transfer->started = operation_started;
		RecordResyncPayload(transfer, buffertosend, length);
	}
	AddRamToSendQueue(node, buffertosend, length, SF_RAM, 0);
	I_ReportHitch(resending ? "prepare complete resync transfer" : "prepare complete join transfer",
		operation_started, 25);

	// Remember when we started sending the savegame so we can handle timeouts
	netnodes[node].sendingsavegame = true;
	netnodes[node].freezetimeout = I_GetTime() + jointimeout + length / 1024; // 1 extra tic for each kilobyte
	if (resending)
		WriteResyncTransfer(&host_resyncs[node], node, "snapshot_queued");
}

#ifdef DUMPCONSISTENCY
#define TMPSAVENAME "badmath.sav"
static consvar_t cv_dumpconsistency = CVAR_INIT ("dumpconsistency", "Off", CV_SAVE|CV_NETVAR, CV_OnOff, NULL);

void SV_SavedGame(void)
{
	save_t savebuffer;
	char tmpsave[256];

	if (!cv_dumpconsistency.value)
		return;

	sprintf(tmpsave, "%s" PATHSEP TMPSAVENAME, srb2home);

	// first save it in a malloced buffer
	savebuffer.size = SAVEGAMESIZE;
	savebuffer.buf = (UINT8 *)malloc(savebuffer.size);
	if (!savebuffer.buf)
	{
		CONS_Alert(CONS_ERROR, M_GetText("No more free memory for savegame\n"));
		return;
	}
	savebuffer.pos = 0;

	P_SaveNetGame(&savebuffer, false);

	// then save it!
	if (!FIL_WriteFile(tmpsave, savebuffer.buf, savebuffer.pos))
		CONS_Printf(M_GetText("Didn't save %s for netgame"), tmpsave);

	free(savebuffer.pos);
}

#undef  TMPSAVENAME
#endif
#define TMPSAVENAME "$$$.sav"


boolean CL_LoadReceivedSavegame(boolean reloading)
{
	save_t savebuffer = {0};
	size_t decompressedlen;
	size_t actualdecompressedlen;
	size_t received_bytes;
	char tmpsave[256];
	const precise_t started = I_GetPreciseTime();
	const precise_t transfer_time = reloading && client_resync.started ? started - client_resync.started : 0;
	const char *failure = "received file missing or unreadable";
	if (reloading && !client_resync.started)
		client_resync.started = started;

	FreeFileNeeded();

	sprintf(tmpsave, "%s" PATHSEP TMPSAVENAME, srb2home);

	received_bytes = savebuffer.size = FIL_ReadFile(tmpsave, &savebuffer.buf);
	CONS_Printf(M_GetText("Loading savegame length %s\n"), sizeu1(received_bytes));
	if (!received_bytes)
		goto corruptsave;
	if (reloading)
		RecordResyncPayload(&client_resync, savebuffer.buf, received_bytes);

	// Decompress saved game if necessary.
	failure = "missing or truncated compression header";
	decompressedlen = P_ReadUINT32(&savebuffer);
	if (P_SaveBufferReadError(&savebuffer))
		goto corruptsave;
	if(decompressedlen > 0)
	{
		UINT8 *decompressedbuffer = Z_Malloc(decompressedlen, PU_STATIC, NULL);
		actualdecompressedlen = lzf_decompress(savebuffer.buf + sizeof(UINT32), savebuffer.size - sizeof(UINT32), decompressedbuffer, decompressedlen);
		if (actualdecompressedlen != decompressedlen)
		{
			failure = "decompression failed or decoded size differed";
			Z_Free(decompressedbuffer);
			goto corruptsave;
		}
		Z_Free(savebuffer.buf);
		savebuffer.buf = decompressedbuffer;
		savebuffer.size = decompressedlen;
		savebuffer.pos = 0;
	}

	paused = false;
	demoplayback = false;
	titlemapinaction = TITLEMAP_OFF;
	titledemo = false;
	automapactive = false;

	// load a base level
	failure = "engine rejected map or gameplay data in received state";
	if (P_LoadNetGame(&savebuffer, reloading))
	{
		const UINT8 actnum = mapheaderinfo[gamemap-1]->actnum;
		CONS_Printf(M_GetText("Map is now \"%s"), G_BuildMapName(gamemap));
		if (strcmp(mapheaderinfo[gamemap-1]->lvlttl, ""))
		{
			CONS_Printf(": %s", mapheaderinfo[gamemap-1]->lvlttl);
			if (!(mapheaderinfo[gamemap-1]->levelflags & LF_NOZONE))
				CONS_Printf(M_GetText(" Zone"));
			if (actnum > 0)
				CONS_Printf(" %2d", actnum);
		}
		CONS_Printf("\"\n");
	}
	else
		goto corruptsave;

	// done
	Z_Free(savebuffer.buf);
	if (unlink(tmpsave) == -1)
		CONS_Alert(CONS_ERROR, M_GetText("Can't delete %s\n"), tmpsave);
	consistancy[gametic%BACKUPTICS] = Consistancy();
	CON_ToggleOff();

	// Tell the server we have received and reloaded the gamestate
	// so they know they can resume the game
	netbuffer->packettype = PT_RECEIVEDGAMESTATE;
	const boolean acknowledged = HSendPacket(servernode, true, 0, 0);
	if (reloading)
	{
		const precise_t precision = I_GetPrecisePrecision();
		CONS_Printf("Resync applied: %s bytes received, transfer %.1f ms, apply %.1f ms.\n",
			sizeu1(received_bytes), transfer_time * 1000.0 / precision,
			(I_GetPreciseTime() - started) * 1000.0 / precision);
		WriteResyncTransfer(&client_resync, servernode, acknowledged ? "snapshot_applied" : "snapshot_applied_ack_failed");
		memset(&client_resync, 0, sizeof client_resync);
	}
	return true;

corruptsave:
	{
		char detail[256];
		const INT16 checksum = consistancy[gametic % BACKUPTICS];
		snprintf(detail, sizeof detail, "%s (received=%s bytes, read offset=%s of %s)",
			failure, sizeu1(received_bytes), sizeu2(savebuffer.pos), sizeu3(savebuffer.size));
		D_WriteConsistencyReport(reloading ? "client-resync-state-error" : "client-join-state-error",
			gametic, servernode, checksum, checksum, detail);
		if (reloading)
		{
			WriteResyncTransfer(&client_resync, servernode, "snapshot_load_failed");
			memset(&client_resync, 0, sizeof client_resync);
		}
		CONS_Alert(CONS_ERROR, "Could not load server game state: %s.\n", detail);
	}
	if (savebuffer.buf)
		Z_Free(savebuffer.buf);
	if (FIL_FileExists(tmpsave) && unlink(tmpsave) == -1)
		CONS_Alert(CONS_ERROR, M_GetText("Can't delete %s\n"), tmpsave);
	char address[SERVER_ADDRESS_SIZE];
	CL_CopyServerAddress(address);
	D_QuitNetGame();
	CL_Reset();
	D_StartTitle();
	M_ServerRetryMessage(reloading
		? M_GetText("Could not restore the server's game state.")
		: M_GetText("Could not load the server's initial game state."), address);
	return false;
}

void CL_ReloadReceivedSavegame(void)
{
	for (INT32 i = 0; i < MAXPLAYERS; i++)
	{
		LUA_InvalidatePlayer(&players[i]);
		sprintf(player_names[i], "Player %d", i + 1);
	}

	if (!CL_LoadReceivedSavegame(true))
	{
		cl_redownloadinggamestate = false;
		return;
	}

	neededtic = max(neededtic, gametic);
	maketic = neededtic;

	ticcmd_oldangleturn[0] = players[consoleplayer].oldrelangleturn;
	P_ForceLocalAngle(&players[consoleplayer], (angle_t)(players[consoleplayer].angleturn << 16));
	if (splitscreen)
	{
		ticcmd_oldangleturn[1] = players[secondarydisplayplayer].oldrelangleturn;
		P_ForceLocalAngle(&players[secondarydisplayplayer], (angle_t)(players[secondarydisplayplayer].angleturn << 16));
	}

	camera.subsector = R_PointInSubsector(camera.x, camera.y);
	camera2.subsector = R_PointInSubsector(camera2.x, camera2.y);

	cl_redownloadinggamestate = false;

	CONS_Printf(M_GetText("Game state reloaded\n"));
}

void Command_ResendGamestate(void)
{
	SINT8 playernum;

	if (COM_Argc() == 1)
	{
		CONS_Printf(M_GetText("resendgamestate <playername/playernum>: resend the game state to a player\n"));
		return;
	}
	else if (client)
	{
		CONS_Printf(M_GetText("Only the server can use this.\n"));
		return;
	}

	playernum = nametonum(COM_Argv(1));
	if (playernum == -1 || playernum == 0)
		return;

	const SINT8 node = playernode[playernum];
	const INT16 checksum = consistancy[gametic % BACKUPTICS];
	const UINT64 report_id = D_WriteConsistencyReport("server-manual-resend", gametic, node,
		checksum, checksum, "host requested a replacement game state through resendgamestate");
	if (!SV_SendResyncNotice(node, report_id))
	{
		CONS_Alert(CONS_ERROR, M_GetText("A problem occurred, please try again.\n"));
		return;
	}
}

void PT_CanReceiveGamestate(SINT8 node)
{
	if (client || netnodes[node].sendingsavegame)
		return;

	CONS_Printf(M_GetText("Resending game state to %s...\n"), player_names[netnodes[node].player]);

	SV_SendSaveGame(node, true); // Resend a complete game state
	netnodes[node].resendingsavegame = true;
}

void PT_ReceivedGamestate(SINT8 node)
{
	if (host_resyncs[node].payload_id[0])
		SV_EndResyncTracking(node, "client_acknowledged");
	netnodes[node].sendingsavegame = false;
	netnodes[node].resendingsavegame = false;
	netnodes[node].savegameresendcooldown = I_GetTime() + 5 * TICRATE;
}

void PT_WillResendGamestate(SINT8 node)
{
	char tmpsave[256];

	if (server || cl_redownloadinggamestate)
		return;




	client_resync.report_id = D_WriteConsistencyReport("client-resync-notice", gametic, node,
		consistancy[gametic%BACKUPTICS], consistancy[gametic%BACKUPTICS],
		"host requested a replacement game state");

	// Send back a PT_CANRECEIVEGAMESTATE packet to the server
	// so they know they can start sending the game state
	client_resync.started = I_GetPreciseTime();
	netbuffer->packettype = PT_CANRECEIVEGAMESTATE;
	if (!HSendPacket(servernode, true, 0, 0))
	{
		CONS_Alert(CONS_WARNING, "Resync request could not be sent on the reliable channel.\n");
		WriteResyncTransfer(&client_resync, node, "ready_reply_failed");
		memset(&client_resync, 0, sizeof client_resync);
		return;
	}
	WriteResyncTransfer(&client_resync, node, "ready_reply_sent");

	CONS_Printf(M_GetText("Reloading game state...\n"));

	sprintf(tmpsave, "%s" PATHSEP TMPSAVENAME, srb2home);

	// Don't get a corrupt savegame error because tmpsave already exists
	if (FIL_FileExists(tmpsave) && unlink(tmpsave) == -1)
		I_Error("Can't delete %s\n", tmpsave);

	CL_PrepareDownloadSaveGame(tmpsave);

	cl_redownloadinggamestate = true;
}
