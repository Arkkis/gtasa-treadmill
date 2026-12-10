// treadmill.asi -- GTA San Andreas 1.0 US. CJ walks a chosen route on rails at the speed a treadmill sensor reports.
// The speed comes from treadmill_sensor, a small Linux program beside the plugin that the plugin starts itself.
// Files beside the plugin: treadmill.ini (settings), treadmill_routes.txt (routes), treadmill_progress.txt (written here), treadmill.log.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include "plugin.h"
#include "common.h"
#include "CPed.h"
#include "CPlayerPed.h"
#include "CFont.h"
#include "CSprite2d.h"
#include "CStats.h"
#include "CWorld.h"
#include "CTimer.h"
#include "CWanted.h"
#include "CCutsceneMgr.h"
#include "CMenuManager.h"
#include "CPools.h"
#include "CRadar.h"
#include "CStreaming.h"
#include "CTheScripts.h"
#include "CCamera.h"
#include "CAnimBlendAssociation.h"
#include "CText.h"
#include "extensions/ScriptCommands.h"
#include "safetyhook.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace plugin;

// ---------------------------------------------------------------- files, settings, log
static char gDir[MAX_PATH];
static FILE *gLog;
static std::string
File(const char *name) {
	return std::string(gDir) + name;
}
static void
Log(const char *f, ...) {
	if(!gLog) return;
	va_list a;
	va_start(a, f);
	vfprintf(gLog, f, a);
	va_end(a);
	fputc('\n', gLog);
	fflush(gLog);
}
static float
IniF(const char *sec, const char *key, float def) {
	char b[64];
	GetPrivateProfileStringA(sec, key, "", b, sizeof b, File("treadmill.ini").c_str());
	return b[0] ? (float)atof(b) : def;
}
static std::string
IniS(const char *sec, const char *key) {
	char b[128];
	GetPrivateProfileStringA(sec, key, "", b, sizeof b, File("treadmill.ini").c_str());
	return b;
}
static struct {
	int menuKey;
	float runFrom, sprintFrom, scale, stamina, fat, muscleWalk, muscleRun;
	bool peaceful, hud;
	bool tSkipCuts, tMenu, tLog;
	std::string tRoute;
	float tStopAfter, tStartAt;
} cfg;
static void
LoadConfig() {
	cfg.menuKey = (int)IniF("Keys", "Menu", VK_F6);
	cfg.runFrom = IniF("Gait", "RunFromKmh", 7) / 3.6f;
	cfg.sprintFrom = IniF("Gait", "SprintFromKmh", 13) / 3.6f;
	cfg.scale = std::clamp(IniF("Gait", "GameSpeedScale", 1.3f), 0.5f, 3.0f);
	cfg.stamina = IniF("Fitness", "StaminaPerKm", 25);
	cfg.fat = IniF("Fitness", "FatLossPerKm", 30);
	cfg.muscleWalk = IniF("Fitness", "MusclePerKmWalking", 5);
	cfg.muscleRun = IniF("Fitness", "MusclePerKmRunning", 12);
	cfg.peaceful = IniF("World", "Peaceful", 1) != 0;
	cfg.hud = IniF("Hud", "Show", 1) != 0;
	cfg.tSkipCuts = IniF("Test", "SkipCutscenes", 0) != 0;
	cfg.tMenu = IniF("Test", "AutoMenu", 0) != 0;
	cfg.tLog = IniF("Test", "Log", 0) != 0;
	cfg.tRoute = IniS("Test", "AutoRoute");
	cfg.tStopAfter = IniF("Test", "AutoStopAfter", 0);
	cfg.tStartAt = IniF("Test", "StartAt", 0);
}

// ---------------------------------------------------------------- routes and saved progress
struct Route {
	std::string id, name, desc;
	std::vector<CVector> p;
	std::vector<float> cum;
	float len = 0;
	int done = 0;
	float best = 0, resume = 0, resumeTime = 0; // saved: completions, best time s, resume point m and its time s
};
static std::vector<Route> gRoutes;
static double gLifeM, gLifeS;          // lifetime metres and moving seconds
static float gFit[3] = { -1, -1, -1 }; // CJ's fat, stamina and muscle as last saved (every session is a new game)

