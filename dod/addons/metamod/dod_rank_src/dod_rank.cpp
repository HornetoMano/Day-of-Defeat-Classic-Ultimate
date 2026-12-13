// dod_rank.cpp - Day of Defeat 1.3 ranks & levels MetaMod plugin
//
// Persistent XP / rank / level system for GoldSrc (Day of Defeat):
//  - XP for kills (+kill streak bonus), deaths tracked, play-time XP.
//  - 20 levels with military ranks (Recruta -> Lenda da Guerra).
//  - Level-up: heal to full + announcement (server log + client echo).
//  - Database: <gamedir>/addons/metamod/ranks.dat (text, one line/entry),
//    keyed by SteamID (humans) or BOT:<name> (fake clients).
//  - Persistence (v1.2): listen-server auth can flap between
//    STEAM_0:... and STEAM_ID_LAN/PENDING (NAME: fallback) across
//    sessions; humans are re-bound by name to their STEAM entry and
//    migrated when the real auth arrives, so XP never splits into
//    two entries. Saves are atomic (tmp+rename), flushed within 2s
//    of any change, on disconnect, on map end (ServerDeactivate,
//    incl. partial-minute time XP) and on plugin detach.
//  - Client commands (typed in game console): rank, level, xp, ranks, top
//  - Server commands: dod_rank, dod_rank_save, dod_rank_reset,
//    dod_rank_setxp <player#> <xp>, dod_rank_addxp <player#> <xp>,
//    dod_rank_killxp <n>, dod_rank_timexp <n>, dod_rank_on/off
//
// Kill attribution: polls death transitions in PlayerPostThink and
// resolves the killer from the victim's dmg_inflictor chain
// (inflictor player, or inflictor->owner player for thrown weapons).

#include <extdll.h>
#include <meta_api.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#if defined(WIN32) || defined(_WIN32)
#include <io.h>				// _commit(), _fileno()
#else
#include <unistd.h>			// fsync()
#endif

extern enginefuncs_t g_engfuncs;
extern globalvars_t *gpGlobals;

void UTIL_LogPrintf(const char *fmt, ...)
{
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (g_engfuncs.pfnAlertMessage)
		g_engfuncs.pfnAlertMessage(at_logged, "%s\n", buf);
}

meta_globals_t *gpMetaGlobals;
gamedll_funcs_t *gpGamedllFuncs;
mutil_funcs_t *gpMetaUtilFuncs;

// ------------------------------------------------------------------ config
static int   g_enabled  = 1;
static int   g_killXP   = 100;
static int   g_timeXP   = 2;		// XP per minute alive
static int   g_streakXP = 50;		// bonus when streak >= 3
static float g_lastSave = 0;
static int   g_dirty    = 0;		// unsaved XP/kills/deaths/playtime changes
static int   g_loaded   = 0;
static int   g_msgPrinted = 0;

// ------------------------------------------------------------------ ranks
static const char *g_rankNames[21] = {
	"",                                     // 0 unused
	"Recruta",                              // 1
	"Soldado",                              // 2
	"Soldado de Primeira Classe",           // 3
	"Cabo",                                 // 4
	"Terceiro Sargento",                    // 5
	"Segundo Sargento",                     // 6
	"Primeiro Sargento",                    // 7
	"Subtenente",                           // 8
	"Aspirante",                            // 9
	"Segundo-Tenente",                      // 10
	"Primeiro-Tenente",                     // 11
	"Capitao",                              // 12
	"Major",                                // 13
	"Tenente-Coronel",                      // 14
	"Coronel",                              // 15
	"General de Brigada",                   // 16
	"General de Divisao",                   // 17
	"General de Exercito",                  // 18
	"Marechal",                             // 19
	"Lenda da Guerra",                      // 20 (cap)
};
#define RANK_MAX_LEVEL 20

// XP needed to go from level L to L+1 (L>=1), and cumulative XP for level L.
static int XPForNext(int level) { return 400 + 200 * (level - 1); }
static long CumXPForLevel(int level)
{
	long cum = 0;
	for (int l = 1; l < level; l++)
		cum += XPForNext(l);
	return cum;
}
static int LevelForXP(long xp)
{
	int lvl = 1;
	while (lvl < RANK_MAX_LEVEL && xp >= CumXPForLevel(lvl + 1))
		lvl++;
	return lvl;
}
static const char *RankName(int level)
{
	if (level < 1) level = 1;
	if (level > RANK_MAX_LEVEL) level = RANK_MAX_LEVEL;
	return g_rankNames[level];
}

// ------------------------------------------------------------------ database
#define RANK_MAX_ENTRIES 512
#define RANK_MAX_PLAYERS 33
struct RankEntry {
	char key[64];
	char name[64];
	long xp;
	int  kills;
	int  deaths;
	int  bestStreak;
	long playtime;	// seconds
};
static RankEntry g_db[RANK_MAX_ENTRIES];
static int g_dbCount = 0;

struct SlotState {
	int entry;		// index into g_db, -1 = unbound
	int wasAlive;
	int streak;		// current kill streak (in-memory)
	float playAccum;
	float lastTime;
	int announced;
	int isBot;
	char lastName[64];
};
static SlotState g_slots[RANK_MAX_PLAYERS];

static void RankLog(const char *fmt, ...)
{
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (gpMetaUtilFuncs && gpMetaUtilFuncs->pfnLogConsole)
		LOG_CONSOLE(PLID, "[DOD-RANK] %s", buf);
	else if (g_engfuncs.pfnServerPrint)
		g_engfuncs.pfnServerPrint(buf);
}

static void RankPath(char *out, size_t outSize)
{
	char gamedir[256];
	gamedir[0] = '\0';
	if (g_engfuncs.pfnGetGameDir)
		g_engfuncs.pfnGetGameDir(gamedir);
	snprintf(out, outSize, "%s/addons/metamod/ranks.dat", gamedir);
}

