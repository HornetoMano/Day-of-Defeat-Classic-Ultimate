// dod_mode.cpp - Day of Defeat TDM / FFA game modes (MetaMod plugin)
//
// Adds match modes on top of the normal DOD round/objective play:
//  - TEAM DEATHMATCH (dod_mode_tdm): Allies vs Axis pure kills.
//    Friendly fire forced OFF. First team to the kill target (or the
//    team ahead when the time limit expires) wins the match.
//  - FREE FOR ALL (dod_mode_ffa): everybody for himself, friendly
//    fire forced ON so any player can kill any other. First player
//    to the kill target (or the leader at the time limit) wins.
//  - NORMAL (dod_mode_normal): plugin scoring off, mp_friendlyfire
//    restored to the value found at load (server.cfg ships 0).
//
// Scores persist across DOD rounds/reinforcement respawns within a
// map and reset on map change or mode switch. At match end the
// winner is announced to everyone and the same map is restarted
// (changelevel), which also makes dod_rank bank the match stats.
//
// Kill attribution: same polling approach as dod_rank (death
// transitions in PlayerPostThink, killer via dmg_inflictor chain).
// Bots (fake clients) score like any other player.
//
// Server commands (dedicated/listen console):
//   dod_mode_tdm | dod_mode_ffa | dod_mode_normal
//   dod_mode_kills <n>   kill target (TDM: team kills, FFA: per player)
//   dod_mode_time <min>  match time limit in minutes (0 = none)
//   dod_mode_score       print current score/standings
//   dod_mode_restart     end the match now and restart the map
// Client commands (listen host, player 1 only, for mode switching):
//   dodmode, dodmode_tdm, dodmode_ffa, dodmode_normal
// Config: dod/addons/metamod/dod_mode.cfg (auto-exec each map start)

#include <extdll.h>
#include <meta_api.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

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
#define MODE_NORMAL 0
#define MODE_TDM    1
#define MODE_FFA    2

// DOD team ids (pev->team): 1 = Allies, 2 = Axis (3 = spectator).
#define TEAM_ALLIES 1
#define TEAM_AXIS   2

static int   g_mode       = MODE_NORMAL;
static int   g_targetKills = 30;	// TDM: team kills - FFA: player kills
static int   g_timeLimitMin = 15;	// 0 = no time limit
static int   g_ended      = 0;
static int   g_restarted  = 0;
static float g_endTime    = 0;
static float g_matchStart = 0;
static int   g_ffPending  = 0;		// re-assert mp_friendlyfire after cfg exec
static char  g_ffRestore[16] = "0";	// value found at load (server.cfg: 0)

static int g_teamScore[4];		// indexed by team id 1..2

#define MODE_MAX_PLAYERS 33
struct ModeSlot {
	int  seen;
	int  team;
	int  kills;
	int  deaths;
	int  wasAlive;
	char name[64];
};
static ModeSlot g_slots[MODE_MAX_PLAYERS];

static void ModeLog(const char *fmt, ...)
{
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (gpMetaUtilFuncs && gpMetaUtilFuncs->pfnLogConsole)
		LOG_CONSOLE(PLID, "[DOD-MODE] %s", buf);
	else if (g_engfuncs.pfnServerPrint)
		g_engfuncs.pfnServerPrint(buf);
}

static float ModeNow(void)
{
	return gpGlobals ? gpGlobals->time : 0.0f;
}

static const char *ModeName(int mode)
{
	switch (mode) {
	case MODE_TDM: return "TEAM DEATHMATCH";
	case MODE_FFA: return "FREE FOR ALL";
	default:       return "NORMAL";
	}
}

static const char *TeamName(int team)
{
	if (team == TEAM_ALLIES) return "Allies";
	if (team == TEAM_AXIS)   return "Axis";
	return "?";
}

// ------------------------------------------------------------------ client messaging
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

static void CenterPrint(edict_t *ent, const char *fmt, ...)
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

static void BroadcastCenter(const char *fmt, ...)
{
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	for (int i = 1; i < MODE_MAX_PLAYERS; i++) {
		if (!g_slots[i].seen || !g_engfuncs.pfnPEntityOfEntIndex)
			continue;
		edict_t *ent = g_engfuncs.pfnPEntityOfEntIndex(i);
		if (ent)
			CenterPrint(ent, "%s", buf);
	}
}