static void
LoadRoutes() {
	FILE *f = fopen(File("treadmill_routes.txt").c_str(), "r");
	if(!f) {
		Log("no treadmill_routes.txt");
		return;
	}
	char l[512];
	Route *r = 0;
	while(fgets(l, sizeof l, f)) {
		size_t n = strlen(l);
		while(n && (l[n - 1] == '\n' || l[n - 1] == '\r' || l[n - 1] == ' ')) l[--n] = 0;
		if(!n || l[0] == ';') continue;
		if(!strncmp(l, "route ", 6)) {
			gRoutes.emplace_back();
			r = &gRoutes.back();
			r->id = l + 6;
			r->name = r->id;
		} else if(!r)
			continue;
		else if(!strncmp(l, "name ", 5))
			r->name = l + 5;
		else if(!strncmp(l, "desc ", 5))
			r->desc = l + 5;
		else if(!strcmp(l, "end"))
			r = 0;
		else {
			CVector v;
			if(sscanf(l, "%f %f %f", &v.x, &v.y, &v.z) == 3) r->p.push_back(v);
		}
	}
	fclose(f);
	for(size_t i = 0; i < gRoutes.size();) {
		Route &q = gRoutes[i];
		if(q.p.size() < 2) {
			gRoutes.erase(gRoutes.begin() + i);
			continue;
		}
		q.cum.assign(1, 0.0f);
		for(size_t k = 1; k < q.p.size(); k++) q.cum.push_back(q.cum.back() + (q.p[k] - q.p[k - 1]).Magnitude());
		q.len = q.cum.back();
		i++;
	}
	Log("%d routes", (int)gRoutes.size());
}
static void
LoadProgress() {
	FILE *f = fopen(File("treadmill_progress.txt").c_str(), "r");
	if(!f) return;
	char l[256], id[128];
	int d;
	float b, rs, rt;
	while(fgets(l, sizeof l, f)) {
		if(sscanf(l, "total %lf %lf", &gLifeM, &gLifeS) == 2) continue;
		if(sscanf(l, "body %f %f %f", &gFit[0], &gFit[1], &gFit[2]) == 3) continue;
		if(sscanf(l, "route %127s %d %f %f %f", id, &d, &b, &rs, &rt) == 5)
			for(Route &r : gRoutes)
				if(r.id == id) {
					r.done = d;
					r.best = b;
					r.resume = rs;
					r.resumeTime = rt;
				}
	}
	fclose(f);
}
static void
SaveProgress() {
	std::string tmp = File("treadmill_progress.tmp"), dst = File("treadmill_progress.txt");
	FILE *f = fopen(tmp.c_str(), "w");
	if(!f) return;
	for(int k = 0; k < 3; k++) gFit[k] = CStats::GetStatValue(STAT_FAT + k);
	fprintf(f,
		"; total <metres> <moving seconds>\n; body <fat> <stamina> <muscle>\n; route <id> <times completed> <best time s> <resume at m> "
		"<time so far s>\n");
	fprintf(f, "total %.1f %.1f\nbody %.1f %.1f %.1f\n", gLifeM, gLifeS, gFit[0], gFit[1], gFit[2]);
	for(Route &r : gRoutes) fprintf(f, "route %s %d %.1f %.1f %.1f\n", r.id.c_str(), r.done, r.best, r.resume, r.resumeTime);
	fclose(f);
	MoveFileExA(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING);
}
// the point s metres along the route, and the direction of travel there
static CVector
At(const Route &r, float s, CVector *dir = 0) {
	s = std::clamp(s, 0.0f, r.len);
	size_t i = std::upper_bound(r.cum.begin(), r.cum.end(), s) - r.cum.begin();
	i = std::clamp<size_t>(i, 1, r.p.size() - 1) - 1;
	float seg = r.cum[i + 1] - r.cum[i], t = seg > 0.001f ? (s - r.cum[i]) / seg : 0;
	CVector d = r.p[i + 1] - r.p[i];
	if(dir) {
		*dir = d;
		dir->z = 0;
		dir->Normalise();
	}
	return r.p[i] + d * t;
}
// how far along the route the position is (searched near `hint`), and how far beside it
static float
Project(const Route &r, const CVector &pos, float hint, float *lateral) {
	size_t a = std::lower_bound(r.cum.begin(), r.cum.end(), hint - 25) - r.cum.begin();
	if(a) a--;
	float best = 1e9f, bs = hint;
	for(size_t i = a; i + 1 < r.p.size() && r.cum[i] < hint + 40; i++) {
		CVector d = r.p[i + 1] - r.p[i], w = pos - r.p[i];
		float l2 = d.x * d.x + d.y * d.y;
		float t = l2 > 0.0001f ? std::clamp((w.x * d.x + w.y * d.y) / l2, 0.0f, 1.0f) : 0;
		float ex = w.x - d.x * t, ey = w.y - d.y * t, e = ex * ex + ey * ey;
		if(e < best) {
			best = e;
			bs = r.cum[i] + (r.cum[i + 1] - r.cum[i]) * t;
		}
	}
	*lateral = sqrtf(best);
	return bs;
}

// ---------------------------------------------------------------- sensor
// The speed comes from treadmill_sensor, a small Linux program beside the plugin (helper/runn_helper.cpp says why it is one).
// The plugin starts it when a treadmill session begins and reads its lines "RUNN1 <km/h> <incline> <connected> <status>" from
// a local TCP connection (Wine gives such a program no pipe); when the plugin closes it, or the game ends, the program ends too.
static SOCKET gListen = INVALID_SOCKET, gConn = INVALID_SOCKET;
static std::string gLineBuf;
static DWORD gHelperT;
static float gKmh, gIncline;
static bool gConnected;
static char gStatus[96] = "Sensor: starting";
static void
StopSensor() {
	if(gConn != INVALID_SOCKET) closesocket(gConn);
	if(gListen != INVALID_SOCKET) closesocket(gListen);
	gConn = gListen = INVALID_SOCKET;
	gLineBuf.clear();
	gConnected = false;
	gKmh = 0;
}
static void
StartSensor() {
	if(gListen != INVALID_SOCKET) return;
	gHelperT = GetTickCount();
	WSADATA w;
	WSAStartup(MAKEWORD(2, 2), &w);
	sockaddr_in a = {};
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	int al = sizeof a;
	u_long nb = 1;
	SOCKET l = socket(AF_INET, SOCK_STREAM, 0);
	if(l == INVALID_SOCKET || bind(l, (sockaddr *)&a, sizeof a) || listen(l, 1) || getsockname(l, (sockaddr *)&a, &al)) {
		Log("sensor: no local socket");
		if(l != INVALID_SOCKET) closesocket(l);
		return;
	}
	ioctlsocket(l, FIONBIO, &nb);
	std::string cmd = IniS("Sensor", "Command"), addr = IniS("Sensor", "Address"), name = IniS("Sensor", "Name"),
				fake = IniS("Test", "FakeKmh");
	if(cmd.empty()) cmd = "\"" + File("treadmill_sensor") + "\"";
	cmd += " --port " + std::to_string(ntohs(a.sin_port));
	if(!addr.empty()) cmd += " --address " + addr;
	if(!name.empty()) cmd += " --name \"" + name + "\"";
	if(!fake.empty()) cmd += " --fake " + fake;
	STARTUPINFOA si = { sizeof si };
	PROCESS_INFORMATION pi;
	if(CreateProcessA(0, &cmd[0], 0, 0, FALSE, CREATE_NO_WINDOW, 0, gDir, &si, &pi)) {
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
		gListen = l;
		Log("sensor program started: %s", cmd.c_str());
	} else {
		Log("cannot start the sensor program (error %lu): %s", GetLastError(), cmd.c_str());
		snprintf(gStatus, sizeof gStatus, "Sensor: treadmill_sensor missing");
		closesocket(l);
	}
}
static void
PollSensor() {
	if(gListen == INVALID_SOCKET) {
		if(GetTickCount() - gHelperT > 5000) StartSensor();
		return;
	}
	if(gConn == INVALID_SOCKET) {
		gConn = accept(gListen, 0, 0);
		if(gConn == INVALID_SOCKET) {
			if(GetTickCount() - gHelperT > 10000) {
				Log("the sensor program did not answer");
				StopSensor();
				snprintf(gStatus, sizeof gStatus, "Sensor: program did not start");
				gHelperT = GetTickCount();
			}
			return;
		}
		u_long nb = 1;
		ioctlsocket(gConn, FIONBIO, &nb);
	}
	for(;;) {
		char b[1024];
		int n = recv(gConn, b, sizeof b, 0);
		if(n > 0) {
			gLineBuf.append(b, n);
			continue;
		}
		if(n == 0 || WSAGetLastError() != WSAEWOULDBLOCK) {
			Log("the sensor program has stopped");
			StopSensor();
			snprintf(gStatus, sizeof gStatus, "Sensor: program stopped");
			gHelperT = GetTickCount();
			return;
		}
		break;
	}
	for(size_t e; (e = gLineBuf.find('\n')) != std::string::npos; gLineBuf.erase(0, e + 1)) {
		float k, i;
		int c;
		char t[96] = "";
		if(sscanf(gLineBuf.substr(0, e).c_str(), "RUNN1 %f %f %d %95[^\r\n]", &k, &i, &c, t) >= 3 && k >= 0 && k < 40) {
			if(strcmp(t, gStatus)) Log("%s", t);
			gKmh = k;
			gIncline = i;
			gConnected = c != 0;
			snprintf(gStatus, sizeof gStatus, "%s", t);
		}
	}
}
static bool
Signal() {
	return gConnected;
}