static void SanitizeName(const char *in, char *out, size_t outSize)
{
	size_t j = 0;
	for (size_t i = 0; in && in[i] && j + 1 < outSize; i++) {
		char c = in[i];
		if (c == ' ' || c == '"' || c == '\n' || c == '\t' || c == '=')
			c = '_';
		out[j++] = c;
	}
	out[j] = '\0';
}

static int FindEntry(const char *key)
{
	for (int i = 0; i < g_dbCount; i++)
		if (!strcmp(g_db[i].key, key))
			return i;
	return -1;
}

static int EnsureEntry(const char *key, const char *name)
{
	int idx = FindEntry(key);
	if (idx >= 0) {
		if (name && name[0])
			strncpy(g_db[idx].name, name, sizeof(g_db[idx].name) - 1);
		return idx;
	}
	if (g_dbCount >= RANK_MAX_ENTRIES) {
		RankLog("database full (%d entries), cannot add %s", RANK_MAX_ENTRIES, key);
		return -1;
	}
	idx = g_dbCount++;
	memset(&g_db[idx], 0, sizeof(RankEntry));
	strncpy(g_db[idx].key, key, sizeof(g_db[idx].key) - 1);
	SanitizeName(name ? name : key, g_db[idx].name, sizeof(g_db[idx].name));
	g_dirty = 1;
	return idx;
}

// Remove entry e, keeping every bound slot pointing at the right entry.
static void DeleteEntryAt(int e)
{
	if (e < 0 || e >= g_dbCount)
		return;
	memmove(&g_db[e], &g_db[e + 1], (g_dbCount - e - 1) * sizeof(RankEntry));
	g_dbCount--;
	g_dirty = 1;
	for (int i = 0; i < RANK_MAX_PLAYERS; i++) {
		if (g_slots[i].entry == e)
			g_slots[i].entry = -1;
		else if (g_slots[i].entry > e)
			g_slots[i].entry--;
	}
}

static int IsRealSteamKey(const char *key)
{
	return key && !strncmp(key, "STEAM_", 6) &&
		key[6] >= '0' && key[6] <= '9' &&
		strcmp(key, "STEAM_ID_LAN") && strcmp(key, "STEAM_ID_PENDING");
}

// Human entry for a player name (SteamID entry preferred over the
// NAME: fallback created while auth was pending/LAN).
static int FindHumanEntryByName(const char *cleanName)
{
	int fallback = -1;
	for (int i = 0; i < g_dbCount; i++) {
		if (!strncmp(g_db[i].key, "BOT:", 4))
			continue;
		if (strcmp(g_db[i].name, cleanName))
			continue;
		if (IsRealSteamKey(g_db[i].key))
			return i;
		if (fallback < 0)
			fallback = i;
	}
	return fallback;
}

static void SaveDBInternal(int verbose);	// fwd (used by LoadDB merge)

// Merge split identities for the same human name (e.g. progress recorded
// under STEAM_ID_LAN in one session and STEAM_0:... in another). Never
// merges two distinct STEAM_0/1 ids, and never bot (BOT:) entries.
static int MergeDuplicateIdentities(void)
{
	int merged = 0;
	for (int i = 0; i < g_dbCount; i++) {
		if (!strncmp(g_db[i].key, "BOT:", 4))
			continue;
		int iSteam = (!strncmp(g_db[i].key, "STEAM_", 6) &&
			      g_db[i].key[6] >= '0' && g_db[i].key[6] <= '9');
		for (int j = i + 1; j < g_dbCount; ) {
			if (!strncmp(g_db[j].key, "BOT:", 4) ||
			    strcmp(g_db[i].name, g_db[j].name)) { j++; continue; }
			int jSteam = (!strncmp(g_db[j].key, "STEAM_", 6) &&
				      g_db[j].key[6] >= '0' && g_db[j].key[6] <= '9');
			if (iSteam && jSteam) { j++; continue; }
			int surv = jSteam ? j : i;
			int dead = (surv == i) ? j : i;
			g_db[surv].xp += g_db[dead].xp;
			g_db[surv].kills += g_db[dead].kills;
			g_db[surv].deaths += g_db[dead].deaths;
			g_db[surv].playtime += g_db[dead].playtime;
			if (g_db[dead].bestStreak > g_db[surv].bestStreak)
				g_db[surv].bestStreak = g_db[dead].bestStreak;
			RankLog("merged duplicate identity %s into %s (name '%s')",
				g_db[dead].key, g_db[surv].key, g_db[surv].name);
			memmove(&g_db[dead], &g_db[dead + 1],
				(g_dbCount - dead - 1) * sizeof(RankEntry));
			g_dbCount--;
			merged++;
			g_dirty = 1;
			if (dead < i) i--;	// survivor shifted; rescan from survivor
			// do not advance j: next entry shifted into j (or i)
			if (surv == j) j = i + 1;
		}
	}
	if (merged)
		RankLog("merged %d duplicate identitie(s), %d entries remain", merged, g_dbCount);
	return merged;
}

