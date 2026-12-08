static void M_DrawAddonPresets(void);
static boolean M_FreeAddonPresets(void);
static void M_SaveAddonPreset(INT32 choice);
static void M_LoadAddonPreset(INT32 choice);

static menu_t MISC_AddonPresetsDef =
{
	MN_AD_MAIN, NULL, 0, &MISC_AddonsDef, NULL,
	M_DrawAddonPresets, 28, 30, 0, M_FreeAddonPresets
};

typedef struct
{
	char *path;
	char label[MAXSTRINGLENGTH + 1];
} addon_preset_t;

static addon_preset_t *addon_presets;
static size_t num_addon_presets, addon_preset_capacity;
static char restart_preset[MAX_WADPATH];

enum { PRESET_NAME, PRESET_SAVE, PRESET_LIST_HEADER, PRESET_FIRST_FILE };

static boolean M_FreeAddonPresets(void)
{
	for (size_t i = 0; i < num_addon_presets; i++)
		Z_Free(addon_presets[i].path);
	Z_Free(addon_presets);
	Z_Free(MISC_AddonPresetsDef.menuitems);
	addon_presets = NULL;
	MISC_AddonPresetsDef.menuitems = NULL;
	num_addon_presets = addon_preset_capacity = 0;
	return true;
}

static void M_CollectAddonPreset(const char *path, const char *name)
{
	addon_preset_t *preset;
	const char *configName = strrchr(configfile, PATHSEP[0]);
	configName = configName ? configName + 1 : configfile;

	if (!stricmp(name, configName) || !stricmp(name, "config.cfg")
		|| !stricmp(name, "dconfig.cfg") || !stricmp(name, "autoexec.cfg")
		|| !stricmp(name, "adedserv.cfg") || strpbrk(path, "\"\r\n"))
		return;
	if (!D_IsPathAllowed(path) || num_addon_presets >= (UINT16_MAX - 35) / 5)
		return;
	for (size_t i = 0; i < num_addon_presets; i++)
	{
		const char *other = strrchr(addon_presets[i].path, PATHSEP[0]);
		if (other && !stricmp(name, other + 1))
			return;
	}

	if (num_addon_presets == addon_preset_capacity)
	{
		addon_preset_capacity = addon_preset_capacity ? addon_preset_capacity * 2 : 16;
		addon_presets = Z_Realloc(addon_presets, sizeof *addon_presets * addon_preset_capacity, PU_STATIC, NULL);
	}
	preset = &addon_presets[num_addon_presets++];
	preset->path = Z_StrDup(path);
	strlcpy(preset->label, name, sizeof preset->label);
	for (char *c = preset->label; *c; c++)
		if ((UINT8)*c < 32 || (UINT8)*c >= 127)
			*c = '?';
	if (strlen(name) >= sizeof preset->label)
		memcpy(preset->label + sizeof preset->label - sizeof "...", "...", sizeof "...");
}

static int M_CompareAddonPresets(const void *a, const void *b)
{
	const addon_preset_t *first = a, *second = b;
	return stricmp(first->label, second->label);
}

static void M_OpenAddonPresets(void)
{
	menuitem_t *items;
	char directory[MAX_WADPATH];
	INT16 selected = currentMenu == &MISC_AddonPresetsDef ? itemOn : PRESET_NAME;
	M_FreeAddonPresets();

	if (snprintf(directory, sizeof directory, "%s" PATHSEP "presets", srb2home) < (int)sizeof directory)
		FIL_VisitConfigFiles(directory, M_CollectAddonPreset);
	FIL_VisitConfigFiles(srb2home, M_CollectAddonPreset);
	if (stricmp(srb2path, srb2home))
		FIL_VisitConfigFiles(srb2path, M_CollectAddonPreset);
	if (num_addon_presets > 1)
		qsort(addon_presets, num_addon_presets, sizeof *addon_presets, M_CompareAddonPresets);

	MISC_AddonPresetsDef.numitems = (INT16)(num_addon_presets ? PRESET_FIRST_FILE + num_addon_presets : PRESET_LIST_HEADER);
	items = Z_Calloc(sizeof *items * MISC_AddonPresetsDef.numitems, PU_STATIC, NULL);
	items[PRESET_NAME] = (menuitem_t){IT_STRING|IT_CVAR|IT_CV_STRING, NULL, "Preset Name", &cv_addonpresetname, 0};
	items[PRESET_SAVE] = (menuitem_t){IT_STRING|IT_CALL, NULL, "Save Loaded Add-ons", M_SaveAddonPreset, 15};
	if (num_addon_presets)
		items[PRESET_LIST_HEADER] = (menuitem_t){IT_HEADER, NULL, "Load Preset", NULL, 25};
	for (size_t i = 0; i < num_addon_presets; i++)
		items[PRESET_FIRST_FILE+i] = (menuitem_t){IT_STRING|IT_CALL, NULL, addon_presets[i].label,
			M_LoadAddonPreset, (UINT16)(31 + i * 5)};

	MISC_AddonPresetsDef.menuitems = items;
	MISC_AddonPresetsDef.lastOn = selected;
	M_SetupNextMenu(&MISC_AddonPresetsDef);
}