// ---------------------------------------------------------------- the walk
enum { IDLE, MENU, PLACING, WALKING };
enum { STAND, WALK, RUN, SPRINT };
static int gState = IDLE, gSel, gRoute = -1, gGait = STAND;
static float gRail, gCj, gStart, gElapsed, gSpeed,
	gCmd; // rail metres, CJ's metres, where this session began, moving time s, belt m/s, commanded m/s
static float gNominal[4] = { 0, 1.55f, 4.5f, 4.5f }; // what each gait covers at animation speed 1 (corrected while walking)
static float gRate = 1, gFactor = 1, gFitAcc, gFitRunAcc, gSaveT, gTaskT, gGaitT, gOffT, gPlaceT, gStopT, gLogT, gMsgT;
static float gGain[3];
static unsigned gOldMaxWanted;
static char gMsg[2][128];
static DWORD gLastTick;
static const int kMoveState[4] = { 1, 4, 6, 7 };

static int
Ped(CPed *p) {
	return CPools::GetPedRef(p);
}
static void
Banner(const char *a, const char *b) {
	strncpy(gMsg[0], a, 127);
	strncpy(gMsg[1], b, 127);
	gMsgT = 8;
}

static void
PeacefulOn(CPed *p) {
	if(!cfg.peaceful) return;
	Command<Commands::CLEAR_WANTED_LEVEL>(0);
	CWanted::SetMaximumWantedLevel(0);
	Command<Commands::SET_POLICE_IGNORE_PLAYER>(0, 1);
	Command<Commands::SET_EVERYONE_IGNORE_PLAYER>(0, 1);
	Command<Commands::SET_CHAR_PROOFS>(Ped(p), 1, 1, 1, 1, 1);
}
static void
PeacefulOff(CPed *p) {
	if(!cfg.peaceful) return;
	CWanted::SetMaximumWantedLevel(gOldMaxWanted);
	Command<Commands::SET_POLICE_IGNORE_PLAYER>(0, 0);
	Command<Commands::SET_EVERYONE_IGNORE_PLAYER>(0, 0);
	if(p) Command<Commands::SET_CHAR_PROOFS>(Ped(p), 0, 0, 0, 0, 0);
}
// CJ on the ground at s metres, facing along the route; false while the ground there is not loaded yet
static bool
Place(CPed *p, float s, bool force) {
	Route &r = gRoutes[gRoute];
	CVector dir, v = At(r, s, &dir);
	bool found = false;
	float z = CWorld::FindGroundZFor3DCoord(v.x, v.y, v.z + 2.5f, &found, 0);
	if(!found && !force) return false;
	if(!found) z = v.z;
	Command<Commands::SET_CHAR_COORDINATES>(Ped(p), v.x, v.y, z);
	Command<Commands::SET_CHAR_HEADING>(Ped(p), atan2f(-dir.x, dir.y) * 57.29578f);
	p->m_vecMoveSpeed = CVector(0, 0, 0);
	gCj = s;
	gOffT = 0;
	gTaskT = 99;
	return true;
}
static void
StartRoute(int i, float from) {
	CPed *p = FindPlayerPed();
	if(!p || i < 0 || i >= (int)gRoutes.size()) return;
	Route &r = gRoutes[i];
	gRoute = i;
	if(from > r.len - 5) from = 0;
	gRail = gStart = from;
	gElapsed = from > 0 ? r.resumeTime : 0;
	gGait = STAND;
	gCmd = 0;
	gFitAcc = gFitRunAcc = gSaveT = 0;
	gGain[0] = gGain[1] = gGain[2] = 0;
	gOldMaxWanted = CWanted::MaximumWantedLevel;
	CVector v = At(r, from);
	if(p->bInVehicle) Command<Commands::WARP_CHAR_FROM_CAR_TO_COORD>(Ped(p), v.x, v.y, v.z + 1);
	Command<0x04BB>(0);
	Command<0x0860>(Ped(p), 0); // outdoors
	Command<Commands::REQUEST_COLLISION>(v.x, v.y);
	Command<Commands::LOAD_SCENE>(v.x, v.y, v.z);
	Command<Commands::SET_CHAR_COORDINATES>(Ped(p), v.x, v.y, v.z + 1);
	gState = PLACING;
	gPlaceT = 0;
	PeacefulOn(p);
	Log("start %s at %.0f m of %.0f", r.id.c_str(), from, r.len);
}
static void
Fitness(float metres, bool running, bool flush = false) {
	gFitAcc += metres;
	if(running) gFitRunAcc += metres;
	if(gFitAcc <= 0 || (gFitAcc < 50 && !flush)) return;
	float km = gFitAcc / 1000, runShare = gFitRunAcc / gFitAcc;
	gFitAcc = gFitRunAcc = 0;
	float d[3] = { -cfg.fat * km, cfg.stamina * km, (cfg.muscleWalk + (cfg.muscleRun - cfg.muscleWalk) * runShare) * km };
	for(int k = 0; k < 3; k++) {
		float old = CStats::GetStatValue(STAT_FAT + k), now = std::clamp(old + d[k], 0.0f, 1000.0f);
		CStats::SetStatValue(STAT_FAT + k, now);
		gGain[k] += now - old;
	}
}
static bool gReopen; // a route was just completed: the map comes back once its result has been shown
// Every distance shown is real: route metres divided by cfg.scale (CJ covers that many game metres per metre on the belt).
static void
StopRoute(bool finished) {
	CPed *p = FindPlayerPed();
	Route &r = gRoutes[gRoute];
	char a[128], b[128];
	float walked = (gRail - gStart) / cfg.scale;
	Fitness(0, false, true);
	if(finished) {
		r.done++;
		bool record = r.best <= 0 || gElapsed < r.best;
		if(record) r.best = gElapsed;
		r.resume = r.resumeTime = 0;
		snprintf(a, sizeof a, "%s complete%s", r.name.c_str(), record && r.done > 1 ? " - new best time" : "");
	} else {
		r.resume = gRail;
		r.resumeTime = gElapsed;
		snprintf(a, sizeof a, "Stopped at %.2f of %.2f km - saved", gRail / (1000 * cfg.scale), r.len / (1000 * cfg.scale));
	}
	snprintf(b, sizeof b, "%.2f km walked   stamina %+.0f   muscle %+.0f   fat %+.0f", walked / 1000, gGain[1], gGain[2], gGain[0]);
	Banner(a, b);
	SaveProgress();
	PeacefulOff(p);
	if(p) {
		Command<Commands::CLEAR_CHAR_TASKS>(Ped(p));
		if(fabsf(gGain[0]) + fabsf(gGain[2]) >= 1) Command<0x070D>(0); // CJ's body follows his fat and muscle
	}
	Log("%s %s at %.0f m, %.0f s; %s", finished ? "finished" : "stopped", r.id.c_str(), gRail, gElapsed, b);
	gState = IDLE;
	gRoute = -1;
	gReopen = finished;
}
// Pedestrians in CJ's way step aside: whoever stands within a few metres ahead of him near the rail is sent walking to
// the side they are already on, and anyone he is actually touching is slid out of the way as well.
static float gAsideT;
static void
MakeWay(CPed *p, const CVector &dir, float dt) {
	bool task = (gAsideT += dt) > 0.8f;
	if(task) gAsideT = 0;
	CVector me = p->GetPosition(), side(dir.y, -dir.x, 0);
	for(CPed *q : CPools::ms_pPedPool) {
		if(q == p || q->bInVehicle || q->m_fHealth <= 0 || !q->m_matrix) continue;
		CVector d = q->GetPosition() - me;
		if(fabsf(d.z) > 2) continue;
		float ahead = d.x * dir.x + d.y * dir.y, lat = d.x * side.x + d.y * side.y;
		if(ahead < -0.6f || ahead > 5 || fabsf(lat) > 1.3f) continue;
		float sgn = lat < 0 ? -1.0f : 1.0f;
		if(task) {
			CVector t = q->GetPosition() + side * (sgn * (2.6f - fabsf(lat))) + dir * 0.5f;
			Command<Commands::TASK_GO_STRAIGHT_TO_COORD>(Ped(q), t.x, t.y, t.z, 4, 2000);
		}
		if(ahead < 1.1f && fabsf(lat) < 0.8f) q->m_matrix->pos += side * (sgn * 1.8f * dt);
	}
}
static void
Walk(CPed *p, float dt) {
	Route &r = gRoutes[gRoute];
	gSpeed = Signal() ? gKmh / 3.6f : 0;
	if(gSpeed < 0.08f) gSpeed = 0;
	float step = gSpeed * dt;
	gRail += step * cfg.scale;
	gLifeM += step;
	if(gSpeed > 0) {
		gElapsed += dt;
		gLifeS += dt;
	}
	Fitness(step, gSpeed >= cfg.runFrom);
	if((gSaveT += dt) > 10) {
		gSaveT = 0;
		r.resume = gRail;
		r.resumeTime = gElapsed;
		SaveProgress();
	}
	if(gRail >= r.len) {
		gRail = r.len;
		StopRoute(true);
		return;
	}

	CVector pos = p->GetPosition();
	float lat;
	gCj = Project(r, pos, gCj, &lat);
	float err = gRail - gCj;
	if(fabsf(err) > 12 || lat > 6) {
		if((gOffT += dt) > 1.0f) {
			Log("off the route (%.1f m behind, %.1f m beside): put back", err, lat);
			Place(p, gRail, true);
			return;
		}
	} else
		gOffT = 0;
	if(cfg.peaceful && p->m_fHealth < 50) p->m_fHealth = 100;
	if(gSpeed > 0) {
		CVector dir;
		At(r, gCj, &dir);
		MakeWay(p, dir, dt);
	}

	// what CJ must do to stay on the rail point: the belt's speed plus a share of the gap
	float v = gSpeed * cfg.scale;                                                    // the belt in game metres
	gCmd = v > 0 ? std::max(v * 0.5f, v + 0.8f * err) : err > 1.5f ? 0.8f * err : 0; // never a halt while the belt moves
	int gait = gCmd < 0.1f ? STAND : gGait == STAND ? WALK : gGait;
	if(gait != STAND) { // a quarter km/h of slack so the gait does not flutter
		float h = 0.07f;
		if(gSpeed > cfg.sprintFrom + h)
			gait = SPRINT;
		else if(gSpeed > cfg.runFrom + h && gait < RUN)
			gait = RUN;
		if(gait == SPRINT && gSpeed < cfg.sprintFrom - h) gait = RUN;
		if(gait == RUN && gSpeed < cfg.runFrom - h) gait = WALK;
	}
	// the gait's own pace, learnt from how fast CJ really went at the last animation speed
	float real = CVector(p->m_vecMoveSpeed.x, p->m_vecMoveSpeed.y, 0).Magnitude() * 50;
	gGaitT = gait == gGait ? gGaitT + dt : 0;
	if(gGait > STAND && gGaitT > 1.2f && real > 0.1f) {
		float n = std::clamp(real / gFactor, gNominal[gGait] * 0.6f, gNominal[gGait] * 1.6f);
		gNominal[gGait] += (n - gNominal[gGait]) * std::min(dt * 1.5f, 0.2f);
	}
	gTaskT += dt;
	if(gait == STAND) {
		if(gGait != STAND || gTaskT > 1.5f) {
			Command<Commands::TASK_STAND_STILL>(Ped(p), 2500);
			gTaskT = 0;
		}
	} else {
		if(gait != gGait || gTaskT > 0.35f) {
			CVector t = At(r, gCj + 6 + gCmd * 1.2f);
			Command<Commands::TASK_GO_STRAIGHT_TO_COORD>(Ped(p), t.x, t.y, t.z + 1.0f, kMoveState[gait], -1);
			gTaskT = 0;
		}
		// the belt runs on real time, CJ on the game's: when the game falls behind (low frame rate) he has to move faster in its time
		if(dt > 0.001f) gRate += (std::clamp(CTimer::ms_fTimeStep / 50.0f / dt, 0.3f, 1.2f) - gRate) * 0.05f;
		gFactor = std::clamp(gCmd / gRate / gNominal[gait], 0.05f, 2.5f);
		for(unsigned id = 0; id < 3; id++)
			if(CAnimBlendAssociation *x = RpAnimBlendClumpGetAssociation(p->m_pRwClump, id)) x->m_fSpeed = gFactor;
	}
	gGait = gait;
	if(cfg.tLog && (gLogT += dt) > 1) {
		gLogT = 0;
		Log("rail %.1f cj %.1f err %.1f lat %.1f belt %.2f cmd %.2f real %.2f gait %d factor %.2f rate %.2f nominal %.2f %.2f %.2f pos "
			"%.0f %.0f %.0f",
			gRail, gCj, err, lat, gSpeed, gCmd, real, gGait, gFactor, gRate, gNominal[1], gNominal[2], gNominal[3], pos.x, pos.y, pos.z);
	}
}