static void LoadDB(void)
{
	char path[512];
	RankPath(path, sizeof(path));
	FILE *f = fopen(path, "r");
	g_dbCount = 0;
	g_loaded = 1;
	if (!f) {
		RankLog("no database yet (%s), starting fresh", path);
		g_dirty = 0;
		return;
	}
	char line[512];
	while (fgets(line, sizeof(line), f)) {
		if (line[0] == '#' || line[0] == '\n' || line[0] == '\r')
			continue;
		// Format: "KEY" name=.. xp=.. kills=.. deaths=.. beststreak=.. playtime=..
		char key[64] = "";
		if (sscanf(line, "\"%63[^\"]\"", key) != 1)
			continue;
		int idx = EnsureEntry(key, "");
		if (idx < 0)
			break;
		// token scan for key=value pairs after the quoted key
		char *p = strchr(line, '"');
		if (p) p = strchr(p + 1, '"');
		if (!p) continue;
		p++;
		char tok[128];
		while (*p) {
			while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
			if (!*p) break;
			int t = 0;
			while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' &&
			       t < (int)sizeof(tok) - 1)
				tok[t++] = *p++;
			tok[t] = '\0';
			char *eq = strchr(tok, '=');
			if (!eq) continue;
			*eq = '\0';
			const char *val = eq + 1;
			if (!strcmp(tok, "name"))
				strncpy(g_db[idx].name, val, sizeof(g_db[idx].name) - 1);
			else if (!strcmp(tok, "xp"))
				g_db[idx].xp = atol(val);
			else if (!strcmp(tok, "kills"))
				g_db[idx].kills = atoi(val);
			else if (!strcmp(tok, "deaths"))
				g_db[idx].deaths = atoi(val);
			else if (!strcmp(tok, "beststreak"))
				g_db[idx].bestStreak = atoi(val);
			else if (!strcmp(tok, "playtime"))
				g_db[idx].playtime = atol(val);
		}
	}
	fclose(f);
	int merged = MergeDuplicateIdentities();
	RankLog("loaded %d entries from %s", g_dbCount, path);
	if (merged > 0)
		SaveDBInternal(1);	// persist the merge right away (no split entries)
	g_dirty = 0;			// on-disk state == in-memory state after load
}

// Atomic save: write ranks.dat.tmp, fsync, rename over ranks.dat.
// A crash/segfault mid-save can never truncate the real database,
// so levels survive even if the match ends abruptly.
static void SaveDBInternal(int verbose)
{
	if (!g_loaded)
		LoadDB();
	char path[512];
	RankPath(path, sizeof(path));
	char tmp[560];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *f = fopen(tmp, "w");
	if (!f) {
		RankLog("ERROR: cannot write %s", tmp);
		return;
	}
	fprintf(f, "# dod_rank v1 - Day of Defeat ranks/levels database\n");
	fprintf(f, "# generated by dod_rank_mm.so - edit with care\n");
	for (int i = 0; i < g_dbCount; i++) {
		fprintf(f, "\"%s\" name=%s xp=%ld kills=%d deaths=%d beststreak=%d playtime=%ld\n",
			g_db[i].key, g_db[i].name, g_db[i].xp, g_db[i].kills,
			g_db[i].deaths, g_db[i].bestStreak, g_db[i].playtime);
	}
	fflush(f);
#if defined(WIN32) || defined(_WIN32)
	_commit(_fileno(f));
#else
	fsync(fileno(f));
#endif
	fclose(f);
	if (rename(tmp, path) != 0) {
		RankLog("ERROR: cannot rename %s -> %s", tmp, path);
		remove(tmp);
		return;
	}
	g_lastSave = gpGlobals ? gpGlobals->time : 0;
	g_dirty = 0;
	if (verbose)
		RankLog("saved %d entries to %s", g_dbCount, path);
}

static void SaveDB(void)
{
	SaveDBInternal(1);
}

// ------------------------------------------------------------------ identity
static int IsPlayerEdict(edict_t *ent)
{
	if (!ent || !g_engfuncs.pfnIndexOfEdict || !g_engfuncs.pfnSzFromIndex)
		return 0;
	int idx = g_engfuncs.pfnIndexOfEdict(ent);
	if (idx < 1 || idx >= RANK_MAX_PLAYERS)
		return 0;
	const char *cn = g_engfuncs.pfnSzFromIndex(ent->v.classname);
	return cn && !strcmp(cn, "player");
}

static void PlayerIdentity(edict_t *ent, char *key, size_t keySize,
			   char *name, size_t nameSize, int *isBot)
{
	const char *netname = g_engfuncs.pfnSzFromIndex ?
		g_engfuncs.pfnSzFromIndex(ent->v.netname) : "";
	*isBot = (ent->v.flags & FL_FAKECLIENT) ? 1 : 0;
	snprintf(name, nameSize, "%s", netname ? netname : "");
	if (*isBot) {
		snprintf(key, keySize, "BOT:%s", name);
		return;
	}
	const char *auth = NULL;
	if (g_engfuncs.pfnGetPlayerAuthId)
		auth = g_engfuncs.pfnGetPlayerAuthId(ent);
	if (auth && auth[0] && !strncmp(auth, "STEAM_", 6) &&
	    strcmp(auth, "STEAM_ID_LAN") && strcmp(auth, "STEAM_ID_PENDING")) {
		snprintf(key, keySize, "%s", auth);
	} else {
		snprintf(key, keySize, "NAME:%s", name);
	}
}

static int BindSlot(int idx, edict_t *ent)
{
	char key[64], name[64];
	int isBot = 0;
	PlayerIdentity(ent, key, sizeof(key), name, sizeof(name), &isBot);
	char cleanName[64];
	SanitizeName(name, cleanName, sizeof(cleanName));
	int e = -1;
	int byName = 0;
	if (!isBot && !IsRealSteamKey(key)) {
		// Auth pending/LAN: reuse this human's existing entry by name
		// (STEAM_ entry preferred) instead of splitting XP into a
		// second NAME: entry that looks "reset" next match.
		e = FindHumanEntryByName(cleanName);
		byName = (e >= 0);
	}
	if (e < 0)
		e = EnsureEntry(key, cleanName);
	if (e >= 0) {
		g_slots[idx].entry = e;
		g_slots[idx].isBot = isBot;
		g_slots[idx].announced = 0;
		strncpy(g_slots[idx].lastName, name, sizeof(g_slots[idx].lastName) - 1);
		RankLog("player %d '%s' -> %s%s (lvl %d %s, xp %ld)",
			idx, name, g_db[e].key, byName ? " (by name, auth pending/LAN)" : "",
			LevelForXP(g_db[e].xp), RankName(LevelForXP(g_db[e].xp)),
			g_db[e].xp);
	}
	return e;
}