static void BroadcastEcho(const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	for (int i = 1; i < MODE_MAX_PLAYERS; i++) {
		if (!g_slots[i].seen || !g_engfuncs.pfnPEntityOfEntIndex)
			continue;
		edict_t *ent = g_engfuncs.pfnPEntityOfEntIndex(i);
		if (ent)
			ClientEcho(ent, "%s", buf);
	}
}

// ------------------------------------------------------------------ players / scores
static int IsPlayerEdict(edict_t *ent)
{
	if (!ent || !g_engfuncs.pfnIndexOfEdict || !g_engfuncs.pfnSzFromIndex)
		return 0;
	int idx = g_engfuncs.pfnIndexOfEdict(ent);
	if (idx < 1 || idx >= MODE_MAX_PLAYERS)
		return 0;
	const char *cn = g_engfuncs.pfnSzFromIndex(ent->v.classname);
	return cn && !strcmp(cn, "player");
}

static void CleanName(const char *in, char *out, size_t outSize)
{
	size_t j = 0;
	for (size_t i = 0; in && in[i] && j + 1 < outSize; i++) {
		char c = in[i];
		if (c == ' ' || c == '"' || c == '\n' || c == '\t')
			c = '_';
		out[j++] = c;
	}
	out[j] = '\0';
	if (!out[0])
		snprintf(out, outSize, "player");
}

static void BindSlotMode(int idx, edict_t *ent)
{
	ModeSlot *st = &g_slots[idx];
	const char *netname = g_engfuncs.pfnSzFromIndex ?
		g_engfuncs.pfnSzFromIndex(ent->v.netname) : "";
	char name[64];
	CleanName(netname, name, sizeof(name));
	int team = ent->v.team;
	if (!st->seen) {
		st->seen = 1;
		st->kills = 0;
		st->deaths = 0;
		st->wasAlive = 0;
		strncpy(st->name, name, sizeof(st->name) - 1);
		st->team = team;
		ModeLog("tracked player %d '%s' team=%d (%s)%s", idx, name, team,
			TeamName(team), (ent->v.flags & FL_FAKECLIENT) ? " BOT" : "");
		return;
	}
	if (strcmp(st->name, name)) {
		ModeLog("player %d renamed '%s' -> '%s'", idx, st->name, name);
		strncpy(st->name, name, sizeof(st->name) - 1);
	}
	if (st->team != team) {
		ModeLog("player %d '%s' team %d (%s) -> %d (%s)", idx,
			st->name, st->team, TeamName(st->team), team, TeamName(team));
		st->team = team;
	}
}

static void ResetScores(void)
{
	g_teamScore[TEAM_ALLIES] = 0;
	g_teamScore[TEAM_AXIS] = 0;
	g_ended = 0;
	g_restarted = 0;
	g_endTime = 0;
	for (int i = 0; i < MODE_MAX_PLAYERS; i++) {
		g_slots[i].kills = 0;
		g_slots[i].deaths = 0;
	}
}