// ---------------------------------------------------------------- keys
static bool gKeyWas[256]; // each key's state last frame, for Hit
static bool
Hit(int vk) {
	bool now = (GetAsyncKeyState(vk) & 0x8000) != 0 && GetForegroundWindow() == RsGlobal.ps->window;
	bool hit = now && !gKeyWas[vk & 255];
	gKeyWas[vk & 255] = now;
	return hit;
}
// the whole map's 12 x 12 tiles in memory while the menu is up; afterwards only the ones the radar wants
static void
MapTiles(bool all) {
	CVector c = FindPlayerPed()->GetPosition();
	int cx = (int)((c.x + 3000) / 500), cy = (int)((3000 - c.y) / 500);
	for(int i = 0; i < 12; i++)
		for(int j = 0; j < 12; j++)
			if(all || (abs(i - cx) <= 1 && abs(j - cy) <= 1))
				CRadar::RequestMapSection(i, j);
			else
				CRadar::RemoveMapSection(i, j);
	if(all) CStreaming::LoadAllRequestedModels(false);
}
static void
OpenMenu() {
	Log("menu open");
	gState = MENU;
	gMsgT = 0;
	Command<Commands::SET_PLAYER_CONTROL>(0, 0);
	Command<0x0581>(0);
	MapTiles(true);
} // radar off: it would unload the far tiles
static void
CloseMenu() {
	gState = IDLE;
	Command<Commands::SET_PLAYER_CONTROL>(0, 1);
	Command<0x0581>(1);
	MapTiles(false);
}

