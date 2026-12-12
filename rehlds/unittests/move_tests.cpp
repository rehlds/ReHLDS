#include "precompiled.h"
#include "rehlds_tests_shared.h"
#include "cppunitlite/TestHarness.h"

#ifdef REHLDS_FIXES

// The usercmd_t description of delta.lst
static char s_UsercmdDeltaDesc[] =
	"usercmd_t none\n"
	"{\n"
	"	DEFINE_DELTA( lerp_msec, DT_SHORT, 9, 1.0 ),\n"
	"	DEFINE_DELTA( msec, DT_BYTE, 8, 1.0 ),\n"
	"	DEFINE_DELTA( viewangles[1], DT_ANGLE, 16, 1.0 ),\n"
	"	DEFINE_DELTA( viewangles[0], DT_ANGLE, 16, 1.0 ),\n"
	"	DEFINE_DELTA( buttons, DT_SHORT, 16, 1.0 ),\n"
	"	DEFINE_DELTA( forwardmove, DT_SIGNED | DT_FLOAT, 12, 1.0 ),\n"
	"	DEFINE_DELTA( lightlevel, DT_BYTE, 8, 1.0 ),\n"
	"	DEFINE_DELTA( sidemove, DT_SIGNED | DT_FLOAT, 12, 1.0 ),\n"
	"	DEFINE_DELTA( upmove, DT_SIGNED | DT_FLOAT, 12, 1.0 ),\n"
	"	DEFINE_DELTA( impulse, DT_BYTE, 8, 1.0 ),\n"
	"	DEFINE_DELTA( viewangles[2], DT_ANGLE, 16, 1.0 ),\n"
	"	DEFINE_DELTA( impact_index, DT_INTEGER, 6, 1.0 ),\n"
	"	DEFINE_DELTA( impact_position[0], DT_SIGNED | DT_FLOAT, 16, 8.0 ),\n"
	"	DEFINE_DELTA( impact_position[1], DT_SIGNED | DT_FLOAT, 16, 8.0 ),\n"
	"	DEFINE_DELTA( impact_position[2], DT_SIGNED | DT_FLOAT, 16, 8.0 )\n"
	"}\n";

// The player movement the game module has run
struct PlayerMoves_t
{
	int calls;
	int msec;
};

static PlayerMoves_t g_Moves;

static void Stub_CmdStart(const edict_t *player, const usercmd_t *cmd, unsigned int random_seed) {}
static void Stub_CmdEnd(const edict_t *player) {}
static void Stub_PlayerThink(edict_t *player) {}
static void Stub_SetAbsBox(edict_t *ent) {}
static int Stub_AllowLagCompensation() { return 0; }

// Moves the player along x at the speed of the command, the way PM_Move does on open ground
static void Stub_PM_Move(playermove_t *ppmove, qboolean server)
{
	g_Moves.calls++;
	g_Moves.msec += ppmove->cmd.msec;
	ppmove->origin[0] += ppmove->cmd.forwardmove * ppmove->frametime;
	ppmove->onground = -1;
}

static usercmd_t MoveCmd(int msec, float forwardmove)
{
	usercmd_t cmd{};
	cmd.msec = msec;
	cmd.forwardmove = forwardmove;
	return cmd;
}

static const int MOVE_TEST_FRAMES = 64;

static client_t s_Clients[2];
static client_frame_t s_Frames[MOVE_TEST_FRAMES];
static edict_t s_Edicts[2];
static byte s_Datagram[NET_MAX_MESSAGE];