// Auth can become real (or flap back to LAN) after the first bind,
// e.g. ClientPutInServer fires while SteamID is still pending.
// Re-check every think and migrate NAME: -> STEAM_ without losing XP.
static void RebindIfIdentityChanged(int idx, edict_t *ent)
{
	SlotState *st = &g_slots[idx];
	if (st->entry < 0 || st->entry >= g_dbCount)
		return;
	char key[64], name[64];
	int isBot = 0;
	PlayerIdentity(ent, key, sizeof(key), name, sizeof(name), &isBot);
	if (isBot)
		return;
	char cleanName[64];
	SanitizeName(name, cleanName, sizeof(cleanName));
	int cur = st->entry;
	char curKey[64];
	strncpy(curKey, g_db[cur].key, sizeof(curKey) - 1);
	curKey[sizeof(curKey) - 1] = '\0';

	if (!strcmp(key, curKey)) {
		if (name[0] && strcmp(g_db[cur].name, cleanName)) {
			strncpy(g_db[cur].name, cleanName, sizeof(g_db[cur].name) - 1);
			g_dirty = 1;
		}
		strncpy(st->lastName, name, sizeof(st->lastName) - 1);
		return;
	}
	int curReal = IsRealSteamKey(key);
	int boundReal = IsRealSteamKey(curKey);
	if (curReal && !boundReal) {
		int surv = FindEntry(key);
		if (surv < 0) {
			// No STEAM entry yet: upgrade this entry's key in place.
			strncpy(g_db[cur].key, key, sizeof(g_db[cur].key) - 1);
			g_dirty = 1;
			strncpy(st->lastName, name, sizeof(st->lastName) - 1);
			RankLog("player %d identity upgraded %s -> %s (xp %ld kept)",
				idx, curKey, key, g_db[cur].xp);
			SaveDBInternal(0);
			return;
		}
		if (surv == cur)
			return;
		// Fold the fallback entry into the real STEAM entry.
		g_db[surv].xp += g_db[cur].xp;
		g_db[surv].kills += g_db[cur].kills;
		g_db[surv].deaths += g_db[cur].deaths;
		g_db[surv].playtime += g_db[cur].playtime;
		if (g_db[cur].bestStreak > g_db[surv].bestStreak)
			g_db[surv].bestStreak = g_db[cur].bestStreak;
		strncpy(g_db[surv].name, cleanName, sizeof(g_db[surv].name) - 1);
		RankLog("player %d identity %s merged into %s (xp %ld kept)",
			idx, curKey, key, g_db[surv].xp);
		DeleteEntryAt(cur);	// also fixes st->entry via slot adjust
		strncpy(st->lastName, name, sizeof(st->lastName) - 1);
		SaveDBInternal(0);
		return;
	}
	if (!curReal && boundReal) {
		// Flapped back to LAN/PENDING: keep the stable STEAM binding.
		strncpy(st->lastName, name, sizeof(st->lastName) - 1);
		return;
	}
	// Different real account in the same slot, or renamed while on a
	// NAME: fallback: bind to the current identity, do not merge.
	int ne = curReal ? EnsureEntry(key, cleanName)
			 : FindHumanEntryByName(cleanName);
	if (ne < 0)
		ne = EnsureEntry(key, cleanName);
	if (ne >= 0) {
		RankLog("player %d identity changed %s -> %s (rebound, not merged)",
			idx, curKey, g_db[ne].key);
		st->entry = ne;
	}
	strncpy(st->lastName, name, sizeof(st->lastName) - 1);
}

static void ClientEcho(edict_t *ent, const char *fmt, ...)
{
	if (!ent || !g_engfuncs.pfnClientCommand)
		return;
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	g_engfuncs.pfnClientCommand(ent, "echo %s\n", buf);
}

// Visible center-screen text via the standard TextMsg user message
// (dest 4 = HUD_PRINTCENTER). Falls back silently if unavailable.
static void RankCenterPrint(edict_t *ent, const char *fmt, ...)
{
	if (!ent || !g_engfuncs.pfnMessageBegin || !g_engfuncs.pfnWriteByte ||
	    !g_engfuncs.pfnWriteString)
		return;
	static int msgTextMsg = 0;
	if (!msgTextMsg) {
		int size = 0;
		int id = 0;
		if (gpMetaUtilFuncs && gpMetaUtilFuncs->pfnGetUserMsgID)
			id = GET_USER_MSG_ID(PLID, "TextMsg", &size);
		if (id <= 0 && g_engfuncs.pfnRegUserMsg)
			id = g_engfuncs.pfnRegUserMsg("TextMsg", -1);
		msgTextMsg = id;
		if (id > 0)
			RankLog("TextMsg user message id = %d", id);
	}
	if (msgTextMsg <= 0)
		return;
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	g_engfuncs.pfnMessageBegin(MSG_ONE, msgTextMsg, NULL, ent);
	g_engfuncs.pfnWriteByte(4);	// HUD_PRINTCENTER
	g_engfuncs.pfnWriteString(buf);
	g_engfuncs.pfnMessageEnd();
}