static float gUp, gTestWalk; // seconds since the session's new game; the test run's walk so far
static bool gTestDone;       // the test run's opening (route map or route) has been done
static bool gActive, gFresh; // the session was started with the main menu's Treadmill entry; its new game has not been prepared yet
static void
Process() {
	if(!gActive) return;
	DWORD now = GetTickCount();
	float dt = std::min((now - gLastTick) / 1000.0f, 0.25f);
	gLastTick = now;
	PollSensor();
	CPed *p = FindPlayerPed();
	if(!p || CTimer::m_UserPause || CTimer::m_CodePause || FrontEndMenuManager.m_bMenuActive) return;
	if(gFresh) { // a new game without its story scripts
		gFresh = false;
		gUp = 0;
		gTestDone = false;
		CTheScripts::pActiveScripts = 0;
		Command<Commands::DO_FADE>(500, 1);
		Command<Commands::SWITCH_WIDESCREEN>(0);
		Command<Commands::RESTORE_CAMERA_JUMPCUT>();
		Command<0x087B>(0, "VEST", "VEST", 0);
		Command<0x087B>(0, "JEANSDENIM", "JEANS", 2);
		Command<0x087B>(0, "SNEAKERBINCBLK", "SNEAKER", 3);
		Command<0x087B>(0, "PLAYER_FACE", "HEAD", 1); // the clothes the story would have put on him
		for(int k = 0; k < 3; k++)
			if(gFit[k] >= 0) CStats::SetStatValue(STAT_FAT + k, gFit[k]);
		Command<0x070D>(0);
		Command<Commands::SET_PLAYER_CONTROL>(0, 1);
	}
	gUp += dt;
	if(cfg.tSkipCuts && CCutsceneMgr::ms_running && !CCutsceneMgr::ms_wasCutsceneSkipped && CCutsceneMgr::ms_cutsceneProcessing)
		CCutsceneMgr::SkipCutscene();
	if(gMsgT > 0) gMsgT -= dt;
	bool key = Hit(cfg.menuKey), upK = Hit(VK_UP), downK = Hit(VK_DOWN), enter = Hit(VK_RETURN), again = Hit('R');
	upK |= Hit(VK_LEFT);
	downK |= Hit(VK_RIGHT);
	if(!gTestDone && gUp > 2 && !CCutsceneMgr::ms_running && gState == IDLE) { // the session opens on the route map
		bool direct = !cfg.tMenu && !cfg.tRoute.empty();                       // test runs: straight onto a route
		for(size_t i = 0; i < gRoutes.size(); i++)
			if(!direct && gRoutes[i].id == cfg.tRoute) gSel = (int)i;
		if(!direct) {
			key = true;
			gTestDone = true;
		} else
			for(size_t i = 0; i < gRoutes.size(); i++)
				if(gRoutes[i].id == cfg.tRoute) {
					StartRoute((int)i, cfg.tStartAt > 0 ? cfg.tStartAt : gRoutes[i].resume);
					gTestDone = true;
					return;
				}
	}
	switch(gState) {
	case IDLE:
		if((key || (gReopen && gMsgT < 3)) && !gRoutes.empty() && !CCutsceneMgr::ms_running) {
			gReopen = false;
			OpenMenu();
		}
		break;
	case MENU: {
		int n = (int)gRoutes.size();
		if(upK) gSel = (gSel + n - 1) % n;
		if(downK) gSel = (gSel + 1) % n;
		if(key)
			CloseMenu();
		else if(enter || again) {
			CloseMenu();
			StartRoute(gSel, again ? 0 : gRoutes[gSel].resume);
		}
		break;
	}
	case PLACING:
		if(Place(p, gRail, (gPlaceT += dt) > 4)) {
			Command<Commands::SET_CAMERA_BEHIND_PLAYER>();
			gState = WALKING;
		} else {
			CVector v = At(gRoutes[gRoute], gRail);
			Command<Commands::SET_CHAR_COORDINATES>(Ped(p), v.x, v.y, v.z + 1);
		}
		break;
	case WALKING:
		if(cfg.peaceful && (gStopT += dt) > 0.5f) {
			gStopT = 0;
			PeacefulOn(p);
		}
		if(key || (cfg.tStopAfter > 0 && (gTestWalk += dt) > cfg.tStopAfter)) {
			gTestWalk = -1e9f;
			StopRoute(false);
			break;
		}
		Walk(p, dt);
		if(gState == WALKING) { // the camera swings slowly round to behind CJ
			CCam &c = TheCamera.m_aCams[TheCamera.m_nActiveCam];
			if(c.m_nMode == MODE_FOLLOWPED) {
				float d = p->m_fCurrentRotation - 1.5707963f - c.m_fHorizontalAngle;
				while(d > 3.1415927f) d -= 6.2831853f;
				while(d < -3.1415927f) d += 6.2831853f;
				c.m_fHorizontalAngle += std::clamp(d * 1.2f, -0.7f, 0.7f) * dt;
			}
		}
		break;
	}
}

