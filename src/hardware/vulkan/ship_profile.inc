// A single timer around the same display call in both renderer runs.
static FILE *ship_profile_output;
static const char *ship_profile_snapshots;
static UINT32 ship_profile_last_snap;
static precise_t ship_previous_frame;
static UINT32 ship_previous_view;

static void ShipProfile_Init(void)
{
	static boolean initialized;
	if (initialized)
		return;
	initialized = true;
	const char *file = getenv("SRB2_SHIPPROFILE_FILE");
	ship_profile_snapshots = getenv("SRB2_SHIPPROFILE_SNAPDIR");
	if (file)
	{
		ship_profile_output = fopen(file, "w");
		if (!ship_profile_output)
			I_Error("Couldn't open ship frame timing file");
		setvbuf(ship_profile_output, NULL, _IOFBF, 1024 * 1024);
		fputs("view,tic,width,height,display_ms,frame_ms,batched_draws\n", ship_profile_output);
	}
}

static void ShipProfile_Frame(precise_t start, precise_t finish, UINT64 precision)
{
	if ((!ship_profile_output && !ship_profile_snapshots) || gamestate != GS_LEVEL
		|| gamemap != 769 || leveltime < 140 || leveltime >= 840)
		return;
	const UINT32 view = 1 + (leveltime - 140) / 140;
	const UINT32 phase = (leveltime - 140) % 140;
	if (ship_profile_snapshots && phase >= 35 && ship_profile_last_snap != view)
	{
		char path[1024];
		snprintf(path, sizeof path, "%s/Ship view %u.png", ship_profile_snapshots, view);
		if (!HWR_Screenshot(path))
			I_Error("Couldn't capture ship test screenshot");
		ship_profile_last_snap = view;
	}
	if (ship_profile_output && phase >= 49 && phase <= 131 && ship_previous_view == view)
		fprintf(ship_profile_output, "%u,%u,%d,%d,%.5f,%.5f,%d\n", view, leveltime, vid.width, vid.height,
			1000.0 * (finish - start) / precision, 1000.0 * (finish - ship_previous_frame) / precision,
			ps_hw_numcalls.value.i);
	ship_previous_frame = finish;
	ship_previous_view = view;
}