// ------------------------------------------------------------------ XP / level
static void AddXP(int slotIdx, long amount, int healOnLevelUp, const char *why)
{
	if (amount <= 0 || slotIdx < 1 || slotIdx >= RANK_MAX_PLAYERS)
		return;
	SlotState *st = &g_slots[slotIdx];
	if (st->entry < 0)
		return;
	RankEntry *e = &g_db[st->entry];
	int oldLevel = LevelForXP(e->xp);
	e->xp += amount;
	g_dirty = 1;
	int newLevel = LevelForXP(e->xp);
	if (newLevel > oldLevel) {
		edict_t *ent = g_engfuncs.pfnPEntityOfEntIndex ?
			g_engfuncs.pfnPEntityOfEntIndex(slotIdx) : NULL;
		RankLog("LEVEL UP: %s lvl %d->%d (%s) xp=%ld%s",
			e->name, oldLevel, newLevel, RankName(newLevel), e->xp,
			why ? " " : "", why ? why : "");
		if (ent) {
			ClientEcho(ent, "[DOD-RANK] Nivel %d! Agora voce e %s. (XP %ld)",
				   newLevel, RankName(newLevel), e->xp);
			RankCenterPrint(ent, "[DOD-RANK] Nivel %d - %s!", newLevel, RankName(newLevel));
			if (healOnLevelUp && ent->v.health > 0 && ent->v.deadflag == 0)
				ent->v.health = 100;
		}
		SaveDBInternal(0);	// level-ups hit disk immediately
	}
}

// Credit the partial minute still in playAccum (disconnect/map end):
// playtime seconds always, time-XP proportionally. Without this the
// last <60s of every match silently vanished from the totals.
static void FlushSlotTime(int idx)
{
	if (idx < 1 || idx >= RANK_MAX_PLAYERS)
		return;
	SlotState *st = &g_slots[idx];
	if (st->entry < 0 || st->entry >= g_dbCount) {
		st->playAccum = 0;
		return;
	}
	if (st->playAccum >= 1.0f) {
		g_db[st->entry].playtime += (long)st->playAccum;
		g_dirty = 1;
		if (g_timeXP > 0) {
			long xp = (long)((st->playAccum / 60.0f) * (float)g_timeXP + 0.5f);
			if (xp > 0)
				AddXP(idx, xp, 0, "tempo-final");
		}
	}
	st->playAccum = 0;
}

static void FlushAllSlotsTime(void)
{
	for (int i = 1; i < RANK_MAX_PLAYERS; i++)
		FlushSlotTime(i);
}

static int ResolveKiller(edict_t *victim)
{
	edict_t *inf = victim->v.dmg_inflictor;
	for (int tries = 0; tries < 2 && inf; tries++) {
		if (inf != victim && IsPlayerEdict(inf))
			return g_engfuncs.pfnIndexOfEdict(inf);
		inf = inf->v.owner;
	}
	return 0;
}

static void OnPlayerDeath(int victimIdx, edict_t *victim)
{
	SlotState *vs = &g_slots[victimIdx];
	if (vs->entry >= 0) {
		g_db[vs->entry].deaths++;
		g_dirty = 1;
	}
	vs->streak = 0;

	int killerIdx = ResolveKiller(victim);
	if (killerIdx > 0 && killerIdx != victimIdx &&
	    killerIdx < RANK_MAX_PLAYERS) {
		SlotState *ks = &g_slots[killerIdx];
		edict_t *kent = g_engfuncs.pfnPEntityOfEntIndex ?
			g_engfuncs.pfnPEntityOfEntIndex(killerIdx) : NULL;
		if (kent && ks->entry < 0)
			BindSlot(killerIdx, kent);
		if (ks->entry >= 0) {
			RankEntry *ke = &g_db[ks->entry];
			ke->kills++;
			g_dirty = 1;
			ks->streak++;
			if (ks->streak > ke->bestStreak)
				ke->bestStreak = ks->streak;
			long award = g_killXP +
				(ks->streak >= 3 ? g_streakXP : 0);
			RankLog("%s eliminated %s (+%ld XP, streak %d, kills %d)",
				ke->name,
				vs->entry >= 0 ? g_db[vs->entry].name : "?",
				award, ks->streak, ke->kills);
			AddXP(killerIdx, award, 1, "kill");
			if (ks->streak >= 3 && kent)
				ClientEcho(kent, "[DOD-RANK] Sequencia de %d! (+%d XP)",
					   ks->streak, g_streakXP);
		}
	}
}

static void ShowOwnStats(edict_t *ent, int idx)
{
	SlotState *st = &g_slots[idx];
	if (st->entry < 0) {
		ClientEcho(ent, "[DOD-RANK] sem dados ainda (entre/jogue um pouco)");
		return;
	}
	RankEntry *e = &g_db[st->entry];
	int lvl = LevelForXP(e->xp);
	long curBase = CumXPForLevel(lvl);
	long need = (lvl >= RANK_MAX_LEVEL) ? 0 : XPForNext(lvl);
	RankLog("stats %s: lvl %d %s xp=%ld kills=%d deaths=%d beststreak=%d playtime=%lds",
		e->name, lvl, RankName(lvl), e->xp, e->kills, e->deaths,
		e->bestStreak, e->playtime);
	RankCenterPrint(ent, "[DOD-RANK] Nivel %d - %s (XP %ld)", lvl, RankName(lvl), e->xp);
	if (lvl >= RANK_MAX_LEVEL)
		ClientEcho(ent, "[DOD-RANK] Nivel %d %s | XP %ld (MAX) | K %d D %d | Melhor sequencia %d",
			   lvl, RankName(lvl), e->xp, e->kills, e->deaths, e->bestStreak);
	else
		ClientEcho(ent, "[DOD-RANK] Nivel %d %s | XP %ld (%ld/%ld p/ proximo) | K %d D %d | Sequencia %d",
			   lvl, RankName(lvl), e->xp, e->xp - curBase, need,
			   e->kills, e->deaths, st->streak);
}