// ------------------------------------------------------------------ score display
static void ShowScore(edict_t *ent)
{
	// ent == NULL: server log output instead of client echo.
	if (g_mode == MODE_NORMAL) {
		if (ent)
			ClientEcho(ent, "[DOD-MODE] modo NORMAL (sem placar). dodmode_tdm / dodmode_ffa p/ ativar.");
		else
			ModeLog("mode NORMAL (no scoring). Use dod_mode_tdm / dod_mode_ffa.");
		return;
	}
	float remain = g_timeLimitMin > 0 ?
		(float)g_timeLimitMin * 60.0f - (ModeNow() - g_matchStart) : -1.0f;
	if (remain < 0.0f && g_timeLimitMin > 0) remain = 0.0f;

	if (g_mode == MODE_TDM) {
		if (ent) {
			ClientEcho(ent, "[DOD-MODE] TEAM DEATHMATCH: Allies %d - %d Axis (alvo %d kills)",
				   g_teamScore[TEAM_ALLIES], g_teamScore[TEAM_AXIS], g_targetKills);
		} else {
			ModeLog("TEAM DEATHMATCH: Allies %d - %d Axis (target %d kills)",
				g_teamScore[TEAM_ALLIES], g_teamScore[TEAM_AXIS], g_targetKills);
		}
	} else {	// FFA: top 5
		if (ent)
			ClientEcho(ent, "[DOD-MODE] FREE FOR ALL (alvo %d kills):", g_targetKills);
		else
			ModeLog("FREE FOR ALL (target %d kills):", g_targetKills);
		int shown = 0;
		for (int r = 0; r < 5; r++) {
			int best = -1;
			for (int i = 1; i < MODE_MAX_PLAYERS; i++) {
				if (!g_slots[i].seen)
					continue;
				int rank = 0;
				for (int j = 1; j < MODE_MAX_PLAYERS; j++) {
					if (!g_slots[j].seen) continue;
					if (g_slots[j].kills > g_slots[i].kills ||
					    (g_slots[j].kills == g_slots[i].kills && j < i))
						rank++;
				}
				if (rank == r) { best = i; break; }
			}
			if (best < 0 || !g_slots[best].seen)
				break;
			const char *lineFmt = " %d. %s (%s) K %d D %d";
			if (ent)
				ClientEcho(ent, lineFmt, r + 1, g_slots[best].name,
					   TeamName(g_slots[best].team),
					   g_slots[best].kills, g_slots[best].deaths);
			else
				ModeLog(lineFmt, r + 1, g_slots[best].name,
					TeamName(g_slots[best].team),
					g_slots[best].kills, g_slots[best].deaths);
			shown++;
		}
		if (!shown && ent)
			ClientEcho(ent, " (sem kills ainda)");
	}
	if (g_timeLimitMin > 0) {
		int mm = (int)(remain / 60.0f);
		int ss = (int)(remain - mm * 60.0f);
		if (ent)
			ClientEcho(ent, "[DOD-MODE] tempo restante: %d:%02d", mm, ss);
		else
			ModeLog("time remaining: %d:%02d", mm, ss);
	}
	if (ent) {
		int idx = g_engfuncs.pfnIndexOfEdict ? g_engfuncs.pfnIndexOfEdict(ent) : 0;
		if (idx > 0 && idx < MODE_MAX_PLAYERS && g_slots[idx].seen)
			ClientEcho(ent, "[DOD-MODE] voce: K %d D %d (%s)",
				   g_slots[idx].kills, g_slots[idx].deaths,
				   TeamName(g_slots[idx].team));
	}
}

// ------------------------------------------------------------------ match flow
static void ApplyFriendlyFire(void)
{
	const char *val = g_ffRestore;
	if (g_mode == MODE_TDM) val = "0";
	else if (g_mode == MODE_FFA) val = "1";
	if (g_engfuncs.pfnServerCommand && g_engfuncs.pfnServerExecute) {
		char cmdBuf[64];
		snprintf(cmdBuf, sizeof(cmdBuf), "mp_friendlyfire %s\n", val);
		g_engfuncs.pfnServerCommand(cmdBuf);
		g_engfuncs.pfnServerExecute();
	}
	ModeLog("mp_friendlyfire set to %s (mode %s)", val, ModeName(g_mode));
}

static void EndMatch(const char *why)
{
	if (g_ended || g_mode == MODE_NORMAL)
		return;
	g_ended = 1;
	g_endTime = ModeNow();
	char winner[256];
	if (g_mode == MODE_TDM) {
		int a = g_teamScore[TEAM_ALLIES], x = g_teamScore[TEAM_AXIS];
		if (a > x)
			snprintf(winner, sizeof(winner), "Allies (%d-%d)", a, x);
		else if (x > a)
			snprintf(winner, sizeof(winner), "Axis (%d-%d)", x, a);
		else
			snprintf(winner, sizeof(winner), "EMPATE (%d-%d)", a, x);
	} else {	// FFA: highest kills (tie-aware)
		int bestK = -1, bestIdx = 0, ties = 0;
		for (int i = 1; i < MODE_MAX_PLAYERS; i++) {
			if (!g_slots[i].seen) continue;
			if (g_slots[i].kills > bestK) {
				bestK = g_slots[i].kills;
				bestIdx = i;
				ties = 0;
			} else if (g_slots[i].kills == bestK && bestK >= 0) {
				ties++;
			}
		}
		if (bestIdx > 0 && ties == 0)
			snprintf(winner, sizeof(winner), "%s (%d kills)", g_slots[bestIdx].name, bestK);
		else if (bestIdx > 0)
			snprintf(winner, sizeof(winner), "EMPATE no topo (%d kills)", bestK);
		else
			snprintf(winner, sizeof(winner), "ninguem pontuou");
	}
	ModeLog("MATCH END (%s): winner = %s", why ? why : "", winner);
	BroadcastCenter("[DOD-MODE] FIM DE PARTIDA! Vencedor: %s", winner);
	ShowScore(NULL);
	// Restart the same map in a few seconds (StartFrame watches endTime).
}

