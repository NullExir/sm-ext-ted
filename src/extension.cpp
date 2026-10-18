#include "extension.h"
#include "descriptors.h"
#include "watch.h"
#include "io.h"

TEntDev g_TEntDev;
SMEXT_LINK(&g_TEntDev);

CGlobalVars *gpGlobals = nullptr;
IServerGameClients *g_pServerClients = nullptr;

static IForward *g_pOnChange = nullptr;
static IForward *g_pOnEnded = nullptr;

SH_DECL_HOOK1_void(IServerGameDLL, GameFrame, SH_NOATTRIB, 0, bool);
SH_DECL_HOOK1_void(IServerGameDLL, PreClientUpdate, SH_NOATTRIB, 0, bool);
SH_DECL_HOOK7(IServerGameClients, ProcessUsercmds, SH_NOATTRIB, 0, float,
              edict_t *, bf_read *, int, int, int, bool, bool);

bool TEntDev::SDK_OnMetamodLoad(ISmmAPI *ismm, char *error, size_t maxlen, bool late)
{
	gpGlobals = ismm->GetCGlobals();
	GET_V_IFACE_ANY(GetServerFactory, g_pServerClients, IServerGameClients, INTERFACEVERSION_SERVERGAMECLIENTS);
	return true;
}

bool TEntDev::SDK_OnLoad(char *error, size_t maxlength, bool late)
{
	sharesys->AddNatives(myself, g_TEDNativeList);
	sharesys->AddNatives(myself, g_TEDIONativeList);
	IO_Init();
	sharesys->RegisterLibrary(myself, "tentdev");

	// void TED_OnChange(int watch, int owner, int tick, const char[] phase, int entity, int domain,
	//                   const char[] path, const char[] name, const char[] oldValue,
	//                   const char[] newValue, int offset, int count)
	g_pOnChange = forwards->CreateForward("TED_OnChange", ET_Ignore, 12, nullptr,
		Param_Cell, Param_Cell, Param_Cell, Param_String, Param_Cell, Param_Cell,
		Param_String, Param_String, Param_String, Param_String, Param_Cell, Param_Cell);

	// void TED_OnWatchEnded(int watch, int owner, int entityRef, const char[] classname)
	g_pOnEnded = forwards->CreateForward("TED_OnWatchEnded", ET_Ignore, 4, nullptr,
		Param_Cell, Param_Cell, Param_Cell, Param_String);

	Watch_Init(g_pOnChange, g_pOnEnded);

	SH_ADD_HOOK(IServerGameDLL, GameFrame, gamedll, SH_MEMBER(this, &TEntDev::Hook_GameFramePre), false);
	SH_ADD_HOOK(IServerGameDLL, GameFrame, gamedll, SH_MEMBER(this, &TEntDev::Hook_GameFramePost), true);
	SH_ADD_HOOK(IServerGameDLL, PreClientUpdate, gamedll, SH_MEMBER(this, &TEntDev::Hook_PreClientUpdatePre), false);
	SH_ADD_HOOK(IServerGameDLL, PreClientUpdate, gamedll, SH_MEMBER(this, &TEntDev::Hook_PreClientUpdatePost), true);
	SH_ADD_HOOK(IServerGameClients, ProcessUsercmds, g_pServerClients, SH_MEMBER(this, &TEntDev::Hook_ProcessUsercmdsPre), false);
	SH_ADD_HOOK(IServerGameClients, ProcessUsercmds, g_pServerClients, SH_MEMBER(this, &TEntDev::Hook_ProcessUsercmdsPost), true);

	return true;
}

void TEntDev::SDK_OnUnload()
{
	SH_REMOVE_HOOK(IServerGameDLL, GameFrame, gamedll, SH_MEMBER(this, &TEntDev::Hook_GameFramePre), false);
	SH_REMOVE_HOOK(IServerGameDLL, GameFrame, gamedll, SH_MEMBER(this, &TEntDev::Hook_GameFramePost), true);
	SH_REMOVE_HOOK(IServerGameDLL, PreClientUpdate, gamedll, SH_MEMBER(this, &TEntDev::Hook_PreClientUpdatePre), false);
	SH_REMOVE_HOOK(IServerGameDLL, PreClientUpdate, gamedll, SH_MEMBER(this, &TEntDev::Hook_PreClientUpdatePost), true);
	SH_REMOVE_HOOK(IServerGameClients, ProcessUsercmds, g_pServerClients, SH_MEMBER(this, &TEntDev::Hook_ProcessUsercmdsPre), false);
	SH_REMOVE_HOOK(IServerGameClients, ProcessUsercmds, g_pServerClients, SH_MEMBER(this, &TEntDev::Hook_ProcessUsercmdsPost), true);

	Watch_Shutdown();
	ClearDescriptorCaches();
	IO_Shutdown();
	forwards->ReleaseForward(g_pOnChange);
	forwards->ReleaseForward(g_pOnEnded);
}

void TEntDev::Hook_GameFramePre(bool simulating)
{
	if (simulating)
		Watch_Sample(Phase_GameFramePre);
	RETURN_META(MRES_IGNORED);
}

void TEntDev::Hook_GameFramePost(bool simulating)
{
	if (simulating)
		Watch_Sample(Phase_GameFramePost);
	RETURN_META(MRES_IGNORED);
}

void TEntDev::Hook_PreClientUpdatePre(bool simulating)
{
	if (simulating)
		Watch_Sample(Phase_ClientUpdate);
	RETURN_META(MRES_IGNORED);
}

void TEntDev::Hook_PreClientUpdatePost(bool simulating)
{
	// Last thing that happens in a tick on our side: deliver everything detected so far.
	if (simulating)
		Watch_EndTick();
	RETURN_META(MRES_IGNORED);
}

float TEntDev::Hook_ProcessUsercmdsPre(edict_t *, bf_read *, int, int, int, bool, bool)
{
	Watch_Sample(Phase_UsercmdsPre);
	RETURN_META_VALUE(MRES_IGNORED, 0.0f);
}

float TEntDev::Hook_ProcessUsercmdsPost(edict_t *, bf_read *, int, int, int, bool, bool)
{
	Watch_Sample(Phase_UsercmdsPost);
	RETURN_META_VALUE(MRES_IGNORED, 0.0f);
}