static void ShowTop(edict_t *ent)
{
	// simple selection: print top 10 by xp via repeated max scan
	int shown = 0;
	ClientEcho(ent, "[DOD-RANK] Top jogadores:");
	for (int r = 0; r < 10 && shown < g_dbCount; r++) {
		int best = -1;
		for (int i = 0; i < g_dbCount; i++) {
			int taken = 0;
			// skip already shown by checking xp rank pass: O(n^2) fine for 512
			int rank = 0;
			for (int j = 0; j < g_dbCount; j++)
				if (g_db[j].xp > g_db[i].xp || (g_db[j].xp == g_db[i].xp && j < i))
					rank++;
			if (rank == r) { best = i; taken = 1; }
			(void)taken;
		}
		if (best < 0) break;
		RankEntry *e = &g_db[best];
		ClientEcho(ent, " %d. %s - Nivel %d %s (XP %ld, K %d D %d)",
			   r + 1, e->name, LevelForXP(e->xp),
			   RankName(LevelForXP(e->xp)), e->xp, e->kills, e->deaths);
		shown++;
	}
	if (!shown)
		ClientEcho(ent, " (nenhum jogador registrado)");
}

// ------------------------------------------------------------------ hooks
static void GameInit(void)
{
	if (g_engfuncs.pfnAddServerCommand) {
		extern void RankServerCmd(void);
		g_engfuncs.pfnAddServerCommand("dod_rank", RankServerCmd);
		g_engfuncs.pfnAddServerCommand("dod_rank_list", RankServerCmd);
		g_engfuncs.pfnAddServerCommand("dod_rank_save", RankServerCmd);
		g_engfuncs.pfnAddServerCommand("dod_rank_reset", RankServerCmd);
		g_engfuncs.pfnAddServerCommand("dod_rank_setxp", RankServerCmd);
		g_engfuncs.pfnAddServerCommand("dod_rank_addxp", RankServerCmd);
		g_engfuncs.pfnAddServerCommand("dod_rank_killxp", RankServerCmd);
		g_engfuncs.pfnAddServerCommand("dod_rank_timexp", RankServerCmd);
		g_engfuncs.pfnAddServerCommand("dod_rank_on", RankServerCmd);
		g_engfuncs.pfnAddServerCommand("dod_rank_off", RankServerCmd);
	}
	LoadDB();
	RankLog("loaded: killXP=%d timeXP/min=%d streakXP=%d enabled=%d",
		g_killXP, g_timeXP, g_streakXP, g_enabled);
	SET_META_RESULT(MRES_IGNORED);
}

static void ServerActivate(edict_t *pEdictList, int edictCount, int clientMax)
{
	(void)pEdictList; (void)edictCount; (void)clientMax;
	if (!g_loaded)
		LoadDB();
	FlushAllSlotsTime();	// previous map's partial minute, if any
	SaveDBInternal(0);
	g_lastSave = 0;		// gpGlobals->time resets per map
	for (int i = 0; i < RANK_MAX_PLAYERS; i++) {
		g_slots[i].entry = -1;
		g_slots[i].wasAlive = 0;
		g_slots[i].streak = 0;
		g_slots[i].playAccum = 0;
		g_slots[i].announced = 0;
		g_slots[i].lastTime = gpGlobals ? gpGlobals->time : 0;
	}
	if (g_engfuncs.pfnServerCommand && g_engfuncs.pfnServerExecute) {
		g_engfuncs.pfnServerCommand("exec addons/metamod/dod_rank.cfg\n");
		g_engfuncs.pfnServerExecute();
	}
	SET_META_RESULT(MRES_IGNORED);
}

static void ServerDeactivate(void)
{
	// Match ended / map changing: bank partial-minute time XP and
	// persist everything before the slots are reset.
	FlushAllSlotsTime();
	SaveDB();
	SET_META_RESULT(MRES_IGNORED);
}

static void ClientDisconnect(edict_t *pEntity)
{
	if (pEntity && g_engfuncs.pfnIndexOfEdict) {
		int idx = g_engfuncs.pfnIndexOfEdict(pEntity);
		if (idx > 0 && idx < RANK_MAX_PLAYERS) {
			FlushSlotTime(idx);
			g_slots[idx].entry = -1, g_slots[idx].wasAlive = 0,
			g_slots[idx].streak = 0;
		}
		SaveDBInternal(0);
	}
	SET_META_RESULT(MRES_IGNORED);
}

static void ClientPutInServer(edict_t *pEntity)
{
	if (pEntity && g_engfuncs.pfnIndexOfEdict) {
		int idx = g_engfuncs.pfnIndexOfEdict(pEntity);
		if (idx > 0 && idx < RANK_MAX_PLAYERS && g_slots[idx].entry < 0)
			BindSlot(idx, pEntity);
	}
	SET_META_RESULT(MRES_IGNORED);
}

static void PlayerPostThink(edict_t *pEntity)
{
	if (!pEntity || !g_engfuncs.pfnIndexOfEdict)
		{ SET_META_RESULT(MRES_IGNORED); return; }
	int idx = g_engfuncs.pfnIndexOfEdict(pEntity);
	if (idx < 1 || idx >= RANK_MAX_PLAYERS || !IsPlayerEdict(pEntity))
		{ SET_META_RESULT(MRES_IGNORED); return; }

	SlotState *st = &g_slots[idx];
	if (st->entry < 0)
		BindSlot(idx, pEntity);
	if (st->entry < 0)
		{ SET_META_RESULT(MRES_IGNORED); return; }
	RebindIfIdentityChanged(idx, pEntity);
	if (st->entry < 0)
		{ SET_META_RESULT(MRES_IGNORED); return; }

	entvars_t *pev = &pEntity->v;
	float now = gpGlobals ? gpGlobals->time : 0;
	float dt = now - st->lastTime;
	if (dt < 0) dt = 0;
	if (dt > 1.0f) dt = 1.0f;	// clamp frame hitches
	st->lastTime = now;

	int alive = (pev->deadflag == 0 && pev->health > 0 &&
		     pev->movetype != MOVETYPE_NONE);

	// Announce rank visibly (center screen) once per session when first alive.
	if (alive && !st->announced && !(pev->flags & FL_FAKECLIENT)) {
		st->announced = 1;
		RankEntry *e = &g_db[st->entry];
		int lvl = LevelForXP(e->xp);
		RankCenterPrint(pEntity, "[DOD-RANK] Nivel %d - %s (XP %ld)",
				lvl, RankName(lvl), e->xp);
		ClientEcho(pEntity, "[DOD-RANK] Nivel %d - %s (XP %ld) | numpad2 = detalhes",
			   lvl, RankName(lvl), e->xp);
		RankLog("rank shown to %s: lvl %d %s xp=%ld", e->name, lvl, RankName(lvl), e->xp);
	}

	if (g_enabled) {
		if (st->wasAlive && !alive && pev->deadflag != 0)
			OnPlayerDeath(idx, pEntity);
		if (alive) {
			st->playAccum += dt;
			if (st->playAccum >= 60.0f) {
				st->playAccum -= 60.0f;
				g_db[st->entry].playtime += 60;
				g_dirty = 1;
				if (g_timeXP > 0)
					AddXP(idx, g_timeXP, 0, "tempo");
			}
		}
	}
	st->wasAlive = alive;
	SET_META_RESULT(MRES_IGNORED);
}