static void SetMode(int newMode, const char *why)
{
	g_mode = newMode;
	ResetScores();
	g_matchStart = ModeNow();
	g_ffPending = 1;	// StartFrame re-asserts after server.cfg execs
	ApplyFriendlyFire();
	ModeLog("MODE -> %s (%s) target=%d kills timelimit=%dmin",
		ModeName(g_mode), why ? why : "", g_targetKills, g_timeLimitMin);
	if (g_mode == MODE_TDM)
		BroadcastCenter("[DOD-MODE] TEAM DEATHMATCH! Primeiro time a %d kills vence!", g_targetKills);
	else if (g_mode == MODE_FFA)
		BroadcastCenter("[DOD-MODE] FREE FOR ALL! Primeiro a %d kills vence!", g_targetKills);
	else
		BroadcastCenter("[DOD-MODE] Modo NORMAL restaurado.");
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
	ModeSlot *vs = &g_slots[victimIdx];
	if (!vs->seen)
		BindSlotMode(victimIdx, victim);
	vs->deaths++;

	if (g_mode == MODE_NORMAL || g_ended)
		return;

	int killerIdx = ResolveKiller(victim);
	if (killerIdx <= 0 || killerIdx == victimIdx ||
	    killerIdx >= MODE_MAX_PLAYERS)
		return;	// suicide / world: no credit
	edict_t *kent = g_engfuncs.pfnPEntityOfEntIndex ?
		g_engfuncs.pfnPEntityOfEntIndex(killerIdx) : NULL;
	if (!kent)
		return;
	ModeSlot *ks = &g_slots[killerIdx];
	if (!ks->seen)
		BindSlotMode(killerIdx, kent);
	// Refresh teams right before crediting (switches mid-fight).
	BindSlotMode(killerIdx, kent);
	BindSlotMode(victimIdx, victim);

	if (g_mode == MODE_TDM) {
		if (ks->team == vs->team) {
			ModeLog("%s teamkill on %s (no credit)", ks->name, vs->name);
			return;
		}
		if (ks->team < 1 || ks->team > 2)
			return;
		ks->kills++;
		g_teamScore[ks->team]++;
		ModeLog("%s (%s) eliminated %s (%s) | Allies %d-%d Axis",
			ks->name, TeamName(ks->team), vs->name, TeamName(vs->team),
			g_teamScore[TEAM_ALLIES], g_teamScore[TEAM_AXIS]);
		ClientEcho(kent, "[DOD-MODE] Allies %d - %d Axis (alvo %d)",
			   g_teamScore[TEAM_ALLIES], g_teamScore[TEAM_AXIS], g_targetKills);
		if (g_targetKills > 0 && g_teamScore[ks->team] >= g_targetKills)
			EndMatch("kill target reached");
	} else {	// FFA: any kill counts
		ks->kills++;
		ModeLog("%s eliminated %s | %s K %d",
			ks->name, vs->name, ks->name, ks->kills);
		ClientEcho(kent, "[DOD-MODE] K %d/%d", ks->kills, g_targetKills);
		if (g_targetKills > 0 && ks->kills >= g_targetKills)
			EndMatch("kill target reached");
	}
}

// ------------------------------------------------------------------ hooks
static void GameInit(void)
{
	if (g_engfuncs.pfnAddServerCommand) {
		extern void ModeServerCmd(void);
		g_engfuncs.pfnAddServerCommand("dod_mode_tdm", ModeServerCmd);
		g_engfuncs.pfnAddServerCommand("dod_mode_ffa", ModeServerCmd);
		g_engfuncs.pfnAddServerCommand("dod_mode_normal", ModeServerCmd);
		g_engfuncs.pfnAddServerCommand("dod_mode_kills", ModeServerCmd);
		g_engfuncs.pfnAddServerCommand("dod_mode_time", ModeServerCmd);
		g_engfuncs.pfnAddServerCommand("dod_mode_score", ModeServerCmd);
		g_engfuncs.pfnAddServerCommand("dod_mode_restart", ModeServerCmd);
	}
	// Remember the shipped mp_friendlyfire value for NORMAL restore.
	if (g_engfuncs.pfnCVarGetString) {
		const char *cur = g_engfuncs.pfnCVarGetString("mp_friendlyfire");
		if (cur && cur[0])
			snprintf(g_ffRestore, sizeof(g_ffRestore), "%s", cur);
	}
	ModeLog("loaded: TDM/FFA modes (mp_friendlyfire restore=%s, "
		"target=%d kills, timelimit=%dmin; default NORMAL until "
		"dod_mode.cfg / dod_mode_tdm|ffa)",
		g_ffRestore, g_targetKills, g_timeLimitMin);
	SET_META_RESULT(MRES_IGNORED);
}