// One active player on an empty server: its client messages go through the netchan and the move parsing
// of the engine, its movement goes to Stub_PM_Move
class MoveTestServer
{
public:
	MoveTestServer()
	{
		m_savedEntityInterface = gEntityInterface;
		m_savedClients = g_psvs.clients;
		m_savedMaxClients = g_psvs.maxclients;
		m_savedActive = g_psv.active;
		m_savedEdicts = g_psv.edicts;
		m_savedNumEdicts = g_psv.num_edicts;
		m_savedMaxEdicts = g_psv.max_edicts;
		m_savedUsercmdDelta = g_pusercmddelta;
		m_savedNetMessage = net_message;
		m_savedNetFrom = net_from;
		m_savedRealtime = realtime;
		m_savedClockWindow = clockwindow.value;
		m_savedAreaNode = sv_areanodes[0];
		m_savedNumAreaNodes = sv_numareanodes;

		gEntityInterface.pfnCmdStart = Stub_CmdStart;
		gEntityInterface.pfnCmdEnd = Stub_CmdEnd;
		gEntityInterface.pfnPlayerPreThink = Stub_PlayerThink;
		gEntityInterface.pfnPlayerPostThink = Stub_PlayerThink;
		gEntityInterface.pfnSetAbsBox = Stub_SetAbsBox;
		gEntityInterface.pfnAllowLagCompensation = Stub_AllowLagCompensation;
		gEntityInterface.pfnPM_Move = Stub_PM_Move;

		DELTA_Init();
		DELTA_ParseDescription("usercmd_t", &m_usercmdDelta, s_UsercmdDeltaDesc);
#ifdef REHLDS_JIT
		g_DeltaJitRegistry.CreateAndRegisterDeltaJIT(m_usercmdDelta);
#endif
		g_pusercmddelta = m_usercmdDelta;

		// A world without entities
		sv_numareanodes = 0;
		vec3_t worldMins = { -4096, -4096, -4096 }, worldMaxs = { 4096, 4096, 4096 };
		SV_CreateAreaNode(AREA_DEPTH, worldMins, worldMaxs);

		Q_memset(s_Edicts, 0, sizeof(s_Edicts));
		g_psv.edicts = s_Edicts;
		g_psv.num_edicts = g_psv.max_edicts = ARRAYSIZE(s_Edicts);
		g_psv.active = TRUE;

		Q_memset(s_Clients, 0, sizeof(s_Clients));
		Q_memset(s_Frames, 0, sizeof(s_Frames));
		g_psvs.clients = s_Clients;
		g_psvs.maxclients = ARRAYSIZE(s_Clients);

		client_t *cl = &s_Clients[0];
		m_gameClient = new CGameClient(0, cl);
		cl->frames = s_Frames;
		cl->edict = &s_Edicts[1];
		cl->connected = cl->active = cl->spawned = cl->fully_connected = TRUE;

		// SV_WriteSpawn starts the command time of the client, Cvar_RegisterVariable gives clockwindow its default
		realtime = 100.0;
		cl->connecttime = realtime;
		clockwindow.value = 0.5f;
		m_lastSequence = 0;

		netadr_t adr;
		Q_memset(&adr, 0, sizeof(adr));
		adr.type = NA_IP;
		adr.ip[0] = 127;
		adr.ip[3] = 1;
		adr.port = 27005;

		Netchan_Setup(NS_SERVER, &cl->netchan, adr, 0, cl, NULL);

		g_UserCmdTimeLimiter.ClientConnected(0);
		g_MoveCommandRateLimiter.ClientConnected(0);
		Q_memset(&g_Moves, 0, sizeof(g_Moves));
	}

	~MoveTestServer()
	{
		delete m_gameClient;
		DELTA_FreeDescription(&m_usercmdDelta);
		DELTA_Shutdown();

		gEntityInterface = m_savedEntityInterface;
		g_psvs.clients = m_savedClients;
		g_psvs.maxclients = m_savedMaxClients;
		g_psv.active = m_savedActive;
		g_psv.edicts = m_savedEdicts;
		g_psv.num_edicts = m_savedNumEdicts;
		g_psv.max_edicts = m_savedMaxEdicts;
		g_pusercmddelta = m_savedUsercmdDelta;
		net_message = m_savedNetMessage;
		net_from = m_savedNetFrom;
		realtime = m_savedRealtime;
		clockwindow.value = m_savedClockWindow;
		sv_areanodes[0] = m_savedAreaNode;
		sv_numareanodes = m_savedNumAreaNodes;
		host_client = NULL;
		sv_player = NULL;
	}