static void StartFrame(void)
{
	float now = gpGlobals ? gpGlobals->time : 0;
	if (g_loaded && g_dirty) {
		if (now < g_lastSave)
			g_lastSave = now;	// map time reset backwards
		if (now - g_lastSave >= 2.0f)
			SaveDBInternal(0);	// prompt, quiet autosave
	}
	SET_META_RESULT(MRES_IGNORED);
}

static void ClientCommand(edict_t *pEntity)
{
	const char *cmd = (pEntity && g_engfuncs.pfnCmd_Argv) ?
		g_engfuncs.pfnCmd_Argv(0) : "";
	if (!cmd || !cmd[0])
		{ SET_META_RESULT(MRES_IGNORED); return; }
	int idx = g_engfuncs.pfnIndexOfEdict ?
		g_engfuncs.pfnIndexOfEdict(pEntity) : 0;

	if (!strcmp(cmd, "rank") || !strcmp(cmd, "level") || !strcmp(cmd, "xp")) {
		if (idx > 0 && idx < RANK_MAX_PLAYERS) {
			if (g_slots[idx].entry < 0)
				BindSlot(idx, pEntity);
			ShowOwnStats(pEntity, idx);
		}
		RETURN_META(MRES_SUPERCEDE);
	} else if (!strcmp(cmd, "ranks") || !strcmp(cmd, "top") ||
		   !strcmp(cmd, "topranks")) {
		ShowTop(pEntity);
		RETURN_META(MRES_SUPERCEDE);
	} else if (!strcmp(cmd, "rankhelp")) {
		ClientEcho(pEntity, "[DOD-RANK] rank/level/xp = seus dados | ranks/top = top 10");
		RETURN_META(MRES_SUPERCEDE);
	}
	SET_META_RESULT(MRES_IGNORED);
}

// ------------------------------------------------------------------ server cmds
void RankServerCmd(void)
{
	const char *cmd = g_engfuncs.pfnCmd_Argv ? g_engfuncs.pfnCmd_Argv(0) : "";
	int argc = g_engfuncs.pfnCmd_Argc ? g_engfuncs.pfnCmd_Argc() : 0;
	const char *a1 = (argc > 1 && g_engfuncs.pfnCmd_Argv) ? g_engfuncs.pfnCmd_Argv(1) : "";
	const char *a2 = (argc > 2 && g_engfuncs.pfnCmd_Argv) ? g_engfuncs.pfnCmd_Argv(2) : "";

	if (!strcmp(cmd, "dod_rank_save")) {
		SaveDB();
	} else if (!strcmp(cmd, "dod_rank_on")) {
		g_enabled = 1; RankLog("enabled");
	} else if (!strcmp(cmd, "dod_rank_off")) {
		g_enabled = 0; RankLog("disabled (stats frozen, still saved)");
	} else if (!strcmp(cmd, "dod_rank_killxp") && argc > 1) {
		g_killXP = atoi(a1); RankLog("killXP=%d", g_killXP);
	} else if (!strcmp(cmd, "dod_rank_timexp") && argc > 1) {
		g_timeXP = atoi(a1); RankLog("timeXP/min=%d", g_timeXP);
	} else if (!strcmp(cmd, "dod_rank_reset")) {
		if (!strcmp(a1, "all")) {
			g_dbCount = 0;
			RankLog("database RESET (all entries removed)");
		} else if (a1[0]) {
			int e = FindEntry(a1);
			if (e < 0) {	// try by name
				for (int i = 0; i < g_dbCount; i++)
					if (!strcmp(g_db[i].name, a1)) { e = i; break; }
			}
			if (e >= 0) {
				RankLog("reset entry %s (%s)", g_db[e].key, g_db[e].name);
				DeleteEntryAt(e);
			} else RankLog("dod_rank_reset: not found '%s'", a1);
		} else RankLog("usage: dod_rank_reset <all|STEAMID|BOT:name|name>");
		SaveDB();
	} else if ((!strcmp(cmd, "dod_rank_setxp") ||
		    !strcmp(cmd, "dod_rank_addxp")) && argc > 2) {
		int idx = atoi(a1);
		long val = atol(a2);
		if (idx > 0 && idx < RANK_MAX_PLAYERS && g_engfuncs.pfnPEntityOfEntIndex) {
			edict_t *ent = g_engfuncs.pfnPEntityOfEntIndex(idx);
			if (ent && IsPlayerEdict(ent)) {
				if (g_slots[idx].entry < 0)
					BindSlot(idx, ent);
				if (g_slots[idx].entry >= 0) {
					RankEntry *e = &g_db[g_slots[idx].entry];
					int oldLvl = LevelForXP(e->xp);
					if (!strcmp(cmd, "dod_rank_setxp")) e->xp = val;
					else e->xp += val;
					if (e->xp < 0) e->xp = 0;
					int newLvl = LevelForXP(e->xp);
					RankLog("%s %s: xp=%ld lvl %d->%d (%s)",
						cmd, e->name, e->xp, oldLvl, newLvl,
						RankName(newLvl));
					if (newLvl > oldLvl)
						ClientEcho(ent, "[DOD-RANK] Nivel %d! %s (XP %ld)",
							   newLvl, RankName(newLvl), e->xp);
				}
			} else RankLog("%s: no player %d", cmd, idx);
		}
		SaveDB();
	} else {	// dod_rank / dod_rank_list
		RankLog("status: enabled=%d killXP=%d timeXP/min=%d streakXP=%d entries=%d",
			g_enabled, g_killXP, g_timeXP, g_streakXP, g_dbCount);
		ShowTop(NULL);
		for (int r = 0; r < 10 && r < g_dbCount; r++) {
			int best = -1;
			for (int i = 0; i < g_dbCount; i++) {
				int rank = 0;
				for (int j = 0; j < g_dbCount; j++)
					if (g_db[j].xp > g_db[i].xp || (g_db[j].xp == g_db[i].xp && j < i))
						rank++;
				if (rank == r) best = i;
			}
			if (best < 0) break;
			RankEntry *e = &g_db[best];
			RankLog("top %d: %s lvl %d %s xp=%ld K=%d D=%d beststreak=%d tempo=%lds",
				r + 1, e->name, LevelForXP(e->xp),
				RankName(LevelForXP(e->xp)), e->xp, e->kills,
				e->deaths, e->bestStreak, e->playtime);
		}
		RankLog("usage: dod_rank_save | dod_rank_reset <all|key> | "
			"dod_rank_setxp/addxp <player#> <xp> | dod_rank_killxp/timexp <n>");
		(void)g_msgPrinted;
	}
}