static void ServerActivate(edict_t *pEdictList, int edictCount, int clientMax)
{
	(void)pEdictList; (void)edictCount; (void)clientMax;
	memset(g_slots, 0, sizeof(g_slots));
	ResetScores();
	g_matchStart = ModeNow();
	g_ffPending = 1;
	if (g_engfuncs.pfnServerCommand && g_engfuncs.pfnServerExecute) {
		g_engfuncs.pfnServerCommand("exec addons/metamod/dod_mode.cfg\n");
		g_engfuncs.pfnServerExecute();
	}
	// cfg may have switched the mode; re-anchor the match clock.
	g_matchStart = ModeNow();
	ModeLog("map start: mode=%s Allies 0-0 Axis (target %d, %dmin)",
		ModeName(g_mode), g_targetKills, g_timeLimitMin);
	SET_META_RESULT(MRES_IGNORED);
}

static void ServerDeactivate(void)
{
	if (g_mode != MODE_NORMAL && !g_ended)
		ModeLog("map ended mid-match: Allies %d-%d Axis",
			g_teamScore[TEAM_ALLIES], g_teamScore[TEAM_AXIS]);
	SET_META_RESULT(MRES_IGNORED);
}

static void ClientDisconnect(edict_t *pEntity)
{
	if (pEntity && g_engfuncs.pfnIndexOfEdict) {
		int idx = g_engfuncs.pfnIndexOfEdict(pEntity);
		if (idx > 0 && idx < MODE_MAX_PLAYERS)
			memset(&g_slots[idx], 0, sizeof(ModeSlot));
	}
	SET_META_RESULT(MRES_IGNORED);
}

static void PlayerPostThink(edict_t *pEntity)
{
	if (!pEntity || !g_engfuncs.pfnIndexOfEdict)
		{ SET_META_RESULT(MRES_IGNORED); return; }
	int idx = g_engfuncs.pfnIndexOfEdict(pEntity);
	if (idx < 1 || idx >= MODE_MAX_PLAYERS || !IsPlayerEdict(pEntity))
		{ SET_META_RESULT(MRES_IGNORED); return; }

	ModeSlot *st = &g_slots[idx];
	if (!st->seen)
		BindSlotMode(idx, pEntity);
	else if (st->team != pEntity->v.team ||
		 (pEntity->v.netname && g_engfuncs.pfnSzFromIndex &&
		  strcmp(st->name, g_engfuncs.pfnSzFromIndex(pEntity->v.netname)) != 0 &&
		  g_engfuncs.pfnSzFromIndex(pEntity->v.netname)[0]))
		BindSlotMode(idx, pEntity);	// team/name changed: refresh + log

	entvars_t *pev = &pEntity->v;
	int alive = (pev->deadflag == 0 && pev->health > 0 &&
		     pev->movetype != MOVETYPE_NONE);
	if (st->wasAlive && !alive && pev->deadflag != 0)
		OnPlayerDeath(idx, pEntity);
	st->wasAlive = alive;
	SET_META_RESULT(MRES_IGNORED);
}