	// Sends the clc_move the client builds in CL_Move: cmds[0] is the newest command, the backups follow the new ones.
	// The client skips a sequence number for every command it holds back, so a gap reads as lost packets.
	void SendMove(int sequence, int numcmds, int numbackup, const usercmd_t *cmds)
	{
		sizebuf_t buf;
		Q_memset(&buf, 0, sizeof(buf));
		buf.buffername = "test move";
		buf.data = s_Datagram;
		buf.maxsize = sizeof(s_Datagram);

		MSG_WriteLong(&buf, sequence);
		MSG_WriteLong(&buf, 0);
		MSG_WriteByte(&buf, clc_move);

		int lengthPos = buf.cursize;
		MSG_WriteByte(&buf, 0); // length
		MSG_WriteByte(&buf, 0); // checksum
		MSG_WriteByte(&buf, 0); // packet loss
		MSG_WriteByte(&buf, numbackup);
		MSG_WriteByte(&buf, numcmds);

		usercmd_t nullcmd{};
		const usercmd_t *from = &nullcmd;
		for (int i = numcmds + numbackup - 1; i >= 0; i--)
		{
			MSG_StartBitWriting(&buf);
			DELTA_WriteDelta((byte *)from, (byte *)&cmds[i], TRUE, m_usercmdDelta, NULL);
			MSG_EndBitWriting(&buf);
			from = &cmds[i];
		}

		int checkedLen = buf.cursize - lengthPos - 2;
		buf.data[lengthPos] = checkedLen;
		buf.data[lengthPos + 1] = COM_BlockSequenceCRCByte(&buf.data[lengthPos + 2], checkedLen, sequence);
		COM_Munge(&buf.data[lengthPos + 2], checkedLen, sequence);
		COM_Munge2(&buf.data[8], buf.cursize - 8, sequence & 0xFF);

		// The client makes a command every 10 ms and skips a sequence number for each one it holds back
		realtime += 0.01 * (sequence - m_lastSequence);
		m_lastSequence = sequence;
		g_UserCmdTimeLimiter.Frame();

		net_message.data = buf.data;
		net_message.maxsize = buf.maxsize;
		net_message.cursize = buf.cursize;

		client_t *cl = &s_Clients[0];
		net_from = cl->netchan.remote_address;
		if (Netchan_Process(&cl->netchan))
			SV_ExecuteClientMessage(cl);
	}

	client_t *Client() { return &s_Clients[0]; }
	float OriginX() const { return s_Edicts[1].v.origin[0]; }

	// How far the commands the client has run are ahead of the time it has spent on the server
	double CmdTimeAhead() const { return s_Clients[0].cmdtime - (realtime - s_Clients[0].connecttime); }

private:
	CGameClient *m_gameClient;
	delta_t *m_usercmdDelta;
	int m_lastSequence;

	DLL_FUNCTIONS m_savedEntityInterface;
	client_t *m_savedClients;
	int m_savedMaxClients;
	qboolean m_savedActive;
	edict_t *m_savedEdicts;
	int m_savedNumEdicts;
	int m_savedMaxEdicts;
	delta_t *m_savedUsercmdDelta;
	sizebuf_t m_savedNetMessage;
	netadr_t m_savedNetFrom;
	double m_savedRealtime;
	float m_savedClockWindow;
	areanode_t m_savedAreaNode;
	int m_savedNumAreaNodes;
};

// A client holds back fifteen commands without ever sending them and then sends the backups alone, which the server
// counts as sixteen dropped commands: the last command it ran must not be replayed for the ones the backups lack
TEST(BackupOnlyMoveReplaysNoLastCmd, Move, 1000)
{
	EngineInitializer engInitGuard;
	MoveTestServer server;

	usercmd_t idle = MoveCmd(10, 0);

	usercmd_t prime[] = { MoveCmd(255, 250), idle, idle };
	server.SendMove(1, 1, 2, prime);
	float primed = server.OriginX();
	CHECK("The long command moves the player", primed > 50.0f);

	Q_memset(&g_Moves, 0, sizeof(g_Moves));
	usercmd_t backups[] = { idle, idle };
	server.SendMove(17, 0, 2, backups);
	LONGS_EQUAL("Only the backups run", 2, g_Moves.calls);
	LONGS_EQUAL("for their own time", 20, g_Moves.msec);
	DOUBLES_EQUAL("No movement is replayed", primed, server.OriginX(), 0.001);
	DOUBLES_EQUAL("The time base accounts for the commands that ran", host_frametime + g_psv.time, server.Client()->svtimebase, 0.0001);

	Q_memset(&g_Moves, 0, sizeof(g_Moves));
	usercmd_t walk[] = { MoveCmd(10, 250), idle, idle };
	server.SendMove(18, 1, 2, walk);
	LONGS_EQUAL("The next message runs its own command only", 1, g_Moves.calls);
	DOUBLES_EQUAL("which moves the player", primed + 2.5f, server.OriginX(), 0.001);
}