// ---------------------------------------------------------------- drawing (units: 1/448 of the screen height)
static float
U(float a) {
	return a * RsGlobal.maximumHeight / 448.0f;
}
static void
Text(float x, float y, const char *s, float size, CRGBA c, eFontAlignment al = ALIGN_LEFT, float wrapAt = 0) {
	CFont::SetBackground(false, false);
	CFont::SetProportional(true);
	CFont::SetJustify(false);
	CFont::SetOrientation(al);
	CFont::SetFontStyle(FONT_SUBTITLES);
	CFont::SetEdge(1);
	CFont::SetDropColor(CRGBA(0, 0, 0, c.a));
	CFont::SetColor(c);
	CFont::SetScale(U(size * 0.4f), U(size));
	CFont::SetWrapx(wrapAt > 0 ? U(wrapAt) : (float)RsGlobal.maximumWidth);
	CFont::SetRightJustifyWrap(0);
	CFont::SetCentreSize((float)RsGlobal.maximumWidth);
	CFont::PrintString(U(x), U(y), s);
}
static void
Box(float x, float y, float w, float h, CRGBA c) {
	CSprite2d::DrawRect(CRect(U(x), U(y), U(x + w), U(y + h)), c);
}
static const char *
Time(float s, char (&b)[32]) {
	int t = (int)s;
	if(t >= 3600)
		snprintf(b, sizeof b, "%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60);
	else
		snprintf(b, sizeof b, "%d:%02d", t / 60, t % 60);
	return b;
}
static const CRGBA kWhite(235, 235, 235, 255), kGrey(170, 170, 170, 255), kGold(240, 190, 70, 255), kGreen(110, 210, 120, 255),
	kRed(235, 80, 70, 255);

static void
DrawHud() {
	Route &r = gRoutes[gRoute];
	char b[160], t[32];
	float x = 18, y = 150, w = 205;
	Box(x, y, w, 92, CRGBA(0, 0, 0, 150));
	Text(x + 8, y + 5, r.name.c_str(), 0.85f, kGold);
	snprintf(b, sizeof b, "%.1f km/h", gSpeed * 3.6f);
	Text(x + 8, y + 19, b, 1.7f, kWhite);
	Text(x + w - 8, y + 27, Time(gElapsed, t), 1.1f, kWhite, ALIGN_RIGHT);
	Box(x + 8, y + 50, w - 16, 5, CRGBA(255, 255, 255, 60));
	Box(x + 8, y + 50, (w - 16) * std::min(gRail / r.len, 1.0f), 5, kGreen);
	snprintf(b, sizeof b, "%.2f / %.2f km", gRail / (1000 * cfg.scale), r.len / (1000 * cfg.scale));
	Text(x + 8, y + 59, b, 0.85f, kWhite);
	snprintf(b, sizeof b, "%.2f km to go", (r.len - gRail) / (1000 * cfg.scale));
	Text(x + w - 8, y + 59, b, 0.85f, kGrey, ALIGN_RIGHT);
	if(!Signal())
		Text(x + 8, y + 74, gStatus, 0.85f, kRed);
	else if(gSpeed == 0)
		Text(x + 8, y + 74, "Belt stopped", 0.85f, kGrey);
	else {
		snprintf(b, sizeof b, "today %.2f km", (gRail - gStart) / cfg.scale / 1000);
		Text(x + 8, y + 74, b, 0.85f, kGrey);
	}
}
// the menu: the map of San Andreas with every route on it and the chosen one picked out, the list and its details beside it
static float gMx, gMy, gMs; // the map's corner and side on screen
static void
Dot(const CVector &w, float size, CRGBA c) {
	Box(gMx + (w.x + 3000) / 6000 * gMs - size / 2, gMy + (3000 - w.y) / 6000 * gMs - size / 2, size, size, c);
}
static void
Trace(const Route &r, float size, CRGBA c) {
	float next = 0, gap = 6000 / gMs * size * 0.6f;
	for(size_t i = 0; i < r.p.size(); i++)
		if(r.cum[i] >= next || i + 1 == r.p.size()) {
			Dot(r.p[i], size, c);
			next = r.cum[i] + gap;
		}
}
static void
DrawMenu() {
	float W = RsGlobal.maximumWidth / U(1), M = 304, cw = 250, x = (W - M - cw - 14) / 2, y = 62;
	char b[200], t[32], t2[32];
	Box(x - 8, y - 8, M + cw + 30, M + 16, CRGBA(0, 0, 0, 215));
	gMx = x;
	gMy = y;
	gMs = M;
	RwRenderStateSet(rwRENDERSTATETEXTUREFILTER, (void *)rwFILTERLINEAR);
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void *)FALSE);
	for(int i = 0; i < 12; i++)
		for(int j = 0; j < 12; j++) {
			CRadar::RequestMapSection(i, j);
			CRadar::DrawRadarSectionMap(
				i, j, CRect(U(x + M * i / 12), U(y + M * j / 12), U(x + M * (i + 1) / 12), U(y + M * (j + 1) / 12)));
		}
	int n = (int)gRoutes.size();
	Route &r = gRoutes[gSel];
	for(int i = 0; i < n; i++)
		if(i != gSel) Trace(gRoutes[i], 2.4f, CRGBA(0, 0, 0, 150));
	for(int i = 0; i < n; i++)
		if(i != gSel) Trace(gRoutes[i], 1.8f, gRoutes[i].done ? CRGBA(150, 230, 160, 200) : CRGBA(255, 255, 255, 170));
	Trace(r, 4.6f, CRGBA(0, 0, 0, 255));
	Trace(r, 3.0f, kGold);
	Dot(r.p.back(), 8.5f, CRGBA(0, 0, 0, 255));
	Dot(r.p.back(), 6.5f, kRed);
	Dot(r.p[0], 8.5f, CRGBA(0, 0, 0, 255));
	Dot(r.p[0], 6.5f, kGreen);
	if(r.resume > 5) {
		Dot(At(r, r.resume), 7.5f, CRGBA(0, 0, 0, 255));
		Dot(At(r, r.resume), 5.5f, kWhite);
	}
	Box(x + 4, y + M - 15, 5, 5, kGreen);
	Text(x + 12, y + M - 18, "start", 0.75f, kWhite);
	Box(x + 44, y + M - 15, 5, 5, kRed);
	Text(x + 52, y + M - 18, "finish", 0.75f, kWhite);
	if(r.resume > 5) {
		Box(x + 88, y + M - 15, 5, 5, kWhite);
		Text(x + 96, y + M - 18, "you stopped here", 0.75f, kWhite);
	}

	float cx = x + M + 14, right = cx + cw;
	Text(cx, y - 2, "TREADMILL ROUTES", 1.15f, kGold);
	snprintf(b, sizeof b, "all time %.1f km in %s", gLifeM / 1000, Time((float)gLifeS, t));
	Text(cx, y + 15, b, 0.8f, kGrey);
	int first = std::clamp(gSel - 6, 0, std::max(0, n - 12));
	for(int i = first; i < n && i < first + 12; i++) {
		Route &q = gRoutes[i];
		float ry = y + 32 + (i - first) * 14.5f;
		bool sel = i == gSel;
		if(sel) Box(cx - 4, ry - 1, cw + 8, 14, CRGBA(240, 190, 70, 70));
		if(q.done)
			Box(cx, ry + 4, 4, 4, kGreen);
		else if(q.resume > 5)
			Box(cx, ry + 4, 4, 4, kWhite);
		Text(cx + 8, ry, q.name.c_str(), 0.8f, sel ? kWhite : kGrey);
		snprintf(b, sizeof b, "%.1f km", q.len / (1000 * cfg.scale));
		Text(right, ry, b, 0.85f, sel ? kWhite : kGrey, ALIGN_RIGHT);
	}
	float dy = y + 32 + 12 * 14.5f + 6;
	Box(cx, dy - 4, cw, 1, CRGBA(255, 255, 255, 70));
	Text(cx, dy, r.desc.c_str(), 0.8f, kWhite, ALIGN_LEFT, right);
	if(r.done)
		snprintf(b, sizeof b, "Completed %d time%s, best %s", r.done, r.done > 1 ? "s" : "", Time(r.best, t));
	else
		snprintf(b, sizeof b, "Not completed yet");
	Text(cx, dy + 38, b, 0.8f, r.done ? kGreen : kGrey);
	if(r.resume > 5) {
		snprintf(b, sizeof b, "Enter: continue from %.2f km (%s)", r.resume / (1000 * cfg.scale), Time(r.resumeTime, t2));
		Text(cx, dy + 52, b, 0.8f, kGold);
		Text(cx, dy + 64, "R: start over", 0.8f, kGold);
	} else
		Text(cx, dy + 52, "Enter: start", 0.8f, kGold);
	Text(cx, dy + 78, "Arrows: choose    F6: close", 0.75f, kGrey);
	Text(cx, dy + 90, gStatus, 0.75f, Signal() ? kGreen : kRed);
}
static void
Draw() {
	if(!gActive || !FindPlayerPed() || FrontEndMenuManager.m_bMenuActive) return;
	if(gState == MENU)
		DrawMenu();
	else if((gState == WALKING || gState == PLACING) && cfg.hud)
		DrawHud();
	else if(gMsgT > 0) {
		float W = RsGlobal.maximumWidth / U(1);
		Box(W / 2 - 200, 96, 400, 40, CRGBA(0, 0, 0, 170));
		Text(W / 2, 101, gMsg[0], 1.0f, kGold, ALIGN_CENTER);
		Text(W / 2, 118, gMsg[1], 0.8f, kWhite, ALIGN_CENTER);
	}
}