static void StartFrame(void)
{
	float now = ModeNow();
	// Re-assert friendly fire once server.cfg/listenserver.cfg have
	// run (they exec on map spawn, after our ServerActivate hook).
	if (g_ffPending && now > 1.0f) {
		g_ffPending = 0;
		ApplyFriendlyFire();
	}
	if (g_mode == MODE_NORMAL || g_ended) {
		if (g_ended && !g_restarted && now >= g_endTime + 6.0f) {
			g_restarted = 1;
			const char *map = "dod_anzio";
			char mapBuf[128];
			if (gpGlobals && g_engfuncs.pfnSzFromIndex &&
			    gpGlobals->mapname) {
				const char *m = g_engfuncs.pfnSzFromIndex(gpGlobals->mapname);
				if (m && m[0]) {
					snprintf(mapBuf, sizeof(mapBuf), "%s", m);
					map = mapBuf;
				}
			}
			ModeLog("restarting map %s after match end", map);
			if (g_engfuncs.pfnServerCommand && g_engfuncs.pfnServerExecute) {
				char cmdBuf[160];
				snprintf(cmdBuf, sizeof(cmdBuf), "changelevel %s\n", map);
				g_engfuncs.pfnServerCommand(cmdBuf);
				g_engfuncs.pfnServerExecute();
			}
		}
		SET_META_RESULT(MRES_IGNORED);
		return;
	}
	if (g_timeLimitMin > 0 && now - g_matchStart >= (float)g_timeLimitMin * 60.0f)
		EndMatch("time limit");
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

	if (!strcmp(cmd, "dodmode")) {
		if (idx > 0 && idx < MODE_MAX_PLAYERS && !g_slots[idx].seen)
			BindSlotMode(idx, pEntity);
		ShowScore(pEntity);
		RETURN_META(MRES_SUPERCEDE);
	}
	if (!strcmp(cmd, "dodmode_tdm") || !strcmp(cmd, "dodmode_ffa") ||
	    !strcmp(cmd, "dodmode_normal")) {
		// Listen-server host (player 1) only; dedicated uses console.
		int dedicated = 0;
		if (g_engfuncs.pfnIsDedicatedServer)
			dedicated = g_engfuncs.pfnIsDedicatedServer();
		if (idx == 1 && !dedicated) {
			int nm = !strcmp(cmd, "dodmode_tdm") ? MODE_TDM :
				 !strcmp(cmd, "dodmode_ffa") ? MODE_FFA : MODE_NORMAL;
			SetMode(nm, "client command");
		} else {
			ClientEcho(pEntity, "[DOD-MODE] so o host do listen server pode trocar o modo.");
			ModeLog("mode switch denied for player %d (%s)", idx, cmd);
		}
		RETURN_META(MRES_SUPERCEDE);
	}
	SET_META_RESULT(MRES_IGNORED);
}

// ------------------------------------------------------------------ server cmds
void ModeServerCmd(void)
{
	const char *cmd = g_engfuncs.pfnCmd_Argv ? g_engfuncs.pfnCmd_Argv(0) : "";
	int argc = g_engfuncs.pfnCmd_Argc ? g_engfuncs.pfnCmd_Argc() : 0;
	const char *a1 = (argc > 1 && g_engfuncs.pfnCmd_Argv) ? g_engfuncs.pfnCmd_Argv(1) : "";

	if (!strcmp(cmd, "dod_mode_tdm")) {
		SetMode(MODE_TDM, "server command");
	} else if (!strcmp(cmd, "dod_mode_ffa")) {
		SetMode(MODE_FFA, "server command");
	} else if (!strcmp(cmd, "dod_mode_normal")) {
		SetMode(MODE_NORMAL, "server command");
	} else if (!strcmp(cmd, "dod_mode_kills") && argc > 1) {
		int v = atoi(a1);
		if (v < 0) v = 0;
		if (v > 1000) v = 1000;
		g_targetKills = v;
		ModeLog("kill target=%d (0=sem limite de kills)", v);
	} else if (!strcmp(cmd, "dod_mode_time") && argc > 1) {
		int v = atoi(a1);
		if (v < 0) v = 0;
		if (v > 480) v = 480;
		g_timeLimitMin = v;
		ModeLog("time limit=%d min (0=sem limite)", v);
	} else if (!strcmp(cmd, "dod_mode_restart")) {
		if (g_mode != MODE_NORMAL)
			EndMatch("manual restart");
		else
			ModeLog("dod_mode_restart: modo NORMAL, nada a encerrar");
	} else {	// dod_mode_score
		ModeLog("status: mode=%s target=%d kills timelimit=%dmin ended=%d ffRestore=%s",
			ModeName(g_mode), g_targetKills, g_timeLimitMin, g_ended, g_ffRestore);
		ShowScore(NULL);
		ModeLog("usage: dod_mode_tdm|ffa|normal, dod_mode_kills <n>, "
			"dod_mode_time <min>, dod_mode_score, dod_mode_restart");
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
	NULL,			// pfnClientPutInServer
	ClientCommand,		// pfnClientCommand
	NULL,			// pfnClientUserInfoChanged
	ServerActivate,		// pfnServerActivate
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
	"dod_mode - Day of Defeat TDM & FFA modes",
	"1.0",
	"2026/12/11",
	"Muse Ember (opencode)",
	"",
	"DODMODE",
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
	if (g_mode != MODE_NORMAL) {
		// Leave friendly-fire as found.
		int saved = g_mode;
		g_mode = MODE_NORMAL;
		ApplyFriendlyFire();
		g_mode = saved;
	}
	return TRUE;
}