static void M_DrawAddonPresets(void)
{
	V_DrawCenteredString(BASEVIDWIDTH / 2, 10, V_YELLOWMAP, "ADD-ON PRESETS");
	M_DrawGenericScrollMenu();
}

static FILE *M_CreateAddonPreset(const char *path)
{
#ifdef _WIN32
	const int fd = _open(path, _O_CREAT|_O_EXCL|_O_WRONLY|_O_BINARY, _S_IREAD|_S_IWRITE);
	FILE *file;
	if (fd < 0)
		return NULL;

	file = _fdopen(fd, "wb");
	if (!file)
	{
		const int reason = errno;
		_close(fd);
		remove(path);
		errno = reason;
	}
	return file;
#else
	return fopen(path, "wbx");
#endif
}

static void M_SaveAddonPreset(INT32 choice)
{
	const char *name = cv_addonpresetname.string;
	char directory[MAX_WADPATH], path[MAX_WADPATH];
	char script[COM_BUF_SIZE];
	size_t used = 0;
	size_t len = strlen(name);
	FILE *file;
	boolean written;
	(void)choice;

	if (!len || name[0] == ' ' || name[len - 1] == ' '
		|| name[strspn(name, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz _-")])
	{
		M_StartMessage(M_GetText("Enter a preset name using letters,\nnumbers, spaces, hyphens or underscores."), NULL, MM_NOTHING);
		return;
	}
	if (numwadfiles <= firstaddonwad)
	{
		M_StartMessage(M_GetText("Load some add-ons before saving a preset."), NULL, MM_NOTHING);
		return;
	}

	for (UINT16 i = firstaddonwad; i < numwadfiles; i++)
	{
		const boolean folder = wadfiles[i]->type == RET_FOLDER;
		const char *filename = folder ? wadfiles[i]->path : wadfiles[i]->filename;
		int length;
		if (!filename || !*filename || !D_IsPathAllowed(filename)
			|| strpbrk(filename, "\";\r\n") || strlen(filename) >= MAX_WADPATH)
		{
			M_StartMessage(M_GetText("An add-on has a path that cannot be\nloaded from a preset."), NULL, MM_NOTHING);
			return;
		}
		length = snprintf(script + used, sizeof script - used, "%s \"%s\"\n",
			folder ? "addfolder" : "addfile", filename);
		if (length < 0 || used + (size_t)length >= sizeof script - 4)
		{
			M_StartMessage(M_GetText("This loadout is too large for one preset."), NULL, MM_NOTHING);
			return;
		}
		used += (size_t)length;
	}

	if (snprintf(directory, sizeof directory, "%s" PATHSEP "presets", srb2home) >= (int)sizeof directory
		|| snprintf(path, sizeof path, "%s" PATHSEP "%s.cfg", directory, name) >= (int)sizeof path)
	{
		M_StartMessage(M_GetText("The preset path is too long."), NULL, MM_NOTHING);
		return;
	}
	I_mkdir(directory, 0755);
	file = M_CreateAddonPreset(path);
	if (!file)
	{
		M_StartMessage(errno == EEXIST
			? M_GetText("That preset name is already in use.")
			: M_GetText("Could not create the preset."), NULL, MM_NOTHING);
		return;
	}
	written = fwrite(script, 1, used, file) == used;
	if (fclose(file) != 0)
		written = false;
	if (!written)
	{
		remove(path);
		M_StartMessage(M_GetText("Could not finish saving the preset."), NULL, MM_NOTHING);
		return;
	}

	CONS_Printf(M_GetText("Saved add-on preset %s\n"), path);
	refreshdirmenu |= REFRESHDIR_NORMAL;
	M_OpenAddonPresets();
	S_StartSound(NULL, sfx_strpst);
}

static void M_RestartPresetResponse(INT32 key)
{
	if (key != 'y' && key != KEY_ENTER)
		return;
#ifdef HAVE_SDL
	if (I_RestartForPreset(restart_preset))
		I_Quit();
#endif
	stopstopmessage = true;
	M_StartMessage(M_GetText("Could not restart SRB2 to load this preset."), NULL, MM_NOTHING);
}

static void M_LoadAddonPreset(INT32 choice)
{
	const char *path = addon_presets[choice - PRESET_FIRST_FILE].path;
	struct stat fileinfo;

	if (stat(path, &fileinfo) != 0 || !S_ISREG(fileinfo.st_mode) || fileinfo.st_size <= 0)
	{
		M_StartMessage(M_GetText("Could not read this preset."), NULL, MM_NOTHING);
		return;
	}
	if (fileinfo.st_size >= COM_BUF_SIZE - 4)
	{
		M_StartMessage(M_GetText("This CFG is too large to run as a preset."), NULL, MM_NOTHING);
		return;
	}
	if (numwadfiles > firstaddonwad || Playing() || netgame || demoplayback)
	{
		strlcpy(restart_preset, path, sizeof restart_preset);
		M_StartMessage(M_GetText("Restart SRB2 to load this preset\nfrom a fresh session?\n\nEnter to restart, Esc to cancel"), M_RestartPresetResponse, MM_YESNO);
		return;
	}
	if (COM_ExecFile(path, 0, false))
	{
		closefilemenu(true);
		M_ClearMenus(true);
	}
	else
		M_StartMessage(M_GetText("Could not run this preset."), NULL, MM_NOTHING);
}
