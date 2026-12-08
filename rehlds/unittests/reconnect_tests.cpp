#include "precompiled.h"
#include "rehlds_tests_shared.h"
#include "cppunitlite/TestHarness.h"

#ifdef REHLDS_FIXES
static netadr_t MakeAdr(uint8 a, uint8 b, uint8 c, uint8 d, int port)
{
	netadr_t adr;
	Q_memset(&adr, 0, sizeof(adr));
	adr.type = NA_IP;
	adr.ip[0] = a; adr.ip[1] = b; adr.ip[2] = c; adr.ip[3] = d;
	adr.port = htons(port);
	return adr;
}

static client_t MakeSlot(const netadr_t &adr, qboolean inUse, double lastReceived)
{
	client_t cl;
	Q_memset(&cl, 0, sizeof(cl));
	cl.connected = inUse;
	cl.netchan.remote_address = adr;
	cl.netchan.last_received = lastReceived;
	return cl;
}

TEST(ReconnectToLiveSlot, Reconnect, 1000)
{
	realtime = 1000.0;
	netadr_t owner = MakeAdr(10, 0, 0, 1, 27005);

	client_t live = MakeSlot(owner, TRUE, realtime - 1.0);
	CHECK("same ip:port on a live slot is a reconnect", SV_IsReconnectSlot(&live, owner) == TRUE);

	netadr_t newPort = MakeAdr(10, 0, 0, 1, 27006);
	CHECK("same ip, other port, slot still talking: not a reconnect", SV_IsReconnectSlot(&live, newPort) == FALSE);

	// a crashed client coming back on another port takes over its silent ghost slot
	client_t ghost = MakeSlot(owner, TRUE, realtime - 11.0);
	CHECK("same ip, other port, slot silent > 10 s: reconnect", SV_IsReconnectSlot(&ghost, newPort) == TRUE);

	netadr_t otherIp = MakeAdr(10, 0, 0, 2, 27005);
	CHECK("other ip is never a reconnect", SV_IsReconnectSlot(&ghost, otherIp) == FALSE);
}

// A freed slot keeps netchan.remote_address after SV_DropClient. Matching it turned any later
// connect from that ip into a "reconnect", which skipped SV_FindEmptySlot and the sv_proxies limit.
TEST(FreedSlotIsNotReconnect, Reconnect, 1000)
{
	realtime = 1000.0;
	netadr_t owner = MakeAdr(10, 0, 0, 1, 27005);

	client_t freed = MakeSlot(owner, FALSE, realtime - 20.0);
	CHECK("freed slot, same ip, other port: not a reconnect", SV_IsReconnectSlot(&freed, MakeAdr(10, 0, 0, 1, 27006)) == FALSE);
	CHECK("freed slot, same ip:port: not a reconnect", SV_IsReconnectSlot(&freed, owner) == FALSE);

	freed.active = TRUE;
	CHECK("active slot counts as in use", SV_IsReconnectSlot(&freed, owner) == TRUE);
	freed.active = FALSE;
	freed.spawned = TRUE;
	CHECK("spawned slot counts as in use", SV_IsReconnectSlot(&freed, owner) == TRUE);
}
#endif