// ---------------------------------------------------------------- start-up
// The plugin adds one entry, "Treadmill", to the game's main menu and does nothing else until a game is started with it.
// That entry starts a new game; a game started or loaded in any other way leaves the plugin switched off.
enum { kMainPage = 34, kEntry = 1, kNewGame = 14 };
static const char kLabelKey[] = "TREADML";
static SafetyHookInline gGetText;
static const char *__fastcall
GetText(CText *t, void *, const char *key) {
	if(key && !strcmp(key, kLabelKey)) return "Treadmill";
	return gGetText.thiscall<const char *>(t, key);
}
// The front end calls this at the moment a game is started or loaded: the entry under the cursor right then says whether it
// was Treadmill (later, during the loading, the mouse can already be over another entry).
static safetyhook::InlineHook gDoSettings;
static bool gWant;
static int __fastcall
DoSettings(CMenuManager *m, void *) {
	gWant = m->m_nCurrentMenuPage == kMainPage && m->m_nCurrentMenuEntry == kEntry;
	return gDoSettings.thiscall<int>(m);
}
static void
AddMenuEntry() {
	CMenuScreen &m = aScreens[kMainPage];
	auto *e = m.m_aEntries;
	if(!strcmp(e[kEntry].m_EntryName, kLabelKey)) return;
	for(int i = NUM_ENTRIES - 1; i > kEntry; i--) e[i] = e[i - 1]; // Start Game, Treadmill, Options, Quit
	e[kEntry].m_nAction = kNewGame;
	snprintf(e[kEntry].m_EntryName, sizeof e[kEntry].m_EntryName, "%s", kLabelKey);
	e[kEntry].m_nTargetMenu = 0;
	gGetText = safetyhook::create_inline((void *)0x6A0050, (void *)GetText);
	gDoSettings = safetyhook::create_inline((void *)0x573330, (void *)DoSettings);
}
static void
GameStarted() { // a game has just been started or loaded: was it the Treadmill entry?
	bool on = gWant;
	if(gActive && gRoute >= 0) {
		gRoutes[gRoute].resume = gRail;
		gRoutes[gRoute].resumeTime = gElapsed;
		SaveProgress();
	}
	gState = IDLE;
	gRoute = -1;
	gActive = on;
	gFresh = on;
	if(!on) {
		StopSensor();
		return;
	}
	if(!gLog) gLog = fopen(File("treadmill.log").c_str(), "w");
	if(gRoutes.empty()) {
		LoadConfig();
		LoadRoutes();
		LoadProgress();
	}
	StartSensor();
	gLastTick = GetTickCount();
	Log("treadmill session started");
}
static DWORD WINAPI
NewGameThread(void *) { // test runs only: straight from the front end into a treadmill session
	for(;;) {
		if(*(int *)0xC8D4C0 == 7) {
			gWant = true;
			FrontEndMenuManager.m_bMenuActive = false;
		}
		if(*(int *)0xC8D4C0 == 9) {
			CTimer::m_UserPause = false;
			return 0;
		}
		Sleep(20);
	}
}
class Treadmill {
public:
	Treadmill() {
		HMODULE me = 0;
		GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCSTR)&NewGameThread, &me);
		GetModuleFileNameA(me, gDir, MAX_PATH);
		*(strrchr(gDir, '\\') + 1) = 0;
		AddMenuEntry();
		// No logo and intro videos: under Wine they never end without a key press. The start-up switch's entry for
		// "start the logo video" (state 1) gets the address of "after the videos" (state 5).
		patch::SetUInt(0x748EF8 + 4 * 1, patch::GetUInt(0x748EF8 + 4 * 5));
		Events::initGameEvent += GameStarted;
		Events::reInitGameEvent += GameStarted;
		Events::gameProcessEvent += Process;
		Events::drawHudEvent += Draw;
		if(IniF("Test", "AutoNewGame", 0) != 0) CreateThread(0, 0, NewGameThread, 0, 0, 0);
	}
} gTreadmill;