// ------------------------------------------------------------------ metamod tables
static DLL_FUNCTIONS gFunctionTable = {
	GameInit,		// pfnGameInit
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,	// Spawn..SetAbsBox
	NULL, NULL, NULL, NULL, NULL,				// SaveWrite..ResetGlobal
	NULL,						// pfnClientConnect
	ClientDisconnect,	// pfnClientDisconnect
	NULL,			// pfnClientKill
	ClientPutInServer,	// pfnClientPutInServer
	ClientCommand,		// pfnClientCommand
	NULL,			// pfnClientUserInfoChanged
	ServerActivate,	// pfnServerActivate
	ServerDeactivate,	// pfnServerDeactivate
	NULL,			// pfnPlayerPreThink
	NULL,			// pfnPlayerPostThink (post table handles it)
	StartFrame,		// pfnStartFrame
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
	NULL, NULL, NULL, NULL,
};

static DLL_FUNCTIONS gFunctionTable_Post = {
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
	NULL, NULL, NULL, NULL,
	PlayerPostThink,	// pfnPlayerPostThink (25th entry)
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
	NULL, NULL, NULL, NULL, NULL,
};

C_DLLEXPORT int GetEntityAPI2(DLL_FUNCTIONS *pFunctionTable, int *interfaceVersion)
{
	if (!pFunctionTable) return FALSE;
	if (*interfaceVersion != INTERFACE_VERSION) {
		*interfaceVersion = INTERFACE_VERSION;
		return FALSE;
	}
	memcpy(pFunctionTable, &gFunctionTable, sizeof(DLL_FUNCTIONS));
	return TRUE;
}

C_DLLEXPORT int GetEntityAPI2_Post(DLL_FUNCTIONS *pFunctionTable, int *interfaceVersion)
{
	if (!pFunctionTable) return FALSE;
	if (*interfaceVersion != INTERFACE_VERSION) {
		*interfaceVersion = INTERFACE_VERSION;
		return FALSE;
	}
	memcpy(pFunctionTable, &gFunctionTable_Post, sizeof(DLL_FUNCTIONS));
	return TRUE;
}

static META_FUNCTIONS gMetaFunctionTable = {
	NULL, NULL,
	GetEntityAPI2,
	GetEntityAPI2_Post,
	NULL, NULL,
	GetEngineFunctions,
	NULL,
};

static plugin_info_t Plugin_info = {
	META_INTERFACE_VERSION,
	"dod_rank - Day of Defeat ranks & levels",
	"1.2",
	"2026/12/11",
	"Muse Ember (opencode)",
	"",
	"DODRANK",
	PT_ANYTIME,
	PT_ANYPAUSE,
};

C_DLLEXPORT int Meta_Query(const char *interfaceVersion, plugin_info_t **pPlugInfo,
		mutil_funcs_t *pMetaUtilFuncs)
{
	(void)interfaceVersion;
	*pPlugInfo = &Plugin_info;
	gpMetaUtilFuncs = pMetaUtilFuncs;
	return TRUE;
}

C_DLLEXPORT int Meta_Attach(PLUG_LOADTIME now, META_FUNCTIONS *pFunctionTable,
		meta_globals_t *pMGlobals, gamedll_funcs_t *pGamedllFuncs)
{
	(void)now;
	if (!pMGlobals) return FALSE;
	gpMetaGlobals = pMGlobals;
	if (!pFunctionTable) return FALSE;
	memcpy(pFunctionTable, &gMetaFunctionTable, sizeof(META_FUNCTIONS));
	gpGamedllFuncs = pGamedllFuncs;
	return TRUE;
}

C_DLLEXPORT int Meta_Detach(PLUG_LOADTIME now, PL_UNLOAD_REASON reason)
{
	(void)now; (void)reason;
	FlushAllSlotsTime();
	SaveDB();
	return TRUE;
}