// The same gap followed by a message with one empty new command: lastcmd stands for the dropped commands only while
// their time has passed on the server, so the client gets no further ahead of it than clockwindow
TEST(SkippedSequencesReplayElapsedTimeOnly, Move, 1000)
{
	EngineInitializer engInitGuard;
	MoveTestServer server;

	usercmd_t idle = MoveCmd(10, 0);

	usercmd_t prime[] = { MoveCmd(255, 250), idle, idle };
	server.SendMove(1, 1, 2, prime);
	float primed = server.OriginX();

	usercmd_t release[] = { MoveCmd(0, 0), idle, idle };
	server.SendMove(17, 1, 2, release);
	CHECK("The client gets no further ahead of the server than clockwindow", server.CmdTimeAhead() <= clockwindow.value + 0.001);
	CHECK("The replays move the player by clockwindow at most", server.OriginX() - primed <= 250 * clockwindow.value);
	float released = server.OriginX();

	Q_memset(&g_Moves, 0, sizeof(g_Moves));
	usercmd_t walk[] = { MoveCmd(10, 250), idle, idle };
	server.SendMove(18, 1, 2, walk);
	LONGS_EQUAL("The next message runs its own command only", 1, g_Moves.calls);
	DOUBLES_EQUAL("which moves the player", released + 2.5f, server.OriginX(), 0.001);
}

// Packets lost on the way: the backups stand for the latest lost commands, the last command for the older ones
TEST(LostPacketsReplayLastCmd, Move, 1000)
{
	EngineInitializer engInitGuard;
	MoveTestServer server;

	usercmd_t idle = MoveCmd(10, 0);
	usercmd_t walk = MoveCmd(10, 250);

	usercmd_t first[] = { walk, idle, idle };
	server.SendMove(1, 1, 2, first);
	float start = server.OriginX();

	// Packets 2 to 5 are lost
	Q_memset(&g_Moves, 0, sizeof(g_Moves));
	usercmd_t next[] = { walk, idle, idle };
	server.SendMove(6, 1, 2, next);
	LONGS_EQUAL("Two replays of the last command, two backups and the new command", 5, g_Moves.calls);
	DOUBLES_EQUAL("The last command and the new one move the player", start + 3 * 2.5f, server.OriginX(), 0.001);
}

// A message without commands moves no one, however many sequence numbers it skips
TEST(MoveWithoutCommandsRunsNothing, Move, 1000)
{
	EngineInitializer engInitGuard;
	MoveTestServer server;

	usercmd_t idle = MoveCmd(10, 0);

	usercmd_t prime[] = { MoveCmd(255, 250), idle, idle };
	server.SendMove(1, 1, 2, prime);
	float primed = server.OriginX();

	Q_memset(&g_Moves, 0, sizeof(g_Moves));
	server.SendMove(17, 0, 0, NULL);
	LONGS_EQUAL("No backups, nothing runs", 0, g_Moves.calls);

	// Too many lost packets to replay any of them
	usercmd_t backups[] = { idle, idle };
	server.SendMove(17 + 30, 0, 2, backups);
	LONGS_EQUAL("Too many dropped, nothing runs", 0, g_Moves.calls);
	DOUBLES_EQUAL("The player stays", primed, server.OriginX(), 0.001);

	usercmd_t walk[] = { MoveCmd(10, 250), idle, idle };
	server.SendMove(17 + 31, 1, 2, walk);
	LONGS_EQUAL("The next message runs its own command only", 1, g_Moves.calls);
	DOUBLES_EQUAL("which moves the player", primed + 2.5f, server.OriginX(), 0.001);
}

#endif // REHLDS_FIXES
